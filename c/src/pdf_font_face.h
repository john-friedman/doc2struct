/* A face is an embedded font program, independent of a PDF font dictionary.
 * Metadata is immutable after loading. Inferred labels live in the PDF font
 * resolver, never in these cmap/name arrays. Embedded faces use document
 * memory; shared installed references own their immutable storage. */
#include "pdf_font_type1.h"
#include "pdf_font_cid_type1.h"
#include "pdf_font_legacy_symbols.h"
enum { FONT_FACE_TRUETYPE=1,FONT_FACE_CFF,FONT_FACE_TYPE1,FONT_FACE_SFNT,FONT_FACE_CID_TYPE1 };
typedef struct { uint32_t scalar;Str text; } FontLabel;
typedef struct FontGsub FontGsub;
typedef struct {
    Arena *arena;Str data,name,base_name,full_name,family_name,style_name;
    unsigned kind;size_t count;
    uint32_t *unicode;Str *texts,*names;
    Map name_index,unicode_index;
    int synthetic_unicode;
    FontCmap cmap,symbol,mac;
    uint16_t encoding[256],*cid_to_gid;size_t cid_count;
    const unsigned char *horizontal_metrics;size_t horizontal_count;unsigned units;
    double ascent,descent;
    FontOutlines outlines;FontCff cff;FontType1 type1;FontCID1 cid_type1;
    FontGsub *gsub;
} FontFace;
static FontLabel font_gsub_label(const FontFace *,size_t);

static int font_utf16_write(unsigned char *bytes,size_t *count,uint32_t cp) {
    if(!font_unicode_scalar(cp) || *count>508)return 0;
    if(cp>65535) {
        unsigned hi=0xd800+((cp-0x10000)>>10);bytes[(*count)++]=(unsigned char)(hi>>8);bytes[(*count)++]=(unsigned char)hi;cp=0xdc00+((cp-0x10000)&1023);
    }
    bytes[(*count)++]=(unsigned char)(cp>>8);bytes[(*count)++]=(unsigned char)cp;return 1;
}
static Str font_label_bytes(FontLabel label,unsigned char bytes[512]) {
    static const char *const ligatures[]={"ff","fi","fl","ffi","ffl","st","st"};
    size_t used=0,i;uint32_t cp=label.scalar;
    if(label.text.p)return label.text;
    if(cp&0x80000000u) {
        for(i=0;i<3;i++) { unsigned c=(cp>>(16-8*i))&255;if(c)font_utf16_write(bytes,&used,c); }
    } else if(cp>=0xfb00 && cp<=0xfb06) {
        const char *text=ligatures[cp-0xfb00];for(i=0;text[i];i++)font_utf16_write(bytes,&used,(unsigned char)text[i]);
    } else if(cp)font_utf16_write(bytes,&used,cp);
    return (Str){(const char *)bytes,used};
}
static int font_label_equal(FontLabel a,FontLabel b) {
    unsigned char left[512],right[512];
    if(a.scalar==b.scalar && ds_eq(a.text,b.text))return 1;
    return ds_eq(font_label_bytes(a,left),font_label_bytes(b,right));
}
static int font_label_textual(FontLabel label) {
    size_t i=0;
    if(label.scalar&0x80000000u)return 1;
    if(label.scalar)return font_unicode_scalar(label.scalar) && !font_unicode_private(label.scalar) && label.scalar!=0xfffd && !(label.scalar>=0x80 && label.scalar<=0x9f) && (label.scalar>=32 || (label.scalar>=9 && label.scalar<=13));
    if(!label.text.p || !label.text.n || label.text.n%2)return 0;
    while(i<label.text.n) {
        uint32_t cp=font_u16((const unsigned char *)label.text.p+i);i+=2;
        if(cp>=0xd800 && cp<=0xdbff) {
            uint32_t low;if(i==label.text.n)return 0;low=font_u16((const unsigned char *)label.text.p+i);i+=2;
            if(low<0xdc00 || low>0xdfff)return 0;cp=0x10000+((cp-0xd800)<<10)+low-0xdc00;
        }
        if(!font_unicode_scalar(cp) || font_unicode_private(cp) || cp==0xfffd || (cp>=0x80 && cp<=0x9f) || (cp<32 && !(cp>=9 && cp<=13)))return 0;
    }return 1;
}
static FontLabel font_name_label(Arena *arena,Str name) {
    FontLabel label={0};unsigned char bytes[512];size_t i,start=0,used=0;uint32_t cp;
    for(i=0;i<name.n;i++)if(name.p[i]=='.') { name.n=i;break; }
    if(!name.n || name.n>1024)return label;
    cp=font_named_unicode((const unsigned char *)name.p,name.n);
    if(cp) { label.scalar=cp;return label; }
    for(i=0;i<=name.n;i++)if(i==name.n || name.p[i]=='_') {
        Str part={name.p+start,i-start};const FontAGL *agl;size_t j;start=i+1;
        if(!part.n)return (FontLabel){0};
        agl=font_agl_lookup((const unsigned char *)part.p,part.n);
        if(agl) {
            for(j=0;j<agl->count;j++)if(!font_utf16_write(bytes,&used,font_agl_values[agl->first+j]))return (FontLabel){0};
        } else if(part.n>=7 && !memcmp(part.p,"uni",3) && (part.n-3)%4==0) {
            for(j=3;j<part.n;j+=4) {
                size_t k;uint32_t value=0;
                for(k=0;k<4;k++) { unsigned c=(unsigned char)part.p[j+k],v=c>='0'&&c<='9'?c-'0':c>='A'&&c<='F'?c-'A'+10:c>='a'&&c<='f'?c-'a'+10:16;if(v==16)return (FontLabel){0};value=value*16+v; }
                if(!font_utf16_write(bytes,&used,value))return (FontLabel){0};
            }
        } else {
            cp=font_named_unicode((const unsigned char *)part.p,part.n);if(!cp || !font_utf16_write(bytes,&used,cp))return (FontLabel){0};
        }
    }
    if(used==2)label.scalar=font_u16(bytes);
    else if(used)label.text=ds_copy(arena,(Str){(const char *)bytes,used});
    return label;
}
static FontLabel font_face_label(const FontFace *face,size_t gid) {
    if(gid>=face->count)return (FontLabel){0};
    { FontLabel label={face->unicode[gid],face->texts?face->texts[gid]:(Str){0}},derived;
      if(font_label_textual(label))return label;derived=font_gsub_label(face,gid);
      return derived.scalar || derived.text.p?derived:label; }
}
static int font_face_set_label(FontFace *face,size_t gid,FontLabel label) {
    if(!label.scalar && !label.text.p)return 1;
    if(!gid || gid>=face->count || (face->unicode[gid] && (font_label_textual((FontLabel){face->unicode[gid],{0}}) || font_unicode_private(label.scalar))) || (face->texts && face->texts[gid].p))return 1;
    if(label.text.p) {
        if(!face->texts)face->texts=ds_alloc(face->arena,face->count*sizeof(Str));
        if(!face->texts)return 0;face->texts[gid]=label.text;
    } else if(font_unicode_scalar(label.scalar) || (label.scalar&0x80000000u))face->unicode[gid]=label.scalar;
    return 1;
}
static size_t font_face_named_gid(const FontFace *face,Str name) {
    Str *record=ds_map_get((Map *)&face->name_index,name);return record?(size_t)(record-face->names):0;
}
static int font_legacy_symbol_family(Str name) {
    char key[256];size_t i,used=0,start=name.n>7 && name.p[6]=='+'?7:0;
    for(i=start;i<name.n && used<255;i++)if(isalnum((unsigned char)name.p[i]))key[used++]=(char)tolower((unsigned char)name.p[i]);key[used]=0;
    { static const char *const families[]={"webdings","wingdings","wingdings2","wingdings3"};unsigned f;
      for(f=0;f<4;f++) { size_t n=strlen(families[f]);if(!strncmp(key,families[f],n) && (!key[n] || !strcmp(key+n,"regular")))return (int)f; }
    }return -1;
}
static void font_face_legacy_symbols(FontFace *face) {
    int family=font_legacy_symbol_family(face->name);unsigned code;if(family<0)return;
    for(code=32;code<256;code++) {
        static const unsigned prefixes[]={0xf000,0,0xf100,0xf200};unsigned i;uint32_t cp=font_legacy_symbol_encodings[family][code];if(!cp)continue;
        for(i=0;i<4;i++) { uint32_t gid=font_cmap_glyph(face->symbol,prefixes[i]+code);if(gid && gid<face->count) { font_face_set_label(face,gid,(FontLabel){cp,{0}});break; } }
    }
}
#include "pdf_font_gsub.h"
static Str font_sfnt_name_table_id(Arena *arena,const unsigned char *table,size_t bytes,unsigned id) {
    size_t n,i,strings;Str result={0};int best=0;
    if(!table || bytes<6)return result;n=font_u16(table+2);strings=font_u16(table+4);if(n>(bytes-6)/12 || strings>bytes)return result;
    for(i=0;i<n;i++) {
        const unsigned char *p=table+6+12*i;unsigned platform=font_u16(p),encoding=font_u16(p+2);size_t length=font_u16(p+8),offset=font_u16(p+10),j;int priority;
        unsigned language=font_u16(p+4);
        if(font_u16(p+6)!=id || !length || offset>bytes-strings || length>bytes-strings-offset)continue;
        p=table+strings+offset;priority=(platform==3?6:platform==0?4:platform==1?2:0)+(language==0x409 || language==0);
        if(priority<=best)continue;
        if(platform==0 || (platform==3 && (encoding==0 || encoding==1 || encoding==10))) {
            char *name;size_t used=0;if(length%2 || length>1024)continue;
            name=ds_alloc_uninit(arena,length*2);if(!name)return result;
            for(j=0;j<length;j+=2) {
                uint32_t cp=font_u16(p+j);unsigned char encoded[4];size_t count;
                if(cp>=0xd800 && cp<=0xdbff && j+3<length) {
                    unsigned low=font_u16(p+j+2);if(low<0xdc00 || low>0xdfff)break;
                    cp=0x10000+((cp-0xd800)<<10)+low-0xdc00;j+=2;
                }
                if(!font_unicode_scalar(cp) || cp<32)break;
                count=pdf_utf8(encoded,cp);memcpy(name+used,encoded,count);used+=count;
            }
            if(j!=length)continue;result=(Str){name,used};
        } else if(platform==1)result=(Str){(const char *)p,length};else continue;
        best=priority;
    }
    return result;
}
static Str font_sfnt_name_table(Arena *arena,const unsigned char *table,size_t bytes) {
    Str name=font_sfnt_name_table_id(arena,table,bytes,6);
    return name.n?name:font_sfnt_name_table_id(arena,table,bytes,4);
}
static Str font_sfnt_name(Arena *arena,Str data) {
    size_t bytes=0;const unsigned char *table=font_table((const unsigned char *)data.p,data.n,"name",&bytes);return font_sfnt_name_table(arena,table,bytes);
}
static int font_same_name(Str a,Str b) {
    size_t i=0,j=0;
    { Str *names[2]={&a,&b};unsigned n;
      for(n=0;n<2;n++)if(names[n]->n>8) {
          const char *tail=names[n]->p+names[n]->n-8;size_t k;
          if(tail[0]!='-' && tail[0]!=',' && tail[0]!=' ')continue;
          for(k=0;k<7;k++)if(tolower((unsigned char)tail[k+1])!="regular"[k])break;
          if(k==7)names[n]->n-=8;
      }
    }
    if(a.n>7 && a.p[6]=='+')i=7;if(b.n>7 && b.p[6]=='+')j=7;
    for(;;) {
        unsigned x,y;while(i<a.n && (unsigned char)a.p[i]<128 && !isalnum((unsigned char)a.p[i]))i++;while(j<b.n && (unsigned char)b.p[j]<128 && !isalnum((unsigned char)b.p[j]))j++;
        if(i==a.n || j==b.n)return i==a.n && j==b.n;x=(unsigned char)a.p[i++];y=(unsigned char)b.p[j++];
        if(tolower(x)!=tolower(y))return 0;
    }
}
static int font_face_matches_name(const FontFace *face,Str name) {
    return font_same_name(face->name,name) || (face->full_name.n && font_same_name(face->full_name,name));
}
static uint32_t font_face_unicode_gid(const FontFace *face,uint32_t cp) {
    Str *entry;uint32_t gid=font_cmap_glyph(face->cmap,cp);
    if(face->cmap.data)return gid<face->count?gid:0;
    entry=ds_map_get((Map *)&face->unicode_index,(Str){(const char *)&cp,sizeof(cp)});
    return entry?(uint32_t)(entry-face->names):0;
}
static int font_face_unicode_alias(FontFace *face,uint32_t cp,size_t gid,int prefer) {
    Str key={(const char *)&cp,sizeof(cp)};Str *existing=ds_map_get(&face->unicode_index,key);
    if(existing && !prefer)return 1;key=ds_copy(face->arena,key);
    return key.p && ds_map_put(face->arena,&face->unicode_index,key,face->names+gid);
}
static int font_face_synthetic_unicode(FontFace *face) {
    static const struct { const char *name;uint32_t cp; } aliases[]={
        {"Delta",0x394},{"Omega",0x3a9},{"fraction",0x2215},{"hyphen",0xad},
        {"macron",0x2c9},{"mu",0x3bc},{"periodcentered",0x2219},{"space",0xa0},
        {"Tcommaaccent",0x21a},{"tcommaaccent",0x21b}
    };
    size_t gid,i;if(face->cmap.data || face->symbol.data || !face->names)return 1;
    /* FreeType synthesizes a Unicode charmap from actual PostScript names
     * when an sfnt/CFF/Type1 program has no Unicode cmap. Base names precede
     * suffix variants; ligature sequences remain glyph labels, not cmap keys. */
    for(gid=1;gid<face->count;gid++) {
        FontLabel label=font_name_label(face->arena,face->names[gid]);int variant=0;
        for(i=0;i<face->names[gid].n;i++)if(face->names[gid].p[i]=='.') { variant=1;break; }
        if(label.scalar && font_unicode_scalar(label.scalar) &&
           !font_face_unicode_alias(face,label.scalar,gid,!variant))return 0;
    }
    for(i=0;i<sizeof(aliases)/sizeof(*aliases);i++) {
        Str name={aliases[i].name,strlen(aliases[i].name)};gid=font_face_named_gid(face,name);
        if(gid && !font_face_unicode_alias(face,aliases[i].cp,gid,0))return 0;
    }
    face->synthetic_unicode=face->unicode_index.n!=0;return 1;
}
static unsigned font_collection_index(Arena *arena,Str data,Str name) {
    const unsigned char *p=(const unsigned char *)data.p;size_t n,i;
    if(data.n<16 || memcmp(p,"ttcf",4))return 0;n=font_u32(p+8);if(n>(data.n-12)/4 || n>1024)return 0;
    for(i=0;i<n;i++) {
        size_t bytes=0;const unsigned char *table=font_table_at(p,data.n,font_u32(p+12+4*i),"name",&bytes);
        if(font_same_name(font_sfnt_name_table(arena,table,bytes),name))return (unsigned)i;
    }
    return 0;
}
static Str font_collection_face(Arena *arena,Str data,unsigned index) {
    static const char *const wanted[]={"head","maxp","hhea","hmtx","loca","glyf","cmap","post","name","CFF ","CFF2","GSUB"};
    const unsigned char *p=(const unsigned char *)data.p,*tables[12];size_t lengths[12],offset,count=0,total=12,i,j,position;unsigned char *out;
    if(data.n<16 || memcmp(p,"ttcf",4))return data;
    if(index>=font_u32(p+8) || index>=(data.n-12)/4)return (Str){0};offset=font_u32(p+12+4*index);if(offset>data.n || data.n-offset<12)return (Str){0};
    for(i=0;i<12;i++) { lengths[i]=0;tables[i]=font_table_at(p,data.n,offset,wanted[i],lengths+i);if(tables[i]) { if(total>256*1024*1024-19 || lengths[i]>256*1024*1024-total-19)return (Str){0};total+=16+((lengths[i]+3)&~(size_t)3);count++; } }
    if(!count)return (Str){0};out=ds_alloc(arena,total);if(!out)return (Str){0};memcpy(out,p+offset,4);out[4]=(unsigned char)(count>>8);out[5]=(unsigned char)count;
    { unsigned power=1,selector=0,search,shift;while(power*2<=count) { power*=2;selector++; }search=16*power;shift=(unsigned)(16*count-search);out[6]=(unsigned char)(search>>8);out[7]=(unsigned char)search;out[9]=(unsigned char)selector;out[10]=(unsigned char)(shift>>8);out[11]=(unsigned char)shift; }
    position=12+16*count;j=0;
    for(i=0;i<12;i++)if(tables[i]) {
        unsigned char *entry=out+12+16*j++;size_t k;memcpy(entry,wanted[i],4);
        for(k=0;k<4;k++) { entry[8+k]=(unsigned char)(position>>(24-8*k));entry[12+k]=(unsigned char)(lengths[i]>>(24-8*k)); }
        memcpy(out+position,tables[i],lengths[i]);position+=(lengths[i]+3)&~(size_t)3;
    }
    return (Str){(const char *)out,total};
}
static int font_face_post(FontFace *face) {
    size_t bytes=0,n,i,pos,max=257;const unsigned char *post=font_table((const unsigned char *)face->data.p,face->data.n,"post",&bytes);uint32_t format;Str *custom=NULL;
    if(!post || bytes<32)return 1;format=font_u32(post);
    if(format==0x00040000) {
        n=(bytes-32)/2;if(n>face->count)n=face->count;
        for(i=1;i<n;i++) { uint32_t cp=font_u16(post+32+2*i);if(cp!=65535 && font_unicode_scalar(cp) && !font_unicode_private(cp))font_face_set_label(face,i,(FontLabel){cp,{0}}); }return 1;
    }
    if(format!=0x00010000 && format!=0x00020000 && format!=0x00025000)return 1;
    face->names=ds_alloc(face->arena,face->count*sizeof(Str));if(!face->names)return 0;
    if(format==0x00020000) {
        if(bytes<34)return 1;n=font_u16(post+32);if(n>(bytes-34)/2)return 1;pos=34+2*n;
        for(i=0;i<n;i++) { size_t id=font_u16(post+34+2*i);if(id>max)max=id; }
        if(max>257) {
            size_t count=max-257;if(count>bytes-pos)return 1;custom=ds_alloc(face->arena,count*sizeof(Str));if(!custom)return 0;
            for(i=0;i<count;i++) { size_t length;if(pos==bytes)break;length=post[pos++];if(length>bytes-pos)break;custom[i]=(Str){(const char *)post+pos,length};pos+=length; }
        }
    } else if(format==0x00025000) { if(bytes<34)return 1;n=font_u16(post+32);if(n>bytes-34)return 1; }
    else n=face->count<258?face->count:258;
    if(n>face->count)n=face->count;
    for(i=0;i<n;i++) {
        size_t id=i;
        if(format==0x00020000)id=font_u16(post+34+2*i);
        else if(format==0x00025000) { int index=(int)i+(signed char)post[34+i];if(index<0)continue;id=(size_t)index; }
        if(id<258)face->names[i]=(Str){font_post_names[id],strlen(font_post_names[id])};
        else if(format==0x00020000 && custom && id<=max)face->names[i]=custom[id-258];
    }
    return 1;
}
static int font_face_cff(FontFace *face) {
    size_t gid,pos=face->cff.encoding;const unsigned char *p=(const unsigned char *)face->cff.data.p;
    FontCff *cff=&face->cff;Str name={0};uint16_t *ids=ds_alloc_uninit(face->arena,face->count*sizeof(uint16_t)),standard[391]={0};
    if(!ids || !font_cff_read_charset(cff,ids))return 0;
    if(font_cff_item(cff->data,(unsigned char)cff->data.p[2],0,&name,NULL,NULL))face->name=name;
    /* CFF Top DICT BaseFontName (12 22) preserves the source program's name
     * even when a producer replaces its Name INDEX with an opaque subset ID.
     * Use this metadata for substitution; never guess a prefix to remove. */
    if(cff->base_font_sid)face->base_name=font_cff_string(cff,cff->base_font_sid);
    if(cff->full_name_sid)face->full_name=font_cff_string(cff,cff->full_name_sid);
    if(cff->family_name_sid)face->family_name=font_cff_string(cff,cff->family_name_sid);
    if(cff->cid) {
        unsigned maximum=0;
        for(gid=1;gid<face->count;gid++) { unsigned cid;if(!font_cff_charset_id(cff,gid,&cid))return 0;if(cid>maximum)maximum=cid; }
        face->cid_count=(size_t)maximum+1;face->cid_to_gid=ds_alloc(face->arena,face->cid_count*sizeof(uint16_t));if(!face->cid_to_gid)return 0;
        for(gid=1;gid<face->count;gid++) { unsigned cid;if(!font_cff_charset_id(cff,gid,&cid))return 0;face->cid_to_gid[cid]=(uint16_t)gid; }return 1;
    }
    face->names=ds_alloc(face->arena,face->count*sizeof(Str));if(!face->names)return 0;
    for(gid=0;gid<face->count;gid++) { face->names[gid]=font_cff_name(cff,gid);if(ids[gid]<391)standard[ids[gid]]=(uint16_t)gid; }
    if(pos<=1) { size_t code;const unsigned short *encoding=pos?font_cff_expert_encoding:font_cff_standard_encoding;
        for(code=0;code<256;code++)face->encoding[code]=standard[encoding[code]]; }
    else if(pos>=2 && pos<cff->data.n) {
        uint16_t decoded[256]={0};unsigned format=p[pos++],count,i;size_t next_gid=1;
        if(pos==cff->data.n)return 1;count=p[pos++];
        if((format&127)==0) {
            if(count>cff->data.n-pos || count>=face->count)return 1;
            for(i=0;i<count;i++)decoded[p[pos++]]=(uint16_t)next_gid++;
        } else if((format&127)==1) {
            if(count>(cff->data.n-pos)/2)return 1;
            for(i=0;i<count;i++) {
                unsigned first=p[pos++],extra=p[pos++],j;if(first+extra>255 || extra>=face->count-next_gid)return 1;
                for(j=0;j<=extra;j++)decoded[first+j]=(uint16_t)next_gid++;
            }
        } else return 1;
        if(format&128) {
            if(pos==cff->data.n)return 1;count=p[pos++];if(count>(cff->data.n-pos)/3)return 1;
            for(i=0;i<count;i++) { unsigned code=p[pos++],sid=font_u16(p+pos);pos+=2;decoded[code]=(uint16_t)font_cff_sid_gid(cff,sid); }
        }
        memcpy(face->encoding,decoded,sizeof(decoded));
    }
    return 1;
}
static int font_face_open(Arena *arena,Str data,FontFace *face) {
    size_t i;int zapf=0;memset(face,0,sizeof(*face));face->arena=arena;face->data=data;
    if(font_outline_open((const unsigned char *)data.p,data.n,&face->outlines)) { face->kind=FONT_FACE_TRUETYPE;face->count=face->outlines.glyphs; }
    else if(font_cff_open(data,&face->cff)) { face->kind=FONT_FACE_CFF;face->count=face->cff.glyphs; }
    else if(font_cid1_open(arena,data,&face->cid_type1)) { face->kind=FONT_FACE_CID_TYPE1;face->count=face->cid_type1.count;face->name=face->cid_type1.info.name;face->full_name=face->cid_type1.info.full_name;face->family_name=face->cid_type1.info.family_name; }
    else if(font_type1_open(arena,data,&face->type1)) { face->kind=FONT_FACE_TYPE1;face->count=face->type1.count;face->name=face->type1.name;face->full_name=face->type1.full_name;face->family_name=face->type1.family_name; }
    else {
        size_t bytes=0;const unsigned char *maxp=font_table((const unsigned char *)data.p,data.n,"maxp",&bytes);
        if(!maxp || bytes<6 || !(face->count=font_u16(maxp+4)))return 0;face->kind=FONT_FACE_SFNT;
    }
    face->unicode=ds_alloc(arena,face->count*sizeof(uint32_t));if(!face->unicode)return 0;
    {
        size_t head_size=0,hhea_size=0,hmtx_size=0;const unsigned char *head=font_table((const unsigned char *)data.p,data.n,"head",&head_size);
        const unsigned char *hhea=font_table((const unsigned char *)data.p,data.n,"hhea",&hhea_size);
        const unsigned char *hmtx=font_table((const unsigned char *)data.p,data.n,"hmtx",&hmtx_size);
        if(head && head_size>=20 && hhea && hhea_size>=36 && font_u16(head+18)) {
            size_t count=font_u16(hhea+34);face->units=font_u16(head+18);
            face->ascent=1000.0*(int16_t)font_u16(hhea+4)/face->units;face->descent=1000.0*(int16_t)font_u16(hhea+6)/face->units;
            if(count && count<=face->count && hmtx && count<=hmtx_size/4) { face->horizontal_metrics=hmtx;face->horizontal_count=count; }
        }
    }
    if(face->kind==FONT_FACE_TRUETYPE || face->kind==FONT_FACE_SFNT) {
        size_t name_bytes=0;const unsigned char *names=font_table((const unsigned char *)data.p,data.n,"name",&name_bytes);
        face->cmap=font_cmap_select((const unsigned char *)data.p,data.n,0);face->symbol=font_cmap_select((const unsigned char *)data.p,data.n,1);face->mac=font_cmap_select((const unsigned char *)data.p,data.n,2);
        font_metadata_cmap((const unsigned char *)data.p,data.n,face->unicode,face->count);
        face->name=font_sfnt_name(arena,data);if(!font_face_post(face))return 0;
        face->full_name=font_sfnt_name_table_id(arena,names,name_bytes,4);
        face->family_name=font_sfnt_name_table_id(arena,names,name_bytes,16);
        if(!face->family_name.n)face->family_name=font_sfnt_name_table_id(arena,names,name_bytes,1);
        face->style_name=font_sfnt_name_table_id(arena,names,name_bytes,17);
        if(!face->style_name.n)face->style_name=font_sfnt_name_table_id(arena,names,name_bytes,2);
    } else if(face->kind==FONT_FACE_CFF) {
        if(!font_face_cff(face))return 0;
        face->cmap=font_cmap_select((const unsigned char *)data.p,data.n,0);font_metadata_cmap((const unsigned char *)data.p,data.n,face->unicode,face->count);
    } else if(face->kind==FONT_FACE_TYPE1) {
        face->names=ds_alloc(arena,face->count*sizeof(Str));if(!face->names)return 0;
        for(i=0;i<face->count;i++)face->names[i]=face->type1.glyphs[i].name;
    }
    if(!face->units) {
        const double *bbox=NULL;FontTransform matrix={0};
        if(face->kind==FONT_FACE_CFF && face->cff.has_bbox) { bbox=face->cff.bbox;matrix=face->cff.matrix; }
        else if(face->kind==FONT_FACE_TYPE1 && face->type1.has_bbox) { bbox=face->type1.bbox;matrix=face->type1.matrix; }
        else if(face->kind==FONT_FACE_CID_TYPE1 && face->cid_type1.info.has_bbox) { bbox=face->cid_type1.info.bbox;matrix=face->cid_type1.info.matrix; }
        if(bbox) {
            double a=matrix.b*bbox[0],b=matrix.b*bbox[2],c=matrix.d*bbox[1],d=matrix.d*bbox[3];
            face->units=1000;face->ascent=1000*(pdf_max(a,b)+pdf_max(c,d)+matrix.f);face->descent=1000*(pdf_min(a,b)+pdf_min(c,d)+matrix.f);
        }
    }
    for(i=0;i+8<=face->name.n;i++)if(!memcmp(face->name.p+i,"Dingbats",8)) { zapf=1;break; }
    font_face_legacy_symbols(face);
    if(face->names)for(i=0;i<face->count;i++)if(face->names[i].p) {
        FontLabel label=font_name_label(arena,face->names[i]);
        if(label.scalar>=0xf000 && label.scalar<=0xf0ff) {
            int family=font_legacy_symbol_family(face->name);
            if(family>=0 && font_legacy_symbol_encodings[family][label.scalar&255])label.scalar=font_legacy_symbol_encodings[family][label.scalar&255];
        }
        if(zapf && !label.scalar && !label.text.p && face->names[i].n>=2 && face->names[i].p[0]=='a') {
            size_t j;unsigned index=0;for(j=1;j<face->names[i].n;j++) {
                unsigned c=(unsigned char)face->names[i].p[j];if(c<'0' || c>'9' || index>206)break;index=index*10+c-'0';
            }
            if(j==face->names[i].n && index<207)label.scalar=font_zapf_unicode[index];
        }
        if(!font_face_set_label(face,i,label) || !ds_map_put(arena,&face->name_index,face->names[i],face->names+i))return 0;
    }
    if(!font_face_synthetic_unicode(face))return 0;
    if(face->kind==FONT_FACE_TYPE1)for(i=0;i<256;i++)face->encoding[i]=(uint16_t)(face->type1.encoding[i].p?font_face_named_gid(face,face->type1.encoding[i]):face->type1.encoding_type==3?font_face_unicode_gid(face,(uint32_t)i):0);
    return font_gsub_open(face) && !arena->error[0];
}
static uint32_t font_face_symbol_gid(const FontFace *face,uint32_t code) {
    static const uint32_t prefixes[]={0,0xf000,0xf100,0xf200};size_t i;
    if(code>255)return 0;
    for(i=0;i<4;i++) { uint32_t gid=font_cmap_glyph(face->symbol,prefixes[i]+code);if(gid && gid<face->count)return gid; }return 0;
}
/* FreeType's unscaled advance query needs metrics, not a flattened outline. */
static int font_face_advance(FontFace *face,size_t gid,double *advance) {
    if(gid>=face->count)return 0;
    if(face->kind==FONT_FACE_TRUETYPE)return font_outline_advance(&face->outlines,gid,advance,0);
    if(face->horizontal_metrics) {
        size_t index=gid<face->horizontal_count?gid:face->horizontal_count-1;
        *advance=font_u16(face->horizontal_metrics+4*index)/(double)face->units;return 1;
    }
    if(face->kind==FONT_FACE_CFF)return font_cff_advance(&face->cff,gid,advance);
    if(face->kind==FONT_FACE_TYPE1)return font_type1_advance(&face->type1,gid,advance);
    if(face->kind==FONT_FACE_CID_TYPE1) { FontType1 *dict=font_cid1_dictionary(&face->cid_type1,gid);return dict?font_type1_advance(dict,gid,advance):0; }
    return 0;
}
/* Return 1 for an empty glyph, 2 for a painted outline, 0 for unsupported or
 * malformed data. Zero signed area alone is not proof that a glyph is empty. */
static int font_face_outline(FontFace *face,size_t gid,FontGeometry *geometry,double *advance) {
    int ok;if(!gid || gid>=face->count)return 0;geometry->budget=32768;
    if(face->kind==FONT_FACE_TRUETYPE) {
        ok=font_outline_geometry(&face->outlines,gid,geometry);
        if(advance && !font_outline_advance(&face->outlines,gid,advance,0))return 0;
    } else if(face->kind==FONT_FACE_CFF)ok=font_cff_outline(&face->cff,gid,geometry,advance);
    else if(face->kind==FONT_FACE_TYPE1)ok=font_type1_outline(&face->type1,gid,geometry,advance);
    else if(face->kind==FONT_FACE_CID_TYPE1) { FontType1 *dict=font_cid1_dictionary(&face->cid_type1,gid);ok=dict?font_type1_outline(dict,gid,geometry,advance):0; }
    else return 0;
    return ok?(geometry->segments?2:1):0;
}

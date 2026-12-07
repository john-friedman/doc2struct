/* CID-keyed PostScript programs (the FreeType cidparse/cidload/cidgload path).
 * The CIDMap chooses a font dictionary and byte range. Each dictionary owns
 * its matrix, encryption parameters and subroutines; CIDs are not Unicode.
 * Reuse our Type 1 interpreter, with no PostScript VM or rasterizer. */
typedef struct { FontType1 font;uint32_t subr_offset,subr_count;unsigned sd_bytes; } FontCID1Dict;
typedef struct {
    FontType1 info;FontCID1Dict *dicts;FontType1Glyph *glyphs;uint16_t *selectors;
    Str binary;size_t count,ndicts;uint32_t map_offset;unsigned fd_bytes,gd_bytes;
} FontCID1;
static uint32_t font_cid1_offset(const unsigned char *p,unsigned bytes) {
    uint32_t value=0;while(bytes--)value=(value<<8)|*p++;return value;
}
static int font_cid1_integer(FontPS *ps,uint32_t *result) {
    double value;if(!font_ps_number(font_ps_token(ps),&value) || value<0 || value>UINT32_MAX || floor(value)!=value)return 0;
    *result=(uint32_t)value;return 1;
}
static int font_cid1_open(Arena *arena,Str data,FontCID1 *cid) {
    FontPS ps={data,0};Str token,previous={0},before={0},header;size_t budget=1048576,start=0,i,current=SIZE_MAX,comment=0;
    uint32_t count=0,dicts=0,value;unsigned braces=0;int hex=0;double length=0;
    memset(cid,0,sizeof(*cid));cid->info.arena=arena;cid->info.len_iv=4;cid->info.matrix=(FontTransform){.001,0,0,.001,0,0};
    if(data.n<13 || memcmp(data.p,"%!PS-Adobe-3.0",13))return 0;
    /* Locate the first executable StartData, skipping comments, strings and
     * procedure bodies. Its two arguments select binary versus hex storage. */
    while(budget-- && (token=font_ps_token(&ps)).p) {
        if(ds_is(token,"{"))braces++;else if(ds_is(token,"}")) { if(braces)braces--; }
        if(!braces && ds_is(token,"StartData")) {
            if(!font_ps_number(previous,&length) || length<0 || floor(length)!=length)return 0;
            hex=ds_is(before,"(Hex)");start=ps.pos;
            if(start==data.n || !font_ps_space((unsigned char)data.p[start]))return 0;
            start++;if(start<data.n && data.p[start-1]=='\r' && data.p[start]=='\n')start++;
            break;
        }
        before=previous;previous=token;
    }
    if(!start)return 0;header=(Str){data.p,(size_t)(token.p-data.p)};
    if(hex) {
        char *out;size_t used=0,at=start;int high=-1;if(length>data.n-start)return 0;
        out=ds_alloc_uninit(arena,(size_t)length+1);if(!out)return 0;
        while(at<data.n && used<(size_t)length) {
            unsigned c=(unsigned char)data.p[at++];int digit;
            if(font_ps_space(c))continue;if(c=='>')break;
            digit=c>='0'&&c<='9'?c-'0':c>='A'&&c<='F'?c-'A'+10:c>='a'&&c<='f'?c-'a'+10:-1;
            if(digit<0)return 0;if(high<0)high=digit;else { out[used++]=(char)(high*16+digit);high=-1; }
        }
        if(high>=0 && used<(size_t)length)out[used++]=(char)(high*16);
        if(used!=(size_t)length)return 0;cid->binary=(Str){out,used};
    } else cid->binary=(Str){data.p+start,data.n-start};
    ps=(FontPS){header,0};budget=1048576;
    while(budget-- && (token=font_ps_token(&ps)).p) {
        /* FreeType uses Adobe's dictionary boundary comments. Also accept
         * the equivalent executable `dup index size dict` array construction. */
        for(;comment<(size_t)(token.p-header.p);comment++)if(header.n-comment>=17 && !memcmp(header.p+comment,"%ADOBeginFontDict",17)) {
            if(cid->ndicts) { current=current==SIZE_MAX?0:current+1;if(current>=cid->ndicts)return 0; }comment+=16;
        }
        if(ds_is(token,"/CIDFontName"))cid->info.name=font_type1_name_value(&cid->info,&ps);
        else if(ds_is(token,"/CIDFontType")) { if(!font_cid1_integer(&ps,&value) || value)return 0; }
        else if(ds_is(token,"/CIDMapOffset")) { if(!font_cid1_integer(&ps,&cid->map_offset))return 0; }
        else if(ds_is(token,"/CIDCount")) { if(!font_cid1_integer(&ps,&count) || !count || count>1048576)return 0;cid->count=count; }
        else if(ds_is(token,"/FDBytes") || ds_is(token,"/GDBytes")) {
            if(!font_cid1_integer(&ps,&value) || value>4)return 0;if(ds_is(token,"/FDBytes"))cid->fd_bytes=value;else cid->gd_bytes=value;
        } else if(ds_is(token,"/FDArray")) {
            if(cid->dicts || !font_cid1_integer(&ps,&dicts) || !dicts || dicts>1024)return 0;cid->ndicts=dicts;
            cid->dicts=ds_alloc(arena,dicts*sizeof(*cid->dicts));if(!cid->dicts)return 0;
            for(i=0;i<dicts;i++) { cid->dicts[i].font.arena=arena;cid->dicts[i].font.len_iv=4;cid->dicts[i].font.matrix=cid->info.matrix; }
        } else if(ds_is(token,"dup") && cid->ndicts) {
            FontPS probe=ps;uint32_t index,size;
            if(font_cid1_integer(&probe,&index) && font_cid1_integer(&probe,&size) && ds_is(font_ps_token(&probe),"dict") && index<cid->ndicts)current=index;
        } else if(current<cid->ndicts && (ds_is(token,"/SubrMapOffset") || ds_is(token,"/SubrCount") || ds_is(token,"/SDBytes"))) {
            FontCID1Dict *dict=cid->dicts+current;if(!font_cid1_integer(&ps,&value))return 0;
            if(ds_is(token,"/SubrMapOffset"))dict->subr_offset=value;
            else if(ds_is(token,"/SubrCount")) { if(value>1048576)return 0;dict->subr_count=value; }
            else { if(value>4)return 0;dict->sd_bytes=value; }
        } else font_type1_field(current<cid->ndicts?&cid->dicts[current].font:&cid->info,&ps,token);
        /* Fields consume their values; do not scan consumed literal strings
         * for dictionary boundary markers. */
        comment=ps.pos;
    }
    if(!cid->dicts || !cid->count || !cid->gd_bytes || cid->map_offset>cid->binary.n)return 0;
    {
        size_t entry=cid->fd_bytes+cid->gd_bytes;const unsigned char *map=(const unsigned char *)cid->binary.p+cid->map_offset;
        if(cid->count+1>(cid->binary.n-cid->map_offset)/entry)return 0;
        cid->glyphs=ds_alloc(arena,cid->count*sizeof(*cid->glyphs));cid->selectors=ds_alloc_uninit(arena,cid->count*sizeof(*cid->selectors));
        if(!cid->glyphs || !cid->selectors)return 0;
        for(i=0;i<cid->count;i++) {
            const unsigned char *p=map+i*entry;uint32_t fd=font_cid1_offset(p,cid->fd_bytes),a=font_cid1_offset(p+cid->fd_bytes,cid->gd_bytes),b=font_cid1_offset(p+entry+cid->fd_bytes,cid->gd_bytes);
            cid->selectors[i]=UINT16_MAX;
            /* An invalid or sentinel FD makes this glyph unavailable, rather
             * than rejecting other independently addressable CIDs. */
            if(fd>=cid->ndicts || a>b || b>cid->binary.n)continue;
            cid->selectors[i]=(uint16_t)fd;cid->glyphs[i].program=(Str){cid->binary.p+a,b-a};
        }
    }
    for(i=0;i<cid->ndicts;i++) {
        FontCID1Dict *dict=cid->dicts+i;FontType1 *font=&dict->font;size_t j;
        font->count=cid->count;font->glyphs=cid->glyphs;font->nsubrs=dict->subr_count;
        if(dict->subr_count) {
            const unsigned char *map;
            if(!dict->sd_bytes || dict->subr_offset>cid->binary.n || (size_t)dict->subr_count+1>(cid->binary.n-dict->subr_offset)/dict->sd_bytes)return 0;
            map=(const unsigned char *)cid->binary.p+dict->subr_offset;
            for(j=0;j<dict->subr_count;j++) {
                uint32_t a=font_cid1_offset(map+j*dict->sd_bytes,dict->sd_bytes),b=font_cid1_offset(map+(j+1)*dict->sd_bytes,dict->sd_bytes),address=(uint32_t)j;
                FontType1Subr *subr;Str key;if(a>b || b>cid->binary.n)return 0;
                subr=ds_alloc(arena,sizeof(*subr));key=ds_copy(arena,(Str){(const char *)&address,sizeof(address)});
                if(!subr || !key.p || !ds_map_put(arena,&font->subr_index,key,subr))return 0;subr->program=(Str){cid->binary.p+a,b-a};
            }
        }
        if(font->buildchar_count) { font->buildchar=ds_alloc(arena,font->buildchar_count*sizeof(double));if(!font->buildchar)return 0; }
    }
    return !arena->error[0];
}
static FontType1 *font_cid1_dictionary(FontCID1 *font,size_t gid) {
    if(gid>=font->count || font->selectors[gid]>=font->ndicts)return NULL;
    return &font->dicts[font->selectors[gid]].font;
}

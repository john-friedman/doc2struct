/* Font resources are decoded once per document. PDF character codes, CIDs,
 * glyph IDs and Unicode labels remain distinct. Supplied mappings take
 * precedence; anonymous outlines never invent or override an encoding. */
static uint16_t font_u16(const unsigned char *p) { return (uint16_t)((p[0]<<8)|p[1]); }
static uint32_t font_u32(const unsigned char *p) { return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3]; }
static int p_space(uint32_t c) { return c==32 || c==160 || (c>=9 && c<=13) || c==0x1680 || (c>=0x2000 && c<=0x200a) || c==0x2028 || c==0x2029 || c==0x202f || c==0x205f || c==0x3000; }
#include "pdf_font_metadata.h"
#include "pdf_glyphs.h"
#include "pdf_font_geometry.h"
#include "pdf_font_cff_outline.h"
#include "pdf_font_face.h"
#include "pdf_font_data.h"
#include "pdf_cid_unicode.h"
#include "pdf_cmaps.h"
typedef struct { uint32_t low,high; unsigned bytes; } PCodeSpace;
typedef struct { PCodeSpace space;uint32_t cid; } PNotdefRange;
typedef struct {
    Map unicode, cids;Vec notdef;
    PCodeSpace spaces[64];
    size_t nspaces;
    int identity,vertical;
    unsigned text_encoding,unicode_collection;PPredefinedMap *predefined;
} PCMap;
typedef struct { Str text; uint32_t cid; } PMapping;
typedef struct PFontProgram PFontProgram;
typedef struct PFontReferenceCache PFontReferenceCache;
struct PFontProgram {
    FontFace face;
    Str family;
    Map glyphs,collection_faces;
    Map reference_labels;
    int reference_ready;
    int indexed,external;
    PFontProgram *system_face;
    int system_ready,system_gids;
    FontLabel *system_labels;
    int system_order;
    PFontReferenceCache *reference_cache;
};
typedef struct { unsigned code;Str name; } PFontName;
typedef struct {
    double font,dx,dy;unsigned generation;int valid;
#ifdef DS_UPSTREAM_FONTS
    double xunit,yunit;
#endif
} PInkGeometry;

/* Unicode evidence is independent of the decoded value. Outline recognizers
 * may suggest the same scalar as a supplied CMap; they are not interchangeable
 * evidence when reconciling fonts or overlapping semantic/drawing layers. */
enum {
    P_UNICODE_UNRESOLVED, P_UNICODE_DECLARED, P_UNICODE_ENCODING,
    P_UNICODE_PROGRAM, P_UNICODE_REFERENCE, P_UNICODE_LAYER,
    P_UNICODE_SHAPE,
    P_UNICODE_PRIVATE=7
};
static int p_unicode_authoritative(unsigned source) {
    return source>=P_UNICODE_DECLARED && source<=P_UNICODE_LAYER;
}
typedef struct {
    double box[4],advance_x,advance_y;
    uint32_t unicode;unsigned flags,source;
    int ready,ink,decoded;
    Str text;
} PType3Glyph;
typedef struct {
    Str text;
    double width;
    uint32_t unicode,cid;
    unsigned ready; /* Low bits: ready/bounded/space. High bits: metric generation. */
    unsigned shape_generation;
    double step,extent,scaled_width;
    unsigned source;
#ifdef DS_UPSTREAM_FONTS
    DS_FONT_CHARACTER upstream;
    double ink_box[4],ink_x,ink_y;
    unsigned ink_generation;
    uint32_t ink_utf8;unsigned ink_utf8_bytes;
#endif
} PCharacter;
#include "pdf_text_unicode.h"
/* Packed UTF-8 plus positioning, cached for the run-oriented decoder.
 * stamp's low bits describe regular UTF-8 length, whitespace, or fallback. */
typedef struct {
    double step,extent;uint32_t utf8,stamp;
#ifdef DS_UPSTREAM_FONTS
    double ink_box[4],width,spacing_width;uint32_t unicode,ink_generation;
#endif
} PTextCharacter;
typedef struct { FontLabel label;uint32_t gid; } PSimpleCharacter;
typedef struct PFont {
    PValue *dict;
#ifdef DS_UPSTREAM_FONTS
    void *upstream_font;
    struct PFont *upstream_shared;
    double ink_key[7];unsigned ink_generation;
    PInkGeometry ink_geometry;
    PValue **upstream_procedures;
    unsigned upstream_verify;
#endif
    PCMap cmap,encoding;
    uint32_t simple[256];
    Str *simple_names;
    int encoding_index,encoding_explicit,symbolic,truetype_pdf;
    unsigned descriptor_flags,first_char;
    int supplied_widths,binding_ready;
    PSimpleCharacter *binding;
    double simple_widths[256],default_width,space_width;
    double *widths;
    unsigned char *has_width;
    size_t width_count;
    double *vertical;
    unsigned char *has_vertical;
    size_t vertical_count;
    double default_vy,default_vadvance;
    double ascent,descent;
    unsigned flags;
    unsigned collection;
    int composite,vertical_mode,legacy_gbk;
    uint16_t *cid_to_gid;
    size_t cid_count;
    int cid_is_gid;
    unsigned fixed_bytes;
    PCharacter *characters[256];
    double shape_key[5];
    unsigned shape_generation,metrics_generation;
    PTextCharacter *text_characters[256];
    double text_key[6];
    unsigned text_generation;
    PValue *descriptor;
    PFontProgram *program;
    int metadata_ready,labels_indexed;
    int substitute,symbol_family;
    Vec unknown_names;
    PType3Glyph *type3_glyphs;
    FontTransform type3_matrix;
    PValue *type3_resources;
    int type3,type3_bound;
} PFont;
#ifdef DS_UPSTREAM_FONTS
/* Equivalent definitions share decoding and geometry, while PFont itself
 * remains the source resource identity used by text placement semantics. */
static inline PFont *p_upstream_cache(PFont *font) {
    return font->upstream_shared?font->upstream_shared:font;
}
#endif
static uint32_t p_utf16(Str,size_t *);
static PType3Glyph *p_type3_info(PDoc *,PFont *,uint32_t);
static void p_type3_resources(PDoc *,PFont *,PValue *);
static unsigned p_font_code_bytes(const PFont *font,uint32_t code) {
    size_t i;if(font->fixed_bytes)return font->fixed_bytes;
    for(i=0;i<font->encoding.nspaces;i++)if(code>=font->encoding.spaces[i].low && code<=font->encoding.spaces[i].high)return font->encoding.spaces[i].bytes;
    return code<256?1:code<65536?2:code<0x1000000?3:4;
}
static Str p_code_key(unsigned char key[5],uint32_t code,unsigned bytes) {
    key[0]=(unsigned char)bytes;key[1]=(unsigned char)(code>>24);key[2]=(unsigned char)(code>>16);key[3]=(unsigned char)(code>>8);key[4]=(unsigned char)code;
    return (Str){(char *)key,5};
}
static PMapping *p_mapping(Map *map,uint32_t code,unsigned bytes) {
    unsigned char key[5];PMapping *entry=ds_map_get(map,p_code_key(key,code,bytes));
    return entry || !bytes?entry:ds_map_get(map,p_code_key(key,code,0));
}
static uint32_t p_cmap_cid(PCMap *map,uint32_t code,unsigned bytes) {
    PMapping *mapping=map->cids.n?p_mapping(&map->cids,code,bytes):NULL;
    uint32_t cid;size_t i;if(mapping)return mapping->cid;
    if(map->predefined && p_predefined_lookup(map->predefined,code,bytes,0,&cid))return cid;
    for(i=map->notdef.n;i;i--) { PNotdefRange *range=(PNotdefRange *)map->notdef.p+i-1;if(range->space.bytes==bytes && code>=range->space.low && code<=range->space.high)return range->cid; }
    if(map->predefined && p_predefined_lookup(map->predefined,code,bytes,1,&cid))return cid;
    return map->predefined || map->cids.n || map->notdef.n?0:code;
}
static int p_map_char(PDoc *d,Map *map,uint32_t code,unsigned bytes,Str text,uint32_t cid) {
    unsigned char key[5]; PMapping *m=ds_alloc(&d->arena,sizeof(*m)); Str stored;
    if(map->n>=1048576) return p_error(d,"PDF font mapping count limit");
    if(!m) return p_error(d,"out of memory decoding PDF font");
    *m=(PMapping){text,cid}; stored=p_keep(d,p_code_key(key,code,bytes).p,5);
    return stored.p && ds_map_put(&d->arena,map,stored,m);
}
static uint32_t p_be(Str s) { uint32_t n=0;size_t i;for(i=0;i<s.n && i<4;i++) n=(n<<8)|(unsigned char)s.p[i];return n; }
static int p_cmap(PDoc *d,PValue *v,PCMap *map,int unicode,unsigned depth) {
    Str data; PLex l; PValue *token,*previous=NULL;int cacheable,mode;
    if(!v) return 1;
    if(depth>16) return p_error(d,"PDF CMap recursion limit");
    v=p_resolve(d,v); if(!v) return !d->failed;
    if(v->kind==P_NAME) {
        if(p_named(v,"Identity-H") || p_named(v,"Identity-V")) {
            map->identity=1;map->text_encoding=unicode?2:0;map->vertical=p_named(v,"Identity-V");
            map->spaces[0]=(PCodeSpace){0,65535,2};map->nspaces=1;return 1;
        }
        { const FontPredefinedCMap *definition;const PPredefinedMap *parent;size_t i;
          if(unicode) {
              static const char *const names[]={"Adobe-CNS1-UCS2","Adobe-GB1-UCS2","Adobe-Japan1-UCS2","Adobe-Korea1-UCS2"};
              for(i=0;i<4;i++)if(ds_is(v->str,names[i])) { map->unicode_collection=(unsigned)i+1;return 1; }
              if(ds_is(v->str,"Adobe-Identity-UCS") || ds_is(v->str,"Adobe-Identity-UCS2")) { map->text_encoding=2;return 1; }
          }
          definition=p_predefined_find(v->str);if(!definition)return p_error(d,"unknown predefined PDF CMap");
          map->predefined=p_predefined_load(d,definition,0);if(!map->predefined)return 0;
          map->vertical=definition->vertical;map->text_encoding=definition->encoding;
          if(unicode)map->unicode_collection=definition->collection;
          for(parent=map->predefined;parent;parent=parent->parent)if(parent->definition->space_count) {
              const FontPredefinedCMap *item=parent->definition;
              for(i=0;i<item->space_count;i++) { const FontCMapSpace *space=font_cmap_spaces+item->space_first+i;
                  if(map->nspaces==64)return p_error(d,"predefined CMap code-space limit");map->spaces[map->nspaces++]=(PCodeSpace){space->first,space->last,space->bytes};
              }break;
          }
          return 1;
        }
    }
    if(!v->has_stream) return p_error(d,"invalid PDF CMap");
    if(p_get(v,"UseCMap") && !p_cmap(d,p_get(v,"UseCMap"),map,unicode,depth+1)) return 0;
    data=p_stream(d,v);if(d->failed) return 0;
    mode=p_num(p_get(v,"WMode"),0)!=0;
    cacheable=!depth && !p_get(v,"UseCMap") && !map->nspaces && !map->unicode.n && !map->cids.n;
    if(cacheable) {
        PCMap *cached=ds_map_get(&d->cmaps[mode],data);
        if(cached) { *map=*cached;return 1; }
    }
    l=(PLex){d,&d->arena,data,0};
    while(!d->failed) {
        p_skip(&l);if(l.pos==data.n) break;
        token=p_value(&l,0); if(!token) break;
        if(token->kind==P_WORD) {
            int space=ds_is(token->str,"begincodespacerange"),bfchar=ds_is(token->str,"beginbfchar"),bfrange=ds_is(token->str,"beginbfrange");
            int ndchar=ds_is(token->str,"beginnotdefchar"),ndrange=ds_is(token->str,"beginnotdefrange");
            int cidchar=ds_is(token->str,"begincidchar") || ndchar,cidrange=ds_is(token->str,"begincidrange") || ndrange;
            if(space || bfchar || bfrange || cidchar || cidrange) {
                size_t count=p_size(previous,0),i; if(count>1048576) return p_error(d,"PDF CMap entry limit");
                for(i=0;i<count && !d->failed;i++) {
                    PValue *a=p_value(&l,0),*b=p_value(&l,0),*target=NULL; uint32_t low,high,k;unsigned bytes;
                    if(!a || !b || a->kind!=P_STRING || !a->str.n || a->str.n>4) return p_error(d,"invalid PDF CMap entry");
                    low=p_be(a->str);high=low;bytes=(unsigned)a->str.n;
                    if(space || bfrange || cidrange) {
                        if(b->kind!=P_STRING || b->str.n!=a->str.n) return p_error(d,"invalid PDF CMap range");
                        high=p_be(b->str);
                        if(high<low || high-low>1048576) return p_error(d,"PDF CMap range limit");
                    }
                    if(space) {
                        if(map->nspaces==64) return p_error(d,"PDF CMap code-space limit");
                        map->spaces[map->nspaces++]=(PCodeSpace){low,high,bytes};continue;
                    }
                    target=bfrange||cidrange?p_value(&l,0):b;
                    if(!target) return p_error(d,"missing PDF CMap target");
                    if(ndchar || ndrange) {
                        size_t cid=p_size(target,SIZE_MAX);PNotdefRange *range;if(cid>65535)return p_error(d,"invalid PDF notdef CID");
                        range=ds_push_uninit(&d->arena,&map->notdef,sizeof(*range));if(!range)return p_error(d,"out of memory reading notdef ranges");
                        *range=(PNotdefRange){{low,high,bytes},(uint32_t)cid};continue;
                    }
                    for(k=0;k<=high-low;k++) {
                        if(bfchar || bfrange) {
                            Str text={0};
                            if(target->kind==P_ARRAY) {
                                if(k>=target->count || target->items[k]->kind!=P_STRING) return p_error(d,"invalid PDF Unicode range array");
                                text=target->items[k]->str;
                            } else if(target->kind==P_STRING) {
                                if(k) {
                                    unsigned char *copy;size_t n=target->str.n;uint32_t carry=k;
                                    text=p_keep(d,target->str.p,n);if(!text.p) return 0;copy=(unsigned char *)text.p;
                                    while(n && carry) { unsigned sum=copy[--n]+(carry&255);copy[n]=(unsigned char)sum;carry=(carry>>8)+(sum>>8); }
                                } else text=target->str;
                            } else return p_error(d,"invalid PDF Unicode mapping");
                            if(!p_map_char(d,&map->unicode,low+k,bytes,text,0)) return 0;
                        } else {
                            size_t cid=p_size(target,SIZE_MAX);
                            if(cid>65535 || k>65535-cid) return p_error(d,"invalid PDF CID mapping");
                            if(!p_map_char(d,&map->cids,low+k,bytes,(Str){0},(uint32_t)cid+k)) return 0;
                        }
                    }
                }
            } else if(ds_is(token->str,"def") && previous && previous->kind==P_NUM) {
                /* WMode is also carried by the stream dictionary in many PDFs. */
            } else if(ds_is(token->str,"usecmap") && previous && previous->kind==P_NAME) {
                if(!p_cmap(d,previous,map,unicode,depth+1)) return 0;
            }
        } else if(p_named(token,"WMode")) {
            PValue *mode=p_value(&l,0);map->vertical=p_num(mode,0)!=0;
        }
        previous=token;
    }
    if(p_num(p_get(v,"WMode"),0)!=0) map->vertical=1;
    if(cacheable && !d->failed) {
        PCMap *cached=ds_alloc_uninit(&d->arena,sizeof(*cached));
        if(!cached || !ds_map_put(&d->arena,&d->cmaps[mode],data,cached)) return p_error(d,"out of memory caching PDF CMap");
        *cached=*map;
    }
    return !d->failed;
}
static size_t p_metric(Str name) {
    size_t lo=1,hi=sizeof(p_metrics)/sizeof(*p_metrics);
    while(lo<hi) {
        size_t mid=lo+(hi-lo)/2,n=strlen(p_metrics[mid].name);int cmp=memcmp(name.p,p_metrics[mid].name,name.n<n?name.n:n);
        if(!cmp) cmp=(name.n>n)-(name.n<n);
        if(!cmp) return mid;
        if(cmp>0) lo=mid+1;else hi=mid;
    }
    return 0;
}
static uint32_t p_collection_unicode(unsigned collection,uint32_t cid,Str *text) {
    const uint32_t *table;size_t count;uint32_t cp;
    switch(collection) {
        case 1:table=font_cid_CNS1;count=sizeof(font_cid_CNS1)/sizeof(*table);break;
        case 2:table=font_cid_GB1;count=sizeof(font_cid_GB1)/sizeof(*table);break;
        case 3:table=font_cid_Japan1;count=sizeof(font_cid_Japan1)/sizeof(*table);break;
        case 4:table=font_cid_Korea1;count=sizeof(font_cid_Korea1)/sizeof(*table);break;
        default:return 0;
    }
    if(cid>=count)return 0;cp=table[cid];
    if(cp&0x80000000u) { size_t offset=cp&0x7fffffffu;*text=(Str){(const char *)font_cid_sequences+offset+1,font_cid_sequences[offset]};return 0; }
    return cp;
}
static int p_font_encoding(PDoc *d,PFont *font,PValue *encoding,int base) {
    PValue *base_encoding=encoding,*diff=NULL;int selected=font->symbolic?-1:2;size_t i;
    uint16_t glyphs[256];
    if(encoding && encoding->kind==P_DICT) { base_encoding=p_field(d,encoding,"BaseEncoding");diff=p_field(d,encoding,"Differences"); }
    if(base==12) selected=3;else if(base==13) selected=4;
    if(base_encoding && base_encoding->kind==P_NAME && base!=12 && base!=13) {
        for(i=0;i<sizeof(p_encodings)/sizeof(*p_encodings);i++) if(ds_is(base_encoding->str,p_encodings[i])) { selected=(int)i;break; }
    }
    font->encoding_explicit=encoding!=NULL || base>=0;
    font->encoding_index=selected;
    if(font->type3 && !encoding)font->encoding_index=-1;
    /* SimpleFont::LoadPDFEncoding distinguishes the program's built-in map
     * from StandardEncoding. An unembedded built-in font defaults to WinAnsi;
     * a TrueType encoding dictionary without BaseEncoding uses Standard. */
    if(selected<0 && !p_get(font->descriptor,"FontFile") && !p_get(font->descriptor,"FontFile2") && !p_get(font->descriptor,"FontFile3"))font->encoding_index=0;
    if(font->encoding_index<0 && encoding && encoding->kind==P_DICT && font->truetype_pdf)font->encoding_index=2;
    memset(glyphs,0,sizeof(glyphs));if(font->encoding_index>=0)memcpy(glyphs,p_encoding_glyphs[font->encoding_index],sizeof(glyphs));
    if(diff && diff->kind==P_ARRAY) {
        size_t code=0;
        font->simple_names=ds_alloc(&d->arena,256*sizeof(Str));if(!font->simple_names)return 0;
        for(i=0;i<diff->count;i++) {
            PValue *item=p_resolve(d,diff->items[i]);
            if(item && item->kind==P_NUM) code=p_size(item,256);
            else if(item && item->kind==P_NAME && code<256) {
                size_t metric=p_metric(item->str); glyphs[code]=(uint16_t)metric;
                font->simple_names[code]=item->str;
                font->simple[code]=metric?p_metrics[metric].unicode:font_named_unicode((const unsigned char *)item->str.p,item->str.n);code++;
                if(font->type3 || (!metric && !font->simple[code-1])) {
                    PFontName *name=ds_push_uninit(&d->arena,&font->unknown_names,sizeof(*name));if(!name)return 0;
                    *name=(PFontName){(unsigned)(code-1),item->str};
                }
            }
        }
    }
    for(i=0;i<256;i++) {
        if(!font->simple[i] && font->encoding_index>=0 && (!font->simple_names || !font->simple_names[i].p))font->simple[i]=p_metrics[p_encoding_glyphs[font->encoding_index][i]].unicode;
        font->simple_widths[i]=base>=0?p_metrics[glyphs[i]].widths[base]:font->default_width;
    }
    return !d->failed;
}
static int p_font_widths(PDoc *d,PFont *f,PValue *dict,int vertical) {
    PValue *w=p_field(d,dict,vertical?"W2":"W");size_t i=0,limit=0,tuple=vertical?3:1;
    if(!w || w->kind!=P_ARRAY) return 1;
    /* CID widths are usually a small subset. Size the dense lookup to actual
     * codes instead of clearing 65,536 entries for every page's font resource. */
    while(i<w->count) {
        size_t first=p_size(p_resolve(d,w->items[i++]),65536),end;PValue *values;
        if(i==w->count || first>65535) return p_error(d,"invalid PDF font width range");
        values=p_resolve(d,w->items[i++]);if(!values) return p_error(d,"invalid PDF font widths");
        if(values->kind==P_ARRAY) {
            if(values->count%tuple || values->count/tuple>65536-first) return p_error(d,"invalid PDF font width array");
            end=first+values->count/tuple;
        } else {
            size_t last=p_size(values,65536);
            if(last<first || last>65535 || tuple>w->count-i) return p_error(d,"invalid PDF font width interval");
            end=last+1;i+=tuple;
        }
        if(end>limit) limit=end;
    }
    if(!limit) return !d->failed;
    i=0;
    if(vertical) {
        f->vertical_count=limit;
        f->vertical=ds_alloc(&d->arena,limit*3*sizeof(double));f->has_vertical=ds_alloc(&d->arena,limit);
        if(!f->vertical || !f->has_vertical) return p_error(d,"out of memory decoding vertical font");
    } else {
        f->width_count=limit;
        f->widths=ds_alloc(&d->arena,limit*sizeof(double));f->has_width=ds_alloc(&d->arena,limit);
        if(!f->widths || !f->has_width) return p_error(d,"out of memory decoding font widths");
    }
    while(i<w->count) {
        size_t first=p_size(p_resolve(d,w->items[i++]),65536),last,k,n=vertical?3:1;PValue *values;
        if(i==w->count || first>65535) return p_error(d,"invalid PDF font width range");
        values=p_resolve(d,w->items[i++]);if(!values) return p_error(d,"invalid PDF font widths");
        if(values->kind==P_ARRAY) {
            if(values->count%n || values->count/n>65536-first) return p_error(d,"invalid PDF font width array");
            for(k=0;k<values->count/n;k++) {
                size_t j;if(vertical) f->has_vertical[first+k]=1;else f->has_width[first+k]=1;
                for(j=0;j<n;j++) {
                    double width=p_num(p_resolve(d,values->items[k*n+j]),0);
                    if(vertical) f->vertical[(first+k)*3+j]=width;else f->widths[first+k]=width;
                }
            }
        } else {
            last=p_size(values,65536);
            if(last<first || last>65535 || n>w->count-i) return p_error(d,"invalid PDF font width interval");
            for(k=first;k<=last;k++) {
                size_t j;if(vertical) f->has_vertical[k]=1;else f->has_width[k]=1;
                for(j=0;j<n;j++) { double width=p_num(p_resolve(d,w->items[i+j]),0);if(vertical) f->vertical[k*3+j]=width;else f->widths[k]=width; }
            }
            i+=n;
        }
    }
    return !d->failed;
}
static PValue *p_optional_font_object(PDoc *d,PValue *value,Str *stream) {
    doc2struct_error local={{0}},*saved=d->error;PValue *resolved;
    if(stream)*stream=(Str){0};if(d->failed)return NULL;
    d->error=&local;resolved=p_resolve(d,value);
    if(!d->failed && resolved && stream)*stream=p_stream(d,resolved);
    d->error=saved;
    if(d->failed) {
        /* A malformed optional font program must not discard usable Unicode
         * mappings. Resource exhaustion remains a document-level failure. */
        if(d->arena.error[0] || strstr(local.message,"out of memory")) {
            if(saved)snprintf(saved->message,sizeof(saved->message),"%s",local.message);
        } else d->failed=0;
        return NULL;
    }
    return resolved;
}
#include "pdf_font_substitute.h"
#include "pdf_unicode_map.h"
#include "pdf_font_program.h"
#ifdef DS_UPSTREAM_FONTS
#include "pdf_upstream_fonts.h"
#endif
static double p_width(PFont *,uint32_t,uint32_t);
static PFont *p_font_read(PDoc *d,PValue *dict,Map *cache,int upstream) {
    unsigned char key[sizeof(dict)];Str lookup;PFont *f;PValue *base,*desc,*widths,*subtype,*fd;size_t i,first;int standard=-1;
    dict=p_resolve(d,dict);if(!dict || dict->kind!=P_DICT) { p_error(d,"missing PDF font resource");return NULL; }
    memcpy(key,&dict,sizeof(dict));lookup=(Str){(char *)key,sizeof(key)};
    f=ds_map_get(cache,lookup);if(f) return f;
    f=ds_alloc(&d->arena,sizeof(*f));if(!f) { p_error(d,"out of memory reading font");return NULL; }
    lookup=p_keep(d,key,sizeof(key));if(!lookup.p)return NULL;
    f->dict=dict;f->substitute=-1;f->default_width=500;f->space_width=250;f->ascent=800;f->descent=-200;f->default_vy=880;f->default_vadvance=-1000;f->descriptor_flags=32;
#ifdef DS_UPSTREAM_FONTS
    if(upstream) {
        if(!p_upstream_bind(d,f))return NULL;
        if(!ds_map_put(&d->arena,cache,lookup,f)) { p_error(d,"out of memory caching copied upstream font");return NULL; }
        return f;
    }
#else
    (void)upstream;
#endif
    base=p_field(d,dict,"BaseFont");subtype=p_field(d,dict,"Subtype");
    if(base && base->kind==P_NAME) {
        Str name=base->str; char lower[256];size_t n=name.n<255?name.n:255;
        if(name.n>7 && name.p[6]=='+') { name.p+=7;name.n-=7; }
        f->substitute=p_basefont_index(name,0);f->symbol_family=p_symbol_font_family(name);
        for(i=0;i<14;i++)if(ds_is(name,p_basefonts[i])) { standard=(int)i;break; }
        for(i=0;i<n;i++) lower[i]=(char)tolower((unsigned char)base->str.p[i]);lower[n]=0;
        if(strstr(lower,"bold") || strstr(lower,"black") || strstr(lower,"demi")) f->flags|=BOLD;
        if(strstr(lower,"italic") || strstr(lower,"oblique")) f->flags|=ITALIC;
    }
    f->composite=p_named(subtype,"Type0");f->type3=p_named(subtype,"Type3");f->truetype_pdf=p_named(subtype,"TrueType");fd=dict;
    if(f->truetype_pdf && base && base->str.n>=4 && !p_get(p_field(d,dict,"FontDescriptor"),"FontFile2")) {
        /* CPDF_Font::Create's legacy GBK TrueType compatibility path. These
         * are standard Chinese family names encoded in GBK, not file or
         * issuer signatures. Such fonts carry double-byte text without a
         * Type0 wrapper or an embedded TrueType program. */
        static const unsigned char families[][4]={{0xcb,0xce,0xcc,0xe5},{0xbf,0xac,0xcc,0xe5},{0xba,0xda,0xcc,0xe5},{0xb7,0xc2,0xcb,0xce},{0xd0,0xc2,0xcb,0xce}};
        for(i=0;i<sizeof(families)/sizeof(*families);i++)if(!memcmp(base->str.p,families[i],4)) { f->legacy_gbk=1;f->composite=1;break; }
    }
    if(f->type3) {
        PValue *matrix=p_field(d,dict,"FontMatrix");f->type3_matrix=(FontTransform){.001,0,0,.001,0,0};
        if(matrix && matrix->kind==P_ARRAY && matrix->count==6)f->type3_matrix=(FontTransform){p_num(matrix->items[0],0),p_num(matrix->items[1],0),p_num(matrix->items[2],0),p_num(matrix->items[3],0),p_num(matrix->items[4],0),p_num(matrix->items[5],0)};
    }
    if(f->composite) {
        PValue *system,*registry,*ordering;
        if(!f->legacy_gbk) {
            desc=p_field(d,dict,"DescendantFonts");
            if(!desc || desc->kind!=P_ARRAY || !desc->count || !(fd=p_resolve(d,desc->items[0]))) { p_error(d,"missing PDF descendant font");return NULL; }
        }
        system=p_field(d,fd,"CIDSystemInfo");registry=p_field(d,system,"Registry");ordering=p_field(d,system,"Ordering");
        if(registry && ordering && ds_is(registry->str,"Adobe")) {
            static const char *const collections[]={"CNS1","GB1","Japan1","Korea1","KR","Japan2"};
            for(i=0;i<6;i++)if(ds_is(ordering->str,collections[i]))f->collection=(unsigned)i+1;
        }
        if(f->legacy_gbk) {
            PValue map={0};map.kind=P_NAME;map.str=(Str){"GBK-EUC-H",9};f->collection=2;
            if(!p_cmap(d,&map,&f->encoding,0,0))return NULL;
        } else if(!p_cmap(d,p_get(dict,"Encoding"),&f->encoding,0,0)) return NULL;
        f->vertical_mode=f->encoding.vertical;
        if(!f->collection && f->encoding.predefined)f->collection=f->encoding.predefined->definition->collection;
        if(f->encoding.nspaces) {
            f->fixed_bytes=f->encoding.spaces[0].bytes;
            for(i=1;i<f->encoding.nspaces;i++) if(f->encoding.spaces[i].bytes!=f->fixed_bytes) { f->fixed_bytes=0;break; }
        }
    } else f->fixed_bytes=1;
    desc=p_field(d,fd,"FontDescriptor");
    f->descriptor=desc;
    if(desc) {
        unsigned flags=(unsigned)p_size(p_field(d,desc,"Flags"),32);f->descriptor_flags=flags;
        f->symbolic=(flags&4)!=0 && !(flags&32);
        f->ascent=p_num(p_field(d,desc,"Ascent"),800);f->descent=p_num(p_field(d,desc,"Descent"),-200);
        if(f->descent>10)f->descent=-f->descent;
        if(f->ascent<=f->descent) { f->ascent=800;f->descent=-200; }
        if((flags&64) || p_num(p_field(d,desc,"ItalicAngle"),0)!=0) f->flags|=ITALIC;
        if((flags&(1u<<18)) || p_num(p_field(d,desc,"FontWeight"),0)>=600) f->flags|=BOLD;
        f->default_width=p_num(p_field(d,desc,"MissingWidth"),0);
    }
    if(standard<0 && base && !f->composite && !f->type3)f->substitute=p_basefont_index(base->str,f->flags);
    if(f->composite) {
        PValue *map=p_field(d,fd,"CIDToGIDMap"),*dw2;
        f->cid_is_gid=p_named(map,"Identity");
        f->default_width=p_num(p_field(d,fd,"DW"),1000);
        if(!p_font_widths(d,f,fd,0) || !p_font_widths(d,f,fd,1)) return NULL;
        dw2=p_field(d,fd,"DW2");if(dw2 && dw2->kind==P_ARRAY && dw2->count>=2) { f->default_vy=p_num(dw2->items[0],880);f->default_vadvance=p_num(dw2->items[1],-1000); }
        if(map && map->has_stream) {
            Str data=p_stream(d,map);f->cid_count=data.n/2;if(f->cid_count>65536) f->cid_count=65536;
            f->cid_to_gid=ds_alloc(&d->arena,f->cid_count*sizeof(uint16_t));if(!f->cid_to_gid) return NULL;
            for(i=0;i<f->cid_count;i++) f->cid_to_gid[i]=font_u16((const unsigned char *)data.p+2*i);
        }
    } else {
        if(!p_font_encoding(d,f,p_field(d,dict,"Encoding"),standard)) return NULL;
        widths=p_field(d,dict,"Widths");first=p_size(p_field(d,dict,"FirstChar"),0);
        f->first_char=(unsigned)first;f->supplied_widths=standard>=0 || (widths && widths->kind==P_ARRAY);
        if(widths && widths->kind==P_ARRAY) for(i=0;i<widths->count && first+i<256;i++) f->simple_widths[first+i]=p_num(p_resolve(d,widths->items[i]),f->default_width);
    }
    if(p_get(dict,"ToUnicode") && !p_load_unicode_map(d,p_get(dict,"ToUnicode"),&f->cmap)) return NULL;
    if(!f->composite) {
        for(i=0;i<256;i++) if(f->simple[i]==32 && f->simple_widths[i]>0 &&
            (standard>=0 || (widths && widths->kind==P_ARRAY && i>=first && i-first<widths->count))) {
            /* A subset can omit the space entirely and use TJ word gaps.
             * MissingWidth describes an absent glyph, not the font's space.
             * Keep the space fallback unless an actual width was supplied. */
            f->space_width=f->simple_widths[i]*(f->type3?fabs(f->type3_matrix.a)*1000:1);break;
        }
    } else {
        for(i=0;i<f->cmap.unicode.cap;i++) {
            Entry *entry=f->cmap.unicode.entries+i;PMapping *m=entry->value;
            if(m && m->text.n==2 && m->text.p[0]==0 && m->text.p[1]==32 && entry->key.n==5) {
                uint32_t code=p_be((Str){entry->key.p+1,4});uint32_t cid=p_cmap_cid(&f->encoding,code,p_font_code_bytes(f,code));
                double width=p_width(f,code,cid);if(width>0) f->space_width=width;
                break;
            }
        }
    }
    /* Embedded/bundled metadata precedes optional matching platform fonts.
     * CIDs are never treated as Unicode. Unresolved glyphs emit U+FFFD. */
    f->descriptor=desc;
    if(f->composite && (p_get(desc,"FontFile2") || (!f->cmap.unicode.n &&
        (p_get(desc,"FontFile") || p_get(desc,"FontFile3")))) && !p_font_metadata(d,f,desc)) return NULL;
    if(!d->failed && !ds_map_put(&d->arena,cache,lookup,f))p_error(d,"out of memory caching PDF font");
    return d->failed?NULL:f;
}
static PFont *p_font(PDoc *d,PValue *dict) { return p_font_read(d,dict,&d->fonts,1); }
#ifdef DS_UPSTREAM_FONTS
/* Recovery reads encodings and embedded outlines independently. Its metadata
 * must never alter the backend's glyph selection, advances, or ink metrics. */
static PFont *p_font_recovery(PDoc *d,PValue *dict) { return p_font_read(d,dict,&d->recovery_fonts,0); }
#endif
static unsigned p_font_code(PFont *f,Str text,uint32_t *code) {
    /* CPDF_Font::GetNextChar is exactly one unsigned byte for simple fonts.
     * Composite fonts retain the upstream CMap decoder and its code spaces. */
    if(!text.n)return 0;
    if(!f->composite) { *code=(unsigned char)text.p[0];return 1; }
#ifdef DS_UPSTREAM_FONTS
    if(f->upstream_font) {
        /* CPDF_CMap::TwoBytes, including its zero-padded final short code.
         * Named Identity CMaps need neither a virtual call nor a font lock. */
        if(f->fixed_bytes==2) {
            *code=((uint32_t)(unsigned char)text.p[0]<<8)|(text.n>1?(unsigned char)text.p[1]:0);return text.n>1?2:1;
        }
        return (unsigned)p_upstream_api.next(f->upstream_font,text.p,text.n,code);
    }
#endif
    PCMap *map=f->composite?&f->encoding:&f->cmap;size_t i;unsigned n;
    if(f->encoding.identity && text.n>=2) { *code=((uint32_t)(unsigned char)text.p[0]<<8)|(unsigned char)text.p[1];return 2; }
    for(n=1;n<=4 && n<=text.n;n++) {
        uint32_t value=p_be((Str){text.p,n});
        for(i=0;i<map->nspaces;i++) if(map->spaces[i].bytes==n && value>=map->spaces[i].low && value<=map->spaces[i].high) { *code=value;return n; }
    }
    *code=0xfffd;return 0;
}
static uint32_t p_utf16(Str s,size_t *pos) {
    uint32_t cp,low;
    if(s.n-*pos<2) { *pos=s.n;return 0xfffd; }
    cp=font_u16((const unsigned char *)s.p+*pos);*pos+=2;
    if(cp>=0xd800 && cp<=0xdbff && s.n-*pos>=2) {
        low=font_u16((const unsigned char *)s.p+*pos);
        if(low>=0xdc00 && low<=0xdfff) { *pos+=2;return 0x10000+((cp-0xd800)<<10)+low-0xdc00; }
    }
    return cp>=0xd800 && cp<=0xdfff?0xfffd:cp;
}
/* PDF text strings are distinct from font character strings and ToUnicode's
 * UTF-16BE destinations. Follow PDF_DecodeText, including PDF 2.0 UTF-8 and
 * language escape regions; never pass these bytes through a font encoding. */
typedef struct { Str bytes;size_t at;unsigned encoding;const char *ligature; } PTextString;
static PTextString p_text_string(Str bytes) {
    PTextString s={bytes,0,0};const unsigned char *p=(const unsigned char *)bytes.p;
    if(bytes.n>=2 && p[0]==0xfe && p[1]==0xff) { s.at=2;s.encoding=1; }
    else if(bytes.n>=2 && p[0]==0xff && p[1]==0xfe) { s.at=2;s.encoding=2; }
    else if(bytes.n>=3 && p[0]==0xef && p[1]==0xbb && p[2]==0xbf) { s.at=3;s.encoding=3; }
    return s;
}
static int p_text_string_unit(PTextString *s,uint32_t *cp) {
    if(s->at>=s->bytes.n)return 0;
    if(s->encoding==1)*cp=p_utf16(s->bytes,&s->at);
    else if(s->encoding==2) {
        const unsigned char *p=(const unsigned char *)s->bytes.p;uint32_t low;
        if(s->bytes.n-s->at<2) { s->at=s->bytes.n;*cp=0xfffd;return 1; }
        *cp=p[s->at]+((uint32_t)p[s->at+1]<<8);s->at+=2;
        if(*cp>=0xd800 && *cp<=0xdbff && s->bytes.n-s->at>=2) {
            low=p[s->at]+((uint32_t)p[s->at+1]<<8);
            if(low>=0xdc00 && low<=0xdfff) { *cp=0x10000+((*cp-0xd800)<<10)+low-0xdc00;s->at+=2; }
        }
        if(*cp>=0xd800 && *cp<=0xdfff)*cp=0xfffd;
    } else if(s->encoding==3) { size_t count;*cp=ds_utf8(s->bytes.p+s->at,s->bytes.n-s->at,&count);s->at+=count?count:1; }
    else *cp=p_metrics[p_encoding_glyphs[5][(unsigned char)s->bytes.p[s->at++]]].unicode;
    return 1;
}
static int p_text_string_next(PTextString *s,uint32_t *cp) {
    if(s->ligature && *s->ligature) { *cp=(unsigned char)*s->ligature++;return 1; }
    while(p_text_string_unit(s,cp)) {
        if(s->encoding && *cp==0x1b) { while(p_text_string_unit(s,cp) && *cp!=0x1b) {}continue; }
        s->ligature=p_text_ligature(*cp);
        if(s->ligature)*cp=(unsigned char)*s->ligature++;
        return 1;
    }
    return 0;
}
static double p_width(PFont *f,uint32_t code,uint32_t cid) {
    if(f->legacy_gbk && code<128)return code>=32 && code<127?500:0;
    if(!f->composite) return code<256?f->simple_widths[code]:f->default_width;
    return cid<f->width_count && f->has_width && f->has_width[cid]?f->widths[cid]:f->default_width;
}
static int p_character(PDoc *d,PFont *f,uint32_t code,unsigned bytes,PCharacter *result) {
#ifdef DS_UPSTREAM_FONTS
    if(f->upstream_font)return p_upstream_character(d,f,code,result);
#endif
    PCharacter *cached=NULL;PMapping *mapping;uint32_t unicode=0,cid;Str text={0};FontLabel declared={0},program_private={0};int mapped=0;unsigned source=P_UNICODE_UNRESOLVED;
    if(code<65536 && bytes==f->fixed_bytes) {
        PCharacter **page=f->characters+(code>>8);
        if(!*page) { *page=ds_alloc(&d->arena,256*sizeof(**page));if(!*page)return p_error(d,"out of memory decoding PDF characters"); }
        cached=*page+(code&255);if(cached->ready) { *result=*cached;return 1; }
    }
    if(!f->composite && !f->type3 && !p_bind_simple(d,f))return 0;
    cid=p_cmap_cid(&f->encoding,code,bytes);
    mapping=p_mapping(&f->cmap.unicode,code,bytes);
    if(mapping) {
        Str value=mapping->text;size_t at=0;
        if(value.n>=2 && font_u16((const unsigned char *)value.p)==0xfeff) { value.p+=2;value.n-=2; }
        if(value.n==1)declared.scalar=(unsigned char)value.p[0];
        else if(value.n) { declared.scalar=p_utf16(value,&at);if(at!=value.n) { declared.scalar=0;declared.text=value; } }
        /* PDFium uses an explicit ToUnicode value before the program's
         * encoding. A private-use value is supplied information too; outline
         * classifiers cannot invalidate a CMap or replace its aliases. */
        {
            int valid=mapping->text.n>=2,private_use=font_unicode_private(declared.scalar);size_t i=0;
            if(declared.text.p)while(i<declared.text.n) {
                uint32_t cp=p_utf16(declared.text,&i);if(cp==0xfffd)valid=0;if(font_unicode_private(cp))private_use=1;
            } else if(declared.scalar==0xfffd)valid=0;
            if(valid) {
            unicode=declared.scalar;text=declared.text;mapped=1;
            source=private_use?P_UNICODE_PRIVATE:P_UNICODE_DECLARED;
            }
        }
    }
    if(!mapped && !mapping) {
        FontLabel label={0};
        if(f->cmap.text_encoding)label.scalar=p_encoding_unicode(f->cmap.text_encoding,code,bytes);
        else if(f->cmap.unicode_collection)label.scalar=p_collection_unicode(f->cmap.unicode_collection,p_cmap_cid(&f->cmap,code,bytes),&label.text);
        if(p_label_semantic(label)) { unicode=label.scalar;text=label.text;mapped=1;source=P_UNICODE_ENCODING; }
    }
    if(!mapped && f->composite && f->encoding.text_encoding) {
        unicode=p_encoding_unicode(f->encoding.text_encoding,code,bytes);if(unicode) { mapped=1;source=P_UNICODE_ENCODING; }
    }
    if(!mapped && !f->composite && code<256) {
        FontLabel label={0};Str name=p_simple_name(f,code);
        if(!f->type3)label=f->binding[code].label;
        else {
            if(name.p)label=font_name_label(&d->arena,name);
            if(!label.scalar && !label.text.p && f->encoding_index>=0)label.scalar=f->simple[code];
        }
        if(p_label_semantic(label)) { unicode=label.scalar;text=label.text;mapped=1;source=P_UNICODE_ENCODING; }
        else if(font_unicode_private(label.scalar))program_private=label;
        if(!mapped && f->type3) {
            PType3Glyph *glyph=p_type3_info(d,f,code);if(!glyph)return 0;
            if(glyph->unicode || glyph->text.p) { unicode=glyph->unicode;text=glyph->text;mapped=1;source=glyph->source?glyph->source:P_UNICODE_PROGRAM; }
            else if(glyph->decoded && !glyph->ink) { unicode=glyph->advance_x>0?32:0;mapped=1;source=P_UNICODE_PROGRAM; }
        }
    }
    if(!mapped && f->composite && f->collection) {
        unicode=p_collection_unicode(f->collection,cid,&text);if(unicode || text.p) { mapped=1;source=P_UNICODE_ENCODING; }
    }
    if(!mapped && !f->type3) {
        size_t gid=p_font_gid(d,f,code,cid,declared.scalar);PFontGlyph *glyph;FontLabel label={0};
        if(d->failed)return 0;
        if(f->program && gid) {
            label=font_face_label(&f->program->face,gid);
            if(font_unicode_private(label.scalar))program_private=label;
            if(p_label_semantic(label)) { unicode=label.scalar;text=label.text;mapped=1;source=P_UNICODE_PROGRAM; }
            else {
                glyph=p_program_glyph(d,f->program,gid,NULL);if(d->failed)return 0;
                if(glyph && glyph->status==1) { unicode=p_width(f,code,cid)>0?32:0;mapped=1;source=P_UNICODE_PROGRAM; }
                else {
                    label=p_program_label(d,f,gid);if(d->failed)return 0;
                    if(label.scalar || label.text.p) {
                        unicode=label.scalar;text=label.text;mapped=1;
                        source=glyph && (glyph->source==P_GLYPH_DOCUMENT || glyph->source==P_GLYPH_VERIFIED_PROGRAM)?P_UNICODE_REFERENCE:P_UNICODE_PROGRAM;
                    }
                }
            }
        }
    }
    /* Preserve an explicit private-use value when no semantic glyph label can
     * be established. Its provenance is different from a guessed Unicode. */
    if(!mapped && (font_unicode_private(declared.scalar) || declared.text.p)) { unicode=declared.scalar;text=declared.text;mapped=1;source=P_UNICODE_PRIVATE; }
    if(!mapped && font_unicode_private(program_private.scalar)) { unicode=program_private.scalar;text=program_private.text;mapped=1;source=P_UNICODE_PRIVATE; }
    if(unicode&0x80000000u) {
        unsigned char bytes[3]={0};size_t i,n=0;char *out;
        for(i=0;i<3;i++) { unsigned c=(unicode>>(16-8*i))&255;if(c)bytes[n++]=(unsigned char)c; }
        out=ds_alloc_uninit(&d->arena,n*2);if(!out)return p_error(d,"out of memory decoding font ligature");
        for(i=0;i<n;i++) { out[2*i]=0;out[2*i+1]=(char)bytes[i]; }
        text=(Str){out,n*2};unicode=0;mapped=1;
    }
    unicode=unicode||mapped?unicode:0xfffd;
    *result=(PCharacter){text,p_width(f,code,cid),unicode,cid,1u|(p_space(unicode)?4u:0u)};
    result->source=source;
    if(!p_character_normalize(d,result))return 0;
    if(cached) *cached=*result;
    return 1;
}
/* Return the stored entry after a cache miss, so all text representations reuse
 * its decoded character and metrics. Variable-width codes use caller storage. */
static inline PCharacter *p_cached_character(PDoc *doc,PFont *font,uint32_t code,unsigned bytes,PCharacter *temporary) {
    int cacheable=code<65536 && bytes==font->fixed_bytes;PFont *owner=font;
#ifdef DS_UPSTREAM_FONTS
    if(font->upstream_font) { cacheable=code<65536;owner=p_upstream_cache(font); }
#endif
    PCharacter *page=cacheable?owner->characters[code>>8]:NULL;
    if(page && page[code&255].ready)return page+(code&255);
    if(!p_character(doc,font,code,bytes,temporary))return NULL;
    page=cacheable?owner->characters[code>>8]:NULL;
    return page?page+(code&255):temporary;
}

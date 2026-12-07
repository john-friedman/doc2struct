/* Predefined PDF encodings share the embedded CMap lookup path. Range data is
 * immutable and compressed in the binary; a document inflates only maps it uses. */
#include "pdf_predefined_cmaps.h"
typedef struct PPredefinedMap PPredefinedMap;
struct PPredefinedMap { const FontPredefinedCMap *definition;Str ranges;PPredefinedMap *parent; };
static const FontPredefinedCMap *p_predefined_find(Str name) {
    size_t lo=0,hi=sizeof(font_predefined_cmaps)/sizeof(*font_predefined_cmaps);
    while(lo<hi) {
        size_t mid=lo+(hi-lo)/2,n=strlen(font_predefined_cmaps[mid].name);int cmp=memcmp(name.p,font_predefined_cmaps[mid].name,name.n<n?name.n:n);
        if(!cmp)cmp=(name.n>n)-(name.n<n);if(!cmp)return font_predefined_cmaps+mid;if(cmp>0)lo=mid+1;else hi=mid;
    }return NULL;
}
static PPredefinedMap *p_predefined_load(PDoc *doc,const FontPredefinedCMap *definition,unsigned depth) {
    Str name={definition->name,strlen(definition->name)};PPredefinedMap *map=ds_map_get(&doc->predefined_cmaps,name);Arena *saved;
    if(map)return map;if(depth>16)return p_error(doc,"predefined CMap parent limit"),NULL;
    map=ds_alloc(&doc->arena,sizeof(*map));if(!map)return p_error(doc,"out of memory loading predefined CMap"),NULL;map->definition=definition;
    if(definition->count) {
        saved=doc->stream_arena;doc->stream_arena=NULL;
        map->ranges=p_inflate(doc,(Str){(const char *)font_cmap_ranges+definition->offset,definition->size});doc->stream_arena=saved;
        if(doc->failed || map->ranges.n!=12*(size_t)definition->count)return p_error(doc,"invalid built-in CMap ranges"),NULL;
    }
    if(definition->parent>=0) { map->parent=p_predefined_load(doc,font_predefined_cmaps+definition->parent,depth+1);if(!map->parent)return NULL; }
    if(!ds_map_put(&doc->arena,&doc->predefined_cmaps,name,map))return p_error(doc,"out of memory caching predefined CMap"),NULL;return map;
}
static int p_predefined_lookup(const PPredefinedMap *map,uint32_t code,unsigned bytes,unsigned constant,uint32_t *cid) {
    const PPredefinedMap *current;
    for(current=map;current;current=current->parent) {
        size_t lo=0,hi=current->definition->count;uint64_t wanted=((uint64_t)(bytes*2+constant)<<32)|code;const unsigned char *p;uint32_t tag,first;
        while(lo<hi) {
            size_t mid=lo+(hi-lo)/2;uint64_t key;p=(const unsigned char *)current->ranges.p+12*mid;tag=font_u32(p+8);
            key=((uint64_t)(((tag>>16)&255)*2+(tag>>24))<<32)|font_u32(p);if(key<=wanted)lo=mid+1;else hi=mid;
        }
        if(!lo)continue;p=(const unsigned char *)current->ranges.p+12*(lo-1);tag=font_u32(p+8);first=font_u32(p);
        if(((tag>>16)&255)==bytes && (tag>>24)==constant && code>=first && code<=font_u32(p+4)) { *cid=(tag&65535)+(constant?0:code-first);return 1; }
    }return 0;
}
static uint32_t p_predefined_cid(const PPredefinedMap *map,uint32_t code,unsigned bytes) {
    uint32_t cid=0;if(p_predefined_lookup(map,code,bytes,0,&cid))return cid;p_predefined_lookup(map,code,bytes,1,&cid);return cid;
}
static uint32_t p_encoding_unicode(unsigned encoding,uint32_t code,unsigned bytes) {
    if(encoding<1 || encoding>3 || bytes<1 || bytes>4)return 0;
    if(encoding==2 && bytes==4) {
        uint32_t high=code>>16,low=code&65535;if(high<0xd800 || high>0xdbff || low<0xdc00 || low>0xdfff)return 0;
        return 0x10000+((high-0xd800)<<10)+low-0xdc00;
    }
    if(encoding==3) {
        unsigned i,first=(code>>(8*(bytes-1)))&255,needed=first<128?1:(first&224)==192?2:(first&240)==224?3:(first&248)==240?4:0;uint32_t value;
        if(!needed || needed!=bytes)return 0;value=first&((1u<<(8-needed-(needed>1)))-1);
        for(i=1;i<bytes;i++) { unsigned c=(code>>(8*(bytes-i-1)))&255;if((c&192)!=128)return 0;value=(value<<6)|(c&63); }
        if((bytes==2 && value<128) || (bytes==3 && value<2048) || (bytes==4 && value<65536))return 0;code=value;
    }
    return font_unicode_scalar(code)?code:0;
}

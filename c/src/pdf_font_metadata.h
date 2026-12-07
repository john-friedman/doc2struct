/* Bounded readers for exact font metadata. Glyph IDs are never Unicode values. */
#include "pdf_font_encodings.h"
static const FontAGL *font_agl_lookup(const unsigned char *name,size_t length) {
    size_t lo=0,hi=sizeof(font_agl)/sizeof(*font_agl);
    while(lo<hi) {
        size_t mid=lo+(hi-lo)/2,n=font_agl[mid].length;int cmp=memcmp(name,font_agl[mid].name,length<n?length:n);
        if(!cmp)cmp=(length>n)-(length<n);if(!cmp)return font_agl+mid;if(cmp>0)lo=mid+1;else hi=mid;
    }
    return NULL;
}
static uint32_t font_named_unicode(const unsigned char *name,size_t length) {
    size_t i;
    uint32_t cp=0;
    for (i=0;i<length;i++) if (name[i]=='.') { length=i; break; }
    /* Adobe's legacy glyph name is absent from the smaller AGLFN table. */
    if(length==12 && !memcmp(name,"nobreakspace",12))return 0xa0;
    if(length==2 && name[0]=='f' && (name[1]=='f' || name[1]=='i' || name[1]=='l'))return name[1]=='f'?0xfb00:name[1]=='i'?0xfb01:0xfb02;
    if(length==3 && name[0]=='f' && name[1]=='f' && (name[2]=='i' || name[2]=='l'))return name[2]=='i'?0xfb03:0xfb04;
    /* AGL ligature names carry text even when the font's cmap was subset away.
     * Keep the existing compact representation for at most three ASCII chars. */
    for(i=0;i<length;i++)if(name[i]=='_') {
        size_t start=0,n=0,j;uint32_t packed=0;
        for(j=0;j<=length;j++)if(j==length || name[j]=='_') {
            uint32_t part;if(n==3 || j==start)return 0;part=font_named_unicode(name+start,j-start);
            if(!((part>='A' && part<='Z') || (part>='a' && part<='z')))return 0;
            packed|=part<<(16-8*n++);start=j+1;
        }
        return 0x80000000u|packed;
    }
    if (length==1 && ((name[0]>='A' && name[0]<='Z') || (name[0]>='a' && name[0]<='z'))) return name[0];
    if (length==7 && !memcmp(name,"uni",3)) { name+=3; length=4; }
    else if (length>=5 && length<=7 && name[0]=='u') { name++; length--; }
    else {
        { const FontAGL *entry=font_agl_lookup(name,length);
          if(entry && entry->count==1)return font_agl_values[entry->first];
          if(entry && entry->count<=3) {
              uint32_t packed=0;for(i=0;i<entry->count;i++) { uint32_t c=font_agl_values[entry->first+i];if(c<32 || c>126)return 0;packed|=c<<(16-8*i); }
              return 0x80000000u|packed;
          }
        }
        return 0;
    }
    for (i=0;i<length;i++) {
        unsigned c=name[i],digit=c>='0'&&c<='9'?c-'0':c>='A'&&c<='F'?c-'A'+10:c>='a'&&c<='f'?c-'a'+10:16;
        if (digit==16) return 0;
        cp=(cp<<4)|digit;
    }
    return cp && cp<=0x10ffff && !(cp>=0xd800 && cp<=0xdfff)?cp:0;
}
static const unsigned char *font_table_at(const unsigned char *data,size_t size,size_t directory,const char *tag,size_t *length) {
    size_t n,i;
    if(directory>size || size-directory<12)return NULL;
    n=font_u16(data+directory+4);if(n>(size-directory-12)/16)return NULL;
    for (i=0;i<n;i++) {
        const unsigned char *p=data+directory+12+i*16;
        size_t offset,len;
        if (memcmp(p,tag,4)) continue;
        offset=font_u32(p+8);len=font_u32(p+12);
        if (offset>size || len>size-offset) return NULL;
        *length=len;return data+offset;
    }
    return NULL;
}
static const unsigned char *font_table(const unsigned char *data,size_t size,const char *tag,size_t *length) {
    size_t directory=0;if(size>=16 && !memcmp(data,"ttcf",4)) { if(!font_u32(data+8))return NULL;directory=font_u32(data+12); }
    return font_table_at(data,size,directory,tag,length);
}
#include "pdf_font_sfnt.h"

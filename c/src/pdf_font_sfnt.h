/* sfnt character maps are mappings to glyph IDs, not Unicode labels on glyph
 * indices. Select one Unicode map; keep legacy/symbol maps separate. */
typedef struct { const unsigned char *data;size_t size;unsigned format,platform,encoding,flags; } FontCmap;

static int font_unicode_scalar(uint32_t cp) { return cp<=0x10ffff && !(cp>=0xd800 && cp<=0xdfff); }
static int font_unicode_private(uint32_t cp) { return (cp>=0xe000 && cp<=0xf8ff) || (cp>=0xf0000 && cp<=0xffffd) || (cp>=0x100000 && cp<=0x10fffd); }
static int font_cmap_valid(FontCmap *map) {
    const unsigned char *p=map->data;size_t n=map->size,i,count,header;
    if(map->format==4) {
        unsigned previous_start=0,previous_end=0;count=font_u16(p+6)/2;
        if(!count || count>(n-16)/8)return 0;
        for(i=0;i<count;i++) {
            unsigned end=font_u16(p+14+2*i),start=font_u16(p+16+2*count+2*i);
            if(start>end)return 0;
            if(i && start<=previous_end)map->flags|=previous_start>start || previous_end>end?2:1;
            previous_start=start;previous_end=end;
        }
    } else if(map->format==2) {
        size_t maximum=0;
        for(i=0;i<256;i++) { size_t key=font_u16(p+6+2*i)&~(size_t)7;if(key>maximum)maximum=key; }
        if(maximum>n-526)return 0;
    } else if(map->format==6 || map->format==10) {
        header=map->format==6?10:20;count=map->format==6?font_u16(p+8):font_u32(p+16);
        if(count>(n-header)/2)return 0;
    } else if(map->format==8 || map->format==12 || map->format==13) {
        uint32_t previous=0;header=map->format==8?8208:16;count=font_u32(p+header-4);
        if(count>(n-header)/12)return 0;
        for(i=0;i<count;i++) {
            uint32_t start=font_u32(p+header+12*i),end=font_u32(p+header+12*i+4);
            if(start>end || (i && start<=previous))return 0;previous=end;
        }
    }
    return 1;
}

static FontCmap font_cmap_select(const unsigned char *data,size_t size,int kind) {
    FontCmap best={0};size_t bytes=0,i,count;int score=-1;
    const unsigned char *table=font_table(data,size,"cmap",&bytes);
    if(!table || bytes<4)return best;count=font_u16(table+2);
    if(count>(bytes-4)/8)return best;
    for(i=0;i<count;i++) {
        const unsigned char *entry=table+4+i*8,*p;size_t offset=font_u32(entry+4),length;int priority;
        unsigned platform=font_u16(entry),encoding=font_u16(entry+2),format;FontCmap candidate;
        if(kind==0 && !(platform==0 || (platform==3 && (encoding==1 || encoding==10))))continue;
        if(kind==1 && !(platform==3 && encoding==0))continue;
        if(kind==2 && !(platform==1 && encoding==0))continue;
        if(kind==3 && !(platform==3 && encoding==1))continue;
        if(kind>=5 && kind<=9 && !(platform==3 && encoding==(unsigned)(kind-3)))continue;
        if(kind==10 && platform!=0 && platform!=3)continue;
        if(kind==11 && platform!=1)continue;
        if(kind==12 && !(platform==0 || (platform==3 && (encoding==1 || encoding==10))))continue;
        if(offset>bytes || bytes-offset<4)continue;p=table+offset;format=font_u16(p);
        if(format==14 || !(format==0 || format==2 || format==4 || format==6 || format==8 || format==10 || format==12 || format==13))continue;
        if(format>=8) { if(bytes-offset<8)continue;length=font_u32(p+4); }
        else length=font_u16(p+2);
        /* FreeType repairs format-4 length against the containing cmap. */
        if(format==4)length=bytes-offset;
        if(length<(format==0?262u:format==2?526u:format==4?16u:format==6?10u:format==8?8208u:format==10?20u:16u) || length>bytes-offset)continue;
        candidate=(FontCmap){p,length,format,platform,encoding};if(!font_cmap_valid(&candidate))continue;
        /* FreeType's Unicode selection searches backwards, preferring the
         * UCS-4 platform/encoding records, rather than ranking table formats.
         * PDFium's explicit (3,1)/(3,0)/(1,0) selection uses the first record. */
        priority=((platform==3 && encoding==10) || (platform==0 && encoding==4) ||
                  (platform==0 && encoding==6 && format==13))?1:0;
        if(kind!=0) { best=candidate;break; }
        if(priority>=score) { best=candidate;score=priority; }
    }
    return best;
}
static uint32_t font_cmap_glyph(FontCmap map,uint32_t cp) {
    const unsigned char *p=map.data;size_t n=map.size,first,count,lo,hi,offset;
    if(!p)return 0;
    switch(map.format) {
    case 0:return n>=262 && cp<256?p[6+cp]:0;
    case 2: {
        size_t key,sub,low=cp&255;unsigned delta,range;
        if(cp>65535 || n<526)return 0;
        if(cp<256 && font_u16(p+6+2*cp))return 0;
        key=font_u16(p+6+2*(cp>>8))&~(size_t)7;if(cp>255 && !key)return 0;
        sub=518+key;if(sub>n || n-sub<8)return 0;
        first=font_u16(p+sub);count=font_u16(p+sub+2);delta=font_u16(p+sub+4);range=font_u16(p+sub+6);
        if(!range || low<first || low-first>=count)return 0;offset=sub+6+range+2*(low-first);
        if(offset>n || n-offset<2)return 0;count=font_u16(p+offset);return count?(count+delta)&65535:0;
    }
    case 4: {
        unsigned end,start,delta,range;
        if(cp>65535 || n<16)return 0;count=font_u16(p+6)/2;
        if(!count || count>(n-16)/8)return 0;lo=0;hi=count;
        if(map.flags) {
            /* Overlapping/unsorted tables use the first active containing
             * segment; binary search requires established ordering. */
            for(lo=0;lo<count;lo++) {
                unsigned a=font_u16(p+16+2*count+2*lo),b=font_u16(p+14+2*lo);
                if(cp>=a && cp<=b && font_u16(p+16+6*count+2*lo)!=65535)break;
                if((map.flags&2) && cp<a)return 0;
            }
        } else while(lo<hi) { size_t mid=lo+(hi-lo)/2;if(font_u16(p+14+2*mid)<cp)lo=mid+1;else hi=mid; }
        if(lo==count)return 0;end=font_u16(p+14+2*lo);start=font_u16(p+16+2*count+2*lo);
        if(cp<start || cp>end)return 0;delta=font_u16(p+16+4*count+2*lo);range=font_u16(p+16+6*count+2*lo);
        if(!range)return (cp+delta)&65535;
        offset=16+6*count+2*lo+range+2*(cp-start);if(offset>n || n-offset<2)return 0;
        count=font_u16(p+offset);return count?(count+delta)&65535:0;
    }
    case 6:case 10: {
        size_t header=map.format==6?10:20;
        if(n<header)return 0;first=map.format==6?font_u16(p+6):font_u32(p+12);count=map.format==6?font_u16(p+8):font_u32(p+16);
        if(count>(n-header)/2 || cp<first || cp-first>=count)return 0;
        return font_u16(p+header+2*(cp-first));
    }
    case 8:case 12:case 13: {
        size_t header=map.format==8?8208:16;uint32_t start,end,gid,code=cp;
        if(n<header)return 0;count=font_u32(p+header-4);if(count>(n-header)/12)return 0;
        if(map.format==8) {
            unsigned high=cp>65535?0xd800+((cp-0x10000)>>10):cp;
            if(cp>0x10ffff || (!!(p[12+high/8]&(128u>>(high%8)))!=(cp>65535)))return 0;
            if(cp>65535)code=(high<<16)|(0xdc00+((cp-0x10000)&1023));
        }
        lo=0;hi=count;
        while(lo<hi) { size_t mid=lo+(hi-lo)/2;if(font_u32(p+header+12*mid+4)<code)lo=mid+1;else hi=mid; }
        if(lo==count)return 0;p+=header+12*lo;start=font_u32(p);end=font_u32(p+4);gid=font_u32(p+8);
        if(code<start || code>end || (map.format!=13 && code-start>UINT32_MAX-gid))return 0;
        return map.format==13?gid:gid+code-start;
    }
    default:return 0;
    }
}
static void font_cmap_label(uint32_t *unicode,size_t glyphs,uint32_t gid,uint32_t cp) {
    if(!gid || gid>=glyphs || cp<32 || cp==0xfffd || !font_unicode_scalar(cp))return;
    if(!unicode[gid] || (font_unicode_private(unicode[gid]) && !font_unicode_private(cp)) || (cp<127 && unicode[gid]>=127))unicode[gid]=cp;
}
static void font_metadata_cmap(const unsigned char *data,size_t size,uint32_t *unicode,size_t glyphs) {
    FontCmap map=font_cmap_select(data,size,0);const unsigned char *p=map.data;size_t i,j,count,budget=1048576;
    if(!p)return;
    if(map.format==4 && map.size>=16) {
        count=font_u16(p+6)/2;if(!count || count>(map.size-16)/8)return;
        for(i=0;i<count;i++) {
            uint32_t first=font_u16(p+16+2*count+2*i),last=font_u16(p+14+2*i),cp;
            if(last<first)continue;
            for(cp=first;cp<=last && budget;cp++,budget--)font_cmap_label(unicode,glyphs,font_cmap_glyph(map,cp),cp);
        }
    } else if((map.format==12 || map.format==13) && map.size>=16) {
        count=font_u32(p+12);if(count>(map.size-16)/12)return;
        for(i=0;i<count;i++) {
            const unsigned char *g=p+16+12*i;uint32_t first=font_u32(g),last=font_u32(g+4),gid=font_u32(g+8);
            if(first>last || last>0x10ffff || gid>=glyphs || (map.format==13 && first!=last))continue;
            for(j=0;j<=last-first && j<glyphs-gid && budget;j++,budget--)font_cmap_label(unicode,glyphs,gid+(uint32_t)j,first+(uint32_t)j);
        }
    } else {
        uint32_t first=0,last=map.format==8?0x10ffff:map.format==0?255:65535,cp;
        if(map.format==6 && map.size>=10) { first=font_u16(p+6);last=first+font_u16(p+8);if(last)last--; }
        if(map.format==10 && map.size>=20) { first=font_u32(p+12);count=font_u32(p+16);if(count>0x110000 || first>0x110000-count)return;last=first+(uint32_t)count;if(last)last--; }
        for(cp=first;cp<=last && budget;cp++,budget--)font_cmap_label(unicode,glyphs,font_cmap_glyph(map,cp),cp);
    }
}

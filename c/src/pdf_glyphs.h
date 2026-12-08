/* Bounded TrueType outline identities. Coordinates, contour starts, implicit
 * quadratic midpoints and redundant line points are canonicalized before
 * hashing. No rasterization, system fonts, or word-level substitutions. */
#ifdef PDF_FONT_DIAGNOSTICS
#include "pdf_glyph_fingerprints.h"
#endif
typedef struct {
    const unsigned char *glyf,*loca,*hmtx;
    size_t glyf_size,loca_size,hmtx_size,glyphs,metrics;
    unsigned units,long_loca;
} FontOutlines;
typedef struct { double x,y;unsigned on; } FontRawPoint;
typedef struct { int32_t x,y;unsigned on; } FontPoint;
typedef struct { FontPoint *points;size_t count,rotation; } FontContour;
typedef struct { double a,b,c,d,e,f; } FontTransform;
typedef struct { unsigned gid;int x,y; } FontComponent;
typedef struct {
    FontRawPoint *points,small_points[512];size_t *ends,small_ends[64];
    size_t count,contours,budget,point_capacity,contour_capacity;
} FontOutline;
static int font_outline_reserve(FontOutline *out,size_t points,size_t contours) {
    if(!out->points) { out->points=out->small_points;out->point_capacity=512;out->ends=out->small_ends;out->contour_capacity=64; }
    /* maxp's point/contour maxima are uint16 values. Keep that format bound
     * while allocating from the actual glyph instead of rejecting valid CJK
     * outlines with more than 64 contours or large decorative glyphs. */
    if(points>65536 || contours>65536)return 0;
    if(points>out->point_capacity) {
        size_t capacity=out->point_capacity;FontRawPoint *next;while(capacity<points)capacity*=2;
        next=malloc(capacity*sizeof(*next));if(!next)return 0;memcpy(next,out->points,out->count*sizeof(*next));
        if(out->points!=out->small_points)free(out->points);out->points=next;out->point_capacity=capacity;
    }
    if(contours>out->contour_capacity) {
        size_t capacity=out->contour_capacity;size_t *next;while(capacity<contours)capacity*=2;
        next=malloc(capacity*sizeof(*next));if(!next)return 0;memcpy(next,out->ends,out->contours*sizeof(*next));
        if(out->ends!=out->small_ends)free(out->ends);out->ends=next;out->contour_capacity=capacity;
    }return 1;
}
static void font_outline_free(FontOutline *out) {
    if(out->points && out->points!=out->small_points)free(out->points);
    if(out->ends && out->ends!=out->small_ends)free(out->ends);
}
static int font_outline_open(const unsigned char *data,size_t size,FontOutlines *out) {
    size_t n;const unsigned char *head=font_table(data,size,"head",&n),*table;
    memset(out,0,sizeof(*out));if(!head || n<54) return 0;
    out->units=font_u16(head+18);out->long_loca=font_u16(head+50);
    if(out->units<16 || out->units>16384 || out->long_loca>1) return 0;
    table=font_table(data,size,"maxp",&n);if(!table || n<6) return 0;out->glyphs=font_u16(table+4);
    table=font_table(data,size,"hhea",&n);if(!table || n<36) return 0;out->metrics=font_u16(table+34);
    out->glyf=font_table(data,size,"glyf",&out->glyf_size);out->loca=font_table(data,size,"loca",&out->loca_size);
    out->hmtx=font_table(data,size,"hmtx",&out->hmtx_size);
    return out->glyphs && out->metrics && out->metrics<=out->glyphs && out->glyf && out->loca && out->hmtx &&
        out->loca_size>=(out->glyphs+1)*(out->long_loca?4:2) && out->hmtx_size>=out->metrics*4;
}
static int font_outline_bytes(const FontOutlines *font,size_t gid,const unsigned char **data,size_t *size) {
    size_t start,end;
    if(gid>=font->glyphs) return 0;
    if(font->long_loca) { start=font_u32(font->loca+gid*4);end=font_u32(font->loca+(gid+1)*4); }
    else { start=2u*font_u16(font->loca+gid*2);end=2u*font_u16(font->loca+(gid+1)*2); }
    if(end<start || end>font->glyf_size) return 0;*data=font->glyf+start;*size=end-start;return 1;
}
/* Retain semantic component references as well as their flattened outlines.
 * Only untranslated orientation/scale is eligible for label inheritance;
 * a mirrored/rotated component can represent a different character. */
static unsigned font_outline_components(const FontOutlines *font,size_t gid,FontComponent components[64]) {
    const unsigned char *data;size_t size,pos=10;unsigned count=0,flags;
    if(!font_outline_bytes(font,gid,&data,&size) || size<10 || (int16_t)font_u16(data)>=0)return 0;
    do {
        unsigned child;int x,y;if(size-pos<4 || count==64)return 0;flags=font_u16(data+pos);child=font_u16(data+pos+2);pos+=4;
        if(!(flags&2))return 0;
        if(flags&1) { if(size-pos<4)return 0;x=(int16_t)font_u16(data+pos);y=(int16_t)font_u16(data+pos+2);pos+=4; }
        else { if(size-pos<2)return 0;x=(signed char)data[pos++];y=(signed char)data[pos++]; }
        if(flags&8) { if(size-pos<2 || font_u16(data+pos)!=0x4000)return 0;pos+=2; }
        else if(flags&64) { if(size-pos<4 || font_u16(data+pos)!=0x4000 || font_u16(data+pos+2)!=0x4000)return 0;pos+=4; }
        else if(flags&128) { if(size-pos<8 || font_u16(data+pos)!=0x4000 || font_u16(data+pos+2) || font_u16(data+pos+4) || font_u16(data+pos+6)!=0x4000)return 0;pos+=8; }
        if(!child || child>=font->glyphs)return 0;components[count++]=(FontComponent){child,x,y};
    } while(flags&32);
    return count;
}
static FontTransform font_transform(FontTransform a,FontTransform b) {
    return (FontTransform){a.a*b.a+a.c*b.b,a.b*b.a+a.d*b.b,a.a*b.c+a.c*b.d,a.b*b.c+a.d*b.d,
        a.a*b.e+a.c*b.f+a.e,a.b*b.e+a.d*b.f+a.f};
}
static int font_outline_read(const FontOutlines *font,size_t gid,FontTransform transform,FontOutline *out,unsigned depth) {
    const unsigned char *data;size_t size,pos=10,base=out->count;int contours;
    if(depth>16 || !out->budget-- || !font_outline_bytes(font,gid,&data,&size)) return 0;
    if(!size) return 1;if(size<10) return 0;contours=(int16_t)font_u16(data);
    if(contours>=0) {
        size_t points,i,n,first=out->contours;int32_t x=0,y=0;
        if(!contours) return 1;
        if((size_t)contours>(size-pos)/2) return 0;
        points=font_u16(data+pos+2*(contours-1))+1u;
        if(!font_outline_reserve(out,base+points,first+(size_t)contours))return 0;
        for(i=0;i<(size_t)contours;i++) {
            size_t end=font_u16(data+pos+2*i);if(end>=points || (i && end<=out->ends[first+i-1]-base)) return 0;
            out->ends[out->contours++]=base+end;
        }
        pos+=2*contours;if(size-pos<2) return 0;n=font_u16(data+pos);pos+=2;if(n>size-pos) return 0;pos+=n;
        for(i=0;i<points;) {
            unsigned flag;if(pos==size) return 0;flag=data[pos++];n=1;
            if(flag&8) { if(pos==size) return 0;n+=data[pos++]; }
            if(n>points-i) return 0;while(n--) out->points[base+i++].on=flag;
        }
        for(i=0;i<points;i++) {
            unsigned flag=out->points[base+i].on;int delta=0;
            if(flag&2) { if(pos==size) return 0;delta=data[pos++];if(!(flag&16))delta=-delta; }
            else if(!(flag&16)) { if(size-pos<2) return 0;delta=(int16_t)font_u16(data+pos);pos+=2; }
            x+=delta;out->points[base+i].x=x;
        }
        for(i=0;i<points;i++) {
            unsigned flag=out->points[base+i].on;int delta=0;double px=out->points[base+i].x;
            if(flag&4) { if(pos==size) return 0;delta=data[pos++];if(!(flag&32))delta=-delta; }
            else if(!(flag&32)) { if(size-pos<2) return 0;delta=(int16_t)font_u16(data+pos);pos+=2; }
            y+=delta;out->points[base+i].x=transform.a*px+transform.c*y+transform.e;
            out->points[base+i].y=transform.b*px+transform.d*y+transform.f;out->points[base+i].on=flag&1;
        }
        out->count+=points;return 1;
    } else {
        unsigned flags;
        do {
            size_t child,start=out->count,i;int arg1,arg2;FontTransform component={1,0,0,1,0,0};
            if(size-pos<4) return 0;flags=font_u16(data+pos);child=font_u16(data+pos+2);pos+=4;
            if(flags&1) {
                if(size-pos<4) return 0;arg1=font_u16(data+pos);arg2=font_u16(data+pos+2);pos+=4;
                if(flags&2) { arg1=(int16_t)arg1;arg2=(int16_t)arg2; }
            } else {
                if(size-pos<2) return 0;arg1=data[pos++];arg2=data[pos++];
                if(flags&2) { arg1=(signed char)arg1;arg2=(signed char)arg2; }
            }
            if(flags&8) { if(size-pos<2) return 0;component.a=component.d=(int16_t)font_u16(data+pos)/16384.0;pos+=2; }
            else if(flags&64) { if(size-pos<4) return 0;component.a=(int16_t)font_u16(data+pos)/16384.0;component.d=(int16_t)font_u16(data+pos+2)/16384.0;pos+=4; }
            else if(flags&128) {
                if(size-pos<8) return 0;component.a=(int16_t)font_u16(data+pos)/16384.0;component.b=(int16_t)font_u16(data+pos+2)/16384.0;
                component.c=(int16_t)font_u16(data+pos+4)/16384.0;component.d=(int16_t)font_u16(data+pos+6)/16384.0;pos+=8;
            }
            if(flags&2) {
                component.e=arg1;component.f=arg2;
                if(flags&0x0800) {
                    /* FreeType scales component offsets by the matrix's row
                     * magnitudes; rotating the offset vector is different. */
                    double sx=round(hypot(component.a,component.c)*65536)/65536;
                    double sy=round(hypot(component.d,component.b)*65536)/65536;
                    component.e=round(arg1*sx);component.f=round(arg2*sy);
                }
            }
            /* FT_LOAD_NO_SCALE still rounds each component transform to font
             * units. Compose one level at a time so nesting and point-based
             * attachment have the same meaning as the TrueType loader. */
            if(!font_outline_read(font,child,(FontTransform){1,0,0,1,0,0},out,depth+1))return 0;
            for(i=start;i<out->count;i++) {
                double x=out->points[i].x,y=out->points[i].y;
                out->points[i].x=round(component.a*x)+round(component.c*y)+component.e;
                out->points[i].y=round(component.b*x)+round(component.d*y)+component.f;
            }
            if(!(flags&2)) {
                double dx,dy;if((size_t)arg1>=start-base || (size_t)arg2>=out->count-start) return 0;
                dx=out->points[base+arg1].x-out->points[start+arg2].x;dy=out->points[base+arg1].y-out->points[start+arg2].y;
                for(i=start;i<out->count;i++) { out->points[i].x+=dx;out->points[i].y+=dy; }
            }
        } while(flags&32);
        {
            size_t i;for(i=base;i<out->count;i++) {
                double x=out->points[i].x,y=out->points[i].y;
                out->points[i].x=transform.a*x+transform.c*y+transform.e;
                out->points[i].y=transform.b*x+transform.d*y+transform.f;
            }
        }
        return 1;
    }
}
static int font_outline_advance(const FontOutlines *font,size_t gid,double *advance,unsigned depth) {
    const unsigned char *data;size_t size,pos=10,selected=gid;unsigned flags=0;
    if(depth>16 || !font_outline_bytes(font,gid,&data,&size))return 0;
    if(size>=10 && (int16_t)font_u16(data)<0)do {
        size_t child,skip;if(size-pos<4)return 0;flags=font_u16(data+pos);child=font_u16(data+pos+2);pos+=4;
        skip=(flags&1)?4:2;skip+=(flags&8)?2:(flags&64)?4:(flags&128)?8:0;
        if(skip>size-pos)return 0;pos+=skip;if(flags&0x0200)selected=child;
    } while(flags&32);
    if(selected!=gid)return font_outline_advance(font,selected,advance,depth+1);
    if((flags&0x0200) && selected==gid)return 0;
    *advance=font_u16(font->hmtx+4*(gid<font->metrics?gid:font->metrics-1))/(double)font->units;return 1;
}
static int font_point_compare(FontPoint a,FontPoint b) {
    if(a.x!=b.x) return a.x<b.x?-1:1;if(a.y!=b.y) return a.y<b.y?-1:1;return (a.on>b.on)-(a.on<b.on);
}
static int font_contour_compare(const FontContour *a,const FontContour *b) {
    size_t i,n=a->count<b->count?a->count:b->count,ai=a->rotation,bi=b->rotation;
    for(i=0;i<n;i++) {
        int cmp=font_point_compare(a->points[ai],b->points[bi]);if(cmp)return cmp;
        if(++ai==a->count)ai=0;if(++bi==b->count)bi=0;
    }
    return (a->count>b->count)-(a->count<b->count);
}
static void font_hash_word(uint64_t *a,uint64_t *b,uint32_t word) {
    unsigned i;for(i=0;i<4;i++,word>>=8) { unsigned byte=word&255;*a=(*a^byte)*UINT64_C(1099511628211);*b=(*b^(byte^165))*UINT64_C(1099511628211); }
}
/* Runtime path keys consume canonical 32-bit coordinates, not serialized
 * bytes. Two independent full-width accumulators avoid eight dependent
 * byte-wise multiplies per coordinate. Generated control fingerprints keep
 * their existing byte format above. */
static void font_path_hash_word(uint64_t *a,uint64_t *b,uint32_t word) {
    *a=(*a^word)*UINT64_C(11400714785074694791);
    *b=(*b+word)*UINT64_C(14029467366897019727);*b=(*b<<23)|(*b>>41);
}
/* Coordinates have already passed their integer range check. Truncation and
 * the exact fractional remainder implement round()'s ties away from zero. */
static int32_t font_round_coordinate(double value) {
    int32_t whole=(int32_t)value;double fraction=value-whole;
    return whole+(fraction>=.5)-(fraction<=-.5);
}
/* Returns 2 for a truly empty glyph, 1 for an outline, and 0 when unsupported. */
static int font_outline_control_identity(const FontOutlines *font,size_t gid,uint64_t *a,uint64_t *b,double precision) {
    FontOutline outline={0};FontPoint local_points[512],*points=local_points;FontContour local_contours[64],*contours=local_contours;
    size_t first=0,used=0,i,j;double scale=precision/font->units;int result=0;
    outline.budget=1024;if(!font_outline_read(font,gid,(FontTransform){1,0,0,1,0,0},&outline,0))goto done;
    if(!outline.count) { result=2;goto done; }
    if(outline.count>512) { points=malloc(outline.count*sizeof(*points));if(!points)goto done; }
    if(outline.contours>64) { contours=malloc(outline.contours*sizeof(*contours));if(!contours)goto done; }
    for(i=0;i<outline.contours;i++) {
        size_t n=outline.ends[i]-first+1,start=used;FontContour *contour=contours+i;int changed=1;
        for(j=first;j<=outline.ends[i];j++) {
            double x=outline.points[j].x*scale,y=outline.points[j].y*scale;
            if(!(fabs(x)<=33554432 && fabs(y)<=33554432))goto done;
            points[used++]=(FontPoint){font_round_coordinate(x),font_round_coordinate(y),outline.points[j].on};
        }
        if(n>1 && !font_point_compare(points[start],points[start+n-1])) { n--;used--; }
        while(changed && n>2) {
            changed=0;
            for(j=0;j<n;j++) {
                FontPoint p=points[start+(j?j-1:n-1)],q=points[start+j],r=points[start+(j+1==n?0:j+1)];
                int remove=!font_point_compare(p,q) || (q.on && !p.on && !r.on && 2*q.x==p.x+r.x && 2*q.y==p.y+r.y);
                if(p.on && q.on && r.on && (int64_t)(q.x-p.x)*(r.y-q.y)==(int64_t)(q.y-p.y)*(r.x-q.x) &&
                   (int64_t)(q.x-p.x)*(r.x-q.x)+(int64_t)(q.y-p.y)*(r.y-q.y)>=0) remove=1;
                if(remove) { memmove(points+start+j,points+start+j+1,(n-j-1)*sizeof(*points));n--;used--;changed=1;break; }
            }
        }
        *contour=(FontContour){points+start,n,0};
        for(j=1;j<n;j++) { FontContour other=*contour;other.rotation=j;if(font_contour_compare(&other,contour)<0)contour->rotation=j; }
        first=outline.ends[i]+1;
    }
    for(i=1;i<outline.contours;i++) { FontContour value=contours[i];j=i;while(j && font_contour_compare(&value,contours+j-1)<0) { contours[j]=contours[j-1];j--; }contours[j]=value; }
    *a=UINT64_C(14695981039346656037);*b=UINT64_C(7809847782465536322);font_hash_word(a,b,(uint32_t)outline.contours);
    for(i=0;i<outline.contours;i++) {
        FontContour *c=contours+i;size_t cursor=c->rotation;font_hash_word(a,b,(uint32_t)c->count);
        for(j=0;j<c->count;j++) { FontPoint p=c->points[cursor];font_hash_word(a,b,(uint32_t)p.x);font_hash_word(a,b,(uint32_t)p.y);font_hash_word(a,b,p.on);if(++cursor==c->count)cursor=0; }
    }
    result=1;
done:
    if(points!=local_points)free(points);if(contours!=local_contours)free(contours);font_outline_free(&outline);return result;
}
#ifdef PDF_FONT_DIAGNOSTICS
static int font_outline_fingerprint(const FontOutlines *font,size_t gid,uint64_t *a,uint64_t *b) {
    return font_outline_control_identity(font,gid,a,b,2048);
}
static const FontFingerprint *font_fingerprint_lookup(const FontOutlines *font,size_t gid,int *empty) {
    uint64_t a,b;size_t lo=0,hi=sizeof(font_fingerprints)/sizeof(*font_fingerprints);int kind;
    *empty=0;if(!gid)return NULL;kind=font_outline_fingerprint(font,gid,&a,&b);if(kind!=1) { *empty=kind==2;return NULL; }
    while(lo<hi) { size_t mid=lo+(hi-lo)/2;const FontFingerprint *p=font_fingerprints+mid;if(p->a<a || (p->a==a && p->b<b))lo=mid+1;else hi=mid; }
    return lo<sizeof(font_fingerprints)/sizeof(*font_fingerprints) && font_fingerprints[lo].a==a && font_fingerprints[lo].b==b?font_fingerprints+lo:NULL;
}
static int font_fingerprint_alias(const FontFingerprint *record,uint32_t cp) {
    size_t i;for(i=0;i<record->count;i++) if(font_fingerprint_aliases[record->first+i]==cp)return 1;return 0;
}

#endif

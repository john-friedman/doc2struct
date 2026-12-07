/* Text-only outline recovery. A small winding-fill signature tolerates changes
 * of font family and outline representation. This is neither a page rasterizer
 * nor a hinting engine: only previously unidentified glyphs reach this path.
 * Reference silhouettes are generated from openly licensed fonts. */
#ifdef PDF_FONT_DIAGNOSTICS
#include "pdf_glyph_shapes.h"
#endif

typedef struct {
    double points[4096][2];
    size_t count,ends[64],contours,groups,group_ends[64];
    unsigned char even_odd[64];int overflow;
} FontShapePath;

#ifdef PDF_FONT_DIAGNOSTICS
typedef struct {
    uint64_t bits[8];
    double width,height,bottom,top,advance;
    unsigned contours;
} FontShape;

typedef struct { uint32_t unicode;double score,margin;unsigned flags,structural; } FontShapeMatch;

#endif
static void font_shape_path_init(FontShapePath *path) {
    path->count=path->contours=path->groups=0;path->overflow=0;
}
static void font_shape_point(FontShapePath *path,double x,double y) {
    if(!path || path->overflow)return;
    if(path->count==4096) { path->overflow=1;return; }
    path->points[path->count][0]=x;path->points[path->count++][1]=y;
}
static void font_shape_close(FontShapePath *path) {
    if(!path || path->overflow)return;
    if(path->contours==64) { path->overflow=1;return; }
    path->ends[path->contours++]=path->count;
}
#ifdef PDF_FONT_DIAGNOSTICS
static int font_shape_finish(const FontShapePath *path,const double box[4],double advance,FontShape *shape) {
    unsigned row;size_t c,first;
    memset(shape,0,sizeof(*shape));
    if(path->overflow || !path->contours)return 0;
    shape->width=box[2]-box[0];shape->height=box[3]-box[1];shape->bottom=box[1];shape->top=box[3];shape->advance=advance;shape->contours=(unsigned)path->contours;
    if(!(shape->width>1e-6 && shape->height>1e-6))return 0;
    /* Each edge contributes a winding interval to twenty columns. Work is
     * proportional to 24 scanlines, rather than 480 point-in-path queries. */
    for(row=0;row<24;row++) {
        unsigned col;size_t group,begin=0,end_groups=path->groups?path->groups:1;double y=box[1]+(row+.5)*shape->height/24;
        first=0;
        for(group=0;group<end_groups;group++) {
            int delta[21]={0},winding=0;size_t end_contour=path->groups?path->group_ends[group]:path->contours;
            for(c=begin;c<end_contour;c++) {
                size_t i,end=path->ends[c];
                for(i=first;i<end;i++) {
                    const double *a=path->points[i],*b=path->points[i+1<end?i+1:first];
                    if((a[1]<=y && b[1]>y) || (b[1]<=y && a[1]>y)) {
                        double x=a[0]+(y-a[1])*(b[0]-a[0])/(b[1]-a[1]);
                        int stop=(int)ceil((x-box[0])*20/shape->width-.5),sign=b[1]>a[1]?1:-1;
                        if(stop>20)stop=20;if(stop>0) { delta[0]+=sign;delta[stop]-=sign; }
                    }
                }
                first=end;
            }
            for(col=0;col<20;col++) {
                size_t bit=row*20+col;winding+=delta[col];
                if(path->groups && path->even_odd[group]?(winding&1):winding!=0)shape->bits[bit>>6]|=UINT64_C(1)<<(bit&63);
            }
            begin=end_contour;
        }
    }
    return 1;
}
static unsigned font_shape_popcount(uint64_t x) {
    x-=((x>>1)&UINT64_C(0x5555555555555555));
    x=(x&UINT64_C(0x3333333333333333))+((x>>2)&UINT64_C(0x3333333333333333));
    x=(x+(x>>4))&UINT64_C(0x0f0f0f0f0f0f0f0f);
    return (unsigned)((x*UINT64_C(0x0101010101010101))>>56);
}
static uint32_t font_shape_label(uint32_t cp) {
    /* References can assign different Unicode labels to an identical mark.
     * Keep the closest label, without counting its visual aliases as rivals. */
    if(cp==0x2018 || cp==0x2019)return 39;
    if(cp==0x201c || cp==0x201d)return 34;
    if(cp==0x2044 || cp==0x2215)return '/';
    if(cp==0x2216)return '\\';
    if(cp==0x2219)return 0x2022;
    if(cp==0x2610)return 0x25a1;
    return cp;
}
static int font_shape_pixel(const FontShape *shape,unsigned x,unsigned y) {
    unsigned bit=y*20+x;return (int)((shape->bits[bit>>6]>>(bit&63))&1);
}
/* Ink connectivity distinguishes a detached i/j dot from a tall l stem even
 * when the stems of a ligature are joined in one font and separate in another.
 * Keep this topology check independent of contour count and silhouette score. */
static int font_shape_upper_component(const uint64_t bits[8]) {
    uint64_t remaining[8];uint16_t queue[480];unsigned seed;int upper=0,lower=0;memcpy(remaining,bits,sizeof(remaining));
    for(seed=0;seed<480;seed++)if((remaining[seed>>6]>>(seed&63))&1) {
        unsigned head=0,tail=0,min=24,max=0;queue[tail++]=(uint16_t)seed;remaining[seed>>6]&=~(UINT64_C(1)<<(seed&63));
        while(head<tail) {
            unsigned at=queue[head++],x=at%20,y=at/20;int dx,dy;if(y<min)min=y;if(y>max)max=y;
            for(dy=-1;dy<=1;dy++)for(dx=-1;dx<=1;dx++) {
                int xx=(int)x+dx,yy=(int)y+dy;unsigned bit;
                if(xx<0 || xx>=20 || yy<0 || yy>=24)continue;bit=(unsigned)yy*20+(unsigned)xx;
                if((remaining[bit>>6]>>(bit&63))&1) { remaining[bit>>6]&=~(UINT64_C(1)<<(bit&63));queue[tail++]=(uint16_t)bit; }
            }
        }
        if(min>=12 && max-min<12)upper=1;if(min<8)lower=1;
    }return upper && lower;
}
/* Reference topology depends only on immutable library data. Cache that small
 * derived property, rather than flood-filling the same ligature for every
 * recovered glyph. A byte holds the complete result; relaxed atomic accesses
 * need no publication barrier or document-owned pointers. */
#if defined(_MSC_VER)
#include <intrin.h>
#endif
static int font_shape_reference_upper(size_t index) {
#if defined(_MSC_VER) || defined(__GNUC__) || defined(__clang__)
    static char cache[sizeof(font_shape_records)/sizeof(*font_shape_records)];char value;
#if defined(_MSC_VER)
    value=_InterlockedCompareExchange8(cache+index,0,0);
#else
    value=__atomic_load_n(cache+index,__ATOMIC_RELAXED);
#endif
    if(value)return value==2;value=(char)(1+font_shape_upper_component(font_shape_records[index].bits));
#if defined(_MSC_VER)
    _InterlockedExchange8(cache+index,value);
#else
    __atomic_store_n(cache+index,value,__ATOMIC_RELAXED);
#endif
    return value==2;
#else
    return font_shape_upper_component(font_shape_records[index].bits);
#endif
}
/* A check stroke has a low elbow and asymmetric endpoints. A pointed cap at
 * the elbow can add a third medial-axis endpoint. Thin the verified frame's
 * interior, preserving connectivity, to distinguish it from X/V/boxed letters.
 * This is used only after geometric frame removal, never on prose glyphs. */
static int font_shape_check_stroke(const uint64_t bits[8]) {
    unsigned char cells[26][22]={{0}},remove[26][22];unsigned x,y,pass,iteration;int changed=1;unsigned endpoints=0,ex[3],ey[3],low_x=0,low_y=26;
    for(y=0;y<24;y++)for(x=0;x<20;x++) { unsigned bit=y*20+x;cells[y+1][x+1]=(unsigned char)((bits[bit>>6]>>(bit&63))&1); }
    for(iteration=0;iteration<480 && changed;iteration++) {
        changed=0;
        for(pass=0;pass<2;pass++) {
            memset(remove,0,sizeof(remove));
            for(y=1;y<=24;y++)for(x=1;x<=20;x++)if(cells[y][x]) {
                unsigned p[9]={cells[y+1][x],cells[y+1][x+1],cells[y][x+1],cells[y-1][x+1],cells[y-1][x],cells[y-1][x-1],cells[y][x-1],cells[y+1][x-1],cells[y+1][x]},i,n=0,transitions=0;
                for(i=0;i<8;i++) { n+=p[i];transitions+=!p[i] && p[i+1]; }
                if(n<2 || n>6 || transitions!=1)continue;
                if(!pass?(p[0]*p[2]*p[4] || p[2]*p[4]*p[6]):(p[0]*p[2]*p[6] || p[0]*p[4]*p[6]))continue;
                remove[y][x]=1;changed=1;
            }
            for(y=1;y<=24;y++)for(x=1;x<=20;x++)if(remove[y][x])cells[y][x]=0;
        }
    }
    { uint16_t queue[26*22];unsigned head=0,tail=0;
      for(y=1;y<=24 && !tail;y++)for(x=1;x<=20;x++)if(cells[y][x]) { queue[tail++]=(uint16_t)(y*22+x);cells[y][x]=2;break; }
      if(!tail)return 0;
      while(head<tail) {
          unsigned at=queue[head++],xx=at%22,yy=at/22;int dx,dy;
          for(dy=-1;dy<=1;dy++)for(dx=-1;dx<=1;dx++)if(cells[(int)yy+dy][(int)xx+dx]==1) {
              cells[(int)yy+dy][(int)xx+dx]=2;queue[tail++]=(uint16_t)(((int)yy+dy)*22+(int)xx+dx);
          }
      }
      for(y=1;y<=24;y++)for(x=1;x<=20;x++)if(cells[y][x]==1)return 0;
      head=0;tail=1;queue[0]=0;cells[0][0]=3;
      while(head<tail) {
          unsigned at=queue[head++];int xx=(int)(at%22),yy=(int)(at/22),direction;static const int dx[]={1,-1,0,0},dy[]={0,0,1,-1};
          for(direction=0;direction<4;direction++) { int nx=xx+dx[direction],ny=yy+dy[direction];
              if(nx>=0 && nx<22 && ny>=0 && ny<26 && !cells[ny][nx]) { cells[ny][nx]=3;queue[tail++]=(uint16_t)(ny*22+nx); }
          }
      }
      for(y=0;y<26;y++)for(x=0;x<22;x++) { if(!cells[y][x])return 0;cells[y][x]=(unsigned char)(cells[y][x]==2); }
    }
    for(y=1;y<=24;y++)for(x=1;x<=20;x++)if(cells[y][x]) {
        unsigned neighbors=0;int dx,dy;
        if(y<low_y) { low_y=y;low_x=x; }
        for(dy=-1;dy<=1;dy++)for(dx=-1;dx<=1;dx++)if(dx || dy)neighbors+=cells[(int)y+dy][(int)x+dx];
        if(neighbors==1) { if(endpoints==3)return 0;ex[endpoints]=x;ey[endpoints++]=y; }
    }
    if(endpoints==3) {
        unsigned low=ey[1]<ey[0]?1:0,i;if(ey[2]<ey[low])low=2;
        if(ey[low]!=low_y)return 0;
        for(i=low;i+1<3;i++) { ex[i]=ex[i+1];ey[i]=ey[i+1]; }endpoints=2;
    }
    if(endpoints!=2)return 0;
    if(ex[0]>ex[1]) { unsigned t=ex[0];ex[0]=ex[1];ex[1]=t;t=ey[0];ey[0]=ey[1];ey[1]=t; }
    return ex[0]<low_x && low_x<ex[1] && ey[0]>=low_y+2 && ey[1]>=ey[0]+3;
}
/* An unlabelled filled chevron has six straight vertices: two flat ends,
 * a centred tip and a centred inward notch. Recover the Unicode angle
 * ornament from that topology, independently of font family/size/weight.
 * This is an inferred symbol, never evidence for validating a Unicode map. */
static FontShapeMatch font_shape_chevron(const FontShapePath *path) {
    FontShapeMatch result={0};double points[8][2],box[4]={1e100,1e100,-1e100,-1e100};size_t n,i;unsigned mirror,reverse;
    if(path->overflow || path->contours!=1 || path->count<6 || path->count>8)return result;
    n=path->count;if(fabs(path->points[0][0]-path->points[n-1][0])<1e-9 && fabs(path->points[0][1]-path->points[n-1][1])<1e-9)n--;
    if(n!=6)return result;
    for(i=0;i<n;i++) { box[0]=pdf_min(box[0],path->points[i][0]);box[1]=pdf_min(box[1],path->points[i][1]);box[2]=pdf_max(box[2],path->points[i][0]);box[3]=pdf_max(box[3],path->points[i][1]); }
    if(box[2]<=box[0] || box[3]<=box[1])return result;
    for(mirror=0;mirror<2;mirror++)for(reverse=0;reverse<2;reverse++)for(i=0;i<n;i++) {
        size_t j;int valid=1;double a,b;static const double levels[]={.5,0,0,.5,1,1};
        for(j=0;j<n;j++) {
            size_t k=(i+(reverse?n-j:j))%n;points[j][0]=(path->points[k][0]-box[0])/(box[2]-box[0]);points[j][1]=(path->points[k][1]-box[1])/(box[3]-box[1]);
            if(mirror)points[j][0]=1-points[j][0];if(fabs(points[j][1]-levels[j])>1e-5)valid=0;
        }
        a=points[1][0];b=points[3][0];
        if(valid && fabs(points[0][0]-1)<1e-5 && fabs(points[2][0])<1e-5 && fabs(points[4][0])<1e-5 &&
           fabs(points[5][0]-a)<1e-5 && a>.5 && a<1 && b>0 && b<a) {
            result=(FontShapeMatch){.unicode=mirror?0x276e:0x276f,.margin=1,.structural=1};return result;
        }
    }return result;
}
/* Separate a geometrically verified rectangular frame at its actual inner
 * edges. Fixed pixel insets lose the check in thick/rectangular ballot boxes.
 * The extracted mark still needs the existing independent X/check match and
 * confidence margin; this does not widen the generic glyph thresholds. */
static FontShapeMatch font_shape_frame(const FontShapePath *path) {
    FontShapeMatch result={0};size_t c,first=0,outer=SIZE_MAX;double outer_box[4]={0},largest=0,inner[4]={1e100,1e100,-1e100,-1e100};
    FontShape cut;unsigned left=20,right=0,bottom=24,top=0,x,y;uint64_t ink[8]={0};double best=1e100,second=1e100;uint32_t unicode=0;size_t i;
    if(path->overflow || path->contours<2)return result;
    for(c=0;c<path->contours;c++) {
        size_t end=path->ends[c],j;double box[4]={1e100,1e100,-1e100,-1e100},area;int rectangle=1;
        if(end-first<4) { first=end;continue; }
        for(j=first;j<end;j++) { double x=path->points[j][0],y=path->points[j][1];box[0]=pdf_min(box[0],x);box[1]=pdf_min(box[1],y);box[2]=pdf_max(box[2],x);box[3]=pdf_max(box[3],y); }
        for(j=first;j<end;j++) {
            const double *a=path->points[j],*b=path->points[j+1<end?j+1:first];
            if((fabs(a[0]-b[0])>1e-7 && fabs(a[1]-b[1])>1e-7) ||
               (fabs(a[0]-box[0])>1e-7 && fabs(a[0]-box[2])>1e-7 && fabs(a[1]-box[1])>1e-7 && fabs(a[1]-box[3])>1e-7)) { rectangle=0;break; }
        }
        area=(box[2]-box[0])*(box[3]-box[1]);
        if(rectangle && area>largest) { largest=area;outer=c;memcpy(outer_box,box,sizeof(box)); }first=end;
    }
    if(outer==SIZE_MAX)return result;first=0;
    for(c=0;c<path->contours;c++) {
        size_t end=path->ends[c],j;
        if(c!=outer)for(j=first;j<end;j++) { double x=path->points[j][0],y=path->points[j][1];inner[0]=pdf_min(inner[0],x);inner[1]=pdf_min(inner[1],y);inner[2]=pdf_max(inner[2],x);inner[3]=pdf_max(inner[3],y); }first=end;
    }
    { double gaps[4]={inner[0]-outer_box[0],inner[1]-outer_box[1],outer_box[2]-inner[2],outer_box[3]-inner[3]},min=1e100,max=0,scale=pdf_max(outer_box[2]-outer_box[0],outer_box[3]-outer_box[1]);unsigned j;
      for(j=0;j<4;j++) { min=pdf_min(min,gaps[j]);max=pdf_max(max,gaps[j]); }
      if(min<=0 || max-min>scale*.0001 || !font_shape_finish(path,inner,-1,&cut))return result;
    }
    for(y=0;y<24;y++)for(x=0;x<20;x++)if(font_shape_pixel(&cut,x,y)) { if(x<left)left=x;if(x>right)right=x;if(y<bottom)bottom=y;if(y>top)top=y; }
    if(left==20)return (FontShapeMatch){.unicode=0x25a1,.margin=1,.structural=1};
    if(right-left<3 || top-bottom<3)return result;
    for(y=0;y<24;y++)for(x=0;x<20;x++) {
        unsigned xx=left+(2*x+1)*(right-left+1)/40,yy=bottom+(2*y+1)*(top-bottom+1)/48,bit=y*20+x;
        if(font_shape_pixel(&cut,xx,yy))ink[bit>>6]|=UINT64_C(1)<<(bit&63);
    }
    for(i=0;i<sizeof(font_shape_records)/sizeof(*font_shape_records);i++) {
        const FontShapeRecord *ref=font_shape_records+i;uint32_t cp;unsigned j,distance=0;double score;
        if(ref->unicode=='x' || ref->unicode=='X' || ref->unicode==0x2717 || ref->unicode==0x2718)cp=0x2612;
        else if(ref->unicode==0x2713 || ref->unicode==0x2714)cp=0x2611;else continue;
        for(j=0;j<8;j++)distance+=font_shape_popcount(ink[j]^ref->bits[j]);score=distance/480.0;
        if(score<best) { if(cp!=unicode)second=best;best=score;unicode=cp; }else if(cp!=unicode && score<second)second=score;
    }
    if(best<.18 && second-best>=.03)result=(FontShapeMatch){.unicode=unicode,.score=best,.margin=second-best,.structural=1};
    else if(font_shape_check_stroke(ink))result=(FontShapeMatch){.unicode=0x2611,.margin=1,.structural=1};return result;
}
static FontShapeMatch font_shape_checkbox(const FontShape *shape) {
    FontShapeMatch result={0};unsigned x,y,sides[4]={0},left=20,right=0,bottom=24,top=0;
    uint64_t ink[8]={0};double best=1e100,second=1e100;uint32_t unicode=0;size_t i;
    if(shape->contours<2 || shape->width<.4 || shape->width>1.3 || shape->width/shape->height<.85 || shape->width/shape->height>1.15)return result;
    for(x=0;x<20;x++) { sides[0]+=font_shape_pixel(shape,x,0);sides[1]+=font_shape_pixel(shape,x,23); }
    for(y=0;y<24;y++) { sides[2]+=font_shape_pixel(shape,0,y);sides[3]+=font_shape_pixel(shape,19,y); }
    if(sides[0]<18 || sides[1]<18 || sides[2]<22 || sides[3]<22)return result;
    /* Separate a closed square frame from its mark. This avoids confusing an
     * empty ballot box with O, or a crossed box with a quarter-filled square.
     * The interior still has to match an independently labelled X/check glyph. */
    for(y=3;y<21;y++)for(x=3;x<17;x++)if(font_shape_pixel(shape,x,y)) {
        if(x<left)left=x;if(x>right)right=x;if(y<bottom)bottom=y;if(y>top)top=y;
    }
    if(left==20) { result.unicode=0x25a1;result.margin=1;result.structural=1;return result; }
    if(right-left<3 || top-bottom<3)return result;
    for(y=0;y<24;y++)for(x=0;x<20;x++) {
        unsigned xx=left+(2*x+1)*(right-left+1)/40,yy=bottom+(2*y+1)*(top-bottom+1)/48,bit=y*20+x;
        if(font_shape_pixel(shape,xx,yy))ink[bit>>6]|=UINT64_C(1)<<(bit&63);
    }
    for(i=0;i<sizeof(font_shape_records)/sizeof(*font_shape_records);i++) {
        const FontShapeRecord *ref=font_shape_records+i;uint32_t cp;unsigned j,distance=0;double score;
        if(ref->unicode=='x' || ref->unicode=='X' || ref->unicode==0x2717 || ref->unicode==0x2718)cp=0x2612;
        else if(ref->unicode==0x2713 || ref->unicode==0x2714)cp=0x2611;
        else continue;
        for(j=0;j<8;j++)distance+=font_shape_popcount(ink[j]^ref->bits[j]);score=distance/480.0;
        if(score<best) { if(cp!=unicode)second=best;best=score;unicode=cp; }
        else if(cp!=unicode && score<second)second=score;
    }
    if(best<.18 && second-best>=.03) { result.unicode=unicode;result.score=best;result.margin=second-best;result.structural=1; }
    return result;
}
static FontShapeMatch font_shape_match_range(const FontShape *shape,uint32_t first,uint32_t last) {
    FontShapeMatch match={.score=1e100};double second=1e100;size_t i;int upper_component=font_shape_upper_component(shape->bits);
    if(!first && last==UINT32_MAX) { FontShapeMatch box=font_shape_checkbox(shape);if(box.unicode)return box; }
    for(i=0;i<sizeof(font_shape_records)/sizeof(*font_shape_records);i++) {
        const FontShapeRecord *ref=font_shape_records+i;double score,rw,rh;unsigned j,distance=0;
        if(ref->unicode<first || ref->unicode>last)continue;
        rw=shape->width/ref->metrics[0];rh=shape->height/ref->metrics[1];
        if(rw<.45 || rw>2.2 || rh<.55 || rh>1.8)continue;
        score=.35*(fabs(log(rw))+fabs(log(rh)))+.5*(fabs(shape->bottom-ref->metrics[2])+fabs(shape->top-ref->metrics[3]));
        if(shape->advance>=0)score+=.2*fabs(shape->advance-ref->metrics[4]);
        score+=.015*fabs((double)shape->contours-ref->contours);
        if(score>second || score>.6)continue;
        if(upper_component && !font_shape_reference_upper(i))continue;
        for(j=0;j<8;j++)distance+=font_shape_popcount(shape->bits[j]^ref->bits[j]);
        score+=distance/480.0;
        if(score<match.score) {
            if(font_shape_label(ref->unicode)!=font_shape_label(match.unicode))second=match.score;
            match.unicode=ref->unicode;match.score=score;match.flags=ref->flags;
        } else if(font_shape_label(ref->unicode)!=font_shape_label(match.unicode) && score<second)second=score;
    }
    match.margin=second-match.score;return match;
}
static FontShapeMatch font_shape_match(const FontShape *shape,uint32_t wanted) { return font_shape_match_range(shape,wanted,wanted?wanted:UINT32_MAX); }
static int font_shape_confident(FontShapeMatch match) {
    /* Similar I/l/1 and punctuation remain ambiguous without independent
     * font-level evidence. Never use a guessed shape to invalidate ToUnicode. */
    double limit=.34;uint32_t label=font_shape_label(match.unicode);
    if(match.structural)return 1;
    if(match.unicode>=0x2500 && match.unicode<0x80000000u)limit=.12;
    else if(label==39 || label==34)limit=.38;
    return match.unicode && match.score<limit && match.margin>=.025;
}

/* Recognize an enclosing circle geometrically, then interpret its contents
 * with the same confidence checks as an ordinary glyph. This is semantic
 * decomposition of the path, not a new font or glyph fingerprint. */
static int font_shape_circle_contour(const FontShapePath *path,size_t first,size_t end,double box[4],double *area) {
    size_t i;double cx,cy,rx,ry;
    if(end-first<12)return 0;box[0]=box[1]=1e100;box[2]=box[3]=-1e100;*area=0;
    for(i=first;i<end;i++) {
        const double *p=path->points[i],*q=path->points[i+1<end?i+1:first];
        box[0]=pdf_min(box[0],p[0]);box[1]=pdf_min(box[1],p[1]);box[2]=pdf_max(box[2],p[0]);box[3]=pdf_max(box[3],p[1]);*area+=p[0]*q[1]-q[0]*p[1];
    }
    rx=(box[2]-box[0])/2;ry=(box[3]-box[1])/2;if(rx<=0 || ry<=0 || rx/ry<.95 || rx/ry>1.05)return 0;cx=(box[0]+box[2])/2;cy=(box[1]+box[3])/2;
    for(i=first;i<end;i++) { double x=(path->points[i][0]-cx)/rx,y=(path->points[i][1]-cy)/ry,r=x*x+y*y;if(r<.96 || r>1.04)return 0; }
    return 1;
}
static FontShapeMatch font_shape_circled(const FontShapePath *path,double advance) {
    size_t i,first=0,outer=SIZE_MAX,inner=SIZE_MAX;double outer_box[4]={0},inner_box[4]={0},outer_area=0,inner_area=0;
    FontShapeMatch result={0};FontShapePath contents;FontShape shape;double box[4]={1e100,1e100,-1e100,-1e100};
    if(path->overflow || !path->contours || path->groups>1)return result;
    for(i=0;i<path->contours;i++) {
        double b[4],a;size_t end=path->ends[i];
        if(font_shape_circle_contour(path,first,end,b,&a)) {
            if(outer==SIZE_MAX || fabs(a)>fabs(outer_area)) { inner=outer;memcpy(inner_box,outer_box,sizeof(inner_box));inner_area=outer_area;outer=i;memcpy(outer_box,b,sizeof(outer_box));outer_area=a; }
            else if(inner==SIZE_MAX || fabs(a)>fabs(inner_area)) { inner=i;memcpy(inner_box,b,sizeof(inner_box));inner_area=a; }
        }first=end;
    }
    if(outer==SIZE_MAX)return result;
    if(path->contours==1) {
        double diameter=outer_box[2]-outer_box[0],cy=(outer_box[1]+outer_box[3])/2;
        if(diameter<.3 && diameter>.06 && cy>.15 && cy<.5 && advance>=.35 && advance<=1.1)return (FontShapeMatch){.unicode=0x2022,.margin=1,.structural=1};
        return result;
    }
    if(inner==SIZE_MAX || outer_box[2]-outer_box[0]<.6 || inner_box[0]<=outer_box[0] || inner_box[1]<=outer_box[1] || inner_box[2]>=outer_box[2] || inner_box[3]>=outer_box[3])return result;
    if(fabs(inner_box[0]+inner_box[2]-outer_box[0]-outer_box[2])>.02 || fabs(inner_box[1]+inner_box[3]-outer_box[1]-outer_box[3])>.02)return result;
    if(outer_area*inner_area>=0 && !(path->groups && path->even_odd[0]))return result;
    font_shape_path_init(&contents);first=0;
    for(i=0;i<path->contours;i++) {
        size_t j,end=path->ends[i];if(i!=outer && i!=inner) {
            for(j=first;j<end;j++) {
                const double *p=path->points[j];
                if(p[0]<=inner_box[0] || p[0]>=inner_box[2] || p[1]<=inner_box[1] || p[1]>=inner_box[3])return result;
                box[0]=pdf_min(box[0],p[0]);box[1]=pdf_min(box[1],p[1]);box[2]=pdf_max(box[2],p[0]);box[3]=pdf_max(box[3],p[1]);font_shape_point(&contents,p[0],p[1]);
            }font_shape_close(&contents);
        }first=end;
    }
    if(!font_shape_finish(&contents,box,-1,&shape))return result;result=font_shape_match(&shape,0);
    if(!font_shape_confident(result))return (FontShapeMatch){0};
    if(result.unicode>='1' && result.unicode<='9')result.unicode=0x2460+result.unicode-'1';
    else if(result.unicode=='0')result.unicode=0x24ea;
    else if(result.unicode>='A' && result.unicode<='Z')result.unicode=0x24b6+result.unicode-'A';
    else if(result.unicode>='a' && result.unicode<='z')result.unicode=0x24d0+result.unicode-'a';
    else return (FontShapeMatch){0};result.structural=1;return result;
}


#endif

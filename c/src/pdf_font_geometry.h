/* Format-independent identities for outlines converted between quadratic,
 * cubic and PDF paths. Tight geometric agreement and a unique label are
 * required; unmatched or ambiguous shapes remain unknown. */
#ifdef PDF_FONT_DIAGNOSTICS
#include "pdf_glyph_geometry.h"
#endif
#include "pdf_font_shapes.h"
typedef struct {
    double first_x,first_y,x,y,min_x,min_y,max_x,max_y;
    double path_area,area,mx,my,mxx,myy,mxy;
    unsigned contours,open,budget,segments;
    FontShapePath *path;
} FontGeometry;
typedef struct { unsigned contours;double f[10]; } FontGeometrySignature;
static int font_geometry_line(FontGeometry *g,double x,double y) {
    double a=g->x,b=g->y,c;
    if(!g->budget-- || !(fabs(x)<=64 && fabs(y)<=64)) return 0;
    if(x!=g->x || y!=g->y)g->segments++;
    c=a*y-x*b;g->path_area+=c;g->area+=c/2;g->mx+=(a+x)*c/6;g->my+=(b+y)*c/6;
    g->mxx+=(a*a+a*x+x*x)*c/12;g->myy+=(b*b+b*y+y*y)*c/12;g->mxy+=(2*a*b+a*y+x*b+2*x*y)*c/24;
    g->min_x=pdf_min(g->min_x,x);g->max_x=pdf_max(g->max_x,x);g->min_y=pdf_min(g->min_y,y);g->max_y=pdf_max(g->max_y,y);
    font_shape_point(g->path,x,y);g->x=x;g->y=y;return 1;
}
static int font_geometry_close(FontGeometry *g) {
    if(!g->open)return 1;
    if(!font_geometry_line(g,g->first_x,g->first_y))return 0;
    if(fabs(g->path_area)>1e-9)g->contours++;font_shape_close(g->path);g->path_area=0;g->open=0;return 1;
}
static int font_geometry_move(FontGeometry *g,double x,double y) {
    int first=!g->open && !g->contours;
    if(!font_geometry_close(g) || !(fabs(x)<=64 && fabs(y)<=64))return 0;
    if(first) { g->min_x=g->max_x=x;g->min_y=g->max_y=y; }
    else { g->min_x=pdf_min(g->min_x,x);g->max_x=pdf_max(g->max_x,x);g->min_y=pdf_min(g->min_y,y);g->max_y=pdf_max(g->max_y,y); }
    font_shape_point(g->path,x,y);g->first_x=g->x=x;g->first_y=g->y=y;g->open=1;return 1;
}
static int font_geometry_quad(FontGeometry *g,double qx,double qy,double x,double y) {
    double a=g->x,b=g->y;unsigned i;
    for(i=1;i<=16;i++) { double t=i/16.0,s=1-t;if(!font_geometry_line(g,s*s*a+2*s*t*qx+t*t*x,s*s*b+2*s*t*qy+t*t*y))return 0; }
    return 1;
}
static int font_geometry_curve(FontGeometry *g,double ax,double ay,double bx,double by,double x,double y) {
    double px=g->x,py=g->y;unsigned i;
    for(i=1;i<=16;i++) { double t=i/16.0,s=1-t;if(!font_geometry_line(g,s*s*s*px+3*s*s*t*ax+3*s*t*t*bx+t*t*t*x,s*s*s*py+3*s*s*t*ay+3*s*t*t*by+t*t*t*y))return 0; }
    return 1;
}
static int font_geometry_finish(FontGeometry *g,FontGeometrySignature *signature) {
    if(!font_geometry_close(g) || !g->contours || fabs(g->area)<1e-9)return 0;
    signature->contours=g->contours;
    signature->f[0]=g->min_x;signature->f[1]=g->min_y;signature->f[2]=g->max_x;signature->f[3]=g->max_y;signature->f[4]=fabs(g->area);
    signature->f[5]=g->mx/g->area;signature->f[6]=g->my/g->area;signature->f[7]=g->mxx/g->area;signature->f[8]=g->myy/g->area;signature->f[9]=g->mxy/g->area;return 1;
}
/* Canonical identity of the decoded path itself. Unlike silhouette matching,
 * this compares every sampled outline point. Contour start/order and a global
 * winding reversal do not change the identity; the relative winding of holes
 * is retained. These keys are used only with labels from this document. */
static int font_path_identity(const FontShapePath *path,uint64_t key[2],uint64_t translated[2]) {
    FontPoint points[4096];FontContour contours[64];size_t used=0,count=0,first=0,i,j;double largest=0,origin_x=1e100,origin_y=1e100;int reverse=0;
    if(path->overflow || !path->count)return 0;
    for(i=0;i<path->count;i++) { origin_x=pdf_min(origin_x,path->points[i][0]);origin_y=pdf_min(origin_y,path->points[i][1]); }
    if(!(fabs(origin_x)<=64 && fabs(origin_y)<=64))return 0;
    for(i=0;i<path->contours;i++) {
        size_t end=path->ends[i],start=used,n;double area=0;
        for(j=first;j<end;j++) {
            double x=(path->points[j][0]-origin_x)*1000000.0,y=(path->points[j][1]-origin_y)*1000000.0;
            if(!(fabs(x)<=100000000 && fabs(y)<=100000000))return 0;
            points[used++]=(FontPoint){(int32_t)round(x+1e-7),(int32_t)round(y+1e-7),1};
        }
        first=end;n=used-start;if(n>1 && !font_point_compare(points[start],points[start+n-1])) { n--;used--; }
        if(n<3) { used=start;continue; }
        for(j=0;j<n;j++) { FontPoint a=points[start+j],b=points[start+(j+1)%n];area+=(double)a.x*b.y-(double)a.y*b.x; }
        if(fabs(area)>fabs(largest)) { largest=area;reverse=area<0; }
        contours[count++]=(FontContour){points+start,n,0};
    }
    if(!count)return 0;
    for(i=0;i<count;i++) {
        FontContour *c=contours+i;int changed=1;
        if(reverse)for(j=0;j<c->count/2;j++) { FontPoint t=c->points[j];c->points[j]=c->points[c->count-1-j];c->points[c->count-1-j]=t; }
        while(changed && c->count>3) {
            changed=0;
            for(j=0;j<c->count;j++) {
                size_t n=c->count;FontPoint a=c->points[(j+n-1)%n],b=c->points[j],d=c->points[(j+1)%n];
                if(!font_point_compare(a,b) || ((int64_t)(b.x-a.x)*(d.y-b.y)==(int64_t)(b.y-a.y)*(d.x-b.x) &&
                    (int64_t)(b.x-a.x)*(d.x-b.x)+(int64_t)(b.y-a.y)*(d.y-b.y)>=0)) {
                    memmove(c->points+j,c->points+j+1,(n-j-1)*sizeof(FontPoint));c->count--;changed=1;break;
                }
            }
        }
        for(j=1;j<c->count;j++) { FontContour candidate=*c;candidate.rotation=j;if(font_contour_compare(&candidate,c)<0)c->rotation=j; }
    }
    for(i=1;i<count;i++) { FontContour value=contours[i];j=i;while(j && font_contour_compare(&value,contours+j-1)<0) { contours[j]=contours[j-1];j--; }contours[j]=value; }
    key[0]=UINT64_C(14695981039346656037);key[1]=UINT64_C(7809847782465536322);font_hash_word(key,key+1,(uint32_t)count);
    for(i=0;i<count;i++) {
        FontContour *c=contours+i;font_hash_word(key,key+1,(uint32_t)c->count);
        for(j=0;j<c->count;j++) {
            FontPoint p=c->points[(c->rotation+j)%c->count];
            font_hash_word(key,key+1,(uint32_t)p.x);font_hash_word(key,key+1,(uint32_t)p.y);
        }
    }
    translated[0]=key[0];translated[1]=key[1];
    font_hash_word(key,key+1,(uint32_t)(int32_t)round(origin_x*1000000.0));
    font_hash_word(key,key+1,(uint32_t)(int32_t)round(origin_y*1000000.0));
    return 1;
}
#ifdef PDF_FONT_DIAGNOSTICS
static uint32_t font_geometry_match_info(const FontGeometrySignature *signature,unsigned *style) {
    size_t i,lo,hi,end;unsigned count=signature->contours,flags=0;double best=1e100,second=1e100;uint32_t unicode=0;
    if(!count || count>64)return 0;
    /* Records are ordered by contour count and ink area. Solve the existing
     * area tolerance for the candidate range, retaining every eligible match. */
    lo=font_geometry_offsets[count];hi=end=font_geometry_offsets[count+1];
    while(lo<hi) { size_t mid=lo+(hi-lo)/2;if(font_geometry_records[mid].f[4]<(signature->f[4]-.0005)/1.01)lo=mid+1;else hi=mid; }
    for(i=lo;i<end && font_geometry_records[i].f[4]<=(signature->f[4]+.0005)/.99;i++) {
        const FontGeometryRecord *record=font_geometry_records+i;double score=0;unsigned j;
        for(j=0;j<10;j++) {
            double tolerance=j<4?.004:j==4?.0005+.01*record->f[4]:.003;
            double error=fabs(signature->f[j]-record->f[j])/tolerance;
            if(error>1)break;score+=error*error;
        }
        if(j!=10 || score>.8)continue;
        if(score<best) {
            if(font_shape_label(record->unicode)!=font_shape_label(unicode)) { second=best;flags=record->flags; }
            else flags=best<=score*4+.02?flags&record->flags:record->flags;
            best=score;unicode=record->unicode;
        } else if(font_shape_label(record->unicode)!=font_shape_label(unicode) && score<second)second=score;
        else if(font_shape_label(record->unicode)==font_shape_label(unicode) && score<=best*4+.02)flags&=record->flags;
    }
    if(style)*style=flags;return second<=best*4+.02?0:unicode;
}
static uint32_t font_geometry_match(const FontGeometrySignature *signature) { return font_geometry_match_info(signature,NULL); }
#endif
static int font_outline_geometry(const FontOutlines *font,size_t gid,FontGeometry *geometry) {
    FontOutline outline={0};size_t first=0,c;double scale=1.0/font->units;int result=0;
    outline.budget=1024;geometry->budget=32768;
    if(!gid || !font_outline_read(font,gid,(FontTransform){1,0,0,1,0,0},&outline,0))goto done;
    for(c=0;c<outline.contours;c++) {
        size_t end=outline.ends[c],i=first,n=end-first+1,left=n;FontRawPoint start=outline.points[first],last=outline.points[end];
        if(!start.on) {
            if(last.on) { start=last;left--; }
            else { start.x=(start.x+last.x)/2;start.y=(start.y+last.y)/2; }
        } else { i++;left--; }
        if(!font_geometry_move(geometry,start.x*scale,start.y*scale))goto done;
        while(left) {
            FontRawPoint p=outline.points[first+(i-first)%n];i++;left--;
            if(p.on) { if(!font_geometry_line(geometry,p.x*scale,p.y*scale))goto done; }
            else {
                FontRawPoint next=left?outline.points[first+(i-first)%n]:start;
                if(next.on) { if(left) { i++;left--; } }
                else { next.x=(p.x+next.x)/2;next.y=(p.y+next.y)/2; }
                if(!font_geometry_quad(geometry,p.x*scale,p.y*scale,next.x*scale,next.y*scale))goto done;
            }
        }
        if(!font_geometry_close(geometry))goto done;first=end+1;
    }
    result=1;
done:font_outline_free(&outline);return result;
}
#ifdef PDF_FONT_DIAGNOSTICS
static uint32_t font_outline_recover(const FontOutlines *font,size_t gid,FontShape *shape,FontShapeMatch *match) {
    FontShapePath path;FontGeometry geometry={0};FontGeometrySignature signature;uint32_t cp;double advance;
    font_shape_path_init(&path);geometry.path=&path;
    if(!font_outline_geometry(font,gid,&geometry) || !font_geometry_finish(&geometry,&signature))return 0;
    cp=font_geometry_match(&signature);if(cp)return cp;
    advance=font_u16(font->hmtx+4*(gid<font->metrics?gid:font->metrics-1))/(double)font->units;
    if(!font_shape_finish(&path,signature.f,advance,shape))return 0;
    *match=font_shape_match(shape,0);return font_shape_confident(*match)?match->unicode:0;
}

#endif

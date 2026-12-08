/* Type 3 character programs use the PDF graphics grammar, including nested
 * forms, stroked paths and text. Interpret once per program/resources/matrix;
 * retain only glyph outlines, metrics and explicit text, never a display list. */
typedef struct PType3Shape PType3Shape;
struct PType3Shape { FontTransform matrix;PValue *resources;PType3Glyph glyph;double wx,wy;int independent;PType3Shape *next; };
typedef struct { FontShapePath path;FontGeometry exact;unsigned char closed[64];int open; } PType3Path;
typedef struct {
    FontTransform matrix;double width,miter;unsigned cap,join;
    PFont *font;PValue *font_resources;double size,charspace,wordspace,scale,rise;PMatrix text,line;
} PType3State;
typedef struct {
    PDoc *doc;Arena arena;FontGeometry *geometry;Vec text;size_t budget;
    double wx,wy;int painted,complete,text_valid,text_private,dependent;
} PType3Context;
static int p_inline_image(PPage *,PLex *);
static int p_type3_run(PType3Context *,Str,PValue *,PType3State,unsigned);
static void p_type3_resources(PDoc *,PFont *,PValue *);
static void p_type3_end_path(PType3Path *p) {
    if(p->open) { if(!font_geometry_close(&p->exact))p->path.overflow=1;font_shape_close(&p->path);p->open=0; }
}
static int p_type3_move(PType3Path *p,double x,double y) {
    if(!(fabs(x)<=64 && fabs(y)<=64))return 0;p_type3_end_path(p);
    if(!p->path.count)p->exact.budget=32768;
    if(!font_geometry_move(&p->exact,x,y))return 0;
    font_shape_point(&p->path,x,y);p->open=1;return !p->path.overflow;
}
static int p_type3_line(PType3Path *p,double x,double y) {
    if(!p->open || !(fabs(x)<=64 && fabs(y)<=64) || !font_geometry_line(&p->exact,x,y))return 0;font_shape_point(&p->path,x,y);return !p->path.overflow;
}
static int p_type3_close(PType3Path *p) {
    size_t first=p->path.contours?p->path.ends[p->path.contours-1]:0;
    if(!p->open)return 1;if(p->path.contours==64)return 0;
    if(!p_type3_line(p,p->path.points[first][0],p->path.points[first][1]))return 0;
    p->closed[p->path.contours]=1;p_type3_end_path(p);return !p->path.overflow;
}
static int p_type3_curve(PType3Path *p,double ax,double ay,double bx,double by,double x,double y) {
    size_t n=p->path.count;double px,py;unsigned i;if(!p->open || !n)return 0;px=p->path.points[n-1][0];py=p->path.points[n-1][1];
    if(!font_geometry_curve(&p->exact,ax,ay,bx,by,x,y))return 0;
    for(i=1;i<=16;i++) { double t=i/16.0,s=1-t;font_shape_point(&p->path,s*s*s*px+3*s*s*t*ax+3*s*t*t*bx+t*t*t*x,s*s*s*py+3*s*s*t*ay+3*s*t*t*by+t*t*t*y); }return !p->path.overflow;
}
static int p_type3_polygon(FontGeometry *g,const double *xy,size_t count) {
    size_t i;if(!count || !font_geometry_move(g,xy[0],xy[1]))return 0;
    for(i=1;i<count;i++)if(!font_geometry_line(g,xy[2*i],xy[2*i+1]))return 0;return font_geometry_close(g);
}
static int p_type3_group(FontGeometry *g,int even_odd) {
    FontShapePath *path=g->path;if(!path)return 1;if(path->groups==64)return 0;
    path->group_ends[path->groups]=path->contours;path->even_odd[path->groups++]=(unsigned char)even_odd;return 1;
}
static int p_type3_filled_polygon(FontGeometry *g,const double *xy,size_t count) {
    return p_type3_polygon(g,xy,count) && p_type3_group(g,0);
}
static int p_type3_disk(FontGeometry *g,double x,double y,FontTransform m,double radius) {
    unsigned i;double points[64];for(i=0;i<32;i++) { double a=i*6.283185307179586/32,xx=cos(a)*radius,yy=sin(a)*radius;points[2*i]=x+m.a*xx+m.c*yy;points[2*i+1]=y+m.b*xx+m.d*yy; }return p_type3_filled_polygon(g,points,32);
}
static int p_type3_stroke(PType3Context *ctx,const PType3Path *path,PType3State state) {
    const FontShapePath *p=&path->path;size_t c,first=0;double det=state.matrix.a*state.matrix.d-state.matrix.b*state.matrix.c;
    if(!det || !isfinite(det))return 1;
    for(c=0;c<p->contours;c++) {
        size_t end=p->ends[c],i;
        for(i=first;i+1<end;i++) {
            double x=p->points[i][0],y=p->points[i][1],dx=p->points[i+1][0]-x,dy=p->points[i+1][1]-y;
            double ux=(state.matrix.d*dx-state.matrix.c*dy)/det,uy=(-state.matrix.b*dx+state.matrix.a*dy)/det,n=hypot(ux,uy),nx,ny,tx,ty,points[8];
            if(!n) { if(state.cap==1 && !p_type3_disk(ctx->geometry,x,y,state.matrix,state.width*.5))return 0;continue; }ux/=n;uy/=n;
            nx=(-state.matrix.a*uy+state.matrix.c*ux)*state.width*.5;ny=(-state.matrix.b*uy+state.matrix.d*ux)*state.width*.5;
            tx=(state.matrix.a*ux+state.matrix.c*uy)*state.width*.5;ty=(state.matrix.b*ux+state.matrix.d*uy)*state.width*.5;
            points[0]=x+nx;points[1]=y+ny;points[2]=x-nx;points[3]=y-ny;
            points[4]=x+dx-nx;points[5]=y+dy-ny;points[6]=x+dx+nx;points[7]=y+dy+ny;
            if(state.cap==2 && !path->closed[c]) {
                if(i==first) { points[0]-=tx;points[1]-=ty;points[2]-=tx;points[3]-=ty; }
                if(i+2==end) { points[4]+=tx;points[5]+=ty;points[6]+=tx;points[7]+=ty; }
            }
            if(!p_type3_filled_polygon(ctx->geometry,points,4))return 0;
            if(state.cap==1 && !path->closed[c]) {
                if(i==first && !p_type3_disk(ctx->geometry,x,y,state.matrix,state.width*.5))return 0;
                if(i+2==end && !p_type3_disk(ctx->geometry,x+dx,y+dy,state.matrix,state.width*.5))return 0;
            }
            if(i+2<end && state.join==1 && !p_type3_disk(ctx->geometry,x+dx,y+dy,state.matrix,state.width*.5))return 0;
            /* Join the outer edges; a bounded miter follows the PDF miter limit. */
            if(i+2<end && state.join!=1) {
                double ex=p->points[i+2][0]-(x+dx),ey=p->points[i+2][1]-(y+dy),vx=(state.matrix.d*ex-state.matrix.c*ey)/det,vy=(-state.matrix.b*ex+state.matrix.a*ey)/det,vn=hypot(vx,vy),cross=ux*vy-uy*vx;
                if(vn && fabs(cross)>1e-12) {
                    double sign=cross>0?-1:1,ax=x+dx+sign*nx,ay=y+dy+sign*ny,bnx,bny,triangle[6];vx/=vn;vy/=vn;
                    bnx=(-state.matrix.a*vy+state.matrix.c*vx)*state.width*.5;bny=(-state.matrix.b*vy+state.matrix.d*vx)*state.width*.5;
                    triangle[0]=ax;triangle[1]=ay;triangle[2]=x+dx+sign*bnx;triangle[3]=y+dy+sign*bny;triangle[4]=x+dx;triangle[5]=y+dy;
                    if(state.join==0) {
                        double k=((triangle[2]-ax)*ey-(triangle[3]-ay)*ex)/(dx*ey-dy*ex),mx=ax+k*dx,my=ay+k*dy;
                        double a=(state.matrix.d*(mx-x-dx)-state.matrix.c*(my-y-dy))/det,b=(-state.matrix.b*(mx-x-dx)+state.matrix.a*(my-y-dy))/det;
                        if(hypot(a,b)<=state.miter*state.width*.5) { triangle[4]=mx;triangle[5]=my; }
                    }
                    if(!p_type3_filled_polygon(ctx->geometry,triangle,3))return 0;
                }
            }
        }
        first=end;
    }
    return 1;
}
static int p_type3_paint(PType3Context *ctx,PType3Path *p,PType3State state,int fill,int stroke,int even_odd) {
    size_t c,first=0;p_type3_end_path(p);if(p->path.overflow)return 0;
    for(c=0;c<p->path.contours;c++) {
        size_t end=p->path.ends[c],i;double dx=0,dy=0;int direction=0;
        for(i=first+1;i<end;i++) {
            double x=p->path.points[i][0]-p->path.points[first][0],y=p->path.points[i][1]-p->path.points[first][1];
            if(stroke && (x || y))ctx->painted=1;
            if(!direction && (x || y)) { dx=x;dy=y;direction=1; }
            else if(fill && fabs(dx*y-dy*x)>1e-15)ctx->painted=1;
        }
        if(stroke && state.cap==1 && end>first)ctx->painted=1;first=end;
    }
    first=0;
    if(fill) {
        FontGeometry *g=ctx->geometry;double saved[6]={g->area,g->mx,g->my,g->mxx,g->myy,g->mxy};unsigned contours=g->contours;
        for(c=0;c<p->path.contours;c++) {
            size_t end=p->path.ends[c];if(end>first && !p_type3_polygon(g,p->path.points[first],end-first))return 0;first=end;
        }
        /* Keep sampled paths for strokes and path identities, but retain the
         * original curves' exact moments and extrema for glyph recognition. */
        g->area=saved[0]+p->exact.area;g->mx=saved[1]+p->exact.mx;g->my=saved[2]+p->exact.my;
        g->mxx=saved[3]+p->exact.mxx;g->myy=saved[4]+p->exact.myy;g->mxy=saved[5]+p->exact.mxy;g->contours=contours+p->exact.contours;
        if(p->path.count) { g->min_x=pdf_min(g->min_x,p->exact.min_x);g->min_y=pdf_min(g->min_y,p->exact.min_y);g->max_x=pdf_max(g->max_x,p->exact.max_x);g->max_y=pdf_max(g->max_y,p->exact.max_y); }
    }
    if(fill && p->path.count && !p_type3_group(ctx->geometry,even_odd))return 0;
    if(stroke && !p_type3_stroke(ctx,p,state))return 0;
    memset(p,0,sizeof(*p));return 1;
}
static int p_type3_text(PType3Context *ctx,PType3State *s,Str text) {
    size_t at=0;if(!s->font)return 0;
    if(s->font->type3)p_type3_resources(ctx->doc,s->font,s->font_resources);
    while(at<text.n) {
        uint32_t code;unsigned bytes=p_font_code(s->font,(Str){text.p+at,text.n-at},&code);PCharacter ch;size_t pos=0;
        if(!bytes || !p_character(ctx->doc,s->font,code,bytes,&ch))return 0;at+=bytes;ctx->painted=1;
        do {
            uint32_t cp=ch.text.p?p_utf16(ch.text,&pos):ch.unicode;unsigned char out[4];size_t count=0;
            if(cp==0xfffd)ctx->text_valid=0;
            if(font_unicode_private(cp))ctx->text_private=1;
            if(cp && cp!=0xfeff && !font_utf16_write(out,&count,cp))return 0;
            { size_t i;for(i=0;i<count;i++) { unsigned char *byte=ds_push_uninit(&ctx->arena,&ctx->text,1);if(!byte)return 0;*byte=out[i]; } }
        } while(ch.text.p && pos<ch.text.n);
    }
    return 1;
}
static int p_type3_run(PType3Context *ctx,Str data,PValue *resources,PType3State state,unsigned depth) {
    PLex lex={ctx->doc,&ctx->arena,data,0};PValue *args[32],*token;PType3State saved[16];size_t n=0,stack=0;unsigned compatibility=0;
    struct { size_t first;Str actual;int supplied,valid,private_use; } marks[PDF_MAX_DEPTH];size_t nmarks=0;
    PType3Path *path=ds_alloc(&ctx->arena,sizeof(*path));if(!path || depth>8 || data.n>1048576)return 0;
    lex.content=1;
    while(lex.pos<data.n) {
        Str op;size_t i;double v[6]={0};int numeric=1;
        p_skip(&lex);if(lex.pos==data.n)break;if(!ctx->budget--)return 0;
        token=p_value(&lex,0);if(!token)return 0;
        if(token->kind!=P_WORD || ds_is(token->str,"true") || ds_is(token->str,"false")) { if(n==32)return 0;args[n++]=token;continue; }
        op=token->str;for(i=0;i<n;i++)if(args[i]->kind!=P_NUM)numeric=0;else if(i<6)v[i]=p_number(args[i]);
        if(ds_is(op,"q")) { if(n || stack==16)return 0;saved[stack++]=state; }
        else if(ds_is(op,"Q")) { if(n || !stack)return 0;state=saved[--stack]; }
        else if(ds_is(op,"cm")) { if(n!=6 || !numeric)return 0;state.matrix=font_transform(state.matrix,(FontTransform){v[0],v[1],v[2],v[3],v[4],v[5]}); }
        else if(ds_is(op,"d0") || ds_is(op,"d1")) { if(!numeric || n!=(ds_is(op,"d0")?2u:6u))return 0;if(!depth) { ctx->wx=v[0];ctx->wy=v[1]; } }
        else if(ds_is(op,"w")) { if(n!=1 || !numeric || v[0]<0)return 0;state.width=v[0]; }
        else if(ds_is(op,"J") || ds_is(op,"j")) { if(n!=1 || !numeric || v[0]<0 || v[0]>2)return 0;if(ds_is(op,"J"))state.cap=(unsigned)v[0];else state.join=(unsigned)v[0]; }
        else if(ds_is(op,"M")) { if(n!=1 || !numeric || v[0]<1)return 0;state.miter=v[0]; }
        else if(ds_is(op,"m") || ds_is(op,"l")) {
            double x,y;if(n!=2 || !numeric)return 0;x=state.matrix.a*v[0]+state.matrix.c*v[1]+state.matrix.e;y=state.matrix.b*v[0]+state.matrix.d*v[1]+state.matrix.f;
            if(!(ds_is(op,"m")?p_type3_move(path,x,y):p_type3_line(path,x,y)))return 0;
        } else if(ds_is(op,"c") || ds_is(op,"v") || ds_is(op,"y")) {
            double ax,ay,bx,by,x,y;int full=ds_is(op,"c");size_t last=path->path.count;
            if(!path->open || !last || !numeric || n!=(full?6u:4u))return 0;
            ax=ds_is(op,"v")?path->path.points[last-1][0]:state.matrix.a*v[0]+state.matrix.c*v[1]+state.matrix.e;
            ay=ds_is(op,"v")?path->path.points[last-1][1]:state.matrix.b*v[0]+state.matrix.d*v[1]+state.matrix.f;
            x=state.matrix.a*v[n-2]+state.matrix.c*v[n-1]+state.matrix.e;y=state.matrix.b*v[n-2]+state.matrix.d*v[n-1]+state.matrix.f;
            i=full?2:0;bx=ds_is(op,"y")?x:state.matrix.a*v[i]+state.matrix.c*v[i+1]+state.matrix.e;by=ds_is(op,"y")?y:state.matrix.b*v[i]+state.matrix.d*v[i+1]+state.matrix.f;
            if(!p_type3_curve(path,ax,ay,bx,by,x,y))return 0;
        } else if(ds_is(op,"re")) {
            if(n!=4 || !numeric)return 0;for(i=0;i<4;i++) { double x=v[0]+((i==1 || i==2)?v[2]:0),y=v[1]+(i>=2?v[3]:0),xx=state.matrix.a*x+state.matrix.c*y+state.matrix.e,yy=state.matrix.b*x+state.matrix.d*y+state.matrix.f;
                if(!(i?p_type3_line(path,xx,yy):p_type3_move(path,xx,yy)))return 0; }if(!p_type3_close(path))return 0;
        } else if(ds_is(op,"h")) { if(n || !p_type3_close(path))return 0; }
        else if(ds_is(op,"f") || ds_is(op,"F") || ds_is(op,"f*") || ds_is(op,"S") || ds_is(op,"s") || ds_is(op,"B") || ds_is(op,"B*") || ds_is(op,"b") || ds_is(op,"b*")) {
            int stroke=op.p[0]=='S' || op.p[0]=='s' || op.p[0]=='B' || op.p[0]=='b',fill=op.p[0]!='S' && op.p[0]!='s';
            if(n || ((op.p[0]=='s' || op.p[0]=='b') && !p_type3_close(path)) || !p_type3_paint(ctx,path,state,fill,stroke,op.p[op.n-1]=='*'))return 0;
        } else if(ds_is(op,"n")) { if(n)return 0;memset(path,0,sizeof(*path)); }
        else if(ds_is(op,"W") || ds_is(op,"W*")) { if(n)return 0;ctx->complete=0; }
        else if(ds_is(op,"Do")) {
            PValue *objects,*object=NULL,*matrix,*child;PType3State next=state;Str stream;
            if(n!=1 || args[0]->kind!=P_NAME)return 0;ctx->dependent=1;objects=p_field(ctx->doc,resources,"XObject");
            if(objects && objects->kind==P_DICT)for(i=0;i<objects->count;i++)if(ds_eq(objects->pairs[i].key,args[0]->str))object=p_optional_font_object(ctx->doc,objects->pairs[i].value,&stream);
            if(!object)return 0;
            if(p_named(p_get(object,"Subtype"),"Form")) {
                matrix=p_field(ctx->doc,object,"Matrix");if(matrix && matrix->kind==P_ARRAY && matrix->count==6) { double a[6];for(i=0;i<6;i++)a[i]=p_num(matrix->items[i],0);next.matrix=font_transform(next.matrix,(FontTransform){a[0],a[1],a[2],a[3],a[4],a[5]}); }
                child=p_field(ctx->doc,object,"Resources");if(!p_type3_run(ctx,stream,child?child:resources,next,depth+1))return 0;
            } else { ctx->painted=1;ctx->complete=0; }
        } else if(ds_is(op,"BI")) {
            PPage page={0};page.doc=ctx->doc;if(n || !p_inline_image(&page,&lex))return 0;ctx->painted=1;ctx->complete=0;
        } else if(ds_is(op,"gs")) {
            PValue *dict,*gs=NULL;if(n!=1 || args[0]->kind!=P_NAME)return 0;ctx->dependent=1;dict=p_field(ctx->doc,resources,"ExtGState");
            if(dict && dict->kind==P_DICT)for(i=0;i<dict->count;i++)if(ds_eq(dict->pairs[i].key,args[0]->str))gs=p_resolve(ctx->doc,dict->pairs[i].value);
            if(!gs)return 0;state.width=p_num(p_field(ctx->doc,gs,"LW"),state.width);state.cap=(unsigned)p_size(p_field(ctx->doc,gs,"LC"),state.cap);state.join=(unsigned)p_size(p_field(ctx->doc,gs,"LJ"),state.join);state.miter=p_num(p_field(ctx->doc,gs,"ML"),state.miter);
            { PValue *font=p_field(ctx->doc,gs,"Font");if(font && font->kind==P_ARRAY && font->count>=2) {
                if(!(state.font=p_font(ctx->doc,font->items[0])))return 0;
                state.size=p_num(p_resolve(ctx->doc,font->items[1]),state.size);state.font_resources=resources;
            } }
        } else if(ds_is(op,"BMC") || ds_is(op,"BDC")) {
            PValue *props=NULL,*actual;
            if(n!=(ds_is(op,"BDC")?2u:1u) || nmarks==PDF_MAX_DEPTH)return 0;
            if(n==2) {
                props=args[1];if(props->kind==P_NAME) {
                    PValue *dict;ctx->dependent=1;dict=p_field(ctx->doc,resources,"Properties");props=NULL;
                    if(dict && dict->kind==P_DICT)for(i=0;i<dict->count;i++)if(ds_eq(dict->pairs[i].key,args[1]->str))props=dict->pairs[i].value;
                }
            }
            actual=p_field(ctx->doc,props,"ActualText");marks[nmarks].first=ctx->text.n;marks[nmarks].valid=ctx->text_valid;marks[nmarks].private_use=ctx->text_private;
            marks[nmarks].supplied=actual && actual->kind==P_STRING;marks[nmarks++].actual=actual?actual->str:(Str){0};
        } else if(ds_is(op,"EMC")) {
            if(n)return 0;if(nmarks) {
                nmarks--;if(marks[nmarks].supplied) {
                    PTextString text=p_text_string(marks[nmarks].actual);uint32_t cp;
                    ctx->text.n=marks[nmarks].first;ctx->text_valid=marks[nmarks].valid;ctx->text_private=marks[nmarks].private_use;
                    while(p_text_string_next(&text,&cp)) {
                        unsigned char out[4];size_t count=0,j;if(cp==0xfffd)ctx->text_valid=0;if(font_unicode_private(cp))ctx->text_private=1;
                        if(cp && !font_utf16_write(out,&count,cp))return 0;
                        for(j=0;j<count;j++) { unsigned char *byte=ds_push_uninit(&ctx->arena,&ctx->text,1);if(!byte)return 0;*byte=out[j]; }
                    }
                }
            }
        } else if(ds_is(op,"BT")) { state.text=state.line=p_identity(); }
        else if(ds_is(op,"Tf")) {
            PValue *dict,*font=NULL;if(n!=2 || args[0]->kind!=P_NAME || args[1]->kind!=P_NUM)return 0;ctx->dependent=1;dict=p_field(ctx->doc,resources,"Font");
            if(dict && dict->kind==P_DICT)for(i=0;i<dict->count;i++)if(ds_eq(dict->pairs[i].key,args[0]->str))font=dict->pairs[i].value;
            if(!font || !(state.font=p_font(ctx->doc,font)))return 0;state.size=p_number(args[1]);
            state.font_resources=resources;
        } else if(ds_is(op,"Tj") || ds_is(op,"'") || ds_is(op,"\"")) {
            size_t needed=ds_is(op,"\"")?3:1;if(n!=needed || args[n-1]->kind!=P_STRING || !p_type3_text(ctx,&state,args[n-1]->str))return 0;
        } else if(ds_is(op,"TJ")) {
            if(n!=1 || args[0]->kind!=P_ARRAY)return 0;for(i=0;i<args[0]->count;i++) { PValue *item=args[0]->items[i];if(item->kind==P_STRING && !p_type3_text(ctx,&state,item->str))return 0; }
        } else if(ds_is(op,"d")) { if(n!=2 || args[0]->kind!=P_ARRAY)return 0;if(args[0]->count)ctx->complete=0; }
        else if(ds_is(op,"BX"))compatibility++;
        else if(ds_is(op,"EX")) { if(compatibility)compatibility--; }
        else if(!(ds_is(op,"g") || ds_is(op,"G") || ds_is(op,"rg") || ds_is(op,"RG") || ds_is(op,"k") || ds_is(op,"K") || ds_is(op,"cs") || ds_is(op,"CS") || ds_is(op,"sc") || ds_is(op,"SC") || ds_is(op,"scn") || ds_is(op,"SCN") || ds_is(op,"ri") || ds_is(op,"i") || ds_is(op,"ET") || ds_is(op,"Tm") || ds_is(op,"Td") || ds_is(op,"TD") || ds_is(op,"T*") || ds_is(op,"Tc") || ds_is(op,"Tw") || ds_is(op,"Tz") || ds_is(op,"TL") || ds_is(op,"Tr") || ds_is(op,"Ts") || ds_is(op,"BMC") || ds_is(op,"BDC") || ds_is(op,"EMC") || ds_is(op,"MP") || ds_is(op,"DP")) && !compatibility)return 0;
        n=0;
    }
    return !n;
}
static int p_type3_outline(PDoc *doc,PFont *font,Str data,FontTransform matrix,FontGeometry *geometry,double *wx,double *wy,PType3Glyph *glyph,int *independent) {
    PType3Context ctx={0};PType3State state={0};int ok;doc2struct_error local={{0}},*saved=doc->error;
    PValue *resources=font->type3_resources;PType3Glyph *glyphs=font->type3_glyphs;PCharacter *characters=font->characters[0];
    if(doc->type3_depth>=4)return 0;
    ctx.doc=doc;ctx.geometry=geometry;ctx.budget=65536;ctx.complete=ctx.text_valid=1;ctx.arena.pool=doc->pool;
    state.matrix=matrix;state.width=1;state.miter=10;state.scale=1;state.text=state.line=p_identity();doc->error=&local;
    doc->type3_depth++;ok=p_type3_run(&ctx,data,font->type3_resources,state,0);doc->type3_depth--;
    /* Nested text can bind this same font to another resource dictionary.
     * Restore its caller's binding, including the in-progress glyph cache. */
    font->type3_resources=resources;font->type3_glyphs=glyphs;font->characters[0]=characters;
    *wx=ctx.wx;*wy=ctx.wy;glyph->ink=ctx.painted;
    if(ok && ctx.text_valid && ctx.text.n) {
        glyph->text=ds_copy(&doc->arena,(Str){ctx.text.p,ctx.text.n});if(!glyph->text.p)ok=0;
        else glyph->source=ctx.text_private?P_UNICODE_PRIVATE:P_UNICODE_PROGRAM;
    }
    if(ctx.arena.error[0])p_error(doc,"out of memory interpreting Type 3 font");
    doc->error=saved;
    if(doc->failed && !doc->arena.error[0] && !strstr(local.message,"out of memory"))doc->failed=0;
    else if(doc->failed && saved)snprintf(saved->message,sizeof(saved->message),"%s",local.message);
    *independent=ok && ctx.complete && !doc->failed && !ctx.dependent;
    ds_arena_free(&ctx.arena);return ok && ctx.complete && !doc->failed;
}
static void p_type3_resources(PDoc *doc,PFont *font,PValue *inherited) {
    PValue *own=p_field(doc,font->dict,"Resources"),*resources=own?own:inherited;
    if(!font->type3_bound || font->type3_resources!=resources) {
        font->type3_bound=1;font->type3_resources=resources;
#ifdef DS_UPSTREAM_FONTS
        if(font->upstream_font) {
            /* CPDF_Type3Font::SetPageResources does not clear cache_map_.
             * Loaded glyphs and their font encodings remain stable; declared
             * d1 metrics are independent of page resources too. Keep the same
             * document-local lifetime for the native copies of those values. */
            p_upstream_resources(doc,font,resources);return;
        }
#endif
        font->type3_glyphs=NULL;font->characters[0]=NULL;
    }
}
static PType3Glyph *p_type3_info(PDoc *doc,PFont *font,uint32_t code) {
    PType3Glyph *glyph;PValue *procs,*procedure=NULL,*widths;Str name={0},data;size_t i,first;double wx=0,wy=0;
    FontGeometry geometry={0};FontGeometrySignature signature;
    if(code>=256)return NULL;
    if(!font->type3_glyphs) { font->type3_glyphs=ds_alloc(&doc->arena,256*sizeof(*glyph));if(!font->type3_glyphs) { p_error(doc,"out of memory decoding Type 3 font");return NULL; } }
    glyph=font->type3_glyphs+code;if(glyph->ready)return glyph;glyph->ready=1;
#ifdef DS_UPSTREAM_FONTS
    if(font->upstream_font) {
        PCharacter character;if(!p_upstream_character(doc,font,code,&character))return NULL;
        glyph->box[0]=character.upstream.box[0]/1000.0;glyph->box[1]=character.upstream.box[1]/1000.0;
        glyph->box[2]=character.upstream.box[2]/1000.0;glyph->box[3]=character.upstream.box[3]/1000.0;
        glyph->advance_x=character.width/1000.0;glyph->decoded=1;
        glyph->ink=glyph->box[2]>glyph->box[0] && glyph->box[3]>glyph->box[1];return glyph;
    }
#endif
    { PValue *box=p_field(doc,font->dict,"FontBBox");
      if(box && box->kind==P_ARRAY && box->count==4) {
          FontTransform m=font->type3_matrix;glyph->box[0]=glyph->box[1]=1e100;glyph->box[2]=glyph->box[3]=-1e100;
          for(i=0;i<4;i++) { double x=p_num(box->items[(i==1 || i==2)?2:0],0),y=p_num(box->items[i>=2?3:1],0),xx=m.a*x+m.c*y+m.e,yy=m.b*x+m.d*y+m.f;
              glyph->box[0]=pdf_min(glyph->box[0],xx);glyph->box[1]=pdf_min(glyph->box[1],yy);glyph->box[2]=pdf_max(glyph->box[2],xx);glyph->box[3]=pdf_max(glyph->box[3],yy);
          }
      }
    }
    for(i=0;i<font->unknown_names.n;i++) { PFontName *entry=(PFontName *)font->unknown_names.p+i;if(entry->code==code)name=entry->name; }
    procs=p_optional_font_object(doc,p_get(font->dict,"CharProcs"),NULL);
    if(doc->failed)return NULL;
    if(procs && procs->kind==P_DICT) {
        for(i=0;i<procs->count;i++) if((name.p && ds_eq(procs->pairs[i].key,name)) || (!name.p && font->simple[code] && font_named_unicode((const unsigned char *)procs->pairs[i].key.p,procs->pairs[i].key.n)==font->simple[code])) {
            procedure=p_optional_font_object(doc,procs->pairs[i].value,&data);break;
        }
    }
    if(doc->failed)return NULL;
    if(procedure && procedure->has_stream) {
        PType3Shape *first=ds_map_get(&doc->type3_programs,data),*shape=first;
        while(shape && (memcmp(&shape->matrix,&font->type3_matrix,sizeof(shape->matrix)) || (!shape->independent && shape->resources!=font->type3_resources)))shape=shape->next;
        if(shape) { *glyph=shape->glyph;wx=shape->wx;wy=shape->wy; }
        else {
            FontShapePath path;int independent=0; font_shape_path_init(&path);
            geometry.budget=32768;geometry.path=&path;
            glyph->decoded=p_type3_outline(doc,font,data,font->type3_matrix,&geometry,&wx,&wy,glyph,&independent);
            if(glyph->decoded && font_geometry_finish(&geometry,&signature)) {
                glyph->ink=1;memcpy(glyph->box,signature.f,4*sizeof(double));
                if(!glyph->unicode && !glyph->text.p) {
                    glyph->unicode=font_geometry_identify(&signature);
                    if(glyph->unicode)glyph->source=P_UNICODE_SHAPE;
                }
            }
            shape=ds_alloc_uninit(&doc->arena,sizeof(*shape));
            if(!shape)return p_error(doc,"out of memory caching Type 3 outline"),NULL;
            *shape=(PType3Shape){font->type3_matrix,font->type3_resources,*glyph,wx,wy,independent,first};
            if(!ds_map_put(&doc->arena,&doc->type3_programs,data,shape))return NULL;
        }
    }
    widths=p_field(doc,font->dict,"Widths");first=p_size(p_field(doc,font->dict,"FirstChar"),0);
    if(widths && widths->kind==P_ARRAY && code>=first && code-first<widths->count)wx=p_num(p_resolve(doc,widths->items[code-first]),wx);
    glyph->advance_x=font->type3_matrix.a*wx+font->type3_matrix.c*wy;glyph->advance_y=font->type3_matrix.b*wx+font->type3_matrix.d*wy;
    if(glyph->decoded && !glyph->ink)glyph->unicode=(glyph->advance_x || glyph->advance_y)?32:0;
    if(!glyph->ink) { glyph->box[0]=0;glyph->box[1]=-.2;glyph->box[2]=pdf_max(.2,fabs(glyph->advance_x));glyph->box[3]=.8; }
    return glyph;
}
static int p_show_type3_sequence(PPage *p,PFrame *frame,PTextSource *source) {
    PState *s=&frame->state;PFont *font=s->font;PMatrix tm=frame->text.tm;int space=frame->pending_space;
#ifdef DS_UPSTREAM_FONTS
    if(p->text && font->upstream_font)return p_text_ink_sequence(p,frame,source);
#endif
    PMatrix world=p_multiply(p->display,s->ctm),basis=p_multiply(world,tm);
    double dx=basis.a*font->type3_matrix.a*s->scale+basis.c*font->type3_matrix.b;
    double dy=basis.b*font->type3_matrix.a*s->scale+basis.d*font->type3_matrix.b,norm=hypot(dx,dy);
    double height=fabs(s->size)*hypot(basis.c,basis.d),a=basis.a*s->size*s->scale,b=basis.b*s->size*s->scale,c=basis.c*s->size,d=basis.d*s->size;
    size_t run=++p->text_run;
    PTextUnit unit_basis=p_text_unit_template(s,run,basis,NULL);
    PTextSpacing spacing;if(!p_spacing_prepare(p,s,tm,*source,&spacing))return 0;
    /* Type 3 drawings can have a separate semantic text layer. Keep character
     * geometry until those independent source layers have been reconciled. */
    if(p->text) { p->replay=1;return 0; }
    p_type3_resources(p->doc,font,frame->resources);if(p->doc->failed)return 0;
    if(norm && isfinite(norm)) { dx/=norm;dy/=norm; }
    for(;;) {
        Str text={0};double adjustment=0;size_t at=0;int kind=p_next_text(p,source,&text,&adjustment);
        if(kind<0)return 0;if(!kind)break;
        if(kind==2) { double shift=-adjustment*s->size/1000;spacing.adjustment+=adjustment;p_translate(&tm,shift*s->scale,0);continue; }
        while(at<text.n) {
            uint32_t code=(unsigned char)text.p[at++];PType3Glyph *info=p_type3_info(p->doc,font,code);PCharacter character;
            size_t u=0,first=p->glyphs.n;double x,y,x0,x1,y0,y1,left,right,top,bottom;
            if(!info || !p_character(p->doc,font,code,1,&character))return 0;
            if(p_spacing_before(s,&spacing,&character))space=1;
            p_point(world,tm.e,tm.f,&x,&y);x+=basis.c*s->rise;y+=basis.d*s->rise;
            x0=a*info->box[0];x1=a*info->box[2];y0=c*info->box[1];y1=c*info->box[3];
            left=x+pdf_min(x0,x1)+pdf_min(y0,y1);right=x+pdf_max(x0,x1)+pdf_max(y0,y1);
            x0=b*info->box[0];x1=b*info->box[2];y0=d*info->box[1];y1=d*info->box[3];
            top=y+pdf_min(x0,x1)+pdf_min(y0,y1);bottom=y+pdf_max(x0,x1)+pdf_max(y0,y1);
            do {
                uint32_t cp=character.text.p?p_utf16(character.text,&u):character.unicode;doc2struct_pdf_glyph g,*stored;
                if(cp==0xfeff && u==2)continue;if(p_space(cp)) { space=1;continue; }if(cp<32)continue;
                if(!norm || !isfinite(norm))continue;
                g=(doc2struct_pdf_glyph){.left=left,.right=right,.top=top,.bottom=bottom,
                    .x=x,.y=y,.font=height,.dx=dx,.dy=dy,
                    .unicode=cp,.flags=font->flags|info->flags,.space_before=space};
                if(!isfinite(g.left+g.right+g.top+g.bottom+g.x+g.y+g.font))return p_error(p->doc,"invalid PDF text transform");
                if(p->text) {
                    if(!p_text_scalar(p,&g,cp))return 0;
                } else { stored=p_glyph_slot(p);if(!stored)return 0;*stored=g; }
                space=0;
            } while(character.text.p && u<character.text.n);
            if(!p_text_unit(p,&unit_basis,first,p->glyphs.n,code,1,character.source))return 0;
            p_translate(&tm,(info->advance_x*s->size+s->charspace+(code==32?s->wordspace:0))*s->scale,info->advance_y*s->size);
        }
    }
    frame->text.tm=tm;frame->pending_space=space;return 1;
}

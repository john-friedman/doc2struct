/* PDF operators update a compact graphics/text state and append only glyphs
 * and useful vector rules. Images are skipped; no rendering objects exist. */
typedef struct { double a,b,c,d,e,f; } PMatrix;
static PMatrix p_identity(void) { return (PMatrix){1,0,0,1,0,0}; }
static PMatrix p_multiply(PMatrix a,PMatrix b) {
    return (PMatrix){a.a*b.a+a.c*b.b,a.b*b.a+a.d*b.b,a.a*b.c+a.c*b.d,a.b*b.c+a.d*b.d,
                     a.a*b.e+a.c*b.f+a.e,a.b*b.e+a.d*b.f+a.f};
}
static void p_point(PMatrix m,double x,double y,double *ox,double *oy) { *ox=m.a*x+m.c*y+m.e;*oy=m.b*x+m.d*y+m.f; }
static void p_translate(PMatrix *m,double x,double y) { m->e+=m->a*x+m->c*y;m->f+=m->b*x+m->d*y; }
typedef struct {
    PMatrix ctm;
    PFont *font;
    double size,charspace,wordspace,scale,leading,rise,stroke;
    int render;
} PState;
typedef struct { PMatrix tm,line; int in_text; } PText;
typedef struct { size_t first; Str actual; int has_actual; } PMark;
typedef struct { double ax,ay,bx,by; } PSegment;
/* One payload: a number, borrowed slice, or up to 16 decoded bytes. Kind 0
 * means adjustment, 1 borrowed text, and 2+n an inline string of n bytes. */
typedef struct { union { Str value;double adjustment;unsigned char small[16]; };size_t kind; } PTextItem;
typedef struct { PValue *resources;Str name;PFont *font; } PFontBinding;
typedef struct { int horizontal;double top,bottom,font,dx,origin_y; } PGlyphGeometry;
/* Keep the original PDF character as a unit: a ligature may emit several
 * Unicode scalars at one origin. Font provenance and paint order are private
 * extraction state and do not alter the public glyph ABI. */
typedef struct {
    PFont *font;
    size_t first,end,run;
    uint32_t code;
    unsigned bytes,source;
    int render;
    double font_size,xunit,yunit;
} PTextUnit;
typedef struct { doc2struct_pdf_glyph glyph;double width,xunit;int valid; } PTextBoundary;
#ifdef DS_UPSTREAM_FONTS
typedef struct { PFont *font;uint32_t code;size_t scalars;double x,y,xunit,yunit,dx,dy; } PInkRecent;
typedef struct {
    PFont *font;double font_size,left,right,top,bottom,last_width;
    doc2struct_pdf_glyph first;uint64_t hash;size_t count;
    const uint32_t *codes;
} PInkRun;
#endif
typedef struct {
    PDoc *doc;
    Arena arena;
    Vec glyphs,rules,units;
    size_t text_run;
    PdfTextPage text_storage,*text;
    PTextBoundary text_boundary;
#ifdef DS_UPSTREAM_FONTS
    PInkRecent ink_recent[7];size_t ink_head,ink_count;
    PInkRun ink_runs[5];size_t ink_nrun,ink_runhead;
    Vec ink_codes[6];size_t ink_codehead,ink_glyphs;
#endif
    int replay;
    PFontBinding font_bindings[16];
    Map streams;
    PValue *token_values[PDF_MAX_DEPTH+1];
    PValue **token_elements[PDF_MAX_DEPTH+1];
    PTextItem *text_items[PDF_MAX_DEPTH+1];
    PState *saved_states[PDF_MAX_DEPTH+1];
    size_t saved_capacity[PDF_MAX_DEPTH+1];
    PMark *marked_states[PDF_MAX_DEPTH+1];
    PMatrix display;
    PValue *page,*resources;
    int forms_checked,has_forms;
    doc2struct_pdf_page view;
    const PdfOptions *options;
    int vectors;
    size_t operations;
} PPage;
static PTextUnit p_text_unit_template(const PState *state,size_t run,PMatrix matrix,const PInkGeometry *ink) {
    PTextUnit unit={0};unit.font=state->font;unit.run=run;unit.render=state->render;unit.font_size=state->size;
#ifdef DS_UPSTREAM_FONTS
    if(state->font->upstream_font && ink) { unit.xunit=ink->xunit;unit.yunit=ink->yunit;return unit; }
#else
    (void)ink;
#endif
    unit.xunit=fabs(state->size)*hypot(matrix.a*state->scale,matrix.b*state->scale);
    unit.yunit=fabs(state->size)*hypot(matrix.c,matrix.d);return unit;
}
static int p_text_unit(PPage *p,const PTextUnit *basis,size_t first,size_t end,
                       uint32_t code,unsigned bytes,unsigned source) {
    PTextUnit *unit;
    if(first==end)return 1;
    unit=ds_push_uninit(&p->arena,&p->units,sizeof(*unit));
    if(!unit)return p_error(p->doc,"out of memory retaining PDF character provenance");
    *unit=*basis;unit->first=first;unit->end=end;unit->code=code;unit->bytes=bytes;unit->source=source;return 1;
}
static Str p_content_stream(PPage *p,PValue *value) {
    Str key,data,*cached;PValue *object=p_resolve(p->doc,value);
    key=(Str){(const char *)&object,sizeof(object)};cached=ds_map_get(&p->streams,key);
    if(cached) return *cached;
    data=p_page_stream(p->doc,object,&p->arena);if(p->doc->failed) return (Str){0};
    key=ds_copy(&p->arena,key);cached=ds_alloc(&p->arena,sizeof(*cached));
    if(!key.p || !cached || !ds_map_put(&p->arena,&p->streams,key,cached)) { p_error(p->doc,"out of memory caching PDF page streams");return (Str){0}; }
    *cached=data;return data;
}
typedef struct {
    PState state,*saved;
    PText text;
    size_t nsaved;
    PMark *marks;
    size_t nmarks;
    PValue *resources;
    Vec path;
    double x,y,sx,sy;
    int path_started,path_curved;
    int pending_space;
} PFrame;
static void p_type3_resources(PDoc *,PFont *,PValue *);
static PGlyphGeometry p_glyph_geometry(const PState *s,PMatrix m) {
    PGlyphGeometry g={0};double ax=m.a*s->scale;
#ifdef DS_UPSTREAM_FONTS
    if(s->font->upstream_font)return g;
#endif
    if(!s->font->vertical_mode && m.b==0 && m.c==0 && ax!=0 && isfinite(ax)) {
        double a=m.d*(s->font->descent*s->size/1000+s->rise);
        double b=m.d*(s->font->ascent*s->size/1000+s->rise);
        if(isfinite(a+b)) {
            g.horizontal=1;g.top=pdf_min(a,b);g.bottom=pdf_max(a,b);
            g.font=fabs(s->size)*fabs(m.d);g.dx=ax>0?1:-1;g.origin_y=m.d*s->rise;
        }
    }
    return g;
}
static PDF_INLINE void p_horizontal_glyph(doc2struct_pdf_glyph *g,const PGlyphGeometry *geometry,
                                          double x,double y,double width,uint32_t unicode,unsigned flags,int space) {
    g->left=(width<0?width:0)+x;g->right=(width>0?width:0)+x;
    g->top=geometry->top+y;g->bottom=geometry->bottom+y;
    g->x=x;g->y=geometry->origin_y+y;g->font=geometry->font;
    g->dx=geometry->dx;g->dy=0;g->unicode=unicode;g->flags=flags;g->space_before=space;
}
static inline doc2struct_pdf_glyph *p_glyph_slot(PPage *p) {
    Vec *v=&p->glyphs;
    if(v->n==v->cap) {
        size_t maximum=PDF_MAX_STREAM/sizeof(doc2struct_pdf_glyph);
        size_t cap=v->cap?v->cap*2:256;void *grown;
        if(cap>maximum) cap=maximum;
        if(cap<=v->n) { p_error(p->doc,"PDF page glyph limit");return NULL; }
        grown=ds_alloc_uninit(&p->arena,cap*sizeof(doc2struct_pdf_glyph));
        if(!grown) { p_error(p->doc,"out of memory decoding PDF page");return NULL; }
        if(v->n) memcpy(grown,v->p,v->n*sizeof(doc2struct_pdf_glyph));v->p=grown;v->cap=cap;
    }
    return (doc2struct_pdf_glyph *)v->p+v->n++;
}
static int p_glyph_general(PPage *p,PState *s,PMatrix m,uint32_t unicode,double width,double vx,double vy,int space) {
    doc2struct_pdf_glyph *g;double left=vx,bottom=vy+s->font->descent*s->size/1000,top=vy+s->font->ascent*s->size/1000;
    double right=left+width,xx[4],yy[4],dx=m.a*s->scale,dy=m.b*s->scale,norm=hypot(dx,dy);
    if(p->glyphs.n>=PDF_MAX_STREAM/sizeof(*g)) return p_error(p->doc,"PDF page glyph limit");
    if(!norm || !isfinite(norm) || !isfinite(top+bottom+left+right)) return 1;
    g=p_glyph_slot(p);if(!g) return 0;
    p_point(m,left*s->scale,bottom+s->rise,xx,yy);p_point(m,right*s->scale,bottom+s->rise,xx+1,yy+1);
    p_point(m,left*s->scale,top+s->rise,xx+2,yy+2);p_point(m,right*s->scale,top+s->rise,xx+3,yy+3);
    g->left=pdf_min(pdf_min(xx[0],xx[1]),pdf_min(xx[2],xx[3]));g->right=pdf_max(pdf_max(xx[0],xx[1]),pdf_max(xx[2],xx[3]));
    g->top=pdf_min(pdf_min(yy[0],yy[1]),pdf_min(yy[2],yy[3]));g->bottom=pdf_max(pdf_max(yy[0],yy[1]),pdf_max(yy[2],yy[3]));
    p_point(m,vx*s->scale,vy+s->rise,&g->x,&g->y);
    g->font=fabs(s->size)*hypot(m.c,m.d);g->dx=dx/norm;g->dy=dy/norm;
    if(s->font->vertical_mode) { norm=hypot(m.c,m.d);if(norm) { g->dx=-m.c/norm;g->dy=-m.d/norm; } }
    g->unicode=unicode;g->flags=s->font->flags;g->space_before=space;
    if(!isfinite(g->left+g->right+g->top+g->bottom+g->x+g->y+g->font)) return p_error(p->doc,"invalid PDF text transform");
    return 1;
}
#ifdef DS_UPSTREAM_FONTS
static int p_upstream_position(PPage *p,const PState *s,PMatrix m,PCharacter *character,const PInkGeometry *geometry,uint32_t unicode,double vx,double vy,int space,doc2struct_pdf_glyph *g) {
    /* Only translation changes between ordinary glyphs. Cache the exact ink
     * transform per character/text state, including skew and vertical origins. */
    if(character->ink_generation!=geometry->generation) {
        const int *box=character->upstream.box;double xx[4],yy[4],scale=s->size/1000;PMatrix linear=m;
        double left=box[0]*scale+vx,right=box[2]*scale+vx,bottom=box[1]*scale+vy,top=box[3]*scale+vy;
        linear.e=linear.f=0;
        if(left==right)right=left+character->width*scale;if(bottom==top)top=bottom+scale;
        p_point(linear,left*s->scale,bottom+s->rise,xx,yy);p_point(linear,right*s->scale,bottom+s->rise,xx+1,yy+1);
        p_point(linear,left*s->scale,top+s->rise,xx+2,yy+2);p_point(linear,right*s->scale,top+s->rise,xx+3,yy+3);
        character->ink_box[0]=pdf_min(pdf_min(xx[0],xx[1]),pdf_min(xx[2],xx[3]));character->ink_box[2]=pdf_max(pdf_max(xx[0],xx[1]),pdf_max(xx[2],xx[3]));
        character->ink_box[1]=pdf_min(pdf_min(yy[0],yy[1]),pdf_min(yy[2],yy[3]));character->ink_box[3]=pdf_max(pdf_max(yy[0],yy[1]),pdf_max(yy[2],yy[3]));
        p_point(linear,vx*s->scale,vy+s->rise,&character->ink_x,&character->ink_y);character->ink_generation=geometry->generation;
    }
    g->left=character->ink_box[0]+m.e;g->right=character->ink_box[2]+m.e;
    g->top=character->ink_box[1]+m.f;g->bottom=character->ink_box[3]+m.f;
    g->x=character->ink_x+m.e;g->y=character->ink_y+m.f;g->font=geometry->font;g->dx=geometry->dx;g->dy=geometry->dy;
    g->unicode=unicode;g->flags=s->font->flags;g->space_before=space;
    return isfinite(g->left+g->right+g->top+g->bottom+g->x+g->y+g->font)?1:p_error(p->doc,"invalid upstream glyph transform");
}
static int p_upstream_glyph(PPage *p,PState *s,PMatrix m,PCharacter *character,const PInkGeometry *geometry,uint32_t unicode,double vx,double vy,int space) {
    doc2struct_pdf_glyph *g;if(!geometry->valid)return 1;g=p_glyph_slot(p);if(!g)return 0;
    return p_upstream_position(p,s,m,character,geometry,unicode,vx,vy,space,g);
}
#endif
static PDF_INLINE int p_glyph(PPage *p,PState *s,PMatrix m,const PGlyphGeometry *geometry,uint32_t unicode,double width,double vx,double vy,int space) {
    if(geometry->horizontal) {
        double w=m.a*(width*s->scale);doc2struct_pdf_glyph *g=p_glyph_slot(p);
        if(!g) return 0;
        p_horizontal_glyph(g,geometry,m.e,m.f,w,unicode,s->font->flags,space);
        if(!isfinite(g->left+g->right+g->top+g->bottom+g->x+g->y+g->font)) return p_error(p->doc,"invalid PDF text transform");
        return 1;
    }
    return p_glyph_general(p,s,m,unicode,width,vx,vy,space);
}
typedef struct { PMatrix matrix;PGlyphGeometry geometry;PInkGeometry ink;int diagonal,simple;unsigned generation,metrics_generation; } PShow;
/* Geometry eligibility is independent of how the decoded text is stored. */
static int p_show_transform(PPage *p,const PState *s,PMatrix tm,PShow *show) {
    PMatrix m;
    if(!s->font) return p_error(p->doc,"PDF text uses an undefined font");
#ifndef DS_UPSTREAM_FONTS
    if(!s->font->composite && !s->font->type3 && !p_bind_simple(p->doc,s->font))return 0;
#endif
    m=p_multiply(p->display,p_multiply(s->ctm,tm));
    show->matrix=m;show->geometry=p_glyph_geometry(s,m);
    show->diagonal=s->ctm.b==0 && s->ctm.c==0 && p->display.b==0 && p->display.c==0;
    show->simple=show->geometry.horizontal && show->diagonal && tm.b==0 && tm.c==0 &&
        fabs(s->ctm.a)<=1e10 && fabs(s->ctm.d)<=1e10 && fabs(p->display.a)<=1e10 && fabs(p->display.d)<=1e10 &&
        fabs(tm.a)<=1e10 && fabs(tm.d)<=1e10 &&
        fabs(tm.e)<=1e100 && fabs(tm.f)<=1e100 && fabs(s->ctm.e)<=1e100 && fabs(s->ctm.f)<=1e100 &&
        fabs(p->display.e)<=1e100 && fabs(p->display.f)<=1e100 &&
        fabs(show->geometry.top)<=1e100 && fabs(show->geometry.bottom)<=1e100 &&
        fabs(show->geometry.font)<=1e100 && fabs(show->geometry.origin_y)<=1e100;
    return 1;
}
static int p_show_prepare(PPage *p,PState *s,PMatrix tm,PShow *show) {
    PMatrix m;
    if(!p_show_transform(p,s,tm,show))return 0;
    m=show->matrix;show->generation=0;
#ifdef DS_UPSTREAM_FONTS
    if(s->font->upstream_font) {
        PFont *font=p_upstream_cache(s->font);double key[7]={s->size,s->scale,s->rise,m.a,m.b,m.c,m.d};
        if(!font->ink_generation || memcmp(key,font->ink_key,sizeof(key))) {
            double dx=m.a*s->scale,dy=m.b*s->scale,norm=hypot(dx,dy),vertical=hypot(m.c,m.d);
            memcpy(font->ink_key,key,sizeof(key));
            if(!++font->ink_generation) {
                size_t i,j;for(i=0;i<256;i++)if(font->characters[i])for(j=0;j<256;j++)font->characters[i][j].ink_generation=0;
                for(i=0;i<256;i++)if(font->text_characters[i])for(j=0;j<256;j++)font->text_characters[i][j].stamp=0;
                font->ink_generation=1;
            }
            font->ink_geometry=(PInkGeometry){fabs(s->size)*vertical,0,0,font->ink_generation,norm>0 && isfinite(norm),fabs(s->size)*norm,fabs(s->size)*vertical};
            if(font->ink_geometry.valid) { font->ink_geometry.dx=dx/norm;font->ink_geometry.dy=dy/norm; }
            if(font->vertical_mode && vertical) { font->ink_geometry.dx=-m.c/vertical;font->ink_geometry.dy=-m.d/vertical; }
        }
        show->ink=font->ink_geometry;
        return 1;
    }
#endif
    if(show->geometry.horizontal) {
        PFont *f=s->font;double key[5]={s->size,s->charspace,s->wordspace,s->scale,m.a};
        if(!f->shape_generation || memcmp(key,f->shape_key,sizeof(key))) {
            /* Spacing changes alter advances, but leave scaled widths and
             * bounding extents reusable. Keep that cache generation separate. */
            if(!f->shape_generation || memcmp(key,f->shape_key,sizeof(double)) ||
               memcmp(key+3,f->shape_key+3,2*sizeof(double))) {
                if(++f->metrics_generation==(1u<<29)) {
                    size_t i,j;for(i=0;i<256;i++) if(f->characters[i]) for(j=0;j<256;j++) f->characters[i][j].ready&=7u;
                    f->metrics_generation=1;
                }
            }
            memcpy(f->shape_key,key,sizeof(key));
            if(!++f->shape_generation) {
                size_t i,j;for(i=0;i<256;i++) if(f->characters[i]) for(j=0;j<256;j++) f->characters[i][j].shape_generation=0;
                f->shape_generation=1;
            }
        }
        show->generation=f->shape_generation;
        show->metrics_generation=f->metrics_generation;
    }
    return 1;
}
typedef struct { Str text;PValue *array;size_t index,bytes; } PTextSource;
/* Return string, adjustment, end, or error. A source string stays borrowed until
 * the next call; glyph emission consumes it immediately. */
static int p_next_text(PPage *p,PTextSource *source,Str *text,double *adjustment) {
    PValue *v;
    if(source->array) {
        if(source->index==source->array->count) return 0;
        if(source->array->kind==P_TEXT_ARRAY) {
            PTextItem *item=(PTextItem *)source->array->items+source->index++;
            if(!item->kind) { *adjustment=item->adjustment;return 2; }
            *text=item->kind==1?item->value:(Str){(char *)item->small,item->kind-2};return 1;
        }
        v=source->array->items[source->index++];
        if(v->kind==P_NUM) { *adjustment=p_number(v);return 2; }
        if(v->kind!=P_STRING) { p_error(p->doc,"invalid PDF TJ array item");return -1; }
        *text=v->str;return 1;
    }
    if(source->index++) return 0;*text=source->text;return 1;
}
#include "pdf_text_semantics.h"
#include "pdf_text.h"
#include "pdf_type3.h"
static int p_show_sequence(PPage *p,PFrame *frame,PTextSource *source) {
    if(frame->state.font && frame->state.font->type3) return p_show_type3_sequence(p,frame,source);
    if(p->text) return p_text_sequence(p,frame,source);
    PState state=frame->state,*s=&state;PMatrix tm=frame->text.tm;
    PFont *f=s->font;int space=frame->pending_space,prepared=0;
    PMatrix m,ctm=s->ctm,display=p->display;PShow prepared_show,*show=&prepared_show;
    const PGlyphGeometry *geometry=&show->geometry;Vec output=p->glyphs;double flat_y=0;
    PTextSpacing spacing;if(!p_spacing_prepare(p,s,tm,*source,&spacing))return 0;
    size_t run=++p->text_run;
    PTextUnit basis;
    for(;;) {
        Str text={0};double adjustment=0;size_t pos=0;int kind=p_next_text(p,source,&text,&adjustment);
        if(kind<0) return 0;if(!kind) break;
        if(kind==2) {
            double shift=-adjustment*s->size/1000;
            if(prepared && !(fabs(shift*s->scale)<=1e100)) show->simple=0;
            spacing.adjustment+=adjustment;
            if(f && f->vertical_mode) p_translate(&tm,0,shift);
            else p_translate(&tm,shift*s->scale,0);
            continue;
        }
        if(!prepared) {
            if(!p_show_prepare(p,s,tm,show)) return 0;
            m=show->matrix;flat_y=display.d*(ctm.d*tm.f+ctm.f)+display.f;prepared=1;
            basis=p_text_unit_template(s,run,m,&show->ink);
        }
        while(pos<text.n && !p->doc->failed) {
            uint32_t code=0,cid,unicode=0;unsigned bytes;
            bytes=p_font_code(f,(Str){text.p+pos,text.n-pos},&code);
            PCharacter temporary,*character;double width,vx=0,vy=0,advance,scaled_width,cx,cy;size_t u=0,first=output.n;Str decoded={0};
            if(!bytes) return p_error(p->doc,"PDF text does not match its font code spaces");
            character=p_cached_character(p->doc,f,code,bytes,&temporary);if(!character)return 0;
            if(p_spacing_before(s,&spacing,character))space=1;
            cid=character->cid;unicode=character->unicode;decoded=character->text;
            width=character->width;
            if(show->generation) {
                if(character->shape_generation!=show->generation) {
                    if((character->ready>>3)!=show->metrics_generation) {
                        character->scaled_width=width*s->size/1000;
                        character->extent=m.a*(character->scaled_width*s->scale);
                        character->ready=(character->ready&7u)|(show->metrics_generation<<3);
                    }
                    character->step=(character->scaled_width+s->charspace+(bytes==1&&code==32?s->wordspace:0))*s->scale;
                    character->shape_generation=show->generation;
                    character->ready=(character->ready&~2u) |
                        (fabs(character->step)<=1e100 && fabs(character->extent)<=1e100?2u:0u);
                }
                scaled_width=character->scaled_width;
            } else scaled_width=width*s->size/1000;
            /* Axis-aligned text is the common case. Keep the glyph write cursor
             * local and use cached advances without rebuilding affine state.
             * Bounded metrics and positions cannot overflow within a bounded
             * PDF stream; exceptional magnitudes keep the checked general path. */
            if(show->simple && !(character->ready&2u)) show->simple=0;
            if(show->simple && !decoded.p) {
                uint32_t cp=character->unicode;
                if(character->ready&4u) space=1;
                else if(cp>=32) {
                    doc2struct_pdf_glyph *g;double x=display.a*(ctm.a*tm.e+ctm.e)+display.e,w=character->extent;
                    if(output.n==output.cap) {
                        p->glyphs=output;g=p_glyph_slot(p);if(!g) return 0;
                        output=p->glyphs;output.n--;
                    }
                    g=(doc2struct_pdf_glyph *)output.p+output.n++;
                    p_horizontal_glyph(g,geometry,x,flat_y,w,cp,f->flags,space);
                    space=0;
                }
                if(!p_text_unit(p,&basis,first,output.n,code,bytes,character->source))return 0;
                tm.e+=tm.a*character->step;
                pos+=bytes;
                continue;
            }
            p->glyphs=output;
            advance=scaled_width;
            if(f->vertical_mode) {
                double *metrics=cid<f->vertical_count && f->has_vertical && f->has_vertical[cid]?f->vertical+cid*3:NULL;
                advance=(metrics?metrics[0]:f->default_vadvance)*s->size/1000;
                vx=-(metrics?metrics[1]:width/2)*s->size/1000;vy=-(metrics?metrics[2]:f->default_vy)*s->size/1000;
#ifdef DS_UPSTREAM_FONTS
                if(f->upstream_font) { advance=character->upstream.vertical_advance*s->size/1000;vx=-character->upstream.vertical_x*s->size/1000;vy=-character->upstream.vertical_y*s->size/1000; }
#endif
            }
            if(show->diagonal) {
                cx=ctm.a*tm.e+ctm.e;cy=ctm.d*tm.f+ctm.f;
                m.e=display.a*cx+display.e;m.f=display.d*cy+display.f;
            } else {
                cx=ctm.a*tm.e+ctm.c*tm.f+ctm.e;
                cy=ctm.b*tm.e+ctm.d*tm.f+ctm.f;
                p_point(display,cx,cy,&m.e,&m.f);
            }
            do {
                uint32_t cp=decoded.p?p_utf16(decoded,&u):unicode;
                if(cp==0xfeff && u==2) continue;
                if(p_space(cp)) space=1;
                else if(cp>=32) {
#ifdef DS_UPSTREAM_FONTS
                    if(f->upstream_font) {
                        if(!p_upstream_glyph(p,s,m,character,&show->ink,cp,vx,vy,space))return 0;
                    } else
#endif
                    if(show->generation) {
                        double w=character->extent;doc2struct_pdf_glyph *g=p_glyph_slot(p);if(!g) return 0;
                        p_horizontal_glyph(g,geometry,m.e,m.f,w,cp,f->flags,space);
                        if(!isfinite(g->left+g->right+g->top+g->bottom+g->x+g->y+g->font)) return p_error(p->doc,"invalid PDF text transform");
                    } else if(!p_glyph(p,s,m,geometry,cp,scaled_width,vx,vy,space)) return 0;
                    space=0;
                }
            } while(decoded.p && u<decoded.n);
            if(!p_text_unit(p,&basis,first,p->glyphs.n,code,bytes,character->source))return 0;
            if(show->generation) p_translate(&tm,character->step,0);
            else if(f->vertical_mode) p_translate(&tm,0,advance+s->charspace+(bytes==1&&code==32?s->wordspace:0));
            else p_translate(&tm,(advance+s->charspace+(bytes==1&&code==32?s->wordspace:0))*s->scale,0);
            pos+=bytes;
            output=p->glyphs;
        }
    }
    p->glyphs=output;frame->text.tm=tm;frame->pending_space=space;
    return !p->doc->failed;
}
static int p_show(PPage *p,PFrame *f,Str text) {
    PTextSource source={0};source.text=text;source.bytes=text.n;return p_show_sequence(p,f,&source);
}
static int p_show_array(PPage *p,PFrame *f,PValue *array) {
    PTextSource source={0};
    if(!array || (array->kind!=P_ARRAY && array->kind!=P_TEXT_ARRAY)) return p_error(p->doc,"invalid PDF TJ operand");
    source.array=array;
    if(array->kind==P_TEXT_ARRAY) source.bytes=array->str.n;
    else { size_t i;for(i=0;i<array->count;i++) if(array->items[i]->kind==P_STRING) source.bytes+=array->items[i]->str.n; }
    return p_show_sequence(p,f,&source);
}
static int p_segment(PPage *p,PFrame *f,double x,double y) {
    PSegment *segment;
    if(!p->vectors) { f->x=x;f->y=y;return 1; }
    if(f->path.n>=1000000) return p_error(p->doc,"PDF path segment limit");
    segment=ds_push(&p->arena,&f->path,sizeof(*segment));if(!segment) return p_error(p->doc,"out of memory decoding PDF vector rules");
    p_point(f->state.ctm,f->x,f->y,&segment->ax,&segment->ay);p_point(f->state.ctm,x,y,&segment->bx,&segment->by);
    f->x=x;f->y=y;return 1;
}
static int p_rule(PPage *p,double ax,double ay,double bx,double by,double thickness,unsigned structural) {
    doc2struct_pdf_rule *r;double x1,y1,x2,y2;
    p_point(p->display,ax,ay,&x1,&y1);p_point(p->display,bx,by,&x2,&y2);
    if(!isfinite(x1+y1+x2+y2+thickness) || (fabs(x1-x2)>.4 && fabs(y1-y2)>.4) || hypot(x1-x2,y1-y2)<3) return 1;
    if(p->rules.n>=1000000) return p_error(p->doc,"PDF vector rule limit");
    r=ds_push(&p->arena,&p->rules,sizeof(*r));if(!r) return p_error(p->doc,"out of memory decoding PDF rules");
    *r=(doc2struct_pdf_rule){pdf_min(x1,x2),pdf_min(y1,y2),pdf_max(x1,x2),pdf_max(y1,y2),thickness,structural};return 1;
}
static int p_paint(PPage *p,PFrame *f,int fill,int stroke,int structural) {
    size_t i;PSegment *segments=f->path.p;double width=f->state.stroke*pdf_max(hypot(f->state.ctm.a,f->state.ctm.b),hypot(f->state.ctm.c,f->state.ctm.d));
    /* Straight pieces of a curved illustration are not independent text
     * decorations or table rules. Keep the path's identity until painting. */
    if(f->path_curved) { f->path.n=0;f->path_started=f->path_curved=0;return 1; }
    if(fill && !stroke && f->path.n) {
        double l=1e30,r=-1e30,t=1e30,b=-1e30;
        for(i=0;i<f->path.n;i++) { l=pdf_min(l,pdf_min(segments[i].ax,segments[i].bx));r=pdf_max(r,pdf_max(segments[i].ax,segments[i].bx));t=pdf_min(t,pdf_min(segments[i].ay,segments[i].by));b=pdf_max(b,pdf_max(segments[i].ay,segments[i].by)); }
        width=pdf_min(r-l,b-t);
        /* Filled thin rectangles are commonly underlines; wide fills are not rules. */
        if(width>3) { f->path.n=0;f->path_started=0;return 1; }
    }
    for(i=0;i<f->path.n;i++) if(!p_rule(p,segments[i].ax,segments[i].ay,segments[i].bx,segments[i].by,width,structural)) return 0;
    f->path.n=0;f->path_started=0;return 1;
}
static PMatrix p_matrix(PValue **v) { return (PMatrix){v[0]->num,v[1]->num,v[2]->num,v[3]->num,v[4]->num,v[5]->num}; }
static int p_actual(PPage *p,PFrame *frame,PMark mark) {
    doc2struct_pdf_glyph *g=p->glyphs.p,box;size_t i,n=0,index=0,bad=0,good=0;PTextString text=p_text_string(mark.actual),count=text;uint32_t cp;
    if(!mark.has_actual || !mark.actual.n || mark.first>=p->glyphs.n) return 1;
    box=g[mark.first];
    for(i=mark.first+1;i<p->glyphs.n;i++) { box.left=pdf_min(box.left,g[i].left);box.right=pdf_max(box.right,g[i].right);box.top=pdf_min(box.top,g[i].top);box.bottom=pdf_max(box.bottom,g[i].bottom); }
    while(p_text_string_next(&count,&cp)) {
        if(cp>=32 || p_space(cp))n++;
        if(cp>=32 && !p_space(cp)) {
            if(font_label_textual((FontLabel){cp,{0}}))good++;else bad++;
        }
    }
    /* An accessibility replacement containing only undecodable characters
     * cannot improve an independently decoded painted span. Retain those
     * source glyphs, their geometry and text units instead of erasing them.
     * Meaningful ActualText remains authoritative, including ligatures and
     * replacements whose length differs from the painted character count. */
    if(bad && !good)for(i=mark.first;i<p->glyphs.n;i++)
        if(!p_space(g[i].unicode) && font_label_textual((FontLabel){g[i].unicode,{0}}))return 1;
    p->glyphs.n=mark.first;
    /* ActualText replaces a span, rather than describing each underlying
     * character. Never reuse its contextual text as a font-code mapping. */
    while(p->units.n && ((PTextUnit *)p->units.p)[p->units.n-1].end>mark.first)p->units.n--;
    while(p_text_string_next(&text,&cp)) {
        doc2struct_pdf_glyph *slot;double start,end;if(!cp)continue;
        if(p_space(cp)) { box.space_before=1;index++;continue; }
        if(cp<32)continue;
        slot=p_glyph_slot(p);if(!slot)return 0;
        *slot=box;slot->unicode=cp;
        /* Share the source span: Unicode replacement length need not equal the
         * number of painted glyphs (ligatures and accessibility replacements). */
        start=(double)index/n;end=(double)(index+1)/n;
        if(fabs(box.dx)>.9) {
            if(box.dx<0) { double old=start;start=1-end;end=1-old; }
            slot->left=box.left+(box.right-box.left)*start;slot->right=box.left+(box.right-box.left)*end;
            slot->x=box.dx>0?slot->left:slot->right;
        } else if(fabs(box.dy)>.9) {
            if(box.dy<0) { double old=start;start=1-end;end=1-old; }
            slot->top=box.top+(box.bottom-box.top)*start;slot->bottom=box.top+(box.bottom-box.top)*end;
            slot->y=box.dy>0?slot->top:slot->bottom;
        }
        index++;
        box.space_before=0;
    }
    frame->pending_space=box.space_before;
    return 1;
}
static int p_content(PPage *,PFrame *,Str,unsigned);
static int p_form(PPage *p,PFrame *frame,PValue *name,unsigned depth) {
    PDoc *d=p->doc;PValue *objects=p_field(d,frame->resources,"XObject"),*object;
    size_t i;PFrame child;PValue *matrix,*resources;Str data;
    object=NULL;
    if(objects && objects->kind==P_DICT) for(i=objects->count;i;i--) if(objects->pairs[i-1].key.n==name->str.n && !memcmp(objects->pairs[i-1].key.p,name->str.p,name->str.n)) { object=p_resolve(d,objects->pairs[i-1].value);break; }
    if(!object) return d->failed?0:p_error(d,"undefined PDF XObject");
    if(!p_named(p_field(d,object,"Subtype"),"Form")) return 1;
    if(depth>=PDF_MAX_DEPTH) return p_error(d,"PDF form recursion limit");
    data=p_content_stream(p,object);if(d->failed)return 0;
    /* Drawing-only Forms cannot affect the parent graphics/text state. The
     * same conservative scan already skips drawing-only page contents. */
    if(!p->vectors && !p_may_show_text(data.p,data.n))return 1;
    memset(&child,0,sizeof(child));child.state=frame->state;child.text=frame->text;
    resources=p_field(d,object,"Resources");child.resources=resources?resources:frame->resources;
    matrix=p_field(d,object,"Matrix");
    if(matrix && matrix->kind==P_ARRAY && matrix->count==6) child.state.ctm=p_multiply(child.state.ctm,p_matrix(matrix->items));
    return !d->failed && p_content(p,&child,data,depth+1);
}
static PValue *p_resource(PDoc *d,PValue *resources,const char *group,Str name) {
    PValue *dict=p_field(d,resources,group);size_t i;
    if(dict && dict->kind==P_DICT) for(i=dict->count;i;i--) if(dict->pairs[i-1].key.n==name.n && !memcmp(dict->pairs[i-1].key.p,name.p,name.n)) return p_resolve(d,dict->pairs[i-1].value);
    return NULL;
}
static PFont *p_bound_font(PPage *p,PValue *resources,Str name) {
    size_t hash=name.n^(name.n?(unsigned char)name.p[0]:0)^(name.n?(unsigned char)name.p[name.n-1]*7u:0)^((uintptr_t)resources>>4);
    PFontBinding *binding=p->font_bindings+(hash&15);PValue *dict;size_t i;
    if(binding->font && binding->resources==resources && ds_eq(binding->name,name)) return binding->font;
    dict=p_field(p->doc,resources,"Font");
    if(dict && dict->kind==P_DICT) for(i=dict->count;i;i--) if(ds_eq(dict->pairs[i-1].key,name)) {
        PFont *font=p_font(p->doc,p_resolve(p->doc,dict->pairs[i-1].value));
        /* Resource dictionary names are document-owned; operand names can be
         * temporary escaped strings and must not be retained by the cache. */
        if(font) *binding=(PFontBinding){resources,dict->pairs[i-1].key,font};return font;
    }
    return p_font(p->doc,NULL);
}
static int p_inline_image(PPage *p,PLex *l) {
    PValue *key,*value;size_t width=0,height=0,bpc=8,components=1,length=0,start,i;int filtered=0,mask=0;
    for(;;) {
        if(p_match(l,"ID")) break;
        key=p_value(l,0);value=p_value(l,0);if(!key || !value || key->kind!=P_NAME) return p_error(p->doc,"invalid PDF inline image dictionary");
        if(p_named(key,"W") || p_named(key,"Width")) width=p_size(value,0);
        if(p_named(key,"H") || p_named(key,"Height")) height=p_size(value,0);
        if(p_named(key,"BPC") || p_named(key,"BitsPerComponent")) bpc=p_size(value,8);
        if(p_named(key,"F") || p_named(key,"Filter")) filtered=1;
        if(p_named(key,"IM") || p_named(key,"ImageMask")) mask=value->kind==P_WORD && ds_is(value->str,"true");
        if(p_named(key,"CS") || p_named(key,"ColorSpace")) {
            if(p_named(value,"RGB") || p_named(value,"DeviceRGB")) components=3;
            else if(p_named(value,"CMYK") || p_named(value,"DeviceCMYK")) components=4;
        }
        if(p_named(key,"Length") || p_named(key,"L")) length=p_size(value,0);
    }
    if(l->pos<l->bytes.n && p_white((unsigned char)l->bytes.p[l->pos])) { if(l->bytes.p[l->pos++]=='\r' && l->pos<l->bytes.n && l->bytes.p[l->pos]=='\n') l->pos++; }
    start=l->pos;
    if(mask) { bpc=1;components=1; }
    if(!length && !filtered && width && height && bpc<=16 && width<PDF_MAX_STREAM/(components*16)) {
        size_t row=(width*components*bpc+7)/8;if(row && height<=PDF_MAX_STREAM/row) length=row*height;
    }
    if(length && length<=l->bytes.n-start) { l->pos=start+length;if(p_match(l,"EI")) return 1; }
    /* Encoded inline images have no byte length. EI requires delimiters and a
     * plausible following content token, reducing false matches in image bytes. */
    for(i=start+1;i+2<l->bytes.n;) {
        const char *candidate=memchr(l->bytes.p+i,'E',l->bytes.n-i-2);
        if(!candidate)break;i=(size_t)(candidate-l->bytes.p);
        if(l->bytes.p[i+1]=='I' && p_white((unsigned char)l->bytes.p[i-1]) && p_delim((unsigned char)l->bytes.p[i+2])) { l->pos=i+2;return 1; }
        i++;
    }
    return p_error(p->doc,"unterminated PDF inline image");
}
static int p_operands(PPage *p,PValue **args,size_t n,size_t needed,int numeric) {
    size_t i;if(needed && n!=needed) return p_error(p->doc,"invalid PDF content operator operands");
    if(numeric) for(i=0;i<n;i++) {
        if(args[i]->kind!=P_NUM) return p_error(p->doc,"PDF content operator requires numeric operands");
        if(numeric==1) p_number(args[i]);
    }
    return 1;
}
/* A content operator fits in three bytes. Dispatch once on its packed key. */
static unsigned p_operator(Str op) {
    unsigned key;
    if(!op.n || op.n>3) return 0;
    key=(unsigned char)op.p[0];
    if(op.n>1) key|=(unsigned)(unsigned char)op.p[1]<<8;
    if(op.n>2) key|=(unsigned)(unsigned char)op.p[2]<<16;
    return key;
}
/* Content numbers cannot be indirect references. Keep their input slice until
 * an operator needs the value, without visiting the document-object grammar. */
static PDF_INLINE int p_content_number_slice(PLex *l,Str *number) {
    const char *data=l->bytes.p;size_t start=l->pos,pos=start,end=l->bytes.n;int digits=0;
    if(data[pos]=='+' || data[pos]=='-') pos++;
    while(pos<end && (unsigned)(data[pos]-'0')<10) { pos++;digits=1; }
    if(pos<end && data[pos]=='.') { pos++;while(pos<end && (unsigned)(data[pos]-'0')<10) { pos++;digits=1; } }
    if(!digits && pos<end && !p_delim((unsigned char)data[pos])) return p_error(l->doc,"invalid PDF number");
    if(pos-start>=309) { PValue *v=p_value_start(l,0);if(!v) return 0;*number=v->str;return 1; }
    *number=(Str){data+start,pos-start};l->pos=pos;return 1;
}
/* Adjacent drawing commands have no text effect when vectors are disabled.
 * Validate their ordinary numeric grammar in place, retaining no operands.
 * Stop before the first state/text/container token and let the main reader
 * handle it. In particular, do not scan through strings, names or comments. */
static int p_graphics_span(PPage *page,PLex *lex) {
    const char *data=lex->bytes.p;size_t end=lex->bytes.n,pos=lex->pos;
    for(;;) {
        size_t n=0,start,operations=0;unsigned key=0,needed;
        for(;;) {
            unsigned c;
            while(pos<end && p_white((unsigned char)data[pos]))pos++;
            if(pos==end)goto done;c=(unsigned char)data[pos];start=pos;
            if((unsigned)(c-'0')>=10 && c!='+' && c!='-' && c!='.')break;
            if(n==64)goto done;
            if(c=='+' || c=='-')pos++;
            { size_t digits=0;
              while(pos<end && (unsigned)(data[pos]-'0')<10) { pos++;digits++; }
              if(pos<end && data[pos]=='.') { pos++;while(pos<end && (unsigned)(data[pos]-'0')<10) { pos++;digits++; } }
              if(!digits || pos-start>=309)goto done;
            }
            n++;operations++;
        }
        if(p_delim((unsigned char)data[pos]))goto done;
        while(pos<end && !p_delim((unsigned char)data[pos]))pos++;
        if(pos-start>3)goto done;
        { size_t i;for(i=0;i<pos-start;i++)key|=(unsigned)(unsigned char)data[start+i]<<(8*i); }
        switch(key) {
        case 109:case 108:needed=2;break;
        case 25970:case 118:case 121:needed=4;break;
        case 99:needed=6;break;
        case 119:needed=1;break;
        case 104:case 83:case 115:case 102:case 70:case 10854:
        case 66:case 10818:case 98:case 10850:case 110:needed=0;break;
        default:goto done;
        }
        if(n!=needed)goto done;
        if(operations+1>100000000-page->operations)return p_error(page->doc,"PDF content operation limit");
        page->operations+=operations+1;lex->pos=pos;
        continue;
done:
        return 1;
    }
}
/* TJ adjustments are needed numeric operands. Validate/convert small integers
 * in one walk, retaining the original floating decoder for other spellings.
 * Up to nine digits and their intermediate values are exactly representable;
 * apply the sign after conversion so negative zero is preserved as well. */
static int p_text_adjustment(PLex *l,double *adjustment) {
    size_t pos=l->pos,start;uint32_t value=0;int negative=0;const char *data=l->bytes.p;Str number;
    if(pos<l->bytes.n && (data[pos]=='+' || data[pos]=='-'))negative=data[pos++]=='-';
    start=pos;
    while(pos<l->bytes.n && (unsigned)(data[pos]-'0')<10) {
        if(pos-start==9)goto general;
        value=value*10+(unsigned)(data[pos++]-'0');
    }
    if(pos>start && (pos==l->bytes.n || data[pos]!='.')) {
        double decoded=(double)value;*adjustment=negative?-decoded:decoded;l->pos=pos;return 1;
    }
general:
    if(!p_content_number_slice(l,&number))return 0;*adjustment=p_decode_number(number);return 1;
}
static int p_content_args(PLex *l,PValue **args,Str *numbers,size_t n) {
    size_t i;for(i=0;i<n;i++) if(!args[i]) {
        PValue *v=p_new(l,P_NUM);if(!v) return 0;
        v->str=numbers[i];v->gen=UINT32_MAX;args[i]=v;
    }
    return 1;
}
static PDF_INLINE int p_numeric_args(PPage *p,PValue **args,Str *numbers,double *values,size_t n,size_t needed) {
    size_t i;(void)p;
    /* PDFium GetNumber reads from the top of the operand stack, returning
     * zero for missing or nonnumeric operands. Keep the ordinary exact-count
     * path simple; damaged drawing/transform operators use the same rule. */
    if(n!=needed) {
        size_t first=n>needed?n-needed:0,pad=n<needed?needed-n:0;
        for(i=0;i<pad;i++)values[i]=0;
        for(i=pad;i<needed;i++) {
            size_t at=first+i-pad;
            values[i]=args[at]?(args[at]->kind==P_NUM?p_number(args[at]):0):p_decode_number(numbers[at]);
        }
        return 1;
    }
    for(i=0;i<needed;i++) {
        if(args[i]) {
            values[i]=args[i]->kind==P_NUM?p_number(args[i]):0;
        } else values[i]=p_decode_number(numbers[i]);
    }
    return 1;
}
static PMatrix p_numeric_matrix(const double *values) { return (PMatrix){values[0],values[1],values[2],values[3],values[4],values[5]}; }
/* TJ's flat text/adjustment sequence needs no recursive object tree or pointer
 * vector. Reuse one decoding slot and retain compact records until dispatch. */
static PValue *p_text_array(PPage *p,PLex *l,unsigned depth) {
    size_t start=l->pos,checkpoint=l->value_count,slot;
    PValue *array=p_new(l,P_TEXT_ARRAY);Vec items={0};
    if(!array) return NULL;array->str=(Str){0};slot=l->value_count;l->pos++;
    if(!p->text_items[depth]) p->text_items[depth]=ds_alloc_uninit(&p->arena,256*sizeof(PTextItem));
    if(!p->text_items[depth]) { p_error(p->doc,"out of memory reading PDF text array");return NULL; }
    items.p=p->text_items[depth];items.cap=256;
    for(;;) {
        unsigned c;PValue *v;PTextItem *item;
        p_skip(l);if(l->pos==l->bytes.n) { p_error(p->doc,"unterminated PDF container");return NULL; }
        c=(unsigned char)l->bytes.p[l->pos];
        if(c==']') { l->pos++;array->items=(PValue **)items.p;array->count=items.n;return array; }
        if(items.n>=PDF_MAX_OBJECTS) { p_error(p->doc,"PDF container limit");return NULL; }
        item=items.n<items.cap?(PTextItem *)items.p+items.n++:ds_push(l->arena,&items,sizeof(*item));
        if(!item) return NULL;
        if((unsigned)(c-'0')<10 || c=='+' || c=='-' || c=='.') {
            if(!p_text_adjustment(l,&item->adjustment)) return NULL;
            item->kind=0;l->value_count=slot;continue;
        }
        item->kind=1;
        if(c=='(') {
            size_t first=l->pos+1,span=p_literal_span(l->bytes.p+first,l->bytes.n-first);
            if(span<l->bytes.n-first && l->bytes.p[first+span]==')') {
                if(span>PDF_MAX_STREAM) { p_error(p->doc,"PDF string size limit");return NULL; }
                item->value=(Str){l->bytes.p+first,span};array->str.n+=span;l->pos=first+span+1;continue;
            }
        } else if(c=='<' && l->bytes.n-l->pos>=6 && l->bytes.p[l->pos+5]=='>') {
            const char *h=l->bytes.p+l->pos+1;int a=p_hex(h[0]),b=p_hex(h[1]),d=p_hex(h[2]),e=p_hex(h[3]);
            if((a|b|d|e)>=0) {
                item->small[0]=(unsigned char)(a*16+b);item->small[1]=(unsigned char)(d*16+e);
                item->kind=4;array->str.n+=2;l->pos+=6;continue;
            }
        } else if(c=='<' && l->bytes.n-l->pos>=4 && l->bytes.p[l->pos+3]=='>') {
            int a=p_hex(l->bytes.p[l->pos+1]),b=p_hex(l->bytes.p[l->pos+2]);
            if((a|b)>=0) { item->small[0]=(unsigned char)(a*16+b);item->kind=3;array->str.n++;l->pos+=4;continue; }
        }
        l->string_buffer=item->small;
        if(c=='(') v=p_string(l,0);
        else if(c=='<' && (l->pos+1==l->bytes.n || l->bytes.p[l->pos+1]!='<')) v=p_string(l,1);
        else { l->string_buffer=NULL;l->pos=start;l->value_count=checkpoint;return p_value_start(l,0); }
        l->string_buffer=NULL;
        if(!v) return NULL;
        array->str.n+=v->str.n;
        if(v->str.p==(char *)item->small)item->kind=v->str.n+2;
        else item->value=v->str;
        l->value_count=slot;
    }
}
/* Common text commands can consume the just-read operand immediately. Peek
 * only past its end, with the same keyword boundaries as ordinary dispatch. */
static int p_text_operator(PLex *l,int array) {
    size_t saved=l->pos;int operation=0;
    p_skip(l);
    if(l->bytes.n-l->pos>=2 && l->bytes.p[l->pos]=='T' && l->bytes.p[l->pos+1]==(array?'J':'j') &&
       (l->pos+2==l->bytes.n || p_delim((unsigned char)l->bytes.p[l->pos+2]))) { l->pos+=2;operation=1; }
    else if(!array && l->pos<l->bytes.n && l->bytes.p[l->pos]=='\'' &&
       (l->pos+1==l->bytes.n || p_delim((unsigned char)l->bytes.p[l->pos+1]))) { l->pos++;operation=2; }
    if(!operation)l->pos=saved;return operation;
}
static int p_content(PPage *p,PFrame *f,Str data,unsigned depth) {
    Arena tokens={0};PLex l={p->doc,&tokens,data,0};PValue *args[64];Str numbers[64];double values[6];size_t n=0;int ok=1;
#define OP(s) ds_is(op,s)
#define ARGS(k) do { if(!p_operands(p,args,n,k,0) || ((k) && !p_content_args(&l,args,numbers,n))) { ok=0;goto done; } } while(0)
#define NUMS(k) do { if(!p_numeric_args(p,args,numbers,values,n,k)) { ok=0;goto done; } } while(0)
    tokens.pool=p->doc->pool;
    if(!p->token_values[depth]) p->token_values[depth]=ds_alloc_uninit(&p->arena,256*sizeof(PValue));
    if(!p->token_values[depth]) return p_error(p->doc,"out of memory reading PDF operands");
    l.values=p->token_values[depth];l.value_capacity=256;l.content=1;
    if(!p->token_elements[depth]) p->token_elements[depth]=ds_alloc_uninit(&p->arena,1024*sizeof(PValue *));
    if(!p->token_elements[depth]) return p_error(p->doc,"out of memory reading PDF arrays");
    l.elements=p->token_elements[depth];l.element_capacity=1024;
    while(!p->doc->failed) {
        PValue *token=NULL;Str op;PState *s=&f->state;unsigned c,key;
        p_skip(&l);if(l.pos==data.n) break;
        if(++p->operations>100000000) { p_error(p->doc,"PDF content operation limit");break; }
        c=(unsigned char)data.p[l.pos];
        if((unsigned)(c-'0')<10 || c=='+' || c=='-' || c=='.') {
            if(n==64) { p_error(p->doc,"PDF content operand limit");break; }
            if(!p_content_number_slice(&l,&numbers[n])) break;
            args[n++]=NULL;continue;
        }
        else if(c=='(') {
            if(!n && s->font) {
                size_t first=l.pos+1,span=p_literal_span(data.p+first,data.n-first);int operation=0;
                if(span<data.n-first && data.p[first+span]==')') {
                    size_t saved=l.pos;l.pos=first+span+1;operation=p_text_operator(&l,0);
                    if(operation) {
                        if(span>PDF_MAX_STREAM) { p_error(p->doc,"PDF string size limit");goto failed; }
                        if(++p->operations>100000000) { p_error(p->doc,"PDF content operation limit");goto failed; }
                        if(operation==2) { p_translate(&f->text.line,0,-s->leading);f->text.tm=f->text.line; }
                        if(!p_show(p,f,(Str){data.p+first,span}))goto failed;
                        goto operator_done;
                    }
                    l.pos=saved;
                }
            }
            token=p_string(&l,0);
        }
        else if(c=='[') token=p_text_array(p,&l,depth);
        else if(c=='<' && (l.pos+1==data.n || data.p[l.pos+1]!='<')) token=p_string(&l,1);
        else if(!p_delim(c)) {
            size_t start=l.pos++;
            while(l.pos<data.n && !p_delim((unsigned char)data.p[l.pos])) l.pos++;
            op=(Str){data.p+start,l.pos-start};
            if(ds_is(op,"null")) token=p_new(&l,P_NULL);
            else goto dispatch;
        } else token=p_value_start(&l,0);
        if(!token) { p_error(p->doc,"invalid PDF content token");break; }
        if(!n && s->font && (token->kind==P_STRING || token->kind==P_TEXT_ARRAY || token->kind==P_ARRAY)) {
            int array=token->kind!=P_STRING,operation=p_text_operator(&l,array);
            if(operation) {
                if(++p->operations>100000000) { p_error(p->doc,"PDF content operation limit");goto failed; }
                if(operation==2) { p_translate(&f->text.line,0,-s->leading);f->text.tm=f->text.line; }
                if(!(array?p_show_array(p,f,token):p_show(p,f,token->str)))goto failed;
                goto operator_done;
            }
        }
        if(n==64) { p_error(p->doc,"PDF content operand limit");break; }
        args[n++]=token;continue;
dispatch:
        key=p_operator(op);
        if(key==119 || key==109 || key==108 || key==25970 || key==99 || key==118 || key==121) {
            size_t needed=key==119?1:(key==109||key==108)?2:key==99?6:4;
            if(!p->vectors) { if(!p_graphics_span(p,&l))goto failed;goto operator_done; }
            if(!p_numeric_args(p,args,numbers,values,n,needed)) goto failed;
        }
        switch(key) {
        case 113: /* q */
        { ARGS(0);if(f->nsaved==1024) { p_error(p->doc,"PDF graphics state nesting limit");goto failed; }
            if(!f->saved) {
                if(!p->saved_states[depth]) {
                    p->saved_states[depth]=ds_alloc_uninit(&p->arena,PDF_MAX_DEPTH*sizeof(PState));p->saved_capacity[depth]=PDF_MAX_DEPTH;
                }
                f->saved=p->saved_states[depth];if(!f->saved) { p_error(p->doc,"out of memory saving PDF graphics state");goto failed; }
            }
            /* Graphics saves do not recurse through PDF objects or Forms.
             * Grow their compact state stack independently, retaining the
             * ordinary allocation size for documents with shallow saves. */
            if(f->nsaved==p->saved_capacity[depth]) {
                size_t capacity=p->saved_capacity[depth]*2;PState *saved=ds_alloc_uninit(&p->arena,capacity*sizeof(*saved));
                if(!saved) { p_error(p->doc,"out of memory saving PDF graphics state");goto failed; }
                memcpy(saved,f->saved,f->nsaved*sizeof(*saved));f->saved=p->saved_states[depth]=saved;p->saved_capacity[depth]=capacity;
            }
            f->saved[f->nsaved++]=*s;
            break;
        }
        case 81: /* Q */
        { ARGS(0);if(f->nsaved) *s=f->saved[--f->nsaved]; 
            break;
        }
        case 28003: /* cm */
        { NUMS(6);s->ctm=p_multiply(s->ctm,p_numeric_matrix(values)); 
            break;
        }
        case 21570: /* BT */
        { ARGS(0);f->text=(PText){p_identity(),p_identity(),1}; 
            break;
        }
        case 21573: /* ET */
        { ARGS(0);f->text.in_text=0; 
            break;
        }
        case 26196: /* Tf */
        {
            if(!p_operands(p,args,n,2,0)) goto failed;
            if(!args[0] || args[0]->kind!=P_NAME || (args[1] && args[1]->kind!=P_NUM)) { p_error(p->doc,"invalid PDF font operands");goto failed; }
            s->font=p_bound_font(p,f->resources,args[0]->str);s->size=args[1]?p_number(args[1]):p_decode_number(numbers[1]);
        
            break;
        }
        case 25428: /* Tc */
        { NUMS(1);s->charspace=values[0]; 
            break;
        }
        case 30548: /* Tw */
        { NUMS(1);s->wordspace=values[0]; 
            break;
        }
        case 31316: /* Tz */
        { NUMS(1);s->scale=values[0]/100; 
            break;
        }
        case 19540: /* TL */
        { NUMS(1);s->leading=values[0]; 
            break;
        }
        case 29524: /* Ts */
        { NUMS(1);s->rise=values[0]; 
            break;
        }
        case 29268: /* Tr */
        { NUMS(1);if(values[0]<0 || values[0]>7) { p_error(p->doc,"invalid PDF text render mode");goto failed; } s->render=(int)values[0]; 
            break;
        }
        case 27988: /* Tm */
        { NUMS(6);f->text.tm=f->text.line=p_numeric_matrix(values); 
            break;
        }
        case 25684: /* Td */
        case 17492: /* TD */
        { NUMS(2);if(OP("TD")) s->leading=-values[1];p_translate(&f->text.line,values[0],values[1]);f->text.tm=f->text.line; 
            break;
        }
        case 10836: /* T* */
        { ARGS(0);p_translate(&f->text.line,0,-s->leading);f->text.tm=f->text.line; 
            break;
        }
        case 27220: /* Tj */
        case 39: /* ' */
        case 34: /* " */
        {
            PValue *text;ARGS(OP("\"")?3:1);text=args[n-1];if(text->kind!=P_STRING) { p_error(p->doc,"invalid PDF text string operand");goto failed; }
            if(OP("\"")) { if(args[0]->kind!=P_NUM || args[1]->kind!=P_NUM) { p_error(p->doc,"invalid PDF text spacing");goto failed; } s->wordspace=p_number(args[0]);s->charspace=p_number(args[1]); }
            if(!OP("Tj")) { p_translate(&f->text.line,0,-s->leading);f->text.tm=f->text.line; }
            if(!p_show(p,f,text->str)) goto failed;
        
            break;
        }
        case 19028: /* TJ */
        { ARGS(1);if(!p_show_array(p,f,args[0])) goto failed; 
            break;
        }
        case 28484: /* Do */
        { ARGS(1);if(args[0]->kind!=P_NAME || !p_form(p,f,args[0],depth)) goto failed; 
            break;
        }
        case 29543: /* gs */
        {
            PValue *state,*font;ARGS(1);if(args[0]->kind!=P_NAME) { p_error(p->doc,"invalid PDF ExtGState name");goto failed; }
            state=p_resource(p->doc,f->resources,"ExtGState",args[0]->str);font=p_field(p->doc,state,"Font");
            if(font && font->kind==P_ARRAY && font->count==2) { s->font=p_font(p->doc,font->items[0]);s->size=p_num(font->items[1],12); }
            s->stroke=p_num(p_field(p->doc,state,"LW"),s->stroke);
        
            break;
        }
        case 119: /* w */
        { if(!p->vectors) break;s->stroke=values[0]; 
            break;
        }
        case 109: /* m */
        { if(!p->vectors) break;f->x=f->sx=values[0];f->y=f->sy=values[1];f->path_started=1; 
            break;
        }
        case 108: /* l */
        { if(!p->vectors) break;if(f->path_started && !p_segment(p,f,values[0],values[1])) goto failed; 
            break;
        }
        case 104: /* h */
        { ARGS(0);if(f->path_started && !p_segment(p,f,f->sx,f->sy)) goto failed; 
            break;
        }
        case 25970: /* re */
        {
            double x,y,w,h;if(!p->vectors) break;x=values[0];y=values[1];w=values[2];h=values[3];f->x=f->sx=x;f->y=f->sy=y;f->path_started=1;
            if(!p_segment(p,f,x+w,y) || !p_segment(p,f,x+w,y+h) || !p_segment(p,f,x,y+h) || !p_segment(p,f,x,y)) goto failed;
        
            break;
        }
        case 99: /* c */
        case 118: /* v */
        case 121: /* y */
        { size_t last=key==99?6:4;if(!p->vectors) break;f->path_curved=1;f->x=values[last-2];f->y=values[last-1];
            break;
        }
        case 83: /* S */
        case 115: /* s */
        case 102: /* f */
        case 70: /* F */
        case 10854: /* f* */
        case 66: /* B */
        case 10818: /* B* */
        case 98: /* b */
        case 10850: /* b* */
        case 110: /* n */
        {
            int close=OP("s")||OP("b")||OP("b*"),stroke=OP("S")||OP("s")||OP("B")||OP("B*")||OP("b")||OP("b*");ARGS(0);
            if(close && f->path_started && !p_segment(p,f,f->sx,f->sy)) goto failed;
            if(!p_paint(p,f,!OP("n")&&!OP("S")&&!OP("s"),stroke,OP("n"))) goto failed;
        
            break;
        }
        case 4410690: /* BMC */
        case 4408386: /* BDC */
        {
            PValue *props=NULL,*actual;PMark *mark;ARGS(OP("BDC")?2:1);
            if(f->nmarks==PDF_MAX_DEPTH) { p_error(p->doc,"PDF marked content nesting limit");goto failed; }
            if(!f->marks) {
                if(!p->marked_states[depth]) p->marked_states[depth]=ds_alloc_uninit(&p->arena,PDF_MAX_DEPTH*sizeof(PMark));
                f->marks=p->marked_states[depth];if(!f->marks) { p_error(p->doc,"out of memory saving PDF marked content");goto failed; }
            }
            if(n==2) { props=args[1];if(props->kind==P_NAME) props=p_resource(p->doc,f->resources,"Properties",props->str); }
            actual=p_field(p->doc,props,"ActualText");mark=&f->marks[f->nmarks++];*mark=(PMark){p->glyphs.n,{0},0};
            if(p->text && actual && actual->kind==P_STRING && actual->str.n) { p->replay=1;goto failed; }
            if(actual && actual->kind==P_STRING) { mark->actual=p_keep(p->doc,actual->str.p,actual->str.n);mark->has_actual=1; }
        
            break;
        }
        case 4410693: /* EMC */
        { ARGS(0);if(f->nmarks && !p_actual(p,f,f->marks[--f->nmarks])) goto failed; 
            break;
        }
        case 18754: /* BI */
        { ARGS(0);if(!p_inline_image(p,&l)) goto failed; 
            break;
        }
        default:break;
        }
        /* Color, image, shading and clipping operators do not need a display
         * representation. Their operands have already been consumed safely. */
operator_done:
        n=0;l.value_count=0;l.element_count=0;if(tokens.blocks) ds_arena_free(&tokens);
    }
failed:
    if(p->replay) { ok=0;goto done; }
    if(n && !p->doc->failed) p_error(p->doc,"unfinished PDF content operands");
    ok=!p->doc->failed;
done:
    ds_arena_free(&tokens);return ok;
#undef OP
#undef ARGS
#undef NUMS
}

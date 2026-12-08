/* Exact text enters shared run layout directly. Keep only seven source units
 * and five text-show identities for overprints. A text-show is transactional:
 * duplicate objects restore its append-only text/layout snapshot. Source codes
 * use six reusable buffers; there is no page-wide character representation.
 * Ligatures remain one source unit even when they emit several Unicode scalars. */
#include "pdf_text_bounds.h"
static inline int p_text_ink_scalar(PPage *p,const doc2struct_pdf_glyph *g,uint32_t cp,const PCharacter *character) {
    PdfTextPage *page=p->text;const doc2struct_pdf_glyph *before=&page->previous;
    /* Within a forward horizontal word, these comparisons prove the common
     * layout would keep both its fragment and run and add no space. Retain
     * actual ink bounds; only word/run boundaries need full grouping. */
    if(page->active && !g->space_before && before->dx==1 && g->dx==1 && before->dy==0 && g->dy==0 &&
       before->y==g->y && before->font==g->font && before->flags==g->flags &&
       g->x-before->x>-.5*g->font && g->left-before->right<=.3*g->font) {
        uint32_t encoded=character->ink_utf8;size_t n=character->ink_utf8_bytes;PdfFragment *fragment;
        if(character->text.p)n=pdf_utf8((unsigned char *)&encoded,cp);
        if(!p_text_reserve(page,4))return p_error(p->doc,"out of memory building PDF text runs");
        memcpy((char *)page->text.p+page->text.n,&encoded,4);page->text.n+=n;
        fragment=(PdfFragment *)page->fragments.p+page->fragments.n-1;
        fragment->left=pdf_min(fragment->left,g->left);fragment->right=pdf_max(fragment->right,g->right);
        page->previous=*g;page->count++;return 1;
    }
    return p_text_scalar(p,g,cp);
}
typedef struct {
    PdfTextPage text;PdfFragment fragment;PdfTextSpan span;PdfTextRun run;
    PInkRecent recent[7];size_t head,count;PTextBoundary boundary;
} PInkCheckpoint;
static void p_ink_save(PPage *page,PInkCheckpoint *saved) {
    saved->text=*page->text;saved->head=page->ink_head;saved->count=page->ink_count;saved->boundary=page->text_boundary;
    memcpy(saved->recent,page->ink_recent,sizeof(saved->recent));
    if(saved->text.fragments.n)saved->fragment=((PdfFragment *)page->text->fragments.p)[saved->text.fragments.n-1];
    if(saved->text.spans.n)saved->span=((PdfTextSpan *)page->text->spans.p)[saved->text.spans.n-1];
    if(saved->text.runs.n)saved->run=((PdfTextRun *)page->text->runs.p)[saved->text.runs.n-1];
}
static void p_ink_restore(PPage *page,const PInkCheckpoint *saved) {
    PdfTextPage *text=page->text;
    text->fragments.n=saved->text.fragments.n;text->spans.n=saved->text.spans.n;text->runs.n=saved->text.runs.n;text->text.n=saved->text.text.n;
    text->active=saved->text.active;text->count=saved->text.count;text->previous=saved->text.previous;
    if(text->fragments.n)((PdfFragment *)text->fragments.p)[text->fragments.n-1]=saved->fragment;
    if(text->spans.n)((PdfTextSpan *)text->spans.p)[text->spans.n-1]=saved->span;
    if(text->runs.n)((PdfTextRun *)text->runs.p)[text->runs.n-1]=saved->run;
    memcpy(page->ink_recent,saved->recent,sizeof(saved->recent));page->ink_head=saved->head;page->ink_count=saved->count;page->text_boundary=saved->boundary;
}
static int p_ink_duplicate(PPage *page,const PState *state,const PTextUnit *basis,uint32_t code,const doc2struct_pdf_glyph *g) {
    size_t i=page->ink_head,searched=0,j;double threshold=.07*basis->xunit;
    if(!(threshold>0))return 0;
    for(j=0;j<page->ink_count && searched<7;j++) {
        const PInkRecent *before; i=i?i-1:6;before=page->ink_recent+i;searched+=before->scalars;
        if(code==before->code && state->font==before->font &&
           fabs(basis->xunit-before->xunit)<1e-5*pdf_max(basis->xunit,1) &&
           fabs(basis->yunit-before->yunit)<1e-5*pdf_max(basis->yunit,1) &&
           g->dx*before->dx+g->dy*before->dy>.99 &&
           fabs(g->x-before->x)<threshold && fabs(g->y-before->y)<threshold)return 1;
    }
    return 0;
}
static int p_ink_same_run(const PInkRun *a,const PInkRun *b) {
    double overlap,height,max_size;
    if(a->hash!=b->hash || a->count!=b->count || a->font!=b->font || a->font_size!=b->font_size)return 0;
    if(a->first.dx*b->first.dx+a->first.dy*b->first.dy<.99 || memcmp(a->codes,b->codes,a->count*sizeof(*a->codes)))return 0;
    overlap=pdf_min(a->right,b->right)-pdf_max(a->left,b->left);height=pdf_min(a->bottom,b->bottom)-pdf_max(a->top,b->top);
    if(overlap<=0 || height<=0 || overlap<(a->right-a->left)/2)return 0;
    max_size=pdf_max(pdf_max(height,overlap),a->first.font);
    return fabs(a->first.x-b->first.x)<=.9*a->last_width && fabs(a->first.y-b->first.y)<=max_size/8;
}
/* Compact hot metrics use the existing run-character table. Full decoded
 * mappings remain in the font cache for complex text and public glyph output. */
static PTextCharacter *p_ink_hot_character(PPage *page,const PState *state,const PShow *show,PMatrix matrix,
                                         uint32_t code,unsigned bytes,unsigned generation) {
    PFont *owner=p_upstream_cache(state->font);PTextCharacter **table=owner->text_characters+(code>>8),*entry;
    PCharacter temporary,*character;doc2struct_pdf_glyph glyph;unsigned tag;
    if(!*table) {
        *table=ds_alloc(&page->doc->arena,256*sizeof(**table));
        if(!*table) { p_error(page->doc,"out of memory caching PDF text metrics");return NULL; }
    }
    entry=*table+(code&255);
    if((entry->stamp>>3)==generation && entry->ink_generation==show->ink.generation)return entry;
    character=p_cached_character(page->doc,state->font,code,bytes,&temporary);if(!character)return NULL;
    tag=character->text.p?6:p_space(character->unicode)?5:character->unicode<32?7:character->ink_utf8_bytes;
    entry->step=(character->width*state->size/1000+state->charspace+(bytes==1 && code==32?state->wordspace:0))*state->scale;
    if(!isfinite(entry->step))tag=6;
    entry->width=character->width;entry->spacing_width=p_spacing_width(character);
    entry->unicode=character->unicode;entry->utf8=character->ink_utf8;
    if(tag<=4) {
        if(!p_upstream_position(page,state,matrix,character,&show->ink,character->unicode,0,0,0,&glyph))return NULL;
        memcpy(entry->ink_box,character->ink_box,sizeof(entry->ink_box));
        /* With both relative bounds and origins bounded by 1e100, every
         * translated corner and the original finite-check sum is finite. */
        {
            unsigned i;for(i=0;i<4;i++)if(!(fabs(entry->ink_box[i])<=1e100)) { tag=6;break; }
        }
    }
    entry->stamp=(generation<<3)|tag;entry->ink_generation=show->ink.generation;return entry;
}
/* Origins beyond the recent-history bound cannot overprint. Consume ordinary
 * horizontal text across the existing TJ iterator, including its adjustments,
 * with exact bounds and packed UTF-8. Publish layout/history once per span. */
static int p_text_ink_span(PPage *page,const PState *state,const PShow *show,PMatrix *tm,const PTextUnit *basis,
                           Str *part,size_t *position,PTextSource *source,PTextSpacing *spacing,Vec *codes,PInkRun *run,double *recent_right,double *last_width,int *space) {
    PFont *font=state->font,*owner=p_upstream_cache(font);PdfTextPage *sink=page->text;
    double key[6]={state->size,state->scale,state->charspace,state->wordspace,tm->a,tm->b};
    double prev_y=sink->previous.y,prev_right=sink->previous.right,threshold=.07*basis->xunit,rightmost=*recent_right;
    double left=0,right=0,top=0,bottom=0,x=0,y=0,last_e=0,last_f=0;PTextCharacter *last=NULL;PInkBounds span_bounds;
    /* Eight scratch slots make the inner cursor a mask; only the newest seven
     * are published to the original seven-unit overprint history. */
    uint32_t tail_codes[8];double tail_x[8];size_t n=0,pos=*position,j,head=page->ink_head;Str text=*part;
    size_t quota=PDF_MAX_STREAM/sizeof(doc2struct_pdf_glyph)-page->ink_glyphs,possible;
    unsigned bytes=font->fixed_bytes,generation;PMatrix matrix=show->matrix;int pending=*space,last_space=0;
    if(!sink->active || sink->previous.dx!=1 || sink->previous.dy!=0 || sink->previous.font!=show->ink.font || sink->previous.flags!=font->flags)return 1;
    if(!owner->text_generation || memcmp(key,owner->text_key,sizeof(key))) {
        memcpy(owner->text_key,key,sizeof(key));
        if(++owner->text_generation==(1u<<29)) {
            size_t a,b;for(a=0;a<256;a++)if(owner->text_characters[a])for(b=0;b<256;b++)owner->text_characters[a][b].stamp=0;
            owner->text_generation=1;
        }
    }
    generation=owner->text_generation;possible=bytes==2?source->bytes>>1:source->bytes;if(possible>quota)possible=quota;
    if(possible>4096)possible=4096;
    if(!possible)return 1;
    if(!p_text_reserve(sink,possible*5+4))return p_error(page->doc,"out of memory building PDF text runs");
    while(codes->cap-codes->n<possible)if(!ds_vec_grow(&page->arena,codes,sizeof(uint32_t)))return p_error(page->doc,"out of memory caching PDF text-show codes");
    {
        char *out=(char *)sink->text.p+sink->text.n;size_t used=0;
        while(n<possible) {
            uint32_t code,*stored;PTextCharacter *entry;unsigned tag;int boundary=pending;PInkBounds bounds;
            while(pos==text.n) {
                Str next={0};double adjustment=0;int kind=p_next_text(page,source,&next,&adjustment);
                if(kind<0)return 0;if(!kind)goto span_done;
                if(kind==2) {
                    spacing->adjustment+=adjustment;p_translate(tm,-adjustment*state->size/1000*state->scale,0);continue;
                }
                text=next;pos=0;
            }
            if(text.n-pos<bytes)break;
            code=(unsigned char)text.p[pos];
            if(bytes==2)code=(code<<8)|(unsigned char)text.p[pos+1];
            entry=owner->text_characters[code>>8];if(entry)entry+=code&255;
            matrix.e=page->display.a*(state->ctm.a*tm->e+state->ctm.e)+page->display.e;
            matrix.f=page->display.d*(state->ctm.d*tm->f+state->ctm.f)+page->display.f;
            if(!entry || (entry->stamp>>3)!=generation || entry->ink_generation!=show->ink.generation) {
                entry=p_ink_hot_character(page,state,show,matrix,code,bytes,generation);if(!entry)return 0;
            }
            tag=entry->stamp&7;
            if(spacing->previous && -spacing->adjustment-spacing->base>0) {
                double width=p_spacing_threshold_width(state,entry->spacing_width);
                if(width>0 && -spacing->adjustment-spacing->base>=width)boundary=1;
            }
            if(tag==5 || tag==7) {
                pending=boundary || tag==5;spacing->previous=1;spacing->adjustment=0;
                pos+=bytes;p_translate(tm,entry->step,0);continue;
            }
            if(tag>4)break;
            if(!p_ink_origin_bounded(matrix.e,matrix.f))break;
            x=0.0+matrix.e;y=0.0+matrix.f;bounds=p_ink_bounds(entry->ink_box,matrix.e,matrix.f);
            left=p_ink_bounds_left(bounds);right=p_ink_bounds_right(bounds);
            if(y!=prev_y || !(x-rightmost>=threshold) || !(left-prev_right<1.5*show->ink.font))break;
            stored=(uint32_t *)codes->p+codes->n++;*stored=code;
            if(boundary || left-prev_right>.3*show->ink.font)out[used++]=' ';
            memcpy(out+used,&entry->utf8,4);used+=tag;last_space=boundary;pending=0;spacing->previous=1;spacing->adjustment=0;
            if(!n)span_bounds=bounds;else p_ink_bounds_merge(&span_bounds,bounds);
            run->hash=(run->hash^code)*UINT64_C(1099511628211);
            tail_codes[n&7]=code;tail_x[n&7]=x;
            rightmost=x;prev_right=right;last=entry;last_e=matrix.e;last_f=matrix.f;n++;pos+=bytes;
            p_translate(tm,entry->step,0);
        }
span_done:sink->text.n+=used;
    }
    *part=text;*position=pos;*space=pending;if(!n)return 1;
    /* A rejected next character may have overwritten the geometry locals. */
    x=tail_x[(n-1)&7];y=0.0+last_f;
    /* Ink origins have zero relative offset for this rise-free diagonal path. */
    left=last->ink_box[0]+last_e;right=last->ink_box[2]+last_e;top=last->ink_box[1]+last_f;bottom=last->ink_box[3]+last_f;
    sink->previous=(doc2struct_pdf_glyph){.left=left,.right=right,.top=top,.bottom=bottom,.x=x,.y=y,
        .font=show->ink.font,.dx=1,.dy=show->ink.dy,.unicode=last->unicode,.flags=font->flags,.space_before=last_space};
    {
        double box[4];PdfFragment *fragment=(PdfFragment *)sink->fragments.p+sink->fragments.n-1;
        p_ink_bounds_store(box,span_bounds);
        run->left=pdf_min(run->left,box[0]);run->top=pdf_min(run->top,box[1]);
        run->right=pdf_max(run->right,box[2]);run->bottom=pdf_max(run->bottom,box[3]);
        /* The span can include protruding ink, so retain its entire union. */
        fragment->left=pdf_min(fragment->left,box[0]);fragment->right=pdf_max(fragment->right,box[2]);
    }
    {
        size_t start=n>7?n-7:0,slot=(head+start)%7;
        for(j=start;j<n;j++) {
            PInkRecent *item=page->ink_recent+slot;
            *item=(PInkRecent){font,tail_codes[j&7],1,tail_x[j&7],y,basis->xunit,basis->yunit,1,show->ink.dy};
            if(++slot==7)slot=0;
        }
        page->ink_head=slot;
    }
    page->ink_count=page->ink_count+n<7?page->ink_count+n:7;sink->count+=n;page->ink_glyphs+=n;run->count+=n;
    run->last_width=fabs(last->width)*basis->xunit/1000;if(!run->last_width)run->last_width=right-left;
    *last_width=last->spacing_width;*recent_right=rightmost;return 1;
}
static int p_text_ink_sequence(PPage *page,PFrame *frame,PTextSource *source) {
    const PState *state=&frame->state;PFont *font=state->font;PMatrix tm=frame->text.tm,m,world=p_multiply(page->display,state->ctm);
    PShow show;PTextUnit basis;PTextSpacing spacing;PInkRun run={0};int prepared=0,space=frame->pending_space;size_t i;
    PInkCheckpoint saved;int checkpoint=0,batch=0;double recent_right=-INFINITY,forward_threshold=0,last_width=0;
    Vec *codes=page->ink_codes+page->ink_codehead;int emitted=0,whole_duplicate=0;codes->n=0;
    if((state->render&3)==3)goto replay;
    if(font->type3) { p_type3_resources(page->doc,font,frame->resources);if(page->doc->failed)return 0; }
    if(!p_spacing_prepare(page,state,tm,*source,&spacing))return 0;
    run.font=font;run.font_size=state->size;run.hash=UINT64_C(14695981039346656037);
    for(;;) {
        Str text={0};double adjustment=0;size_t pos=0;int kind=p_next_text(page,source,&text,&adjustment);
        if(kind<0)return 0;if(!kind)break;
        if(kind==2) { spacing.adjustment+=adjustment;p_translate(&tm,-adjustment*state->size/1000*state->scale,0);continue; }
        if(!prepared) {
            if(font->type3) {
                double key[7];m=p_multiply(world,tm);
                if(m.b!=0 || m.c!=0 || font->type3_matrix.b!=0 || font->type3_matrix.c!=0)goto replay;
                key[0]=state->size;key[1]=state->scale;key[2]=state->rise;key[3]=m.a;key[4]=m.b;key[5]=m.c;key[6]=m.d;
                if(!font->ink_generation || memcmp(key,font->ink_key,sizeof(key))) {
                    double dx=m.a*font->type3_matrix.a*state->scale+m.c*font->type3_matrix.b;
                    double dy=m.b*font->type3_matrix.a*state->scale+m.d*font->type3_matrix.b,norm=hypot(dx,dy);
                    double vertical=hypot(m.c,m.d);
                    memcpy(font->ink_key,key,sizeof(key));
                    if(!++font->ink_generation) {
                        size_t a,b;for(a=0;a<256;a++)if(font->characters[a])for(b=0;b<256;b++)font->characters[a][b].ink_generation=0;
                        font->ink_generation=1;
                    }
                    font->ink_geometry=(PInkGeometry){fabs(state->size)*vertical,norm?dx/norm:0,norm?dy/norm:0,font->ink_generation,norm>0 && isfinite(norm),
                        fabs(state->size)*hypot(m.a*state->scale,m.b*state->scale),fabs(state->size)*vertical};
                }
                show.ink=font->ink_geometry;
            } else {
                PState copy=*state;if(!p_show_prepare(page,&copy,tm,&show))return 0;m=show.matrix;
            }
            if(font->vertical_mode || !show.ink.valid || !(show.ink.font>=.1 && show.ink.font<=1e4))goto replay;
            basis=p_text_unit_template(state,0,m,&show.ink);forward_threshold=.07*basis.xunit;prepared=1;
            for(i=0;i<page->ink_count;i++)recent_right=pdf_max(recent_right,page->ink_recent[i].x);
            batch=!font->type3 && (font->fixed_bytes==1 || font->fixed_bytes==2) && show.diagonal && tm.b==0 && tm.c==0 &&
                state->rise==0 && show.ink.dx==1 && show.ink.dy==0 && forward_threshold>0 && isfinite(forward_threshold);
        }
        while(pos<text.n) {
            if(batch && emitted && !spacing.base && source->bytes>=8*font->fixed_bytes) {
                size_t start=pos;
                if(!p_text_ink_span(page,state,&show,&tm,&basis,&text,&pos,source,&spacing,codes,&run,&recent_right,&last_width,&space))return 0;
                if(pos!=start)continue;
                if(pos==text.n)break;
            }
            uint32_t code;unsigned bytes=p_font_code(font,(Str){text.p+pos,text.n-pos},&code);PCharacter temporary,*character;
            size_t at=0,scalars=0;doc2struct_pdf_glyph glyph;int formed=0,duplicate=0,object_space=0;
            if(!bytes)return p_error(page->doc,"PDF text does not match its font code spaces");
            character=p_cached_character(page->doc,font,code,bytes,&temporary);if(!character)return 0;
            if(p_spacing_before(state,&spacing,character))space=1;
            do {
                uint32_t cp=character->text.p?p_utf16(character->text,&at):character->unicode;
                if(cp==0xfeff && at==2)continue;
                if(p_space(cp)) { space=1;continue; }if(cp<32)continue;
                if(!formed) {
                    if(font->type3) {
                        double x,y;p_point(world,tm.e,tm.f,&x,&y);x+=m.c*state->rise;y+=m.d*state->rise;
                        if(character->ink_generation!=show.ink.generation) {
                            const int *box=character->upstream.box;double a=m.a*state->size*state->scale,d=m.d*state->size;
                            double left=a*(box[0]/1000.0),right=a*(box[2]/1000.0),top=d*(box[1]/1000.0),bottom=d*(box[3]/1000.0);
                            character->ink_box[0]=pdf_min(left,right);character->ink_box[2]=pdf_max(left,right);
                            character->ink_box[1]=pdf_min(top,bottom);character->ink_box[3]=pdf_max(top,bottom);character->ink_generation=show.ink.generation;
                        }
                        glyph=(doc2struct_pdf_glyph){.left=x+character->ink_box[0]+0.0,.right=x+character->ink_box[2]+0.0,
                            .top=y+0.0+character->ink_box[1],.bottom=y+0.0+character->ink_box[3],.x=x,.y=y,
                            .font=show.ink.font,.dx=show.ink.dx,.dy=show.ink.dy,.unicode=cp,.flags=font->flags,.space_before=space};
                        if(!isfinite(glyph.left+glyph.right+glyph.top+glyph.bottom+glyph.x+glyph.y+glyph.font))return p_error(page->doc,"invalid PDF text transform");
                    } else if(show.diagonal) {
                        m.e=page->display.a*(state->ctm.a*tm.e+state->ctm.e)+page->display.e;
                        m.f=page->display.d*(state->ctm.d*tm.f+state->ctm.f)+page->display.f;
                    } else {
                        double x=state->ctm.a*tm.e+state->ctm.c*tm.f+state->ctm.e;
                        double y=state->ctm.b*tm.e+state->ctm.d*tm.f+state->ctm.f;
                        p_point(page->display,x,y,&m.e,&m.f);
                    }
                    if(!font->type3 && !p_upstream_position(page,state,m,character,&show.ink,cp,0,0,space,&glyph))return 0;
                    /* No recent origin reaches this character's comparison
                     * interval: exact overprint equality is impossible. */
                    if(!(forward_threshold>0 && isfinite(forward_threshold) && glyph.x-recent_right>=forward_threshold))
                        duplicate=p_ink_duplicate(page,state,&basis,code,&glyph);
                    if(!run.count) {
                        /* Whole-object equality requires an identical first
                         * source code and font. Save append-only layout state
                         * only when one of the five candidate objects fits. */
                        for(i=0;i<page->ink_nrun;i++) {
                            const PInkRun *before=page->ink_runs+i;
                            if(before->font==font && before->font_size==state->size && before->codes[0]==code) { checkpoint=1;p_ink_save(page,&saved);break; }
                        }
                        run.first=glyph;run.left=glyph.left;run.right=glyph.right;run.top=glyph.top;run.bottom=glyph.bottom;
                    }
                    if(!duplicate && !emitted) {
                        PTextBoundary next={glyph,p_spacing_width(character),basis.xunit,1};
                        object_space=p_spacing_object(&page->text_boundary,&next);
                    }
                    formed=1;
                }
                if(++page->ink_glyphs>PDF_MAX_STREAM/sizeof(glyph))return p_error(page->doc,"PDF page glyph limit");
                glyph.unicode=cp;glyph.space_before=space|object_space;object_space=0;
                if(!duplicate && !p_text_ink_scalar(page,&glyph,cp,character))return 0;
                space=0;scalars++;
            } while(character->text.p && at<character->text.n);
            if(formed) {
                uint32_t *stored=ds_push_uninit(&page->arena,codes,sizeof(*stored));if(!stored)return p_error(page->doc,"out of memory caching PDF text-show codes");*stored=code;
                if(!duplicate) {
                    PInkRecent *item=page->ink_recent+page->ink_head;int evicted=page->ink_count==7 && item->x==recent_right;
                    *item=(PInkRecent){font,code,scalars,glyph.x,glyph.y,basis.xunit,basis.yunit,glyph.dx,glyph.dy};
                    if(++page->ink_head==7)page->ink_head=0;if(page->ink_count<7)page->ink_count++;emitted=1;
                    last_width=p_spacing_width(character);
                    if(glyph.x>=recent_right)recent_right=glyph.x;
                    else if(evicted) {
                        recent_right=-INFINITY;for(i=0;i<page->ink_count;i++)recent_right=pdf_max(recent_right,page->ink_recent[i].x);
                    }
                }
                run.count++;run.hash=(run.hash^code)*UINT64_C(1099511628211);
                run.left=pdf_min(run.left,glyph.left);run.right=pdf_max(run.right,glyph.right);
                run.top=pdf_min(run.top,glyph.top);run.bottom=pdf_max(run.bottom,glyph.bottom);
                run.last_width=fabs(character->width)*basis.xunit/1000;
                if(!run.last_width)run.last_width=glyph.right-glyph.left;
            }
            p_translate(&tm,((font->type3?(character->width/1000.0)*state->size:character->width*state->size/1000)+state->charspace+(bytes==1 && code==32?state->wordspace:0))*state->scale,0);
            pos+=bytes;
        }
    }
    /* Only the first kept unit consults the previous object's boundary. The
     * last kept glyph already lives in the text sink; publish it once. */
    if(emitted)page->text_boundary=(PTextBoundary){page->text->previous,last_width,basis.xunit,1};
    if(run.count) {
        run.codes=codes->p;
        if(checkpoint)for(i=0;i<page->ink_nrun;i++)if(p_ink_same_run(&run,page->ink_runs+i)) { whole_duplicate=1;break; }
        if(whole_duplicate)p_ink_restore(page,&saved);
        page->ink_runs[page->ink_runhead]=run;
        if(page->ink_nrun<5)page->ink_nrun++;
        if(++page->ink_runhead==5)page->ink_runhead=0;
        if(++page->ink_codehead==6)page->ink_codehead=0;
    }
    frame->text.tm=tm;frame->pending_space=space;return 1;
replay:page->replay=1;return 0;
}

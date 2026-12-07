/* Run-oriented default text extraction. Cached packed UTF-8 and advances keep
 * ordinary character loops free of glyph records and layout comparisons. */
static int p_text_reserve(PdfTextPage *page,size_t need) {
    Vec *v=&page->text;size_t cap=v->cap?v->cap:4096;char *p;
    if(need<=v->cap-v->n) return 1;
    if(need>SIZE_MAX-v->n) return 0;
    while(cap<v->n+need) { if(cap>SIZE_MAX/2) return 0;cap*=2; }
    p=ds_alloc_uninit(page->text_arena,cap);if(!p) return 0;
    if(v->n) memcpy(p,v->p,v->n);v->p=p;v->cap=cap;return 1;
}
static int p_text_close(PdfTextPage *page) {
    if(!page->active) return 1;
    if(!p_text_reserve(page,1)) return 0;
    ((PdfTextRun *)page->runs.p)[page->runs.n-1].end=page->text.n;
    ((char *)page->text.p)[page->text.n++]=0;page->active=0;return 1;
}
/* Only run/word boundaries reach this function. Interior regular characters
 * have cached bounds that prove they cannot change fragments or insert spaces. */
static int p_text_begin(PdfTextPage *page,const doc2struct_pdf_glyph *g) {
    const doc2struct_pdf_glyph *a=&page->previous;PdfFragment *fragment;PdfTextSpan *span;PdfTextRun *run=NULL;
    double gap=pdf_glyph_gap(a,g);
    int append=page->fragments.n && pdf_same_line(a,g) && gap<1.5*pdf_max(a->font,g->font);
    int blank=append && (g->space_before || gap>.3*pdf_min(a->font,g->font));
    if(!append) {
        size_t index=page->spans.n;
        if(!p_text_close(page)) return 0;
        fragment=ds_push_uninit(page->arena,&page->fragments,sizeof(*fragment));
        span=ds_push_uninit(page->arena,&page->spans,sizeof(*span));if(!fragment || !span) return 0;
        *fragment=(PdfFragment){index,index+1,g->left,g->right,g->y,g->font,g->dx>.98 && fabs(g->dy)<.1};
        *span=(PdfTextSpan){page->runs.n,page->runs.n,g->space_before};
    } else {
        fragment=(PdfFragment *)page->fragments.p+page->fragments.n-1;
        span=(PdfTextSpan *)page->spans.p+page->spans.n-1;
        fragment->left=pdf_min(fragment->left,g->left);fragment->right=pdf_max(fragment->right,g->right);
    }
    if(page->active) run=(PdfTextRun *)page->runs.p+page->runs.n-1;
    if(!run || run->flags!=g->flags || fabs(run->font-g->font)>=.1) {
        if(!p_text_close(page) || !p_text_reserve(page,6)) return 0;
        run=ds_push_uninit(page->arena,&page->runs,sizeof(*run));if(!run) return 0;
        ((char *)page->text.p)[page->text.n++]=' '; /* Expose this prefix only when layout requests it. */
        *run=(PdfTextRun){page->text.n,page->text.n,g->font,g->flags};page->active=1;span->end=page->runs.n;
    }
    if(blank) ((char *)page->text.p)[page->text.n++]=' ';
    return 1;
}
/* Type 3 and multi-scalar mappings share the same checked run append. The
 * ordinary cached character loop can still copy packed UTF-8 in batches. */
static int p_text_scalar(PPage *p,const doc2struct_pdf_glyph *g,uint32_t cp) {
    if(cp<32)return 1;
    PdfTextPage *page=p->text;unsigned char encoded[4];size_t n=pdf_utf8(encoded,cp);
    if(page->count>=PDF_MAX_STREAM/sizeof(*g))return p_error(p->doc,"PDF page glyph limit");
    if(!p_text_reserve(page,10) || !p_text_begin(page,g))return p_error(p->doc,"out of memory building PDF text runs");
    memcpy((char *)page->text.p+page->text.n,encoded,n);page->text.n+=n;
    page->previous=*g;page->count++;return 1;
}
typedef struct { int active;double origin,extent,adjustment; } PTextBatch;
/* Ordinary forward advances cannot overprint. Revisit only pages whose source
 * positions return over already emitted text, using the same glyph cleanup as
 * detailed extraction. Ligature pieces are handled together by their caller. */
static int p_text_may_overprint(const PdfTextPage *page,const doc2struct_pdf_glyph *g) {
    const doc2struct_pdf_glyph *a=&page->previous;
    return page->count && fabs(g->y-a->y)<.07*pdf_min(g->font,a->font) &&
        g->x-a->x<.07*pdf_min(g->font,a->font);
}
static PTextBoundary p_text_boundary(const PState *state,const PShow *show,const doc2struct_pdf_glyph *g,double extent) {
    double xunit=fabs(state->size*show->matrix.a*state->scale);
    return (PTextBoundary){*g,xunit?fabs(extent)*1000/xunit:0,xunit,xunit>0};
}
static void p_text_source_begin(PPage *p,const PState *state,const PShow *show,doc2struct_pdf_glyph *g,double extent,int *started) {
    if(!*started) {
        PTextBoundary next=p_text_boundary(state,show,g,extent);
        g->space_before|=p_spacing_object(&p->text_boundary,&next);*started=1;
    }
}
static doc2struct_pdf_glyph p_text_geometry(PPage *p,const PState *state,const PShow *show,double y,double origin,double extent,int space) {
    double x=p->display.a*(state->ctm.a*origin+state->ctm.e)+p->display.e;
    doc2struct_pdf_glyph g;
    p_horizontal_glyph(&g,&show->geometry,x,y,extent,0,state->font->flags,space);return g;
}
static void p_text_flush(PPage *p,const PState *state,const PShow *show,double y,PTextBatch *batch) {
    if(batch->active) {
        PdfTextPage *page=p->text;PdfFragment *fragment=(PdfFragment *)page->fragments.p+page->fragments.n-1;
        doc2struct_pdf_glyph g=p_text_geometry(p,state,show,y,batch->origin,batch->extent,0);
        fragment->left=pdf_min(fragment->left,g.left);fragment->right=pdf_max(fragment->right,g.right);
        page->previous=g;batch->active=0;batch->adjustment=0;
        p->text_boundary=p_text_boundary(state,show,&g,batch->extent);
    }
}
static PTextCharacter *p_text_character(PPage *p,const PState *state,const PShow *show,uint32_t code,unsigned bytes,unsigned generation) {
    PFont *font=state->font;PTextCharacter **page=font->text_characters+(code>>8),*entry;
    PCharacter temporary,*character;
    unsigned char encoded[4]={0};unsigned tag;double scaled,motion,gap;
    if(!*page) { *page=ds_alloc(&p->doc->arena,256*sizeof(**page));if(!*page) { p_error(p->doc,"out of memory caching PDF text");return NULL; } }
    entry=*page+(code&255);
    character=p_cached_character(p->doc,font,code,bytes,&temporary);if(!character)return NULL;
    scaled=character->width*state->size/1000;
    entry->step=(scaled+state->charspace+(bytes==1 && code==32?state->wordspace:0))*state->scale;
    entry->extent=show->matrix.a*(scaled*state->scale);
    if(character->text.p || !(fabs(entry->step)<=1e100 && fabs(entry->extent)<=1e100)) tag=7;
    else if(character->unicode<32 || (character->ready&4u)) {
        tag=5;encoded[0]=p_space(character->unicode)!=0;
    } else {
        tag=(unsigned)pdf_utf8(encoded,character->unicode);
        motion=show->matrix.a*entry->step;gap=motion-entry->extent;
        if(!(entry->extent>=.05*show->geometry.font && entry->extent<=1e4 &&
             motion>=.05*show->geometry.font && motion<=1e4 &&
             gap>=-.001*show->geometry.font && gap<=.2*show->geometry.font)) tag=6;
    }
    memcpy(&entry->utf8,encoded,4);entry->stamp=(generation<<3)|tag;return entry;
}
#ifdef DS_UPSTREAM_FONTS
#include "pdf_text_ink.h"
#endif
static int p_text_sequence(PPage *p,PFrame *frame,PTextSource *source) {
#ifdef DS_UPSTREAM_FONTS
    if(frame->state.font && frame->state.font->upstream_font)return p_text_ink_sequence(p,frame,source);
#endif
    PState *state=&frame->state;PFont *font=state->font;PMatrix tm=frame->text.tm;PShow show;
    PTextBatch batch={0};PdfTextPage *page=p->text;int prepared=0,space=frame->pending_space;unsigned generation=0;
    double y=0;int started=0;
    PTextSpacing spacing;if(!p_spacing_prepare(p,state,tm,*source,&spacing))return 0;
    if((state->render&3)==3)goto replay;
    if(source->bytes>65536) goto replay;
    if(!p_text_reserve(page,source->bytes*6+8)) goto memory;
    for(;;) {
        Str text={0};double adjustment=0;size_t pos=0;int kind=p_next_text(p,source,&text,&adjustment);
        if(kind<0) return 0;if(!kind) break;
        if(kind==2) {
            double shift=-adjustment*state->size/1000;int bounds=0;
            spacing.adjustment+=adjustment;
            if(prepared) {
                batch.adjustment+=show.matrix.a*(shift*state->scale);
                if(space || !(batch.adjustment>-.025*show.geometry.font && batch.adjustment<.025*show.geometry.font)) {
                    p_text_flush(p,state,&show,y,&batch);bounds=1;
                }
            }
            if(font && font->vertical_mode) p_translate(&tm,0,shift);else p_translate(&tm,shift*state->scale,0);
            if(bounds && !(fabs(p->display.a*(state->ctm.a*tm.e))+fabs(p->display.a*state->ctm.e)+fabs(p->display.e)<=1e7)) goto replay;
            continue;
        }
        if(!prepared) {
            double key[6];
            if(!p_show_transform(p,state,tm,&show)) return 0;
            if(!show.simple || show.geometry.dx!=1 || !(show.geometry.font>=.1 && show.geometry.font<=1e4)) goto replay;
            key[0]=state->size;key[1]=state->charspace;key[2]=state->wordspace;key[3]=state->scale;key[4]=show.matrix.a;key[5]=show.geometry.font;
            if(!font->text_generation || memcmp(key,font->text_key,sizeof(key))) {
                memcpy(font->text_key,key,sizeof(key));
                if(++font->text_generation==(1u<<29)) {
                    size_t i,j;for(i=0;i<256;i++) if(font->text_characters[i]) for(j=0;j<256;j++) font->text_characters[i][j].stamp=0;
                    font->text_generation=1;
                }
            }
            generation=font->text_generation;y=p->display.d*(state->ctm.d*tm.f+state->ctm.f)+p->display.f;prepared=1;
            if(!(fabs(p->display.a*(state->ctm.a*tm.e))+fabs(p->display.a*state->ctm.e)+fabs(p->display.e)<=1e7)) goto replay;
        }
        /* Bound roundoff well away from grouping thresholds. Exceptional
         * coordinates/strings replay through the checked character path. */
        {
            char *out=page->text.p;size_t used=page->text.n;
            while(pos<text.n) {
                uint32_t code;unsigned bytes=p_font_code(font,(Str){text.p+pos,text.n-pos},&code),tag;PTextCharacter *entry;
                if(!bytes) return p_error(p->doc,"PDF text does not match its font code spaces");
                if(spacing.previous && (spacing.adjustment || spacing.base)) {
                    PCharacter temporary,*character=p_cached_character(p->doc,font,code,bytes,&temporary);if(!character)return 0;
                    if(p_spacing_before(state,&spacing,character)) { page->text.n=used;p_text_flush(p,state,&show,y,&batch);used=page->text.n;out=page->text.p;space=1; }
                } else { spacing.adjustment=0;spacing.previous=1; }
                if(code>=65536 || bytes!=font->fixed_bytes) goto replay;
                entry=font->text_characters[code>>8];if(entry) entry+=code&255;
                if(!entry || (entry->stamp>>3)!=generation) {
                    entry=p_text_character(p,state,&show,code,bytes,generation);if(!entry) return 0;
                }
                tag=entry->stamp&7;
                if(tag<=4) {
                    if(!batch.active) {
                        doc2struct_pdf_glyph g=p_text_geometry(p,state,&show,y,tm.e,entry->extent,space);
                        if(p_text_may_overprint(page,&g))goto replay;
                        p_text_source_begin(p,state,&show,&g,entry->extent,&started);
                        page->text.n=used;if(!p_text_begin(page,&g)) goto memory;
                        used=page->text.n;out=page->text.p;batch.active=1;
                    }
                    memcpy(out+used,&entry->utf8,4);used+=tag;page->count++;
                    batch.origin=tm.e;batch.extent=entry->extent;batch.adjustment=0;space=0;
                } else {
                    if(!(fabs(entry->extent)<=1e4 && fabs(show.matrix.a*entry->step)<=1e4)) goto replay;
                    page->text.n=used;p_text_flush(p,state,&show,y,&batch);
                    if(tag==5) space|=entry->utf8!=0;
                    else if(tag==6) {
                        doc2struct_pdf_glyph g=p_text_geometry(p,state,&show,y,tm.e,entry->extent,space);unsigned char first;
                        if(p_text_may_overprint(page,&g))goto replay;
                        p_text_source_begin(p,state,&show,&g,entry->extent,&started);
                        if(!p_text_begin(page,&g)) goto memory;
                        used=page->text.n;out=page->text.p;memcpy(&first,&entry->utf8,1);
                        memcpy(out+used,&entry->utf8,4);used+=first<128?1:first<224?2:first<240?3:4;
                        page->count++;page->previous=g;page->text.n=used;space=0;
                        p->text_boundary=p_text_boundary(state,&show,&g,entry->extent);
                    } else {
                        PCharacter character;size_t at=0;
                        if(!(fabs(entry->step)<=1e100 && fabs(entry->extent)<=1e100)) goto replay;
                        if(!p_character(p->doc,font,code,bytes,&character)) return 0;
                        if(!character.text.p) goto replay;
                        /* A ligature/accessibility mapping can yield several
                         * Unicode scalars sharing one painted glyph's bounds. */
                        while(at<character.text.n) {
                            uint32_t cp=p_utf16(character.text,&at);
                            doc2struct_pdf_glyph g;
                            if(cp==0xfeff && at==2) continue;
                            if(p_space(cp)) { space=1;continue; }
                            if(cp<32)continue;
                            g=p_text_geometry(p,state,&show,y,tm.e,entry->extent,space);
                            if(at==2 && p_text_may_overprint(page,&g))goto replay;
                            p_text_source_begin(p,state,&show,&g,entry->extent,&started);
                            if(!p_text_scalar(p,&g,cp))return 0;
                            p->text_boundary=p_text_boundary(state,&show,&g,entry->extent);
                            used=page->text.n;space=0;
                        }
                        if(!p_text_reserve(page,source->bytes*6+8)) goto memory;
                        out=page->text.p;
                    }
                }
                tm.e+=tm.a*entry->step;pos+=bytes;
            }
            page->text.n=used;
        }
        if(page->count>PDF_MAX_STREAM/sizeof(doc2struct_pdf_glyph)) return p_error(p->doc,"PDF page glyph limit");
    }
    if(prepared) p_text_flush(p,state,&show,y,&batch);
    frame->text.tm=tm;frame->pending_space=space;return 1;
memory:
    return p_error(p->doc,"out of memory building PDF text runs");
replay:
    p->replay=1;return 0;
}

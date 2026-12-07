#include "pdf.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef doc2struct_pdf_glyph Glyph;
typedef PdfFragment Fragment;
typedef struct { size_t first, end; double y, font; } PdfRow;

/* Both storage representations end here. Layout supplies text/cell geometry;
 * instruction attributes and the shared-flow boundary have one definition. */
static int emit_run(PdfLayout *layout,Run *run,double left) {
    Document *d=layout->document;Run *stored;
    run->block=layout->block;run->line=layout->line;run->soft_break=layout->soft_break;
    if(ds_upper(run->text))run->flags|=ALL_CAPS;
    if(ds_proper(run->text))run->flags|=PROPER_CASE;
    run->font=run->font*4/3;run->has_font=1;
    run->indent=pdf_max(0,left)*4/3;run->has_indent=1;
    run->logical_cell=run->in_table && layout->logical_cells;
    if(layout->stream)return ds_flow_run(d,run);
    stored=ds_push_uninit(&d->arena,&d->runs,sizeof(*stored));if(!stored)return 0;
    *stored=*run;return 1;
}

/* A fragment owns a contiguous slice of the page's glyph array. No per-character
 * allocations: text is encoded once, directly into the result arena. */
int ds_pdf_emit(PdfLayout *layout, const doc2struct_pdf_page *page, PdfFragment f,
                int table, size_t row, size_t col, size_t rowspan, size_t colspan, int leading_space) {
    Document *d=layout->document;
    const Glyph *g=page->glyphs;
    size_t i=f.first;
    while(i<f.end) {
        size_t start=i, end=i+1, used=0, j;
        Run run={0};
        char *text;
        while(end<f.end && g[end].flags==g[start].flags && fabs(g[end].font-g[start].font)<.1) end++;
        if(end-start>(SIZE_MAX-2)/5) return 0;
        text=ds_alloc_uninit(&d->arena,(end-start)*5+2);
        if(!text) return 0;
        if(start==f.first && leading_space) text[used++]=' ';
        for(j=start;j<end;j++) {
            if(j>f.first && (g[j].space_before || pdf_glyph_gap(g+j-1,g+j)>.3*pdf_min(g[j-1].font,g[j].font))) text[used++]=' ';
            used+=pdf_utf8((unsigned char *)text+used,g[j].unicode);
        }
        text[used]=0;
        run.text=(Str){text,used};run.flags=g[start].flags;run.font=g[start].font;
        run.in_table=table; run.row=row; run.col=col; run.rowspan=rowspan; run.colspan=colspan;
        if(layout->rules && (layout->rules->pdf.region_layout || layout->rules->pdf.clip_to_page || layout->rules->pdf.detect_decorations)) {
            run.has_bbox=1; run.page=page->index;
            run.bbox[0]=g[start].left; run.bbox[1]=g[start].top;
            run.bbox[2]=g[start].right; run.bbox[3]=g[start].bottom;
            for(j=start+1;j<end;j++) {
                run.bbox[0]=pdf_min(run.bbox[0],g[j].left); run.bbox[1]=pdf_min(run.bbox[1],g[j].top);
                run.bbox[2]=pdf_max(run.bbox[2],g[j].right); run.bbox[3]=pdf_max(run.bbox[3],g[j].bottom);
            }
            run.bbox[0]+=layout->origin_x;run.bbox[2]+=layout->origin_x;
            for(j=0;j<4;j++) run.bbox[j]*=4.0/3;
        }
        if(!emit_run(layout,&run,f.left))return 0;
        i=end;
    }
    return 1;
}
static int emit(PdfLayout *layout, const doc2struct_pdf_page *page, Fragment f,
                int table, size_t row, size_t col, int leading_space) {
    return ds_pdf_emit(layout,page,f,table,row,col,1,1,leading_space);
}

static int numeric(const Glyph *glyphs, Fragment f) {
    size_t i, digits=0, other=0;
    for(i=f.first;i<f.end;i++) {
        uint32_t cp=glyphs[i].unicode;
        if(cp>='0' && cp<='9') digits++;
        else if(cp!='$' && cp!=',' && cp!='.' && cp!='(' && cp!=')' &&
                cp!='-' && cp!='%' && cp!=0x2014) other++;
    }
    return digits>0 && other==0;
}
static int aligned(const Fragment *f, PdfRow a, PdfRow b) {
    size_t i, n=a.end-a.first;
    if(n<2 || n!=b.end-b.first) return 0;
    for(i=0;i<n;i++) {
        const Fragment *x=f+a.first+i, *y=f+b.first+i;
        if(!x->horizontal || !y->horizontal ||
           pdf_min(fabs(x->left-y->left),fabs(x->right-y->right))>pdf_max(a.font,b.font)) return 0;
    }
    return 1;
}

/* Synthetic inter-character spaces do not participate in the original
 * numeric-cell predicate, which examines retained non-space characters only. */
static int numeric_text(PdfTextPage *page,Fragment fragment) {
    PdfTextSpan span=((PdfTextSpan *)page->spans.p)[fragment.first];PdfTextRun *runs=page->runs.p;size_t i,j;int digits=0;
    for(i=span.first;i<span.end;i++) {
        const unsigned char *text=(const unsigned char *)page->text.p+runs[i].first;size_t n=runs[i].end-runs[i].first;
        for(j=0;j<n;j++) {
            unsigned c=text[j];
            if(c>='0' && c<='9') digits=1;
            else if(c==' ' || c=='$' || c==',' || c=='.' || c=='(' || c==')' || c=='-' || c=='%') continue;
            else if(c==0xe2 && n-j>=3 && text[j+1]==0x80 && text[j+2]==0x94) j+=2;
            else return 0;
        }
    }
    return digits;
}
static int emit_fragment(PdfLayout *layout,const doc2struct_pdf_page *page,PdfTextPage *text_page,Fragment f,
                         int table,size_t row,size_t col,int leading_space) {
    PdfTextSpan *span;PdfTextRun *runs;size_t i;
    if(!text_page) return emit(layout,page,f,table,row,col,leading_space);
    span=(PdfTextSpan *)text_page->spans.p+f.first;runs=text_page->runs.p;
    for(i=span->first;i<span->end;i++) {
        PdfTextRun *part=runs+i;Run run={0};int prefix=i==span->first && leading_space;
        run.text=(Str){(char *)text_page->text.p+part->first-prefix,part->end-part->first+prefix};
        run.flags=part->flags;run.font=part->font;
        run.in_table=table;run.row=row;run.col=col;run.rowspan=run.colspan=1;
        if(!emit_run(layout,&run,f.left))return 0;
    }
    return 1;
}
static int layout_fragments(PdfLayout *layout,const doc2struct_pdf_page *page,Fragment *f,size_t count,PdfTextPage *text_page) {
    Arena *scratch=&layout->scratch;const Glyph *g=page->glyphs;Vec rows={0};PdfRow *r;
    size_t i,j,k,previous=SIZE_MAX;int ok=0;
    if(count>1) qsort(f,count,sizeof(*f),pdf_fragment_by_y);
    for(i=0;i<count;) {
        size_t start=i++;
        PdfRow *row=ds_push_uninit(scratch,&rows,sizeof(*row));
        if(!row) goto done;
        while(i<count && f[start].horizontal && f[i].horizontal &&
              fabs(f[i].y-f[start].y)<.35*pdf_min(f[start].font,f[i].font)) i++;
        *row=(PdfRow){start,i,f[start].y,f[start].font};
        if(i-start>1) qsort(f+start,i-start,sizeof(*f),pdf_fragment_by_x);
        /* Adjacent objects (including style changes) are one cell, not columns.
         * Leave their fragments separate so glyph order and styling survive. */
    }
    r=rows.p;
    for(i=0;i<rows.n;) {
        size_t end=i+1, columns=r[i].end-r[i].first;
        int table=0, separated=columns>=2;
        for(j=r[i].first+1;j<r[i].end;j++)
            if(f[j].left-f[j-1].right<1.5*r[i].font) separated=0;
        if(separated) {
            while(end<rows.n && aligned(f,r[i],r[end]) &&
                  r[end].y-r[end-1].y<2.2*pdf_max(r[end].font,r[end-1].font)) end++;
            /* Require repeated aligned rows and numeric evidence. This avoids
             * interpreting two newspaper-style text columns as a table. */
            if(end-i>=2) {
                for(j=i;j<end;j++) for(k=1;k<columns;k++)
                    if((text_page?numeric_text(text_page,f[r[j].first+k]):numeric(g,f[r[j].first+k]))) table=1;
            }
        }
        layout->soft_break=0;
        if(layout->document->join_wrapped_lines&&!table&&!separated&&previous!=SIZE_MAX) {
            Fragment a=f[r[previous].first],b=f[r[i].first];
            double right=f[r[previous].end-1].right;
            layout->soft_break=fabs(r[i].font-r[previous].font)<.5 &&
                r[i].y-r[previous].y>0 && r[i].y-r[previous].y<=1.6*r[i].font &&
                fabs(a.left-b.left)<=.5*r[i].font && right-a.left>.45*(layout->region_width>0?layout->region_width:page->width);
        }
        if(table) {
            previous=SIZE_MAX;
            for(j=i;j<end;j++) {
                for(k=0;k<columns;k++)
                    if(!emit_fragment(layout,page,text_page,f[r[j].first+k],1,j-i,k,0)) goto done;
                layout->line++;
            }
            layout->block++;
            i=end;
        } else if(separated && columns==2 && end-i>=3) {
            previous=SIZE_MAX;
            /* A sustained gutter without numeric cells: read each column down. */
            for(k=0;k<columns;k++) for(j=i;j<end;j++) {
                if(!emit_fragment(layout,page,text_page,f[r[j].first+k],0,0,0,0)) goto done;
                layout->block++; layout->line++;
            }
            i=end;
        } else {
            for(j=r[i].first;j<r[i].end;j++) {
                int space=j>r[i].first && ((text_page?((PdfTextSpan *)text_page->spans.p)[f[j].first].space:g[f[j].first].space_before) || f[j].left-f[j-1].right>.3*r[i].font);
                if(!emit_fragment(layout,page,text_page,f[j],0,0,0,space)) goto done;
            }
            previous=i;
            layout->block++; layout->line++; i++;
        }
    }
    ok=1;
done:
    if(!ok && !layout->document->arena.error[0])
        snprintf(layout->document->arena.error,sizeof(layout->document->arena.error),"%s",
                 scratch->error[0]?scratch->error:"PDF layout failed");
    ds_arena_free(scratch);
    return ok;
}

int ds_pdf_layout(void *context, const doc2struct_pdf_page *page) {
    PdfLayout *layout=context;
    Arena *scratch=&layout->scratch;
    Vec fragments={0};
    if(!pdf_build_fragments(scratch,page,&fragments,0))return 0;
    return layout_fragments(layout,page,fragments.p,fragments.n,NULL);
}
int ds_pdf_layout_text(PdfLayout *layout,const doc2struct_pdf_page *page,PdfTextPage *text_page) {
    return layout_fragments(layout,page,text_page->fragments.p,text_page->fragments.n,text_page);
}

/* Included by pdf.c. Geometry stays in page points until instruction export. */
typedef struct { size_t glyph; double baseline; } DecorationGlyph;
#define PDF_DECORATION_BINS 512
static size_t decoration_bin(double value,double minimum,double scale) {
    double at=(value-minimum)*scale;
    return at<=0?0:at>=PDF_DECORATION_BINS-1?PDF_DECORATION_BINS-1:(size_t)at;
}
static unsigned decoration_match(const doc2struct_pdf_rule *line,const doc2struct_pdf_glyph *g) {
    int vertical=line->bottom-line->top>line->right-line->left;
    double position=vertical?(line->left+line->right)*.5:(line->top+line->bottom)*.5;
    double offset=vertical?(position-g->x)*(-g->dy):(position-g->y)*g->dx;
    double low=vertical?g->top:g->left,high=vertical?g->bottom:g->right;
    double start=vertical?line->top:line->left,end=vertical?line->bottom:line->right;
    if ((vertical?fabs(g->dy):fabs(g->dx))<.98 || g->font<=0 ||
        line->thickness>pdf_max(.8,.14*g->font) || high<=low ||
        pdf_min(end,high)-pdf_max(start,low)<.6*(high-low)) return 0;
    if (offset>=-.04*g->font && offset<=.30*g->font) return UNDERLINE;
    if (offset>=-.66*g->font && offset<=-.16*g->font) return STRIKETHROUGH;
    return 0;
}
static int pdf_decorations(Arena *arena,doc2struct_pdf_page *view,
                           doc2struct_pdf_glyph *glyphs) {
    DecorationGlyph *refs;
    size_t i,j,axis;
    double maxfont=0;
    if (!view->count || !view->rule_count) return 1;
    if (view->count>SIZE_MAX/sizeof(*refs)) return 0;
    refs=ds_alloc_uninit(arena,view->count*sizeof(*refs));
    if (!refs) return 0;
    for (i=0;i<view->count;i++) maxfont=pdf_max(maxfont,glyphs[i].font);
    for (axis=0;axis<2;axis++) {
        size_t offsets[PDF_DECORATION_BINS+1]={0},next[PDF_DECORATION_BINS];
        double minimum=1e300,maximum=-1e300,scale;int eligible=0;
        for(i=0;i<view->rule_count;i++) {
            const doc2struct_pdf_rule *line=view->rules+i;
            int vertical=line->bottom-line->top>line->right-line->left;
            if((size_t)vertical==axis && !line->structural && line->thickness<=pdf_max(.8,.14*maxfont)) { eligible=1;break; }
        }
        if(!eligible) continue;
        for(i=0;i<view->count;i++) { double at=axis?glyphs[i].x:glyphs[i].y;minimum=pdf_min(minimum,at);maximum=pdf_max(maximum,at); }
        scale=maximum>minimum?(PDF_DECORATION_BINS-1)/(maximum-minimum):0;
        for(i=0;i<view->count;i++) offsets[decoration_bin(axis?glyphs[i].x:glyphs[i].y,minimum,scale)+1]++;
        for(i=0;i<PDF_DECORATION_BINS;i++) { offsets[i+1]+=offsets[i];next[i]=offsets[i]; }
        for(i=0;i<view->count;i++) {
            double at=axis?glyphs[i].x:glyphs[i].y;
            refs[next[decoration_bin(at,minimum,scale)]++]=(DecorationGlyph){i,at};
        }
        for (i=0;i<view->rule_count;i++) {
            const doc2struct_pdf_rule *line=view->rules+i;
            int vertical=line->bottom-line->top>line->right-line->left;
            double position=axis?(line->left+line->right)*.5:(line->top+line->bottom)*.5;
            double length=vertical?line->bottom-line->top:line->right-line->left;
            double covered=0;
            size_t first,end;double low=position-maxfont*.8,high=position+maxfont*.8;
            if ((size_t)vertical!=axis || line->structural || line->thickness>pdf_max(.8,.14*maxfont)) continue;
            if(high<=minimum || low>maximum) continue;
            first=offsets[decoration_bin(low,minimum,scale)];
            end=offsets[decoration_bin(high,minimum,scale)+1];
            for (j=first;j<end;j++) {
                const doc2struct_pdf_glyph *g=glyphs+refs[j].glyph;
                if(refs[j].baseline<low || refs[j].baseline>=high) continue;
                if (decoration_match(line,g))
                    covered+=vertical?pdf_min(line->bottom,g->bottom)-pdf_max(line->top,g->top):
                                      pdf_min(line->right,g->right)-pdf_max(line->left,g->left);
            }
            /* Borders extending through mostly empty cells are weak evidence
             * for a text decoration. Short word underlines remain eligible. */
            if (length>40 && covered<.35*length) continue;
            for (j=first;j<end;j++) {
                doc2struct_pdf_glyph *g=glyphs+refs[j].glyph;
                if(refs[j].baseline<low || refs[j].baseline>=high) continue;
                g->flags|=decoration_match(line,g);
            }
        }
    }
    return 1;
}
static int pdf_prepare_glyphs(Arena *arena,doc2struct_pdf_page *view,
                              doc2struct_pdf_glyph *glyphs,const PdfOptions *options) {
    size_t i,used=0,previous=SIZE_MAX;
    if (!options) return 1;
    if (options->clip_to_page) {
        for (i=0;i<view->count;i++) {
            doc2struct_pdf_glyph g=glyphs[i];
            if (g.right<-.05 || g.left>view->width+.05 || g.bottom<-.05 || g.top>view->height+.05) continue;
            if (previous!=SIZE_MAX && i!=previous+1) g.space_before=1;
            glyphs[used++]=g; previous=i;
        }
        view->count=used;
    }
    return !options->detect_decorations || pdf_decorations(arena,view,glyphs);
}

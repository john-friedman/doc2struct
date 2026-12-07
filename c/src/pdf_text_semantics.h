/* Text-placement semantics adapted from PDFium's CPDF_TextPage:
 * CalculateBaseSpace, CalculateBaseSpaceAdjustment, CalculateSpaceThreshold.
 * PDF spacing belongs before layout: glyph ink gaps are not word boundaries.
 * Upstream notices: c/vendor/pdfium_font/LICENSE. No document-specific rules. */
typedef struct { double base,adjustment;int previous; } PTextSpacing;
static double p_spacing_normalize(double width,double first,double second,double third) {
    return width/(width<first?2:width<second?4:width<third?5:6);
}
static double p_spacing_width(const PCharacter *character) {
    double width=character->width;
#ifdef DS_UPSTREAM_FONTS
    if(width<=0)width=character->upstream.box[2]-character->upstream.box[0];
#endif
    return pdf_max(width,0);
}
/* CPDF_TextPage::ProcessInsertObject uses advances, not the painted ink gap,
 * to recognize a word boundary between separate text-show operations. */
static int p_spacing_object(const PTextBoundary *a,const PTextBoundary *b) {
    double width,threshold,distance;
    if(!a->valid || !b->valid || !pdf_same_line(&a->glyph,&b->glyph))return 0;
    width=pdf_max(a->width,b->width);
    threshold=p_spacing_normalize(width,400,700,800)*(a->width>=b->width?a->xunit:b->xunit)/1000;
    distance=(b->glyph.x-a->glyph.x)*a->glyph.dx+(b->glyph.y-a->glyph.y)*a->glyph.dy;
    return threshold>0 && distance-a->width*a->xunit/1000>threshold;
}
static double p_spacing_threshold_width(const PState *state,double width) {
    double threshold=state->font->space_width;
    threshold=threshold>1000.0/3?0:threshold/2;
    if(!threshold) {
        if(width<=0)return 0;
        threshold=p_spacing_normalize(width,300,500,700);
    }
    return threshold;
}
static double p_spacing_threshold(const PState *state,const PCharacter *character) {
    return p_spacing_threshold_width(state,p_spacing_width(character));
}
static int p_spacing_prepare(PPage *page,const PState *state,PMatrix tm,PTextSource source,PTextSpacing *spacing) {
    double transformed,horizontal,minimum,pending=0;PMatrix matrix;size_t count=0;int kerning=0;
    memset(spacing,0,sizeof(*spacing));if(!state->charspace || !state->size)return 1;
    matrix=p_multiply(state->ctm,tm);
    horizontal=fabs(state->size)*hypot(matrix.a*state->scale,matrix.b*state->scale);
    if(!horizontal)return 1;
    transformed=state->charspace*(hypot(matrix.a*state->scale,matrix.b*state->scale)+hypot(matrix.c,matrix.d))/2;
    minimum=transformed;
    for(;;) {
        Str text={0};double adjustment=0;size_t pos=0;int kind=p_next_text(page,&source,&text,&adjustment);
        if(kind<0)return 0;if(!kind)break;if(kind==2) { pending+=adjustment;continue; }
        /* Base-space calculation distinguishes only 0, 1, 2 and >=3 items.
         * Do not decode a whole string twice just to establish its category;
         * emission validates and decodes every remaining character once. */
        if(text.n && count && pending) { double value=transformed-horizontal*pending/1000;if(value<minimum)minimum=value;kerning=1; }
        if(text.n)pending=0;
        while(count<3 && pos<text.n) {
            uint32_t code;unsigned bytes=p_font_code(state->font,(Str){text.p+pos,text.n-pos},&code);
            if(!bytes)return p_error(page->doc,"invalid font code while reading PDF spacing");pos+=bytes;
            count++;
        }
    }
    if(count>=2 && minimum>=0 && !(count==2 && kerning))spacing->base=minimum;
    if(fabs(state->charspace)>.001)spacing->base-=transformed;
    spacing->base=spacing->base*1000/horizontal;return 1;
}
static int p_spacing_before(const PState *state,PTextSpacing *spacing,const PCharacter *character) {
    double amount=-spacing->adjustment-spacing->base,threshold=0;int space=0;
    if(spacing->previous && amount>0) { threshold=p_spacing_threshold(state,character);space=threshold>0 && amount>=threshold; }
    spacing->adjustment=0;spacing->previous=1;return space;
}

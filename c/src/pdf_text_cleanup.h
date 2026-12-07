/* PDF text overprints, adapted from CPDF_TextPage::IsSameTextObject and
 * ProcessTextObjectItems. Compare source codes/font identity and geometry;
 * repeated letters at distinct positions remain distinct. Upstream notices:
 * c/vendor/pdfium_font/LICENSE. This runs before layout and standardization. */
typedef struct {
    size_t first,end;uint64_t hash;double left,right,top,bottom;
} PTextRunIdentity;
static PTextRunIdentity p_text_run_identity(const PPage *page,size_t first,size_t end) {
    const PTextUnit *units=page->units.p;const doc2struct_pdf_glyph *glyphs=page->glyphs.p;
    PTextRunIdentity run={first,end,UINT64_C(14695981039346656037),1e100,-1e100,1e100,-1e100};size_t i,j;
    for(i=first;i<end;i++) {
        run.hash=(run.hash^units[i].code)*UINT64_C(1099511628211);
        run.hash=(run.hash^(uint64_t)(uintptr_t)units[i].font)*UINT64_C(1099511628211);
        for(j=units[i].first;j<units[i].end;j++) {
            const doc2struct_pdf_glyph *g=glyphs+j;
            run.left=pdf_min(run.left,g->left);run.right=pdf_max(run.right,g->right);
            run.top=pdf_min(run.top,g->top);run.bottom=pdf_max(run.bottom,g->bottom);
        }
    }
    return run;
}
static int p_text_same_run(PPage *page,const PTextRunIdentity *a,const PTextRunIdentity *b) {
    const PTextUnit *units=page->units.p;const doc2struct_pdf_glyph *glyphs=page->glyphs.p;size_t i;
    const PTextUnit *first=units+a->first,*previous=units+b->first,*last=units+a->end-1;
    const doc2struct_pdf_glyph *x=glyphs+first->first,*y=glyphs+previous->first;
    double overlap=pdf_min(a->right,b->right)-pdf_max(a->left,b->left),height=pdf_min(a->bottom,b->bottom)-pdf_max(a->top,b->top);
    PCharacter temporary,*character;double width,max_size;
    if(a->hash!=b->hash || a->end-a->first!=b->end-b->first || first->font_size!=previous->font_size ||
       overlap<=0 || height<=0 || overlap<(a->right-a->left)/2 || x->dx*y->dx+x->dy*y->dy<.99)return 0;
    for(i=0;i<a->end-a->first;i++) {
        const PTextUnit *u=units+a->first+i,*v=units+b->first+i;
        if(u->font!=v->font || u->code!=v->code || !p_layer_equal(page,u,v))return 0;
    }
    character=p_cached_character(page->doc,last->font,last->code,last->bytes,&temporary);if(!character)return 0;
    width=fabs(character->width)*last->xunit/1000;
    if(!width)width=glyphs[last->first].right-glyphs[last->first].left;
    max_size=pdf_max(pdf_max(height,overlap),x->font);
    return fabs(x->x-y->x)<=.9*width && fabs(x->y-y->y)<=max_size/8;
}
static int p_remove_text_overprints(PPage *page) {
    PTextUnit *units=page->units.p;doc2struct_pdf_glyph *glyphs=page->glyphs.p;
    unsigned char *removed;PTextRunIdentity recent[5];size_t nrecent=0,first=0,i,j,changed=0;
    size_t characters[7],ncharacters=0;
    if(!page->units.n)return 1;
    removed=ds_alloc(&page->arena,page->units.n);if(!removed)return p_error(page->doc,"out of memory checking PDF text overprints");
    while(first<page->units.n) {
        size_t end=first+1;PTextRunIdentity current;
        while(end<page->units.n && units[end].run==units[first].run)end++;
        current=p_text_run_identity(page,first,end);
        for(i=0;i<nrecent;i++)if(p_text_same_run(page,&current,recent+i)) {
            memset(removed+first,1,end-first);changed+=end-first;break;
        }
        if(page->doc->failed)return 0;
        if(nrecent==5) { memmove(recent,recent+1,4*sizeof(*recent));nrecent--; }
        recent[nrecent++]=current;first=end;
    }
    for(i=0;i<page->units.n;i++)if(!removed[i]) {
        const PTextUnit *unit=units+i;const doc2struct_pdf_glyph *g=glyphs+unit->first;size_t searched=0;double threshold=.07*unit->xunit;
        if(!(threshold>0))continue;
        for(j=ncharacters;j && searched<7;) {
            const PTextUnit *before=units+characters[--j];const doc2struct_pdf_glyph *h=glyphs+before->first;
            searched+=before->end-before->first;
            if(unit->font==before->font && unit->code==before->code &&
               fabs(unit->xunit-before->xunit)<1e-5*pdf_max(unit->xunit,1) &&
               fabs(unit->yunit-before->yunit)<1e-5*pdf_max(unit->yunit,1) &&
               g->dx*h->dx+g->dy*h->dy>.99 && fabs(g->x-h->x)<threshold && fabs(g->y-h->y)<threshold &&
               p_layer_equal(page,unit,before)) { removed[i]=1;changed++;break; }
        }
        if(!removed[i]) {
            if(ncharacters==7) { memmove(characters,characters+1,6*sizeof(*characters));ncharacters--; }
            characters[ncharacters++]=i;
        }
    }
    if(changed) {
        size_t read=0,out=0,kept=0;
        for(i=0;i<page->units.n;i++) {
            PTextUnit unit=units[i];while(read<unit.first)glyphs[out++]=glyphs[read++];
            if(!removed[i]) {
                size_t begin=out;while(read<unit.end)glyphs[out++]=glyphs[read++];
                unit.first=begin;unit.end=out;units[kept++]=unit;
            } else read=unit.end;
        }
        while(read<page->glyphs.n)glyphs[out++]=glyphs[read++];page->glyphs.n=out;page->units.n=kept;
    }
    return !page->doc->failed;
}
static int p_text_object_spaces(PPage *page) {
    const PTextUnit *units=page->units.p;doc2struct_pdf_glyph *glyphs=page->glyphs.p;size_t i;
    for(i=1;i<page->units.n;i++) {
        const PTextUnit *a=units+i-1,*b=units+i;PCharacter temporary,*character;PTextBoundary before,after;
        if(a->run==b->run || a->end!=b->first || glyphs[b->first].space_before ||
           a->font->vertical_mode || b->font->vertical_mode)continue;
        character=p_cached_character(page->doc,a->font,a->code,a->bytes,&temporary);if(!character)return 0;
        before=(PTextBoundary){glyphs[a->end-1],p_spacing_width(character),a->xunit,1};
        character=p_cached_character(page->doc,b->font,b->code,b->bytes,&temporary);if(!character)return 0;
        after=(PTextBoundary){glyphs[b->first],p_spacing_width(character),b->xunit,1};
        glyphs[b->first].space_before|=p_spacing_object(&before,&after);
    }
    return 1;
}

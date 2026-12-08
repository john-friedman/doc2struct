/* A PDF may paint glyph programs and supply the same text independently in an
 * invisible OCR/accessibility layer. Reconcile those source representations
 * before layout. Ordered correspondence matters: nearest-neighbour guesses
 * can exchange adjacent narrow letters. No recovered label is fed back into
 * a font program, since one painted glyph can represent several characters. */
typedef struct { size_t unit;double x,y,size;unsigned axis; } PLayerPosition;
static int p_layer_position_compare(const void *aa,const void *bb) {
    const PLayerPosition *a=aa,*b=bb;
    if(a->axis!=b->axis)return a->axis<b->axis?-1:1;
    if(a->y!=b->y)return a->y<b->y?-1:1;
    if(a->x!=b->x)return a->x<b->x?-1:1;
    return a->unit<b->unit?-1:a->unit>b->unit;
}
static int p_layer_x_compare(const void *aa,const void *bb) {
    const PLayerPosition *a=aa,*b=bb;
    if(a->x!=b->x)return a->x<b->x?-1:1;
    return a->unit<b->unit?-1:a->unit>b->unit;
}
static int p_layer_equal(const PPage *p,const PTextUnit *a,const PTextUnit *b) {
    const doc2struct_pdf_glyph *g=p->glyphs.p;size_t i;
    if(a->end-a->first!=b->end-b->first)return 0;
    for(i=0;i<a->end-a->first;i++)if(g[a->first+i].unicode!=g[b->first+i].unicode)return 0;
    return 1;
}
static double p_layer_cost(const PPage *p,const PLayerPosition *a,const PLayerPosition *b) {
    const PTextUnit *units=p->units.p,*target=units+a->unit,*reference=units+b->unit;
    double size=pdf_min(a->size,b->size),dx=a->x-b->x,dy=a->y-b->y;
    if(!(size>0) || fabs(a->size-b->size)>.12*pdf_max(a->size,b->size) ||
       fabs(dx)>.22*size+.03 || fabs(dy)>.04*size+.03)return 1e20;
    if(p_unicode_authoritative(target->source) && !p_layer_equal(p,target,reference))return 1e20;
    return (dx*dx+16*dy*dy)/(size*size);
}
static int p_reconcile_layers(PPage *p) {
    PTextUnit *units=p->units.p;doc2struct_pdf_glyph *glyphs=p->glyphs.p;
    PLayerPosition *positions,*targets,*references;size_t *replacement,*pairs;
    unsigned char *removed,*steps=NULL;double *scores=NULL;size_t capacity=0,score_capacity=0;
    size_t i,j,n=0,first,changed=0;int hidden=0,visible=0;
    for(i=0;i<p->units.n;i++) {
        if((units[i].render&3)==3 && p_unicode_authoritative(units[i].source))hidden=1;
        else if((units[i].render&3)!=3)visible=1;
    }
    if(!hidden || !visible)return 1;
    positions=ds_alloc_uninit(&p->arena,p->units.n*sizeof(*positions));
    targets=ds_alloc_uninit(&p->arena,p->units.n*sizeof(*targets));
    references=ds_alloc_uninit(&p->arena,p->units.n*sizeof(*references));
    replacement=ds_alloc_uninit(&p->arena,p->units.n*sizeof(*replacement));
    pairs=ds_alloc_uninit(&p->arena,p->units.n*sizeof(*pairs));
    removed=ds_alloc(&p->arena,p->units.n);
    if(!positions || !targets || !references || !replacement || !pairs || !removed)goto memory;
    for(i=0;i<p->units.n;i++) {
        const doc2struct_pdf_glyph *g=glyphs+units[i].first;PLayerPosition pos={i,0,0,g->font,0};
        replacement[i]=SIZE_MAX;
        if(g->x<0 || g->x>p->view.width || g->y<0 || g->y>p->view.height || !(g->font>.01))continue;
        if(fabs(g->dy)<.01 && fabs(g->dx)>.99) {
            pos.axis=g->dx>0?0:2;pos.x=g->x*g->dx;pos.y=g->y*g->dx;
        } else if(fabs(g->dx)<.01 && fabs(g->dy)>.99) {
            pos.axis=g->dy>0?1:3;pos.x=g->y*g->dy;pos.y=-g->x*g->dy;
        } else continue;
        positions[n++]=pos;
    }
    qsort(positions,n,sizeof(*positions),p_layer_position_compare);
    for(first=0;first<n;) {
        size_t end=first+1,nt=0,nr=0,cells,matched=0,t,r;double baseline=positions[first].y;
        while(end<n && positions[end].axis==positions[first].axis &&
              positions[end].y-baseline<=.04*pdf_min(positions[first].size,positions[end].size)+.03)end++;
        for(i=first;i<end;i++) {
            PLayerPosition pos=positions[i];PTextUnit *u=units+pos.unit;
            if((u->render&3)==3) { if(p_unicode_authoritative(u->source))references[nr++]=pos; }
            else targets[nt++]=pos;
        }
        first=end;if(!nt || !nr || nt>4096 || nr>4096 || nt>1048576/nr)continue;
        qsort(targets,nt,sizeof(*targets),p_layer_x_compare);qsort(references,nr,sizeof(*references),p_layer_x_compare);
        /* Equal-length layers with zero-cost ordered pairs already attain
         * the DP's lower bound. Every gap costs .06, so the same full diagonal
         * is its unique optimum; there is no alignment matrix to construct. */
        if(nt==nr) {
            for(t=0;t<nt;t++)if(p_layer_cost(p,targets+t,references+t)!=0)break;
            if(t==nt) { for(t=0;t<nt;t++)pairs[t]=t;matched=nt;goto aligned; }
        }
        cells=(nt+1)*(nr+1);
        if(cells>capacity) { steps=ds_alloc_uninit(&p->arena,cells);capacity=cells;if(!steps)goto memory; }
        if(nr+1>score_capacity) { scores=ds_alloc_uninit(&p->arena,2*(nr+1)*sizeof(double));score_capacity=nr+1;if(!scores)goto memory; }
        for(r=0;r<=nr;r++)scores[r]=r*.06;
        for(t=1;t<=nt;t++) {
            const PLayerPosition *target=targets+t-1;
            double reach=.22*target->size+.03;
            size_t lo=0,hi=nr,start,stop;
            double *previous=scores+((t-1)&1)*(nr+1),*current=scores+(t&1)*(nr+1);current[0]=t*.06;
            /* The original cost rejects any pair beyond this interval, since
             * min(target size, reference size) cannot exceed target size.
             * Keep the same DP and tie order; skip only impossible geometry. */
            while(lo<hi) { size_t mid=lo+(hi-lo)/2;if(target->x-references[mid].x>reach)lo=mid+1;else hi=mid; }
            start=lo;hi=nr;
            while(lo<hi) { size_t mid=lo+(hi-lo)/2;if(references[mid].x-target->x<=reach)lo=mid+1;else hi=mid; }
            stop=lo;
            for(r=1;r<=nr;r++) {
                double best;unsigned char step;
                if(r-1>=start && r-1<stop) {
                    best=previous[r-1]+p_layer_cost(p,target,references+r-1);step=0;
                    if(previous[r]+.06<best) { best=previous[r]+.06;step=1; }
                } else { best=previous[r]+.06;step=1; }
                if(current[r-1]+.06<best) { best=current[r-1]+.06;step=2; }
                current[r]=best;steps[t*(nr+1)+r]=step;
            }
        }
        for(t=0;t<nt;t++)pairs[t]=SIZE_MAX;
        t=nt;r=nr;
        while(t && r) {
            unsigned char step=steps[t*(nr+1)+r];
            if(!step) { pairs[--t]=--r;matched++; }
            else if(step==1)t--;else r--;
        }
aligned:
        /* A few nearby characters are insufficient evidence of a duplicated
         * text line. Keep all source text when the layers do not agree. */
        if(matched<3 || matched*5<nt*4 || matched*5<nr*4)continue;
        for(t=0;t<nt;t++)if(pairs[t]!=SIZE_MAX) {
            size_t a=targets[t].unit,b=references[pairs[t]].unit;
            if(!p_unicode_authoritative(units[a].source))replacement[a]=b;
            removed[b]=1;changed++;
        }
    }
    if(changed) {
        size_t count=p->glyphs.n,out=0,unit=0,index=0,kept=0;doc2struct_pdf_glyph *result;
        PTextUnit *retained;
        for(i=0;i<p->units.n;i++)if(replacement[i]!=SIZE_MAX) {
            PTextUnit *ref=units+replacement[i];
            if(ref->end-ref->first>units[i].end-units[i].first)count+=ref->end-ref->first-(units[i].end-units[i].first);
        }
        if(count>PDF_MAX_STREAM/sizeof(*result))return p_error(p->doc,"PDF reconciled glyph limit");
        result=ds_alloc_uninit(&p->arena,count*sizeof(*result));if(!result)goto memory;
        retained=ds_alloc_uninit(&p->arena,p->units.n*sizeof(*retained));if(!retained)goto memory;
        while(index<p->glyphs.n) {
            if(unit<p->units.n && units[unit].first==index) {
                PTextUnit *u=units+unit;
                if(!removed[unit]) {
                    size_t begin=out;
                    if(replacement[unit]!=SIZE_MAX) {
                        PTextUnit *ref=units+replacement[unit];doc2struct_pdf_glyph base=glyphs[u->first];
                        for(j=ref->first;j<ref->end;j++) { result[out]=base;result[out++].unicode=glyphs[j].unicode;base.space_before=0; }
                        u->source=P_UNICODE_LAYER;
                    } else for(j=u->first;j<u->end;j++)result[out++]=glyphs[j];
                    retained[kept]=*u;retained[kept].first=begin;retained[kept++].end=out;
                }
                index=u->end;unit++;
            } else result[out++]=glyphs[index++];
        }
        p->glyphs=(Vec){result,out,count};
        p->units=(Vec){retained,kept,p->units.n};
    }
    return 1;
memory:return p_error(p->doc,"out of memory reconciling PDF text layers");
}

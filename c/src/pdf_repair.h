/* Cross-reference recovery follows PDFium Parser::RebuildCrossRef: scan
 * indirect object headers, skip strings and stream payloads, retain trailers,
 * then index compressed object streams. Only damaged indices enter this path;
 * ordinary PDFs keep lazy object loading and never scan their whole input. */
typedef struct { unsigned id;size_t offset; } PRebuiltStream;
/* A valid final classic table needs no object scan when only its startxref
 * pointer is damaged. Find its trailer/table before the latest pointer token;
 * stop at an indirect object so an older table cannot replace a newer stream. */
static int p_tail_xref(Str input,size_t tail,size_t *offset) {
    size_t at=tail,limit=tail>8*1024*1024?tail-8*1024*1024:0;int trailer=0;
    while(at>limit) {
        size_t start=--at,end;
        if(start && input.p[start-1]!='\r' && input.p[start-1]!='\n')continue;
        while(start<tail && (input.p[start]==' ' || input.p[start]=='\t'))start++;
        end=start;while(end<tail && !p_delim((unsigned char)input.p[end]))end++;
        if(ds_is((Str){input.p+start,end-start},"trailer"))trailer=1;
        else if(ds_is((Str){input.p+start,end-start},"endobj") || ds_is((Str){input.p+start,end-start},"endstream"))return 0;
        else if(trailer && ds_is((Str){input.p+start,end-start},"xref")) { *offset=start;return 1; }
    }
    return 0;
}
static int p_repaired_index_headers(PDoc *d) {
    size_t i;
    /* Trust a relocated classic table only when all its normal addresses
     * identify the advertised objects. Hybrid/compressed indices use the
     * complete reconstruction below, including their object-stream indices. */
    for(i=1;i<d->nxref;i++) {
        PXref entry=d->xref[i];PLex lex={d,&d->arena,d->input,entry.offset};size_t id,gen;
        if(!entry.present || !entry.type)continue;
        if(entry.type!=1 || entry.offset>=d->input.n || !p_uint(&lex,&id) || !p_uint(&lex,&gen) ||
           id!=i || gen!=entry.gen || !p_match(&lex,"obj"))return 0;
    }
    return !d->failed;
}
static void p_rebuild_trailer(PDoc *d,PValue *value) {
    PValue *v;if(!value || value->kind!=P_DICT)return;
    if((v=p_get(value,"Root")))d->root=v;
    if((v=p_get(value,"Encrypt")))d->encrypt=v;
    v=p_get(value,"ID");
    if(v && v->kind==P_ARRAY && v->count && v->items[0]->kind==P_STRING)d->file_id=v->items[0]->str;
}
static int p_rebuild_stream(PLex *l,PValue *value) {
    size_t start,length;PLex end;Str found;
    if(!p_match(l,"stream"))return 1;
    if(l->pos<l->bytes.n && l->bytes.p[l->pos]=='\r')l->pos++;
    if(l->pos<l->bytes.n && l->bytes.p[l->pos]=='\n')l->pos++;
    start=l->pos;length=p_size(p_get(value,"Length"),SIZE_MAX);
    if(length<=l->bytes.n-start) {
        end=*l;end.pos=start+length;
        if(p_match(&end,"endstream")) { l->pos=end.pos;return 1; }
    }
    /* An indirect or damaged length cannot be resolved until the index exists.
     * A terminator must be token-delimited and followed by endobj, so bytes
     * merely spelling endstream inside an encoded payload are not sufficient. */
    while(l->pos<l->bytes.n) {
        found=p_find((Str){l->bytes.p+l->pos,l->bytes.n-l->pos},"endstream");if(!found.p)break;
        l->pos=(size_t)(found.p-l->bytes.p);end=*l;
        if((l->pos==start || p_white((unsigned char)l->bytes.p[l->pos-1])) &&
           p_match(&end,"endstream") && p_match(&end,"endobj")) { l->pos=end.pos;return 1; }
        l->pos++;
    }
    return p_error(l->doc,"missing PDF stream terminator during index recovery");
}
static int p_rebuild_xref(PDoc *d) {
    PLex l={d,&d->arena,d->input,0};Vec streams={0};size_t i,catalog=0;unsigned catalog_gen=0;
    if(d->arena.error[0])return 0;
    free(d->xref);d->xref=NULL;d->nxref=0;d->root=NULL;d->encrypt=NULL;d->file_id=(Str){0};
    d->failed=0;d->crypt_ready=0;d->resolve_depth=0;if(d->error)d->error->message[0]=0;
    while(l.pos<l.bytes.n && !d->failed) {
        size_t start,id,gen;unsigned c;PLex next;PValue *value;
        p_skip(&l);if(l.pos==l.bytes.n)break;start=l.pos;c=(unsigned char)l.bytes.p[l.pos];
        /* Outside an indirect object these strings are tokens to skip, not
         * document values. A damaged tail can contain an unmatched delimiter;
         * reaching EOF here must not discard the valid objects already found. */
        if(c=='(') {
            size_t first=l.pos+1;l.pos=first+p_literal_span(l.bytes.p+first,l.bytes.n-first);
            if(l.pos<l.bytes.n)l.pos++;continue;
        }
        if(c=='<' && l.pos+1<l.bytes.n && l.bytes.p[l.pos+1]!='<') {
            const char *end=memchr(l.bytes.p+l.pos+1,'>',l.bytes.n-l.pos-1);
            l.pos=end?(size_t)(end-l.bytes.p)+1:l.bytes.n;continue;
        }
        if(c=='/') { l.pos++;while(l.pos<l.bytes.n && !p_delim((unsigned char)l.bytes.p[l.pos]))l.pos++;continue; }
        next=l;
        if((unsigned)(c-'0')<10 && p_uint(&next,&id) && p_uint(&next,&gen) && p_match(&next,"obj")) {
            if(!id || id>=PDF_MAX_OBJECTS || gen>65535)return p_error(d,"invalid PDF object header during index recovery");
            value=p_value(&next,0);if(!value)return 0;
            if(!p_xref_grow(d,id+1))return 0;
            d->xref[id]=(PXref){start,0,(unsigned)gen,1,1,0,NULL};
            if(p_named(p_get(value,"Type"),"Catalog")) { catalog=id;catalog_gen=(unsigned)gen; }
            if(p_named(p_get(value,"Type"),"XRef"))p_rebuild_trailer(d,value);
            if(p_named(p_get(value,"Type"),"ObjStm")) {
                PRebuiltStream *stream=ds_push(&d->arena,&streams,sizeof(*stream));if(!stream)return p_error(d,"out of memory rebuilding PDF index");
                *stream=(PRebuiltStream){(unsigned)id,start};
            }
            if(value->kind==P_DICT && !p_rebuild_stream(&next,value))return 0;
            l.pos=next.pos;continue;
        }
        next=l;
        if(p_match(&next,"trailer")) { value=p_value(&next,0);if(!value)return 0;p_rebuild_trailer(d,value);l.pos=next.pos;continue; }
        l.pos++;while(l.pos<l.bytes.n && !p_delim((unsigned char)l.bytes.p[l.pos]))l.pos++;
    }
    if(d->failed || !d->nxref)return p_error(d,"cannot rebuild PDF object index");
    if(!d->root && catalog) {
        d->root=p_new(&l,P_REF);if(!d->root)return 0;d->root->ref=(unsigned)catalog;d->root->gen=catalog_gen;
    }
    if(!p_crypt_open(d))return 0;
    for(i=0;i<streams.n;i++) {
        PRebuiltStream *record=(PRebuiltStream *)streams.p+i;PValue ref={0},*stream;Str data;PLex index;size_t n,first,j;
        if(d->xref[record->id].type!=1 || d->xref[record->id].offset!=record->offset)continue;
        ref.kind=P_REF;ref.ref=record->id;ref.gen=d->xref[record->id].gen;
        stream=p_resolve(d,&ref);if(!stream)return 0;data=p_stream(d,stream);if(d->failed)return 0;
        n=p_size(p_get(stream,"N"),SIZE_MAX);first=p_size(p_get(stream,"First"),SIZE_MAX);
        if(n>PDF_MAX_OBJECTS || first>data.n)return p_error(d,"invalid recovered PDF object stream");
        index=(PLex){d,&d->arena,data,0};
        for(j=0;j<n;j++) {
            size_t id,offset,previous;PXref *entry;
            if(!p_uint(&index,&id) || !p_uint(&index,&offset) || !id || id>=PDF_MAX_OBJECTS || index.pos>first || offset>data.n-first)
                return p_error(d,"invalid recovered PDF object stream index");
            if(!p_xref_grow(d,id+1))return 0;entry=d->xref+id;previous=entry->offset;
            if(entry->type==2)previous=previous<d->nxref?d->xref[previous].offset:0;
            if(!entry->present || previous<=record->offset)*entry=(PXref){record->id,(unsigned)j,0,2,1,0,NULL};
        }
    }
    return !d->failed;
}

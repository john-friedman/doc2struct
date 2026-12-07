/* ToUnicode is an optional, code-to-Unicode map, not a font Encoding CMap.
 * PDFium validates bfchar/bfrange sections independently. Invalid sections
 * must not discard valid earlier mappings or the underlying font encoding. */
typedef struct { uint32_t first,last;PValue *target; } PUnicodeRange;
static unsigned p_unicode_collection_name(Str name) {
    static const char *const names[]={"Adobe-CNS1-UCS2","Adobe-GB1-UCS2","Adobe-Japan1-UCS2","Adobe-Korea1-UCS2"};unsigned i;
    for(i=0;i<4;i++)if(ds_is(name,names[i]))return i+1;return 0;
}
static int p_unicode_code(PValue *value,uint32_t *code) {
    if(!value || value->kind!=P_STRING || !value->str.n || value->str.n>4)return 0;
    *code=p_be(value->str);return 1;
}
static int p_unicode_section(PDoc *doc,PLex *lex,PCMap *map,size_t expected,int range) {
    Vec ranges={0};PValue *a,*b,*target;size_t entries=0,i;int valid=expected<=160000;
    while(!doc->failed) {
        PUnicodeRange entry={0};PUnicodeRange *slot;
        p_skip(lex);if(lex->pos==lex->bytes.n)break;
        a=p_value(lex,0);if(!a)break;
        if(a->kind==P_WORD && (ds_is(a->str,"endbfchar") || ds_is(a->str,"endbfrange")))break;
        if(!valid)continue;
        if(!p_unicode_code(a,&entry.first)) { valid=0;continue; }
        entry.last=entry.first;b=p_value(lex,0);target=b;
        if(range) {
            if(!p_unicode_code(b,&entry.last) || entry.last<entry.first || entry.last-entry.first>1048576) { valid=0;continue; }
            target=p_value(lex,0);
        }
        if(!target || (target->kind!=P_STRING && !(range && target->kind==P_ARRAY))) { valid=0;continue; }
        if(target->kind==P_ARRAY) {
            size_t needed=(size_t)(entry.last-entry.first)+1;
            if(target->count!=needed) { valid=0;continue; }
            for(i=0;i<needed;i++)if(target->items[i]->kind!=P_STRING) { valid=0;break; }
            if(!valid)continue;
        }
        entry.target=target;entries++;
        if(entries>expected) { valid=0;continue; }
        slot=ds_push_uninit(&doc->arena,&ranges,sizeof(*slot));if(!slot)return p_error(doc,"out of memory reading ToUnicode section");*slot=entry;
    }
    if(!valid || entries!=expected)return !doc->failed;
    for(i=0;i<ranges.n;i++) {
        PUnicodeRange *entry=(PUnicodeRange *)ranges.p+i;uint32_t delta;
        for(delta=0;delta<=entry->last-entry->first;delta++) {
            Str text=entry->target->kind==P_ARRAY?entry->target->items[delta]->str:entry->target->str;
            /* StringToWideString consumes complete UTF-16 code units. */
            if(text.n<2)continue;text.n&=~(size_t)1;
            if(delta && entry->target->kind!=P_ARRAY) {
                unsigned char *copy;size_t j=text.n;uint32_t carry=delta;
                text=ds_copy(&doc->arena,text);if(!text.p)return p_error(doc,"out of memory reading ToUnicode range");copy=(unsigned char *)text.p;
                while(j && carry) { unsigned value=copy[--j]+(carry&255);copy[j]=(unsigned char)value;carry=(carry>>8)+(value>>8); }
            }
            /* Leading zeroes in a source code do not create a new character
             * namespace. PDFium indexes ToUnicode by integer charcode. */
            {
                PMapping *old=p_mapping(&map->unicode,entry->first+delta,0);
                /* Duplicate entries follow ToUnicodeMap::InsertIntoMaps:
                 * a single-unit destination precedes a sequence; duplicate
                 * single destinations use the smaller UTF-16 value. */
                if(old && ((old->text.n==2 && (text.n!=2 || font_u16((const unsigned char *)old->text.p)<=font_u16((const unsigned char *)text.p))) ||
                           (old->text.n!=2 && text.n!=2)))continue;
                if(!p_map_char(doc,&map->unicode,entry->first+delta,0,text,0))return 0;
            }
        }
    }
    return !doc->failed;
}
static int p_unicode_map_read(PDoc *doc,PValue *value,PCMap *map,unsigned depth) {
    PValue *stream,*previous=NULL;Str data;PLex lex;
    if(depth>16)return 1;
    stream=p_optional_font_object(doc,value,NULL);if(!stream)return !doc->failed;
    if(stream->kind==P_NAME) {
        unsigned collection=p_unicode_collection_name(stream->str);if(collection)map->unicode_collection=collection;
        /* Identity-H is an Encoding CMap, not a Unicode map. In particular,
         * it cannot turn an anonymous glyph number into a Unicode scalar. */
        return 1;
    }
    if(!stream->has_stream)return 1;
    if(p_get(stream,"UseCMap") && !p_unicode_map_read(doc,p_get(stream,"UseCMap"),map,depth+1))return 0;
    data=p_stream(doc,stream);if(doc->failed)return 0;lex=(PLex){doc,&doc->arena,data,0};
    while(!doc->failed) {
        PValue *token;p_skip(&lex);if(lex.pos==data.n)break;token=p_value(&lex,0);if(!token)break;
        if(token->kind==P_WORD) {
            int bfchar=ds_is(token->str,"beginbfchar"),range=ds_is(token->str,"beginbfrange");
            if(bfchar || range) {
                size_t count=previous && previous->kind==P_NUM?p_size(previous,SIZE_MAX):SIZE_MAX;
                if(!p_unicode_section(doc,&lex,map,count,range))return 0;
            } else if(ds_is(token->str,"usecmap") && previous && previous->kind==P_NAME) {
                if(!p_unicode_map_read(doc,previous,map,depth+1))return 0;
            }
        } else if(token->kind==P_NAME) {
            /* PDFium also recognizes the registered base collection when its
             * name appears in an otherwise empty ToUnicode program. */
            unsigned collection=p_unicode_collection_name(token->str);if(collection)map->unicode_collection=collection;
        }
        previous=token;
    }
    return !doc->failed;
}
static int p_load_unicode_map(PDoc *doc,PValue *value,PCMap *map) {
    doc2struct_error local={{0}},*saved=doc->error;int ok;
    doc->error=&local;ok=p_unicode_map_read(doc,value,map,0);doc->error=saved;
    if(!ok || doc->failed) {
        if(doc->arena.error[0] || strstr(local.message,"out of memory") || strstr(local.message,"limit")) {
            if(saved)snprintf(saved->message,sizeof(saved->message),"%s",local.message);return 0;
        }
        doc->failed=0;
    }
    return 1;
}

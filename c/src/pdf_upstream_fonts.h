/* Native PDF objects retain their original references. Only direct font or
 * resource dictionaries need serialization into the upstream object model. */
static int p_upstream_write(PDoc *doc,Vec *out,const void *bytes,size_t size) {
    size_t i;if(size>PDF_MAX_STREAM-out->n)return p_error(doc,"upstream font dictionary size limit");
    for(i=0;i<size;i++) { char *p=ds_push_uninit(&doc->arena,out,1);if(!p)return p_error(doc,"out of memory adapting font dictionary");*p=((const char *)bytes)[i]; }return 1;
}
static int p_upstream_name(PDoc *doc,Vec *out,Str name) {
    static const char digits[]="0123456789ABCDEF";size_t i;if(!p_upstream_write(doc,out,"/",1))return 0;
    for(i=0;i<name.n;i++) { unsigned c=(unsigned char)name.p[i];char encoded[3]={'#',digits[c>>4],digits[c&15]};if(!p_upstream_write(doc,out,encoded,3))return 0; }return 1;
}
static int p_upstream_value(PDoc *doc,Vec *out,PValue *v,unsigned depth) {
    size_t i;char number[768];int n;if(depth>PDF_MAX_DEPTH)return p_error(doc,"upstream font dictionary depth limit");
    if(!v || v->kind==P_NULL)return p_upstream_write(doc,out,"null ",5);
    switch(v->kind) {
    case P_REF:n=snprintf(number,sizeof(number),"%u %u R ",v->ref,v->gen);return p_upstream_write(doc,out,number,(size_t)n);
    case P_NUM:
        if(!isfinite(p_number(v)))return p_error(doc,"invalid number in font dictionary");
        n=snprintf(number,sizeof(number),"%.17f",p_number(v));if(n<0 || n>=(int)sizeof(number))return 0;
        while(n>0 && number[n-1]=='0')n--;if(n>0 && number[n-1]=='.')n--;number[n++]=' ';
        return p_upstream_write(doc,out,number,(size_t)n);
    case P_NAME:return p_upstream_name(doc,out,v->str) && p_upstream_write(doc,out," ",1);
    case P_STRING:
        if(!p_upstream_write(doc,out,"<",1))return 0;
        for(i=0;i<v->str.n;i++) { static const char hex[]="0123456789ABCDEF";unsigned c=(unsigned char)v->str.p[i];char encoded[2]={hex[c>>4],hex[c&15]};if(!p_upstream_write(doc,out,encoded,2))return 0; }
        return p_upstream_write(doc,out,"> ",2);
    case P_ARRAY:
        if(!p_upstream_write(doc,out,"[",1))return 0;for(i=0;i<v->count;i++)if(!p_upstream_value(doc,out,v->items[i],depth+1))return 0;return p_upstream_write(doc,out,"] ",2);
    case P_DICT:
        if(v->has_stream)return p_error(doc,"direct stream in font dictionary");
        if(!p_upstream_write(doc,out,"<<",2))return 0;
        for(i=0;i<v->count;i++)if(!p_upstream_name(doc,out,v->pairs[i].key) || !p_upstream_write(doc,out," ",1) || !p_upstream_value(doc,out,v->pairs[i].value,depth+1))return 0;
        return p_upstream_write(doc,out,">> ",3);
    case P_WORD:
        if(ds_is(v->str,"true") || ds_is(v->str,"false"))return p_upstream_write(doc,out,v->str.p,v->str.n) && p_upstream_write(doc,out," ",1);
        break;
    }
    return p_error(doc,"unsupported value in font dictionary");
}
static unsigned p_upstream_object(PDoc *doc,PValue *value) {
    unsigned id=value?value->object_id:0;
    return id && id<doc->nxref && doc->xref[id].value==value?id:0;
}
/* Reuse a backend font before parsing the same definition into another object
 * model. Compare every native value, reference target and raw stream byte;
 * names only select candidates. Preserve the source font's distinct identity
 * for text placement. Type3 resources can change, so they are never shared. */
typedef struct { PValue *dictionary;Str subtype,name;void *handle;DS_FONT_INFO info;PFont *owner; } PUpstreamBinding;
typedef struct { size_t nodes,bytes; } PUpstreamComparison;
static int p_upstream_equal_bytes(Str a,Str b,PUpstreamComparison *budget) {
    if(a.n>budget->bytes)return 0;budget->bytes-=a.n;return ds_eq(a,b);
}
static int p_upstream_equal(PDoc *doc,PValue *a,PValue *b,unsigned depth,PUpstreamComparison *budget) {
    size_t i;
    if(a==b)return 1;
    if(!a || !b || depth>32 || !budget->nodes)return 0;budget->nodes--;
    if(a->kind==P_REF && b->kind==P_REF && a->ref==b->ref && a->gen==b->gen)return 1;
    a=p_optional_font_object(doc,a,NULL);b=p_optional_font_object(doc,b,NULL);
    if(!a || !b)return 0;if(a==b)return 1;
    if(a->kind!=b->kind || a->has_stream!=b->has_stream)return 0;
    switch(a->kind) {
    case P_NULL:return 1;
    case P_NUM: /* Retain integer/real spelling and the upstream float rounding. */
        return a->str.n && p_upstream_equal_bytes(a->str,b->str,budget);
    case P_NAME:case P_STRING:case P_WORD:return p_upstream_equal_bytes(a->str,b->str,budget);
    case P_ARRAY:case P_DICT:
        if(a->count!=b->count || a->count>65536)return 0;
        if(a->has_stream) {
            if(a->raw.n>1024*1024 || a->encrypted!=b->encrypted ||
               (a->encrypted && (a->crypt_id!=b->crypt_id || a->crypt_gen!=b->crypt_gen)) || !p_upstream_equal_bytes(a->raw,b->raw,budget))return 0;
        }
        for(i=0;i<a->count;i++) {
            if(a->kind==P_ARRAY) { if(!p_upstream_equal(doc,a->items[i],b->items[i],depth+1,budget))return 0; }
            else if(!p_upstream_equal_bytes(a->pairs[i].key,b->pairs[i].key,budget) || !p_upstream_equal(doc,a->pairs[i].value,b->pairs[i].value,depth+1,budget))return 0;
        }
        return 1;
    default:return 0;
    }
}
static int p_upstream_bind(PDoc *doc,PFont *font) {
    DS_FONT_INFO info;Vec syntax={0};unsigned object;size_t i;
    font->upstream_shared=font;
    PValue *subtype=p_get(font->dict,"Subtype"),*name=p_get(font->dict,"BaseFont");
    int reusable=subtype && name && subtype->kind==P_NAME && name->kind==P_NAME && !p_named(subtype,"Type3") && doc->nodes<PDF_MAX_OBJECTS/2;
    if(reusable)for(i=0;i<doc->upstream_bindings.n;i++) {
        PUpstreamBinding *before=(PUpstreamBinding *)doc->upstream_bindings.p+i;PUpstreamComparison budget={131072,4*1024*1024};
        if(ds_eq(subtype->str,before->subtype) && ds_eq(name->str,before->name) && p_upstream_equal(doc,font->dict,before->dictionary,0,&budget)) {
            font->upstream_font=before->handle;font->upstream_shared=before->owner;info=before->info;goto bound;
        }
        if(doc->failed)return 0;
    }
    if(!p_upstream_ready())return p_error(doc,"cannot load copied PDFium font backend");
    if(!doc->upstream_fonts)doc->upstream_fonts=p_upstream_api.open(doc->input.p,doc->input.n);
    if(!doc->upstream_fonts)return p_error(doc,"copied PDFium cannot open PDF font resources");
    object=p_upstream_object(doc,font->dict);
    if(!object && !p_upstream_value(doc,&syntax,font->dict,0))return 0;
    font->upstream_font=p_upstream_api.load(doc->upstream_fonts,object,syntax.p,syntax.n,&info);
    if(!font->upstream_font)return p_error(doc,"copied PDFium cannot load font dictionary");
    if(reusable && doc->upstream_bindings.n<4096) {
        PUpstreamBinding *binding=ds_push_uninit(&doc->arena,&doc->upstream_bindings,sizeof(*binding));
        if(!binding)return p_error(doc,"out of memory caching upstream font identity");
        *binding=(PUpstreamBinding){font->dict,subtype->str,name->str,font->upstream_font,info,font};
    }
bound:
    font->ascent=info.ascent;font->descent=info.descent;font->flags=info.style;font->descriptor_flags=info.flags;
    font->type3=info.type3;font->composite=info.composite;font->vertical_mode=info.vertical;
    font->symbolic=(info.flags&4)!=0 && !(info.flags&32);font->space_width=info.space_width;
    font->fixed_bytes=info.composite?0:1;
    if(!info.composite && !info.type3 && !p_get(font->dict,"ToUnicode")) {
        PValue *descriptor=p_optional_font_object(doc,p_get(font->dict,"FontDescriptor"),NULL);
        /* A standard one-byte encoding does not prove that an anonymous
         * embedded subset retained that encoding's glyph addresses. */
        font->upstream_verify=p_get(descriptor,"FontFile") || p_get(descriptor,"FontFile2") || p_get(descriptor,"FontFile3");
    }
    if(info.composite) {
        PValue *encoding=p_field(doc,font->dict,"Encoding");
        if(p_named(encoding,"Identity-H") || p_named(encoding,"Identity-V"))font->fixed_bytes=2;
    }
    if(info.type3)font->type3_matrix=(FontTransform){info.type3_matrix[0],info.type3_matrix[1],info.type3_matrix[2],info.type3_matrix[3],info.type3_matrix[4],info.type3_matrix[5]};
    return 1;
}
static int p_upstream_resources(PDoc *doc,PFont *font,PValue *resources) {
    unsigned object=p_upstream_object(doc,resources);Vec syntax={0};
    if(resources && !object && !p_upstream_value(doc,&syntax,resources,0))return 0;
    return p_upstream_api.resources(doc->upstream_fonts,font->upstream_font,object,syntax.p,syntax.n)?1:p_error(doc,"copied PDFium cannot bind Type3 resources");
}
/* Resolve explicit Differences once; native stream decoding reuses the same
 * libdeflate state and decoded object cache as page/content parsing. The font
 * backend still supplies Unicode and applies its original metric semantics. */
static Str p_upstream_type3_stream(PDoc *doc,PFont *font,uint32_t code) {
    Str data={0};PValue *stream;
    if(code>=256 || doc->decoded_bytes>PDF_MAX_STREAM/2)return data;
    if(!font->upstream_procedures) {
        PValue *encoding=p_optional_font_object(doc,p_get(font->dict,"Encoding"),NULL);
        PValue *differences=p_optional_font_object(doc,p_get(encoding,"Differences"),NULL);
        PValue *procs=p_optional_font_object(doc,p_get(font->dict,"CharProcs"),NULL);Str names[256]={{0}};uint32_t current=0;size_t i,j;
        font->upstream_procedures=ds_alloc(&doc->arena,256*sizeof(*font->upstream_procedures));
        if(!font->upstream_procedures) { p_error(doc,"out of memory caching Type3 procedures");return data; }
        if(!differences || differences->kind!=P_ARRAY || differences->count>65536 || !procs || procs->kind!=P_DICT)return data;
        for(i=0;i<differences->count;i++) {
            PValue *value=p_optional_font_object(doc,differences->items[i],NULL);if(!value)continue;
            if(value->kind==P_NAME) { if(current<256)names[current]=value->str;current++; }
            else if(value->kind==P_NUM) {
                double number=p_number(value);if(number<-65536 || number>65536 || number!=trunc(number))return data;
                current=(uint32_t)(int32_t)number;
            } else return data;
        }
        for(i=0;i<256;i++)if(names[i].n)for(j=procs->count;j;j--)if(ds_eq(names[i],procs->pairs[j-1].key)) {
            font->upstream_procedures[i]=procs->pairs[j-1].value;break;
        }
    }
    stream=p_optional_font_object(doc,font->upstream_procedures[code],NULL);
    if(stream && stream->has_stream && stream->raw.n<=1024*1024)p_optional_font_object(doc,stream,&data);
    return data;
}
/* Missing Unicode is a property of a font mapping, not of the printed word.
 * Recover the backend-selected embedded glyph from metadata or independently
 * labelled identical outlines. Keep the original glyph and all its metrics. */
static int p_upstream_recover(PDoc *doc,PFont *font,uint32_t code,DS_FONT_CHARACTER *info,PCharacter *result,int missing,int private_use) {
    PFont *native;FontLabel label={0};unsigned kind,source=P_UNICODE_REFERENCE;
    if(!font->type3 && info->glyph<=0)return 1;
    native=p_optional_font(doc,font->dict);if(!native)return !doc->failed;
    if(font->type3) {
        PType3Glyph *glyph;unsigned i;p_type3_resources(doc,native,font->type3_resources);
        glyph=p_type3_info(doc,native,code);if(!glyph)return !doc->failed;
        /* The same decoded drawing supplies tight ink bounds. A producer may
         * declare a huge d1 rectangle for every glyph, defeating grouping and
         * overprint checks. Retain the backend advance and reuse actual ink. */
        if(glyph->decoded && glyph->ink) {
            for(i=0;i<4;i++)if(!(fabs(glyph->box[i])<=1e6))break;
            if(i==4)for(i=0;i<4;i++)info->box[i]=(int)(i<2?floor(glyph->box[i]*1000):ceil(glyph->box[i]*1000));
        }
        label=(FontLabel){glyph->unicode,glyph->text};source=glyph->source;
        goto recovered;
    }
    if(!missing && !private_use && !info->raw_code_fallback && native->simple_names && code<256 && native->simple_names[code].p &&
       p_label_semantic(font_name_label(&doc->arena,native->simple_names[code])))return 1;
    if(!native->metadata_ready && !p_font_metadata(doc,native,native->descriptor))return 0;
    if(private_use) {
        label=p_binding_private(native,(size_t)info->glyph,result->unicode);
        if(p_label_semantic(label)) { source=P_UNICODE_ENCODING;goto recovered; }
    }
    if(!native->program || native->program->external)return 1;
    kind=native->program->face.kind;
    if(kind!=FONT_FACE_TRUETYPE && kind!=FONT_FACE_CFF && kind!=FONT_FACE_SFNT)return 1;
    label=p_program_label(doc,native,(size_t)info->glyph);if(doc->failed)return 0;
    if(!p_label_semantic(label) && private_use) {
        label=p_private_symbol_label(doc,native,(size_t)info->glyph,result->unicode);
        if(doc->failed)return 0;
    }
    if(!p_label_semantic(label) && (info->raw_code_fallback || missing)) {
        PFontGlyph *glyph=p_program_glyph(doc,native->program,(size_t)info->glyph,NULL);
        if(doc->failed)return 0;
        if(glyph && glyph->has_signature) {
            uint32_t cp=font_geometry_identify(&glyph->signature);
            if(cp) { label=(FontLabel){cp,{0}};source=P_UNICODE_SHAPE; }
        }
    }
recovered:
    if(!p_label_semantic(label))return 1;
    if(label.scalar&0x80000000u) {
        unsigned char bytes[6];size_t i,n=0;
        for(i=0;i<3;i++) { unsigned c=(label.scalar>>(16-8*i))&255;if(c) { bytes[n++]=0;bytes[n++]=(unsigned char)c; } }
        label.text=ds_copy(&doc->arena,(Str){(const char *)bytes,n});label.scalar=0;
        if(!label.text.p)return p_error(doc,"out of memory recovering font ligature");
    }
    if(!info->raw_code_fallback && result->unicode==label.scalar && ds_eq(result->text,label.text))return 1;
    result->unicode=label.scalar;result->text=label.text;result->source=source;
    return 1;
}
static int p_upstream_character(PDoc *doc,PFont *font,uint32_t code,PCharacter *result) {
    uint16_t local[256],*units=local;DS_FONT_CHARACTER info;size_t n,i;PCharacter *cached=NULL;uint32_t scalar=0;int blank=0,missing,private_use;
    if(code<65536) {
        PCharacter **page=p_upstream_cache(font)->characters+(code>>8);if(!*page) { *page=ds_alloc(&doc->arena,256*sizeof(**page));if(!*page)return p_error(doc,"out of memory caching upstream characters"); }
        cached=*page+(code&255);if(cached->ready) { *result=*cached;return 1; }
    }
    Str procedure={0};if(font->type3 && p_upstream_api.character_stream)procedure=p_upstream_type3_stream(doc,font,code);
    if(doc->failed)return 0;
    n=procedure.p?p_upstream_api.character_stream(font->upstream_font,code,local,256,&info,procedure.p,procedure.n):p_upstream_api.character(font->upstream_font,code,local,256,&info);
    if(n>PDF_MAX_STREAM/2)return p_error(doc,"upstream Unicode sequence size limit");
    if(n>256) {
        size_t actual;units=ds_alloc_uninit(&doc->arena,n*sizeof(*units));if(!units)return p_error(doc,"out of memory adapting Unicode sequence");
        actual=procedure.p?p_upstream_api.character_stream(font->upstream_font,code,units,n,&info,procedure.p,procedure.n):p_upstream_api.character(font->upstream_font,code,units,n,&info);
        if(actual!=n)return p_error(doc,"unstable upstream font decoding");
    }
    memset(result,0,sizeof(*result));result->width=info.width;result->cid=info.cid;
    if(n==1)scalar=units[0];
    else if(n==2 && units[0]>=0xd800 && units[0]<=0xdbff && units[1]>=0xdc00 && units[1]<=0xdfff)scalar=0x10000+((units[0]-0xd800)<<10)+units[1]-0xdc00;
    else if(n) {
        char *text=ds_alloc_uninit(&doc->arena,n*2);if(!text)return p_error(doc,"out of memory retaining upstream Unicode");
        for(i=0;i<n;i++) { text[2*i]=(char)(units[i]>>8);text[2*i+1]=(char)units[i]; }result->text=(Str){text,n*2};
    }
    /* Missing mappings, replacement-only sequences and C1 control scalars
     * are not authoritative text. Mixed sequences retain their supplied
     * characters rather than replacing a whole sequence to repair one unit. */
    missing=!n || (scalar>=0x80 && scalar<=0x9f);
    if(n) { for(i=0;i<n && units[i]==0xfffd;i++);if(i==n)missing=1; }
    /* An unmapped blank glyph can use a control code in a subset font. Its
     * positive advance still separates words. Preserve that separation before
     * filtering controls, without guessing the identity of painted glyphs. */
    if((info.raw_code_fallback || missing || font_unicode_private(scalar)) && (info.glyph>=0 || font->type3) && info.width>0 &&
       info.box[0]==0 && info.box[1]==0 && info.box[2]==0 && info.box[3]==0) { scalar=32;result->text=(Str){0};blank=1; }
    private_use=font_unicode_private(scalar);
    result->unicode=scalar;result->source=info.raw_code_fallback || missing?P_UNICODE_UNRESOLVED:private_use?P_UNICODE_PRIVATE:P_UNICODE_DECLARED;
    /* Private-use values need the font's own encoding. Replace them only with
     * verified encodings or labelled outlines; shape guesses remain limited to missing
     * mappings above. Preserve a private symbol when no such evidence exists. */
    if((info.raw_code_fallback || font->upstream_verify || missing || private_use) &&
       !blank && !p_upstream_recover(doc,font,code,&info,result,missing,private_use))return 0;
    result->ready=1u|(p_space(result->unicode)?4u:0u);result->upstream=info;
    if(!p_character_normalize(doc,result))return 0;
    if(!result->text.p)result->ink_utf8_bytes=(unsigned)pdf_utf8((unsigned char *)&result->ink_utf8,result->unicode);
    if(cached)*cached=*result;return 1;
}

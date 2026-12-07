/* PDFium expands the seven Latin presentation ligatures during extraction.
 * Apply that rule to supplied Unicode sequences as well as single scalars,
 * once per cached character. This does not infer missing font mappings. */
static const char *p_text_ligature(uint32_t cp) {
    static const char *const values[]={"ff","fi","fl","ffi","ffl","st","st"};
    return cp>=0xfb00 && cp<=0xfb06?values[cp-0xfb00]:NULL;
}
static int p_character_normalize(PDoc *doc,PCharacter *character) {
    const char *word;size_t i,n=character->text.n,out=0;char *text;
    if(character->text.p) {
        for(i=0;i+1<character->text.n;i+=2) {
            word=p_text_ligature(font_u16((const unsigned char *)character->text.p+i));
            if(word)n+=2*(strlen(word)-1);
        }
        if(n==character->text.n)return 1;
    } else {
        word=p_text_ligature(character->unicode);if(!word)return 1;n=2*strlen(word);
    }
    if(n>PDF_MAX_STREAM)return p_error(doc,"PDF Unicode expansion size limit");
    text=ds_alloc_uninit(&doc->arena,n);if(!text)return p_error(doc,"out of memory normalizing PDF Unicode");
    if(character->text.p) {
        for(i=0;i+1<character->text.n;i+=2) {
            word=p_text_ligature(font_u16((const unsigned char *)character->text.p+i));
            if(word)while(*word) { text[out++]=0;text[out++]=*word++; }
            else { text[out++]=character->text.p[i];text[out++]=character->text.p[i+1]; }
        }
        if(i<character->text.n)text[out++]=character->text.p[i];
    } else {
        word=p_text_ligature(character->unicode);
        while(*word) { text[out++]=0;text[out++]=*word++; }
    }
    character->text=(Str){text,out};character->unicode=0;return 1;
}

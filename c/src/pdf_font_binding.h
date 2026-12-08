/* PDF character-to-glyph binding, written against PDFium SimpleFont,
 * TrueTypeFont and Type1Font and FreeType's charmap/name interfaces. This is
 * distinct from interpreting an outline and from choosing a Unicode label.
 * Each PDF dictionary owns its encoding; shared font programs stay immutable. */
static Str p_binding_name(PFont *font,int encoding,unsigned code) {
    const char *name;size_t metric;
    if(font->simple_names && font->simple_names[code].p)return font->simple_names[code];
    if(encoding<0)return (Str){0};metric=p_encoding_glyphs[encoding][code];
    if(!metric)return (Str){0};name=p_metrics[metric].name;return (Str){name,strlen(name)};
}
static FontLabel p_binding_declared(PFont *font,unsigned code) {
    PMapping *mapping=p_mapping(&font->cmap.unicode,code,1);FontLabel label={0};size_t at=0;
    if(!mapping || !mapping->text.n)return label;
    label.scalar=p_utf16(mapping->text,&at);
    if(at!=mapping->text.n) { label.scalar=0;label.text=mapping->text; }return label;
}
/* Microsoft symbol charmaps use U+F000 + the legacy character position.
 * A ToUnicode entry can retain that font-specific value after subsetting
 * removed the original charmap. Interpret it with the embedded face's named
 * encoding. An available symbol charmap must agree with the selected glyph. */
static FontLabel p_binding_private(PFont *font,size_t gid,uint32_t scalar) {
    FontFace *face;int family,base;unsigned code;uint32_t unicode=0;
    if(!font->program || scalar<0xf000 || scalar>0xf0ff)return (FontLabel){0};
    face=&font->program->face;code=scalar&255;
    if(face->symbol.data && font_face_symbol_gid(face,code)!=gid)return (FontLabel){0};
    family=font_legacy_symbol_family(face->name);
    if(family>=0)unicode=font_legacy_symbol_encodings[family][code];
    else {
        base=p_basefont_index(face->name,0);
        if(base==12 || base==13)unicode=p_metrics[p_encoding_glyphs[base==12?3:4][code]].unicode;
    }
    return (FontLabel){unicode,{0}};
}
static uint32_t p_binding_mac_code(uint32_t cp) {
    unsigned i;for(i=0;i<256;i++)if(p_metrics[p_encoding_glyphs[1][i]].unicode==cp)return i;return 0;
}
static uint32_t p_binding_char_index(FontFace *face,FontCmap map,uint32_t code,int synthetic) {
    return synthetic?font_face_unicode_gid(face,code):font_cmap_glyph(map,code);
}
static int p_bind_simple(PDoc *doc,PFont *font) {
    FontFace *face=NULL;FontCmap unicode_map={0},first_map={0},selected={0};unsigned code;
    int encoding=font->encoding_index,embedded,truetype,has_glyph=0,mode=0,selected_kind=0,synthetic=0;
    if(font->binding_ready)return !doc->failed;font->binding_ready=1;
    font->binding=ds_alloc(&doc->arena,256*sizeof(*font->binding));
    if(!font->binding)return p_error(doc,"out of memory binding PDF font characters");
    if(!font->metadata_ready && !p_font_metadata(doc,font,font->descriptor))return 0;
    if(font->program)face=&font->program->face;
    embedded=p_get(font->descriptor,"FontFile") || p_get(font->descriptor,"FontFile2") || p_get(font->descriptor,"FontFile3");
    truetype=face && (face->kind==FONT_FACE_TRUETYPE || face->kind==FONT_FACE_SFNT);
    if(truetype) {
        first_map=font_cmap_select((const unsigned char *)face->data.p,face->data.n,4);
        unicode_map=font_cmap_select((const unsigned char *)face->data.p,face->data.n,3);
        if(!unicode_map.data && !face->symbol.data)unicode_map=font_cmap_select((const unsigned char *)face->data.p,face->data.n,12);
        /* CPDF_Font::UseTTCharmapUnicode uses the first Unicode record here;
         * FreeType's default Unicode selection separately prefers UCS-4.
         * Even unnamed characters must query the map selected for this PDF
         * binding, rather than whichever map happens to be first in the file. */
        if(unicode_map.data || face->synthetic_unicode) { selected=unicode_map;selected_kind=1;synthetic=face->synthetic_unicode; }
        else if((font->descriptor_flags&32) && face->mac.data) { selected=face->mac;selected_kind=2; }
        else if(face->symbol.data) { selected=face->symbol;selected_kind=3; }
        else if(face->mac.data) { selected=face->mac;selected_kind=2; }
        else selected=first_map;
        /* DetermineEncoding adapts WinAnsi/MacRoman to the actual platform
         * charmaps for an embedded symbolic TrueType font. */
        if(embedded && font->symbolic && (encoding==0 || encoding==1) && first_map.data) {
            int win=font_cmap_select((const unsigned char *)face->data.p,face->data.n,10).data!=NULL;
            int mac=font_cmap_select((const unsigned char *)face->data.p,face->data.n,11).data!=NULL;
            if(encoding==0 && !win)encoding=mac?1:-1;
            else if(encoding==1 && !mac)encoding=win?0:-1;
        }
        mode=!font->truetype_pdf?3:(((encoding==0 || encoding==1) && !font->simple_names) || (font->descriptor_flags&32))?1:2;
    }
    for(code=0;code<256;code++) {
        PSimpleCharacter *bound=font->binding+code;Str name=p_binding_name(font,encoding,code);
        if(name.p)bound->label=font_name_label(&doc->arena,name);
        if(!face)continue;
        if(truetype && mode==1) {
            if(face->names && !first_map.data && !face->synthetic_unicode) {
                if(code>=font->first_char)bound->gid=3+code-font->first_char;
            } else if(!name.p)bound->gid=embedded?p_binding_char_index(face,selected,code,synthetic):0;
            else {
                if(selected_kind==1)bound->gid=p_binding_char_index(face,selected,bound->label.scalar,synthetic);
                else if(selected_kind==2) {
                    uint32_t mac=p_binding_mac_code(bound->label.scalar);
                    bound->gid=mac?font_cmap_glyph(face->mac,mac):(uint32_t)font_face_named_gid(face,name);
                } else if(selected_kind==3)bound->gid=font_face_symbol_gid(face,code);
                if(!bound->gid && ds_is(name,".notdef"))bound->gid=p_binding_char_index(face,selected,32,synthetic);
                if(!bound->gid)bound->gid=(uint32_t)font_face_named_gid(face,name);
                if(!bound->gid) {
                    FontLabel declared=p_binding_declared(font,code);
                    bound->gid=p_binding_char_index(face,selected,declared.scalar,synthetic);
                }
            }
        } else if(truetype && mode==2) {
            bound->gid=font_face_symbol_gid(face,code);if(bound->gid)has_glyph=1;
            /* For a built-in encoding, MacRoman supplies Unicode labels even
             * when glyph selection uses the Windows symbol cmap. */
            if(encoding<0 && face->mac.data)bound->label.scalar=p_metrics[p_encoding_glyphs[1][code]].unicode;
        } else if(truetype) {
            /* Type1Font can use an installed TrueType substitute. Its name
             * binding stays Type1; dispatch follows the PDF font subtype. */
            if(!embedded && face->symbol.data) {
                bound->gid=font_face_symbol_gid(face,code);if(bound->gid)has_glyph=1;
            } else {
                bound->gid=(uint32_t)font_face_named_gid(face,name);
                if(!bound->gid)bound->gid=font_face_unicode_gid(face,bound->label.scalar);
            }
        } else {
            if(name.p)bound->gid=(uint32_t)font_face_named_gid(face,name);
            else bound->gid=face->encoding[code];
            if(!bound->gid && name.p && !font->symbolic && !ds_is(name,".notdef") && !ds_is(name,"space"))
                bound->gid=font_face_unicode_gid(face,bound->label.scalar);
            if(!bound->gid && !name.p && !font->symbolic)bound->gid=font_face_unicode_gid(face,code);
            if(!name.p && bound->gid<face->count)bound->label=font_face_label(face,bound->gid);
        }
    }
    if(truetype && mode==2 && !has_glyph) {
        if(face->mac.data)for(code=0;code<256;code++) {
            PSimpleCharacter *bound=font->binding+code;
            bound->gid=font_cmap_glyph(face->mac,code);
            bound->label=(FontLabel){p_metrics[p_encoding_glyphs[1][code]].unicode,{0}};
            if(bound->gid)has_glyph=1;
        }
        if(!has_glyph && !(face->mac.data && embedded))for(code=0;code<256;code++) {
            PSimpleCharacter *bound=font->binding+code;
            if(face->cmap.data || face->synthetic_unicode) {
                if(embedded)bound->label=(FontLabel){code,{0}};
                else {
                    Str name=p_binding_name(font,encoding,code);
                    bound->label=name.p?font_name_label(&doc->arena,name):(FontLabel){0};
                }
                bound->gid=font_face_unicode_gid(face,bound->label.scalar);
            }
            if(bound->gid)has_glyph=1;
        }
        /* TrueTypeFont's final identity fallback applies to the whole face,
         * after charmap selection fails, not to each missing character. */
        if(!has_glyph && !(face->mac.data && embedded))for(code=0;code<256;code++)font->binding[code].gid=code;
    }
    if(truetype && mode==3 && !embedded && face->symbol.data && !has_glyph)for(code=0;code<256;code++)
        font->binding[code].gid=font_face_unicode_gid(face,font->binding[code].label.scalar);
    for(code=0;code<256;code++) {
        PSimpleCharacter *bound=font->binding+code;
        if(face && bound->gid>=face->count)bound->gid=0;
        if((font->descriptor_flags&0x10000) && !embedded &&
           ((code>='a' && code<='z') || (code>=0xe0 && code<=0xf6) || (code>=0xf8 && code<=0xfd)))
            bound->gid=font->binding[code-32].gid;
        if(face && !font->supplied_widths && bound->gid) {
            double advance=0;if(!font_face_advance(face,bound->gid,&advance))continue;
            if(isfinite(advance))font->simple_widths[code]=1000*advance;
        }
        if(bound->label.scalar==32 && font->simple_widths[code]>0)font->space_width=font->simple_widths[code];
    }
    return !doc->failed;
}

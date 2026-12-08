/* PDF font binding and per-document glyph knowledge. A source label is either
 * font metadata or a valid ToUnicode entry with a resolved glyph ID. Exact
 * copies of that path in other subsets may reuse it. Guesses are never indexed
 * as sources, nor written into a face's immutable Unicode metadata. */
#if defined(_MSC_VER)
#define FONT_NOINLINE __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
#define FONT_NOINLINE __attribute__((noinline))
#else
#define FONT_NOINLINE
#endif
enum { P_GLYPH_DOCUMENT=2,P_GLYPH_VERIFIED_PROGRAM=6,P_GLYPH_NO_MAPPING=7 };
typedef struct {
    FontLabel recovered;FontGeometrySignature signature;
    uint64_t key[2],translated[2],controls[2];double advance;unsigned status,has_key,has_signature,source,has_controls,detail;
} PFontGlyph;
typedef struct PFontLabelSource PFontLabelSource;
struct PFontLabelSource { FontLabel label;PFontProgram *program;double advance;PFontLabelSource *next;unsigned ambiguous; };

static PFont *p_font(PDoc *,PValue *);
#ifdef DS_UPSTREAM_FONTS
static PFont *p_font_recovery(PDoc *,PValue *);
#endif
static int p_font_metadata(PDoc *,PFont *,PValue *);
static int p_discover_fonts(PDoc *);
static PFontProgram *p_named_system_font(PDoc *,Str);
static int p_reference_cached_glyph(PFontProgram *,size_t,PFontGlyph *);
static void p_reference_save_glyph(PFontProgram *,size_t,const PFontGlyph *);
static int p_reference_controls(PFontProgram *,size_t,uint64_t [2],double *);

static Str p_font_program_name(Str name) {
    size_t i;
    /* Producers append an encoding name to a CID font's PostScript name.
     * Recognize registered CMap suffixes instead of baking issuer font names
     * or platform filename aliases into font selection. */
    for(i=0;i<name.n;i++)if(name.p[i]=='-') {
        Str suffix={name.p+i+1,name.n-i-1};
        if(ds_is(suffix,"Identity-H") || ds_is(suffix,"Identity-V") || p_predefined_find(suffix)) { name.n=i;break; }
    }
    return name;
}
static Str p_font_family(PDoc *doc,Str name) {
    char *bytes;size_t i,n=0,first=0;
    name=p_font_program_name(name);
    if(name.n>7 && name.p[6]=='+') { for(i=0;i<6;i++)if(name.p[i]<'A' || name.p[i]>'Z')break;if(i==6)first=7; }
    if(name.n>=11 && (!memcmp(name.p+name.n-11,"-Identity-H",11) || !memcmp(name.p+name.n-11,"-Identity-V",11)))name.n-=11;
    bytes=ds_alloc_uninit(&doc->arena,name.n-first+1);if(!bytes)return (Str){0};
    for(i=first;i<name.n;i++) { unsigned c=(unsigned char)name.p[i];if((c>='0'&&c<='9') || (c>='A'&&c<='Z') || (c>='a'&&c<='z') || c>=128)bytes[n++]=(char)(c>='A'&&c<='Z'?c+32:c); }
    return (Str){bytes,n};
}
static int p_label_semantic(FontLabel label) {
    return font_label_textual(label);
}
static PFontGlyph *p_program_glyph_read(PDoc *doc,PFontProgram *program,size_t gid,FontShapePath *path,int detail) {
    unsigned char bytes[4]={(unsigned char)(gid>>24),(unsigned char)(gid>>16),(unsigned char)(gid>>8),(unsigned char)gid};
    Str key={(const char *)bytes,4};PFontGlyph *glyph=ds_map_get(&program->glyphs,key);FontGeometry geometry={0};FontShapePath local;
    int identity_ready=glyph!=NULL,requested_path=path!=NULL;
    if(gid>=program->face.count || !gid)return NULL;
    if(glyph && !path && (!detail || glyph->detail))return glyph;
    if(!glyph) {
        glyph=ds_alloc(&doc->arena,sizeof(*glyph));key=ds_copy(&doc->arena,key);
        if(!glyph || !key.p || !ds_map_put(&doc->arena,&program->glyphs,key,glyph)) { p_error(doc,"out of memory caching font glyph");return NULL; }
    }
    if(!path && p_reference_cached_glyph(program,gid,glyph)) { identity_ready=1;if(!detail || glyph->detail)return glyph; }
    if(!path && !identity_ready)path=&local;
    if(path)font_shape_path_init(path);geometry.path=path;geometry.path_only=!detail;
    if(!identity_ready || requested_path)glyph->has_key=0;
    glyph->has_signature=0;
    glyph->status=(unsigned)font_face_outline(&program->face,gid,&geometry,&glyph->advance);
    if(glyph->status==2) {
        if(program->face.kind==FONT_FACE_TRUETYPE && !glyph->has_controls) {
            if(program->reference_cache) { double advance;glyph->has_controls=p_reference_controls(program,gid,glyph->controls,&advance); }
            else glyph->has_controls=font_outline_control_identity(&program->face.outlines,gid,glyph->controls,glyph->controls+1,1048576)==1;
        }
        if(!identity_ready || requested_path)glyph->has_key=font_path_identity(path,glyph->key,glyph->translated);
        if(detail)glyph->has_signature=font_geometry_finish(&geometry,&glyph->signature);
    }
    glyph->detail=(unsigned)detail;
    p_reference_save_glyph(program,gid,glyph);
    return glyph;
}
static PFontGlyph *p_program_glyph(PDoc *doc,PFontProgram *program,size_t gid,FontShapePath *path) {
    return p_program_glyph_read(doc,program,gid,path,1);
}
/* Matching paths and advances needs neither analytic moments nor extrema.
 * Compute the richer signature only if a caller actually recognizes a shape. */
static PFontGlyph *p_program_identity(PDoc *doc,PFontProgram *program,size_t gid) {
    return p_program_glyph_read(doc,program,gid,NULL,0);
}
static int p_program_same_glyph(PFontProgram *target,const PFontGlyph *a,const PFontGlyph *b) {
    (void)target;
    if(!a || !b || a->status!=b->status)return 0;if(a->status==1)return 1;
    return (a->has_controls && b->has_controls && !memcmp(a->controls,b->controls,sizeof(a->controls))) ||
           (a->has_key && b->has_key && !memcmp(a->key,b->key,sizeof(a->key)));
}
static int p_font_metadata(PDoc *doc,PFont *font,PValue *descriptor) {
    PValue *file=p_get(descriptor,"FontFile2");Str data,key;PFontProgram *program;Map *cache=&doc->font_programs;unsigned char face_key[4];
    font->metadata_ready=1;if(!file)file=p_get(descriptor,"FontFile3");if(!file)file=p_get(descriptor,"FontFile");
    if(!file) {
        PValue *name=p_field(doc,descriptor,"FontName");if(!name)name=p_field(doc,font->dict,"BaseFont");
        program=!font->type3 && name?p_named_system_font(doc,name->str):NULL;
        if(doc->arena.error[0])return p_error(doc,"out of memory loading substitute font");
        if(program)goto bind_program;
        if(font->type3 || font->composite)return !doc->failed;
        /* The standard 14 programs provide names and metrics for substitution
         * without a platform font renderer. Their GIDs never label a missing
         * embedded CID font: arbitrary subset GIDs carry no such semantics. */
        {
            int substitute=font->substitute;
            if(substitute<0)substitute=(font->descriptor_flags&1?0:font->descriptor_flags&2?8:4)+!!(font->flags&BOLD)+2*!!(font->flags&ITALIC);
            data=font_base14_programs[substitute];key=(Str){p_basefonts[substitute],strlen(p_basefonts[substitute])};program=ds_map_get(cache,key);
        }
        if(program)goto bind_program;
        goto open_program;
    }
    if(!p_optional_font_object(doc,file,&data))return !doc->failed;
    key=data;program=ds_map_get(cache,key);
    if(data.n>=16 && !memcmp(data.p,"ttcf",4)) {
        PValue *name=p_field(doc,descriptor,"FontName");unsigned index;PFontProgram *collection=program;
        if(!name)name=p_field(doc,font->dict,"BaseFont");index=font_collection_index(&doc->arena,data,name?name->str:(Str){0});
        if(!collection) { collection=ds_alloc(&doc->arena,sizeof(*collection));if(!collection || !ds_map_put(&doc->arena,cache,key,collection))return p_error(doc,"out of memory loading font collection"); }
        cache=&collection->collection_faces;face_key[0]=(unsigned char)(index>>24);face_key[1]=(unsigned char)(index>>16);face_key[2]=(unsigned char)(index>>8);face_key[3]=(unsigned char)index;
        key=(Str){(const char *)face_key,4};program=ds_map_get(cache,key);
        if(!program) { key=ds_copy(&doc->arena,key);data=font_collection_face(&doc->arena,data,index);if(!key.p)return p_error(doc,"out of memory selecting collection face"); }
    }
open_program:
    if(!program) {
        program=ds_alloc(&doc->arena,sizeof(*program));if(!program)return p_error(doc,"out of memory reading embedded font");
        if(!font_face_open(&doc->arena,data,&program->face)) {
            if(doc->arena.error[0])return p_error(doc,"out of memory reading embedded font");program->face.kind=0;
        }
        if(program->face.kind) {
            PValue *name;Str family=program->face.base_name.n?program->face.base_name:program->face.name;
            if(!family.n) { name=p_field(doc,descriptor,"FontName");if(!name)name=p_field(doc,font->dict,"BaseFont");if(name)family=name->str; }
            program->family=p_font_family(doc,family);
            if(!program->family.p)return p_error(doc,"out of memory initializing font face");
            program->external=file==NULL;
        }
        if(!ds_map_put(&doc->arena,cache,key,program))return p_error(doc,"out of memory caching embedded font");
    }
bind_program:
    if(!program->face.kind)return 1;font->program=program;
    if(!p_get(descriptor,"Ascent") || !p_get(descriptor,"Descent") ||
       (!p_num(p_get(descriptor,"Ascent"),0) && !p_num(p_get(descriptor,"Descent"),0))) {
        if(program->face.units) {
            if(!p_get(descriptor,"Ascent") || !p_num(p_get(descriptor,"Ascent"),0))font->ascent=program->face.ascent;
            if(!p_get(descriptor,"Descent") || !p_num(p_get(descriptor,"Descent"),0))font->descent=program->face.descent;
        }
    }
    if(font->substitute<0)font->substitute=p_basefont_index(program->face.name,font->flags);
    if(font->substitute<0 && program->face.base_name.n)font->substitute=p_basefont_index(program->face.base_name,font->flags);
    if(!font->symbol_family)font->symbol_family=p_symbol_font_family(program->face.name);
    if(program->face.cid_to_gid && (!font->cid_to_gid || program->face.kind==FONT_FACE_CFF)) { font->cid_to_gid=program->face.cid_to_gid;font->cid_count=program->face.cid_count; }
    return 1;
}
static Str p_simple_name(PFont *font,uint32_t code) {
    const char *name;size_t metric;if(code>=256)return (Str){0};
    if(font->simple_names && font->simple_names[code].p)return font->simple_names[code];
    if(font->encoding_index<0)return (Str){0};metric=p_encoding_glyphs[font->encoding_index][code];
    if(!metric)return (Str){0};name=p_metrics[metric].name;return (Str){name,strlen(name)};
}
#include "pdf_font_binding.h"
static size_t p_font_gid(PDoc *doc,PFont *font,uint32_t code,uint32_t cid,uint32_t unicode) {
    FontFace *face;uint32_t gid=0;
    if(!font->composite) {
        if(code>=256 || font->type3 || !p_bind_simple(doc,font))return 0;
        return font->binding[code].gid;
    }
    if(!font->metadata_ready && !p_font_metadata(doc,font,font->descriptor))return 0;
    if(!font->program)return 0;face=&font->program->face;
    if(font->cid_to_gid)return cid<font->cid_count?font->cid_to_gid[cid]:0;
    /* CID-keyed CFF programs and Identity fonts address the CID/GID domain.
     * A named legacy CMap on embedded TrueType selects that face's charmap;
     * treating every CID as a GID bypasses the font's encoding. */
    if(face->kind==FONT_FACE_CFF || face->kind==FONT_FACE_CID_TYPE1 || font->cid_is_gid || font->encoding.identity ||
       (!font->encoding.predefined && !font->encoding.text_encoding))return cid<face->count?cid:0;
    if(!unicode) {
        Str text={0};unsigned bytes=font->fixed_bytes?font->fixed_bytes:code<256?1:code<65536?2:4;
        unicode=p_encoding_unicode(font->encoding.text_encoding,code,bytes);
        if(!unicode)unicode=p_collection_unicode(font->collection,cid,&text);
    }
    {
        static const unsigned kinds[]={0,7,6,5,9,9,5};FontCmap map={0};
        unsigned kind=font->collection<sizeof(kinds)/sizeof(*kinds)?kinds[font->collection]:0;
        if(!font->encoding.text_encoding && kind)map=font_cmap_select((const unsigned char *)face->data.p,face->data.n,(int)kind);
        if(map.data)gid=font_cmap_glyph(map,code);
        else if(face->cmap.data || face->synthetic_unicode)gid=font_face_unicode_gid(face,unicode);
        else {
        if(!map.data)map=font_cmap_select((const unsigned char *)face->data.p,face->data.n,4);
        if(map.data)gid=font_cmap_glyph(map,code);
        }
    }
    return gid<face->count?gid:0;
}
static int p_index_label(PDoc *doc,PFontProgram *program,size_t gid,FontLabel label) {
    PFontGlyph *glyph;PFontLabelSource *source,*head;Str key;unsigned char bytes[17];unsigned variant;
    if(!p_label_semantic(label) || (label.scalar && p_space(label.scalar)))return 1;
    /* Whitespace from a damaged ToUnicode map must never label a painted
     * outline in another subset. Empty glyphs have no path identity anyway. */
    if(label.text.p) { size_t at=0;int ink=0;while(at<label.text.n)if(!p_space(p_utf16(label.text,&at)))ink=1;if(!ink)return 1; }
    glyph=p_program_identity(doc,program,gid);
    if(!glyph || !glyph->has_key)return !doc->failed;
    for(variant=0;variant<3;variant++) {
        if(variant==2 && !glyph->has_controls)continue;
        bytes[0]=(unsigned char)variant;memcpy(bytes+1,variant==2?glyph->controls:variant?glyph->translated:glyph->key,16);key=(Str){(const char *)bytes,sizeof(bytes)};head=ds_map_get(&doc->font_glyph_labels,key);
        /* OCR fonts can map thousands of aliases to identical placeholders.
         * The key already identifies the outline; ranking uses only family
         * and advance. One conflict flag per program/advance carries all of
         * that evidence, including duplicate outlines at different glyph IDs. */
        for(source=head;source;source=source->next)if(source->program==program && source->advance==glyph->advance) {
            if(!font_label_equal(source->label,label))source->ambiguous=1;break;
        }
        if(source)continue;source=ds_alloc_uninit(&doc->arena,sizeof(*source));key=ds_copy(&doc->arena,key);
        if(!source || !key.p || !ds_map_put(&doc->arena,&doc->font_glyph_labels,key,source))return p_error(doc,"out of memory indexing font labels");
        *source=(PFontLabelSource){label,program,glyph->advance,head,0};
    }
    return 1;
}
static int p_index_program(PDoc *doc,PFontProgram *program) {
    size_t gid;if(program->indexed)return 1;program->indexed=1;
    /* Platform substitutes are references, not embedded document evidence.
     * Indexing every glyph of those full fonts both repeats substitution work
     * and promotes outlines the PDF never supplied into document sources. */
    if(program->external)return 1;
    for(gid=1;gid<program->face.count;gid++)if(!p_index_label(doc,program,gid,font_face_label(&program->face,gid)))return 0;
    return 1;
}
static PFont *p_optional_font(PDoc *doc,PValue *dict) {
    doc2struct_error local={{0}},*saved=doc->error;PFont *font;
    if(doc->failed)return NULL;doc->error=&local;
#ifdef DS_UPSTREAM_FONTS
    font=p_font_recovery(doc,dict);
#else
    font=p_font(doc,dict);
#endif
    doc->error=saved;
    if(doc->failed && !doc->arena.error[0] && !strstr(local.message,"out of memory")) { doc->failed=0;return NULL; }
    if(doc->failed && saved)snprintf(saved->message,sizeof(saved->message),"%s",local.message);return font;
}
static int p_index_family(PDoc *doc,PFontProgram *target,int global) {
    Str family=global?(Str){"*",1}:target->family;size_t i;
    if(ds_map_get(&doc->font_indexed_families,family))return 1;
    if(!ds_map_put(&doc->arena,&doc->font_indexed_families,family,target))return p_error(doc,"out of memory indexing font family");
    if(!p_index_program(doc,target) || !p_discover_fonts(doc))return 0;
    doc->font_indexing=1;
    for(i=0;i<doc->font_sources.n;i++) {
        PValue *dict=((PValue **)doc->font_sources.p)[i],*name;Str canonical;PFont *font;size_t j;
        dict=p_optional_font_object(doc,dict,NULL);if(!dict || dict->kind!=P_DICT)continue;
        name=p_field(doc,dict,"BaseFont");if(!global && name) {
            canonical=p_font_family(doc,name->str);if(!canonical.p)return p_error(doc,"out of memory reading font family");if(!ds_eq(canonical,family))continue;
        } else if(!global)continue;
        font=p_optional_font(doc,dict);if(!font) { if(doc->failed)return 0;continue; }
        if(!p_get(font->descriptor,"FontFile") && !p_get(font->descriptor,"FontFile2") && !p_get(font->descriptor,"FontFile3"))continue;
        if(!font->metadata_ready && !p_font_metadata(doc,font,font->descriptor))return 0;
        if(!font->program || (!global && !ds_eq(font->program->family,family)))continue;
        if(!p_index_program(doc,font->program))return 0;
        if(font->labels_indexed)continue;font->labels_indexed=1;
        if(!font->composite && !font->type3 && font->encoding_explicit) {
            if(!p_bind_simple(doc,font))return 0;
            for(j=0;j<256;j++) {
                PSimpleCharacter *bound=font->binding+j;
                if(!p_index_label(doc,font->program,bound->gid,bound->label))return 0;
            }
        }
        for(j=0;j<font->cmap.unicode.cap;j++) {
            Entry *entry=font->cmap.unicode.entries+j;PMapping *mapping=entry->value;FontLabel label={0};uint32_t code,cid;size_t at=0,gid;
            if(!mapping || entry->key.n!=5)continue;
            label.scalar=p_utf16(mapping->text,&at);if(at!=mapping->text.n) { label.scalar=0;label.text=mapping->text; }
            if(!p_label_semantic(label))continue;code=p_be((Str){entry->key.p+1,4});
            {
                unsigned bytes=p_font_code_bytes(font,code);
                cid=p_cmap_cid(&font->encoding,code,bytes);
            }
            gid=p_font_gid(doc,font,code,cid,label.scalar);
            /* Index explicit aliases as well as the face's cmap. Conflicting
             * source labels make a copied outline ambiguous; selecting a
             * favourite would silently teach the wrong character to a subset. */
            if(!p_index_label(doc,font->program,gid,label))return 0;
        }
    }
    doc->font_indexing=0;return !doc->failed;
}
static FontLabel p_document_label_at(PDoc *doc,PFontProgram *target,PFontGlyph *glyph,int translate) {
    PFontLabelSource *source,*head;FontLabel best={0};unsigned best_rank=0;int ambiguous=0;Str key;unsigned char bytes[17];
    if(!glyph->has_key || (translate==2 && !glyph->has_controls))return best;bytes[0]=(unsigned char)translate;memcpy(bytes+1,translate==2?glyph->controls:translate?glyph->translated:glyph->key,16);key=(Str){(const char *)bytes,sizeof(bytes)};head=ds_map_get(&doc->font_glyph_labels,key);
    for(source=head;source;source=source->next) {
        unsigned rank=(ds_eq(target->family,source->program->family)?2:0)+(fabs(glyph->advance-source->advance)<.00001?1:0);
        /* Alternate vertical positions are common in OpenType glyphs. Transfer
         * a label only within one family at the same advance, with no conflict. */
        if(translate==1 && rank!=3)continue;
        if(!best.scalar && !best.text.p) { best=source->label;best_rank=rank;ambiguous=source->ambiguous; }
        else if(rank>best_rank) { best=source->label;best_rank=rank;ambiguous=source->ambiguous; }
        else if(rank==best_rank && (source->ambiguous || !font_label_equal(best,source->label)))ambiguous=1;
    }
    return ambiguous?(FontLabel){0}:best;
}
static FontLabel p_document_label(PDoc *doc,PFontProgram *target,PFontGlyph *glyph) {
    FontLabel label=p_document_label_at(doc,target,glyph,0);
    if(!label.scalar && !label.text.p)label=p_document_label_at(doc,target,glyph,2);
    return label.scalar || label.text.p?label:p_document_label_at(doc,target,glyph,1);
}
#include "pdf_font_system.h"
static FontLabel p_program_label(PDoc *doc,PFont *font,size_t gid) {
    PFontProgram *program=font->program;PFontGlyph *glyph;FontLabel label;
    if(!program || gid>=program->face.count || !gid)return (FontLabel){0};
    label=font_face_label(&program->face,gid);if(p_label_semantic(label))return label;
    glyph=p_program_identity(doc,program,gid);if(!glyph)return (FontLabel){0};
    if(glyph->source)return glyph->recovered;
    if(glyph->status!=2) { glyph->source=P_GLYPH_NO_MAPPING;return (FontLabel){0}; }
    if(!p_index_family(doc,program,0))return (FontLabel){0};label=p_document_label(doc,program,glyph);
    if(!label.scalar && !label.text.p && !doc->font_indexing) {
        if(!p_index_family(doc,program,1))return (FontLabel){0};label=p_document_label(doc,program,glyph);
    }
    if(label.scalar || label.text.p) { glyph->source=P_GLYPH_DOCUMENT;glyph->recovered=label;return label; }
    label=p_system_font_label(doc,font,gid,glyph);
    if(doc->arena.error[0]) { p_error(doc,"out of memory resolving substitute font");return (FontLabel){0}; }
    if(label.scalar || label.text.p) { glyph->source=P_GLYPH_VERIFIED_PROGRAM;glyph->recovered=label;return label; }
    /* An anonymous outline contains no character encoding. Preserve failure
     * rather than inventing Unicode from silhouettes or subset ordering. */
    glyph->source=P_GLYPH_NO_MAPPING;return (FontLabel){0};
}

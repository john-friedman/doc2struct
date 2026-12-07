/* Standard font substitution, parsed by the same CFF reader as embedded faces.
 * Built-in programs are data, not a linked PDFium/FreeType implementation.
 * Substituted outline labels remain recovery results, never font metadata. */
#include "pdf_base14_data.h"
#ifdef PDF_FONT_DIAGNOSTICS
typedef struct { FontShape shape;FontLabel label; } PSubstituteGlyph;
typedef struct { size_t count;PSubstituteGlyph glyphs[256]; } PSubstituteFont;

/* These fonts are immutable library data. Decode each requested face once,
 * without retaining font-reader scratch memory or document-derived labels.
 * A concurrent first request builds its own temporary document copy rather
 * than waiting for another parser. Publication uses acquire/release barriers. */
#if defined(_MSC_VER)
#include <intrin.h>
static volatile long p_substitute_states[14];
static int p_substitute_state(unsigned i) { return (int)_InterlockedCompareExchange(p_substitute_states+i,0,0); }
static int p_substitute_claim(unsigned i) { return _InterlockedCompareExchange(p_substitute_states+i,1,0)==0; }
static void p_substitute_publish(unsigned i,int ok) { _InterlockedExchange(p_substitute_states+i,ok?2:0); }
#elif defined(__GNUC__) || defined(__clang__)
static unsigned p_substitute_states[14];
static int p_substitute_state(unsigned i) { return (int)__atomic_load_n(p_substitute_states+i,__ATOMIC_ACQUIRE); }
static int p_substitute_claim(unsigned i) { unsigned expected=0;return __atomic_compare_exchange_n(p_substitute_states+i,&expected,1,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE); }
static void p_substitute_publish(unsigned i,int ok) { __atomic_store_n(p_substitute_states+i,ok?2u:0u,__ATOMIC_RELEASE); }
#else
static int p_substitute_state(unsigned i) { (void)i;return 0; }
static int p_substitute_claim(unsigned i) { (void)i;return 0; }
static void p_substitute_publish(unsigned i,int ok) { (void)i;(void)ok; }
#endif
static PSubstituteFont p_substitute_fonts[14];

#endif
static int p_basefont_index(Str name,unsigned style) {
    char key[256];size_t i,n=0,start=0;int family=-1,bold=!!(style&BOLD),italic=!!(style&ITALIC);
    if(name.n>7 && name.p[6]=='+')start=7;
    for(i=start;i<name.n && n<255;i++) { unsigned c=(unsigned char)name.p[i];if(c>='A' && c<='Z')c+=32;if((c>='a' && c<='z') || (c>='0' && c<='9'))key[n++]=(char)c; }key[n]=0;
    if(strstr(key,"symbol") && (!strncmp(key,"symbol",6) || !strncmp(key,"standardsymbol",14)))return 12;
    if(!strncmp(key,"zapfdingbats",12) || !strncmp(key,"chromdingbats",13) || !strcmp(key,"d050000l"))return 13;
    if(!strncmp(key,"courier",7) || !strncmp(key,"nimbusmono",10) || !strncmp(key,"liberationmono",14))family=0;
    else if(!strncmp(key,"helvetica",9) || !strncmp(key,"arial",5) || !strncmp(key,"nimbussans",10) || !strncmp(key,"liberationsans",14))family=4;
    else if(!strncmp(key,"times",5) || !strncmp(key,"nimbusroman",11) || !strncmp(key,"liberationserif",15))family=8;
    if(family<0)return -1;
    if(strstr(key,"bold") || strstr(key,"black") || strstr(key,"demi"))bold=1;
    if(strstr(key,"italic") || strstr(key,"oblique"))italic=1;
    return family+bold+2*italic;
}
static int p_symbol_font_family(Str name) {
    char key[256];size_t i,n=name.n<255?name.n:255;
    for(i=0;i<n;i++)key[i]=(char)tolower((unsigned char)name.p[i]);key[n]=0;
    return strstr(key,"wingdings") || strstr(key,"webdings") || strstr(key,"dingbats") || strstr(key,"symbol");
}
#ifdef PDF_FONT_DIAGNOSTICS
static int p_substitute_build(PDoc *doc,unsigned index,PSubstituteFont *font) {
    Arena arena={0};FontFace face;size_t gid;int ok=0;
    if(!font_face_open(&arena,font_base14_programs[index],&face) || face.count>256)goto done;
    memset(font,0,sizeof(*font));font->count=face.count;
    for(gid=1;gid<face.count;gid++) {
        PSubstituteGlyph *glyph=font->glyphs+gid;FontGeometry geometry={0};FontGeometrySignature signature;FontShapePath path;double advance;
        FontLabel label=font_face_label(&face,gid);
        /* Standard programs use scalar/compact ligature labels. Keep no
         * pointers to the temporary reader arena in the shared result. */
        if(!label.scalar || font_unicode_private(label.scalar) || label.scalar==0xfffd || label.scalar<32)continue;
        glyph->label.scalar=label.scalar;
        font_shape_path_init(&path);geometry.path=&path;
        if(font_face_outline(&face,gid,&geometry,&advance)!=2 || !font_geometry_finish(&geometry,&signature))continue;
        font_shape_finish(&path,signature.f,advance,&glyph->shape);
    }
    ok=1;
done:
    if(!ok)p_error(doc,arena.error[0]?"out of memory loading standard font":"cannot decode built-in standard font");
    ds_arena_free(&arena);return ok;
}
static PSubstituteFont *p_substitute_font(PDoc *doc,unsigned index) {
    PSubstituteFont *font;int shared;if(index>=14)return NULL;
    font=doc->font_substitutes[index];if(font)return font;
    if(p_substitute_state(index)==2)font=p_substitute_fonts+index;
    else {
        shared=p_substitute_claim(index);
        font=shared?p_substitute_fonts+index:ds_alloc(&doc->arena,sizeof(*font));
        if(!font)return p_error(doc,"out of memory loading standard font"),NULL;
        if(!p_substitute_build(doc,index,font)) { if(shared)p_substitute_publish(index,0);return NULL; }
        if(shared)p_substitute_publish(index,1);
    }
    doc->font_substitutes[index]=font;return font;
}
static double p_shape_distance(const FontShape *a,const FontShape *b,int normalized) {
    double rw,rh,score;unsigned i,bits=0;
    if(!a->width || !a->height || !b->width || !b->height)return 1e100;
    rw=a->width/b->width;rh=a->height/b->height;
    if(normalized)score=.35*fabs(log(rw/rh));
    else {
        if(rw<.45 || rw>2.2 || rh<.55 || rh>1.8)return 1e100;
        score=.35*(fabs(log(rw))+fabs(log(rh)))+.5*(fabs(a->bottom-b->bottom)+fabs(a->top-b->top));
        if(a->advance>=0)score+=.2*fabs(a->advance-b->advance);
    }
    score+=.015*fabs((double)a->contours-b->contours);
    for(i=0;i<8;i++)bits+=font_shape_popcount(a->bits[i]^b->bits[i]);return score+bits/480.0;
}
static FontLabel p_substitute_label(PDoc *doc,unsigned index,const FontShape *shape,int normalized,FontShapeMatch *info) {
    PSubstituteFont *font=p_substitute_font(doc,index);FontLabel result={0};double best=1e100,second=1e100;size_t gid;
    if(!font)return result;
    for(gid=1;gid<font->count;gid++) {
        PSubstituteGlyph *glyph=font->glyphs+gid;double score=p_shape_distance(shape,&glyph->shape,normalized);int alias=font_label_equal(glyph->label,result);
        if(glyph->label.scalar && result.scalar && font_shape_label(glyph->label.scalar)==font_shape_label(result.scalar))alias=1;
        if(score<best) { if(!alias)second=best;best=score;result=glyph->label; }
        else if(!alias && score<second)second=score;
    }
    if(info)*info=(FontShapeMatch){.unicode=result.scalar,.score=best,.margin=second-best};
    return result;
}
static unsigned p_latin_substitute_index(PDoc *doc,PFont *font) {
    unsigned flags=(unsigned)p_size(p_field(doc,font->descriptor,"Flags"),0),family=(flags&1)?0:(flags&2)?8:4;
    return font->substitute>=0 && font->substitute<12?(unsigned)font->substitute:family+!!(font->flags&BOLD)+2*!!(font->flags&ITALIC);
}

static FontLabel p_font_substitute_label(PDoc *doc,PFont *font,const FontShape *shape,int normalized) {
    unsigned indices[3],count=0,i;double best=1e100,second=1e100;FontLabel result={0};
    if(font->substitute>=0)indices[count++]=(unsigned)font->substitute;
    else {
        if(!normalized && !font->symbol_family) {
            indices[count++]=p_latin_substitute_index(doc,font);
        } else { indices[count++]=12;indices[count++]=13; }
    }
    for(i=0;i<count;i++) {
        FontShapeMatch info={0};FontLabel candidate=p_substitute_label(doc,indices[i],shape,normalized,&info);
        int alias=font_label_equal(result,candidate);
        if(result.scalar && candidate.scalar && font_shape_label(result.scalar)==font_shape_label(candidate.scalar))alias=1;
        if(info.score<best) {
            if(!alias)second=best;best=info.score;result=candidate;
        } else if(!alias && info.score<second)second=info.score;
        if(info.score+info.margin<second)second=info.score+info.margin;
    }
    if(normalized)return best<.045 && second-best>=.025?result:(FontLabel){0};
    return best<.25 && second-best>=.04?result:(FontLabel){0};
}

#endif

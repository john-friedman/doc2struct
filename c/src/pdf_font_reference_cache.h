/* Process-wide facts about installed font programs. Keys include every byte;
 * no PDF encodings, inferred labels or document resources enter this cache.
 * Published faces are immutable. Glyph facts are published once, and copied
 * into document-owned records before callers can attach recovery evidence.
 * Retained storage is bounded; a busy/full cache uses the ordinary local path. */
#if defined(_MSC_VER)
typedef volatile long PReferenceState;
static int p_reference_state(const PReferenceState *state) { return (int)_InterlockedCompareExchange((volatile long *)state,0,0); }
static int p_reference_claim(PReferenceState *state) { return _InterlockedCompareExchange(state,1,0)==0; }
static void p_reference_publish(PReferenceState *state,int value) { _InterlockedExchange(state,value); }
#elif defined(__GNUC__) || defined(__clang__)
typedef unsigned PReferenceState;
static int p_reference_state(const PReferenceState *state) { return (int)__atomic_load_n(state,__ATOMIC_ACQUIRE); }
static int p_reference_claim(PReferenceState *state) { unsigned expected=0;return __atomic_compare_exchange_n(state,&expected,1,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE); }
static void p_reference_publish(PReferenceState *state,int value) { __atomic_store_n(state,(unsigned)value,__ATOMIC_RELEASE); }
#else
typedef unsigned PReferenceState;
static int p_reference_state(const PReferenceState *state) { (void)state;return 0; }
static int p_reference_claim(PReferenceState *state) { (void)state;return 0; }
static void p_reference_publish(PReferenceState *state,int value) { (void)state;(void)value; }
#endif
typedef struct {
    PReferenceState geometry_ready,controls_ready;
    PFontGlyph geometry;
    uint64_t controls[2];double advance;int has_controls;
} PReferenceFact;
struct PFontReferenceCache {
    Arena arena;FontFace face;Str data;uint64_t hash;PReferenceFact *facts;
};
static struct {
    PReferenceState lock;
    size_t count,bytes;
    PFontReferenceCache *fonts[32];
} p_reference_cache;
static PFontReferenceCache *p_reference_find(Str data,uint64_t hash) {
    size_t i;
    for(i=0;i<p_reference_cache.count;i++) {
        PFontReferenceCache *font=p_reference_cache.fonts[i];
        if(font->hash==hash && ds_eq(font->data,data))return font;
    }
    return NULL;
}
static PFontReferenceCache *p_reference_font(Str data) {
    uint64_t hash=UINT64_C(14695981039346656037);size_t i=0,bytes;PFontReferenceCache *font,*existing;
    if(!data.n || data.n>4*1024*1024)return NULL;
    for(;data.n-i>=8;i+=8) { uint64_t word;memcpy(&word,data.p+i,8);hash=(hash^word)*UINT64_C(1099511628211); }
    for(;i<data.n;i++)hash=(hash^(unsigned char)data.p[i])*UINT64_C(1099511628211);
    if(!p_reference_claim(&p_reference_cache.lock))return NULL;
    existing=p_reference_find(data,hash);
    i=p_reference_cache.count;p_reference_publish(&p_reference_cache.lock,0);
    if(existing || i==32)return existing;
    font=calloc(1,sizeof(*font));if(!font)return NULL;font->hash=hash;
    font->data=ds_copy(&font->arena,data);
    if(!font->data.p || !font_face_open(&font->arena,font->data,&font->face) || font->face.count>16384)goto discard;
    /* The SFNT/Type 2 readers have immutable program state. Type 1's
     * BuildCharArray belongs to its interpreter and remains document-owned. */
    if(font->face.kind!=FONT_FACE_TRUETYPE && font->face.kind!=FONT_FACE_CFF && font->face.kind!=FONT_FACE_SFNT)goto discard;
    font->facts=ds_alloc(&font->arena,font->face.count*sizeof(*font->facts));
    if(!font->facts)goto discard;
    if(font->arena.error[0])goto discard;
    bytes=ds_arena_capacity(&font->arena);
    if(bytes>16*1024*1024-sizeof(*font))goto discard;bytes+=sizeof(*font);
    if(!p_reference_claim(&p_reference_cache.lock))goto discard;
    existing=p_reference_find(data,hash);
    if(!existing && p_reference_cache.count<32 && bytes<=64*1024*1024-p_reference_cache.bytes) {
        p_reference_cache.fonts[p_reference_cache.count++]=font;p_reference_cache.bytes+=bytes;existing=font;
    }
    p_reference_publish(&p_reference_cache.lock,0);
    if(existing==font)return font;
discard:
    ds_arena_free(&font->arena);free(font);return existing;
}
static int p_reference_bind(PDoc *doc,PFontProgram *program,PFontReferenceCache *shared) {
    program->face=shared->face;program->face.arena=&doc->arena;
    /* GSUB resolution is lazy and may allocate derived strings. Preserve its
     * query order and keep its memoization private, sharing only the graph. */
    if(shared->face.gsub) {
        FontGsub *local=ds_alloc_uninit(&doc->arena,sizeof(*local));if(!local)return 0;
        *local=*shared->face.gsub;
        local->labels=ds_alloc(&doc->arena,program->face.count*sizeof(*local->labels));
        local->state=ds_alloc(&doc->arena,program->face.count);
        if(!local->labels || !local->state)return 0;program->face.gsub=local;
    }
    program->reference_cache=shared;return 1;
}
static int p_reference_cached_glyph(PFontProgram *program,size_t gid,PFontGlyph *glyph) {
    PFontReferenceCache *font=program->reference_cache;
    if(!font || gid>=font->face.count || p_reference_state(&font->facts[gid].geometry_ready)!=2)return 0;
    *glyph=font->facts[gid].geometry;return 1;
}
static void p_reference_save_glyph(PFontProgram *program,size_t gid,const PFontGlyph *glyph) {
    PFontReferenceCache *font=program->reference_cache;PReferenceFact *fact;
    if(!font || gid>=font->face.count)return;fact=font->facts+gid;
    if(!p_reference_claim(&fact->geometry_ready))return;
    fact->geometry=*glyph;fact->geometry.recovered=(FontLabel){0};fact->geometry.source=0;
    p_reference_publish(&fact->geometry_ready,2);
}
static int p_reference_controls(PFontProgram *program,size_t gid,uint64_t hash[2],double *advance) {
    PFontReferenceCache *font=program->reference_cache;PReferenceFact *fact=NULL;int valid;
    if(font && gid<font->face.count)fact=font->facts+gid;
    if(fact && p_reference_state(&fact->controls_ready)==2) {
        memcpy(hash,fact->controls,16);*advance=fact->advance;return fact->has_controls;
    }
    hash[0]=hash[1]=0;*advance=0;
    valid=font_outline_control_identity(&program->face.outlines,gid,hash,hash+1,1048576)==1 && font_face_advance(&program->face,gid,advance);
    if(fact && p_reference_claim(&fact->controls_ready)) {
        memcpy(fact->controls,hash,16);fact->advance=*advance;fact->has_controls=valid;
        p_reference_publish(&fact->controls_ready,2);
    }
    return valid;
}

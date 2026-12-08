/* Private PDF syntax/object reader. Included by pdf_native.c.
 * Objects and font data are lazy and document-owned. Content streams are
 * interpreted separately, without constructing a display list. */
#define PDF_MAX_STREAM ((size_t)256 * 1024 * 1024)
#define PDF_MAX_OBJECTS 10000000u
#define PDF_MAX_DEPTH 64
enum { P_NULL, P_NUM, P_NAME, P_STRING, P_ARRAY, P_DICT, P_REF, P_WORD, P_TEXT_ARRAY };
typedef struct PValue PValue;
typedef struct { Str key; PValue *value; } PPair;
struct PValue {
    int kind;
    unsigned object_id;
    double num;
    Str str;
    PValue **items;
    PPair *pairs;
    size_t count;
    unsigned ref, gen;
    Str raw, decoded;
    int has_stream, decoded_ready;
    unsigned crypt_id,crypt_gen;
    int encrypted;
    unsigned *object_ids;
    size_t *object_offsets,object_first,object_count;
};
typedef struct {
    size_t offset;
    unsigned index, gen;
    unsigned char type, present, loading;
    PValue *value;
} PXref;
typedef struct {
    Str input;
#ifdef DS_UPSTREAM_FONTS
    void *upstream_fonts;
    Vec upstream_bindings;
    Map recovery_fonts;
#endif
    Arena arena;
    Arena *stream_arena;
    ArenaPool local_pool;
    ArenaPool *pool;
    PXref *xref;
    size_t nxref, decoded_bytes,nodes;
    PValue *root;
    Map fonts;
    Map cmaps[2],predefined_cmaps;
    Map font_programs;
    Map system_font_faces;
    Map font_validations;
    Map font_glyph_labels,font_source_seen,font_indexed_families;
    Vec font_sources;
    int fonts_discovered,font_indexing,type3_depth,font_component_depth;
    Map type3_programs;
    void *font_substitutes[14];
    Map form_text;
    PdfLayout *text_layout;
    PValue *encrypt;
    Str file_id;
    unsigned char file_key[16];
    size_t key_length;
    int crypt_ready,encrypt_metadata,crypt_aes;
    doc2struct_error *error;
    int failed;
    unsigned resolve_depth;
    struct libdeflate_decompressor *inflater;
    unsigned char *inflate_buffer;
    size_t inflate_capacity;
} PDoc;
typedef struct {
    PDoc *doc; Arena *arena; Str bytes; size_t pos;
    PValue *values;
    size_t value_count,value_capacity;
    int content;
    PValue **elements;
    size_t element_count,element_capacity;
    unsigned dictionary_depth;
    unsigned char *string_buffer;
} PLex;
static int p_error(PDoc *d, const char *message) {
    if (!d->failed && d->error) snprintf(d->error->message,sizeof(d->error->message),"%s",message);
    d->failed=1; return 0;
}
#include "pdf_scan.h"
static const unsigned char p_byte_flags[256]={
    3,0,0,0,0,0,0,0,0,3,3,0,3,3,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    3,0,0,0,0,2,0,0,2,2,0,0,0,0,0,2,0,0,0,0,0,0,0,0,0,0,0,0,2,0,2,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,2,0,2,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,2,0,2,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
};
static int p_white(unsigned c) { return (p_byte_flags[c&255]&1)!=0; }
static int p_delim(unsigned c) { return (p_byte_flags[c&255]&2)!=0; }
static inline void p_skip(PLex *l) {
    while (l->pos<l->bytes.n) {
        unsigned c=(unsigned char)l->bytes.p[l->pos];
        if (p_white(c)) l->pos++;
        else if(c=='%') { while(l->pos<l->bytes.n && l->bytes.p[l->pos]!='\r' && l->bytes.p[l->pos]!='\n') l->pos++; }
        else break;
    }
}
static int p_match(PLex *l,const char *s) {
    size_t n=strlen(s); p_skip(l);
    if(n>l->bytes.n-l->pos || memcmp(l->bytes.p+l->pos,s,n) ||
       (l->pos+n<l->bytes.n && !p_delim((unsigned char)l->bytes.p[l->pos+n]))) return 0;
    l->pos+=n; return 1;
}
static int p_uint(PLex *l,size_t *out) {
    size_t n=0,start; p_skip(l); start=l->pos;
    while(l->pos<l->bytes.n && l->bytes.p[l->pos]>='0' && l->bytes.p[l->pos]<='9') {
        unsigned digit=l->bytes.p[l->pos++]-'0';
        if(n>(SIZE_MAX-digit)/10) return p_error(l->doc,"PDF integer overflow");
        n=n*10+digit;
    }
    *out=n; return l->pos>start;
}
static const signed char p_hex_values[256]={
    -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
    -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,0,1,2,3,4,5,6,7,8,9,-1,-1,-1,-1,-1,-1,
    -1,10,11,12,13,14,15,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
    -1,10,11,12,13,14,15,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
    -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
    -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
    -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
    -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
};
static int p_hex(unsigned c) { return p_hex_values[c&255]; }
/* Preserve the original rounding order when a numeric operand is needed.
 * Color/path operands discarded by the interpreter never need conversion. */
static double p_decode_number(Str text) {
    size_t i=0;double number=0,scale=1;int negative=0;
    if(i<text.n && (text.p[i]=='+' || text.p[i]=='-')) negative=text.p[i++]=='-';
    while(i<text.n && text.p[i]>='0' && text.p[i]<='9') number=number*10+text.p[i++]-'0';
    if(i<text.n && text.p[i]=='.') { i++;while(i<text.n) { scale*=.1;number+=scale*(text.p[i++]-'0'); } }
    return negative?-number:number;
}
static inline double p_number(PValue *v) {
    if(v->gen==UINT32_MAX) { v->num=p_decode_number(v->str);v->gen=0; }
    return v->num;
}
static PValue *p_value(PLex *l,unsigned depth);
static PDF_INLINE PValue *p_new(PLex *l,int kind) {
    PValue *v;
    if(l->content && l->value_count<l->value_capacity) {
        v=l->values+l->value_count++;
        /* Each operand reader writes its own payload. Content tokens do not
         * own streams; clearing an entire indirect-object header wastes work. */
        v->gen=0;v->has_stream=0;v->object_id=0;
    } else {
        if(!l->content && ++l->doc->nodes>PDF_MAX_OBJECTS) { p_error(l->doc,"PDF syntax object limit");return NULL; }
        v=ds_alloc(l->arena,sizeof(*v));
    }
    if(!v) { p_error(l->doc,"out of memory reading PDF");return NULL; }
    v->kind=kind;return v;
}
static int p_append_bytes(PLex *l,Vec *v,const char *bytes,size_t n) {
    size_t need;char *out;
    if(n>PDF_MAX_STREAM-v->n) return p_error(l->doc,"PDF string size limit");
    need=v->n+n;
    if(need>v->cap) {
        size_t cap=v->cap?v->cap:64;
        while(cap<need) cap=cap>PDF_MAX_STREAM/2?PDF_MAX_STREAM:cap*2;
        out=ds_alloc_uninit(l->arena,cap);if(!out) return p_error(l->doc,"out of memory reading PDF string");
        if(v->n) memcpy(out,v->p,v->n);v->p=out;v->cap=cap;
    }
    if(n) memcpy((char *)v->p+v->n,bytes,n);v->n=need;return 1;
}
static PValue *p_string(PLex *l,int hex) {
    PValue *v=p_new(l,P_STRING);Vec bytes={0};unsigned nesting=1;size_t start,span;int closed=0;
    unsigned char *small;
    if(!v) return NULL;
    small=l->string_buffer?l->string_buffer:(unsigned char *)&v->raw;
    if(l->content) { bytes.p=small;bytes.cap=sizeof(v->raw); }
    l->pos++;start=l->pos;
    if(hex) {
        const char *end;
        size_t finish,used=0;int high=-1;unsigned char *out;
        if(l->content && l->bytes.n-start>=5 && l->bytes.p[start+4]=='>') {
            int a=p_hex(l->bytes.p[start]),b=p_hex(l->bytes.p[start+1]),c=p_hex(l->bytes.p[start+2]),e=p_hex(l->bytes.p[start+3]);
            if((a|b|c|e)>=0) {
                out=small;out[0]=(unsigned char)(a*16+b);out[1]=(unsigned char)(c*16+e);
                v->str=(Str){(char *)out,2};l->pos=start+5;return v;
            }
        }
        if(l->content && l->bytes.n-start>=3 && l->bytes.p[start+2]=='>') {
            int a=p_hex(l->bytes.p[start]),b=p_hex(l->bytes.p[start+1]);
            if((a|b)>=0) { out=small;out[0]=(unsigned char)(a*16+b);v->str=(Str){(char *)out,1};l->pos=start+3;return v; }
        }
        end=memchr(l->bytes.p+start,'>',l->bytes.n-start);
        if(!end) { p_error(l->doc,"unterminated PDF string");return NULL; }
        finish=(size_t)(end-l->bytes.p);
        if((finish-start)/2>PDF_MAX_STREAM) { p_error(l->doc,"PDF string size limit");return NULL; }
        out=l->content && (finish-start+1)/2<=sizeof(v->raw)?small:ds_alloc_uninit(l->arena,(finish-start+1)/2+1);if(!out) { p_error(l->doc,"out of memory reading PDF string");return NULL; }
        while(l->pos<finish) {
            unsigned c;int digit;
            if(high<0 && finish-l->pos>=16 && p_hex_block(l->bytes.p+l->pos,out+used)) { l->pos+=16;used+=8;continue; }
            c=(unsigned char)l->bytes.p[l->pos++];if(p_white(c)) continue;
            digit=p_hex(c);if(digit<0) { p_error(l->doc,"invalid PDF hex string");return NULL; }
            if(high<0) high=digit;else { out[used++]=(unsigned char)(high*16+digit);high=-1; }
        }
        if(high>=0) out[used++]=(unsigned char)(high<<4);
        l->pos=finish+1;v->str=(Str){(char *)out,used};return v;
    }
    span=p_literal_span(l->bytes.p+start,l->bytes.n-start);
    if(span<l->bytes.n-start && l->bytes.p[start+span]==')') {
        if(span>PDF_MAX_STREAM) { p_error(l->doc,"PDF string size limit");return NULL; }
        if(!l->doc->crypt_ready || l->arena!=&l->doc->arena) v->str=(Str){l->bytes.p+start,span};
        else { char *copy=ds_alloc_uninit(l->arena,span?span:1);if(!copy) return NULL;if(span) memcpy(copy,l->bytes.p+start,span);v->str=(Str){copy,span}; }
        l->pos=start+span+1;return v;
    }
    while(l->pos<l->bytes.n) {
        unsigned c;char byte;
        span=p_literal_span(l->bytes.p+l->pos,l->bytes.n-l->pos);
        if(!p_append_bytes(l,&bytes,l->bytes.p+l->pos,span)) return NULL;
        l->pos+=span;if(l->pos==l->bytes.n) break;
        c=(unsigned char)l->bytes.p[l->pos++];
        if(c=='(') { if(++nesting>PDF_MAX_DEPTH) { p_error(l->doc,"PDF string nesting limit");return NULL; } }
        else if(c==')' && !--nesting) { closed=1;break; }
        else if(c=='\\') {
            if(l->pos==l->bytes.n) break;
            c=(unsigned char)l->bytes.p[l->pos++];
            if(c=='\r' || c=='\n') { if(c=='\r' && l->pos<l->bytes.n && l->bytes.p[l->pos]=='\n') l->pos++;continue; }
            if(c=='n') c='\n';else if(c=='r') c='\r';else if(c=='t') c='\t';else if(c=='b') c='\b';else if(c=='f') c='\f';
            else if(c>='0' && c<='7') { unsigned k;c-='0';for(k=0;k<2 && l->pos<l->bytes.n && l->bytes.p[l->pos]>='0' && l->bytes.p[l->pos]<='7';k++) c=c*8+l->bytes.p[l->pos++]-'0';c&=255; }
        } else if(c=='\r') { if(l->pos<l->bytes.n && l->bytes.p[l->pos]=='\n') l->pos++;c='\n'; }
        byte=(char)c;if(!p_append_bytes(l,&bytes,&byte,1)) return NULL;
    }
    if(!closed) { p_error(l->doc,"unterminated PDF string");return NULL; }
    v->str=(Str){bytes.p,bytes.n};return v;
}
static PValue *p_value_start(PLex *l,unsigned depth);
static PValue *p_value(PLex *l,unsigned depth) {
    p_skip(l);return p_value_start(l,depth);
}
static PValue *p_value_start(PLex *l,unsigned depth) {
    PValue *v; size_t start; unsigned c;
    if(depth>PDF_MAX_DEPTH) { p_error(l->doc,"PDF object nesting limit"); return NULL; }
    if(l->pos==l->bytes.n) return NULL;
    c=(unsigned char)l->bytes.p[l->pos];
    if(c=='(' || (c=='<' && (l->pos+1==l->bytes.n || l->bytes.p[l->pos+1]!='<'))) return p_string(l,c=='<');
    if(c=='[' || c=='<') {
        int dict=c=='<'; Vec entries={0}; v=p_new(l,dict?P_DICT:P_ARRAY); if(!v) return NULL;
        l->pos+=dict?2:1;
        if(dict) l->dictionary_depth++;
        else if(l->content && l->element_capacity-l->element_count>=16) {
            entries.p=l->elements+l->element_count;entries.cap=16;l->element_count+=16;
        }
        for(;;) {
            p_skip(l);
            if(l->pos>=l->bytes.n) { p_error(l->doc,"unterminated PDF container"); return NULL; }
            if(!dict && l->bytes.p[l->pos]==']') { l->pos++; break; }
            if(dict && l->pos+1<l->bytes.n && !memcmp(l->bytes.p+l->pos,">>",2)) { l->pos+=2; break; }
            if(entries.n>=PDF_MAX_OBJECTS) { p_error(l->doc,"PDF container limit"); return NULL; }
            if(dict) {
                PPair *pair; PValue *key=p_value(l,depth+1),*value;
                if(!key || key->kind!=P_NAME || !(value=p_value(l,depth+1))) { p_error(l->doc,"invalid PDF dictionary"); return NULL; }
                pair=ds_push(l->arena,&entries,sizeof(*pair)); if(!pair) return NULL;
                *pair=(PPair){key->str,value};
            } else {
                PValue **item,*value=p_value(l,depth+1); if(!value) return NULL;
                item=entries.n<entries.cap?(PValue **)entries.p+entries.n++:ds_push(l->arena,&entries,sizeof(*item)); if(!item) return NULL; *item=value;
            }
        }
        if(dict) { v->pairs=entries.p;l->dictionary_depth--; } else v->items=entries.p;
        v->count=entries.n; return v;
    }
    if(c=='/') {
        size_t at,used;char *out=NULL;
        v=p_new(l,P_NAME);if(!v) return NULL;l->pos++;at=l->pos;
        while(l->pos<l->bytes.n && !p_delim((unsigned char)l->bytes.p[l->pos])) l->pos++;
        if(l->pos-at>65536) { p_error(l->doc,"PDF name size limit");return NULL; }
        v->str=(Str){l->bytes.p+at,l->pos-at};
        if(memchr(v->str.p,'#',v->str.n)) {
            size_t i=0;used=0;out=ds_alloc_uninit(l->arena,v->str.n?v->str.n:1);if(!out) return NULL;
            while(i<v->str.n) {
                unsigned ch=(unsigned char)v->str.p[i++];
                if(ch=='#' && v->str.n-i>=2 && p_hex(v->str.p[i])>=0 && p_hex(v->str.p[i+1])>=0) { ch=(unsigned)(16*p_hex(v->str.p[i])+p_hex(v->str.p[i+1]));i+=2; }
                out[used++]=(char)ch;
            }
            v->str=(Str){out,used};
        }
        return v;
    }
    start=l->pos;
    if((c>='0'&&c<='9') || c=='+' || c=='-' || c=='.') {
        size_t number_start=l->pos,integer_start,integer_end;int negative=0,digits=0,fraction=0;
        v=p_new(l,P_NUM);if(!v) return NULL;
        if(c=='+' || c=='-') { negative=c=='-';l->pos++; }
        integer_start=l->pos;
        while(l->pos<l->bytes.n && l->bytes.p[l->pos]>='0' && l->bytes.p[l->pos]<='9') { l->pos++;digits=1; }
        integer_end=l->pos;
        if(l->pos<l->bytes.n && l->bytes.p[l->pos]=='.') {
            fraction=1;l->pos++;
            while(l->pos<l->bytes.n && l->bytes.p[l->pos]>='0' && l->bytes.p[l->pos]<='9') { l->pos++;digits=1; }
        }
        if(!digits && l->pos<l->bytes.n && !p_delim((unsigned char)l->bytes.p[l->pos])) { p_error(l->doc,"invalid PDF number");return NULL; }
        v->str=(Str){l->bytes.p+number_start,l->pos-number_start};
        if(l->content && !l->dictionary_depth) {
            size_t significant=integer_start;
            while(significant<integer_end && l->bytes.p[significant]=='0') significant++;
            if(integer_end-significant<309) { v->gen=UINT32_MAX;return v; }
        }
        v->num=p_decode_number(v->str);
        if(!isfinite(v->num)) { p_error(l->doc,"invalid PDF number");return NULL; }
        if((!l->content || l->dictionary_depth) && !negative && !fraction && v->num<=UINT32_MAX) {
            size_t saved=l->pos,gen;
            if(p_uint(l,&gen) && gen<=65535 && p_match(l,"R")) { v->kind=P_REF;v->ref=(unsigned)v->num;v->gen=(unsigned)gen; }
            else l->pos=saved;
        }
        return v;
    }
    if(p_delim(c)) { p_error(l->doc,"unexpected PDF delimiter"); return NULL; }
    while(l->pos<l->bytes.n && !p_delim((unsigned char)l->bytes.p[l->pos])) l->pos++;
    v=p_new(l,P_WORD); if(!v) return NULL;
    v->str=(Str){l->bytes.p+start,l->pos-start}; if(ds_is(v->str,"null")) v->kind=P_NULL;
    return v;
}
static PValue *p_get(PValue *v,const char *key) {
    size_t i; if(!v || v->kind!=P_DICT) return NULL;
    for(i=v->count;i;i--) if(ds_is(v->pairs[i-1].key,key)) return v->pairs[i-1].value;
    return NULL;
}
static int p_named(PValue *v,const char *name) { return v && v->kind==P_NAME && ds_is(v->str,name); }
static PValue *p_resolve(PDoc *,PValue *);
static int p_crypt_object(PDoc *,PValue *,unsigned,unsigned);
static int p_crypt_open(PDoc *);
static Str p_decrypt_stream(PDoc *,PValue *,Str);
static PValue *p_field(PDoc *d,PValue *v,const char *key) { return p_resolve(d,p_get(v,key)); }
static double p_num(PValue *v,double fallback) { return v && v->kind==P_NUM?p_number(v):fallback; }
static size_t p_size(PValue *v,size_t fallback) {
    double number;
    if(!v || v->kind!=P_NUM) return fallback;
    number=p_number(v);
    return number>=0 && number<(double)SIZE_MAX && floor(number)==number?(size_t)number:fallback;
}
static Str p_find(Str s,const char *needle) {
    size_t i,n=strlen(needle);
    for(i=0;i<=s.n && n<=s.n-i;i++) if(!memcmp(s.p+i,needle,n)) return (Str){s.p+i,s.n-i};
    return (Str){0};
}
static PValue *p_indirect(PDoc *d,size_t offset) {
    PLex l={d,&d->arena,d->input,offset}; PValue *v,*length; size_t id,gen,n;
    if(offset>=d->input.n || !p_uint(&l,&id) || !p_uint(&l,&gen) || !p_match(&l,"obj")) { p_error(d,"invalid PDF object offset"); return NULL; }
    v=p_value(&l,0); if(!v) { p_error(d,"cannot read PDF object"); return NULL; }
    if(v->kind==P_DICT && p_match(&l,"stream")) {
        /* stream is followed by one mandatory end-of-line, not arbitrary whitespace. */
        if(l.pos<l.bytes.n && l.bytes.p[l.pos]=='\r') l.pos++;
        if(l.pos<l.bytes.n && l.bytes.p[l.pos]=='\n') l.pos++;
        length=p_get(v,"Length");
        if(length && length->kind==P_REF && d->nxref) length=p_resolve(d,length);
        n=p_size(length,SIZE_MAX);
        if(n==SIZE_MAX) {
            Str end=p_find((Str){l.bytes.p+l.pos,l.bytes.n-l.pos},"endstream");
            if(!end.p) { p_error(d,"missing PDF stream length"); return NULL; }
            n=(size_t)(end.p-(l.bytes.p+l.pos));
            if(n && l.bytes.p[l.pos+n-1]=='\n') n--;
            if(n && l.bytes.p[l.pos+n-1]=='\r') n--;
        }
        if(n>l.bytes.n-l.pos) { p_error(d,"truncated PDF stream"); return NULL; }
        v->has_stream=1; v->raw=(Str){l.bytes.p+l.pos,n};
    }
    if(d->crypt_ready && !p_named(p_get(v,"Type"),"XRef") && !p_crypt_object(d,v,(unsigned)id,(unsigned)gen)) return NULL;
    return v;
}
static Str p_keep(PDoc *d,const void *p,size_t n) {
    char *out;
    if(n>PDF_MAX_STREAM || d->decoded_bytes>4*PDF_MAX_STREAM-n) { p_error(d,"PDF decoded stream limit exceeded"); return (Str){0}; }
    out=ds_alloc_uninit(&d->arena,n?n:1); if(!out) { p_error(d,"out of memory decoding PDF"); return (Str){0}; }
    if(n) memcpy(out,p,n); d->decoded_bytes+=n; return (Str){out,n};
}
static Str p_decode_keep(PDoc *d,const void *p,size_t n) {
    char *out;
    if(!d->stream_arena) return p_keep(d,p,n);
    if(n>PDF_MAX_STREAM) { p_error(d,"PDF decoded stream limit exceeded");return (Str){0}; }
    out=ds_alloc_uninit(d->stream_arena,n?n:1);
    if(!out) { p_error(d,"out of memory decoding PDF page stream");return (Str){0}; }
    if(n) memcpy(out,p,n);return (Str){out,n};
}
static Str p_inflate_fallback(PDoc *d,Str in) {
    tinfl_decompressor state; size_t used=0,pos=0,cap=65536; unsigned char *out=malloc(cap); tinfl_status status;
    tinfl_init(&state);
    if(!out) { p_error(d,"out of memory inflating PDF"); return (Str){0}; }
    for(;;) {
        size_t ni=in.n-pos,no=cap-used;
        status=tinfl_decompress(&state,(const mz_uint8 *)in.p+pos,&ni,out,out+used,&no,
            TINFL_FLAG_PARSE_ZLIB_HEADER|TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF|TINFL_FLAG_HAS_MORE_INPUT);
        pos+=ni; used+=no;
        if(status==TINFL_STATUS_DONE) break;
        /* Some producers omit the final deflate block/checksum. Keep the
         * decoded prefix only when the decoder requests input at physical EOF;
         * malformed codes and checksum failures still reject the stream. */
        if(status==TINFL_STATUS_NEEDS_MORE_INPUT && pos==in.n && used)break;
        /* An empty, complete deflate payload can also omit its checksum.
         * Validate its header and final block with the raw decoder; a partial
         * header or malformed block must not turn into a successful empty PDF. */
        if(status==TINFL_STATUS_NEEDS_MORE_INPUT && pos==in.n && !used && in.n>2 && d->inflater) {
            unsigned cmf=(unsigned char)in.p[0],flg=(unsigned char)in.p[1];size_t consumed=0,decoded=0;
            if((cmf&15)==8 && (cmf>>4)<=7 && !((cmf*256+flg)%31) && !(flg&32) &&
               libdeflate_deflate_decompress_ex(d->inflater,in.p+2,in.n-2,out,cap,&consumed,&decoded)==LIBDEFLATE_SUCCESS &&
               !decoded && in.n-2-consumed<4)break;
        }
        if(status!=TINFL_STATUS_HAS_MORE_OUTPUT || cap>=PDF_MAX_STREAM) { free(out); p_error(d,"invalid or oversized PDF Flate stream"); return (Str){0}; }
        cap*=2; { void *next=realloc(out,cap); if(!next) { free(out); p_error(d,"out of memory inflating PDF"); return (Str){0}; } out=next; }
    }
    { Str result=p_decode_keep(d,out,used); free(out); return result; }
}
static Str p_inflate(PDoc *d,Str in) {
    size_t capacity=in.n<1024*1024?65536+in.n*16:16*1024*1024,used=0;
    if(!in.n)return p_decode_keep(d,"",0);
    if(!d->inflater) d->inflater=libdeflate_alloc_decompressor();
    if(d->inflater && capacity>d->inflate_capacity) {
        void *buffer=realloc(d->inflate_buffer,capacity);
        if(buffer) { d->inflate_buffer=buffer;d->inflate_capacity=capacity; }
    }
    if(d->inflater && d->inflate_buffer && libdeflate_zlib_decompress(d->inflater,in.p,in.n,
        d->inflate_buffer,d->inflate_capacity,&used)==LIBDEFLATE_SUCCESS)
        return p_decode_keep(d,d->inflate_buffer,used);
    /* Unusually high expansion ratios use a resumable decoder. Do not repeatedly
     * restart a whole-buffer decoder with successively larger allocations. */
    return p_inflate_fallback(d,in);
}
static Str p_ascii(PDoc *d,Str in,int base85,int runlength) {
    Vec out={0}; Arena temp={0}; size_t i=0; uint64_t value=0; unsigned digits=0; int ended=0,bad=0;
    while(i<in.n && !d->failed) {
        unsigned c=(unsigned char)in.p[i++],k,n=0; unsigned char bytes[128];
        if(runlength) {
            if(c==128) { ended=1; break; }
            n=c<128?c+1:257-c;
            if(c<128) { if(n>in.n-i) { bad=1;break; } memcpy(bytes,in.p+i,n); i+=n; }
            else { if(i==in.n) { bad=1;break; } memset(bytes,(unsigned char)in.p[i++],n); }
        } else if(p_white(c)) continue;
        else if(base85) {
            if(c=='~' && i<in.n && in.p[i]=='>') { ended=1; break; }
            if(c=='z' && !digits) { memset(bytes,0,4); n=4; }
            else if(c>='!' && c<='u') {
                value=value*85+c-'!';
                if(++digits==5) {
                    if(value>UINT32_MAX) { bad=1;break; }
                    for(k=0;k<4;k++) bytes[k]=(unsigned char)(value>>(24-8*k));
                    n=4;value=0;digits=0;
                }
            } else { bad=1;break; }
        } else {
            int digit;
            if(c=='>') { ended=1; break; }
            digit=p_hex(c); if(digit<0) { bad=1;break; }
            value=value*16+digit;
            if(++digits==2) { bytes[0]=(unsigned char)value; n=1; value=0; digits=0; }
        }
        if(out.n+n>PDF_MAX_STREAM) { bad=1;break; }
        for(k=0;k<n;k++) { unsigned char *slot=ds_push(&temp,&out,1); if(!slot) break; *slot=bytes[k]; }
        if(temp.error[0]) break;
    }
    if(!ended && i==in.n && !runlength) ended=1;
    if(ended && !bad && digits) {
        unsigned k,n=base85?digits-1:1;
        if(base85 && digits==1) ended=0;
        if(base85) { for(k=digits;k<5;k++) value=value*85+84; }
        else value<<=4;
        if(value>UINT32_MAX) bad=1;
        for(k=0;k<n;k++) { unsigned char *slot=ds_push(&temp,&out,1); if(!slot) { ended=0;break; } *slot=(unsigned char)(base85?value>>(24-8*k):value); }
    }
    { Str result={0}; if(ended && !bad && !temp.error[0]) result=p_decode_keep(d,out.p,out.n); else p_error(d,"invalid PDF ASCII/RunLength stream"); ds_arena_free(&temp); return result; }
}
static Str p_lzw(PDoc *d,Str in,int early) {
    uint16_t prefix[4096]; unsigned char suffix[4096],stack[4096];
    size_t bit=0,used=0,cap=65536; unsigned next=258,width=9,previous=4096,first=0; unsigned char *out=malloc(cap); int done=0;
    if(!out) { p_error(d,"out of memory decoding PDF LZW"); return (Str){0}; }
    while(bit/8<in.n) {
        unsigned code=0,current,n=0,k;
        if(width>in.n*8-bit) break;
        for(k=0;k<width;k++,bit++) code=(code<<1)|(((unsigned char)in.p[bit/8]>>(7-bit%8))&1);
        if(code==256) { next=258;width=9;previous=4096;continue; }
        if(code==257) { done=1;break; }
        current=code;
        if(code==next && previous!=4096) { stack[n++]=(unsigned char)first; current=previous; }
        else if(code>=next) break;
        while(current>=256 && n<4095) { stack[n++]=suffix[current]; current=prefix[current]; }
        if(current>=256) break;
        first=current; stack[n++]=(unsigned char)first;
        if(used+n>PDF_MAX_STREAM) break;
        if(used+n>cap) { void *grown; cap*=2; grown=realloc(out,cap); if(!grown) break; out=grown; }
        while(n) out[used++]=stack[--n];
        if(previous!=4096 && next<4096) {
            prefix[next]=(uint16_t)previous;suffix[next++]=(unsigned char)first;
            if(width<12 && next+(early?1:0)==(1u<<width)) width++;
        }
        previous=code;
    }
    { Str result={0}; if(done) result=p_decode_keep(d,out,used); else p_error(d,"invalid PDF LZW stream"); free(out); return result; }
}
static Str p_predict(PDoc *d,Str in,PValue *params) {
    size_t predictor=p_size(p_field(d,params,"Predictor"),1),cols=p_size(p_field(d,params,"Columns"),1);
    size_t colors=p_size(p_field(d,params,"Colors"),1),bits=p_size(p_field(d,params,"BitsPerComponent"),8),row,bpp,rows,i,j;
    unsigned char *out;
    if(predictor<=1) return in;
    if(!cols || !colors || colors>32 || cols>PDF_MAX_STREAM/(colors*16) || !(bits==1||bits==2||bits==4||bits==8||bits==16)) goto invalid;
    row=(cols*colors*bits+7)/8; bpp=(colors*bits+7)/8;
    if(!row || row>PDF_MAX_STREAM) goto invalid;
    if(predictor==2) {
        Str result=p_decode_keep(d,in.p,in.n); out=(unsigned char *)result.p; if(!out) return result;
        if(in.n%row) goto invalid;
        for(i=0;i<in.n;i+=row) for(j=colors;j<cols*colors;j++) {
            size_t at=j*bits,prev=(j-colors)*bits; unsigned a,b,mask=(1u<<bits)-1;
            if(bits==16) { a=(out[i+at/8]<<8)|out[i+at/8+1]; b=(out[i+prev/8]<<8)|out[i+prev/8+1]; a=(a+b)&65535;out[i+at/8]=(unsigned char)(a>>8);out[i+at/8+1]=(unsigned char)a; }
            else { unsigned shift=(unsigned)(8-bits-at%8); a=(out[i+at/8]>>shift)&mask;b=(out[i+prev/8]>>(8-bits-prev%8))&mask;out[i+at/8]=(unsigned char)((out[i+at/8]&~(mask<<shift))|(((a+b)&mask)<<shift)); }
        }
        return result;
    }
    if(predictor<10 || predictor>15 || in.n%(row+1)) goto invalid;
    rows=in.n/(row+1); out=ds_alloc_uninit(d->stream_arena?d->stream_arena:&d->arena,rows?rows*row:1); if(!out) goto invalid;
    for(i=0;i<rows;i++) {
        unsigned filter=(unsigned char)in.p[i*(row+1)]; if(filter>4) goto invalid;
        for(j=0;j<row;j++) {
            int a=j>=bpp?out[i*row+j-bpp]:0,b=i?out[(i-1)*row+j]:0,c=i && j>=bpp?out[(i-1)*row+j-bpp]:0,add=0;
            if(filter==1) add=a; else if(filter==2) add=b; else if(filter==3) add=(a+b)/2;
            else if(filter==4) { int p=a+b-c,pa=abs(p-a),pb=abs(p-b),pc=abs(p-c); add=pa<=pb&&pa<=pc?a:pb<=pc?b:c; }
            out[i*row+j]=(unsigned char)((unsigned char)in.p[i*(row+1)+1+j]+add);
        }
    }
    return (Str){(char *)out,rows*row};
invalid: p_error(d,"invalid or unsupported PDF stream predictor"); return (Str){0};
}
static Str p_stream(PDoc *d,PValue *v) {
    PValue *filters,*params; size_t i,n; Str data;
    v=p_resolve(d,v);
    if(!v || !v->has_stream) { p_error(d,"expected a PDF stream"); return (Str){0}; }
    if(v->raw.n>PDF_MAX_STREAM) { p_error(d,"PDF encoded stream size limit");return (Str){0}; }
    if(v->decoded_ready) return v->decoded;
    filters=p_field(d,v,"Filter"); params=p_field(d,v,"DecodeParms"); data=v->raw;
    if(v->encrypted) data=p_decrypt_stream(d,v,data);
    n=filters?(filters->kind==P_ARRAY?filters->count:1):0;
    for(i=0;i<n && !d->failed;i++) {
        PValue *f=p_resolve(d,filters->kind==P_ARRAY?filters->items[i]:filters);
        PValue *p=params && params->kind==P_ARRAY?(i<params->count?p_resolve(d,params->items[i]):NULL):params;
        if(p_named(f,"FlateDecode") || p_named(f,"Fl")) data=p_predict(d,p_inflate(d,data),p);
        else if(p_named(f,"LZWDecode") || p_named(f,"LZW")) data=p_predict(d,p_lzw(d,data,(int)p_num(p_field(d,p,"EarlyChange"),1)),p);
        else if(p_named(f,"ASCII85Decode") || p_named(f,"A85")) data=p_ascii(d,data,1,0);
        else if(p_named(f,"ASCIIHexDecode") || p_named(f,"AHx")) data=p_ascii(d,data,0,0);
        else if(p_named(f,"RunLengthDecode") || p_named(f,"RL")) data=p_ascii(d,data,0,1);
        else { p_error(d,"unsupported PDF text/object stream filter"); return (Str){0}; }
    }
    if(!d->stream_arena) { v->decoded=data;v->decoded_ready=1; }
    return data;
}
static Str p_page_stream(PDoc *d,PValue *v,Arena *arena) {
    Arena *saved;Str data;
    v=p_resolve(d,v);if(d->failed) return (Str){0};
    saved=d->stream_arena;d->stream_arena=arena;data=p_stream(d,v);d->stream_arena=saved;
    return data;
}
static int p_xref_grow(PDoc *d,size_t n) {
    PXref *entries; size_t cap=d->nxref?d->nxref:256;
    if(n>PDF_MAX_OBJECTS) return p_error(d,"PDF object count limit exceeded");
    if(n<=d->nxref) return 1;
    while(cap<n) cap=cap>PDF_MAX_OBJECTS/2?PDF_MAX_OBJECTS:cap*2;
    entries=realloc(d->xref,cap*sizeof(*entries)); if(!entries) return p_error(d,"out of memory reading PDF xref");
    memset(entries+d->nxref,0,(cap-d->nxref)*sizeof(*entries)); d->xref=entries;d->nxref=cap;return 1;
}
static PValue *p_resolve_impl(PDoc *d,PValue *v) {
    unsigned depth=0;
    while(v && v->kind==P_REF && !d->failed) {
        unsigned id=v->ref; PXref entry; PValue *resolved=NULL;
        if(++depth>PDF_MAX_DEPTH || id>=d->nxref) { p_error(d,"invalid or cyclic PDF reference"); return NULL; }
        entry=d->xref[id];
        if(!entry.present || !entry.type || entry.gen!=v->gen) return NULL;
        if(entry.loading) { p_error(d,"cyclic PDF object dependency"); return NULL; }
        if(entry.value) { v=entry.value;continue; }
        d->xref[id].loading=1;
        if(entry.type==1) resolved=p_indirect(d,entry.offset);
        else if(entry.type==2 && entry.offset<d->nxref) {
            PValue ref={0},*container; Str data; PLex l; size_t n,first,i,obj=0,off=0;
            ref.kind=P_REF;ref.ref=(unsigned)entry.offset;ref.gen=d->xref[entry.offset].gen;
            container=p_resolve(d,&ref); data=p_stream(d,container);
            n=p_size(p_field(d,container,"N"),0); first=p_size(p_field(d,container,"First"),SIZE_MAX);
            l=(PLex){d,&d->arena,data,0};
            if(entry.index>=n || first>data.n || n>PDF_MAX_OBJECTS || !container) p_error(d,"invalid PDF object stream");
            else {
                if(!container->object_count) {
                    container->object_ids=ds_alloc(&d->arena,n*sizeof(unsigned));container->object_offsets=ds_alloc(&d->arena,n*sizeof(size_t));
                    if(!container->object_ids || !container->object_offsets) { p_error(d,"out of memory indexing PDF object stream");return NULL; }
                    for(i=0;i<n;i++) {
                        if(!p_uint(&l,&obj) || !p_uint(&l,&off) || obj>=PDF_MAX_OBJECTS || off>data.n-first || l.pos>first) { p_error(d,"invalid PDF object stream index");break; }
                        container->object_ids[i]=(unsigned)obj;container->object_offsets[i]=off;
                    }
                    container->object_count=n;container->object_first=first;
                }
                obj=container->object_ids[entry.index];off=container->object_offsets[entry.index];
                if(!d->failed && obj==id && off<=data.n-first) { l.pos=first+off; resolved=p_value(&l,0); }
                else p_error(d,"invalid compressed PDF object offset");
            }
        }
        d->xref[id].loading=0; d->xref[id].value=resolved;
        if(!resolved) { p_error(d,"cannot resolve PDF object"); return NULL; }
        resolved->object_id=id;
        v=resolved;
    }
    return v;
}
static PValue *p_resolve(PDoc *d,PValue *v) {
    Arena *saved=d->stream_arena;PValue *resolved;
    if(d->resolve_depth>=PDF_MAX_DEPTH) { p_error(d,"PDF object dependency depth limit");return NULL; }
    /* Indirect objects, including strings in ObjStm, outlive page buffers. */
    d->resolve_depth++;d->stream_arena=NULL;resolved=p_resolve_impl(d,v);d->stream_arena=saved;d->resolve_depth--;
    return resolved;
}
static int p_xref(PDoc *d,size_t offset,unsigned depth,int hybrid) {
    PLex l={d,&d->arena,d->input,offset}; PValue *trailer=NULL; size_t prev;
    if(depth>128 || offset>=d->input.n) return p_error(d,"invalid PDF cross-reference chain");
    if(p_match(&l,"xref")) {
        for(;;) {
            size_t first,count,i;
            if(p_match(&l,"trailer")) break;
            if(!p_uint(&l,&first) || !p_uint(&l,&count) || first>PDF_MAX_OBJECTS || count>PDF_MAX_OBJECTS-first || !p_xref_grow(d,first+count)) return p_error(d,"invalid PDF xref subsection");
            for(i=0;i<count;i++) {
                size_t at,gen; unsigned type;
                if(!p_uint(&l,&at) || !p_uint(&l,&gen)) return p_error(d,"invalid PDF xref entry");
                p_skip(&l); if(l.pos==l.bytes.n) return p_error(d,"truncated PDF xref");
                type=(unsigned char)l.bytes.p[l.pos++];
                if((type!='n' && type!='f') || gen>65535) return p_error(d,"invalid PDF xref entry");
                if(!d->xref[first+i].present) d->xref[first+i]=(PXref){at,0,(unsigned)gen,(unsigned char)(type=='n'),1,0,NULL};
            }
        }
        trailer=p_value(&l,0);
        if(trailer) {
            size_t extra=p_size(p_get(trailer,"XRefStm"),0);
            if(extra && !p_xref(d,extra,depth+1,1)) return 0;
        }
    } else {
        PValue *w,*index; Str data; size_t widths[3],total=0,pos=0,i,j,size;
        trailer=p_indirect(d,offset);
        if(!p_named(p_get(trailer,"Type"),"XRef")) return p_error(d,"missing PDF cross-reference stream");
        w=p_get(trailer,"W"); index=p_get(trailer,"Index"); size=p_size(p_get(trailer,"Size"),0);
        if(!w || w->kind!=P_ARRAY || w->count!=3 || !size || !p_xref_grow(d,size)) return p_error(d,"invalid PDF xref stream dictionary");
        for(i=0;i<3;i++) { widths[i]=p_size(w->items[i],9); if(widths[i]>8) return p_error(d,"invalid PDF xref field width"); total+=widths[i]; }
        if(!total || (index && (index->kind!=P_ARRAY || index->count%2))) return p_error(d,"invalid PDF xref index");
        data=p_stream(d,trailer); if(d->failed) return 0;
        for(i=0;i<(index?index->count:2);i+=2) {
            size_t first=index?p_size(index->items[i],SIZE_MAX):0,count=index?p_size(index->items[i+1],SIZE_MAX):size;
            if(first>PDF_MAX_OBJECTS || count>PDF_MAX_OBJECTS-first || count>(data.n-pos)/total || !p_xref_grow(d,first+count)) return p_error(d,"truncated PDF xref stream");
            for(j=0;j<count;j++) {
                uint64_t fields[3]={widths[0]?0:1,0,0};size_t k,b;
                for(k=0;k<3;k++) for(b=0;b<widths[k];b++) fields[k]=(fields[k]<<8)|(unsigned char)data.p[pos++];
                if(fields[0]>2) continue;
                if(fields[1]>SIZE_MAX || fields[2]>UINT32_MAX) return p_error(d,"PDF xref entry overflow");
                if(!d->xref[first+j].present || (hybrid && !d->xref[first+j].type && fields[0]==2))
                    d->xref[first+j]=(PXref){(size_t)fields[1],fields[0]==2?(unsigned)fields[2]:0,fields[0]==2?0:(unsigned)fields[2],(unsigned char)fields[0],1,0,NULL};
            }
        }
    }
    if(!trailer || trailer->kind!=P_DICT) return p_error(d,"invalid PDF trailer");
    if(!d->root) d->root=p_get(trailer,"Root");
    if(!d->encrypt) d->encrypt=p_get(trailer,"Encrypt");
    if(!d->file_id.p) {
        PValue *ids=p_get(trailer,"ID");
        if(ids && ids->kind==P_ARRAY && ids->count && ids->items[0]->kind==P_STRING) d->file_id=ids->items[0]->str;
    }
    prev=p_size(p_get(trailer,"Prev"),0);
    if(prev && !hybrid && !p_xref(d,prev,depth+1,0)) return 0;
    return !d->failed;
}
static int p_xref_pointer(Str input,size_t offset) {
    PLex l={0};size_t first;l.bytes=input;l.pos=offset;if(offset>=input.n)return 0;p_skip(&l);
    if(input.n-l.pos>=4 && !memcmp(input.p+l.pos,"xref",4) && (input.n-l.pos==4 || p_delim((unsigned char)input.p[l.pos+4])))return 1;
    first=l.pos;while(l.pos<input.n && (unsigned)(input.p[l.pos]-'0')<10)l.pos++;if(l.pos==first)return 0;
    if(l.pos==input.n || !p_white((unsigned char)input.p[l.pos]))return 0;p_skip(&l);first=l.pos;
    while(l.pos<input.n && (unsigned)(input.p[l.pos]-'0')<10)l.pos++;if(l.pos==first)return 0;
    if(l.pos==input.n || !p_white((unsigned char)input.p[l.pos]))return 0;p_skip(&l);
    return input.n-l.pos>=3 && !memcmp(input.p+l.pos,"obj",3) && (input.n-l.pos==3 || p_delim((unsigned char)input.p[l.pos+3]));
}
static int p_linearized_xref(PDoc *d,size_t header,size_t *offset) {
    PLex l={d,&d->arena,d->input,header};size_t id,gen;PValue *dictionary;
    /* A damaged tail does not invalidate the independent front xref of an
     * unmodified linearized PDF. Require its declared complete file length;
     * appended revisions must never fall back silently to an older revision. */
    if(!p_uint(&l,&id) || !p_uint(&l,&gen) || !p_match(&l,"obj"))return 0;
    dictionary=p_value(&l,0);
    if(!dictionary || p_num(p_get(dictionary,"Linearized"),0)!=1 || p_size(p_get(dictionary,"L"),0)!=d->input.n || !p_match(&l,"endobj"))return 0;
    p_skip(&l);if(!p_xref_pointer(d->input,l.pos))return 0;*offset=l.pos;return 1;
}
#include "pdf_repair.h"
static int p_open(PDoc *d,Str input,doc2struct_error *error) {
    size_t i,offset=0,tail=0;int rebuilt=0,relocated=0; Str header=p_find((Str){input.p,input.n<1024?input.n:1024},"%PDF-");
    d->input=input;d->error=error;
    if(!d->pool) { d->local_pool.limit=DS_DEFAULT_CACHE_SIZE;d->pool=&d->local_pool; }
    d->arena.pool=d->pool;
    if(error) error->message[0]=0;
    if(!header.p) return p_error(d,"invalid PDF header");
    for(i=input.n;i>0;i--) if(input.n-(i-1)>=9 && !memcmp(input.p+i-1,"startxref",9)) {
        size_t pos=i+8,start;int valid=pos<input.n && p_white((unsigned char)input.p[pos]);
        tail=i-1;
        while(pos<input.n && p_white((unsigned char)input.p[pos]))pos++;start=pos;
        while(pos<input.n && (unsigned)(input.p[pos]-'0')<10) {
            unsigned digit=input.p[pos++]-'0';if(offset>(SIZE_MAX-digit)/10) { valid=0;break; }offset=offset*10+digit;
        }
        if(pos==start || (pos<input.n && !p_white((unsigned char)input.p[pos])))valid=0;
        if(!valid || !p_xref_pointer(input,offset))offset=0;break;
    }
    if(!offset && tail)relocated=p_tail_xref(input,tail,&offset);
    if(!offset)p_linearized_xref(d,(size_t)(header.p-input.p),&offset);
    if(!offset || d->failed || !p_xref(d,offset,0,0) || (relocated && !p_repaired_index_headers(d))) {
        if(!p_rebuild_xref(d))return 0;rebuilt=1;
    }
resolve_catalog:
    if(!d->crypt_ready && !p_crypt_open(d)) return 0;
    d->root=p_resolve(d,d->root);
    if((!d->root || d->root->kind!=P_DICT || d->failed) && !rebuilt) {
        if(!p_rebuild_xref(d))return 0;rebuilt=1;goto resolve_catalog;
    }
    if(!d->root || d->root->kind!=P_DICT) return p_error(d,"missing PDF document catalog");
    return !d->failed;
}

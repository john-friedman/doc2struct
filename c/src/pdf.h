#ifndef DS_PDF_H
#define DS_PDF_H
#include "doc2struct.h"
#include <math.h>
#if defined(_MSC_VER)
#define PDF_INLINE __forceinline
#elif defined(__GNUC__)
#define PDF_INLINE inline __attribute__((always_inline))
#else
#define PDF_INLINE inline
#endif

/* MSVC's fmin/fmax use out-of-line CRT calls. Keep the same NaN selection
 * in these hot geometry comparisons while allowing scalar SIMD instructions. */
static inline double pdf_min(double a,double b) { return a<b || isnan(b)?a:b; }
static inline double pdf_max(double a,double b) { return a>b || isnan(b)?a:b; }
typedef struct {
    Document *document;
    Arena scratch;
    ArenaPool pool;
    size_t block, line;
    int stream, soft_break, logical_cells;
    const Rules *rules;
    double origin_x;
    double region_width;
} PdfLayout;
typedef struct {
    size_t first, end;
    double left, right, y, font;
    int horizontal;
} PdfFragment;

static inline double pdf_glyph_gap(const doc2struct_pdf_glyph *a,const doc2struct_pdf_glyph *b) {
    if(a->dx>.9)return b->left-a->right;
    if(a->dx<-.9)return a->left-b->right;
    if(a->dy>.9)return b->top-a->bottom;
    return a->top-b->bottom;
}
static inline int pdf_same_line(const doc2struct_pdf_glyph *a,const doc2struct_pdf_glyph *b) {
    double dx=b->x-a->x,dy=b->y-a->y;
    return a->dx*b->dx+a->dy*b->dy>.98 &&
        fabs(dx*a->dy-dy*a->dx)<=.3*pdf_min(a->font,b->font) &&
        dx*a->dx+dy*a->dy>-.5*a->font;
}
static int pdf_fragment_by_y(const void *a,const void *b) {
    const PdfFragment *x=a,*y=b;
    if(x->y!=y->y)return x->y<y->y?-1:1;
    if(x->left!=y->left)return x->left<y->left?-1:1;
    return (x->first>y->first)-(x->first<y->first);
}
static int pdf_fragment_by_x(const void *a,const void *b) {
    const PdfFragment *x=a,*y=b;
    if(x->left!=y->left)return x->left<y->left?-1:1;
    return (x->first>y->first)-(x->first<y->first);
}
/* Both layouts use the same source fragments. Fine fragments stop at words
 * and font changes; default fragments retain a full text-object line. The
 * constant policy is specialized by each caller without a per-glyph callback. */
static PDF_INLINE int pdf_build_fragments(Arena *arena,const doc2struct_pdf_page *page,Vec *fragments,int fine) {
    const doc2struct_pdf_glyph *g=page->glyphs;size_t i=0;
    while(i<page->count) {
        size_t start=i++;PdfFragment *part=ds_push_uninit(arena,fragments,sizeof(*part));
        if(!part)return 0;
        *part=(PdfFragment){start,i,g[start].left,g[start].right,g[start].y,g[start].font,
            g[start].dx>.98 && fabs(g[start].dy)<.1};
        while(i<page->count && pdf_same_line(g+i-1,g+i) &&
              (!fine || (!g[i].space_before && fabs(g[i].font-g[i-1].font)<.1)) &&
              pdf_glyph_gap(g+i-1,g+i)<(fine?.55:1.5)*pdf_max(g[i-1].font,g[i].font)) {
            part->left=pdf_min(part->left,g[i].left);part->right=pdf_max(part->right,g[i].right);part->end=++i;
        }
    }
    return 1;
}
static inline size_t pdf_utf8(unsigned char *out,uint32_t cp) {
    if(cp<128) { out[0]=(unsigned char)cp;return 1; }
    if(cp<2048) { out[0]=(unsigned char)(192|(cp>>6));out[1]=(unsigned char)(128|(cp&63));return 2; }
    if(cp<65536) { out[0]=(unsigned char)(224|(cp>>12));out[1]=(unsigned char)(128|((cp>>6)&63));out[2]=(unsigned char)(128|(cp&63));return 3; }
    out[0]=(unsigned char)(240|(cp>>18));out[1]=(unsigned char)(128|((cp>>12)&63));out[2]=(unsigned char)(128|((cp>>6)&63));out[3]=(unsigned char)(128|(cp&63));return 4;
}
typedef struct { size_t first,end;double font;unsigned flags; } PdfTextRun;
typedef struct { size_t first,end;int space; } PdfTextSpan;
typedef struct {
    Arena *arena,*text_arena;
    Vec fragments,spans,runs,text;
    doc2struct_pdf_glyph previous;
    size_t count;
    int active;
} PdfTextPage;
int ds_pdf_layout_text(PdfLayout *,const doc2struct_pdf_page *,PdfTextPage *);
int ds_pdf_emit(PdfLayout *, const doc2struct_pdf_page *, PdfFragment,
                int table, size_t row, size_t col, size_t rowspan, size_t colspan, int leading_space);
int ds_pdf_layout(void *context, const doc2struct_pdf_page *page);
int ds_pdf_layout_experimental(void *context, const doc2struct_pdf_page *page);
int ds_pdf_extract(Str, doc2struct_pdf_page_sink, void *, doc2struct_error *, int, const PdfOptions *,ArenaPool *,PdfLayout *);
#endif

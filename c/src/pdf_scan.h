/* Bounded scanners for PDF syntax. No padded or over-readable input required. */
#ifndef DS_PDF_SCAN_H
#define DS_PDF_SCAN_H
#include "scan.h"

/* Only text-show operators or a Form XObject can append glyphs. A conservative
 * scan may match inside strings/comments, but never misses these operator bytes.
 * Returns bit 1 for text, bit 2 for XObject calls. Graphics-only pages need
 * no content interpreter when vector output is off. */
static inline int p_may_show_text(const char *p,size_t n) {
    size_t i=0;unsigned operators=0;
    for(;n-i>=16;i+=16) {
        unsigned mask;
#ifdef DS_SSE2
        __m128i v=_mm_loadu_si128((const __m128i *)(p+i));
        __m128i quotes=_mm_or_si128(_mm_cmpeq_epi8(v,_mm_set1_epi8('\'')),_mm_cmpeq_epi8(v,_mm_set1_epi8('"')));
        if(_mm_movemask_epi8(quotes)) return 1;
        mask=(unsigned)_mm_movemask_epi8(_mm_or_si128(_mm_cmpeq_epi8(v,_mm_set1_epi8('T')),_mm_cmpeq_epi8(v,_mm_set1_epi8('D'))));
#elif defined(DS_NEON)
        uint8x16_t v=vld1q_u8((const uint8_t *)p+i);
        uint8x16_t quotes=vorrq_u8(vceqq_u8(v,vdupq_n_u8('\'')),vceqq_u8(v,vdupq_n_u8('"')));
        if(ds_neon_mask(quotes)) return 1;
        uint8x16_t candidates=vorrq_u8(vceqq_u8(v,vdupq_n_u8('T')),vceqq_u8(v,vdupq_n_u8('D')));
        uint64_t bits=ds_neon_mask(candidates);mask=0;
        while(bits) { unsigned at=ds_neon_first(bits);mask|=1u<<at;bits&=~(UINT64_C(15)<<(at*4)); }
#else
        break;
#endif
        while(mask) {
            unsigned at;
#ifdef DS_SSE2
            at=ds_first_bit(mask);
#else
            for(at=0;!(mask&(1u<<at));at++);
#endif
            size_t pos=i+at;
            if(pos+1<n) { if(p[pos]=='T' && (p[pos+1]=='j'||p[pos+1]=='J')) return 1;
                if(p[pos]=='D'&&p[pos+1]=='o') operators=2; }
            mask&=mask-1;
        }
    }
    for(;i<n;i++) {
        if(p[i]=='\'' || p[i]=='"') return 1;
        if(i+1<n) { if(p[i]=='T'&&(p[i+1]=='j'||p[i+1]=='J')) return 1;
            if(p[i]=='D'&&p[i+1]=='o') operators=2; }
    }
    return (int)operators;
}

static inline size_t p_literal_span(const char *p,size_t n) {
    size_t i=0;
    for(;n-i>=16;i+=16) {
#ifdef DS_SSE2
        __m128i v=_mm_loadu_si128((const __m128i *)(p+i));
        __m128i stop=_mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(v,_mm_set1_epi8('(')),_mm_cmpeq_epi8(v,_mm_set1_epi8(')'))),
            _mm_or_si128(_mm_cmpeq_epi8(v,_mm_set1_epi8('\\')),_mm_cmpeq_epi8(v,_mm_set1_epi8('\r'))));
        unsigned mask=(unsigned)_mm_movemask_epi8(stop);
        if(mask) return i+ds_first_bit(mask);
#elif defined(DS_NEON)
        uint8x16_t v=vld1q_u8((const uint8_t *)p+i);
        uint8x16_t stop=vorrq_u8(vorrq_u8(vceqq_u8(v,vdupq_n_u8('(')),vceqq_u8(v,vdupq_n_u8(')'))),
            vorrq_u8(vceqq_u8(v,vdupq_n_u8('\\')),vceqq_u8(v,vdupq_n_u8('\r'))));
        uint64_t mask=ds_neon_mask(stop);
        if(mask) return i+ds_neon_first(mask);
#else
        break;
#endif
    }
    for(;i<n;i++) if(p[i]=='(' || p[i]==')' || p[i]=='\\' || p[i]=='\r') break;
    return i;
}
/* Decode sixteen contiguous ASCII hex digits to eight bytes. Whitespace and
 * partial blocks go through the scalar decoder, with identical validation. */
static inline int p_hex_block(const char *input,unsigned char *output) {
#ifdef DS_SSE2
    __m128i v=_mm_loadu_si128((const __m128i *)input),lower=_mm_or_si128(v,_mm_set1_epi8(32));
    __m128i digit=_mm_and_si128(_mm_cmpgt_epi8(v,_mm_set1_epi8('0'-1)),_mm_cmpgt_epi8(_mm_set1_epi8('9'+1),v));
    __m128i alpha=_mm_and_si128(_mm_cmpgt_epi8(lower,_mm_set1_epi8('a'-1)),_mm_cmpgt_epi8(_mm_set1_epi8('f'+1),lower));
    __m128i values,pairs;
    if((unsigned)_mm_movemask_epi8(_mm_or_si128(digit,alpha))!=65535) return 0;
    values=_mm_or_si128(_mm_and_si128(digit,_mm_sub_epi8(v,_mm_set1_epi8('0'))),
        _mm_and_si128(alpha,_mm_sub_epi8(lower,_mm_set1_epi8('a'-10))));
    pairs=_mm_and_si128(_mm_or_si128(_mm_slli_epi16(values,4),_mm_srli_epi16(values,8)),_mm_set1_epi16(255));
    _mm_storel_epi64((__m128i *)output,_mm_packus_epi16(pairs,_mm_setzero_si128()));
    return 1;
#elif defined(DS_NEON)
    uint8x16_t v=vld1q_u8((const uint8_t *)input),lower=vorrq_u8(v,vdupq_n_u8(32));
    uint8x16_t digit=vandq_u8(vcgeq_u8(v,vdupq_n_u8('0')),vcleq_u8(v,vdupq_n_u8('9')));
    uint8x16_t alpha=vandq_u8(vcgeq_u8(lower,vdupq_n_u8('a')),vcleq_u8(lower,vdupq_n_u8('f')));
    uint8x16_t values;
    uint16x8_t pairs;
    if(ds_neon_mask(vorrq_u8(digit,alpha))!=UINT64_MAX) return 0;
    values=vorrq_u8(vandq_u8(digit,vsubq_u8(v,vdupq_n_u8('0'))),vandq_u8(alpha,vsubq_u8(lower,vdupq_n_u8('a'-10))));
    pairs=vreinterpretq_u16_u8(values);
    vst1_u8(output,vmovn_u16(vorrq_u16(vshlq_n_u16(pairs,4),vshrq_n_u16(pairs,8))));
    return 1;
#else
    (void)input;(void)output;return 0;
#endif
}
#endif

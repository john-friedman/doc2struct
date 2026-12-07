/* Finite glyph bounds, in two independent double lanes. Operand order and
 * tie selection match the scalar path; floating-point sums are not regrouped. */
#ifndef DS_PDF_TEXT_BOUNDS_H
#define DS_PDF_TEXT_BOUNDS_H
#if defined(DS_SSE2)
typedef struct { __m128d lt,rb; } PInkBounds;
static inline int p_ink_origin_bounded(double e,double f) {
    __m128d origin=_mm_set_pd(f,e),absolute=_mm_andnot_pd(_mm_set1_pd(-0.0),origin);
    return _mm_movemask_pd(_mm_cmple_pd(absolute,_mm_set1_pd(1e100)))==3;
}
static inline PInkBounds p_ink_bounds(const double box[4],double e,double f) {
    __m128d origin=_mm_set_pd(f,e);PInkBounds bounds;
    bounds.lt=_mm_add_pd(_mm_loadu_pd(box),origin);bounds.rb=_mm_add_pd(_mm_loadu_pd(box+2),origin);return bounds;
}
static inline void p_ink_bounds_merge(PInkBounds *all,PInkBounds value) {
    all->lt=_mm_min_pd(all->lt,value.lt);all->rb=_mm_max_pd(all->rb,value.rb);
}
static inline double p_ink_bounds_left(PInkBounds b) { return _mm_cvtsd_f64(b.lt); }
static inline double p_ink_bounds_right(PInkBounds b) { return _mm_cvtsd_f64(b.rb); }
static inline void p_ink_bounds_store(double box[4],PInkBounds b) { _mm_storeu_pd(box,b.lt);_mm_storeu_pd(box+2,b.rb); }
#elif defined(DS_NEON)
typedef struct { float64x2_t lt,rb; } PInkBounds;
static inline int p_ink_origin_bounded(double e,double f) {
    double values[2]={e,f};uint64x2_t valid=vcleq_f64(vabsq_f64(vld1q_f64(values)),vdupq_n_f64(1e100));
    return vgetq_lane_u64(valid,0) && vgetq_lane_u64(valid,1);
}
static inline PInkBounds p_ink_bounds(const double box[4],double e,double f) {
    double values[2]={e,f};float64x2_t origin=vld1q_f64(values);PInkBounds bounds;
    bounds.lt=vaddq_f64(vld1q_f64(box),origin);bounds.rb=vaddq_f64(vld1q_f64(box+2),origin);return bounds;
}
static inline void p_ink_bounds_merge(PInkBounds *all,PInkBounds value) {
    all->lt=vbslq_f64(vcltq_f64(all->lt,value.lt),all->lt,value.lt);
    all->rb=vbslq_f64(vcgtq_f64(all->rb,value.rb),all->rb,value.rb);
}
static inline double p_ink_bounds_left(PInkBounds b) { return vgetq_lane_f64(b.lt,0); }
static inline double p_ink_bounds_right(PInkBounds b) { return vgetq_lane_f64(b.rb,0); }
static inline void p_ink_bounds_store(double box[4],PInkBounds b) { vst1q_f64(box,b.lt);vst1q_f64(box+2,b.rb); }
#else
typedef struct { double box[4]; } PInkBounds;
static inline int p_ink_origin_bounded(double e,double f) { return fabs(e)<=1e100 && fabs(f)<=1e100; }
static inline PInkBounds p_ink_bounds(const double box[4],double e,double f) {
    PInkBounds b={{box[0]+e,box[1]+f,box[2]+e,box[3]+f}};return b;
}
static inline void p_ink_bounds_merge(PInkBounds *all,PInkBounds b) {
    all->box[0]=pdf_min(all->box[0],b.box[0]);all->box[1]=pdf_min(all->box[1],b.box[1]);
    all->box[2]=pdf_max(all->box[2],b.box[2]);all->box[3]=pdf_max(all->box[3],b.box[3]);
}
static inline double p_ink_bounds_left(PInkBounds b) { return b.box[0]; }
static inline double p_ink_bounds_right(PInkBounds b) { return b.box[2]; }
static inline void p_ink_bounds_store(double box[4],PInkBounds b) { memcpy(box,b.box,sizeof(b.box)); }
#endif
#endif

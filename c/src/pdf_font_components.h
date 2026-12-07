/* A composite font glyph retains explicit references to its base and accent.
 * Decode those references before asking a whole-glyph silhouette classifier.
 * Results using inferred child labels remain inferred, never source metadata. */
#include "pdf_font_composition.h"
static uint32_t font_compose(uint32_t first,uint32_t second) {
    size_t lo=0,hi=sizeof(font_compositions)/sizeof(*font_compositions);
    while(lo<hi) {
        size_t mid=lo+(hi-lo)/2;const FontComposition *entry=font_compositions+mid;
        if(entry->first<first || (entry->first==first && entry->second<second))lo=mid+1;else hi=mid;
    }
    return lo<sizeof(font_compositions)/sizeof(*font_compositions) && font_compositions[lo].first==first && font_compositions[lo].second==second?font_compositions[lo].result:0;
}
static uint32_t font_spacing_accent(uint32_t cp) {
    if(cp>=0x300 && cp<=0x36f)return cp;
    switch(cp) {
    case 0x60:case 0x2cb:return 0x300;
    case 0xb4:case 0x2ca:return 0x301;
    case 0x5e:case 0x2c6:return 0x302;
    case 0x7e:case 0x2dc:return 0x303;
    case 0xaf:case 0x2c9:return 0x304;
    case 0x2d8:return 0x306;case 0x2d9:return 0x307;case 0xa8:return 0x308;
    case 0x2da:return 0x30a;case 0x2dd:return 0x30b;case 0x2c7:return 0x30c;
    case 0xb8:return 0x327;case 0x2db:return 0x328;default:return 0;
    }
}
static uint32_t font_oblique_accent(const FontShapePath *path) {
    double p[4][2],bottom=1e100,top=-1e100,low[2]={1e100,-1e100},high[2]={1e100,-1e100};size_t n=path->count,i;unsigned horizontal=0;
    if(path->overflow || path->contours!=1 || n<4 || n>5)return 0;
    if(n==5 && fabs(path->points[0][0]-path->points[4][0])<1e-9 && fabs(path->points[0][1]-path->points[4][1])<1e-9)n--;
    if(n!=4)return 0;memcpy(p,path->points,sizeof(p));
    /* Font designers taper the two ends independently; their sides need not
     * be parallel. Two horizontal ends with disjoint horizontal extents
     * establish the stroke's orientation without a shape-distance threshold. */
    for(i=0;i<4;i++) { bottom=pdf_min(bottom,p[i][1]);top=pdf_max(top,p[i][1]);if(fabs(p[i][1]-p[(i+1)%4][1])<1e-9)horizontal++; }
    if(horizontal!=2 || top<=bottom)return 0;
    for(i=0;i<4;i++) {
        double *range=fabs(p[i][1]-bottom)<1e-9?low:fabs(p[i][1]-top)<1e-9?high:NULL;
        if(!range)return 0;range[0]=pdf_min(range[0],p[i][0]);range[1]=pdf_max(range[1],p[i][0]);
    }
    if(low[0]>=low[1] || high[0]>=high[1])return 0;
    return high[0]>low[1]?0x301:high[1]<low[0]?0x300:0;
}
static FONT_NOINLINE uint32_t p_program_oblique_accent(PDoc *doc,PFontProgram *program,size_t gid) {
    FontShapePath path;
    return p_program_glyph(doc,program,gid,&path)?font_oblique_accent(&path):0;
}
static FONT_NOINLINE FontLabel p_program_raised_component(PDoc *doc,PFont *font,const FontComponent *component) {
    PFontGlyph *glyph=p_program_glyph(doc,font->program,component->gid,NULL);FontShapePath path;FontShape shape;FontShapeMatch match;double height,shift,cap,scale;
    if(!glyph || !glyph->has_signature)return (FontLabel){0};height=glyph->signature.f[3]-glyph->signature.f[1];
    shift=component->y/(double)font->program->face.outlines.units;
    if(height<=0 || shift<height)return (FontLabel){0};
    cap=p_num(p_field(doc,font->descriptor,"CapHeight"),0)/1000.;if(cap<=0)cap=font->ascent/1000.;if(cap<=0 || height>=cap)return (FontLabel){0};
    if(!p_program_glyph(doc,font->program,component->gid,&path) || !font_shape_finish(&path,glyph->signature.f,glyph->advance,&shape))return (FontLabel){0};
    /* Normalize a separately designed superior glyph to the font's declared
     * capital height. The component's explicit vertical placement supplies
     * the size hypothesis; the normal ambiguity/confidence checks still apply. */
    scale=cap/height;shape.width*=scale;shape.height*=scale;shape.bottom*=scale;shape.top*=scale;shape.advance*=scale;
    match=font_shape_match(&shape,0);
    if(p_font_ascii_alnum(match.unicode) && font_shape_confident(match))return (FontLabel){match.unicode,{0}};
    { FontShapeMatch info;FontLabel superior=p_substitute_label(doc,p_latin_substitute_index(doc,font),&shape,1,&info);uint32_t cp=superior.scalar;
      /* A superior encoded in the standard font program corroborates the
       * component's explicit raised placement. Use the normal standard-font
       * confidence limits; do not broaden the generic symbol classifier. */
      if((cp==0xb9 || cp==0xb2 || cp==0xb3 || cp==0x2070 || (cp>=0x2074 && cp<=0x2079)) && info.score<.25 && info.margin>=.04)return superior;
    }return (FontLabel){0};
}

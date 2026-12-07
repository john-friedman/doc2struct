/* Reverse OpenType substitutions for text extraction. Glyph substitution is
 * font metadata: an unambiguously labelled input sequence also labels its
 * substitute. Keep these labels apart from approximate outline recovery.
 * Lookup types 1, 3, 4, 7 and 8 need no shaping/rasterization dependency.
 * Multiple-output substitutions cannot label each output independently. */
typedef struct FontGsubEdge FontGsubEdge;
struct FontGsubEdge { FontGsubEdge *next;unsigned count;uint16_t input[]; };
struct FontGsub { FontGsubEdge **edges;FontLabel *labels;unsigned char *state;size_t budget; };

static Str font_gsub_slice(Str table,size_t offset,size_t minimum) {
    if(offset>table.n || minimum>table.n-offset)return (Str){0};return (Str){table.p+offset,table.n-offset};
}
static unsigned font_gsub_u16(Str s,size_t at) { return font_u16((const unsigned char *)s.p+at); }
static unsigned font_gsub_coverage(Str table,unsigned index) {
    unsigned format,count,i;if(table.n<4)return 0;format=font_gsub_u16(table,0);count=font_gsub_u16(table,2);
    if(format==1) {
        if(count>(table.n-4)/2 || index>=count)return 0;return font_gsub_u16(table,4+2*(size_t)index);
    }
    if(format==2) {
        if(count>(table.n-4)/6)return 0;
        for(i=0;i<count;i++) {
            unsigned first=font_gsub_u16(table,4+6*(size_t)i),last=font_gsub_u16(table,6+6*(size_t)i),start=font_gsub_u16(table,8+6*(size_t)i);
            if(first<=last && index>=start && index-start<=last-first)return first+index-start;
        }
    }return 0;
}
static int font_gsub_edge(FontFace *face,FontGsub *gsub,unsigned output,const uint16_t *input,unsigned count) {
    FontGsubEdge *edge;unsigned i;
    if(!output || output>=face->count || !count || count>64)return 1;
    for(i=0;i<count;i++)if(!input[i] || input[i]>=face->count)return 1;
    if(!gsub->budget)return 0;gsub->budget--;
    edge=ds_alloc_uninit(face->arena,sizeof(*edge)+count*sizeof(uint16_t));if(!edge)return 0;
    edge->next=gsub->edges[output];edge->count=count;memcpy(edge->input,input,count*sizeof(uint16_t));gsub->edges[output]=edge;return 1;
}
static int font_gsub_subtable(FontFace *face,FontGsub *gsub,unsigned type,Str table,unsigned depth) {
    unsigned format,count,i;Str coverage;if(table.n<6 || depth>1)return 1;
    format=font_gsub_u16(table,0);
    if(type==7 && format==1 && table.n>=8) {
        unsigned child=font_gsub_u16(table,2);size_t offset=font_u32((const unsigned char *)table.p+4);
        if(child==7 || !offset)return 1;return font_gsub_subtable(face,gsub,child,font_gsub_slice(table,offset,6),depth+1);
    }
    coverage=font_gsub_slice(table,font_gsub_u16(table,2),4);if(!coverage.p)return 1;
    if(type==1 && format==1) {
        unsigned delta=font_gsub_u16(table,4);
        for(i=0;i<face->count && gsub->budget;i++) {
            uint16_t input=(uint16_t)font_gsub_coverage(coverage,i);if(!input)break;
            if(!font_gsub_edge(face,gsub,(input+delta)&65535,&input,1))return 0;
        }return gsub->budget!=0;
    }
    if(type==8 && format==1) {
        size_t at=4,j;unsigned n;
        for(j=0;j<2;j++) { if(at>table.n || table.n-at<2)return 1;n=font_gsub_u16(table,at);at+=2;if(n>(table.n-at)/2)return 1;at+=2*(size_t)n; }
        if(table.n-at<2)return 1;count=font_gsub_u16(table,at);at+=2;if(count>(table.n-at)/2)return 1;
        for(i=0;i<count;i++) { uint16_t input=(uint16_t)font_gsub_coverage(coverage,i);if(!font_gsub_edge(face,gsub,font_gsub_u16(table,at+2*(size_t)i),&input,1))return 0; }return 1;
    }
    count=font_gsub_u16(table,4);if(count>(table.n-6)/2)return 1;
    if(type==1 && format==2) {
        for(i=0;i<count;i++) { uint16_t input=(uint16_t)font_gsub_coverage(coverage,i);if(!font_gsub_edge(face,gsub,font_gsub_u16(table,6+2*(size_t)i),&input,1))return 0; }
    } else if((type==3 || type==4) && format==1)for(i=0;i<count;i++) {
        uint16_t first=(uint16_t)font_gsub_coverage(coverage,i);Str set=font_gsub_slice(table,font_gsub_u16(table,6+2*(size_t)i),2);unsigned j,n;
        if(!first || !set.p)continue;n=font_gsub_u16(set,0);if(n>(set.n-2)/2)continue;
        for(j=0;j<n;j++) {
            unsigned value=font_gsub_u16(set,2+2*(size_t)j);
            if(type==3) { if(!font_gsub_edge(face,gsub,value,&first,1))return 0; }
            else {
                Str lig=font_gsub_slice(set,value,4);uint16_t input[64];unsigned k,components;
                if(!lig.p)continue;components=font_gsub_u16(lig,2);if(!components || components>64 || components-1>(lig.n-4)/2)continue;
                input[0]=first;for(k=1;k<components;k++)input[k]=(uint16_t)font_gsub_u16(lig,2+2*(size_t)k);
                if(!font_gsub_edge(face,gsub,font_gsub_u16(lig,0),input,components))return 0;
            }
        }
    }return 1;
}
static int font_gsub_open(FontFace *face) {
    size_t bytes=0,i,j;const unsigned char *p=font_table((const unsigned char *)face->data.p,face->data.n,"GSUB",&bytes);Str table,list;FontGsub *gsub;unsigned count;
    if(!p || bytes<10 || font_u16(p)!=1)return 1;table=(Str){(const char *)p,bytes};list=font_gsub_slice(table,font_u16(p+8),2);if(!list.p)return 1;
    count=font_gsub_u16(list,0);if(count>(list.n-2)/2)return 1;
    gsub=ds_alloc(face->arena,sizeof(*gsub));if(!gsub)return 0;gsub->budget=262144;
    gsub->edges=ds_alloc(face->arena,face->count*sizeof(*gsub->edges));gsub->labels=ds_alloc(face->arena,face->count*sizeof(*gsub->labels));gsub->state=ds_alloc(face->arena,face->count);
    if(!gsub->edges || !gsub->labels || !gsub->state)return 0;
    for(i=0;i<count;i++) {
        Str lookup=font_gsub_slice(list,font_gsub_u16(list,2+2*i),6);unsigned type,n;
        if(!lookup.p)continue;type=font_gsub_u16(lookup,0);n=font_gsub_u16(lookup,4);if(n>(lookup.n-6)/2)continue;
        if(type!=1 && type!=3 && type!=4 && type!=7 && type!=8)continue;
        for(j=0;j<n;j++)if(!font_gsub_subtable(face,gsub,type,font_gsub_slice(lookup,font_gsub_u16(lookup,6+2*j),6),0))return !face->arena->error[0];
    }
    face->gsub=gsub;return 1;
}
static FontLabel font_gsub_resolve(const FontFace *face,size_t gid,unsigned depth) {
    FontGsub *gsub=face->gsub;FontGsubEdge *edge;FontLabel result={0};int incomplete=0;
    if(gid>=face->count || depth>32)return result;
    { FontLabel known={face->unicode[gid],face->texts?face->texts[gid]:(Str){0}};if(font_label_textual(known))return known; }
    if(!gsub || gsub->state[gid]==1 || gsub->state[gid]==3)return result;
    if(gsub->state[gid]==2)return gsub->labels[gid];gsub->state[gid]=1;
    for(edge=gsub->edges[gid];edge;edge=edge->next) {
        unsigned char bytes[512];size_t used=0;unsigned i;int valid=1;
        for(i=0;i<edge->count;i++) {
            FontLabel component=font_gsub_resolve(face,edge->input[i],depth+1);unsigned char scratch[512];Str text=font_label_bytes(component,scratch);
            if(!font_label_textual(component) || !text.n || text.n>sizeof(bytes)-used) { valid=0;break; }
            memcpy(bytes+used,text.p,text.n);used+=text.n;
        }
        if(!valid) { incomplete=1;continue; }
        { FontLabel label={0};Str text={(const char *)bytes,used};unsigned char scratch[512];
          if(result.scalar || result.text.p) { if(!ds_eq(font_label_bytes(result,scratch),text)) { incomplete=1;break; }continue; }
          if(used==2)label.scalar=font_u16(bytes);
          else label.text=ds_copy(face->arena,text);
          if(!label.scalar && !label.text.p) { incomplete=1;break; }result=label;
        }
    }
    if(incomplete)result=(FontLabel){0};gsub->state[gid]=result.scalar || result.text.p?2:3;gsub->labels[gid]=result;return result;
}
static FontLabel font_gsub_label(const FontFace *face,size_t gid) { return font_gsub_resolve(face,gid,0); }

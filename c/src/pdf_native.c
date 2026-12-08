#include "pdf.h"
#include "miniz.h"
#include "libdeflate.h"
#include "aes.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef DS_UPSTREAM_FONTS
#include "pdf_upstream_api.h"
#endif
#include "pdf_objects.h"
#include "pdf_crypto.h"
#include "pdf_fonts.h"
#include "pdf_content.h"
#include "pdf_layers.h"
#include "pdf_text_cleanup.h"
#include "pdf_decorations.h"

static PValue *p_inherited(PDoc *d,PValue *page,const char *name) {
    unsigned depth=0;PValue *value;
    while(page && depth++<PDF_MAX_DEPTH) {
        value=p_field(d,page,name);if(value && value->kind!=P_NULL) return value;
        page=p_field(d,page,"Parent");
    }
    return NULL;
}
static int p_discover_font_resources(PDoc *,PValue *,unsigned);
static int p_discover_font(PDoc *doc,PValue *value,unsigned depth,int nested) {
    PValue *font=p_optional_font_object(doc,value,NULL),**entry;unsigned char bytes[1+sizeof(font)];Str key;
    if(!font)return !doc->failed;
    bytes[0]='F';memcpy(bytes+1,&font,sizeof(font));key=(Str){(const char *)bytes,sizeof(bytes)};
    if(ds_map_get(&doc->font_source_seen,key))return nested?p_discover_font_resources(doc,p_get(font,"Resources"),depth+1):1;
    key=ds_copy(&doc->arena,key);
    if(!key.p || !ds_map_put(&doc->arena,&doc->font_source_seen,key,font))return p_error(doc,"out of memory discovering font objects");
    entry=ds_push_uninit(&doc->arena,&doc->font_sources,sizeof(*entry));
    if(!entry)return p_error(doc,"out of memory discovering fonts");*entry=font;
    return nested?p_discover_font_resources(doc,p_get(font,"Resources"),depth+1):1;
}
static int p_discover_font_resources(PDoc *doc,PValue *resources,unsigned depth) {
    PValue *fonts,*objects,*states;size_t i;Str key;
    if(depth>PDF_MAX_DEPTH)return 1;resources=p_optional_font_object(doc,resources,NULL);
    if(!resources || resources->kind!=P_DICT)return !doc->failed;
    key=(Str){(const char *)&resources,sizeof(resources)};
    if(ds_map_get(&doc->font_source_seen,key))return 1;key=ds_copy(&doc->arena,key);
    if(!key.p || !ds_map_put(&doc->arena,&doc->font_source_seen,key,resources))return p_error(doc,"out of memory discovering font resources");
    fonts=p_optional_font_object(doc,p_get(resources,"Font"),NULL);
    if(fonts && fonts->kind==P_DICT)for(i=0;i<fonts->count;i++) {
        if(!p_discover_font(doc,fonts->pairs[i].value,depth,1))return 0;
    }
    states=p_optional_font_object(doc,p_get(resources,"ExtGState"),NULL);
    if(states && states->kind==P_DICT)for(i=0;i<states->count;i++) {
        PValue *state=p_optional_font_object(doc,states->pairs[i].value,NULL),*font;
        font=state?p_optional_font_object(doc,p_get(state,"Font"),NULL):NULL;
        if(font && font->kind==P_ARRAY && font->count) {
            if(!p_discover_font(doc,font->items[0],depth,0))return 0;
        }
    }
    objects=p_optional_font_object(doc,p_get(resources,"XObject"),NULL);
    if(objects && objects->kind==P_DICT)for(i=0;i<objects->count;i++) {
        PValue *object=p_optional_font_object(doc,objects->pairs[i].value,NULL);
        if(object && p_named(p_get(object,"Subtype"),"Form") && !p_discover_font_resources(doc,p_get(object,"Resources"),depth+1))return 0;
    }
    return !doc->failed;
}
static int p_discover_font_pages(PDoc *doc,PValue *node,unsigned depth) {
    PValue *kids;size_t i;unsigned char bytes[1+sizeof(node)];Str key;
    if(depth>PDF_MAX_DEPTH)return 1;node=p_optional_font_object(doc,node,NULL);
    if(!node || node->kind!=P_DICT)return !doc->failed;
    bytes[0]='P';memcpy(bytes+1,&node,sizeof(node));key=(Str){(const char *)bytes,sizeof(bytes)};
    if(ds_map_get(&doc->font_source_seen,key))return 1;key=ds_copy(&doc->arena,key);
    if(!key.p || !ds_map_put(&doc->arena,&doc->font_source_seen,key,node))return p_error(doc,"out of memory discovering font pages");
    if(!p_discover_font_resources(doc,p_get(node,"Resources"),0))return 0;
    kids=p_optional_font_object(doc,p_get(node,"Kids"),NULL);
    if(kids && kids->kind==P_ARRAY)for(i=0;i<kids->count;i++)if(!p_discover_font_pages(doc,kids->items[i],depth+1))return 0;
    return !doc->failed;
}
static int p_discover_fonts(PDoc *doc) {
    if(doc->fonts_discovered)return 1;doc->fonts_discovered=1;
    return p_discover_font_pages(doc,p_get(doc->root,"Pages"),0);
}
static int p_resources_show_text(PPage *,PValue *,unsigned);
static int p_form_shows_text(PPage *p,PValue *object,PValue *inherited,unsigned depth) {
    PValue *resources=p_field(p->doc,object,"Resources"),*key[2];Str lookup,data;int *status,operators,result;
    if(depth>=PDF_MAX_DEPTH || p->doc->failed) return 1;
    if(!resources) resources=inherited;
    key[0]=object;key[1]=resources;lookup=(Str){(char *)key,sizeof(key)};
    status=ds_map_get(&p->doc->form_text,lookup);
    if(status) return *status!=1; /* In-progress cycles conservatively require interpretation. */
    status=ds_alloc(&p->doc->arena,sizeof(*status));lookup=ds_copy(&p->doc->arena,lookup);
    if(!status || !lookup.p || !ds_map_put(&p->doc->arena,&p->doc->form_text,lookup,status)) {
        p_error(p->doc,"out of memory indexing PDF forms");return 1;
    }
    *status=2;data=p_content_stream(p,object);if(p->doc->failed) return 1;
    operators=p_may_show_text(data.p,data.n);
    result=(operators&1) || ((operators&2)&&p_resources_show_text(p,resources,depth+1));
    *status=result?3:1;return result;
}
static int p_resources_show_text(PPage *p,PValue *resources,unsigned depth) {
    PValue *objects=p_field(p->doc,resources,"XObject");size_t i;
    if(depth>=PDF_MAX_DEPTH || p->doc->failed) return 1;
    if(objects && objects->kind==P_DICT) for(i=0;i<objects->count;i++) {
        PValue *object=p_resolve(p->doc,objects->pairs[i].value);
        if(!object || (p_named(p_field(p->doc,object,"Subtype"),"Form") && p_form_shows_text(p,object,resources,depth))) return 1;
    }
    return p->doc->failed?1:0;
}
static int p_has_forms(PPage *p) {
    if(p->forms_checked) return p->has_forms;
    p->forms_checked=1;p->has_forms=p_resources_show_text(p,p->resources,0);
    return p->has_forms;
}
static Str p_contents(PPage *p,PValue *value) {
    PDoc *d=p->doc;Str data={0};size_t i,total=0,pos=0;char *out;Str *parts;int may_text=0;unsigned last=0;
    value=p_resolve(d,value);if(!value || value->kind==P_NULL) return (Str){"",0};
    if(value->kind!=P_ARRAY) return p_content_stream(p,value);
    if(value->count==1) return p_content_stream(p,value->items[0]);
    if(value->count>PDF_MAX_OBJECTS || value->count>SIZE_MAX/sizeof(*parts)) { p_error(d,"PDF content stream count limit");return data; }
    parts=ds_alloc(&p->arena,value->count*sizeof(*parts));if(!parts) return data;
    for(i=0;i<value->count;i++) {
        parts[i]=p_content_stream(p,value->items[i]);if(d->failed) return data;
        if(parts[i].n>PDF_MAX_STREAM-total) { p_error(d,"PDF page content size limit");return data; }total+=parts[i].n;
        if(!p->vectors && !(may_text&1) && parts[i].n) {
            unsigned first=(unsigned char)parts[i].p[0];
            may_text|=p_may_show_text(parts[i].p,parts[i].n);
            if(last=='T'&&(first=='j'||first=='J')) may_text|=1;
            if(last=='D'&&first=='o') may_text|=2;
            last=(unsigned char)parts[i].p[parts[i].n-1];
        }
    }
    if(!p->vectors && !(may_text&1) && (!(may_text&2) || !p_has_forms(p))) return (Str){"",0};
    out=ds_alloc_uninit(&p->arena,total?total:1);if(!out) return data;
    for(i=0;i<value->count;i++) { if(parts[i].n) memcpy(out+pos,parts[i].p,parts[i].n);pos+=parts[i].n; }
    return (Str){out,total};
}
static int p_annotations(PPage *p) {
    PValue *annots=p_field(p->doc,p->page,"Annots");size_t i,j,k;
    if(!annots || annots->kind!=P_ARRAY) return !p->doc->failed;
    for(i=0;i<annots->count;i++) {
        PValue *annot=p_resolve(p->doc,annots->items[i]),*type=p_field(p->doc,annot,"Subtype"),*quads;
        unsigned flag=p_named(type,"Underline")?UNDERLINE:p_named(type,"StrikeOut")?STRIKETHROUGH:0;
        if(!flag) continue;
        quads=p_field(p->doc,annot,"QuadPoints");if(!quads || quads->kind!=P_ARRAY) continue;
        for(j=0;j+7<quads->count;j+=8) {
            double l=1e30,r=-1e30,t=1e30,b=-1e30;
            for(k=0;k<4;k++) { double x,y;p_point(p->display,p_num(quads->items[j+2*k],0),p_num(quads->items[j+2*k+1],0),&x,&y);l=pdf_min(l,x);r=pdf_max(r,x);t=pdf_min(t,y);b=pdf_max(b,y); }
            for(k=0;k<p->view.count;k++) {
                doc2struct_pdf_glyph *g=(doc2struct_pdf_glyph *)p->view.glyphs+k;
                if(pdf_min(r,g->right)-pdf_max(l,g->left)>=.5*(g->right-g->left) && pdf_min(b,g->bottom)>pdf_max(t,g->top)) g->flags|=flag;
            }
        }
    }
    return !p->doc->failed;
}
static int p_page(PDoc *d,PValue *page,size_t index,doc2struct_pdf_page_sink sink,void *context,int vectors,const PdfOptions *options) {
    PPage p={0};PFrame frame={0};PValue *box,*media;double x0,y0,x1,y1,w,h,unit;int rotation,ok=0;Str data;
    p.doc=d;p.page=page;p.options=options;p.vectors=vectors || (options && options->detect_decorations);p.arena.pool=d->pool;
    if(d->text_layout) {
        p.text=&p.text_storage;p.text->arena=p.text->text_arena=&p.arena;
    }
    media=p_inherited(d,page,"MediaBox");box=p_inherited(d,page,"CropBox");if(!box) box=media;
    if(!box || box->kind!=P_ARRAY || box->count!=4) return p_error(d,"missing PDF page bounds");
    x0=p_num(box->items[0],0);y0=p_num(box->items[1],0);x1=p_num(box->items[2],0);y1=p_num(box->items[3],0);
    if(x1<x0) { double temp=x0;x0=x1;x1=temp; }if(y1<y0) { double temp=y0;y0=y1;y1=temp; }
    if(media && media->kind==P_ARRAY && media->count==4) {
        double mx0=p_num(media->items[0],x0),my0=p_num(media->items[1],y0),mx1=p_num(media->items[2],x1),my1=p_num(media->items[3],y1);
        /* Either page rectangle may name its opposite corners in reverse.
         * Intersect normalized rectangles, not a normalized CropBox with raw
         * MediaBox coordinates. */
        x0=pdf_max(x0,pdf_min(mx0,mx1));y0=pdf_max(y0,pdf_min(my0,my1));
        x1=pdf_min(x1,pdf_max(mx0,mx1));y1=pdf_min(y1,pdf_max(my0,my1));
    }
    unit=p_num(p_field(d,page,"UserUnit"),1);w=(x1-x0)*unit;h=(y1-y0)*unit;
    if(!(unit>0 && w>0 && h>0 && w<1000000 && h<1000000)) return p_error(d,"invalid PDF page dimensions");
    rotation=(int)fmod(p_num(p_inherited(d,page,"Rotate"),0),360);rotation=((rotation%360)+360)%360;
    if(rotation==0) p.display=(PMatrix){unit,0,0,-unit,-x0*unit,y1*unit};
    else if(rotation==90) p.display=(PMatrix){0,unit,unit,0,-y0*unit,-x0*unit};
    else if(rotation==180) p.display=(PMatrix){-unit,0,0,unit,x1*unit,-y0*unit};
    else if(rotation==270) p.display=(PMatrix){0,-unit,-unit,0,y1*unit,x1*unit};
    else { p_error(d,"invalid PDF page rotation");goto done; }
    p.view.index=index;p.view.width=(rotation%180)?h:w;p.view.height=(rotation%180)?w:h;
    frame.resources=p.resources=p_inherited(d,page,"Resources");frame.state.ctm=p_identity();frame.state.scale=1;frame.state.stroke=1;
    frame.text.tm=frame.text.line=p_identity();
    /* No font can enter the initial text state without Font/ExtGState resources
     * or a text-bearing Form. Such pages cannot emit glyphs: leave their drawing
     * streams compressed when the caller requests text geometry only. */
    if(!p.vectors && !p_field(d,p.resources,"Font") && !p_field(d,p.resources,"ExtGState") && !p_has_forms(&p)) {
        if(d->failed) goto done;
        goto geometry_ready;
    }
    data=p_contents(&p,p_get(page,"Contents"));if(d->failed) goto done;
interpret:
    if(p.vectors) { if(!p_content(&p,&frame,data,0)) goto content_failed; }
    else {
        int operators=p_may_show_text(data.p,data.n);
        if(((operators&1) || ((operators&2)&&p_has_forms(&p))) && !p_content(&p,&frame,data,0)) goto content_failed;
        if(d->failed) goto done;
    }
geometry_ready:
#ifdef PDF_INSPECT_UNITS
    PDF_INSPECT_UNITS(&p);
#endif
    if(!p_remove_text_overprints(&p) || !p_reconcile_layers(&p) || !p_text_object_spaces(&p))goto done;
    p.view.glyphs=p.glyphs.p;p.view.count=p.glyphs.n;p.view.rules=p.rules.p;p.view.rule_count=p.rules.n;
    if(p.text) {
        if(!p_text_close(p.text)) { p_error(d,"out of memory building PDF text runs");goto done; }
        if(p.text->text.n) {
            /* Retain just the final text, rather than every growth buffer or
             * text abandoned by page fallback. Runs store stable offsets. */
            Str kept=ds_copy(&d->text_layout->document->arena,(Str){p.text->text.p,p.text->text.n});
            if(!kept.p) { p_error(d,"out of memory retaining PDF text runs");goto done; }
            p.text->text.p=(void *)kept.p;
        }
        if(!ds_pdf_layout_text(d->text_layout,&p.view,p.text)) { p_error(d,"PDF page processing failed or was cancelled");goto done; }
        ok=1;goto done;
    }
    if(!pdf_prepare_glyphs(&p.arena,&p.view,p.glyphs.p,options)) { p_error(d,"cannot prepare PDF geometry");goto done; }
    if(options && options->detect_decorations && !p_annotations(&p)) goto done;
    if(!sink(context,&p.view)) { p_error(d,"PDF page processing failed or was cancelled");goto done; }
    ok=1;
    goto done;
content_failed:
    if(p.replay && !d->failed) {
        /* Only this page needs the detailed representation. Cached streams and
         * font resources survive; no instructions have been emitted yet. */
        p.text=NULL;p.replay=0;p.glyphs=(Vec){0};p.rules=(Vec){0};p.units=(Vec){0};p.text_run=0;p.operations=0;
        memset(&frame,0,sizeof(frame));frame.resources=p.resources;frame.state.ctm=p_identity();frame.state.scale=1;frame.state.stroke=1;
        frame.text.tm=frame.text.line=p_identity();goto interpret;
    }
done:ds_arena_free(&p.arena);return ok;
}
static int p_pages(PDoc *d,PValue *node,size_t *index,doc2struct_pdf_page_sink sink,void *context,int vectors,const PdfOptions *options,unsigned depth) {
    PValue *kids;size_t i;
    if(depth>PDF_MAX_DEPTH || *index>PDF_MAX_OBJECTS) return p_error(d,"PDF page tree limit");
    node=p_resolve(d,node);if(!node || node->kind!=P_DICT) return p_error(d,"invalid PDF page tree node");
    if(p_named(p_field(d,node,"Type"),"Page")) { if(!p_page(d,node,*index,sink,context,vectors,options)) return 0;(*index)++;return 1; }
    kids=p_field(d,node,"Kids");if(!kids || kids->kind!=P_ARRAY) return p_error(d,"missing PDF page tree children");
    for(i=0;i<kids->count;i++) if(!p_pages(d,kids->items[i],index,sink,context,vectors,options,depth+1)) return 0;
    return !d->failed;
}
int ds_pdf_extract(Str input,doc2struct_pdf_page_sink sink,void *context,doc2struct_error *error,int vectors,const PdfOptions *options,ArenaPool *pool,PdfLayout *text_layout) {
    PDoc d={0};size_t index=0;int ok=0;
    d.pool=pool;d.text_layout=text_layout;
    if(!input.p || !input.n || !sink) { if(error) snprintf(error->message,sizeof(error->message),"PDF bytes and a page sink are required");return 0; }
    if(p_open(&d,input,error)) ok=p_pages(&d,p_get(d.root,"Pages"),&index,sink,context,vectors,options,0);
    if(!ok && error && !error->message[0]) snprintf(error->message,sizeof(error->message),"%s",d.arena.error[0]?d.arena.error:"cannot parse PDF");
    #ifdef DS_UPSTREAM_FONTS
    if(d.upstream_fonts)p_upstream_api.close(d.upstream_fonts);
    #endif
    free(d.inflate_buffer);libdeflate_free_decompressor(d.inflater);
    free(d.xref);ds_arena_free(&d.arena);ds_pool_clear(&d.local_pool);return ok;
}

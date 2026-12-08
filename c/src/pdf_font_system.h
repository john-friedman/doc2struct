/* Optional platform-font substitution. Discover font names with bounded file
 * reads, then interpret only matching full font programs through our C readers.
 * No OS text renderer, fontconfig, PDFium or FreeType is used. An installed
 * font's label is transferable only after independent outline agreement.
 * The immutable catalogue contains names/paths, never document glyph labels. */
#include <limits.h>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#endif

typedef struct { char name[256],path[1024];unsigned member; } PSystemFontEntry;
typedef struct { size_t count;PSystemFontEntry entries[2048]; } PSystemFontCatalogue;
static PSystemFontCatalogue p_system_catalogue;
#if defined(_MSC_VER)
static volatile long p_system_catalogue_state;
static int p_system_catalogue_status(void) { return (int)_InterlockedCompareExchange(&p_system_catalogue_state,0,0); }
static int p_system_catalogue_claim(void) { return _InterlockedCompareExchange(&p_system_catalogue_state,1,0)==0; }
static void p_system_catalogue_publish(void) { _InterlockedExchange(&p_system_catalogue_state,2); }
#elif defined(__GNUC__) || defined(__clang__)
static unsigned p_system_catalogue_state;
static int p_system_catalogue_status(void) { return (int)__atomic_load_n(&p_system_catalogue_state,__ATOMIC_ACQUIRE); }
static int p_system_catalogue_claim(void) { unsigned expected=0;return __atomic_compare_exchange_n(&p_system_catalogue_state,&expected,1,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE); }
static void p_system_catalogue_publish(void) { __atomic_store_n(&p_system_catalogue_state,2,__ATOMIC_RELEASE); }
#else
static int p_system_catalogue_status(void) { return 0; }
static int p_system_catalogue_claim(void) { return 0; }
static void p_system_catalogue_publish(void) { }
#endif
#include "pdf_font_reference_cache.h"
static FILE *p_font_file_open(const char *path) {
#if defined(_WIN32)
    wchar_t wide[2048];if(!MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,path,-1,wide,2048))return NULL;return _wfopen(wide,L"rb");
#else
    return fopen(path,"rb");
#endif
}
static int p_font_file_read(FILE *file,size_t offset,void *buffer,size_t bytes,size_t size) {
    if(offset>size || bytes>size-offset || offset>LONG_MAX)return 0;
    return !fseek(file,(long)offset,SEEK_SET) && fread(buffer,1,bytes,file)==bytes;
}
static void p_font_catalogue_file(PSystemFontCatalogue *catalogue,const char *path) {
    FILE *file=p_font_file_open(path);unsigned char header[16],offsets[4096];long end;size_t size,m,members=1,path_length=strlen(path);
    if(!file)return;if(path_length>=1024 || fseek(file,0,SEEK_END) || (end=ftell(file))<16 || end>64*1024*1024)goto done;size=(size_t)end;
    if(!p_font_file_read(file,0,header,sizeof(header),size))goto done;
    if(!memcmp(header,"ttcf",4)) { members=font_u32(header+8);if(!members || members>1024 || !p_font_file_read(file,12,offsets,members*4,size))goto done; }
    for(m=0;m<members && catalogue->count<2048;m++) {
        size_t offset=members>1 || !memcmp(header,"ttcf",4)?font_u32(offsets+4*m):0,n,i;unsigned char directory[12],entry[16];
        if(!p_font_file_read(file,offset,directory,12,size))continue;n=font_u16(directory+4);if(n>256 || offset>size-12 || n>(size-offset-12)/16)continue;
        for(i=0;i<n;i++) {
            size_t start,length;unsigned char *bytes;Arena scratch={0};Str name;PSystemFontEntry *record;
            if(!p_font_file_read(file,offset+12+16*i,entry,16,size))break;if(memcmp(entry,"name",4))continue;
            start=font_u32(entry+8);length=font_u32(entry+12);if(!length || length>131072)break;bytes=malloc(length);if(!bytes)break;
            if(!p_font_file_read(file,start,bytes,length,size)) { free(bytes);break; }
            name=font_sfnt_name_table(&scratch,bytes,length);
            if(name.p && name.n<256) { record=catalogue->entries+catalogue->count++;memcpy(record->name,name.p,name.n);record->name[name.n]=0;memcpy(record->path,path,path_length+1);record->member=(unsigned)m; }
            {
                Str full=font_sfnt_name_table_id(&scratch,bytes,length,4);
                if(full.p && full.n<256 && !font_same_name(name,full) && catalogue->count<2048) {
                    record=catalogue->entries+catalogue->count++;memcpy(record->name,full.p,full.n);record->name[full.n]=0;memcpy(record->path,path,path_length+1);record->member=(unsigned)m;
                }
            }
            ds_arena_free(&scratch);free(bytes);break;
        }
    }
done:fclose(file);
}
static int p_font_file_extension(const char *name) {
    const char *dot=strrchr(name,'.');char lower[5];unsigned i;if(!dot || strlen(dot)!=4)return 0;
    for(i=0;i<5;i++)lower[i]=(char)tolower((unsigned char)dot[i]);return !strcmp(lower,".ttf") || !strcmp(lower,".otf") || !strcmp(lower,".ttc") || !strcmp(lower,".otc");
}
static void p_font_catalogue_directory(PSystemFontCatalogue *catalogue,const char *root,unsigned depth) {
    if(depth>8 || catalogue->count==2048)return;
#if defined(_WIN32)
    wchar_t pattern[2048],directory[2048];WIN32_FIND_DATAW data;HANDLE find;size_t length;
    if(!MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,root,-1,directory,2048))return;length=wcslen(directory);if(length>2044)return;
    memcpy(pattern,directory,(length+1)*sizeof(wchar_t));pattern[length]=L'/';pattern[length+1]=L'*';pattern[length+2]=0;
    find=FindFirstFileW(pattern,&data);if(find==INVALID_HANDLE_VALUE)return;
    do {
        wchar_t wide[2048];char path[1024];size_t n=wcslen(data.cFileName);
        if(data.cFileName[0]==L'.' || (data.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT) || length+n+2>2048)continue;
        memcpy(wide,directory,length*sizeof(wchar_t));wide[length]=L'/';memcpy(wide+length+1,data.cFileName,(n+1)*sizeof(wchar_t));
        if(!WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,wide,-1,path,sizeof(path),NULL,NULL))continue;
        if(data.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)p_font_catalogue_directory(catalogue,path,depth+1);
        else if(p_font_file_extension(path))p_font_catalogue_file(catalogue,path);
    } while(catalogue->count<2048 && FindNextFileW(find,&data));FindClose(find);
#else
    DIR *directory=opendir(root);struct dirent *entry;if(!directory)return;
    while(catalogue->count<2048 && (entry=readdir(directory))) {
        char path[1024];struct stat status;int n;if(entry->d_name[0]=='.')continue;n=snprintf(path,sizeof(path),"%s/%s",root,entry->d_name);
        if(n<0 || (size_t)n>=sizeof(path) || lstat(path,&status) || S_ISLNK(status.st_mode))continue;
        if(S_ISDIR(status.st_mode))p_font_catalogue_directory(catalogue,path,depth+1);
        else if(S_ISREG(status.st_mode) && p_font_file_extension(path))p_font_catalogue_file(catalogue,path);
    }closedir(directory);
#endif
}
static const PSystemFontCatalogue *p_font_catalogue(PDoc *doc) {
    PSystemFontCatalogue *catalogue;int shared;
    if(p_system_catalogue_status()==2)return &p_system_catalogue;shared=p_system_catalogue_claim();
    catalogue=shared?&p_system_catalogue:ds_alloc(&doc->arena,sizeof(*catalogue));if(!catalogue)return NULL;
#if defined(_WIN32)
    { wchar_t wide[1024];char path[1024];unsigned n=GetWindowsDirectoryW(wide,1000);
      if(n && n<1000 && WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,wide,-1,path,1000,NULL,NULL)) { strcat(path,"/Fonts");p_font_catalogue_directory(catalogue,path,0); }
      n=GetEnvironmentVariableW(L"LOCALAPPDATA",wide,980);
      if(n && n<980 && WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,wide,-1,path,980,NULL,NULL)) { strcat(path,"/Microsoft/Windows/Fonts");p_font_catalogue_directory(catalogue,path,0); }
    }
#else
    { const char *home=getenv("HOME");char path[1024];
      p_font_catalogue_directory(catalogue,"/usr/share/fonts",0);p_font_catalogue_directory(catalogue,"/usr/local/share/fonts",0);
      p_font_catalogue_directory(catalogue,"/System/Library/Fonts",0);p_font_catalogue_directory(catalogue,"/Library/Fonts",0);
      if(home && strlen(home)<980) { snprintf(path,sizeof(path),"%s/.local/share/fonts",home);p_font_catalogue_directory(catalogue,path,0);snprintf(path,sizeof(path),"%s/.fonts",home);p_font_catalogue_directory(catalogue,path,0);snprintf(path,sizeof(path),"%s/Library/Fonts",home);p_font_catalogue_directory(catalogue,path,0); }
    }
#endif
    if(shared)p_system_catalogue_publish();return catalogue;
}
static PFontProgram *p_named_system_font(PDoc *doc,Str name) {
    PFontProgram *reference;Str key;const PSystemFontCatalogue *catalogue;size_t i;
    name=p_font_program_name(name);if(!name.n)return NULL;key=p_font_family(doc,name);if(!key.p)return NULL;
    reference=ds_map_get(&doc->system_font_faces,key);if(reference)return reference->face.kind?reference:NULL;
    catalogue=p_font_catalogue(doc);if(!catalogue)return NULL;
    reference=ds_alloc(&doc->arena,sizeof(*reference));if(!reference)return NULL;
    for(i=0;i<catalogue->count;i++) {
        const PSystemFontEntry *entry=catalogue->entries+i;FILE *file;long end;char *bytes;Str data;
        if(!font_same_name(name,(Str){entry->name,strlen(entry->name)}))continue;
        file=p_font_file_open(entry->path);if(!file)continue;
        if(fseek(file,0,SEEK_END) || (end=ftell(file))<16 || end>64*1024*1024 || fseek(file,0,SEEK_SET)) { fclose(file);continue; }
        bytes=ds_alloc_uninit(&doc->arena,(size_t)end);if(!bytes) { fclose(file);return NULL; }
        if(fread(bytes,1,(size_t)end,file)!=(size_t)end) { fclose(file);continue; }fclose(file);data=(Str){bytes,(size_t)end};
        if(!memcmp(bytes,"ttcf",4))data=font_collection_face(&doc->arena,data,entry->member);
        {
            PFontReferenceCache *shared=p_reference_font(data);int opened;
            if(shared)opened=p_reference_bind(doc,reference,shared);
            else opened=font_face_open(&doc->arena,data,&reference->face);
            if(opened && font_face_matches_name(&reference->face,name)) {
                reference->family=key;reference->external=1;reference->system_ready=1;break;
            }
            reference->reference_cache=NULL;reference->face.kind=0;
        }
    }
    if(!ds_map_put(&doc->arena,&doc->system_font_faces,key,reference))return NULL;
    return reference->face.kind?reference:NULL;
}
static PFontProgram *p_system_font(PDoc *doc,PFont *font) {
    PFontProgram *target=font->program;PValue *base;Str name;
    if(target->system_ready)return target->system_face;target->system_ready=1;name=target->face.base_name.n?target->face.base_name:target->face.name;
    if(!name.n) { base=p_field(doc,font->dict,"BaseFont");if(base)name=base->str; }
    target->system_face=p_named_system_font(doc,name);
    if(!target->system_face && target->face.full_name.n && !font_same_name(name,target->face.full_name))
        target->system_face=p_named_system_font(doc,target->face.full_name);
    return target->system_face;
}
static int p_system_font_gids(PDoc *doc,PFontProgram *target,PFontProgram *reference) {
    size_t gid,present=0;if(target->system_gids)return target->system_gids>0;target->system_gids=-1;
    if(target->face.kind!=FONT_FACE_TRUETYPE || reference->face.kind!=FONT_FACE_TRUETYPE || target->face.count>reference->face.count)return 0;
    /* Many PDF subsets deliberately retain the full font's GID addresses.
     * Verify every retained outline and its advance, not just the character
     * being recovered. This also disambiguates visually identical Unicode
     * glyphs (such as Latin R and its mathematical alphabet variants). */
    for(gid=1;gid<target->face.count;gid++) {
        const unsigned char *data;size_t bytes;PFontGlyph *a,*b;FontLabel known,other;
        if(!font_outline_bytes(&target->face.outlines,gid,&data,&bytes))return 0;if(!bytes)continue;
        a=p_program_identity(doc,target,gid);b=p_program_identity(doc,reference,gid);
        if(!p_program_same_glyph(target,a,b) || fabs(a->advance-b->advance)>1e-9)return 0;if(a->status==1)continue;
        known=font_face_label(&target->face,gid);other=font_face_label(&reference->face,gid);
        if(p_label_semantic(known) && p_label_semantic(other) && !font_label_equal(known,other))return 0;present++;
    }
    if(!present || (present<2 && target->face.count<=256))return 0;target->system_gids=1;return 1;
}
typedef struct PReferenceGlyph PReferenceGlyph;
struct PReferenceGlyph { FontLabel label;size_t gid;double advance;PReferenceGlyph *next; };
typedef struct { FontLabel label;unsigned ambiguous;PReferenceGlyph *glyphs; } PReferenceLabel;
static int p_reference_font_add(PDoc *doc,PFontProgram *reference,size_t gid,FontLabel label,
                                const uint64_t hash[2],double advance,unsigned variant) {
    unsigned char bytes[17+sizeof(double)];size_t length=17;Str key;PReferenceLabel *entry;PReferenceGlyph *candidate;
    bytes[0]=(unsigned char)variant;memcpy(bytes+1,hash,16);
    if(variant==2) { memcpy(bytes+17,&advance,sizeof(advance));length+=sizeof(advance); }
    key=(Str){(const char *)bytes,length};entry=ds_map_get(&reference->reference_labels,key);
    if(entry) { if(!font_label_equal(entry->label,label))entry->ambiguous=1; }
    else {
        key=ds_copy(&doc->arena,key);entry=ds_alloc(&doc->arena,sizeof(*entry));
        if(!key.p || !entry || !ds_map_put(&doc->arena,&reference->reference_labels,key,entry))return p_error(doc,"out of memory indexing reference font mappings");entry->label=label;
    }
    for(candidate=entry->glyphs;candidate;candidate=candidate->next)if(candidate->gid==gid)return 1;
    candidate=ds_alloc_uninit(&doc->arena,sizeof(*candidate));
    if(!candidate)return p_error(doc,"out of memory retaining reference glyph identities");
    *candidate=(PReferenceGlyph){label,gid,advance,entry->glyphs};entry->glyphs=candidate;return 1;
}
static int p_reference_font_index(PDoc *doc,PFontProgram *reference) {
    size_t gid;
    if(reference->reference_ready)return !doc->failed;
    for(gid=1;gid<reference->face.count;gid++) {
        FontLabel label=font_face_label(&reference->face,gid);PFontGlyph *glyph;
        if(!p_label_semantic(label))continue;
        if(reference->face.kind==FONT_FACE_TRUETYPE) {
            uint64_t hash[2];double advance;
            /* A Unicode index needs control identities and advances, not the
             * sampled curves, moments and layout metrics of every full glyph. */
            if(!p_reference_controls(reference,gid,hash,&advance))continue;
            if(!p_reference_font_add(doc,reference,gid,label,hash,advance,0))return 0;
        } else {
            glyph=p_program_identity(doc,reference,gid);if(!glyph) { if(doc->failed)return 0;continue; }
            if(glyph->has_key && (!p_reference_font_add(doc,reference,gid,label,glyph->key,glyph->advance,1) ||
               !p_reference_font_add(doc,reference,gid,label,glyph->translated,glyph->advance,2)))return 0;
        }
    }
    reference->reference_ready=reference->face.kind==FONT_FACE_TRUETYPE?1:2;return !doc->failed;
}
static int p_reference_font_paths(PDoc *doc,PFontProgram *reference,PFontProgram *target,size_t target_gid) {
    const unsigned char *data;size_t bytes,gid;double width=0,height=0,advance=0;int bounds=0;
    if(reference->reference_ready==2)return 1;
    if(target->face.kind==FONT_FACE_TRUETYPE && font_outline_bytes(&target->face.outlines,target_gid,&data,&bytes) && bytes>=10) {
        double units=target->face.outlines.units;
        width=((int16_t)font_u16(data+6)-(int16_t)font_u16(data+2))/units;
        height=((int16_t)font_u16(data+8)-(int16_t)font_u16(data+4))/units;
        bounds=font_face_advance(&target->face,target_gid,&advance);
    }
    for(gid=1;gid<reference->face.count;gid++) {
        FontLabel label;PFontGlyph *glyph;
        if(bounds) {
            double units=reference->face.outlines.units,step;
            if(!font_outline_bytes(&reference->face.outlines,gid,&data,&bytes) || bytes<10 ||
               fabs(width-((int16_t)font_u16(data+6)-(int16_t)font_u16(data+2))/units)>1e-8 ||
               fabs(height-((int16_t)font_u16(data+8)-(int16_t)font_u16(data+4))/units)>1e-8 ||
               !font_face_advance(&reference->face,gid,&step) || fabs(step-advance)>1e-9)continue;
        }
        label=font_face_label(&reference->face,gid);if(!p_label_semantic(label))continue;
        glyph=p_program_identity(doc,reference,gid);if(!glyph) { if(doc->failed)return 0;continue; }
        if(glyph->has_key && (!p_reference_font_add(doc,reference,gid,label,glyph->key,glyph->advance,1) ||
           !p_reference_font_add(doc,reference,gid,label,glyph->translated,glyph->advance,2)))return 0;
    }
    if(!bounds)reference->reference_ready=2;
    return !doc->failed;
}
/* Renumbered TrueType subsets often preserve glyph order. Verify outlines and
 * advances against an increasing reference sequence. Forward and
 * backward bounds retain every possible alignment; only a label shared by all
 * feasible candidates is transferable. Homoglyphs remain ambiguous otherwise. */
static int p_system_font_order(PDoc *doc,PFontProgram *target,PFontProgram *reference) {
    typedef struct { PFontGlyph *glyph;PReferenceLabel *matches;size_t first,last; } Item;
    Item *items;size_t gid,previous=0,present=0,unmatched=0,next=reference->face.count;
    if(target->system_order)return target->system_order>0;target->system_order=-1;
    if(target->face.kind!=FONT_FACE_TRUETYPE || reference->face.kind!=FONT_FACE_TRUETYPE || target->face.count>reference->face.count)return 0;
    items=ds_alloc(&doc->arena,target->face.count*sizeof(*items));
    if(!items)return p_error(doc,"out of memory verifying subset font order");
    for(gid=1;gid<target->face.count;gid++) {
        PFontGlyph *glyph=p_program_identity(doc,target,gid);PReferenceLabel *matches;PReferenceGlyph *candidate;
        unsigned char bytes[17+sizeof(double)]={0};Str key={(const char *)bytes,17};size_t first=reference->face.count;
        if(!glyph) { if(doc->failed)return 0;unmatched++;continue; }
        if(glyph->status==1)continue;if(!glyph->has_controls) { unmatched++;continue; }
        memcpy(bytes+1,glyph->controls,16);matches=ds_map_get(&reference->reference_labels,key);
        if(!matches && glyph->has_key) {
            if(!p_reference_font_paths(doc,reference,target,gid))return 0;
            bytes[0]=1;memcpy(bytes+1,glyph->key,16);matches=ds_map_get(&reference->reference_labels,key);
            if(!matches) {
                bytes[0]=2;memcpy(bytes+1,glyph->translated,16);memcpy(bytes+17,&glyph->advance,sizeof(double));key.n=sizeof(bytes);
                matches=ds_map_get(&reference->reference_labels,key);
            }
        }
        if(!matches) { unmatched++;continue; }
        for(candidate=matches->glyphs;candidate;candidate=candidate->next)
            if(candidate->gid>previous && candidate->gid<first && fabs(candidate->advance-glyph->advance)<1e-9)first=candidate->gid;
        if(first==reference->face.count)return 0;
        items[gid]=(Item){glyph,matches,first,0};previous=first;present++;
    }
    /* A different revision may change an individual outline. It supplies no
     * label or ordering constraint; require agreement for at least 90% of ink. */
    if(present<3 || present*10<(present+unmatched)*9)return 0;
    for(gid=target->face.count;--gid;)if(items[gid].glyph) {
        Item *item=items+gid;PReferenceGlyph *candidate;size_t last=0;
        for(candidate=item->matches->glyphs;candidate;candidate=candidate->next)
            if(candidate->gid<next && candidate->gid>last && fabs(candidate->advance-item->glyph->advance)<1e-9)last=candidate->gid;
        if(!last || last<item->first)return 0;item->last=last;next=last;
    }
    target->system_labels=ds_alloc(&doc->arena,target->face.count*sizeof(*target->system_labels));
    if(!target->system_labels)return p_error(doc,"out of memory retaining verified subset labels");
    for(gid=1;gid<target->face.count;gid++)if(items[gid].glyph) {
        Item *item=items+gid;PReferenceGlyph *candidate;FontLabel label={0};int ambiguous=0;
        for(candidate=item->matches->glyphs;candidate;candidate=candidate->next)if(candidate->gid>=item->first && candidate->gid<=item->last && fabs(candidate->advance-item->glyph->advance)<1e-9) {
            if(!label.scalar && !label.text.p)label=candidate->label;
            else if(!font_label_equal(label,candidate->label))ambiguous=1;
        }
        if(!ambiguous)target->system_labels[gid]=label;
        {
            FontLabel known=font_face_label(&target->face,gid);
            if(p_label_semantic(known) && p_label_semantic(target->system_labels[gid]) && !font_label_equal(known,target->system_labels[gid])) {
                target->system_labels=NULL;return 0;
            }
        }
    }
    target->system_order=1;return 1;
}
static FontLabel p_system_font_label(PDoc *doc,PFont *font,size_t target_gid,PFontGlyph *glyph) {
    PFontProgram *reference=p_system_font(doc,font);unsigned variant;
    FontLabel result={0};
    if(!reference || !glyph->has_key)return result;
    if(p_system_font_gids(doc,font->program,reference)) {
        FontLabel label=font_face_label(&reference->face,target_gid);if(p_label_semantic(label))return label;
    }
    /* Index actual named font programs once. Control-point identity precedes
     * flattened-path identity. A translated copy additionally needs the same
     * advance, and never overrides stronger evidence at the original origin.
     * This contains no precomputed glyph bank or guessed Unicode labels. */
    if(!p_reference_font_index(doc,reference))return result;
    if(p_system_font_order(doc,font->program,reference) && target_gid<font->program->face.count) {
        FontLabel label=font->program->system_labels[target_gid];if(p_label_semantic(label))return label;
    }
    for(variant=0;variant<3;variant++) {
        unsigned char bytes[17+sizeof(double)];Str key;PReferenceLabel *entry;size_t length=17;
        if(variant==0 && !glyph->has_controls)continue;
        if(variant==1 && !p_reference_font_paths(doc,reference,font->program,target_gid))return result;
        bytes[0]=(unsigned char)variant;memcpy(bytes+1,variant==0?glyph->controls:variant==1?glyph->key:glyph->translated,16);
        if(variant==2) { memcpy(bytes+17,&glyph->advance,sizeof(glyph->advance));length+=sizeof(glyph->advance); }
        key=(Str){(const char *)bytes,length};entry=ds_map_get(&reference->reference_labels,key);
        if(entry)return entry->ambiguous?(FontLabel){0}:entry->label;
    }
    return result;
}
/* Renamed subsets can retain a Microsoft symbol code while losing both the
 * family name and charmap. Try that same encoding position in known symbol
 * programs, transferring a label only when the complete outline and advance
 * agree. Candidate names do not identify the embedded font. Conflicting
 * labels remain private, and only these six encoding families are examined. */
static FontLabel p_private_symbol_label(PDoc *doc,PFont *font,size_t gid,uint32_t scalar) {
    static const char *const names[]={"Symbol","Wingdings","Wingdings 2","Wingdings 3","Webdings","ZapfDingbats"};
    FontLabel result={0};PFontGlyph *glyph;size_t i;
    if(!font->program || scalar<0xf000 || scalar>0xf0ff)return result;
    glyph=p_program_identity(doc,font->program,gid);if(!glyph || glyph->status!=2)return result;
    for(i=0;i<sizeof(names)/sizeof(*names);i++) {
        PFontProgram *reference=p_named_system_font(doc,(Str){names[i],strlen(names[i])});
        PFontGlyph *other;FontLabel label;PFont binding={0};size_t candidate;
        if(!reference)continue;
        candidate=font_face_symbol_gid(&reference->face,scalar&255);
        if(!candidate)candidate=font_face_unicode_gid(&reference->face,scalar);
        if(!candidate || candidate>=reference->face.count)continue;
        other=p_program_identity(doc,reference,candidate);
        if(!p_program_same_glyph(font->program,glyph,other) || fabs(glyph->advance-other->advance)>1e-9)continue;
        binding.program=reference;label=p_binding_private(&binding,candidate,scalar);
        if(!p_label_semantic(label))label=font_face_label(&reference->face,candidate);
        if(!p_label_semantic(label))continue;
        if(p_label_semantic(result) && !font_label_equal(result,label))return (FontLabel){0};
        result=label;
    }
    if(doc->arena.error[0])p_error(doc,"out of memory resolving symbol font");
    return result;
}

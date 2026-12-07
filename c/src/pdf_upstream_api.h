/* Optional parity build: all font decisions cross this ABI into the copied
 * upstream implementation. Normal builds do not load this library. */
#include "../vendor/pdfium_font/bridge.h"
typedef struct {
    unsigned (*version)(void);
    void *(*open)(const void *,size_t);
    void (*close)(void *);
    void *(*load)(void *,uint32_t,const void *,size_t,DS_FONT_INFO *);
    int (*resources)(void *,void *,uint32_t,const void *,size_t);
    size_t (*next)(void *,const void *,size_t,uint32_t *);
    size_t (*character)(void *,uint32_t,uint16_t *,size_t,DS_FONT_CHARACTER *);
    size_t (*character_stream)(void *,uint32_t,uint16_t *,size_t,DS_FONT_CHARACTER *,const void *,size_t);
    int ready;
} PUpstreamAPI;
static PUpstreamAPI p_upstream_api;
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
static INIT_ONCE p_upstream_once=INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK p_upstream_initialize(PINIT_ONCE once,PVOID parameter,PVOID *context) {
    wchar_t path[8192];HMODULE library;
    (void)once;(void)parameter;(void)context;
    if(!MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,DS_UPSTREAM_FONT_LIBRARY,-1,path,8192))return TRUE;
    library=LoadLibraryW(path);if(!library)return TRUE;
#define P_UP_SYMBOL(field,type,name) p_upstream_api.field=(type)GetProcAddress(library,name)
#else
#include <dlfcn.h>
#include <pthread.h>
static pthread_once_t p_upstream_once=PTHREAD_ONCE_INIT;
static void p_upstream_initialize(void) {
    void *library=dlopen(DS_UPSTREAM_FONT_LIBRARY,RTLD_NOW|RTLD_LOCAL);if(!library)return;
#define P_UP_SYMBOL(field,type,name) p_upstream_api.field=(type)dlsym(library,name)
#endif
    P_UP_SYMBOL(version,unsigned (*)(void),"DS_FONT_BridgeVersion");
    P_UP_SYMBOL(open,void *(*)(const void *,size_t),"DS_FONT_Open");
    P_UP_SYMBOL(close,void (*)(void *),"DS_FONT_Close");
    P_UP_SYMBOL(load,void *(*)(void *,uint32_t,const void *,size_t,DS_FONT_INFO *),"DS_FONT_Load");
    P_UP_SYMBOL(resources,int (*)(void *,void *,uint32_t,const void *,size_t),"DS_FONT_Resources");
    P_UP_SYMBOL(next,size_t (*)(void *,const void *,size_t,uint32_t *),"DS_FONT_Next");
    P_UP_SYMBOL(character,size_t (*)(void *,uint32_t,uint16_t *,size_t,DS_FONT_CHARACTER *),"DS_FONT_Character");
    P_UP_SYMBOL(character_stream,size_t (*)(void *,uint32_t,uint16_t *,size_t,DS_FONT_CHARACTER *,const void *,size_t),"DS_FONT_CharacterWithStream");
#undef P_UP_SYMBOL
    p_upstream_api.ready=p_upstream_api.version && p_upstream_api.open && p_upstream_api.close && p_upstream_api.load && p_upstream_api.resources && p_upstream_api.next && p_upstream_api.character && p_upstream_api.version()==DS_FONT_BRIDGE_ABI;
#if defined(_WIN32)
    return TRUE;
#endif
}
static int p_upstream_ready(void) {
#if defined(_WIN32)
    InitOnceExecuteOnce(&p_upstream_once,p_upstream_initialize,NULL,NULL);
#else
    pthread_once(&p_upstream_once,p_upstream_initialize);
#endif
    return p_upstream_api.ready;
}

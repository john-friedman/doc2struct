/* The font backend is a normal shared-library dependency, resolved beside
 * the extension/CLI without any paths to a developer checkout. */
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
} PUpstreamAPI;
static const PUpstreamAPI p_upstream_api={
    DS_FONT_BridgeVersion,DS_FONT_Open,DS_FONT_Close,DS_FONT_Load,
    DS_FONT_Resources,DS_FONT_Next,DS_FONT_Character,DS_FONT_CharacterWithStream
};
static int p_upstream_ready(void) { return p_upstream_api.version()==DS_FONT_BRIDGE_ABI; }

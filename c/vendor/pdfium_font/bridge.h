#ifndef DOC2STRUCT_UPSTREAM_FONT_BRIDGE_H
#define DOC2STRUCT_UPSTREAM_FONT_BRIDGE_H
#include <stddef.h>
#include <stdint.h>
#if defined(DS_FONT_BRIDGE_BUILD) && defined(_WIN32)
#define DS_FONT_EXPORT __declspec(dllexport)
#elif defined(DS_FONT_BRIDGE_BUILD)
#define DS_FONT_EXPORT __attribute__((visibility("default")))
#else
#define DS_FONT_EXPORT
#endif
#ifdef __cplusplus
extern "C" {
#endif
#define DS_FONT_BRIDGE_ABI 1u
typedef struct {
    int ascent,descent,flags,style,type3,composite,vertical,space_width;
    double type3_matrix[6];
} DS_FONT_INFO;
typedef struct {
    int width,box[4],glyph,vertical_advance,vertical_x,vertical_y;
    uint32_t cid;int raw_code_fallback;
} DS_FONT_CHARACTER;
DS_FONT_EXPORT unsigned DS_FONT_BridgeVersion(void);
/* Input bytes remain owned by the caller until DS_FONT_Close(). */
DS_FONT_EXPORT void *DS_FONT_Open(const void *bytes,size_t size);
DS_FONT_EXPORT void DS_FONT_Close(void *document);
/* Indirect dictionaries use their original object number. For direct objects,
 * serialized PDF syntax retains references into the same upstream document. */
DS_FONT_EXPORT void *DS_FONT_Load(void *document,uint32_t object,const void *dictionary,size_t size,DS_FONT_INFO *info);
DS_FONT_EXPORT int DS_FONT_Resources(void *document,void *font,uint32_t object,const void *dictionary,size_t size);
DS_FONT_EXPORT size_t DS_FONT_Next(void *font,const void *bytes,size_t size,uint32_t *code);
/* Return required UTF-16 units; copy only when capacity is sufficient. Empty
 * Unicode follows PDFium TextPage's raw-code fallback, explicitly flagged. */
DS_FONT_EXPORT size_t DS_FONT_Character(void *font,uint32_t code,uint16_t *unicode,size_t capacity,DS_FONT_CHARACTER *info);
/* Optional reuse of an already decoded Type3 CharProc from the native reader.
 * Only declared metrics bypass Form interpretation; other cases fall back. */
DS_FONT_EXPORT size_t DS_FONT_CharacterWithStream(void *font,uint32_t code,uint16_t *unicode,size_t capacity,DS_FONT_CHARACTER *info,const void *stream,size_t size);
/* Audit counters: opened documents, loaded fonts, character decodes, code
 * reads, raw-code fallback decodes. These count calls, not output characters. */
DS_FONT_EXPORT void DS_FONT_Stats(uint64_t counters[5]);
#ifdef __cplusplus
}
#endif
#endif

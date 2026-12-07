// doc2struct adapter around the copied, unmodified PDFium font classes and
// their pinned FreeType backend. No independent glyph decoder lives here.
#define DS_FONT_BRIDGE_BUILD 1
#include "bridge.h"
#include <mutex>
#include <string>
#include <vector>
#include <memory>
#include <cstring>
#include "public/fpdfview.h"
#include "core/fpdfapi/font/cpdf_cidfont.h"
#include "core/fpdfapi/font/cpdf_type3font.h"
#include "core/fpdfapi/font/cpdf_type3char.h"
#include "core/fpdfapi/page/cpdf_streamparser.h"
#include "core/fpdfapi/page/cpdf_docpagedata.h"
#include "core/fpdfapi/parser/cpdf_dictionary.h"
#include "core/fpdfapi/parser/cpdf_array.h"
#include "core/fpdfapi/parser/cpdf_number.h"
#include "core/fpdfapi/parser/cpdf_stream.h"
#include "core/fpdfapi/parser/cpdf_stream_acc.h"
#include "core/fpdfapi/parser/cpdf_document.h"
#include "core/fpdfapi/parser/cpdf_syntax_parser.h"
#include "core/fxcrt/cfx_read_only_span_stream.h"
#include "core/fxcrt/retain_ptr.h"
#include "core/fxcrt/span.h"
#include "core/fxcrt/fx_number.h"
#include "core/fxcrt/fx_system.h"
#include "fpdfsdk/cpdfsdk_helpers.h"
#include "font_type3_metrics.h"

namespace {
std::once_flag initialized;
std::mutex font_lock;
uint64_t counters[5]={};
struct FontHandle {
    RetainPtr<CPDF_Font> font;
    std::unique_ptr<Type3MetricNames> type3_metrics;
};
struct FontDocument {
    FPDF_DOCUMENT handle=nullptr;
    CPDF_Document *document=nullptr;
    std::vector<std::unique_ptr<FontHandle>> fonts;
};
RetainPtr<CPDF_Dictionary> Dictionary(FontDocument *context,uint32_t object,const void *bytes,size_t size) {
    if(object)return ToDictionary(context->document->GetOrParseIndirectObject(object));
    if(!bytes || !size)return nullptr;
    auto stream=pdfium::MakeRetain<CFX_ReadOnlySpanStream>(pdfium::span(static_cast<const uint8_t *>(bytes),size));
    CPDF_SyntaxParser parser(stream);
    return ToDictionary(parser.GetObjectBody(context->document));
}
}
unsigned DS_FONT_BridgeVersion() { return DS_FONT_BRIDGE_ABI; }
void DS_FONT_Stats(uint64_t output[5]) {
    if(!output)return;std::lock_guard<std::mutex> lock(font_lock);
    for(size_t i=0;i<5;i++)output[i]=counters[i];
}
void *DS_FONT_Open(const void *bytes,size_t size) {
    std::lock_guard<std::mutex> lock(font_lock);
    std::call_once(initialized,[] { FPDF_InitLibrary(); });
    FPDF_DOCUMENT handle=FPDF_LoadMemDocument64(bytes,size,nullptr);
    if(!handle)return nullptr;
    counters[0]++;
    auto *context=new FontDocument;
    context->handle=handle;context->document=CPDFDocumentFromFPDFDocument(handle);
    return context;
}
void DS_FONT_Close(void *document) {
    if(!document)return;
    std::lock_guard<std::mutex> lock(font_lock);
    auto *context=static_cast<FontDocument *>(document);
    context->fonts.clear();FPDF_CloseDocument(context->handle);delete context;
}
void *DS_FONT_Load(void *document,uint32_t object,const void *bytes,size_t size,DS_FONT_INFO *info) {
    if(!document || !info)return nullptr;
    std::lock_guard<std::mutex> lock(font_lock);
    auto *context=static_cast<FontDocument *>(document);
    auto dictionary=Dictionary(context,object,bytes,size);
    if(!dictionary)return nullptr;
    auto font=CPDF_DocPageData::FromDocument(context->document)->GetFont(std::move(dictionary));
    if(!font)return nullptr;
    *info={};info->ascent=font->GetTypeAscent();info->descent=font->GetTypeDescent();
    info->flags=font->GetFontFlags();info->type3=font->IsType3Font();info->composite=font->IsCIDFont();info->vertical=font->IsVertWriting();
    // Same style classification used by the preserved text-object bridge.
    std::string name(font->GetBaseFontName().c_str());
    for(char &c:name)if(c>='A' && c<='Z')c+=32;
    bool bold=font->GetFontWeight().value_or(0)>=600 || (info->flags&(1<<18)) ||
        name.find("bold")!=std::string::npos || name.find("black")!=std::string::npos || name.find("demi")!=std::string::npos;
    bool italic=(info->flags&64) || name.find("italic")!=std::string::npos || name.find("oblique")!=std::string::npos;
    info->style=(bold?1:0)|(italic?2:0);
    auto space=font->CharCodeFromUnicode(' ');
    info->space_width=space==CPDF_Font::kInvalidCharCode?0:font->GetCharWidth(space);
    if(auto *type3=font->AsType3Font()) {
        const auto &m=type3->GetFontMatrix();double values[]={m.a,m.b,m.c,m.d,m.e,m.f};
        for(size_t i=0;i<6;i++)info->type3_matrix[i]=values[i];
    }
    auto handle=std::make_unique<FontHandle>();handle->font=std::move(font);
    if(info->type3)handle->type3_metrics=std::make_unique<Type3MetricNames>();
    auto *result=handle.get();context->fonts.push_back(std::move(handle));counters[1]++;
    return result;
}
int DS_FONT_Resources(void *document,void *font,uint32_t object,const void *bytes,size_t size) {
    if(!document || !font)return 0;
    std::lock_guard<std::mutex> lock(font_lock);
    auto *type3=static_cast<FontHandle *>(font)->font->AsType3Font();if(!type3)return 1;
    auto dictionary=Dictionary(static_cast<FontDocument *>(document),object,bytes,size);
    type3->SetPageResources(dictionary.Get());return 1;
}
size_t DS_FONT_Next(void *font,const void *bytes,size_t size,uint32_t *code) {
    if(!font || !bytes || !size || !code)return 0;
    std::lock_guard<std::mutex> lock(font_lock);size_t offset=0;
    counters[3]++;
    *code=static_cast<FontHandle *>(font)->font->GetNextChar(ByteStringView(static_cast<const char *>(bytes),size),&offset);
    return offset<=size?offset:0;
}
static size_t FontCharacter(void *handle,uint32_t code,uint16_t *output,size_t capacity,DS_FONT_CHARACTER *info,const void *stream,size_t size) {
    if(!handle || !info)return 0;
    std::lock_guard<std::mutex> lock(font_lock);auto *state=static_cast<FontHandle *>(handle);auto *font=state->font.Get();
    counters[2]++;
    *info={};WideString unicode=font->UnicodeFromCharCode(code);
    if(unicode.IsEmpty() && code) {
        // CPDF_TextPage::ProcessTextObject, pinned source: kNotUnicode.
        unicode+=static_cast<wchar_t>(code);info->raw_code_fallback=1;counters[4]++;
    }
    FX_RECT box;auto *type3=font->AsType3Font();
    Type3MetricNames *names=state->type3_metrics.get();
    if(!type3 || !Type3DeclaredMetrics(type3,names,code,&box,&info->width,pdfium::span(static_cast<const uint8_t *>(stream),size))) {
        box=font->GetCharBBox(code);info->width=font->GetCharWidth(code);
    }
    info->box[0]=box.left;info->box[1]=box.bottom;info->box[2]=box.right;info->box[3]=box.top;
    info->glyph=font->GlyphFromCharCode(code,nullptr);info->cid=code;
    if(auto *cid=font->AsCIDFont()) {
        info->cid=cid->CIDFromCharCode(code);
        info->vertical_advance=cid->GetVertWidth(static_cast<uint16_t>(info->cid));
        const auto origin=cid->GetVertOrigin(static_cast<uint16_t>(info->cid));
        info->vertical_x=origin.x;info->vertical_y=origin.y;
    }
    size_t count=unicode.GetLength();
    if(output && capacity>=count)for(size_t i=0;i<count;i++)output[i]=static_cast<uint16_t>(unicode[i]);
    return count;
}
size_t DS_FONT_Character(void *handle,uint32_t code,uint16_t *output,size_t capacity,DS_FONT_CHARACTER *info) {
    return FontCharacter(handle,code,output,capacity,info,nullptr,0);
}
size_t DS_FONT_CharacterWithStream(void *handle,uint32_t code,uint16_t *output,size_t capacity,DS_FONT_CHARACTER *info,const void *stream,size_t size) {
    return FontCharacter(handle,code,output,capacity,info,stream,size);
}

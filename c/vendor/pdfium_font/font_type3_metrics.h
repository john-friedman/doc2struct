// A Type3 d1 declaration supplies the metrics directly. PDFium normally parses
// the glyph's entire drawing Form before transforming those same metrics.
// Keep its number parsing, rounding and matrix implementation, but skip the
// drawing when the declaration is nonempty and cannot be overridden later.
// Other encodings, d0, empty bounds and additional d0/d1 use the original path.
static bool Type3MetricWhitespace(uint8_t c) {
    return c==0 || c==9 || c==10 || c==12 || c==13 || c==32;
}
static size_t Type3IntegerDeclaration(pdfium::span<const uint8_t> bytes,std::array<float,6> &operands) {
    size_t at=0;
    for(float &operand:operands) {
        while(at<bytes.size() && Type3MetricWhitespace(bytes[at]))at++;
        bool negative=false;if(at<bytes.size() && (bytes[at]=='-' || bytes[at]=='+'))negative=bytes[at++]=='-';
        size_t start=at;uint32_t value=0;
        while(at<bytes.size() && bytes[at]>='0' && bytes[at]<='9') {
            if(at-start>=7)return 0;value=value*10+bytes[at++]-'0';
        }
        // Small integers convert to exactly the same float as FX_Number.
        // Decimal points, comments, long/large numbers and other tokens use
        // the original tokenizer, rather than a second permissive grammar.
        if(at==start || at==bytes.size() || !Type3MetricWhitespace(bytes[at]) || value>1000000)return 0;
        operand=static_cast<float>(value);if(negative && value)operand=-operand;
    }
    while(at<bytes.size() && Type3MetricWhitespace(bytes[at]))at++;
    if(bytes.size()-at<2 || bytes[at]!='d' || bytes[at+1]!='1')return 0;
    at+=2;if(at<bytes.size() && !Type3MetricWhitespace(bytes[at]))return 0;return at;
}
struct Type3MetricNames {
    std::array<ByteString,256> names;
    std::array<int,256> widths={};
    bool initialized=false;
    void Prepare(CPDF_Type3Font *font) {
        if(initialized)return;initialized=true;
        auto dictionary=font->GetFontDict();auto encoding=dictionary->GetDictFor("Encoding");
        auto differences=encoding?encoding->GetArrayFor("Differences"):nullptr;
        if(differences && differences->size()<=65536) {
            uint32_t current=0;
            for(size_t i=0;i<differences->size();i++) {
                auto value=differences->GetDirectObjectAt(i);if(!value)continue;
                if(value->IsName()) { if(current<256)names[current]=value->GetString();current++; }
                else current=value->GetInteger();
            }
        }
        int first=dictionary->GetIntegerFor("FirstChar");auto declared=dictionary->GetArrayFor("Widths");
        if(first>=0 && first<256 && declared)for(size_t i=0;i<declared->size() && i+first<256;i++)
            widths[i+first]=FXSYS_roundf(CPDF_Type3Char::TextUnitToGlyphUnit(declared->GetFloatAt(i)*font->GetFontMatrix().a));
    }
};
static bool Type3DeclaredMetrics(CPDF_Type3Font *font,Type3MetricNames *names,uint32_t code,FX_RECT *box,int *width,pdfium::span<const uint8_t> supplied={}) {
    if(code>=256 || !names)return false;names->Prepare(font);
    const auto &name=names->names[code];
    if(name.IsEmpty())return false;
    RetainPtr<CPDF_StreamAcc> data;auto bytes=supplied;
    if(bytes.empty()) {
        auto procedures=font->GetFontDict()->GetDictFor("CharProcs");auto stream=procedures?procedures->GetStreamFor(name.AsStringView()):nullptr;
        if(!stream || stream->GetRawSize()>1024*1024)return false;
        data=pdfium::MakeRetain<CPDF_StreamAcc>(stream);data->LoadAllDataFiltered();bytes=data->GetSpan();
    }
    std::array<float,6> operands;size_t position=Type3IntegerDeclaration(bytes,operands);
    if(!position) {
        CPDF_StreamParser parser(bytes);
        for(float &operand:operands) {
            if(parser.ParseNextElement()!=CPDF_StreamParser::kNumber)return false;
            operand=FX_Number(parser.GetWord()).GetFloat();
        }
        if(parser.ParseNextElement()!=CPDF_StreamParser::kKeyword || parser.GetWord()!="d1")return false;
        position=parser.GetPos();
    }
    // Searching raw bytes is deliberately conservative: occurrences inside a
    // string or image also fall back. Every possible overriding operator is
    // rejected without interpreting paths, images, text, or nested Forms.
    auto rest=bytes.subspan(position);
    while(rest.size()>1) {
        const auto *next=static_cast<const uint8_t *>(std::memchr(rest.data(),'d',rest.size()-1));
        if(!next)break;if(next[1]=='0' || next[1]=='1')return false;
        rest=rest.subspan(static_cast<size_t>(next-rest.data())+1);
    }
    CPDF_Type3Char character;character.InitializeFromStreamData(false,pdfium::span<const float,6>(operands));
    const auto &declared=character.bbox();if(declared.right<=declared.left || declared.bottom>=declared.top)return false;
    character.Transform(nullptr,font->GetFontMatrix());*box=character.bbox();*width=character.width();
    if(names->widths[code])*width=names->widths[code];
    return true;
}

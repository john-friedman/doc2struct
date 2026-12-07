#include "pdf.h"
#include <stdio.h>
#include <string.h>
static int fail(doc2struct_error *error, const char *message) {
    if(error) snprintf(error->message,sizeof(error->message),"%s",message);
    return 0;
}
int doc2struct_pdf_visit(Str input,doc2struct_pdf_page_sink sink,void *context,doc2struct_error *error) {
    return ds_pdf_extract(input,sink,context,error,0,NULL,NULL,NULL);
}

static Document *parse_pdf(ParserContext *parser, Str input, const Rules *rules,
                           const char *adapter, doc2struct_error *error,int standardize) {
    PdfLayout layout = {0};
    Document *document;
    int ok;
    doc2struct_pdf_page_sink sink = rules && rules->pdf.region_layout?ds_pdf_layout_experimental:ds_pdf_layout;
    if (adapter && !strcmp(adapter,"pdf_adapter")) sink=ds_pdf_layout;
    if (adapter && strcmp(adapter,"pdf_adapter")) {
        if (!strcmp(adapter,"pdf_adapter_experimental")) sink = ds_pdf_layout_experimental;
        else { fail(error,"unknown PDF adapter; expected pdf_adapter or pdf_adapter_experimental"); return NULL; }
    }
    if (parser && parser->closed) { fail(error,"Parser is closed"); return NULL; }
    document = doc2struct_document_new(error);
    if (!document) return NULL;
    if (parser) document->arena.pool = &parser->pool;
    layout.document = document;
    layout.rules=rules;
    layout.stream = standardize;
    layout.pool.limit = DS_DEFAULT_CACHE_SIZE;
    layout.scratch.pool = parser?&parser->pool:&layout.pool;
    document->join_wrapped_lines = rules ? rules->join_wrapped_lines : 1;
    if (rules) {
        document->retain_table_cells = rules->unwrap_layout;
        document->keep_single_row_tables = !rules->single_row_to_text;
        document->collect_hrefs = rules->collect_hrefs;
        document->preserve_styles = rules->preserve_styles;
        /* Instruction hints describe geometry even when standardization will
         * elect not to join the lines. Retain the original export behavior. */
        document->join_wrapped_lines = !standardize || rules->join_wrapped_lines;
    }
    ok = (!standardize || ds_flow_begin(document)) &&
         ds_pdf_extract(input,sink,&layout,error,sink==ds_pdf_layout_experimental,rules?&rules->pdf:NULL,parser?&parser->pool:NULL,
             sink==ds_pdf_layout && (!rules || (!rules->pdf.region_layout && !rules->pdf.clip_to_page && !rules->pdf.detect_decorations))?&layout:NULL) &&
         (!standardize || (ds_flow_finish(document) && ds_standardize(document,rules)));
    ds_arena_free(&layout.scratch);
    ds_pool_clear(&layout.pool);
    if (!ok) {
        if (document->arena.error[0]) fail(error,document->arena.error);
        doc2struct_document_free(document);
        return NULL;
    }
    return document;
}
Document *doc2struct_parse_pdf(ParserContext *parser, Str input, const Rules *rules,
                               doc2struct_error *error) {
    if (!rules) { fail(error,"rules are required"); return NULL; }
    return parse_pdf(parser,input,rules,NULL,error,1);
}
Document *doc2struct_pdf_instructions(ParserContext *parser, Str input, const Rules *rules,
                                      doc2struct_error *error) {
    if (!rules) { fail(error,"rules are required"); return NULL; }
    return parse_pdf(parser,input,rules,NULL,error,0);
}
Document *doc2struct_parse_pdf_with_adapter(ParserContext *parser, Str input, const Rules *rules,
                                           const char *adapter, doc2struct_error *error) {
    if (!rules) { fail(error,"rules are required"); return NULL; }
    return parse_pdf(parser,input,rules,adapter,error,1);
}
Document *doc2struct_pdf_instructions_with_adapter(ParserContext *parser, Str input, const Rules *rules,
                                                  const char *adapter, doc2struct_error *error) {
    if (!rules) { fail(error,"rules are required"); return NULL; }
    return parse_pdf(parser,input,rules,adapter,error,0);
}

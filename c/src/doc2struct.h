#ifndef DOC2STRUCT_H
#define DOC2STRUCT_H
#include <doc2struct/doc2struct.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#define PCRE2_CODE_UNIT_WIDTH 8
#include "pcre2.h"

typedef doc2struct_string Str;
typedef struct Block Block;
/* Single-owner optional block cache. Retire attached arenas before the pool. */
typedef struct {
    Block *blocks;
    size_t bytes, limit;
} ArenaPool;

typedef struct doc2struct_parser {
    ArenaPool pool;
    int closed;
} ParserContext;

#define DS_DEFAULT_CACHE_SIZE ((size_t)8 * 1024 * 1024)
typedef struct {
    Block *blocks;
    ArenaPool *pool;
    char error[256];
} Arena;
typedef struct {
    Str key;
    void *value;
    uint64_t hash;
} Entry;
typedef struct {
    Entry *entries;
    size_t n, cap;
} Map;
typedef struct {
    void *p;
    size_t n, cap;
} Vec;
typedef struct doc2struct_style {
    unsigned flags, clear_flags;
    double font, indent;
    int has_font, has_indent, display_none, vis_hidden;
} Style;
enum { A_STYLE, A_COLSPAN, A_ROWSPAN, A_HREF, A_SRC, A_ALT, A_HIDDEN, A_COUNT };
typedef doc2struct_attributes Attrs;
enum { TEXT, START, END };
enum {
    BOLD = 1,
    ITALIC = 2,
    UNDERLINE = 4,
    CENTERED = 8,
    ALL_CAPS = 16,
    PROPER_CASE = 32,
    FAKE_TABLE = 64,
    STRIKETHROUGH = 128
};
#define TEXT_STYLES DOC2STRUCT_TEXT_STYLES

typedef struct {
    int clip_to_page, detect_decorations, region_layout;
    int font_recovery; /* Default/exact metadata recovery; 2 is the legacy glyphs alias. */
} PdfOptions;

typedef struct {
    int reject_prose_tables, protect_compact_codes, protect_repeated_entries;
    int merge_table_headers, protect_table_section_labels;
    size_t table_lookahead, table_header_rows, table_min_column_rows;
    double table_continuation_gap, continuation_font_tolerance, table_extension_min_fraction;
    double word_gap_height_ratio, table_header_gap_height_ratio;
    size_t prose_min_letters, prose_min_words, prose_min_lines;
    size_t code_max_words, code_min_rows, repeat_min_count;
    double prose_min_width_heights, prose_min_mixed_case_fraction;
    double code_max_width_heights, code_min_fraction, repeat_min_fraction;
} BbOptions;
typedef doc2struct_run Run;
typedef doc2struct_token Token;

#define DS_TOKEN_CHUNK_SIZE 4096
typedef struct TokenChunk {
    struct TokenChunk *next;
    size_t used;
    Token data[DS_TOKEN_CHUNK_SIZE];
} TokenChunk;

typedef struct {
    TokenChunk *first, *last;
    size_t n;
} TokenBuffer;
typedef struct {
    int hide_hidden_attr, hide_visibility;
    size_t max_span;
} Options;
typedef struct doc2struct_regex {
    pcre2_code *code;
    unsigned groups;
    unsigned minimum_length;
    unsigned char first[16]; /* Conservative possible ASCII start bytes. */
    struct doc2struct_regex *next;
} Regex;
typedef struct {
    size_t *indices, count;
} RegexCandidates;
typedef struct {
    RegexCandidates ascii[128];
    Regex **regexes;
} RegexIndex;
typedef struct {
    Str name;
    Regex *rx;
    int level, has_requires, repeat_redundant;
    unsigned requires;
} Header;
typedef struct {
    Regex *rx;
    int needs_href;
} Remove;
typedef doc2struct_column Column;
typedef struct { uint32_t from; Str to; } TokenCharacterMap;
typedef struct {
    double minimum_digit_fraction;
    size_t maximum_changes, map_count;
    TokenCharacterMap *map;
    Regex *require_result;
} TokenNormalization;
typedef struct doc2struct_rules {
    Arena arena;
    Options html;
    PdfOptions pdf;
    BbOptions bb;
    size_t text_tab_size, partialsgml_tab_size;
    Regex *regexes;
    Header *headers;
    size_t nheaders;
    RegexIndex header_index;
    Regex **heading_split_before;
    size_t nheading_split_before;
    RegexIndex heading_split_index;
    unsigned header_styles;
    Remove *remove;
    size_t nremove;
    RegexIndex remove_index;
    Regex **linked_regions;
    size_t nlinked_regions;
    RegexIndex linked_region_index;
    Column *columns;
    size_t ncolumns;
    TokenNormalization *token_normalizations;
    size_t ntoken_normalizations;
    long repeat_threshold;
    Regex *page_label;
    unsigned table_steps;
    int single_row_to_text, title_from_section, unwrap_layout;
    long footnote_lines, preamble_lines, postamble_lines;
    Regex *footnote;
    Regex *annotation_exclude;
    long list_gap_rows, list_tail_rows;
    int collect_hrefs;
    unsigned preserve_styles, heading_styles;
    int join_wrapped_lines, remove_wrap_hyphen, protect_wrapped_headings, infer_headings, heading_use_font_size, merge_adjacent_headings, recognize_inferred_headings;
    int merge_adjacent_text;
    long heading_max_words, formatting_max_gap;
    int protect_years;
} Rules;
typedef struct doc2struct_item {
    Run run;
    int fake_table;
    unsigned casing; /* Lazy facts for assembled, immutable instruction text. */
    Vec *hrefs;
} Item;
typedef doc2struct_matrix Matrix;

typedef struct {
    int index;
    Str title, matched;
} HeaderMatch;
typedef struct {
    Item *items;
    size_t nitems;
    Str display, rule;
    const Rules *header_rules;
    unsigned header_flags;
    HeaderMatch header;
    const RegexIndex *rejected[2];
} TextView;
typedef struct {
    Item *items;
    size_t nitems;
    Matrix matrix;
    int level, predicted, repeat_redundant;
    unsigned attrs;
    Str klass, title;
    struct ListLines *list;
    int listitem, list_kind;
    double list_indent;
    Item *table_cells;
    size_t ntable_cells;
    int layout_text;
    int logical_cells;
    int redundant;
    TextView *text_view;
} Line;

typedef struct ListLines {
    Line *lines;
    size_t n;
} ListLines;
typedef doc2struct_note Note;

enum {
    DS_TRIMMED_CELLS = 1u << 0,
    DS_MERGED_FORMATTING = 1u << 1,
    DS_MERGED_RANGES = 1u << 2,
    DS_EMPTY_ROWS = 1u << 3,
    DS_EMPTY_COLUMNS = 1u << 4,
    DS_SPAN_ROWS = 1u << 5,
    DS_SPAN_COLUMNS = 1u << 6,
    DS_MERGED_HEADERS = 1u << 7,
    DS_TABLE_FORMATTING = 1u << 8,
    DS_TABLE_ALIGNMENT = 1u << 9,
    DS_TABLE_ATTACHMENT = 1u << 10
};
extern const char *ds_cleanup_names[];
typedef doc2struct_row Row;
typedef struct doc2struct_document {
    Arena arena;
    Arena table_scratch;
    Vec runs, rows, lines;
    void *flow;
    int skip_text, skip_blank;
    int retain_table_cells;
    int keep_single_row_tables;
    int collect_hrefs;
    int no_fonts;
    unsigned preserve_styles;
    int join_wrapped_lines;
    TokenBuffer tokens;
    Map styles, tags;
    pcre2_match_data *match;
    size_t match_pairs;
} Document;
typedef int (*TokenSink)(void *, int, Str, const Attrs *);

/* Keep these private helpers visible so literal lengths and short comparisons
 * can be folded at each call site without link-time optimization. */
static inline Str ds_str(const char *s) { return (Str){s, strlen(s)}; }
static inline int ds_eq(Str a, Str b) {
    return a.n == b.n && (!a.n || !memcmp(a.p, b.p, a.n));
}
static inline int ds_is(Str a, const char *s) { return a.p && ds_eq(a, ds_str(s)); }
void *ds_alloc(Arena *, size_t);
void *ds_alloc_uninit(Arena *, size_t);
void ds_arena_free(Arena *);
void ds_arena_reset(Arena *);
size_t ds_arena_capacity(const Arena *);
void ds_pool_clear(ArenaPool *);
void *ds_push(Arena *, Vec *, size_t);
/* Exclusive builders only. Push may relocate the entire buffer and returns
 * an uninitialized slot. Never keep element pointers across pushes. */
void *ds_push_owned(Arena *, Vec *, size_t);
void ds_release_owned(Arena *, Vec *, size_t);
int ds_vec_grow(Arena *, Vec *, size_t);
/* Assign the complete element before reading it; spare capacity is uninitialized.
 * Use this consistently for a vector rather than mixing it with ds_push. */
static inline void *ds_push_uninit(Arena *a, Vec *v, size_t width) {
    if (v->n == v->cap && !ds_vec_grow(a, v, width)) return NULL;
    return (char *)v->p + v->n++ * width;
}
void *ds_map_get(Map *, Str);
void **ds_map_slot(Arena *, Map *, Str);
int ds_map_put(Arena *, Map *, Str, void *);
Str ds_copy(Arena *, Str);
Str ds_cat(Arena *, Str, Str);
Str ds_join(Arena *, Str *, size_t, Str);
Str ds_strip(Str, int);
Str ds_lower(Arena *, Str);
Str ds_rule_text(Arena *, Str);
size_t ds_rule_offset(Str, size_t);
int ds_space(uint32_t);
int ds_upper(Str);
int ds_proper(Str);
int ds_stop_word(Str);
int ds_phone(Str);
uint32_t ds_utf8(const char *, size_t, size_t *);
Str ds_input(Arena *, Str);
Str ds_unescape(Arena *, Str);
int ds_tokenize(Document *, Str, TokenSink, void *);
int ds_store_token(Document *, int, Str, const Attrs *);
Token *ds_new_token(Document *);
int ds_void(Str);
Style *ds_style(Document *, Str);
void *ds_normalizer(Document *, Options);
int ds_normalize_token(void *, int, Str, const Attrs *);
int ds_normalize_finish(void *);
int ds_standardize(Document *, const Rules *);
int ds_list_marker(Str, size_t *);
int ds_list_table(Document *, Line *, Item *, size_t);
int ds_lists(Document *, Vec *);
int ds_list_blocks(Document *);
int ds_list_continuations(Document *, const Rules *);
int ds_keep_href(Document *, Vec **, Str);
int ds_append_hrefs(Document *, Vec **, const Vec *);
int ds_parse(Document *, Str, const Rules *);
/* Contexts have one owner and no worker threads. Initialize once; free each
 * document before destroying its context. Clear releases only cached blocks. */
void ds_parser_init(ParserContext *, size_t);
int ds_parser_parse(ParserContext *, Document *, Str, const Rules *);
void ds_parser_clear(ParserContext *);
int ds_flow_begin(Document *);
int ds_flow_run(Document *, const Run *);
int ds_style_align(Document *,Str,const doc2struct_text_run *,size_t,doc2struct_cell_style *);
int ds_flow_finish(Document *);
Str ds_json(Document *, const Rules *, int, Arena *);
int ds_tables(Document *, const Rules *);
Regex *ds_regex(Rules *, Str, int);
int ds_regex_index(Rules *, RegexIndex *, const void *, size_t, size_t, size_t);
RegexCandidates ds_regex_candidates(const RegexIndex *, Str, size_t);
int ds_match(Document *, Regex *, Str, int);
int ds_search(Document *, Regex *, Str, size_t);
int ds_prefix_possible(Document *, Regex *, Str);
Str ds_group(Document *, Str, unsigned);
Str ds_column_replace(Document *, const Column *, Str);
void ds_rules_free(Rules *);
void ds_document_free(Document *);
unsigned ds_style_bit(Str);
extern const char *ds_table_steps[];
#endif

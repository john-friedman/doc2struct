#include "doc2struct.h"
#include <string.h>
#include <stdio.h>

const char *ds_table_steps[] = {"validate_structure",
                                "merge_formatting_chars",
                                "remove_empty_rows",
                                "remove_empty_columns",
                                "remove_subset_rows_bottom_to_top",
                                "remove_subset_rows_top_to_bottom",
                                "remove_subset_columns_left_to_right",
                                "remove_subset_columns_right_to_left",
                                "merge_duplicate_header_rows_down",
                                NULL};
unsigned ds_style_bit(Str s) {
    static const char *names[] = {"bold",     "italic",      "underline", "centered",
                                  "all_caps", "proper_case", "fake_table", "strikethrough"};
    unsigned i;
    for (i = 0; i < 8; i++)
        if (ds_is(s, names[i]))
            return 1u << i;
    return 0;
}
Regex *ds_regex(Rules *r, Str pattern, int caseless) {
    Regex *rx;
    int error;
    PCRE2_SIZE offset;
    uint32_t options = PCRE2_UTF | PCRE2_UCP;
    char *buf;
    size_t i = 0, j = 0;
    int in_class = 0;
    if (caseless)
        options |= PCRE2_CASELESS;
    if (pattern.n > (SIZE_MAX - 1) / 3) {
        snprintf(r->arena.error, sizeof(r->arena.error), "regex too large");
        return NULL;
    }
    buf = ds_alloc(&r->arena, pattern.n * 3 + 1);
    if (!buf)
        return NULL;
    while (i < pattern.n) {
        if (!in_class && i + 4 <= pattern.n && !memcmp(pattern.p + i, "(?u)", 4)) {
            i += 4;
            continue;
        }
        if (!in_class && i + 4 <= pattern.n && !memcmp(pattern.p + i, "(?a)", 4)) {
            options &= ~PCRE2_UCP;
            i += 4;
            continue;
        }
        if (!in_class && i + 4 <= pattern.n && !memcmp(pattern.p + i, "(?u:", 4)) {
            memcpy(buf + j, "(?:", 3);
            j += 3;
            i += 4;
            continue;
        }
        if (pattern.p[i] == '\\' && i + 1 < pattern.n) {
            char c = pattern.p[i + 1];
            if (c == 'Z') {
                buf[j++] = '\\';
                buf[j++] = 'z';
                i += 2;
                continue;
            }
            if (c == 'u' || c == 'U') {
                size_t count = c == 'u' ? 4 : 8, k;
                if (i + 2 + count <= pattern.n) {
                    buf[j++] = '\\';
                    buf[j++] = 'x';
                    buf[j++] = '{';
                    for (k = 0; k < count; k++)
                        buf[j++] = pattern.p[i + 2 + k];
                    buf[j++] = '}';
                    i += 2 + count;
                    continue;
                }
            }
            buf[j++] = pattern.p[i++];
            buf[j++] = pattern.p[i++];
            continue;
        }
        if (pattern.p[i] == '[')
            in_class = 1;
        else if (pattern.p[i] == ']')
            in_class = 0;
        buf[j++] = pattern.p[i++];
    }
    rx = ds_alloc(&r->arena, sizeof(*rx));
    if (!rx)
        return NULL;
    rx->code = pcre2_compile((PCRE2_SPTR)buf, j, options, &error, &offset, NULL);
    if (!rx->code) {
        PCRE2_UCHAR msg[160];
        pcre2_get_error_message(error, msg, sizeof(msg));
        snprintf(r->arena.error, sizeof(r->arena.error), "native regex at byte %zu: %s",
                 (size_t)offset, (char *)msg);
        return NULL;
    }
    pcre2_pattern_info(rx->code, PCRE2_INFO_CAPTURECOUNT, &rx->groups);
    /* Use the compiler's start information, including nested alternatives.
     * Only reject impossible ASCII inputs; PCRE2 still performs every match
     * and supplies captures. Unknown and non-ASCII starts use the full path. */
    {
        uint32_t type = 0, first = 0;
        const uint8_t *bitmap = NULL;
        memset(rx->first, 255, sizeof(rx->first));
        pcre2_pattern_info(rx->code, PCRE2_INFO_MINLENGTH, &rx->minimum_length);
        pcre2_pattern_info(rx->code, PCRE2_INFO_FIRSTCODETYPE, &type);
        pcre2_pattern_info(rx->code, PCRE2_INFO_FIRSTBITMAP, &bitmap);
        if (!rx->minimum_length) {
            /* A nullable pattern can match before an unrelated first byte. */
        } else if (type == 1) {
            pcre2_pattern_info(rx->code, PCRE2_INFO_FIRSTCODEUNIT, &first);
            if (first < 128) {
                memset(rx->first, 0, sizeof(rx->first));
                rx->first[first / 8] |= (unsigned char)(1u << (first % 8));
                /* Local case options are not exposed by FIRSTCODEUNIT.
                 * Keeping both ASCII cases is a safe over-approximation. */
                if ((first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z')) {
                    first ^= 32;
                    rx->first[first / 8] |= (unsigned char)(1u << (first % 8));
                }
            }
        } else if (bitmap) memcpy(rx->first, bitmap, sizeof(rx->first));
    }
    rx->next = r->regexes;
    r->regexes = rx;
    return rx;
}
int ds_regex_index(Rules *r, RegexIndex *index, const void *items,
                   size_t count, size_t stride, size_t offset) {
    size_t first, i, total = 0, used = 0, *indices;
    if (count > SIZE_MAX / sizeof(*index->regexes)) goto large;
    if (count) {
        index->regexes = ds_alloc_uninit(&r->arena, count * sizeof(*index->regexes));
        if (!index->regexes) return 0;
        for (i = 0; i < count; i++)
            index->regexes[i] = *(Regex *const *)((const char *)items + i * stride + offset);
    }
    for (first = 0; first < 128; first++) {
        for (i = 0; i < count; i++) {
            Regex *rx = index->regexes[i];
            if (rx->first[first / 8] & (1u << (first % 8))) index->ascii[first].count++;
        }
        if (index->ascii[first].count > SIZE_MAX - total) goto large;
        total += index->ascii[first].count;
    }
    if (!total) return 1;
    if (total > SIZE_MAX / sizeof(*indices)) goto large;
    indices = ds_alloc_uninit(&r->arena, total * sizeof(*indices));
    if (!indices) return 0;
    for (first = 0; first < 128; first++) {
        index->ascii[first].indices = indices + used;
        for (i = 0; i < count; i++) {
            Regex *rx = index->regexes[i];
            if (rx->first[first / 8] & (1u << (first % 8))) indices[used++] = i;
        }
    }
    return 1;
large:
    snprintf(r->arena.error, sizeof(r->arena.error), "regex index too large");
    return 0;
}
RegexCandidates ds_regex_candidates(const RegexIndex *index, Str text, size_t count) {
    unsigned char first = text.n ? (unsigned char)text.p[0] : 128;
    return first < 128 ? index->ascii[first] : (RegexCandidates){NULL, count};
}
enum { MATCH_ANCHORED, MATCH_SEARCH, MATCH_PREFIX };
static int match_at(Document *d, Regex *rx, Str text, int mode, size_t offset) {
    int rc;
    size_t need;
    if (!rx)
        return 0;
    if (mode == MATCH_ANCHORED) {
        unsigned char first = text.n ? (unsigned char)text.p[0] : 128;
        if (text.n < rx->minimum_length) return 0;
        if (first < 128 && !(rx->first[first / 8] & (1u << (first % 8)))) return 0;
    }
    need = (size_t)rx->groups + 1;
    if (need > d->match_pairs) {
        pcre2_match_data *next = pcre2_match_data_create((uint32_t)need, NULL);
        if (!next) {
            snprintf(d->arena.error, sizeof(d->arena.error), "out of memory");
            return 0;
        }
        if (d->match)
            pcre2_match_data_free(d->match);
        d->match = next;
        d->match_pairs = need;
    }
    rc = pcre2_match(rx->code, (PCRE2_SPTR)(text.p ? text.p : ""), text.n, offset,
                     PCRE2_NO_UTF_CHECK | (mode == MATCH_SEARCH ? 0 : PCRE2_ANCHORED) |
                     (mode == MATCH_PREFIX ? PCRE2_PARTIAL_HARD : 0), d->match, NULL);
    /* A prefix can only reject a pattern after a definite mismatch. Partial,
     * complete, and unsupported/error results keep the ordinary full path. */
    if (mode == MATCH_PREFIX) return rc != PCRE2_ERROR_NOMATCH;
    if (rc >= 0)
        return 1;
    if (rc != PCRE2_ERROR_NOMATCH) {
        PCRE2_UCHAR msg[160];
        pcre2_get_error_message(rc, msg, sizeof(msg));
        snprintf(d->arena.error, sizeof(d->arena.error), "native regex match: %s", (char *)msg);
    }
    return 0;
}
int ds_match(Document *d, Regex *rx, Str text, int search) {
    return match_at(d, rx, text, search ? MATCH_SEARCH : MATCH_ANCHORED, 0);
}
int ds_prefix_possible(Document *d, Regex *rx, Str text) {
    return match_at(d, rx, text, MATCH_PREFIX, 0);
}
int ds_search(Document *d, Regex *rx, Str text, size_t offset) {
    return match_at(d, rx, text, MATCH_SEARCH, offset);
}
Str ds_group(Document *d, Str text, unsigned group) {
    PCRE2_SIZE *o = pcre2_get_ovector_pointer(d->match);
    if (group >= pcre2_get_ovector_count(d->match) || o[group * 2] == PCRE2_UNSET)
        return (Str){0};
    return (Str){text.p + o[group * 2], o[group * 2 + 1] - o[group * 2]};
}

/* Expand only the first match's replacement, without retaining unmatched
 * subject text. Reuse ds_match's captures; unset optional groups are empty. */
Str ds_column_replace(Document *d, const Column *column, Str input) {
    size_t capacity;
    PCRE2_SIZE used;
    char *buffer;
    int rc;
    uint32_t options = PCRE2_NO_UTF_CHECK | PCRE2_SUBSTITUTE_MATCHED |
        PCRE2_SUBSTITUTE_EXTENDED | PCRE2_SUBSTITUTE_UNSET_EMPTY |
        PCRE2_SUBSTITUTE_REPLACEMENT_ONLY | PCRE2_SUBSTITUTE_OVERFLOW_LENGTH;
    if (!memchr(column->value.p, '\\', column->value.n) &&
        !memchr(column->value.p, '$', column->value.n)) return column->value;
    if (column->value.n == SIZE_MAX || input.n > SIZE_MAX - column->value.n - 1) {
        snprintf(d->arena.error, sizeof(d->arena.error), "column replacement too large");
        return (Str){0};
    }
    capacity = input.n + column->value.n + 1;
    buffer = ds_alloc_uninit(&d->arena, capacity);
    if (!buffer) return (Str){0};
    used = capacity;
    rc = pcre2_substitute(column->rx->code, (PCRE2_SPTR)input.p, input.n, 0,
        options, d->match, NULL, (PCRE2_SPTR)column->value.p, column->value.n,
        (PCRE2_UCHAR *)buffer, &used);
    if (rc == PCRE2_ERROR_NOMEMORY && used > capacity) {
        capacity = used;
        buffer = ds_alloc_uninit(&d->arena, capacity);
        if (!buffer) return (Str){0};
        rc = pcre2_substitute(column->rx->code, (PCRE2_SPTR)input.p, input.n, 0,
            options, d->match, NULL, (PCRE2_SPTR)column->value.p, column->value.n,
            (PCRE2_UCHAR *)buffer, &used);
    }
    if (rc < 0) {
        PCRE2_UCHAR message[160];
        pcre2_get_error_message(rc, message, sizeof(message));
        snprintf(d->arena.error, sizeof(d->arena.error), "column replacement: %s", (char *)message);
        return (Str){0};
    }
    return (Str){buffer, used};
}

#include "doc2struct.h"
#include "scan.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

static int image(const Item *i) { return i->run.src.p != NULL; }
static int empty(const Item *i) { return !image(i) && !ds_strip(i->run.text, 1).n; }
static int same(const Item *a, const Item *b) {
    return a->run.flags == b->run.flags && a->run.has_font == b->run.has_font &&
           (!a->run.has_font || a->run.font == b->run.font);
}
static int append_item(Document *d, Vec *v, Item item) {
    Item *p = ds_push_uninit(&d->arena, v, sizeof(Item));
    if (!p)
        return 0;
    *p = item;
    return 1;
}
static int append_line(Document *d, Vec *v, Line line) {
    Line *p = ds_push_uninit(&d->arena, v, sizeof(Line));
    if (!p)
        return 0;
    *p = line;
    return 1;
}
/* Transform in source order, reusing rows already read. Clone the output only
 * when an expansion would overwrite a row that the pass has not read yet. */
static int write_line(Document *d, Vec *out, const Line *source, size_t read, Line line) {
    if (out->p == source && out->n > read && out->n < out->cap) {
        void *copy = ds_alloc_uninit(&d->arena, out->cap * sizeof(Line));
        if (!copy) return 0;
        memcpy(copy, out->p, out->n * sizeof(Line));
        out->p = copy;
    }
    return append_line(d, out, line);
}
typedef struct {
    Run *run;
    size_t index;
} Ref;
typedef struct {
    Str text;
    Run *first, *font, *indent, *href, *image;
    size_t row, col, rs, cs, index;
    unsigned flags;
    Vec *hrefs;
    doc2struct_cell_style style;
} Cell;
static int compare_ref(const void *a, const void *b) {
    const Ref *x = a, *y = b;
    if (x->run->row != y->run->row)
        return x->run->row < y->run->row ? -1 : 1;
    if (x->run->col != y->run->col)
        return x->run->col < y->run->col ? -1 : 1;
    if (x->run->line != y->run->line)
        return x->run->line < y->run->line ? -1 : 1;
    return x->index < y->index ? -1 : x->index > y->index;
}
static int compare_cell(const void *a, const void *b) {
    const Cell *x = a, *y = b;
    return x->index < y->index ? -1 : x->index > y->index;
}
static Run *cell_run(Run *runs, Ref *refs, size_t i) { return refs ? refs[i].run : runs + i; }
static Str cell_text(Document *d, Run *runs, Ref *refs, size_t i, size_t end) {
    size_t k, total = 0, pos = 0, parts = 0, last_line = 0;
    Str only = ds_str("");
    char *out;
    for (k = i; k < end; k++) {
        Run *r = cell_run(runs, refs, k);
        size_t add = r->text.n;
        if (k > i && r->line != last_line) {
            if (total == SIZE_MAX)
                goto large;
            total++;
            parts++;
        }
        if (r->src.p) {
            if (add > SIZE_MAX - r->src.n - 14)
                goto large;
            add += r->src.n + 14;
            parts += 5;
        } else if (add) {
            parts++;
            only = r->text;
        }
        if (add > SIZE_MAX - total - 1)
            goto large;
        total += add;
        last_line = r->line;
    }
    if (!total)
        return ds_str("");
    if (parts == 1)
        return ds_strip(only, 1);
    out = ds_alloc_uninit(&d->arena, total + 1);
    if (!out)
        return (Str){0};
    for (k = i; k < end; k++) {
        Run *r = cell_run(runs, refs, k);
        if (k > i && r->line != cell_run(runs, refs, k - 1)->line)
            out[pos++] = '\n';
        if (r->src.p) {
            memcpy(out + pos, "[ALT: ", 6);
            pos += 6;
        }
        if (r->text.n) {
            memcpy(out + pos, r->text.p, r->text.n);
            pos += r->text.n;
        }
        if (r->src.p) {
            memcpy(out + pos, ". SRC: ", 7);
            pos += 7;
            if (r->src.n) {
                memcpy(out + pos, r->src.p, r->src.n);
                pos += r->src.n;
            }
            out[pos++] = ']';
        }
    }
    out[pos] = 0;
    return ds_strip((Str){out, pos}, 1);
large:
    snprintf(d->arena.error, sizeof(d->arena.error), "table cell text too large");
    return (Str){0};
}
static int table_line(Document *d, Run *runs, size_t n, Line *out) {
    Ref *refs = NULL;
    Cell *cells, **grid;
    size_t ncells = 0, i, j, k, maxr = 0, maxc = 0, meaningful = 0, lastrow = 0;
    for (i=0;i<n;i++) if (runs[i].logical_cell) out->logical_cells=1;
    for (i = 1; i < n; i++) {
        Run *a = runs + i - 1, *b = runs + i;
        if (a->row > b->row ||
            (a->row == b->row && (a->col > b->col || (a->col == b->col && a->line > b->line))))
            break;
    }
    if (i < n) {
        refs = ds_alloc_uninit(&d->arena, n * sizeof(Ref));
        if (!refs)
            return 0;
        for (i = 0; i < n; i++)
            refs[i] = (Ref){runs + i, i};
        qsort(refs, n, sizeof(Ref), compare_ref);
    }
    for (i = 0; i < n; i = j) {
        Run *r = cell_run(runs, refs, i);
        for (j = i + 1; j < n; j++) {
            Run *x = cell_run(runs, refs, j);
            if (x->row != r->row || x->col != r->col)
                break;
        }
        ncells++;
    }
    cells = ds_alloc(&d->arena, ncells * sizeof(Cell));
    if (!cells)
        return 0;
    for (i = 0, k = 0; i < n; i = j, k++) {
        Run *first = cell_run(runs, refs, i);
        Cell *c = cells + k;
        c->first = first;
        c->row = first->row;
        c->col = first->col;
        c->rs = first->rowspan;
        c->cs = first->colspan;
        c->index = refs ? refs[i].index : i;
        for (j = i; j < n; j++) {
            Run *r = cell_run(runs, refs, j);
            size_t index = refs ? refs[j].index : j;
            if (r->row != c->row || r->col != c->col)
                break;
            if (index < c->index) {
                c->index = index;
                c->rs = r->rowspan;
                c->cs = r->colspan;
            }
            c->flags |= r->flags;
            if (r->has_font)
                c->font = r;
            if (r->has_indent)
                c->indent = r;
            if (r->href.p)
                c->href = r;
            if (r->src.p)
                c->image = r;
            if (!ds_keep_href(d, &c->hrefs, r->href))
                return 0;
        }
        c->text = cell_text(d, runs, refs, i, j);
        if (!c->text.p)
            return 0;
        if (d->preserve_styles) {
            size_t s;
            doc2struct_text_run *source=ds_alloc_uninit(&d->arena,(j-i)*sizeof(*source));
            if (!source) return 0;
            for (s=i;s<j;s++) { Run *r=cell_run(runs,refs,s);source[s-i]=(doc2struct_text_run){r->text,r->flags}; }
            if (!ds_style_align(d,c->text,source,j-i,&c->style)) return 0;
        }
        if (c->row > SIZE_MAX - c->rs || c->col > SIZE_MAX - c->cs)
            goto large;
        if (c->row + c->rs > maxr)
            maxr = c->row + c->rs;
        if (c->col + c->cs > maxc)
            maxc = c->col + c->cs;
    }
    if (maxc && maxr > SIZE_MAX / maxc / sizeof(Str))
        goto large;
    grid = ds_alloc(&d->arena, maxr * maxc * sizeof(Cell *));
    if (!grid)
        return 0;
    for (i = 1; i < ncells; i++)
        if (cells[i - 1].index > cells[i].index)
            break;
    if (i < ncells)
        qsort(cells, ncells, sizeof(Cell), compare_cell);
    for (i = 0; i < ncells; i++)
        if (ds_strip(cells[i].text, 1).n)
            break;
    if (i < ncells) {
        size_t length;
        Str text = ds_strip(cells[i].text, 1);
        if (d->retain_table_cells || (ds_list_marker(text, &length) && length == text.n)) {
            Item *items = ds_alloc(&d->arena, ncells * sizeof(Item));
            if (!items)
                return 0;
            for (i = 0; i < ncells; i++) {
                Cell *c = cells + i;
                items[i].run = *c->first;
                items[i].run.text = c->text;
                items[i].run.src = c->image ? c->image->src : (Str){0};
                items[i].run.flags = c->flags;
                items[i].run.href = c->href ? c->href->href : (Str){0};
                items[i].hrefs = c->hrefs;
                if (c->font) {
                    items[i].run.font = c->font->font;
                    items[i].run.has_font = 1;
                }
                if (c->indent) {
                    items[i].run.indent = c->indent->indent;
                    items[i].run.has_indent = 1;
                }
            }
            if (!ds_list_table(d, out, items, ncells))
                return 0;
            if (d->retain_table_cells) {
                out->table_cells = items;
                out->ntable_cells = ncells;
            }
        }
    }
    for (i = 0; i < ncells; i++) {
        Cell *c = cells + i;
        size_t y, x;
        for (y = 0; y < c->rs; y++)
            for (x = 0; x < c->cs; x++)
                grid[(c->row + y) * maxc + c->col + x] = c;
    }
    for (i = 0; i < maxr; i++) {
        for (j = 0; j < maxc; j++)
            if (grid[i * maxc + j] && grid[i * maxc + j]->text.n)
                break;
        if (j < maxc) {
            meaningful++;
            lastrow = i;
        }
    }
    if (meaningful == 1 && !d->keep_single_row_tables) {
        size_t count = 0;
        Item *items;
        for (j = 0; j < maxc; j++)
            if (grid[lastrow * maxc + j] && grid[lastrow * maxc + j]->text.n)
                count++;
        items = ds_alloc(&d->arena, count * sizeof(Item));
        if (!items)
            return 0;
        for (j = 0, k = 0; j < maxc; j++) {
            Cell *c = grid[lastrow * maxc + j];
            Item *item;
            if (!c || !c->text.n)
                continue;
            item = items + k++;
            item->fake_table = 1;
            item->run = *c->first;
            item->run.text = c->text;
            item->run.src = (Str){0};
            item->run.flags = c->flags;
            item->run.has_font = c->font != NULL;
            item->run.has_indent = c->indent != NULL;
            item->run.href = c->href ? c->href->href : (Str){0};
            item->hrefs = c->hrefs;
            if (c->font) {
                item->run.font = c->font->font;
            }
            if (c->indent) {
                item->run.indent = c->indent->indent;
            }
        }
        out->items = items;
        out->nitems = count;
    } else if (meaningful) {
        Str *texts = ds_alloc_uninit(&d->arena, maxr * maxc * sizeof(Str));
        if (!texts)
            return 0;
        for (i = 0; i < maxr * maxc; i++)
            texts[i] = grid[i] ? grid[i]->text : ds_str("");
        out->matrix = (Matrix){texts, maxr, maxc};
        if (d->preserve_styles) {
            out->matrix.styles=ds_alloc(&d->arena,maxr*maxc*sizeof(*out->matrix.styles));
            if (!out->matrix.styles) return 0;
            for (i=0;i<maxr*maxc;i++) if (grid[i]) out->matrix.styles[i]=grid[i]->style;
        }
    }
    return !d->arena.error[0];
large:
    snprintf(d->arena.error, sizeof(d->arena.error), "table dimensions overflow");
    return 0;
}
static int group(Document *d, Vec *lines) {
    Run *runs = d->runs.p;
    size_t i, j, k;
    for (i = 0; i < d->runs.n; i = j) {
        Line line = {0};
        Vec items = {0};
        for (j = i; j < d->runs.n && runs[j].block == runs[i].block; j++)
            ;
        if (runs[i].in_table) {
            if (!table_line(d, runs + i, j - i, &line))
                return 0;
            if ((line.nitems || line.matrix.nr) && !append_line(d, lines, line))
                return 0;
            continue;
        }
        for (k = i; k < j; k++) {
            Item cur = {runs[k], 0};
            Item *all = items.p;
            size_t q;
            if (!items.n && empty(&cur))
                continue;
            if (!ds_keep_href(d, &cur.hrefs, cur.run.href))
                return 0;
            if (!items.n) {
                if (!append_item(d, &items, cur))
                    return 0;
                continue;
            }
            if (image(&cur) || image(all + items.n - 1)) {
                if (!append_item(d, &items, cur))
                    return 0;
            } else if (empty(&cur) || same(&cur, all + items.n - 1)) {
                if (!ds_append_hrefs(d, &all[items.n - 1].hrefs, cur.hrefs))
                    return 0;
                all[items.n - 1].run.text =
                    ds_cat(&d->arena, all[items.n - 1].run.text, cur.run.text);
            } else {
                int merged = 0;
                for (q = d->preserve_styles ? 0 : items.n; q; q--)
                    if (!image(all + q - 1) && same(&cur, all + q - 1)) {
                        Vec parts = {0};
                        Str *p;
                        size_t x;
                        for (x = q - 1; x < items.n; x++)
                            if (!image(all + x)) {
                                p = ds_push(&d->arena, &parts, sizeof(Str));
                                if (!p)
                                    return 0;
                                *p = all[x].run.text;
                                if (x >= q && !ds_append_hrefs(d, &all[q - 1].hrefs, all[x].hrefs))
                                    return 0;
                            }
                        p = ds_push(&d->arena, &parts, sizeof(Str));
                        if (!p)
                            return 0;
                        *p = cur.run.text;
                        if (!ds_append_hrefs(d, &all[q - 1].hrefs, cur.hrefs))
                            return 0;
                        all[q - 1].run.text = ds_join(&d->arena, parts.p, parts.n, ds_str(""));
                        items.n = q;
                        merged = 1;
                        break;
                    }
                if (!merged && !append_item(d, &items, cur))
                    return 0;
            }
        }
        if (items.n == 1 && !image(items.p))
            ((Item *)items.p)->run.text = ds_strip(((Item *)items.p)->run.text, 1);
        for (k = 0; k < items.n; k++)
            if (!empty((Item *)items.p + k))
                break;
        if (k < items.n) {
            line.items = items.p;
            line.nitems = items.n;
            if (!append_line(d, lines, line))
                return 0;
        }
    }
    return !d->arena.error[0];
}
static Str line_text(Document *, Item *, size_t);
static Str display_text(Document *d, Line *line) {
    TextView *view = line->text_view;
    if (view && view->items == line->items && view->nitems == line->nitems && view->display.p)
        return view->display;
    return line_text(d, line->items, line->nitems);
}
static Str clean_lower(Document *d, Item *item, Str *cached) {
    if (cached && cached->p) return *cached;
    {
        Str text = ds_lower(&d->arena, ds_strip(item->run.text, 1));
        if (cached) *cached = text;
        return text;
    }
}
static double font_stats(Document *, Vec *, int *);
static int header_candidate(Document *, const Rules *, Line *);
static HeaderMatch header_match(Document *, const Rules *, Line *, Str);
static Str rule_text(Document *, Line *);
static TextView *text_view(Document *d, Line *line) {
    TextView *view = line->text_view;
    if (!view || view->items != line->items || view->nitems != line->nitems) {
        view = ds_alloc(&d->arena, sizeof(*view));
        if (!view) return NULL;
        view->items = line->items;
        view->nitems = line->nitems;
        line->text_view = view;
    }
    return view;
}
static Str line_start(const Line *line) {
    size_t i;
    for (i = 0; i < line->nitems; i++) {
        Str text;
        if (image(line->items + i)) continue;
        text = ds_strip(line->items[i].run.text, 0);
        if (!text.n) continue;
        return text;
    }
    return (Str){0};
}
static int start_candidate(const RegexIndex *index, size_t count, Str text) {
    unsigned char first;
    if (!text.n) return count != 0;
    first = (unsigned char)text.p[0];
    if (first >= 128) return count != 0;
    if (first >= 'A' && first <= 'Z') first |= 32;
    return index->ascii[first].count != 0;
}
static int text_candidate(Document *d, const RegexIndex *index, size_t count, Str raw) {
    char prefix[32];
    size_t i, n = 0;
    int space = 0;
    RegexCandidates candidates;
    raw = ds_strip(raw, 0);
    if (!start_candidate(index, count, raw)) return 0;
    if (raw.n < 128) return 1;
    /* Normalize only a bounded ASCII prefix. Its casing is independent of
     * later Unicode text. Incomplete/unknown matches use the full line. */
    for (i = 0; i < sizeof(prefix); i++) {
        unsigned char c = (unsigned char)raw.p[i];
        if (c >= 128) break;
        if (ds_ascii_space(c)) { space = n != 0; continue; }
        if (space) prefix[n++] = ' ';
        prefix[n++] = c >= 'A' && c <= 'Z' ? (char)(c + 32) : (char)c;
        space = 0;
    }
    if (!n) return 1;
    candidates = ds_regex_candidates(index, (Str){prefix,n}, count);
    for (i = 0; i < candidates.count; i++) {
        size_t k = candidates.indices ? candidates.indices[i] : i;
        if (ds_prefix_possible(d, index->regexes[k], (Str){prefix,n})) return 1;
    }
    return 0;
}
static int line_candidate(Document *d, const RegexIndex *index, size_t count, Line *line) {
    TextView *view = line->text_view;
    Str raw = line_start(line);
    if (view && view->items == line->items && view->nitems == line->nitems &&
        (view->rejected[0] == index || view->rejected[1] == index)) return 0;
    if (!start_candidate(index, count, raw)) return 0;
    if (text_candidate(d, index, count, raw)) return 1;
    /* Only long lines use partial matching; cheap byte rejects need no cache. */
    if (raw.n < 128) return 0;
    view = text_view(d, line);
    if (view) {
        if (!view->rejected[0]) view->rejected[0] = index;
        else if (!view->rejected[1]) view->rejected[1] = index;
    }
    return 0;
}
static int semantic_heading(const Run *run) {
    return run->tag.n == 2 && run->tag.p[0] == 'h' &&
           run->tag.p[1] >= '1' && run->tag.p[1] <= '6';
}
static int clean(Document *d, const Rules *r, Vec *lines) {
    Map counts = {0}, labels = {0};
    Vec out = *lines;
    out.n = 0;
    Line *all = lines->p;
    Str *lower = NULL;
    size_t **item_counts = NULL;
    size_t *offsets = NULL;
    size_t i, j, k, distinct_labels = 0;
    int dominant = 0, preserve_headers = 0, linked_region = 0;
    double common = r->page_label ? font_stats(d, lines, &dominant) : 0;
    for (i = 0; i < r->nheaders; i++)
        if (r->headers[i].repeat_redundant) preserve_headers = 1;
    /* The original slices are immutable throughout cleanup. Reuse lowercase
     * views between page-label detection, repetition counting and removal. */
    if (lines->n && (r->repeat_threshold || r->page_label)) {
        size_t count = 0;
        offsets = ds_alloc_uninit(&d->arena, lines->n * sizeof(size_t));
        if (!offsets) return 0;
        for (i = 0; i < lines->n; i++) {
            offsets[i] = count;
            if (all[i].nitems > SIZE_MAX - count) return 0;
            count += all[i].nitems;
        }
        if (count > SIZE_MAX / sizeof(Str)) return 0;
        lower = ds_alloc(&d->arena, count * sizeof(Str));
        if (!lower) return 0;
        if (r->repeat_threshold) {
            item_counts = ds_alloc(&d->arena, count * sizeof(*item_counts));
            if (!item_counts) return 0;
        }
    }
    for (i = 0; r->page_label && i < lines->n; i++) {
        Line *line = all + i;
        Str text;
        if (line->matrix.nr || line->listitem || !line->nitems || image(line->items))
            continue;
        text = line->nitems == 1 ? clean_lower(d, line->items, lower ? lower + offsets[i] : NULL) :
               ds_lower(&d->arena, ds_strip(line_text(d, line->items, line->nitems), 1));
        if (ds_match(d, r->page_label, text, 0) && !ds_map_get(&labels, text)) {
            if (!ds_map_put(&d->arena, &labels, text, line->items))
                return 0;
            distinct_labels++;
        }
    }
    for (i = 0; r->repeat_threshold && i < lines->n; i++) {
        if (all[i].matrix.nr || all[i].listitem)
            continue;
        for (j = 0; j < all[i].nitems; j++) {
            Item *it = all[i].items + j;
            Str text = clean_lower(d, it, lower ? lower + offsets[i] + j : NULL);
            size_t *count;
            if (!text.n || image(it) || all[i].listitem)
                continue;
            void **slot = ds_map_slot(&d->arena, &counts, text);
            if (!slot) return 0;
            count = *slot;
            if (!count) {
                count = ds_alloc(&d->arena, sizeof(size_t));
                if (!count) return 0;
                *slot = count;
            }
            (*count)++;
            item_counts[offsets[i] + j] = count;
        }
    }
    for (i = 0; i < lines->n; i++) {
        Line line = all[i];
        size_t start = 0;
        int previous = -1, page_label = 0, whole_line = 0, preserve_repeat = 0;
        if (line.matrix.nr || line.listitem) {
            linked_region = 0;
            if (!write_line(d, &out, all, i, line))
                return 0;
            continue;
        }
        /* A configured navigation marker starts a run of fully linked rows.
         * The first ordinary content row ends it; text is always retained. */
        if (r->nlinked_regions && (linked_region ||
            line_candidate(d, &r->linked_region_index, r->nlinked_regions, &line))) {
            int linked = line.nitems != 0, content = 0, marker = 0;
            for (j = 0; j < line.nitems; j++) {
                if (image(line.items + j)) linked = 0;
                if (!empty(line.items + j)) {
                    content = 1;
                    if (!line.items[j].run.href.n) linked = 0;
                }
            }
            if (line_candidate(d, &r->linked_region_index, r->nlinked_regions, &line)) {
                Str text = rule_text(d, &line);
                RegexCandidates candidates = ds_regex_candidates(&r->linked_region_index, text, r->nlinked_regions);
                for (j = 0; !marker && j < candidates.count; j++) {
                    size_t index = candidates.indices ? candidates.indices[j] : j;
                    marker = ds_match(d, r->linked_regions[index], text, 0);
                }
            }
            if (marker) linked_region = whole_line = 1;
            else if (content && linked_region) {
                if (linked) whole_line = 1;
                else linked_region = 0;
            }
        }
        /* Repetition policy needs the first real structural heading intact.
         * Its later continuations are classified within the active section,
         * rather than removing every occurrence by document-wide frequency. */
        if (preserve_headers && r->repeat_threshold && header_candidate(d, r, &line)) {
            int repeated = 0;
            for (j = 0; !repeated && j < line.nitems; j++) {
                size_t *count = item_counts[offsets[i] + j];
                repeated = count && (r->repeat_threshold < 0 || *count >= (size_t)r->repeat_threshold);
            }
            if (repeated) {
                HeaderMatch match = header_match(d, r, &line, rule_text(d, &line));
                preserve_repeat = match.index >= 0 && r->headers[match.index].repeat_redundant;
            }
        }
        /* A fully matched decoration can span several formatting runs. Prefix
         * matches remain piece-local so neighboring prose is never discarded. */
        if (line.nitems > 1 && !whole_line &&
            line_candidate(d, &r->remove_index, r->nremove, &line)) {
            Str start = line_start(&line);
            unsigned char first = start.n ? (unsigned char)start.p[0] : 128;
            int linked = 1, has_image = 0, possible = 0;
            if (first >= 'A' && first <= 'Z') first |= 32;
            RegexCandidates candidates = first < 128 ? r->remove_index.ascii[first] : (RegexCandidates){NULL, r->nremove};
            for (j = 0; j < line.nitems; j++) {
                if (image(line.items + j)) has_image = 1;
                if (!line.items[j].run.href.n && !empty(line.items + j)) linked = 0;
            }
            for (k = 0; !has_image && !possible && k < candidates.count; k++) {
                size_t index = candidates.indices ? candidates.indices[k] : k;
                possible = !r->remove[index].needs_href || linked;
            }
            if (possible) {
                Str text = rule_text(d, &line);
                candidates = ds_regex_candidates(&r->remove_index, text, r->nremove);
                for (k = 0; !whole_line && k < candidates.count; k++) {
                    size_t index = candidates.indices ? candidates.indices[k] : k;
                    if ((!r->remove[index].needs_href || linked) &&
                        ds_match(d, r->remove[index].rx, text, 0) && ds_group(d, text, 0).n == text.n)
                        whole_line = 1;
                }
            }
        }
        if (r->page_label && line.nitems && !image(line.items) &&
            !semantic_heading(&line.items[0].run)) {
            Run *first = &line.items[0].run;
            int big = dominant && first->has_font && first->font > 1.2 * common;
            int small = dominant && first->has_font && first->font < common;
            if (!big && (small || distinct_labels >= 3)) {
                Str text = line.nitems == 1 ? clean_lower(d, line.items, lower ? lower + offsets[i] : NULL) :
                           ds_lower(&d->arena, ds_strip(line_text(d, line.items, line.nitems), 1));
                page_label = ds_match(d, r->page_label, text, 0);
            }
        }
        for (j = 0; j < line.nitems; j++) {
            Item it = line.items[j];
            Str text;
            size_t *count;
            int redundant = 0;
            if (!image(&it)) {
                text = clean_lower(d, &it, lower ? lower + offsets[i] + j : NULL);
                count = item_counts ? item_counts[offsets[i] + j] : ds_map_get(&counts, text);
                redundant = whole_line || page_label || (!preserve_repeat && count && r->repeat_threshold &&
                    (r->repeat_threshold < 0 || *count >= (size_t)r->repeat_threshold));
                /* Empty href attributes also occur on real section anchors;
                 * they are not evidence of a navigation target. */
                RegexCandidates candidates = ds_regex_candidates(&r->remove_index, text, r->nremove);
                for (k = 0; !redundant && k < candidates.count; k++) {
                    size_t index = candidates.indices ? candidates.indices[k] : k;
                    if ((!r->remove[index].needs_href || it.run.href.n) &&
                        ds_match(d, r->remove[index].rx, text, 0))
                        redundant = 1;
                }
            }
            /* Preserve both sides of a mixed line, in source order. A matched
             * piece must not discard its neighbors or promote them to headings. */
            if (previous >= 0 && redundant != previous) {
                Line part = line;
                part.items += start;
                part.nitems = j - start;
                part.redundant = previous;
                if (!write_line(d, &out, all, i, part))
                    return 0;
                start = j;
            }
            previous = redundant;
        }
        if (line.nitems) {
            line.items += start;
            line.nitems -= start;
            line.redundant = previous;
            if (!write_line(d, &out, all, i, line))
                return 0;
        }
    }
    *lines = out;
    return !d->arena.error[0];
}
static double font_stats(Document *d, Vec *lines, int *dominant) {
    Map counts = {0};
    size_t i, best = 0, eligible = lines->n;
    double common = 0;
    Line *all = lines->p;
    *dominant = 0;
    if (d->no_fonts) return 0;
    for (i = 0; i < lines->n; i++)
        if (all[i].redundant)
            eligible--;
    for (i = 0; i < lines->n; i++)
        if (all[i].nitems && !all[i].redundant) {
            Item *f = all[i].items;
            size_t *count;
            Str key;
            if (image(f) || !f->run.has_font)
                continue;
            key = (Str){(const char *)&f->run.font, sizeof(double)};
            count = ds_map_get(&counts, key);
            if (!count) {
                count = ds_alloc(&d->arena, sizeof(size_t));
                if (!count || !ds_map_put(&d->arena, &counts, key, count))
                    return 0;
            }
            (*count)++;
        }
    /* Iterate in source order to preserve Python's first-seen tie breaking. */
    for (i = 0; i < lines->n; i++)
        if (all[i].nitems && !all[i].redundant) {
            Item *f = all[i].items;
            size_t *count;
            if (image(f) || !f->run.has_font)
                continue;
            count = ds_map_get(&counts, (Str){(char *)&f->run.font, sizeof(double)});
            if (count && *count > best) {
                best = *count;
                common = f->run.font;
            }
        }
    *dominant = best > eligible * .5;
    return common;
}
enum { CASING_KNOWN = 128 };
static unsigned attrs(Item *i) {
    unsigned flags = i->run.flags;
    if (!i->casing) {
        i->casing = CASING_KNOWN; /* Cache negative results as well. */
        if (ds_upper(i->run.text)) i->casing |= ALL_CAPS;
        else if (ds_proper(i->run.text)) i->casing |= PROPER_CASE;
    }
    flags |= i->casing & (ALL_CAPS | PROPER_CASE);
    if (i->fake_table)
        flags |= FAKE_TABLE;
    return flags;
}
static int phone_line(Document *d, Line *line) {
    Str first = line->nitems ? ds_strip(line->items[0].run.text, 0) : (Str){0};
    return first.n && first.p[0] == '(' && ds_phone(display_text(d, line));
}
/* Consult compiled candidates before normalizing ordinary body paragraphs. */
static int header_candidate(Document *d, const Rules *r, Line *line) {
    return line_start(line).n && line_candidate(d, &r->header_index, r->nheaders, line);
}
/* Rules see the complete logical line, with HTML whitespace normalized.
 * Display text retains its original whitespace and capitalization. */
static Str rule_text(Document *d, Line *line) {
    TextView *view = text_view(d, line);
    if (!view) return (Str){0};
    if (!view->display.p) view->display = line_text(d, line->items, line->nitems);
    if (!view->rule.p) view->rule = ds_rule_text(&d->arena, view->display);
    return view->rule;
}
static Str header_title(Document *d, const Header *h, Str text) {
    unsigned g;
    size_t size = h->name.n, offset;
    char *title;
    if (!h->rx->groups) return h->name;
    for (g = 1; g <= h->rx->groups; g++) {
        size_t n = ds_group(d, text, g).n;
        if (n >= SIZE_MAX - size) {
            snprintf(d->arena.error, sizeof(d->arena.error), "text too large");
            return (Str){0};
        }
        size += n;
    }
    title = ds_alloc_uninit(&d->arena, size + 1);
    if (!title) return (Str){0};
    if (h->name.n) memcpy(title, h->name.p, h->name.n);
    offset = h->name.n;
    for (g = 1; g <= h->rx->groups; g++) {
        Str value = ds_group(d, text, g);
        if (value.n) memcpy(title + offset, value.p, value.n);
        offset += value.n;
    }
    title[size] = 0;
    return (Str){title, size};
}
static HeaderMatch header_match(Document *d, const Rules *r, Line *line, Str text) {
    size_t i;
    unsigned flags = line->nitems ? attrs(line->items) : 0;
    TextView *view = line->text_view;
    RegexCandidates candidates;
    HeaderMatch result = {-1};
    if (view && (view->items != line->items || view->nitems != line->nitems ||
                 view->rule.p != text.p || view->rule.n != text.n)) view = NULL;
    if (view && view->header_rules == r && view->header_flags == flags)
        return view->header;
    candidates = ds_regex_candidates(&r->header_index, text, r->nheaders);
    for (i = 0; i < candidates.count; i++) {
        size_t j = candidates.indices ? candidates.indices[i] : i;
        Header *h = r->headers + j;
        /* Explicit requirements override the shared any-style policy; an
         * explicit empty array permits unstyled structural headings. */
        int styled = h->has_requires ? (h->requires & flags) == h->requires :
                     (!r->header_styles || (r->header_styles & flags));
        if (styled && ds_match(d, h->rx, text, 0)) {
            result.index = (int)j;
            result.matched = ds_group(d, text, 0);
            result.title = header_title(d, h, text);
            break;
        }
    }
    /* Later stages reuse the result without restoring shared regex captures. */
    if (view) { view->header_rules = r; view->header_flags = flags; view->header = result; }
    return result;
}
static int item_label(Str text) {
    size_t i = 4, count = 0;
    if (text.n < 5 || memcmp(text.p, "item", 4))
        return 0;
    while (i < text.n) {
        size_t start;
        while (i < text.n && (text.p[i] == ' ' || text.p[i] == ','))
            i++;
        start = i;
        while (i < text.n && text.p[i] >= '0' && text.p[i] <= '9')
            i++;
        if (start == i || i - start > 3)
            return 0;
        if (i < text.n && text.p[i] == '.')
            i++;
        if (i < text.n && text.p[i] >= 'a' && text.p[i] <= 'z')
            i++;
        if (i < text.n && text.p[i] == '.')
            i++;
        if (i < text.n && text.p[i] != ' ' && text.p[i] != ',')
            return 0;
        count++;
    }
    return count != 0;
}
/* Count only when a caller sets a bound; do not allocate normalized text. */
static int heading_size(const Rules *r, const Line *line) {
    size_t i,j,words=0;int in_word=0;
    if(!r->heading_max_words)return 1;
    for(i=0;i<line->nitems;i++)for(j=0;j<line->items[i].run.text.n;j++) {
        unsigned char c=(unsigned char)line->items[i].run.text.p[j];
        int blank=c==' '||c=='\n'||c=='\r'||c=='\t';
        if(!blank&&!in_word&&++words>(size_t)r->heading_max_words)return 0;
        in_word=!blank;
    }
    return 1;
}
static int protected_wrap_heading(Document *d,const Rules *r,Line *line) {
    if(!r->protect_wrapped_headings || !line->nitems || line->layout_text)return 0;
    if(header_candidate(d, r,line) && header_match(d,r,line,rule_text(d,line)).index>=0)return 1;
    return r->infer_headings && heading_size(r,line) &&
        (attrs(line->items)&r->heading_styles) && !phone_line(d,line);
}
/* Join adapter continuations marked by geometry, before heading inference. */
static int wrapped_lines(Document *d,const Rules *r,Vec *lines) {
    Line *all=lines->p;size_t i,j,k,kept=0;
    if(!r->join_wrapped_lines)return 1;
    for(i=0;i<lines->n;i=j) {
        Line line=all[i];size_t count=line.nitems;
        j=i+1;
        if(!line.matrix.nr&&!line.listitem&&line.nitems&&!image(line.items)&&!protected_wrap_heading(d,r,&line))
            for(;j<lines->n;j++) {
                Line *next=all+j,*previous=all+j-1;Str tail;
                if(next->matrix.nr||next->listitem||!next->nitems||image(next->items)||
                   !next->items[0].run.soft_break||previous->matrix.nr||!previous->nitems)break;
                if(header_candidate(d, r,next)&&header_match(d,r,next,rule_text(d,next)).index>=0)break;
                if(protected_wrap_heading(d,r,next))break;
                tail=ds_strip(previous->items[previous->nitems-1].run.text,1);
                if(!tail.n||strchr(".!?;:",tail.p[tail.n-1]))break;
                if(count>SIZE_MAX-next->nitems-1)return 0;
                count+=next->nitems+1;
            }
        if(j>i+1) {
            Item *items;size_t n=0;
            if(count>SIZE_MAX/sizeof(Item))return 0;
            items=ds_alloc(&d->arena,count*sizeof(Item));
            if(!items)return 0;
            for(k=i;k<j;k++) {
                if(k>i) {
                    Str *tail=&items[n-1].run.text;Str first=ds_strip(all[k].items[0].run.text,1);
                    int hyphen=tail->n&&tail->p[tail->n-1]=='-';
                    if(hyphen&&r->remove_wrap_hyphen&&first.n&&first.p[0]>='a'&&first.p[0]<='z')tail->n--;
                    if(!hyphen){Item blank={0};blank.run.text=ds_str(" ");items[n++]=blank;}
                }
                memcpy(items+n,all[k].items,all[k].nitems*sizeof(Item));n+=all[k].nitems;
            }
            line.items=items;line.nitems=n;line.text_view=NULL;
        }
        all[kept++]=line;
    }
    lines->n=kept;return !d->arena.error[0];
}
static int compare_offset(const void *a, const void *b) {
    size_t x = *(const size_t *)a, y = *(const size_t *)b;
    return x < y ? -1 : x > y;
}
/* Slice source items rather than replacing a line by its normalized string. */
static int heading_slice(Document *d, Vec *out, const Line *source, size_t read, Line line, size_t start, size_t end) {
    Vec items = {0};
    size_t i, offset = 0;
    int fake = line.nitems && line.items[0].fake_table;
    for (i = 0; i < line.nitems; i++) {
        Item item = line.items[i];
        Str text = fake ? ds_strip(item.run.text, 0) : item.run.text;
        size_t left, right;
        if (fake && i) {
            if (offset >= start && offset < end) {
                Item blank = {0};
                blank.run.text = ds_str(" ");
                if (!append_item(d, &items, blank)) return 0;
            }
            offset++;
        }
        left = start > offset ? start - offset : 0;
        right = end > offset ? end - offset : 0;
        if (right > text.n) right = text.n;
        if (left < right) {
            item.run.text = (Str){text.p + left, right - left};
            item.fake_table = 0;
            item.casing = 0;
            if (!append_item(d, &items, item)) return 0;
        }
        offset += text.n;
        if (offset >= end) break;
    }
    line.items = items.p;
    line.nitems = items.n;
    line.text_view = NULL;
    return !items.n || write_line(d, out, source, read, line);
}
static int split_headings(Document *d, const Rules *r, Vec *lines) {
    Vec out = *lines;
    out.n = 0;
    Line *all = lines->p;
    size_t i, j;
    if (!r->nheading_split_before) return 1;
    for (i = 0; i < lines->n; i++) {
        Line line = all[i];
        Vec cuts = {0};
        Str text, display;
        int eligible = !line.redundant && !line.layout_text && !line.matrix.nr &&
                       !line.listitem && line.nitems;
        for (j = 0; eligible && j < line.nitems; j++)
            if (image(line.items + j)) eligible = 0;
        if (!eligible || !line_candidate(d, &r->heading_split_index, r->nheading_split_before, &line)) {
            if (!write_line(d, &out, all, i, line)) return 0;
            continue;
        }
        text = rule_text(d, &line);
        /* Only scan inside rows whose beginning is a configured heading.
         * Ordinary prose and cross-references need no global regex searches. */
        eligible = 0;
        {
            RegexCandidates candidates = ds_regex_candidates(&r->heading_split_index, text, r->nheading_split_before);
            for (j = 0; !eligible && j < candidates.count; j++) {
                size_t index = candidates.indices ? candidates.indices[j] : j;
                eligible = ds_match(d, r->heading_split_before[index], text, 0);
            }
        }
        if (!eligible) {
            if (!write_line(d, &out, all, i, line)) return 0;
            continue;
        }
        for (j = 0; j < r->nheading_split_before; j++) {
            size_t offset = 0;
            while (offset < text.n && ds_search(d, r->heading_split_before[j], text, offset)) {
                Str match = ds_group(d, text, 0);
                size_t at = (size_t)(match.p - text.p), step;
                size_t *cut = ds_push(&d->arena, &cuts, sizeof(size_t));
                if (!cut) return 0;
                *cut = at;
                if (at >= text.n) break;
                ds_utf8(text.p + at, text.n - at, &step);
                offset = at + (match.n ? match.n : step);
            }
        }
        if (cuts.n > 1) qsort(cuts.p, cuts.n, sizeof(size_t), compare_offset);
        if (cuts.n > 1 && !*(size_t *)cuts.p) {
            size_t start = 0;
            display = display_text(d, &line);
            for (j = 1; j < cuts.n; j++) {
                size_t end = ds_rule_offset(display, ((size_t *)cuts.p)[j]);
                if (end <= start || end >= display.n) continue;
                if (!heading_slice(d, &out, all, i, line, start, end)) return 0;
                start = end;
            }
            if (!heading_slice(d, &out, all, i, line, start, display.n)) return 0;
        } else if (!write_line(d, &out, all, i, line)) return 0;
    }
    *lines = out;
    return !d->arena.error[0];
}

static int split(Document *d, const Rules *r, Vec *lines) {
    Vec out = *lines;
    out.n = 0;
    Line *all = lines->p;
    int dominant = 0;
    double common = r->heading_use_font_size ? font_stats(d, lines, &dominant) : 0;
    size_t i;
    for (i = 0; i < lines->n; i++) {
        Line line = all[i];
        if (line.redundant) {
            if (!write_line(d, &out, all, i, line))
                return 0;
            continue;
        }
        if (!line.layout_text && line.nitems && !image(line.items) && header_candidate(d, r, &line) &&
            header_match(d, r, &line, rule_text(d, &line)).index >= 0) {
            /* Precise explicit section rules take precedence over inferred
             * enumeration. Lists still precede heuristic heading prediction. */
            line.listitem = 0;
            if (!write_line(d, &out, all, i, line))
                return 0;
            continue;
        }
        if (!line.layout_text && !line.listitem && line.nitems > 1 && !image(line.items) && !phone_line(d, &line) &&
            r->infer_headings && heading_size(r, &line) &&
            ((attrs(line.items) & r->heading_styles) ||
             (dominant && line.items[0].run.has_font && line.items[0].run.font > common * 1.2))) {
            Line first = line;
            first.nitems = 1;
            if (!write_line(d, &out, all, i, first))
                return 0;
            line.items++;
            line.nitems--;
        }
        if (!write_line(d, &out, all, i, line))
            return 0;
    }
    *lines = out;
    return !d->arena.error[0];
}
/* Require evidence of multiple sentences before demoting long italic text.
 * A single full-sentence risk heading must retain its heading status. */
static int italic_prose(Document *d, Line *line, int big) {
    Item *first = line->nitems ? line->items : NULL;
    Str text;
    size_t i, words = 0;
    int in_word = 0;
    if (!first || big || !(first->run.flags & ITALIC) ||
        (first->run.flags & (BOLD | CENTERED | UNDERLINE)) || semantic_heading(&first->run))
        return 0;
    text = ds_strip(display_text(d, line), 1);
    for (i = 0; i < text.n; i++) {
        int space = text.p[i] == ' ' || text.p[i] == '\n' || text.p[i] == '\t';
        if (!space && !in_word)
            words++;
        in_word = !space;
    }
    if (words < 28 || text.n < 160)
        return 0;
    for (i = 1; i + 2 < text.n; i++)
        if ((text.p[i] == '.' || text.p[i] == '?' || text.p[i] == '!') &&
            text.p[i + 1] == ' ' && text.p[i + 2] >= 'A' && text.p[i + 2] <= 'Z') {
            size_t start = i;
            while (start && text.p[start - 1] >= 'a' && text.p[start - 1] <= 'z')
                start--;
            if (i - start >= 3 && (!start || text.p[start - 1] == ' '))
                return 1;
        }
    return 0;
}
static int classify(Document *d, const Rules *r, Vec *lines) {
    Line *all = lines->p;
    int dominant = 0, predicted = 0, section = -1, attr_levels[128], next = 0;
    double common = r->heading_use_font_size ? font_stats(d, lines, &dominant) : 0;
    size_t i, j;
    for (i = 0; i < 128; i++)
        attr_levels[i] = -1;
    if (r->nheaders) {
        predicted = r->headers[0].level + 1;
        for (i = 1; i < r->nheaders; i++)
            if (r->headers[i].level >= predicted)
                predicted = r->headers[i].level + 1;
    }
    for (i = 0; i < lines->n; i++) {
        Line *ln = all + i;
        Item *first = ln->nitems ? ln->items : NULL;
        ln->level = -1;
        ln->repeat_redundant = 0;
        ln->klass = ds_str("text");
        if (ln->redundant) {
            ln->klass = ds_str("redundant");
            continue;
        }
        if (ln->listitem) {
            ln->klass = ds_str("listitem");
            continue;
        }
        if (first && !image(first)) {
            int big = dominant && first->run.has_font && first->run.font > 1.2 * common;
            HeaderMatch match = {-1};
            Str text;
            ln->attrs = attrs(first);
            if (!ln->layout_text && header_candidate(d, r, ln)) {
                text = rule_text(d, ln);
                match = header_match(d, r, ln, text);
            }
            if (match.index >= 0) {
                Header *h = r->headers + match.index;
                ln->title = match.title;
                ln->repeat_redundant = h->repeat_redundant;
                ln->level = h->level;
                ln->klass = h->name;
            } else if (dominant && first->run.has_font && first->run.font < common) {
                ln->level = -2;
                ln->klass = ds_str("textsmall");
                ln->attrs = 0;
            } else if (r->infer_headings && heading_size(r, ln) &&
                       !ln->layout_text && (big || (ln->attrs & r->heading_styles)) &&
                       !phone_line(d, ln) && !italic_prose(d, ln, big)) {
                ln->level = predicted;
                ln->klass = ds_str("predicted header");
                ln->predicted = 1;
            }
        }
    }
    /* A continued explicit heading belongs to the active section. Suppress it
     * before it can reset predicted-heading levels or the document stack. */
    {
        Vec active = {0};
        size_t kept = 0;
        for (i = 0; i < lines->n; i++) {
            Line ln = all[i];
            if (!ln.predicted && ln.level >= 0 && ln.title.n) {
                Line *parents = active.p, *previous = NULL, *slot;
                Str text = rule_text(d, &ln);
                int continued = 0, bare = 1;
                size_t q, used = 0;
                for (q = 0; q + 9 <= text.n; q++)
                    if ((!q || text.p[q - 1] < 'a' || text.p[q - 1] > 'z') &&
                        !memcmp(text.p + q, "continued", 9) &&
                        ds_strip((Str){text.p + q + 9, text.n - q - 9}, 0).n <= 2)
                        continued = 1;
                for (q = 0; q < text.n; q++)
                    if (text.p[q] != ' ' && text.p[q] != '.') {
                        if (used >= ln.title.n || text.p[q] != ln.title.p[used])
                            bare = 0;
                        used++;
                    }
                bare = bare && used == ln.title.n;
                bare = bare || item_label(text);
                if (bare && dominant && ln.items[0].run.has_font &&
                    ln.items[0].run.font < common) {
                    int upcoming = 0;
                    for (q = i + 1; q < lines->n && q < i + 5; q++)
                        if (!all[q].predicted && ds_eq(all[q].title, ln.title) &&
                            ds_eq(all[q].klass, ln.klass)) {
                            upcoming = 1;
                            break;
                        }
                    if (upcoming) {
                        ln.redundant = 1;
                        ln.level = -1;
                        ln.klass = ds_str("redundant");
                        ln.title = (Str){0};
                        all[kept++] = ln;
                        continue;
                    }
                }
                for (q = active.n; q; q--)
                    if (parents[q - 1].level == ln.level) {
                        previous = parents + q - 1;
                        break;
                    }
                if (previous && ds_eq(previous->title, ln.title) &&
                    ds_eq(previous->klass, ln.klass) &&
                    (continued || (ln.repeat_redundant &&
                                   (ln.repeat_redundant == 2 || bare || ds_eq(rule_text(d, previous), text))) ||
                     (bare && dominant && ln.items[0].run.has_font &&
                                   ln.items[0].run.font < common))) {
                    ln.redundant = 1;
                    ln.level = -1;
                    ln.klass = ds_str("redundant");
                    ln.title = (Str){0};
                    all[kept++] = ln;
                    continue;
                }
                while (active.n && ((Line *)active.p)[active.n - 1].level >= ln.level)
                    active.n--;
                slot = ds_push_uninit(&d->arena, &active, sizeof(Line));
                if (!slot)
                    return 0;
                *slot = ln;
            }
            all[kept++] = ln;
        }
        lines->n = kept;
    }
    for (i = 0; i < lines->n; i++) {
        Line *ln = all + i;
        if (ln->listitem)
            continue;
        if (!ln->predicted && ln->level >= 0) {
            if (ln->level <= section) {
                for (j = 0; j < 128; j++)
                    attr_levels[j] = -1;
                next = 0;
            }
            section = ln->level;
        } else if (ln->predicted) {
            unsigned key = ln->attrs & (127 & ~FAKE_TABLE);
            if (attr_levels[key] < 0)
                attr_levels[key] = predicted + next++;
            ln->level = attr_levels[key];
        }
    }
    return !d->arena.error[0];
}
static Str line_text(Document *d, Item *items, size_t n) {
    size_t i, count = 0;
    Str *parts;
    int fake = n && items[0].fake_table;
    for (i = 0; i < n; i++)
        if (!image(items + i))
            count++;
    if (!count)
        return ds_str("");
    if (count == 1) {
        for (i = 0; i < n; i++)
            if (!image(items + i))
                return fake ? ds_strip(items[i].run.text, 0) : items[i].run.text;
    }
    parts = ds_alloc_uninit(&d->arena, count * sizeof(Str));
    if (!parts)
        return (Str){0};
    for (i = 0, count = 0; i < n; i++)
        if (!image(items + i))
            parts[count++] = fake ? ds_strip(items[i].run.text, 0) : items[i].run.text;
    return ds_join(&d->arena, parts, count, fake ? ds_str(" ") : ds_str(""));
}
static int layout_number(Str text) {
    size_t i, k;
    int digit = 0;
    for (i = 0; i < text.n; i += k) {
        uint32_t c = ds_utf8(text.p + i, text.n - i, &k);
        if (c >= '0' && c <= '9') {
            digit = 1;
            continue;
        }
        if (!ds_space(c) && c != '$' && c != '%' && c != '.' && c != ',' &&
            c != '(' && c != ')' && c != '+' && c != '-' && c != 0x2013 && c != 0x2014)
            return 0;
    }
    return digit;
}
/* Optional, rule-driven layout-table recovery. Work with original cells, not
 * span-expanded strings, so content is emitted once and styles remain usable.
 * Explicit section rows plus substantial prose are required; numeric tables
 * and tables of contents retain their matrix representation. */
static int layout_tables(Document *d, const Rules *r, Vec *lines) {
    Vec out = {0};
    Line *all = lines->p;
    size_t i;
    if (!r->unwrap_layout || !r->nheaders)
        return 1;
    for (i = 0; i < lines->n; i++)
        if (all[i].matrix.nr && all[i].ntable_cells) break;
    if (i == lines->n) return 1;
    for (i = 0; i < lines->n; i++) {
        Line source = all[i];
        Vec proposed = {0};
        size_t c, j, nonempty = 0, numbers = 0, headers = 0, prose = 0;
        int ordered = 1;
        if (source.matrix.nr && source.ntable_cells) {
            for (c = 0; c < source.ntable_cells; c = j) {
                Line row = {0};
                Vec items = {0};
                Str text;
                size_t k, row_numbers = 0;
                for (j = c + 1; j < source.ntable_cells &&
                     source.table_cells[j].run.row == source.table_cells[c].run.row; j++)
                    ;
                if (c && source.table_cells[c].run.row < source.table_cells[c - 1].run.row)
                    ordered = 0;
                for (k = c; k < j; k++) {
                    Item item = source.table_cells[k];
                    item.run.text = ds_strip(item.run.text, 1);
                    item.casing = 0;
                    if (!item.run.text.n)
                        continue;
                    nonempty++;
                    row_numbers += layout_number(item.run.text);
                    item.fake_table = 1;
                    item.run.tag = ds_str("td");
                    item.run.src = (Str){0}; /* cell_text already preserves embedded ALT/SRC */
                    item.run.in_table = 0;
                    if (!append_item(d, &items, item))
                        return 0;
                }
                if (!items.n)
                    continue;
                numbers += row_numbers;
                row.items = items.p;
                row.nitems = items.n;
                text = rule_text(d, &row);
                row.layout_text = 1;
                if (!row_numbers && text.n > 240 && row.nitems > 1) {
                    Line marker = row;
                    Str marker_text, suffix;
                    HeaderMatch match = {-1};
                    marker.nitems = 1;
                    marker_text = rule_text(d, &marker);
                    if (header_candidate(d, r, &marker) &&
                        (match = header_match(d, r, &marker, marker_text)).index >= 0) {
                        Str matched = match.matched;
                        suffix = ds_strip((Str){marker_text.p + matched.n,
                                                marker_text.n - matched.n}, 0);
                        if (!suffix.n || ds_is(suffix, ".") || ds_is(suffix, ":")) {
                            marker.layout_text = 0;
                            if (!append_line(d, &proposed, marker))
                                return 0;
                            headers++;
                            row.items++;
                            row.nitems--;
                            prose++;
                            if (!append_line(d, &proposed, row))
                                return 0;
                            continue;
                        }
                    }
                }
                if (!row_numbers && text.n <= 240 && header_candidate(d, r, &row) &&
                    header_match(d, r, &row, text).index >= 0) {
                    headers++;
                    row.layout_text = 0;
                } else if (text.n >= 200)
                    prose++;
                if (!append_line(d, &proposed, row))
                    return 0;
            }
        }
        if (ordered && headers && prose &&
            (!numbers || numbers < nonempty / 4 + (nonempty % 4 != 0))) {
            Line *rows = proposed.p;
            for (c = 0; c < proposed.n; c++)
                if (!append_line(d, &out, rows[c]))
                    return 0;
        } else if (!append_line(d, &out, source))
            return 0;
    }
    *lines = out;
    return !d->arena.error[0];
}
static Row *add_row(Document *d, size_t level, Str type, Str klass) {
    Row *r = ds_push_uninit(&d->arena, &d->rows, sizeof(Row));
    if (!r)
        return NULL;
    *r = (Row){0};
    r->level = level;
    r->type = type;
    r->klass = klass;
    r->cleaned = -1;
    return r;
}
static int build(Document *d, Vec *lines) {
    Vec stack = {0};
    Vec indents = {0};
    int *p;
    size_t i, j;
    Row *r;
    /* Usually one row per line. Reserve once, retaining arena semantics for
     * any extra image rows and for callers holding previous row views. */
    if (!d->rows.cap && lines->n >= 256) {
        if (lines->n > SIZE_MAX / sizeof(Row)) {
            snprintf(d->arena.error, sizeof(d->arena.error), "too many rows");
            return 0;
        }
        d->rows.p = ds_alloc_uninit(&d->arena, lines->n * sizeof(Row));
        if (!d->rows.p) return 0;
        d->rows.cap = lines->n;
    }
    /* Retain the virtual root for nesting without emitting a source row. */
    p = ds_push(&d->arena, &stack, sizeof(int));
    if (!p)
        return 0;
    *p = -1;
    p = ds_push(&d->arena, &stack, sizeof(int));
    if (!p)
        return 0;
    *p = 0;
    for (i = 0; i < lines->n; i++) {
        Line *ln = (Line *)lines->p + i;
        size_t content_level = stack.n - 1;
        Str text;
        if (ln->listitem) {
            double *indent;
            while (indents.n > 1 &&
                   ln->list_indent < ((double *)indents.p)[indents.n - 1] - 2)
                indents.n--;
            if (!indents.n || ln->list_indent > ((double *)indents.p)[indents.n - 1] + 2) {
                indent = ds_push(&d->arena, &indents, sizeof(double));
                if (!indent)
                    return 0;
                *indent = ln->list_indent;
            } else if (indents.n == 1)
                ((double *)indents.p)[0] = ln->list_indent;
            content_level += indents.n - 1;
        } else
            indents.n = 0;
        if (ln->matrix.nr) {
            r = add_row(d, stack.n - 1, ds_str("table"), ds_str("table"));
            if (!r)
                return 0;
            r->matrix = ln->matrix;
            r->logical_cells=ln->logical_cells;
            continue;
        }
        if (ln->level >= 0) {
            while (stack.n > 1 && ((int *)stack.p)[stack.n - 1] >= ln->level)
                stack.n--;
            r = add_row(d, stack.n - 1, ds_str("title"), ln->klass);
            if (!r)
                return 0;
            r->text = display_text(d, ln);
            r->title = ln->title.n ? ln->title : (Str){0};
            r->items = ln->items;
            r->nitems = ln->nitems;
            p = ds_push(&d->arena, &stack, sizeof(int));
            if (!p)
                return 0;
            *p = ln->level;
            continue;
        }
        text = ds_strip(display_text(d, ln), 1);
        if (text.n) {
            Vec items = {0};
            for (j = 0; j < ln->nitems; j++)
                if (image(ln->items + j))
                    break;
            if (j == ln->nitems) {
                items.p = ln->items;
                items.n = ln->nitems;
            } else
                for (j = 0; j < ln->nitems; j++)
                    if (!image(ln->items + j) && !append_item(d, &items, ln->items[j]))
                        return 0;
            r = add_row(d, content_level, ln->klass, ln->klass);
            if (!r)
                return 0;
            r->text = text;
            r->items = items.p;
            r->nitems = items.n;
        }
        for (j = 0; j < ln->nitems; j++)
            if (image(ln->items + j)) {
                r = add_row(d, content_level, ds_str("image"), ds_str("image"));
                if (!r)
                    return 0;
                r->text = ln->items[j].run.text;
                r->items = ln->items + j;
                r->nitems = 1;
            }
    }
    return !d->arena.error[0];
}
static int same_title_style(const Row *a, const Row *b) {
    const Run *x, *y;
    if (!a->nitems || !b->nitems)
        return 0;
    x = &a->items[0].run;
    y = &b->items[0].run;
    return same(a->items, b->items) && x->has_indent == y->has_indent &&
           (!x->has_indent || x->indent == y->indent);
}
enum { MERGE_TEXT, MERGE_TITLES };
/* An inferred title has already passed the document's heading policy. An
 * optional full-caption recognition pass supplies its configured identity
 * while preserving the nesting that inference established. */
static int recognize_title(Document *d, const Rules *rules, Row *row) {
    size_t j;
    Str text;
    RegexCandidates candidates;
    if (!rules->recognize_inferred_headings || !ds_is(row->type, "title") ||
        row->title.n || !ds_is(row->klass, "predicted header")) return 1;
    if (!text_candidate(d, &rules->header_index, rules->nheaders, row->text)) return 1;
    text = ds_rule_text(&d->arena, row->text);
    candidates = ds_regex_candidates(&rules->header_index, text, rules->nheaders);
    for (j = 0; j < candidates.count; j++) {
        size_t index = candidates.indices ? candidates.indices[j] : j;
        const Header *h = rules->headers + index;
        if (ds_match(d, h->rx, text, 0) && ds_group(d, text, 0).n == text.n) {
            row->klass = h->name;
            row->title = header_title(d, h, text);
            break;
        }
    }
    return !d->arena.error[0];
}
static int recognize_titles(Document *d, const Rules *rules) {
    Row *rows = d->rows.p;
    size_t i;
    if (!rules->recognize_inferred_headings) return 1;
    for (i = 0; i < d->rows.n; i++)
        if (!recognize_title(d, rules, rows + i)) return 0;
    return 1;
}
/* Titles use their first source run's formatting, as heading detection does.
 * Merge them before table-title inheritance; compact prose after annotations.
 * Every merge retains source items and links for custom columns. */
static int merge_rows(Document *d, const Rules *rules, int kind) {
    Row *rows = d->rows.p;
    size_t i, j, k, out = 0;
    for (i = 0; i < d->rows.n; i = j) {
        Row block = rows[i];
        j = i + 1;
        int title = kind == MERGE_TITLES;
        if (title ? ds_is(block.type, "title") :
                    ds_is(block.type, "text") || ds_is(block.type, "textsmall")) {
            while (j < d->rows.n && ds_eq(rows[j].type, block.type) &&
                   rows[j].level == block.level &&
                   (!title || (same_title_style(&block, rows + j) &&
                               (!rows[j].title.n ||
                                ds_eq(block.title, rows[j].title)))))
                j++;
            if (j > i + 1) {
                Vec parts = {0}, items = {0};
                size_t row;
                for (row = i; row < j; row++) {
                    Str *part = ds_push(&d->arena, &parts, sizeof(Str));
                    if (!part)
                        return 0;
                    *part = rows[row].text;
                    for (k = 0; k < rows[row].nitems; k++) {
                        Item *item = ds_push_uninit(&d->arena, &items, sizeof(Item));
                        if (!item)
                            return 0;
                        *item = rows[row].items[k];
                    }
                }
                block.text = ds_join(&d->arena, parts.p, parts.n, ds_str(" "));
                block.items = items.p;
                block.nitems = items.n;
                /* Wrapped inferred fragments can become a complete configured
                 * heading only after joining. Give that title its recognized
                 * identity without changing the nesting already built for it. */
                if (title && !block.title.n) {
                    Line line = {0};
                    HeaderMatch match;
                    Str text;
                    line.items = block.items;
                    line.nitems = block.nitems;
                    text = ds_rule_text(&d->arena, block.text);
                    match = header_match(d, rules, &line, text);
                    if (match.index >= 0) {
                        block.klass = rules->headers[match.index].name;
                        block.title = match.title;
                    }
                }
                /* Only merged titles can need recognition a second time. */
                if (title && !recognize_title(d, rules, &block)) return 0;
            }
        }
        block.id = out;
        rows[out++] = block;
    }
    d->rows.n = out;
    return !d->arena.error[0];
}
static size_t style_space(Str s,size_t p) {
    size_t k;unsigned char c=(unsigned char)s.p[p];
    if(c<128)return c==' '||c=='\n'||c=='\r'||c=='\t'||c=='\f'||c=='\v';
    return ds_space(ds_utf8(s.p+p,s.n-p,&k))?k:0;
}
/* Align source runs to the final plain text in one forward scan. No search,
 * markup injection, or copies of character buffers. Fall back to plain text
 * if a structural transformation no longer matches its retained items. */
int ds_style_align(Document *d,Str text,const doc2struct_text_run *source_runs,size_t count,doc2struct_cell_style *out) {
        size_t pos=0,start=0,n=0,j,k;unsigned flags=0,any=0;
        doc2struct_text_run *runs;int mismatch=0;
        *out=(doc2struct_cell_style){0};
        for(j=0;j<count;j++)any|=source_runs[j].flags;
        if(!(any&d->preserve_styles)||!text.n)return 1;
        if(count>SIZE_MAX/sizeof(*runs)-1)return 0;
        runs=ds_alloc(&d->arena,(count+1)*sizeof(*runs));if(!runs)return 0;
        for(j=0;j<count&&!mismatch;j++) {
            Str source=source_runs[j].text;unsigned next=source_runs[j].flags&d->preserve_styles;
            int seen=0;
            for(k=0;k<source.n;) {
                size_t ws=style_space(source,k);
                if(ws){k+=ws;continue;}
                while(pos<text.n&&(ws=style_space(text,pos)))pos+=ws;
                if(pos>=text.n||source.p[k]!=text.p[pos]){mismatch=1;break;}
                if(!seen&&next!=flags) {
                    if(pos>start)runs[n++]=(doc2struct_text_run){{text.p+start,pos-start},flags};
                    start=pos;flags=next;
                }
                seen=1;pos++;k++;
            }
        }
        while(pos<text.n&&style_space(text,pos))pos+=style_space(text,pos);
        if(mismatch||pos!=text.n)return 1;
        if(pos>start)runs[n++]=(doc2struct_text_run){{text.p+start,pos-start},flags};
        out->runs=runs;out->count=n;
        return 1;
}
static int text_runs(Document *d,const Rules *rules) {
    Row *rows=d->rows.p;size_t i,j;
    if(!rules->preserve_styles)return 1;
    for(i=0;i<d->rows.n;i++) {
        Row *row=rows+i;
        doc2struct_cell_style style;
        doc2struct_text_run *source;
        if (ds_is(row->type,"image"))continue;
        row->style_mask=rules->preserve_styles;
        if (row->matrix.nr) {
            for(j=0;row->matrix.styles && j<row->matrix.nr*row->matrix.nc;j++) {
                doc2struct_cell_style *cell=row->matrix.styles+j;
                if(cell->count && !ds_style_align(d,row->matrix.cells[j],cell->runs,cell->count,cell))return 0;
            }
            continue;
        }
        if(row->nitems>SIZE_MAX/sizeof(*source))return 0;
        source=ds_alloc_uninit(&d->arena,row->nitems*sizeof(*source));if(!source&&row->nitems)return 0;
        for(j=0;j<row->nitems;j++) source[j]=(doc2struct_text_run){row->items[j].run.text,row->items[j].run.flags};
        if(!ds_style_align(d,row->text,source,row->nitems,&style))return 0;
        row->text_runs=style.runs;row->ntext_runs=style.count;
    }
    return !d->arena.error[0];
}
static Str token_mapping(const TokenNormalization *rule,uint32_t cp,Str original) {
    size_t i;for(i=0;i<rule->map_count;i++)if(rule->map[i].from==cp)return rule->map[i].to;
    return original;
}
static Str normalize_token(Document *d,const TokenNormalization *rule,Str token) {
    size_t i=0,step,count=0,digits=0,changes=0,bytes=0,pos=0;char *output;
    while(i<token.n) {
        uint32_t cp=ds_utf8(token.p+i,token.n-i,&step);Str original,mapped;
        if(!step)return token;
        original=(Str){token.p+i,step};mapped=token_mapping(rule,cp,original);
        count++;digits+=cp>='0'&&cp<='9';changes+=!ds_eq(original,mapped);
        if(mapped.n>SIZE_MAX-bytes-1){snprintf(d->arena.error,sizeof(d->arena.error),"normalized token too large");return token;}
        bytes+=mapped.n;i+=step;
    }
    if(!changes || changes>rule->maximum_changes || digits<count*rule->minimum_digit_fraction)return token;
    output=ds_alloc_uninit(&d->arena,bytes+1);if(!output)return (Str){0};
    for(i=0;i<token.n;i+=step) {
        uint32_t cp=ds_utf8(token.p+i,token.n-i,&step);
        Str mapped=token_mapping(rule,cp,(Str){token.p+i,step});
        memcpy(output+pos,mapped.p,mapped.n);pos+=mapped.n;
    }
    output[pos]=0;
    /* A required format must consume the entire candidate, even when the
     * caller omitted regex anchors. Never accept a plausible substring. */
    if(ds_match(d,rule->require_result,(Str){output,pos},0) && ds_group(d,(Str){output,pos},0).n==pos)
        return (Str){output,pos};
    return token;
}
static int token_separator(uint32_t cp) {
    return ds_space(cp);
}
static Str normalize_text_tokens(Document *d,const Rules *rules,Str text) {
    size_t i=0,start,stop,step,kept=0,k;Vec parts={0};
    while(i<text.n) {
        uint32_t cp=ds_utf8(text.p+i,text.n-i,&step);Str token,before,*part;
        if(!step)break;
        if(token_separator(cp)){i+=step;continue;}
        start=i;
        do {i+=step;if(i==text.n)break;cp=ds_utf8(text.p+i,text.n-i,&step);} while(step&&!token_separator(cp));
        stop=i;
        /* Keep internal punctuation together: a numeric-looking URL query or
         * identifier fragment must not masquerade as a standalone number. */
        while(start<stop && strchr(".,;!?()[]{}<>\"'",(unsigned char)text.p[start]))start++;
        while(stop>start && strchr(".,;!?()[]{}<>\"'",(unsigned char)text.p[stop-1]))stop--;
        token=before=(Str){text.p+start,stop-start};
        for(k=0;k<rules->ntoken_normalizations;k++)token=normalize_token(d,rules->token_normalizations+k,token);
        if(!ds_eq(before,token)) {
            part=ds_push(&d->arena,&parts,sizeof(Str));if(!part)return (Str){0};*part=(Str){text.p+kept,start-kept};
            part=ds_push(&d->arena,&parts,sizeof(Str));if(!part)return (Str){0};*part=token;kept=stop;
        }
        if(d->arena.error[0])return (Str){0};
    }
    if(!parts.n)return text;
    {Str *part=ds_push(&d->arena,&parts,sizeof(Str));if(!part)return (Str){0};*part=(Str){text.p+kept,text.n-kept};}
    return ds_join(&d->arena,parts.p,parts.n,ds_str(""));
}
static int normalize_tokens(Document *d,const Rules *rules,Vec *lines) {
    Line *all=lines->p;size_t i,j,k;
    if(!rules->ntoken_normalizations)return 1;
    for(i=0;i<lines->n;i++) {
        Line *line=all+i;line->text_view=NULL;
        for(j=0;j<line->nitems;j++) {
            Item *item=line->items+j;
            if(!image(item)) {item->run.text=normalize_text_tokens(d,rules,item->run.text);item->casing=0;}
        }
        for(j=0;j<line->matrix.nr*line->matrix.nc;j++) {
            line->matrix.cells[j]=normalize_text_tokens(d,rules,line->matrix.cells[j]);
            if(line->matrix.styles) {
                doc2struct_cell_style *style=line->matrix.styles+j;
                if(style->count) {
                    doc2struct_text_run *copy;
                    if(style->count>SIZE_MAX/sizeof(*copy))return 0;
                    copy=ds_alloc_uninit(&d->arena,style->count*sizeof(*copy));if(!copy)return 0;
                    memcpy(copy,style->runs,style->count*sizeof(*copy));style->runs=copy;
                }
                for(k=0;k<style->count;k++)style->runs[k].text=normalize_text_tokens(d,rules,style->runs[k].text);
            }
        }
    }
    return !d->arena.error[0];
}
int ds_standardize(Document *d, const Rules *r) {
    Vec lines = d->flow ? d->lines : (Vec){0};
    d->retain_table_cells = r->unwrap_layout;
    d->keep_single_row_tables = !r->single_row_to_text;
    d->collect_hrefs = r->collect_hrefs;
    d->preserve_styles = r->preserve_styles;
    d->join_wrapped_lines = r->join_wrapped_lines;
    if ((!d->flow && !group(d, &lines)) || !normalize_tokens(d,r,&lines) ||
        !layout_tables(d, r, &lines) || !ds_lists(d, &lines) ||
        !wrapped_lines(d, r, &lines) || !clean(d, r, &lines) ||
        !split_headings(d, r, &lines) || !split(d, r, &lines) ||
        !classify(d, r, &lines) || !build(d, &lines))
        return 0;
    /* Rows borrow items and matrix contents, never a Line record. */
    if (d->lines.p != lines.p)
        ds_release_owned(&d->arena, &d->lines, sizeof(Line));
    d->lines = (Vec){0};
    ds_release_owned(&d->arena, &lines, sizeof(Line));
    return ds_list_continuations(d, r) && ds_list_blocks(d) &&
           recognize_titles(d, r) &&
           (!r->merge_adjacent_headings || merge_rows(d, r, MERGE_TITLES)) &&
           ds_tables(d, r) && (!r->merge_adjacent_text || merge_rows(d, r, MERGE_TEXT)) && text_runs(d, r);
}

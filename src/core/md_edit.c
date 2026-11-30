/*
 * Domdly - a lightweight Markdown reader and editor
 * Copyright (C) 2026 Dogukan Sahil and Domdly contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Markdown source editing helpers: pipe table operations and moving blocks.
 * Portable C99, no platform headers, no I/O.
 */
#include "md_edit.h"
#include "markdown.h"
#include "mdbuf.h"

#include <stdlib.h>
#include <string.h>

#define MAX_COLUMNS 64 /* same limit as the parser */

/* ------------------------------------------------------------------------ */
/* Lines                                                                    */
/* ------------------------------------------------------------------------ */

typedef struct span {
    size_t a, b; /* [a, b) without the line ending */
} span;

typedef struct spans {
    span *v;
    size_t n, cap;
} spans;

static void spans_push(spans *s, size_t a, size_t b)
{
    if (s->n == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 16;
        s->v = (span *)md_xrealloc(s->v, s->cap * sizeof *s->v);
    }
    s->v[s->n].a = a;
    s->v[s->n].b = b;
    s->n++;
}

/* Splits text into lines at '\n', '\r\n' or '\r' (the line ending is not
 * part of the span). A text ending in a line break has a last empty line,
 * like md_line_count() counts it. */
static void split_lines(const char *s, size_t n, spans *out)
{
    size_t start = 0, i = 0;
    while (i < n) {
        if (s[i] == '\n' || s[i] == '\r') {
            spans_push(out, start, i);
            if (s[i] == '\r' && i + 1 < n && s[i + 1] == '\n') i++;
            i++;
            start = i;
        } else {
            i++;
        }
    }
    spans_push(out, start, n);
}

static int is_blank(const char *s, span l)
{
    for (size_t i = l.a; i < l.b; i++)
        if (s[i] != ' ' && s[i] != '\t') return 0;
    return 1;
}

/* ------------------------------------------------------------------------ */
/* Table rows, split exactly like the parser's split_cells()               */
/* ------------------------------------------------------------------------ */

typedef struct cellpos {
    size_t raw_a, raw_b; /* between the pipes */
    size_t a, b;         /* trimmed text */
} cellpos;

typedef struct cellv {
    cellpos *v;
    size_t n, cap;
} cellv;

static void cellv_push(cellv *c, cellpos p)
{
    if (c->n == c->cap) {
        c->cap = c->cap ? c->cap * 2 : 8;
        c->v = (cellpos *)md_xrealloc(c->v, c->cap * sizeof *c->v);
    }
    c->v[c->n++] = p;
}

static int is_sp(char c) { return c == ' ' || c == '\t'; }

static void split_row(const char *s, span l, cellv *out)
{
    size_t ta = l.a, tb = l.b;
    while (ta < tb && is_sp(s[ta])) ta++;
    while (tb > ta && is_sp(s[tb - 1])) tb--;
    size_t i = ta, n = tb;
    out->n = 0;
    if (n > ta && s[ta] == '|') i = ta + 1;
    if (n > i && s[n - 1] == '|' && !(n - ta >= 2 && s[n - 2] == '\\')) n--;
    size_t start = i;
    for (size_t k = i; k <= n; k++) {
        if (k + 1 < n && s[k] == '\\') {
            k++;
            continue;
        }
        if (k == n || s[k] == '|') {
            cellpos p;
            p.raw_a = start;
            p.raw_b = k;
            p.a = start;
            p.b = k;
            while (p.a < p.b && is_sp(s[p.a])) p.a++;
            while (p.b > p.a && is_sp(s[p.b - 1])) p.b--;
            cellv_push(out, p);
            start = k + 1;
        }
    }
}

static int row_has_pipe(const char *s, span l)
{
    for (size_t k = l.a; k < l.b; k++) {
        if (s[k] == '\\') {
            k++;
            continue;
        }
        if (s[k] == '|') return 1;
    }
    return 0;
}

static size_t indent_of(const char *s, span l)
{
    size_t i = l.a;
    while (i < l.b && s[i] == ' ') i++;
    return i - l.a;
}

/* Parses a delimiter row; aligns may be NULL. Returns the column count or 0. */
static size_t delim_row(const char *s, span l, md_align *aligns)
{
    if (indent_of(s, l) > 3 || !row_has_pipe(s, l)) return 0;
    cellv c = {0, 0, 0};
    split_row(s, l, &c);
    size_t n = c.n;
    if (n == 0 || n > MAX_COLUMNS) n = 0;
    for (size_t k = 0; k < n; k++) {
        size_t a = c.v[k].a, b = c.v[k].b;
        if (a == b) {
            n = 0;
            break;
        }
        int left = s[a] == ':';
        int right = b - a > 1 && s[b - 1] == ':';
        size_t x = a + (left ? 1 : 0), y = b - (right ? 1 : 0);
        if (y <= x) {
            n = 0;
            break;
        }
        for (size_t q = x; q < y; q++)
            if (s[q] != '-') {
                n = 0;
                break;
            }
        if (!n) break;
        if (aligns)
            aligns[k] = (left && right) ? MD_ALIGN_CENTER : right ? MD_ALIGN_RIGHT : left ? MD_ALIGN_LEFT : MD_ALIGN_NONE;
    }
    free(c.v);
    return n;
}

/* Lines of the table: header, delimiter and body rows up to the first
 * blank line. Returns the column count, 0 when the text is not a table. */
static size_t table_lines(const char *s, size_t len, spans *lines, md_align *aligns)
{
    split_lines(s, len, lines);
    if (lines->n < 2) return 0;
    span h = lines->v[0];
    if (indent_of(s, h) > 3 || !row_has_pipe(s, h)) return 0;
    size_t ncols = delim_row(s, lines->v[1], aligns);
    if (!ncols) return 0;
    cellv c = {0, 0, 0};
    split_row(s, h, &c);
    size_t nh = c.n;
    free(c.v);
    if (nh != ncols) return 0;
    size_t keep = 2;
    while (keep < lines->n && !is_blank(s, lines->v[keep])) keep++;
    lines->n = keep;
    return ncols;
}

/* ------------------------------------------------------------------------ */
/* Table model                                                              */
/* ------------------------------------------------------------------------ */

typedef struct trow {
    char **cell;
    int n, cap;
} trow;

typedef struct table {
    trow *row; /* row[0] is the header */
    int nrows, cap;
    int ncols;
    md_align *align;
} table;

static void row_insert(trow *r, int at, char *text)
{
    if (r->n == r->cap) {
        r->cap = r->cap ? r->cap * 2 : 8;
        r->cell = (char **)md_xrealloc(r->cell, (size_t)r->cap * sizeof *r->cell);
    }
    memmove(r->cell + at + 1, r->cell + at, (size_t)(r->n - at) * sizeof *r->cell);
    r->cell[at] = text;
    r->n++;
}

static void row_remove(trow *r, int at)
{
    free(r->cell[at]);
    memmove(r->cell + at, r->cell + at + 1, (size_t)(r->n - at - 1) * sizeof *r->cell);
    r->n--;
}

static void table_insert_row(table *t, int at)
{
    if (t->nrows == t->cap) {
        t->cap = t->cap ? t->cap * 2 : 8;
        t->row = (trow *)md_xrealloc(t->row, (size_t)t->cap * sizeof *t->row);
    }
    memmove(t->row + at + 1, t->row + at, (size_t)(t->nrows - at) * sizeof *t->row);
    memset(&t->row[at], 0, sizeof t->row[at]);
    for (int c = 0; c < t->ncols; c++) row_insert(&t->row[at], c, md_xstrndup("", 0));
    t->nrows++;
}

static void free_row(trow *r)
{
    for (int c = 0; c < r->n; c++) free(r->cell[c]);
    free(r->cell);
}

static void table_free(table *t)
{
    for (int r = 0; r < t->nrows; r++) free_row(&t->row[r]);
    free(t->row);
    free(t->align);
}

static int table_read(const char *s, size_t len, table *t)
{
    memset(t, 0, sizeof *t);
    spans lines = {0, 0, 0};
    md_align al[MAX_COLUMNS];
    size_t ncols = table_lines(s, len, &lines, al);
    if (!ncols) {
        free(lines.v);
        return 0;
    }
    t->ncols = (int)ncols;
    t->align = (md_align *)md_xmalloc(ncols * sizeof *t->align);
    memcpy(t->align, al, ncols * sizeof *t->align);
    cellv c = {0, 0, 0};
    for (size_t li = 0; li < lines.n; li++) {
        if (li == 1) continue;
        split_row(s, lines.v[li], &c);
        int at = t->nrows;
        table_insert_row(t, at);
        trow *r = &t->row[at];
        for (size_t k = 0; k < c.n; k++) {
            char *text = md_xstrndup(s + c.v[k].a, c.v[k].b - c.v[k].a);
            if ((int)k < t->ncols) {
                free(r->cell[k]);
                r->cell[k] = text;
            } else {
                row_insert(r, r->n, text); /* cells past the header are kept as written */
            }
        }
    }
    free(c.v);
    free(lines.v);
    return 1;
}

static void put_cell(mdbuf *o, const char *text)
{
    mdbuf_puts(o, "| ");
    mdbuf_puts(o, text);
    mdbuf_putc(o, ' ');
}

static char *table_write(const table *t)
{
    mdbuf o;
    mdbuf_init(&o);
    for (int r = 0; r < t->nrows; r++) {
        if (r) mdbuf_putc(&o, '\n');
        for (int c = 0; c < t->row[r].n; c++) put_cell(&o, t->row[r].cell[c]);
        mdbuf_putc(&o, '|');
        if (r == 0) {
            mdbuf_putc(&o, '\n');
            for (int c = 0; c < t->ncols; c++) {
                static const char *d[] = {"---", ":---", ":---:", "---:"};
                put_cell(&o, d[t->align[c]]);
            }
            mdbuf_putc(&o, '|');
        }
    }
    if (!o.data) mdbuf_puts(&o, "");
    return mdbuf_detach(&o);
}

char *md_table_new(int rows, int cols)
{
    if (rows < 1) rows = 1;
    if (cols < 1) cols = 1;
    if (cols > MAX_COLUMNS) cols = MAX_COLUMNS;
    table t;
    memset(&t, 0, sizeof t);
    t.ncols = cols;
    t.align = (md_align *)md_xcalloc((size_t)cols, sizeof *t.align);
    for (int r = 0; r < rows; r++) table_insert_row(&t, r);
    for (int c = 0; c < cols; c++) {
        mdbuf name;
        mdbuf_init(&name);
        mdbuf_printf(&name, "Column %d", c + 1);
        free(t.row[0].cell[c]);
        t.row[0].cell[c] = mdbuf_detach(&name);
    }
    char *out = table_write(&t);
    table_free(&t);
    return out;
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

char *md_table_edit(const char *tab, size_t len, md_table_op op, int row, int col, int *new_row, int *new_col)
{
    table t;
    if (!tab || !table_read(tab, len, &t)) return NULL;
    int row_ok = row >= 0 && row < t.nrows, col_ok = col >= 0 && col < t.ncols;
    int need_row = op == MD_TABLE_ROW_ABOVE || op == MD_TABLE_ROW_BELOW || op == MD_TABLE_DEL_ROW;
    int need_col = op == MD_TABLE_COL_LEFT || op == MD_TABLE_COL_RIGHT || op == MD_TABLE_DEL_COL ||
                   op == MD_TABLE_ALIGN_NONE || op == MD_TABLE_ALIGN_LEFT || op == MD_TABLE_ALIGN_CENTER ||
                   op == MD_TABLE_ALIGN_RIGHT;
    if ((need_row && !row_ok) || (need_col && !col_ok) || (int)op < 0 || op > MD_TABLE_ALIGN_RIGHT) {
        table_free(&t);
        return NULL;
    }
    int r = clampi(row, 0, t.nrows - 1), c = clampi(col, 0, t.ncols - 1);
    int empty = 0;
    switch (op) {
    case MD_TABLE_ROW_ABOVE:
        r = r == 0 ? 1 : r;
        table_insert_row(&t, r);
        break;
    case MD_TABLE_ROW_BELOW:
        r = r + 1;
        table_insert_row(&t, r);
        break;
    case MD_TABLE_COL_LEFT:
    case MD_TABLE_COL_RIGHT: {
        if (t.ncols >= MAX_COLUMNS) {
            table_free(&t);
            return NULL;
        }
        if (op == MD_TABLE_COL_RIGHT) c++;
        for (int k = 0; k < t.nrows; k++) row_insert(&t.row[k], c, md_xstrndup("", 0));
        t.align = (md_align *)md_xrealloc(t.align, (size_t)(t.ncols + 1) * sizeof *t.align);
        memmove(t.align + c + 1, t.align + c, (size_t)(t.ncols - c) * sizeof *t.align);
        t.align[c] = MD_ALIGN_NONE;
        t.ncols++;
        break;
    }
    case MD_TABLE_DEL_ROW:
        free_row(&t.row[r]);
        memmove(t.row + r, t.row + r + 1, (size_t)(t.nrows - r - 1) * sizeof *t.row);
        t.nrows--;
        if (t.nrows == 0) empty = 1;
        else if (r >= t.nrows) r = t.nrows - 1;
        break;
    case MD_TABLE_DEL_COL:
        if (t.ncols == 1) {
            empty = 1;
            break;
        }
        for (int k = 0; k < t.nrows; k++) row_remove(&t.row[k], c);
        memmove(t.align + c, t.align + c + 1, (size_t)(t.ncols - c - 1) * sizeof *t.align);
        t.ncols--;
        if (c >= t.ncols) c = t.ncols - 1;
        break;
    case MD_TABLE_DEL_TABLE: empty = 1; break;
    case MD_TABLE_ALIGN_NONE: t.align[c] = MD_ALIGN_NONE; break;
    case MD_TABLE_ALIGN_LEFT: t.align[c] = MD_ALIGN_LEFT; break;
    case MD_TABLE_ALIGN_CENTER: t.align[c] = MD_ALIGN_CENTER; break;
    case MD_TABLE_ALIGN_RIGHT: t.align[c] = MD_ALIGN_RIGHT; break;
    }
    char *out = empty ? md_xstrndup("", 0) : table_write(&t);
    if (empty) r = c = 0;
    if (new_row) *new_row = r;
    if (new_col) *new_col = c;
    table_free(&t);
    return out;
}

int md_table_cell_at(const char *tab, size_t len, size_t offset, int *row, int *col)
{
    spans lines = {0, 0, 0};
    size_t ncols = tab ? table_lines(tab, len, &lines, NULL) : 0;
    if (!ncols) {
        free(lines.v);
        return 0;
    }
    if (offset > len) offset = len;
    size_t li = 0;
    while (li + 1 < lines.n && offset >= lines.v[li + 1].a) li++;
    /* an offset on the line break of a row counts as that row */
    span l = lines.v[li];
    int r = li <= 1 ? 0 : (int)li - 1;
    cellv c = {0, 0, 0};
    split_row(tab, l, &c);
    int k = 0;
    for (size_t i = 0; i + 1 < c.n; i++)
        if (offset >= c.v[i].raw_b) k = (int)i + 1; /* raw_b is the separating pipe */
    if (k > (int)ncols - 1) k = (int)ncols - 1;
    free(c.v);
    free(lines.v);
    if (row) *row = r;
    if (col) *col = k;
    return 1;
}

int md_table_cell_span(const char *tab, size_t len, int row, int col, size_t *start, size_t *end)
{
    spans lines = {0, 0, 0};
    size_t ncols = tab ? table_lines(tab, len, &lines, NULL) : 0;
    int ok = 0;
    if (ncols && row >= 0 && col >= 0) {
        size_t li = row == 0 ? 0 : (size_t)row + 1;
        if (li < lines.n) {
            cellv c = {0, 0, 0};
            split_row(tab, lines.v[li], &c);
            if ((size_t)col < c.n) {
                cellpos p = c.v[col];
                if (p.a == p.b) {
                    p.a = p.raw_a;
                    if (p.a < p.raw_b && tab[p.a] == ' ') p.a++;
                    p.b = p.a;
                }
                if (start) *start = p.a;
                if (end) *end = p.b;
                ok = 1;
            }
            free(c.v);
        }
    }
    free(lines.v);
    return ok;
}

/* ------------------------------------------------------------------------ */
/* Moving blocks                                                            */
/* ------------------------------------------------------------------------ */

/* Last source line used by a node and its descendants. */
static int last_line(const md_node *n)
{
    int m = n->line > n->end_line ? n->line : n->end_line;
    for (const md_node *c = n->first; c; c = c->next) {
        if (c->type >= MD_TEXT) break; /* inlines carry no lines */
        int x = last_line(c);
        if (x > m) m = x;
    }
    return m;
}

/* The innermost list item whose lines hold `line`. */
static const md_node *find_item(const md_node *n, int line)
{
    const md_node *best = NULL;
    for (const md_node *c = n->first; c; c = c->next) {
        if (c->type >= MD_TEXT) break;
        if (c->line > line) break;
        if (c->type == MD_ITEM) {
            if (line <= last_line(c)) {
                const md_node *deeper = find_item(c, line);
                return deeper ? deeper : c;
            }
        } else if (c->type == MD_LIST || c->type == MD_BLOCKQUOTE) {
            const md_node *d = find_item(c, line);
            if (d) best = d;
        }
    }
    return best;
}

/* Range of a top-level block: from its line to the last non-blank line
 * before the next block. */
static void top_range(const md_node *c, const char *s, const spans *L, int *a, int *b)
{
    int end = c->next ? c->next->line : (int)L->n;
    int last = end - 1;
    while (last > c->line && is_blank(s, L->v[last])) last--;
    *a = c->line;
    *b = last;
}

/* Byte span of the digits of an ordered list marker on a line, after any
 * quote markers and indentation. */
static int marker_digits(const char *s, span l, size_t *da, size_t *db)
{
    size_t i = l.a;
    for (;;) {
        while (i < l.b && s[i] == ' ') i++;
        if (i < l.b && s[i] == '>') {
            i++;
            continue;
        }
        break;
    }
    size_t a = i;
    while (i < l.b && s[i] >= '0' && s[i] <= '9') i++;
    if (i == a || i >= l.b || (s[i] != '.' && s[i] != ')')) return 0;
    *da = a;
    *db = i;
    return 1;
}

typedef struct outline {
    const char *p;
    size_t n;
    char *own; /* replaced text (freed afterwards) */
} outline;

static void sig_walk(const md_node *n, int *counts)
{
    for (const md_node *c = n->first; c; c = c->next) {
        if (c->type >= MD_TEXT) break;
        counts[c->type]++;
        sig_walk(c, counts);
    }
}

/* Checks that the new document has the same blocks as the old one and
 * that its top-level types are `expect` (count `n`). */
static int same_shape(const char *text, size_t len, const int *counts, const md_type *expect, int n)
{
    md_node *doc = md_parse(text, len);
    int got[MD_HTML_INLINE + 1];
    memset(got, 0, sizeof got);
    sig_walk(doc, got);
    int ok = memcmp(got, counts, sizeof got) == 0;
    int k = 0;
    for (const md_node *c = doc->first; ok && c; c = c->next, k++)
        if (k >= n || c->type != expect[k]) ok = 0;
    if (k != n) ok = 0;
    md_free(doc);
    return ok;
}

static char *join_lines(const outline *v, size_t n, size_t *len)
{
    mdbuf o;
    mdbuf_init(&o);
    for (size_t i = 0; i < n; i++) {
        if (i) mdbuf_putc(&o, '\n');
        mdbuf_put(&o, v[i].p, v[i].n);
    }
    if (!o.data) mdbuf_puts(&o, "");
    *len = o.len;
    return mdbuf_detach(&o);
}

char *md_move_block(const char *src, size_t len, int line, int dir, int *new_line)
{
    if (!src || dir == 0) return NULL;
    /* Work on '\n' text so line numbers and offsets agree with the parser. */
    mdbuf nb;
    mdbuf_init(&nb);
    for (size_t i = 0; i < len; i++) {
        if (src[i] == '\r') {
            mdbuf_putc(&nb, '\n');
            if (i + 1 < len && src[i + 1] == '\n') i++;
        } else {
            mdbuf_putc(&nb, src[i]);
        }
    }
    if (!nb.data) mdbuf_puts(&nb, "");
    const char *s = nb.data;
    size_t n = nb.len;
    spans L = {0, 0, 0};
    split_lines(s, n, &L);
    char *result = NULL;
    md_node *doc = NULL;
    if (line < 0 || (size_t)line >= L.n || is_blank(s, L.v[line])) goto done;
    doc = md_parse(s, n);

    int a0, a1, b0, b1; /* A is the upper block, B the lower one */
    int moving_upper;   /* the block that holds `line` is A */
    const md_node *list = NULL, *A = NULL, *B = NULL;
    const md_node *item = find_item(doc, line);
    while (item) {
        const md_node *sib = dir < 0 ? item->prev : item->next;
        /* "- - a": an inner item can share its first line with an outer
         * item; such lines cannot be swapped, so the outer item moves. */
        const md_node *outer = NULL;
        int tangled = 0;
        for (const md_node *u = item->parent ? item->parent->parent : NULL; u; u = u->parent)
            if (u->type == MD_ITEM) {
                if (!outer) outer = u;
                if (u->line == item->line || (sib && u->line == sib->line)) tangled = 1;
            }
        if (!tangled) {
            if (!sib) goto done; /* first or last item */
            list = item->parent;
            A = dir < 0 ? sib : item;
            B = dir < 0 ? item : sib;
            break;
        }
        item = outer;
    }
    if (A) {
        a0 = A->line;
        a1 = last_line(A);
        b0 = B->line;
        b1 = last_line(B);
    } else {
        const md_node *c = doc->first;
        while (c) {
            int x, y;
            top_range(c, s, &L, &x, &y);
            if (line >= x && line <= y) break;
            c = c->next;
        }
        if (!c) goto done;
        const md_node *sib = dir < 0 ? c->prev : c->next;
        if (!sib) goto done;
        A = dir < 0 ? sib : c;
        B = dir < 0 ? c : sib;
        top_range(A, s, &L, &a0, &a1);
        top_range(B, s, &L, &b0, &b1);
    }
    moving_upper = dir > 0;
    if (a1 >= b0 || a0 > a1 || b0 > b1 || (size_t)b1 >= L.n) goto done;

    {
        /* expected shape of the result */
        int counts[MD_HTML_INLINE + 1];
        memset(counts, 0, sizeof counts);
        sig_walk(doc, counts);
        int ntop = 0;
        for (const md_node *c = doc->first; c; c = c->next) ntop++;
        md_type *expect = (md_type *)md_xmalloc((size_t)(ntop + 1) * sizeof *expect);
        int k = 0;
        for (const md_node *c = doc->first; c; c = c->next, k++) {
            const md_node *e = c;
            if (!list) {
                if (c == A) e = B;
                else if (c == B) e = A;
            }
            expect[k] = e->type;
        }

        /* new line order: before, B, gap, A, after (with optional blank
         * lines at the three joints when the plain swap would merge blocks) */
        size_t total = L.n + 3;
        outline *v = (outline *)md_xcalloc(total, sizeof *v);
        for (int attempt = 0; attempt < 2 && !result; attempt++) {
            size_t m = 0;
            int pad = attempt == 1;
            for (int i = 0; i < a0; i++) v[m++] = (outline){s + L.v[i].a, L.v[i].b - L.v[i].a, NULL};
            if (pad && a0 > 0 && !is_blank(s, L.v[a0 - 1])) v[m++] = (outline){"", 0, NULL};
            size_t b_at = m;
            for (int i = b0; i <= b1; i++) v[m++] = (outline){s + L.v[i].a, L.v[i].b - L.v[i].a, NULL};
            if (pad && b0 == a1 + 1) v[m++] = (outline){"", 0, NULL};
            for (int i = a1 + 1; i < b0; i++) v[m++] = (outline){s + L.v[i].a, L.v[i].b - L.v[i].a, NULL};
            size_t a_at = m;
            for (int i = a0; i <= a1; i++) v[m++] = (outline){s + L.v[i].a, L.v[i].b - L.v[i].a, NULL};
            if (pad && (size_t)b1 + 1 < L.n && !is_blank(s, L.v[b1 + 1])) v[m++] = (outline){"", 0, NULL};
            for (size_t i = (size_t)b1 + 1; i < L.n; i++) v[m++] = (outline){s + L.v[i].a, L.v[i].b - L.v[i].a, NULL};
            if (pad && m == L.n) break; /* nothing to pad: the plain swap was already refused */

            /* ordered lists keep their numbers in place */
            if (list && list->ordered) {
                size_t da, db, ea, eb;
                span la = L.v[a0], lb = L.v[b0];
                if (marker_digits(s, la, &da, &db) && marker_digits(s, lb, &ea, &eb)) {
                    mdbuf x;
                    mdbuf_init(&x); /* B's first line with A's number */
                    mdbuf_put(&x, s + lb.a, ea - lb.a);
                    mdbuf_put(&x, s + da, db - da);
                    mdbuf_put(&x, s + eb, lb.b - eb);
                    v[b_at].n = x.len;
                    v[b_at].own = mdbuf_detach(&x);
                    v[b_at].p = v[b_at].own;
                    mdbuf_init(&x); /* A's first line with B's number */
                    mdbuf_put(&x, s + la.a, da - la.a);
                    mdbuf_put(&x, s + ea, eb - ea);
                    mdbuf_put(&x, s + db, la.b - db);
                    v[a_at].n = x.len;
                    v[a_at].own = mdbuf_detach(&x);
                    v[a_at].p = v[a_at].own;
                }
            }
            size_t olen;
            char *text = join_lines(v, m, &olen);
            if (same_shape(text, olen, counts, expect, ntop)) {
                result = text;
                if (new_line) *new_line = (int)(moving_upper ? a_at : b_at);
            } else {
                free(text);
            }
            for (size_t i = 0; i < m; i++) free(v[i].own);
            memset(v, 0, total * sizeof *v);
        }
        free(v);
        free(expect);
    }

done:
    if (doc) md_free(doc);
    free(L.v);
    mdbuf_free(&nb);
    return result;
}

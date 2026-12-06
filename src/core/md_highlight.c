/*
 * Domdly - a lightweight Markdown reader and editor
 * Copyright (C) 2026 Dogukan Sahil and Domdly contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Syntax highlighter for the Markdown source. The block scan follows the
 * rules of markdown.c closely enough for colouring (it does not build a
 * tree); the inline scan is a reduced version of the CommonMark delimiter
 * algorithm. Every search that could run far ahead is either cached or
 * capped, so pathological input stays linear.
 */
#include "md_highlight.h"
#include "mdbuf.h"

#include <stdlib.h>
#include <string.h>

#define MAX_LISTS     32
#define MAX_BRACKETS  256
#define EMPH_LOOKBACK 128
#define LINK_SCAN     1024
#define TAG_SCAN      1024

static int is_sp(int c) { return c == ' ' || c == '\t'; }
static int is_ws(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }
static int is_digit(int c) { return c >= '0' && c <= '9'; }
static int is_alpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static int is_alnum(int c) { return is_alpha(c) || is_digit(c); }
static int is_punct(int c)
{
    return (c >= 33 && c <= 47) || (c >= 58 && c <= 64) || (c >= 91 && c <= 96) || (c >= 123 && c <= 126);
}
static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

typedef struct delim {
    size_t pos;
    int count, orig;
    char ch;
    char open, close;
} delim;

typedef struct bracket {
    size_t pos;
    int image;
} bracket;

typedef struct list_ctx {
    size_t w; /* content column, counted from the start of the line content after quote markers */
    int quote;
} list_ctx;

typedef struct hl {
    const char *s;
    size_t n;
    md_hl_func cb;
    void *user;
    size_t lo, hi; /* only spans touching [lo, hi) are reported */
    int first_line, end_line;
    int line;

    md_hl_span *v;
    size_t nv, capv;
    delim *d;
    size_t nd, capd;
    bracket br[MAX_BRACKETS];
    size_t nbr;

    int in_para;
    size_t para_a, para_b;
    int para_lists; /* containers open when the paragraph started */

    int in_fence;
    char fch;
    size_t flen, fbase;
    int fquote;

    int in_html, html_comment;
    int in_table;
    int in_fm, fm_end;

    list_ctx lists[MAX_LISTS];
    int nlists;
} hl;

/* ------------------------------------------------------------------------ */
/* Spans                                                                    */
/* ------------------------------------------------------------------------ */

static void push(hl *h, size_t a, size_t len, int kind, int level)
{
    if (!len || a + len <= h->lo || a >= h->hi) return;
    if (h->nv == h->capv) {
        h->capv = h->capv ? h->capv * 2 : 256;
        h->v = (md_hl_span *)md_xrealloc(h->v, h->capv * sizeof *h->v);
    }
    md_hl_span *x = &h->v[h->nv++];
    x->start = a;
    x->len = len;
    x->kind = kind;
    x->level = level;
}

static int span_cmp(const void *pa, const void *pb)
{
    const md_hl_span *a = (const md_hl_span *)pa, *b = (const md_hl_span *)pb;
    if (a->start != b->start) return a->start < b->start ? -1 : 1;
    if (a->len != b->len) return a->len > b->len ? -1 : 1;
    return a->kind - b->kind;
}

static void flush(hl *h)
{
    if (!h->nv) return;
    if (h->nv > 1) qsort(h->v, h->nv, sizeof *h->v, span_cmp);
    for (size_t i = 0; i < h->nv; i++) h->cb(h->user, &h->v[i]);
    h->nv = 0;
}

/* ------------------------------------------------------------------------ */
/* Line tests (on s[a..e), a at the first non-blank character)              */
/* ------------------------------------------------------------------------ */

static size_t trim_end(const char *s, size_t a, size_t e)
{
    while (e > a && is_sp((unsigned char)s[e - 1])) e--;
    return e;
}

static int blank(const char *s, size_t a, size_t e)
{
    for (size_t i = a; i < e; i++)
        if (!is_sp((unsigned char)s[i])) return 0;
    return 1;
}

static int det_atx(const char *s, size_t a, size_t e, size_t *k)
{
    size_t i = a;
    while (i < e && s[i] == '#') i++;
    if (i == a || i - a > 6 || (i < e && !is_sp((unsigned char)s[i]))) return 0;
    *k = i - a;
    return 1;
}

static int det_hr(const char *s, size_t a, size_t e)
{
    char ch = 0;
    int count = 0;
    for (size_t i = a; i < e; i++) {
        char c = s[i];
        if (is_sp((unsigned char)c)) continue;
        if (c != '-' && c != '*' && c != '_') return 0;
        if (!ch) ch = c;
        else if (c != ch) return 0;
        count++;
    }
    return count >= 3;
}

static int det_fence(const char *s, size_t a, size_t e, char *ch, size_t *len)
{
    if (a >= e || (s[a] != '`' && s[a] != '~')) return 0;
    size_t i = a;
    while (i < e && s[i] == s[a]) i++;
    if (i - a < 3) return 0;
    if (s[a] == '`')
        for (size_t j = i; j < e; j++)
            if (s[j] == '`') return 0;
    *ch = s[a];
    *len = i - a;
    return 1;
}

/* List marker: sets its length, where the content starts and whether the
 * item is empty. */
static int det_list(const char *s, size_t a, size_t e, size_t *mlen, size_t *content, int *empty, int *ordered,
                    long *start)
{
    size_t p;
    if (a >= e) return 0;
    if (s[a] == '-' || s[a] == '+' || s[a] == '*') {
        p = a + 1;
        *ordered = 0;
        *start = 0;
    } else if (is_digit((unsigned char)s[a])) {
        size_t k = a;
        long v = 0;
        while (k < e && is_digit((unsigned char)s[k]) && k - a < 9) v = v * 10 + (s[k++] - '0');
        if (k >= e || (s[k] != '.' && s[k] != ')')) return 0;
        p = k + 1;
        *ordered = 1;
        *start = v;
    } else {
        return 0;
    }
    if (p < e && !is_sp((unsigned char)s[p])) return 0;
    size_t sp = 0;
    while (p + sp < e && is_sp((unsigned char)s[p + sp])) sp++;
    *mlen = p - a;
    *empty = p + sp >= e;
    *content = (*empty || sp >= 5) ? p + (p < e ? 1 : 0) : p + sp;
    return 1;
}

static int det_fndef(const char *s, size_t a, size_t e, size_t *colon)
{
    if (a + 2 >= e || s[a] != '[' || s[a + 1] != '^') return 0;
    size_t k = a + 2;
    while (k < e && k - a < 1000 && s[k] != ']' && s[k] != '[' && !is_ws((unsigned char)s[k])) k++;
    if (k == a + 2 || k + 1 >= e || s[k] != ']' || s[k + 1] != ':') return 0;
    *colon = k + 1;
    return 1;
}

static int name_is(const char *s, size_t n, const char *name)
{
    size_t k = strlen(name);
    if (k != n) return 0;
    for (size_t i = 0; i < n; i++)
        if (lower((unsigned char)s[i]) != name[i]) return 0;
    return 1;
}

/* 0: not HTML, 1: a tag alone on its line, 2: block-level, 3: comment. */
static int det_html(const char *s, size_t a, size_t e)
{
    static const char *const tags[] = {
        "address", "article", "aside", "blockquote", "body", "center", "details", "dialog", "dd", "div",
        "dl", "dt", "fieldset", "figcaption", "figure", "footer", "form", "h1", "h2", "h3", "h4", "h5",
        "h6", "header", "hr", "html", "iframe", "legend", "li", "main", "menu", "nav", "ol", "p", "pre",
        "picture", "script", "section", "style", "summary", "table", "tbody", "td", "tfoot", "th", "thead",
        "tr", "ul", "video", "audio", "source", "br", NULL
    };
    if (a + 1 >= e || s[a] != '<') return 0;
    if (e - a >= 4 && memcmp(s + a, "<!--", 4) == 0) return 3;
    char c = s[a + 1];
    if (c == '!' || c == '?') return 2;
    size_t k = a + 1;
    if (c == '/') k++;
    if (k >= e || !is_alpha((unsigned char)s[k])) return 0;
    size_t ns = k;
    while (k < e && (is_alnum((unsigned char)s[k]) || s[k] == '-')) k++;
    if (k < e && s[k] != ' ' && s[k] != '>' && s[k] != '/') return 0;
    for (int i = 0; tags[i]; i++)
        if (name_is(s + ns, k - ns, tags[i])) return 2;
    size_t t = trim_end(s, a, e);
    if (t > a && s[t - 1] == '>') {
        int lt = 0;
        for (size_t j = a; j < t; j++)
            if (s[j] == '<') lt++;
        if (lt == 1) return 1;
    }
    return 0;
}

static int has_pipe(const char *s, size_t a, size_t e)
{
    for (size_t i = a; i < e; i++) {
        if (s[i] == '\\') i++;
        else if (s[i] == '|') return 1;
    }
    return 0;
}

static int is_delim_row(const char *s, size_t a, size_t e)
{
    int dash = 0, pipe = 0;
    for (size_t i = a; i < e; i++) {
        char c = s[i];
        if (c == '-') dash = 1;
        else if (c == '|') pipe = 1;
        else if (c != ':' && !is_sp((unsigned char)c)) return 0;
    }
    return dash && pipe;
}

static int starts_block(const char *s, size_t q, size_t e)
{
    size_t k, mlen, content, colon, flen;
    int empty, ordered, ht;
    long start;
    char ch;
    if (q < e && s[q] == '>') return 1;
    if (det_atx(s, q, e, &k) || det_hr(s, q, e) || det_fence(s, q, e, &ch, &flen)) return 1;
    if (det_list(s, q, e, &mlen, &content, &empty, &ordered, &start) && !empty) return 1;
    ht = det_html(s, q, e);
    if (ht == 2 || ht == 3) return 1;
    return det_fndef(s, q, e, &colon);
}

/* ------------------------------------------------------------------------ */
/* Inlines                                                                  */
/* ------------------------------------------------------------------------ */

static void push_delim(hl *h, size_t pos, int count, char ch, int open, int close)
{
    if (h->nd == h->capd) {
        h->capd = h->capd ? h->capd * 2 : 64;
        h->d = (delim *)md_xrealloc(h->d, h->capd * sizeof *h->d);
    }
    delim *x = &h->d[h->nd++];
    x->pos = pos;
    x->count = x->orig = count;
    x->ch = ch;
    x->open = (char)open;
    x->close = (char)close;
}

static void process_emphasis(hl *h)
{
    for (size_t ci = 0; ci < h->nd; ci++) {
        delim *cl = &h->d[ci];
        if (!cl->close) continue;
        while (cl->count > 0) {
            size_t oi = 0;
            int found = 0;
            size_t stop = ci > EMPH_LOOKBACK ? ci - EMPH_LOOKBACK : 0;
            for (size_t k = ci; k > stop; k--) {
                delim *op = &h->d[k - 1];
                if (!op->count || op->ch != cl->ch || !op->open) continue;
                if (cl->ch == '~') {
                    if (op->count != cl->count) continue;
                } else if ((op->close || cl->open) && (op->orig + cl->orig) % 3 == 0 &&
                           !(op->orig % 3 == 0 && cl->orig % 3 == 0)) {
                    continue;
                }
                oi = k - 1;
                found = 1;
                break;
            }
            if (!found) break;
            delim *op = &h->d[oi];
            int use = cl->ch == '~' ? cl->count : (cl->count >= 2 && op->count >= 2 ? 2 : 1);
            int kind = cl->ch == '~' ? MD_HL_STRIKE : use == 2 ? MD_HL_STRONG : MD_HL_EMPH;
            size_t a = op->pos + (size_t)op->count - (size_t)use;
            size_t b = cl->pos + (size_t)use;
            push(h, a, b - a, kind, 0);
            op->count -= use;
            cl->pos += (size_t)use;
            cl->count -= use;
            for (size_t k = oi + 1; k < ci; k++) h->d[k].count = 0;
        }
    }
    h->nd = 0;
}

/* Matching ')' for the '(' at s[j], or 0. */
static size_t skip_ws_one_break(const char *s, size_t k, size_t lim)
{
    int breaks = 0;
    while (k < lim && is_ws((unsigned char)s[k])) {
        if (s[k] == '\n' && ++breaks > 1) break;
        k++;
    }
    return k;
}

/* "(destination "title")" as CommonMark has it: destination, then an
 * optional title, each search stopping early on input that cannot be a
 * link, so failed attempts stay short. */
static size_t link_dest_end(const char *s, size_t j, size_t b)
{
    size_t lim = j + LINK_SCAN < b ? j + LINK_SCAN : b;
    size_t k = skip_ws_one_break(s, j + 1, lim);
    if (k < lim && s[k] == '<') {
        for (k++; k < lim && s[k] != '>'; k++) {
            if (s[k] == '\n' || s[k] == '\r' || s[k] == '<') return 0;
            if (s[k] == '\\') k++;
        }
        if (k >= lim) return 0;
        k++;
    } else {
        int depth = 0;
        while (k < lim) {
            char c = s[k];
            if (c == '\\' && k + 1 < lim) {
                k += 2;
                continue;
            }
            if (is_ws((unsigned char)c) || (unsigned char)c < 0x20) break;
            if (c == '(' && ++depth > 32) return 0;
            if (c == ')') {
                if (depth == 0) break;
                depth--;
            }
            k++;
        }
        if (depth) return 0;
    }
    size_t before = k;
    k = skip_ws_one_break(s, k, lim);
    if (k < lim && k > before && (s[k] == '"' || s[k] == '\'' || s[k] == '(')) {
        char close = s[k] == '(' ? ')' : s[k];
        for (k++; k < lim && s[k] != close; k++)
            if (s[k] == '\\') k++;
        if (k >= lim) return 0;
        k = skip_ws_one_break(s, k + 1, lim);
    }
    return k < lim && s[k] == ')' ? k : 0;
}

/* <scheme:...>, <user@host> or an HTML tag at s[i] == '<'. Returns the
 * index of the closing '>' or 0, and whether it is a link. */
static size_t angle(const char *s, size_t i, size_t b, int *link)
{
    size_t lim = i + TAG_SCAN < b ? i + TAG_SCAN : b;
    size_t k = i + 1;
    *link = 0;
    if (k < lim && is_alpha((unsigned char)s[k])) {
        size_t m = k;
        while (m < lim && (is_alnum((unsigned char)s[m]) || s[m] == '+' || s[m] == '.' || s[m] == '-')) m++;
        if (m < lim && s[m] == ':' && m - k >= 2) {
            while (m < lim && s[m] != '>' && (unsigned char)s[m] > ' ' && s[m] != '<') m++;
            if (m < lim && s[m] == '>') {
                *link = 1;
                return m;
            }
        }
        m = k;
        while (m < lim && (is_alnum((unsigned char)s[m]) || strchr(".!#$%&'*+/=?^_`{|}~-", s[m]))) m++;
        if (m < lim && s[m] == '@') {
            m++;
            size_t d = m;
            while (m < lim && (is_alnum((unsigned char)s[m]) || s[m] == '-' || s[m] == '.')) m++;
            if (m > d && m < lim && s[m] == '>') {
                *link = 1;
                return m;
            }
        }
    }
    if (lim - i >= 7 && memcmp(s + i, "<!--", 4) == 0) {
        for (size_t m = i + 4; m + 2 < lim; m++)
            if (s[m] == '-' && s[m + 1] == '-' && s[m + 2] == '>') return m + 2;
        return 0;
    }
    if (k < lim && s[k] == '/') k++;
    if (k >= lim || !is_alpha((unsigned char)s[k])) return 0;
    while (k < lim && (is_alnum((unsigned char)s[k]) || s[k] == '-')) k++;
    if (k < lim && s[k] != '>' && !is_ws((unsigned char)s[k]) && s[k] != '/') return 0;
    char quote = 0;
    for (; k < lim; k++) {
        char c = s[k];
        if (quote) {
            if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '>') {
            return k;
        } else if (c == '<') {
            return 0;
        }
    }
    return 0;
}

static size_t bare_url(const char *s, size_t i, size_t a, size_t b)
{
    if (i > a) {
        char p = s[i - 1];
        if (!is_ws((unsigned char)p) && p != '*' && p != '_' && p != '~' && p != '(') return 0;
    }
    size_t pre;
    if (b - i > 8 && memcmp(s + i, "https://", 8) == 0) pre = 8;
    else if (b - i > 7 && memcmp(s + i, "http://", 7) == 0) pre = 7;
    else if (b - i > 4 && memcmp(s + i, "www.", 4) == 0) pre = 4;
    else return 0;
    size_t e = i + pre, open = 0, close = 0;
    while (e < b && !is_ws((unsigned char)s[e]) && s[e] != '<') {
        if (s[e] == '(') open++;
        else if (s[e] == ')') close++;
        e++;
    }
    while (e > i + pre && s[e - 1] && strchr("?!.,:*_~'\")", s[e - 1])) {
        if (s[e - 1] == ')') {
            if (close <= open) break;
            close--;
        }
        e--;
    }
    if (e <= i + pre || (pre == 4 && !is_alnum((unsigned char)s[i + 4]))) return 0;
    return e;
}

static void inlines(hl *h, size_t a, size_t b)
{
    const char *s = h->s;
    size_t noclose[33]; /* no closing backtick run of that length at or after this offset */
    memset(noclose, 0, sizeof noclose);
    h->nd = 0;
    h->nbr = 0;
    size_t i = a;
    while (i < b) {
        char c = s[i];
        switch (c) {
        case '\\':
            if (i + 1 < b && is_punct((unsigned char)s[i + 1])) {
                push(h, i, 2, MD_HL_ESCAPE, 0);
                i += 2;
            } else {
                i++;
            }
            break;
        case '`': {
            size_t k = i;
            while (k < b && s[k] == '`') k++;
            size_t run = k - i, j = k, found = 0;
            if (run <= 32 && noclose[run] && k >= noclose[run]) {
                i = k;
                break;
            }
            while (j < b) {
                if (s[j] == '`') {
                    size_t m = j;
                    while (m < b && s[m] == '`') m++;
                    if (m - j == run) {
                        found = 1;
                        break;
                    }
                    j = m;
                } else {
                    j++;
                }
            }
            if (found) {
                push(h, i, j + run - i, MD_HL_CODE, 0);
                i = j + run;
            } else {
                if (run <= 32) noclose[run] = k;
                i = k;
            }
            break;
        }
        case '*':
        case '_':
        case '~': {
            size_t k = i;
            while (k < b && s[k] == c) k++;
            int run = (int)(k - i);
            if (c == '~' && run > 2) {
                i = k;
                break;
            }
            unsigned char before = i > a ? (unsigned char)s[i - 1] : ' ';
            unsigned char after = k < b ? (unsigned char)s[k] : ' ';
            int ws_b = is_ws(before), ws_a = is_ws(after);
            int p_b = is_punct(before), p_a = is_punct(after);
            int left = !ws_a && (!p_a || ws_b || p_b);
            int right = !ws_b && (!p_b || ws_a || p_a);
            int open = left, close = right;
            if (c == '_') {
                open = left && (!right || p_b);
                close = right && (!left || p_a);
            }
            if (open || close) push_delim(h, i, run, c, open, close);
            i = k;
            break;
        }
        case '!':
            if (i + 1 < b && s[i + 1] == '[') {
                if (h->nbr < MAX_BRACKETS) {
                    h->br[h->nbr].pos = i;
                    h->br[h->nbr].image = 1;
                    h->nbr++;
                }
                i += 2;
            } else {
                i++;
            }
            break;
        case '[': {
            if (i + 2 < b && s[i + 1] == '^') {
                size_t k = i + 2;
                while (k < b && k - i < 1000 && s[k] != ']' && s[k] != '[' && !is_ws((unsigned char)s[k])) k++;
                if (k > i + 2 && k < b && s[k] == ']') {
                    push(h, i, k + 1 - i, MD_HL_FOOTNOTE_REF, 0);
                    i = k + 1;
                    break;
                }
            }
            if (h->nbr < MAX_BRACKETS) {
                h->br[h->nbr].pos = i;
                h->br[h->nbr].image = 0;
                h->nbr++;
            }
            i++;
            break;
        }
        case ']': {
            if (!h->nbr) {
                i++;
                break;
            }
            bracket br = h->br[--h->nbr];
            size_t j = i + 1, m = 0;
            if (j < b && s[j] == '(') {
                m = link_dest_end(s, j, b);
            } else if (j < b && s[j] == '[') {
                size_t lim = j + 1000 < b ? j + 1000 : b;
                for (size_t k = j + 1; k < lim; k++) {
                    if (s[k] == '\\') {
                        k++;
                        continue;
                    }
                    if (s[k] == '[') break;
                    if (s[k] == ']') {
                        m = k;
                        break;
                    }
                }
            }
            if (!m) {
                i++;
                break;
            }
            if (br.image) {
                push(h, br.pos, m + 1 - br.pos, MD_HL_IMAGE, 0);
            } else {
                push(h, br.pos, i + 1 - br.pos, MD_HL_LINK_TEXT, 0);
                push(h, j, m + 1 - j, MD_HL_LINK_URL, 0);
            }
            i = m + 1;
            break;
        }
        case '<': {
            int link;
            size_t end = angle(s, i, b, &link);
            if (end) {
                push(h, i, end + 1 - i, link ? MD_HL_LINK_URL : MD_HL_HTML, 0);
                i = end + 1;
            } else {
                i++;
            }
            break;
        }
        case 'h':
        case 'w': {
            size_t end = bare_url(s, i, a, b);
            if (end) {
                push(h, i, end - i, MD_HL_LINK_URL, 0);
                i = end;
            } else {
                i++;
            }
            break;
        }
        default:
            i++;
            break;
        }
    }
    process_emphasis(h);
}

/* Inline spans run over line breaks inside a paragraph but must not
 * include the breaks themselves; split them. */
static void split_spans(hl *h, size_t from)
{
    size_t n = h->nv;
    for (size_t k = from; k < n; k++) {
        md_hl_span x = h->v[k];
        size_t e = x.start + x.len;
        size_t p = x.start;
        int first = 1;
        while (p < e) {
            size_t q = p;
            while (q < e && h->s[q] != '\n' && h->s[q] != '\r') q++;
            if (first) {
                h->v[k].len = q - p;
                first = 0;
            } else if (q > p) {
                push(h, p, q - p, x.kind, x.level);
            }
            while (q < e && (h->s[q] == '\n' || h->s[q] == '\r')) q++;
            p = q;
        }
    }
    /* drop the spans that became empty */
    size_t w = from;
    for (size_t k = from; k < h->nv; k++)
        if (h->v[k].len) h->v[w++] = h->v[k];
    h->nv = w;
}

static void end_para(hl *h)
{
    if (!h->in_para) return;
    h->in_para = 0;
    if (h->para_b > h->lo && h->para_a < h->hi) {
        size_t from = h->nv;
        inlines(h, h->para_a, h->para_b);
        split_spans(h, from);
    }
    flush(h);
}

static void start_para(hl *h, size_t a, size_t e)
{
    if (!h->in_para) {
        h->in_para = 1;
        h->para_a = a;
        h->para_lists = h->nlists;
    }
    h->para_b = e;
}

/* ------------------------------------------------------------------------ */
/* Blocks                                                                   */
/* ------------------------------------------------------------------------ */

static void table_row(hl *h, size_t q, size_t e)
{
    const char *s = h->s;
    size_t t = trim_end(s, q, e);
    if (is_delim_row(s, q, t)) {
        push(h, q, t - q, MD_HL_TABLE_PIPE, 0);
        return;
    }
    size_t cell = q;
    for (size_t i = q; i <= t; i++) {
        if (i < t && s[i] == '\\') {
            i++;
            continue;
        }
        if (i == t || s[i] == '|') {
            size_t ca = cell, cb = i;
            while (ca < cb && is_sp((unsigned char)s[ca])) ca++;
            cb = trim_end(s, ca, cb);
            if (cb > ca) inlines(h, ca, cb);
            if (i < t) push(h, i, 1, MD_HL_TABLE_PIPE, 0);
            cell = i + 1;
        }
    }
}

/* Start and end of the next line (without its line break), or 0. */
static int next_line(const hl *h, size_t e, size_t *na, size_t *ne)
{
    const char *s = h->s;
    size_t i = e;
    if (i < h->n && s[i] == '\r') i++;
    if (i < h->n && s[i] == '\n') i++;
    if (i >= h->n) return 0;
    size_t j = i;
    while (j < h->n && s[j] != '\n' && s[j] != '\r') j++;
    *na = i;
    *ne = j;
    return 1;
}

/* The next line, after `quote` quote markers and indentation, is a table
 * delimiter row. */
static int next_is_delim_row(const hl *h, size_t e, int quote)
{
    size_t a, b;
    if (!next_line(h, e, &a, &b)) return 0;
    const char *s = h->s;
    for (int k = 0; k < quote; k++) {
        while (a < b && is_sp((unsigned char)s[a])) a++;
        if (a < b && s[a] == '>') a++;
    }
    while (a < b && is_sp((unsigned char)s[a])) a++;
    return is_delim_row(s, a, trim_end(s, a, b));
}

static size_t indent_of(const char *s, size_t a, size_t e)
{
    size_t col = 0;
    for (size_t i = a; i < e; i++) {
        if (s[i] == ' ') col++;
        else if (s[i] == '\t') col += 4 - col % 4;
        else break;
    }
    return col;
}

static size_t skip_blanks(const char *s, size_t a, size_t e)
{
    while (a < e && is_sp((unsigned char)s[a])) a++;
    return a;
}

/* The line content s[q..e) (q at the first non-blank character, rel its
 * indentation inside the innermost container, lp the start of the line
 * after its quote markers) of a line that is not inside a fence, front
 * matter or an HTML block. */
static void classify(hl *h, size_t lp, size_t q, size_t e, size_t rel, int quote, int depth)
{
    const char *s = h->s;
    size_t k, mlen, content, colon, flen;
    int empty, ordered;
    long start;
    char ch;

    if (q >= e) return;
    if (rel >= 4) {
        if (h->in_para) {
            start_para(h, q, e);
            return;
        }
        h->in_table = 0;
        size_t from = q;
        for (size_t drop = rel - 4; drop && from > lp && is_sp((unsigned char)s[from - 1]); drop--) from--;
        push(h, from, e - from, MD_HL_CODE_BLOCK, 0);
        return;
    }

    /* setext underline */
    if (h->in_para && !h->in_table) {
        size_t t = trim_end(s, q, e);
        char u = s[q];
        if (u == '=' || u == '-') {
            size_t i = q;
            while (i < t && s[i] == u) i++;
            if (i == t) {
                int level = u == '=' ? 1 : 2;
                size_t from = h->nv;
                push(h, h->para_a, h->para_b - h->para_a, MD_HL_HEADING, level);
                split_spans(h, from);
                push(h, q, t - q, MD_HL_SETEXT, level);
                end_para(h);
                return;
            }
        }
    }

    if (h->in_table) {
        if (s[q] == '>' || starts_block(s, q, e)) {
            h->in_table = 0;
        } else {
            table_row(h, q, e);
            return;
        }
    }

    if (det_hr(s, q, e)) {
        end_para(h);
        push(h, q, trim_end(s, q, e) - q, MD_HL_RULE, 0);
        return;
    }

    if (depth < 16 && s[q] == '>') { /* a quote inside a list item: "- > text" */
        end_para(h);
        push(h, q, 1, MD_HL_QUOTE_MARK, 0);
        size_t r = q + 1;
        if (r < e && s[r] == ' ') r++;
        size_t c = skip_blanks(s, r, e);
        classify(h, r, c, e, indent_of(s, r, e), quote + 1, depth + 1);
        return;
    }

    if (depth < 16 && det_list(s, q, e, &mlen, &content, &empty, &ordered, &start) &&
        !(h->in_para && (empty || (ordered && start != 1)))) {
        end_para(h);
        push(h, q, mlen, MD_HL_LIST_MARK, 0);
        if (h->nlists < MAX_LISTS) {
            h->lists[h->nlists].w = content - lp;
            h->lists[h->nlists].quote = quote;
            h->nlists++;
        }
        size_t r = content;
        if (r + 2 < e && s[r] == '[' && (s[r + 1] == ' ' || s[r + 1] == 'x' || s[r + 1] == 'X') && s[r + 2] == ']' &&
            (r + 3 == e || s[r + 3] == ' ')) {
            push(h, r, 3, MD_HL_TASK, 0);
            r = skip_blanks(s, r + 3, e);
        }
        size_t c = skip_blanks(s, r, e);
        if (c < e) classify(h, lp, c, e, indent_of(s, r, e), quote, depth + 1);
        return;
    }

    if (det_fndef(s, q, e, &colon)) {
        end_para(h);
        push(h, q, colon + 1 - q, MD_HL_FOOTNOTE_DEF, 0);
        if (h->nlists < MAX_LISTS) {
            h->lists[h->nlists].w = (q - lp) + 4;
            h->lists[h->nlists].quote = quote;
            h->nlists++;
        }
        size_t c = skip_blanks(s, colon + 1, e);
        if (c < e) start_para(h, c, e);
        return;
    }

    if (det_fence(s, q, e, &ch, &flen)) {
        end_para(h);
        push(h, q, trim_end(s, q, e) - q, MD_HL_FENCE, 0);
        h->in_fence = 1;
        h->fch = ch;
        h->flen = flen;
        h->fbase = q - lp;
        h->fquote = quote;
        return;
    }

    if (det_atx(s, q, e, &k)) {
        end_para(h);
        int level = (int)k;
        push(h, q, k, MD_HL_HEADING_MARK, level);
        size_t ca = skip_blanks(s, q + k, e), cb = trim_end(s, ca, e);
        size_t hs = cb;
        while (hs > ca && s[hs - 1] == '#') hs--;
        if (hs < cb && (hs == ca || is_sp((unsigned char)s[hs - 1]))) {
            push(h, hs, cb - hs, MD_HL_HEADING_MARK, level);
            cb = trim_end(s, ca, hs);
        }
        if (cb > ca) {
            push(h, ca, cb - ca, MD_HL_HEADING, level);
            inlines(h, ca, cb);
        }
        return;
    }

    {
        int ht = det_html(s, q, e);
        if (ht && !(h->in_para && ht == 1)) {
            end_para(h);
            push(h, q, e - q, MD_HL_HTML, 0);
            h->in_html = 1;
            h->html_comment = ht == 3;
            if (ht == 3)
                for (size_t i = q + 4; i + 2 < e; i++)
                    if (s[i] == '-' && s[i + 1] == '-' && s[i + 2] == '>') h->in_html = 0;
            return;
        }
    }

    if (has_pipe(s, q, e) && next_is_delim_row(h, e, quote)) {
        end_para(h);
        h->in_table = 1;
        table_row(h, q, e);
        return;
    }

    /* link reference definition: [label]: destination */
    if (!h->in_para && s[q] == '[') {
        size_t i = q + 1;
        while (i < e && i - q < 1000 && s[i] != ']' && s[i] != '[') i += s[i] == '\\' ? 2 : 1;
        if (i + 1 < e && s[i] == ']' && s[i + 1] == ':' && i > q + 1) {
            push(h, q, i + 1 - q, MD_HL_LINK_TEXT, 0);
            size_t da = skip_blanks(s, i + 2, e), db = da;
            while (db < e && !is_sp((unsigned char)s[db])) db++;
            if (db > da) {
                push(h, da, db - da, MD_HL_LINK_URL, 0);
                return;
            }
        }
    }

    start_para(h, q, e);
}

static void do_line(hl *h, size_t a, size_t e)
{
    const char *s = h->s;
    if (h->in_fm) {
        push(h, a, e - a, MD_HL_FRONT_MATTER, 0);
        if (h->line != h->fm_end && h->line != 0 && a < e && !is_sp((unsigned char)s[a]) && s[a] != '#' &&
            s[a] != '-') {
            for (size_t i = a; i < e; i++)
                if (s[i] == ':' && (i + 1 == e || s[i + 1] == ' ')) {
                    push(h, a, i + 1 - a, MD_HL_FRONT_MATTER_KEY, 0);
                    break;
                }
        }
        if (h->line == h->fm_end) h->in_fm = 0;
        return;
    }

    if (h->in_html && h->html_comment) {
        push(h, a, e - a, MD_HL_HTML, 0);
        for (size_t i = a; i + 2 < e; i++)
            if (s[i] == '-' && s[i + 1] == '-' && s[i + 2] == '>') h->in_html = 0;
        return;
    }

    /* quote markers (inside a fence only as many as the fence has) */
    size_t p = a;
    int quote = 0;
    for (;;) {
        if (h->in_fence && quote >= h->fquote) break;
        size_t i = p, sp = 0;
        while (i < e && s[i] == ' ' && sp < 3) {
            i++;
            sp++;
        }
        if (i < e && s[i] == '>') {
            push(h, i, 1, MD_HL_QUOTE_MARK, 0);
            quote++;
            p = i + 1;
            if (p < e && s[p] == ' ') p++;
            continue;
        }
        break;
    }

    if (h->in_fence) {
        if (quote < h->fquote) {
            h->in_fence = 0; /* the quote around the fence ended */
        } else {
            size_t i = p, col = 0;
            while (i < e && s[i] == ' ' && col < h->fbase) {
                i++;
                col++;
            }
            size_t q = skip_blanks(s, i, e);
            if (q - i <= 3 && q < e && s[q] == h->fch) {
                size_t r = q;
                while (r < e && s[r] == h->fch) r++;
                if ((size_t)(r - q) >= h->flen && blank(s, r, e)) {
                    push(h, q, r - q, MD_HL_FENCE, 0);
                    h->in_fence = 0;
                    return;
                }
            }
            push(h, i, e - i, MD_HL_CODE_BLOCK, 0);
            return;
        }
    }

    if (blank(s, p, e)) {
        end_para(h);
        h->in_table = 0;
        h->in_html = 0;
        return;
    }
    if (h->in_html) {
        push(h, p, e - p, MD_HL_HTML, 0);
        return;
    }

    size_t ind = indent_of(s, p, e);
    size_t q = skip_blanks(s, p, e);
    while (h->nlists && h->lists[h->nlists - 1].quote > quote) h->nlists--;
    /* lazy continuation of a paragraph in a list item or footnote */
    if (h->in_para && h->nlists && ind < h->lists[h->nlists - 1].w && !starts_block(s, q, e)) {
        size_t t = trim_end(s, q, e);
        int underline = 0;
        if (t > q && (s[q] == '=' || s[q] == '-')) {
            size_t i = q;
            while (i < t && s[i] == s[q]) i++;
            underline = i == t;
        }
        if (!underline) {
            start_para(h, q, e);
            return;
        }
    }
    while (h->nlists && h->lists[h->nlists - 1].w > ind) h->nlists--;
    /* the line left the container of the open paragraph (a new list item
     * "2." after "1. first"): that paragraph ends, so the rule that only
     * "1." may interrupt a paragraph does not apply */
    if (h->in_para && h->nlists < h->para_lists) end_para(h);
    size_t base = h->nlists ? h->lists[h->nlists - 1].w : 0;
    classify(h, p, q, e, ind - base, quote, 0);
}

/* Line number of the line that closes front matter opened on line 0, or
 * -1 when the text has none. */
static int front_matter_end(const char *s, size_t n)
{
    size_t i = 0;
    if (n >= 3 && (unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF) i = 3;
    int line = 0;
    while (i < n) {
        size_t j = i;
        while (j < n && s[j] != '\n' && s[j] != '\r') j++;
        size_t t = trim_end(s, i, j);
        int three = t - i == 3 && (memcmp(s + i, "---", 3) == 0 || (line > 0 && memcmp(s + i, "...", 3) == 0));
        if (line == 0 && !three) return -1;
        if (line > 0 && three) return line;
        if (j < n && s[j] == '\r') j++;
        if (j < n && s[j] == '\n') j++;
        i = j;
        line++;
    }
    return -1;
}

void md_highlight_lines(const char *text, size_t len, int first_line, int end_line, md_hl_func cb, void *user)
{
    if (!text || !cb) return;
    hl h;
    memset(&h, 0, sizeof h);
    h.s = text;
    h.n = len;
    h.cb = cb;
    h.user = user;
    h.first_line = first_line < 0 ? 0 : first_line;
    h.end_line = end_line < 0 ? -1 : end_line;
    h.lo = h.first_line == 0 ? 0 : len;
    h.hi = len + 1;
    h.fm_end = front_matter_end(text, len);
    h.in_fm = h.fm_end > 0;

    size_t pos = 0;
    if (len >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF)
        pos = 3;
    while (pos < len) {
        if (h.line == h.first_line) h.lo = pos;
        if (h.end_line >= 0 && h.line >= h.end_line) {
            if (h.hi > len) h.hi = pos;
            if (!h.in_para) break; /* a paragraph may still colour the range */
        }
        size_t e = pos;
        while (e < len && text[e] != '\n' && text[e] != '\r') e++;
        do_line(&h, pos, e);
        if (!h.in_para) flush(&h);
        pos = e;
        if (pos < len && text[pos] == '\r') {
            pos++;
            if (pos < len && text[pos] == '\n') pos++;
        } else if (pos < len) {
            pos++; /* '\n' */
        }
        h.line++;
    }
    end_para(&h);
    flush(&h);
    free(h.v);
    free(h.d);
}

void md_highlight(const char *text, size_t len, md_hl_func cb, void *user)
{
    md_highlight_lines(text, len, 0, -1, cb, user);
}

typedef struct span_list {
    md_hl_span *v;
    size_t n, cap;
} span_list;

static void collect(void *user, const md_hl_span *span)
{
    span_list *L = (span_list *)user;
    if (L->n == L->cap) {
        L->cap = L->cap ? L->cap * 2 : 256;
        L->v = (md_hl_span *)md_xrealloc(L->v, L->cap * sizeof *L->v);
    }
    L->v[L->n++] = *span;
}

md_hl_span *md_highlight_spans(const char *text, size_t len, size_t *count)
{
    span_list L = {NULL, 0, 0};
    md_highlight(text, len, collect, &L);
    *count = L.n;
    return L.v;
}

/*
 * Domdly - a lightweight Markdown reader and editor
 * Copyright (C) 2026 Dogukan Sahil and Domdly contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * HTML to Markdown for pasting. The HTML is read into a small element tree
 * (with the implied end tags browsers add), Word's paragraph lists are
 * turned into real lists, and the tree is written out block by block.
 * Inline text goes through md_write_inline(), so escaping is the same as
 * when the Read view writes text back. Portable C99, no I/O.
 */
#include "html2md.h"
#include "markdown.h"
#include "md_write.h"
#include "mdbuf.h"

#include <stdlib.h>
#include <string.h>

#define MAX_TREE_DEPTH 128

/* ------------------------------------------------------------------------ */
/* Element tree                                                             */
/* ------------------------------------------------------------------------ */

enum { N_ELEM, N_TEXT };

typedef struct hnode {
    int kind;
    char name[32];        /* lower case */
    const char *attrs;    /* raw attribute text (NULL for made-up nodes) */
    size_t alen;
    const char *text;     /* N_TEXT: raw text, entities not decoded */
    size_t tlen;
    struct hnode *parent, *first, *last, *prev, *next;
} hnode;

static hnode *node_new(int kind, const char *name)
{
    hnode *n = (hnode *)md_xcalloc(1, sizeof *n);
    n->kind = kind;
    if (name) {
        size_t k = strlen(name);
        if (k >= sizeof n->name) k = sizeof n->name - 1;
        memcpy(n->name, name, k);
    }
    return n;
}

static void node_append(hnode *parent, hnode *c)
{
    c->parent = parent;
    c->next = NULL;
    c->prev = parent->last;
    if (parent->last) parent->last->next = c;
    else parent->first = c;
    parent->last = c;
}

static void node_unlink(hnode *n)
{
    if (n->prev) n->prev->next = n->next;
    else if (n->parent) n->parent->first = n->next;
    if (n->next) n->next->prev = n->prev;
    else if (n->parent) n->parent->last = n->prev;
    n->prev = n->next = n->parent = NULL;
}

static void node_insert_before(hnode *ref, hnode *n)
{
    n->parent = ref->parent;
    n->next = ref;
    n->prev = ref->prev;
    if (ref->prev) ref->prev->next = n;
    else if (ref->parent) ref->parent->first = n;
    ref->prev = n;
}

static void node_free(hnode *n)
{
    hnode *c = n->first;
    while (c) {
        hnode *next = c->next;
        node_free(c);
        c = next;
    }
    free(n);
}

static int is_name(const hnode *n, const char *name) { return n && n->kind == N_ELEM && strcmp(n->name, name) == 0; }

static int in_list(const char *name, const char *const *list)
{
    for (; *list; list++)
        if (strcmp(name, *list) == 0) return 1;
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Tokenizer                                                                */
/* ------------------------------------------------------------------------ */

enum { TK_TEXT, TK_START, TK_END, TK_SKIP };

typedef struct tok {
    int kind;
    int self_closing;
    char name[32];
    const char *attrs, *text;
    size_t alen, tlen;
} tok;

static int is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static int is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }
static char lower(char c) { return (char)(c >= 'A' && c <= 'Z' ? c + 32 : c); }

static size_t find_ci(const char *s, size_t n, size_t i, const char *what)
{
    size_t w = strlen(what);
    for (; i + w <= n; i++) {
        size_t k = 0;
        while (k < w && lower(s[i + k]) == what[k]) k++;
        if (k == w) return i;
    }
    return n;
}

static size_t next_tok(const char *s, size_t n, size_t i, tok *t)
{
    memset(t, 0, sizeof *t);
    if (s[i] == '<') {
        if (i + 3 < n && memcmp(s + i, "<!--", 4) == 0) {
            size_t e = find_ci(s, n, i + 4, "-->");
            t->kind = TK_SKIP;
            return e < n ? e + 3 : n;
        }
        if (i + 1 < n && (s[i + 1] == '!' || s[i + 1] == '?')) {
            /* doctype, <![if ...]>, <![endif]>, <![CDATA[...]]>, <?xml ...?> */
            size_t e = find_ci(s, n, i, ">");
            t->kind = TK_SKIP;
            return e < n ? e + 1 : n;
        }
        size_t j = i + 1;
        int closing = j < n && s[j] == '/';
        if (closing) j++;
        if (j < n && is_alpha(s[j])) {
            size_t k = 0;
            while (j < n && (is_alpha(s[j]) || (s[j] >= '0' && s[j] <= '9') || s[j] == '-' || s[j] == ':' ||
                             s[j] == '_' || s[j] == '.')) {
                if (k < sizeof t->name - 1) t->name[k++] = lower(s[j]);
                j++;
            }
            size_t a = j;
            char q = 0;
            while (j < n && (q || s[j] != '>')) {
                if (q && s[j] == q) q = 0;
                else if (!q && (s[j] == '"' || s[j] == '\'') && j > a && (s[j - 1] == '=' || is_space(s[j - 1])))
                    q = s[j];
                j++;
            }
            if (j < n) {
                t->kind = closing ? TK_END : TK_START;
                t->attrs = s + a;
                t->alen = j - a;
                t->self_closing = j > a && s[j - 1] == '/';
                return j + 1;
            }
            /* an unfinished tag at the end: drop it like a browser */
            t->kind = TK_SKIP;
            return n;
        }
        t->kind = TK_TEXT; /* a lone "<" */
        t->text = s + i;
        t->tlen = 1;
        return i + 1;
    }
    size_t j = i;
    while (j < n && s[j] != '<') j++;
    t->kind = TK_TEXT;
    t->text = s + i;
    t->tlen = j - i;
    return j;
}

/* ------------------------------------------------------------------------ */
/* Tree builder with the implied end tags of HTML                          */
/* ------------------------------------------------------------------------ */

/* Their content is plain text up to the matching end tag, and it is dropped. */
static const char *const raw_text[] = {"script", "style", "title", "textarea", "xmp", "noscript",
                                       "iframe", "noembed", "noframes", NULL};
static const char *const void_tags[] = {"area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta",
                                        "param", "source", "track", "wbr", "keygen", "basefont", "frame", NULL};
/* Start tags that close an open <p>. */
static const char *const closes_p[] = {"address", "article", "aside", "blockquote", "center", "details", "dialog",
                                       "dir", "div", "dl", "dd", "dt", "fieldset", "figcaption", "figure",
                                       "footer", "form", "h1", "h2", "h3", "h4", "h5", "h6", "header", "hgroup",
                                       "hr", "li", "main", "menu", "nav", "ol", "p", "pre", "section", "summary",
                                       "table", "ul", "listing", NULL};
static const char *const p_scope[] = {"#root", "html", "table", "td", "th", "caption", "button", "template",
                                      "object", "marquee", "applet", NULL};

typedef struct builder {
    hnode **st;
    int depth, cap;
} builder;

static hnode *top(builder *b) { return b->st[b->depth - 1]; }

static void push(builder *b, hnode *n)
{
    if (b->depth == b->cap) {
        b->cap *= 2;
        b->st = (hnode **)md_xrealloc(b->st, (size_t)b->cap * sizeof *b->st);
    }
    b->st[b->depth++] = n;
}

/* Closes the innermost open element named `name` unless one of `stop`
 * (or the root) is found first. */
static void close_open(builder *b, const char *const *names, const char *const *stop)
{
    for (int k = b->depth - 1; k > 0; k--) {
        if (in_list(b->st[k]->name, names)) {
            b->depth = k;
            return;
        }
        if (stop && in_list(b->st[k]->name, stop)) return;
    }
}

static hnode *build_tree(const char *s, size_t n)
{
    static const char *const p_name[] = {"p", NULL};
    static const char *const li_name[] = {"li", NULL};
    static const char *const li_stop[] = {"ul", "ol", "menu", "dir", "table", "td", "th", NULL};
    static const char *const dd_name[] = {"dd", "dt", NULL};
    static const char *const dd_stop[] = {"dl", "table", "td", "th", NULL};
    static const char *const cell_name[] = {"td", "th", NULL};
    static const char *const cell_stop[] = {"tr", "table", NULL};
    static const char *const tr_name[] = {"tr", NULL};
    static const char *const tr_stop[] = {"table", "thead", "tbody", "tfoot", NULL};
    static const char *const sect_name[] = {"thead", "tbody", "tfoot", NULL};
    static const char *const sect_stop[] = {"table", NULL};
    static const char *const heading[] = {"h1", "h2", "h3", "h4", "h5", "h6", NULL};
    static const char *const option[] = {"option", NULL};

    builder b;
    b.cap = 32;
    b.depth = 0;
    b.st = (hnode **)md_xmalloc((size_t)b.cap * sizeof *b.st);
    hnode *root = node_new(N_ELEM, "#root");
    push(&b, root);

    size_t i = 0;
    while (i < n) {
        tok t;
        i = next_tok(s, n, i, &t);
        if (t.kind == TK_SKIP) continue;
        if (t.kind == TK_TEXT) {
            hnode *last = top(&b)->last;
            if (last && last->kind == N_TEXT && last->text + last->tlen == t.text) {
                last->tlen += t.tlen;
            } else {
                hnode *x = node_new(N_TEXT, NULL);
                x->text = t.text;
                x->tlen = t.tlen;
                node_append(top(&b), x);
            }
            continue;
        }
        if (t.kind == TK_END) {
            if (strcmp(t.name, "br") == 0) { /* </br> acts as <br> */
                node_append(top(&b), node_new(N_ELEM, "br"));
                continue;
            }
            for (int k = b.depth - 1; k > 0; k--) {
                if (strcmp(b.st[k]->name, t.name) == 0) {
                    b.depth = k;
                    break;
                }
                /* an end tag does not close past a table cell or table */
                if (in_list(b.st[k]->name, cell_name) && strcmp(t.name, "table") != 0 && strcmp(t.name, "tr") != 0)
                    break;
            }
            continue;
        }
        /* start tag: implied end tags first */
        if (in_list(t.name, closes_p)) close_open(&b, p_name, p_scope);
        if (strcmp(t.name, "li") == 0) close_open(&b, li_name, li_stop);
        if (strcmp(t.name, "dd") == 0 || strcmp(t.name, "dt") == 0) close_open(&b, dd_name, dd_stop);
        if (strcmp(t.name, "td") == 0 || strcmp(t.name, "th") == 0) close_open(&b, cell_name, cell_stop);
        if (strcmp(t.name, "tr") == 0) {
            close_open(&b, cell_name, cell_stop);
            close_open(&b, tr_name, tr_stop);
        }
        if (in_list(t.name, sect_name)) {
            close_open(&b, cell_name, cell_stop);
            close_open(&b, tr_name, tr_stop);
            close_open(&b, sect_name, sect_stop);
        }
        if (in_list(t.name, heading) && in_list(top(&b)->name, heading)) b.depth--;
        if (strcmp(t.name, "option") == 0) close_open(&b, option, NULL);

        hnode *e = node_new(N_ELEM, t.name);
        e->attrs = t.attrs;
        e->alen = t.alen;
        node_append(top(&b), e);
        if (in_list(t.name, raw_text)) {
            /* skip the content up to the end tag */
            char end[40];
            end[0] = '<';
            end[1] = '/';
            size_t k = strlen(t.name);
            memcpy(end + 2, t.name, k + 1);
            if (!t.self_closing || strcmp(t.name, "script") == 0) {
                size_t e2 = find_ci(s, n, i, end);
                if (e2 >= n) i = n;
                else {
                    size_t gt = find_ci(s, n, e2, ">");
                    i = gt < n ? gt + 1 : n;
                }
            }
            continue;
        }
        if (in_list(t.name, void_tags) || t.self_closing) continue;
        if (b.depth >= MAX_TREE_DEPTH) continue; /* too deep: later content goes to the parent */
        push(&b, e);
    }
    free(b.st);
    return root;
}

/* ------------------------------------------------------------------------ */
/* Attributes and inline styles                                             */
/* ------------------------------------------------------------------------ */

static void decode_into(const char *s, size_t n, mdbuf *out)
{
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '&') {
            size_t k = md_decode_entity(s + i, n - i, out);
            if (k) {
                i += k - 1;
                continue;
            }
        }
        mdbuf_putc(out, s[i]);
    }
}

/* The value of attribute `name` (entities decoded) into out; 0 when absent. */
static int attr(const hnode *e, const char *name, mdbuf *out)
{
    out->len = 0;
    if (!e || e->kind != N_ELEM || !e->attrs) return 0;
    const char *s = e->attrs;
    size_t n = e->alen, i = 0, nl = strlen(name);
    while (i < n) {
        while (i < n && (is_space(s[i]) || s[i] == '/')) i++;
        size_t a = i;
        while (i < n && !is_space(s[i]) && s[i] != '=' && s[i] != '/') i++;
        size_t an = i - a;
        while (i < n && is_space(s[i])) i++;
        const char *v = NULL;
        size_t vn = 0;
        if (i < n && s[i] == '=') {
            i++;
            while (i < n && is_space(s[i])) i++;
            if (i < n && (s[i] == '"' || s[i] == '\'')) {
                char q = s[i++];
                v = s + i;
                while (i < n && s[i] != q) i++;
                vn = (size_t)(s + i - v);
                if (i < n) i++;
            } else {
                v = s + i;
                while (i < n && !is_space(s[i])) i++;
                vn = (size_t)(s + i - v);
            }
        }
        int same = an == nl;
        for (size_t k = 0; same && k < nl; k++)
            if (lower(s[a + k]) != name[k]) same = 0;
        if (same && an) {
            if (v) decode_into(v, vn, out);
            mdbuf_putc(out, 0);
            out->len--;
            return 1;
        }
        if (an == 0 && i < n) i++;
    }
    return 0;
}

/* Lower-case value of CSS property `prop` in a style attribute value, with
 * !important removed. Returns 0 when the property is absent. */
static int css_get(const char *style, const char *prop, char *out, size_t cap)
{
    size_t pl = strlen(prop);
    const char *p = style;
    while (*p) {
        while (*p == ';' || is_space(*p)) p++;
        const char *name = p;
        while (*p && *p != ':' && *p != ';') p++;
        const char *ne = p;
        while (ne > name && is_space(ne[-1])) ne--;
        if (*p != ':') continue;
        p++;
        while (is_space(*p)) p++;
        const char *v = p;
        char q = 0;
        while (*p && (q || *p != ';')) {
            if (q && *p == q) q = 0;
            else if (!q && (*p == '"' || *p == '\'')) q = *p;
            p++;
        }
        const char *ve = p;
        while (ve > v && is_space(ve[-1])) ve--;
        int same = (size_t)(ne - name) == pl;
        for (size_t k = 0; same && k < pl; k++)
            if (lower(name[k]) != prop[k]) same = 0;
        if (same) {
            size_t k = 0;
            for (const char *x = v; x < ve && k + 1 < cap; x++) out[k++] = lower(*x);
            out[k] = 0;
            char *imp = strstr(out, "!important");
            if (imp) {
                *imp = 0;
                while (imp > out && is_space(imp[-1])) *--imp = 0;
            }
            return 1;
        }
    }
    return 0;
}

static int has_class(const hnode *e, const char *cls)
{
    mdbuf v;
    mdbuf_init(&v);
    int found = 0;
    if (attr(e, "class", &v) && v.data) {
        size_t cl = strlen(cls);
        const char *p = v.data;
        while (*p && !found) {
            while (is_space(*p)) p++;
            const char *a = p;
            while (*p && !is_space(*p)) p++;
            if ((size_t)(p - a) == cl && memcmp(a, cls, cl) == 0) found = 1;
        }
    }
    mdbuf_free(&v);
    return found;
}

/* ------------------------------------------------------------------------ */
/* Word lists: <p class=MsoListParagraph style="mso-list:l0 level1 lfo1">   */
/* ------------------------------------------------------------------------ */

static int css_of(const hnode *e, const char *prop, char *out, size_t cap)
{
    mdbuf v;
    mdbuf_init(&v);
    int r = attr(e, "style", &v) && v.data && css_get(v.data, prop, out, cap);
    mdbuf_free(&v);
    return r;
}

static void plain_text(const hnode *n, mdbuf *out)
{
    for (const hnode *c = n->first; c; c = c->next) {
        if (c->kind == N_TEXT) decode_into(c->text, c->tlen, out);
        else plain_text(c, out);
    }
}

/* The numbering Word writes in front of a list paragraph. */
static const hnode *find_ignore(const hnode *n)
{
    for (const hnode *c = n->first; c; c = c->next) {
        if (c->kind != N_ELEM) continue;
        char v[64];
        if (css_of(c, "mso-list", v, sizeof v) && strcmp(v, "ignore") == 0) return c;
        const hnode *d = find_ignore(c);
        if (d) return d;
    }
    return NULL;
}

static int word_list_level(const hnode *e, int *ordered)
{
    if (!is_name(e, "p") && !is_name(e, "h1") && !is_name(e, "h2") && !is_name(e, "h3")) return 0;
    char v[128];
    if (!css_of(e, "mso-list", v, sizeof v)) return 0;
    const char *lv = strstr(v, "level");
    if (!lv) return 0;
    int level = atoi(lv + 5);
    if (level < 1) level = 1;
    if (level > 9) level = 9;
    *ordered = 0;
    const hnode *ig = find_ignore(e);
    if (ig) {
        mdbuf t;
        mdbuf_init(&t);
        plain_text(ig, &t);
        size_t i = 0;
        while (i < t.len && (is_space(t.data[i]) || ((unsigned char)t.data[i] == 0xC2 && i + 1 < t.len))) {
            i += (unsigned char)t.data[i] == 0xC2 ? 2 : 1;
        }
        size_t a = i;
        while (i < t.len && ((t.data[i] >= '0' && t.data[i] <= '9') || is_alpha(t.data[i]))) i++;
        if (i > a && i < t.len && (t.data[i] == '.' || t.data[i] == ')')) *ordered = 1;
        mdbuf_free(&t);
    }
    return level;
}

static int blank_text(const hnode *n)
{
    if (n->kind != N_TEXT) return 0;
    for (size_t i = 0; i < n->tlen; i++) {
        unsigned char c = (unsigned char)n->text[i];
        if (!is_space((char)c)) return 0;
    }
    return 1;
}

static void group_word_lists(hnode *parent)
{
    hnode *c = parent->first;
    while (c) {
        int ordered, level = word_list_level(c, &ordered);
        if (!level) {
            if (c->kind == N_ELEM) group_word_lists(c);
            c = c->next;
            continue;
        }
        struct {
            int level;
            hnode *list;
        } st[10];
        int sp = 0;
        hnode *root = node_new(N_ELEM, ordered ? "ol" : "ul");
        node_insert_before(c, root);
        st[sp].level = level;
        st[sp].list = root;
        sp++;
        while (c) {
            if (blank_text(c)) {
                hnode *next = c->next;
                node_unlink(c);
                node_free(c);
                c = next;
                continue;
            }
            level = word_list_level(c, &ordered);
            if (!level) break;
            while (sp > 1 && st[sp - 1].level > level) sp--;
            if (sp == 1 && st[0].level > level) st[0].level = level;
            if (st[sp - 1].level < level && sp < 10) {
                hnode *owner = st[sp - 1].list->last;
                if (!owner) {
                    owner = node_new(N_ELEM, "li");
                    node_append(st[sp - 1].list, owner);
                }
                hnode *sub = node_new(N_ELEM, ordered ? "ol" : "ul");
                node_append(owner, sub);
                st[sp].level = level;
                st[sp].list = sub;
                sp++;
            }
            hnode *li = node_new(N_ELEM, "li");
            node_append(st[sp - 1].list, li);
            hnode *next = c->next;
            node_unlink(c);
            node_append(li, c);
            c = next;
        }
    }
}

/* ------------------------------------------------------------------------ */
/* Inline text                                                              */
/* ------------------------------------------------------------------------ */

enum { IT_TEXT, IT_BREAK, IT_RAW };

typedef struct item {
    int kind;
    size_t off, len; /* into para.text */
    unsigned flags;
    const char *url;
    int link; /* link instance, 0 = none */
} item;

typedef struct para {
    mdbuf text;
    item *v;
    size_t n, cap;
    int space; /* at a line start or after a space: more blanks are dropped */
} para;

typedef struct style {
    unsigned flags;
    const char *url;
    int link;
    int heading;
} style;

typedef struct conv {
    char **pool; /* link targets, freed at the end */
    size_t n, cap;
    int links;
} conv;

enum { K_NONE, K_PARA, K_LIST, K_OTHER };

typedef struct ctx {
    conv *cv;
    mdbuf out;
    int last_kind;
    char last_marker;
    int in_li, flatten, cell;
    para p;
} ctx;

static void para_init(para *p)
{
    memset(p, 0, sizeof *p);
    mdbuf_init(&p->text);
    p->space = 1;
}

static void para_reset(para *p)
{
    p->text.len = 0;
    p->n = 0;
    p->space = 1;
}

static void para_free(para *p)
{
    mdbuf_free(&p->text);
    free(p->v);
}

static item *para_push(para *p, int kind, unsigned flags, const char *url, int link)
{
    if (p->n == p->cap) {
        p->cap = p->cap ? p->cap * 2 : 16;
        p->v = (item *)md_xrealloc(p->v, p->cap * sizeof *p->v);
    }
    item *it = &p->v[p->n++];
    it->kind = kind;
    it->off = p->text.len;
    it->len = 0;
    it->flags = flags;
    it->url = url;
    it->link = link;
    return it;
}

static void ctx_init(ctx *c, conv *cv, int flatten, int cell)
{
    memset(c, 0, sizeof *c);
    c->cv = cv;
    mdbuf_init(&c->out);
    para_init(&c->p);
    c->flatten = flatten;
    c->cell = cell;
}

static void ctx_free(ctx *c)
{
    mdbuf_free(&c->out);
    para_free(&c->p);
}

static unsigned eff_flags(const style *st)
{
    unsigned f = st->flags & (MD_RUN_BOLD | MD_RUN_ITALIC | MD_RUN_STRIKE | MD_RUN_CODE);
    if (st->heading) f &= ~(unsigned)MD_RUN_BOLD;
    if (st->link) f |= MD_RUN_LINK;
    return f;
}

static void put_text(para *p, const style *st, const char *s, size_t n)
{
    unsigned f = eff_flags(st);
    item *last = p->n ? &p->v[p->n - 1] : NULL;
    if (!(last && last->kind == IT_TEXT && last->flags == f && last->link == st->link &&
          last->off + last->len == p->text.len))
        last = para_push(p, IT_TEXT, f, st->link ? st->url : NULL, st->link);
    mdbuf_put(&p->text, s, n);
    last->len += n;
}

/* Adds decoded text, collapsing white space like a browser. */
static void add_chars(ctx *c, const style *st, const char *s, size_t n)
{
    para *p = &c->p;
    size_t i = 0;
    while (i < n) {
        unsigned char ch = (unsigned char)s[i];
        size_t step = 1;
        int ws = is_space((char)ch);
        if (ch == 0xC2 && i + 1 < n && (unsigned char)s[i + 1] == 0xA0) {
            ws = 1; /* no-break space: Word fills with it */
            step = 2;
        }
        if (ws) {
            if (!p->space) put_text(p, st, " ", 1);
            p->space = 1;
        } else {
            size_t j = i;
            while (j < n && !is_space(s[j]) && !((unsigned char)s[j] == 0xC2 && j + 1 < n && (unsigned char)s[j + 1] == 0xA0))
                j++;
            put_text(p, st, s + i, j - i);
            p->space = 0;
            step = j - i;
        }
        i += step;
    }
}

static void add_text(ctx *c, const style *st, const char *raw, size_t n)
{
    mdbuf d;
    mdbuf_init(&d);
    decode_into(raw, n, &d);
    if (d.len) add_chars(c, st, d.data, d.len);
    mdbuf_free(&d);
}

static int para_has_content(const para *p)
{
    for (size_t i = 0; i < p->n; i++)
        if (p->v[i].kind == IT_RAW || (p->v[i].kind == IT_TEXT && p->v[i].len)) return 1;
    return 0;
}

static void add_raw(ctx *c, const style *st, const char *s, size_t n)
{
    para *p = &c->p;
    item *it = para_push(p, IT_RAW, eff_flags(st), st->link ? st->url : NULL, st->link);
    for (size_t i = 0; i < n; i++) {
        if (c->cell && s[i] == '|' && (i == 0 || s[i - 1] != '\\')) mdbuf_putc(&p->text, '\\');
        mdbuf_putc(&p->text, s[i]);
    }
    it->len = p->text.len - it->off;
    p->space = n && s[n - 1] == ' ';
}

/* ---- writing a paragraph ---- */

typedef struct ritem {
    int kind;
    const char *p;
    size_t len;
    unsigned flags;
    const char *url;
    int link;
} ritem;

static void render_seq(const ritem *v, size_t n, int cell, mdbuf *out)
{
    int line_start = 1;
    size_t i = 0;
    md_run *runs = (md_run *)md_xmalloc((n + 1) * sizeof *runs);
    while (i < n) {
        if (v[i].kind == IT_BREAK) {
            mdbuf_puts(out, "\\\n");
            line_start = 1;
            i++;
            continue;
        }
        if (v[i].kind == IT_RAW) {
            mdbuf_put(out, v[i].p, v[i].len);
            line_start = 0;
            i++;
            continue;
        }
        size_t j = i, k = 0;
        /* Text that does not start a line follows a picture or a link
         * written here: a plain "!" in front keeps md_write_inline() from
         * treating it as a line start, and is cut off again. */
        if (!line_start) {
            runs[k].text = "!";
            runs[k].len = 1;
            runs[k].flags = 0;
            runs[k].url = NULL;
            k++;
        }
        while (j < n && v[j].kind == IT_TEXT) {
            runs[k].text = v[j].p;
            runs[k].len = v[j].len;
            runs[k].flags = v[j].flags;
            runs[k].url = v[j].url;
            k++;
            j++;
        }
        mdbuf tmp;
        mdbuf_init(&tmp);
        md_write_inline(runs, k, cell, NULL, 1, &tmp);
        size_t skip = line_start ? 0 : 1;
        if (tmp.len > skip) {
            mdbuf_put(out, tmp.data + skip, tmp.len - skip);
            line_start = 0;
        }
        mdbuf_free(&tmp);
        i = j;
    }
    free(runs);
}

static int url_needs_brackets(const char *u)
{
    int depth = 0;
    if (!*u) return 1;
    for (const char *p = u; *p; p++) {
        if ((unsigned char)*p <= ' ' || *p == '<' || *p == '>') return 1;
        if (*p == '(') depth++;
        if (*p == ')' && --depth < 0) return 1;
    }
    return depth != 0;
}

static void write_url(mdbuf *o, const char *u)
{
    if (!url_needs_brackets(u)) {
        mdbuf_puts(o, u);
        return;
    }
    mdbuf_putc(o, '<');
    for (const char *p = u; *p; p++) {
        if (*p == '<' || *p == '>') mdbuf_putc(o, '\\');
        mdbuf_putc(o, *p);
    }
    mdbuf_putc(o, '>');
}

static int all_blank(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (s[i] != ' ') return 0;
    return 1;
}

/* Markdown for the collected inline content, without surrounding blanks. */
static char *render_inline(para *p, int cell)
{
    size_t n = p->n;
    ritem *r = (ritem *)md_xmalloc((n + 1) * sizeof *r);
    size_t m = 0;
    for (size_t i = 0; i < n; i++) {
        const item *it = &p->v[i];
        if (it->kind != IT_BREAK && it->len == 0) continue;
        r[m].kind = it->kind;
        r[m].p = p->text.data + it->off;
        r[m].len = it->len;
        r[m].flags = it->flags;
        r[m].url = it->url;
        r[m].link = it->link;
        /* code or a link made of blanks only is plain text */
        if (it->kind == IT_TEXT && all_blank(r[m].p, r[m].len)) r[m].flags &= ~(unsigned)MD_RUN_CODE;
        m++;
    }
    /* trim breaks and blanks at both ends */
    for (;;) {
        while (m && r[m - 1].kind == IT_BREAK) m--;
        if (m && r[m - 1].kind == IT_TEXT) {
            while (r[m - 1].len && r[m - 1].p[r[m - 1].len - 1] == ' ') r[m - 1].len--;
            if (!r[m - 1].len) {
                m--;
                continue;
            }
        }
        break;
    }
    size_t a = 0;
    for (;;) {
        while (a < m && r[a].kind == IT_BREAK) a++;
        if (a < m && r[a].kind == IT_TEXT) {
            while (r[a].len && r[a].p[0] == ' ') {
                r[a].p++;
                r[a].len--;
            }
            if (!r[a].len) {
                a++;
                continue;
            }
        }
        break;
    }
    /* links: plain ones go to md_write_inline(), links around pictures are
     * written here */
    ritem *f = (ritem *)md_xmalloc((m + 1) * sizeof *f);
    char **own = (char **)md_xmalloc((m + 1) * sizeof *own);
    size_t nf = 0, nown = 0;
    for (size_t i = a; i < m;) {
        if (!r[i].link) {
            f[nf++] = r[i++];
            continue;
        }
        size_t j = i;
        int has_raw = 0, has_text = 0;
        while (j < m && r[j].link == r[i].link) {
            if (r[j].kind == IT_RAW) has_raw = 1;
            if (r[j].kind == IT_TEXT && !all_blank(r[j].p, r[j].len)) has_text = 1;
            j++;
        }
        if (!has_raw && !has_text) {
            for (; i < j; i++) {
                f[nf] = r[i];
                f[nf].flags &= ~(unsigned)MD_RUN_LINK;
                f[nf].url = NULL;
                f[nf].link = 0;
                nf++;
            }
            continue;
        }
        if (!has_raw) {
            for (; i < j; i++) f[nf++] = r[i];
            continue;
        }
        ritem *g = (ritem *)md_xmalloc((j - i + 1) * sizeof *g);
        for (size_t k = i; k < j; k++) {
            g[k - i] = r[k];
            g[k - i].flags &= ~(unsigned)MD_RUN_LINK;
        }
        mdbuf o;
        mdbuf_init(&o);
        mdbuf_putc(&o, '[');
        render_seq(g, j - i, cell, &o);
        mdbuf_puts(&o, "](");
        write_url(&o, r[i].url ? r[i].url : "");
        mdbuf_putc(&o, ')');
        free(g);
        f[nf].kind = IT_RAW;
        f[nf].len = o.len;
        own[nown] = mdbuf_detach(&o);
        f[nf].p = own[nown++];
        f[nf].flags = 0;
        f[nf].url = NULL;
        f[nf].link = 0;
        nf++;
        i = j;
    }
    mdbuf out;
    mdbuf_init(&out);
    render_seq(f, nf, cell, &out);
    for (size_t k = 0; k < nown; k++) free(own[k]);
    free(own);
    free(f);
    free(r);
    while (out.len && (out.data[out.len - 1] == ' ' || out.data[out.len - 1] == '\n')) out.len--;
    if (out.data) out.data[out.len] = 0;
    return mdbuf_detach(&out);
}

/* ------------------------------------------------------------------------ */
/* Blocks                                                                   */
/* ------------------------------------------------------------------------ */

static void emit(ctx *c, const char *text, int kind, char marker)
{
    if (!text || !*text) return;
    if (c->out.len) mdbuf_puts(&c->out, (c->in_li && kind == K_LIST && c->last_kind == K_PARA) ? "\n" : "\n\n");
    mdbuf_puts(&c->out, text);
    c->last_kind = kind;
    c->last_marker = marker;
}

static void flush(ctx *c)
{
    if (c->flatten) return;
    if (para_has_content(&c->p)) {
        char *md = render_inline(&c->p, c->cell);
        emit(c, md, K_PARA, 0);
        free(md);
    }
    para_reset(&c->p);
}

/* Writes text with `first` in front of its first line and `rest` in front
 * of the others; empty lines get the prefix without trailing blanks. */
static void put_prefixed(mdbuf *o, const char *text, const char *first, const char *rest)
{
    const char *p = text;
    for (int line = 0;; line++) {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        const char *pre = line ? rest : first;
        if (line) mdbuf_putc(o, '\n');
        if (n) {
            mdbuf_puts(o, pre);
            mdbuf_put(o, p, n);
        } else {
            size_t k = strlen(pre);
            while (k && pre[k - 1] == ' ') k--;
            mdbuf_put(o, pre, k);
        }
        if (!e) break;
        p = e + 1;
    }
}

static void walk(const hnode *n, style st, ctx *c);

static void walk_children(const hnode *n, style st, ctx *c)
{
    for (const hnode *k = n->first; k; k = k->next) walk(k, st, c);
}

static const char *pool_add(conv *cv, char *s)
{
    if (cv->n == cv->cap) {
        cv->cap = cv->cap ? cv->cap * 2 : 16;
        cv->pool = (char **)md_xrealloc(cv->pool, cv->cap * sizeof *cv->pool);
    }
    cv->pool[cv->n++] = s;
    return s;
}

/* Elements dropped together with their content. */
static const char *const dropped[] = {"head", "script", "style", "title", "textarea", "xmp", "noscript", "iframe",
                                      "noembed", "noframes", "template", "svg", "math", "select", "object",
                                      "canvas", "audio", "video", "xml", "datalist", "map", "frameset", NULL};
static const char *const blocks[] = {"p", "div", "center", "section", "article", "header", "footer", "nav", "main",
                                     "aside", "figure", "figcaption", "address", "dl", "dd", "dt", "details",
                                     "summary", "body", "html", "fieldset", "legend", "form", "hgroup", "caption",
                                     "tr", "td", "th", "thead", "tbody", "tfoot", "li", "dialog", "search", "#root",
                                     NULL};

static int office_tag(const char *name)
{
    return (name[0] == 'o' || name[0] == 'v' || name[0] == 'w' || name[0] == 'x' || name[0] == 'm') &&
           name[1] == ':';
}

static char *render_list_text(const hnode *n, style st, ctx *c, char bullet, char delim);

static void render_heading(const hnode *n, style st, ctx *c, int level)
{
    ctx h;
    ctx_init(&h, c->cv, 1, c->cell);
    st.heading = 1;
    walk_children(n, st, &h);
    char *md = render_inline(&h.p, 0);
    if (*md) {
        mdbuf o;
        mdbuf_init(&o);
        for (int k = 0; k < level; k++) mdbuf_putc(&o, '#');
        mdbuf_putc(&o, ' ');
        mdbuf_puts(&o, md);
        flush(c);
        emit(c, o.data, K_OTHER, 0);
        mdbuf_free(&o);
    }
    free(md);
    ctx_free(&h);
}

static void collect_pre(const hnode *n, mdbuf *o)
{
    for (const hnode *k = n->first; k; k = k->next) {
        if (k->kind == N_TEXT) {
            decode_into(k->text, k->tlen, o);
        } else if (is_name(k, "br")) {
            mdbuf_putc(o, '\n');
        } else if (!in_list(k->name, dropped) && !office_tag(k->name)) {
            char v[32];
            if (css_of(k, "display", v, sizeof v) && strcmp(v, "none") == 0) continue;
            collect_pre(k, o);
            /* block children (one div per line, as some highlighters write) */
            if ((is_name(k, "div") || is_name(k, "p")) && o->len && o->data[o->len - 1] != '\n') mdbuf_putc(o, '\n');
        }
    }
}

/* "language-xyz", "lang-xyz" or GitHub's "highlight-source-xyz" */
static int lang_from(const hnode *e, char *out, size_t cap)
{
    mdbuf v;
    mdbuf_init(&v);
    int found = 0;
    if (attr(e, "lang", &v) && v.len && is_name(e, "pre")) {
        found = 1;
    } else if (attr(e, "class", &v) && v.data) {
        static const char *const pre[] = {"language-", "lang-", "highlight-source-", NULL};
        const char *p = v.data;
        while (*p && !found) {
            while (is_space(*p)) p++;
            const char *a = p;
            while (*p && !is_space(*p)) p++;
            for (int k = 0; pre[k] && !found; k++) {
                size_t pl = strlen(pre[k]);
                if ((size_t)(p - a) > pl && memcmp(a, pre[k], pl) == 0) {
                    memmove(v.data, a + pl, (size_t)(p - a) - pl);
                    v.len = (size_t)(p - a) - pl;
                    found = 1;
                }
            }
        }
    }
    if (found) {
        size_t k = 0;
        for (size_t i = 0; i < v.len && k + 1 < cap; i++) {
            char ch = v.data[i];
            if (is_alpha(ch) || (ch >= '0' && ch <= '9') || ch == '_' || ch == '+' || ch == '#' || ch == '.' ||
                ch == '-')
                out[k++] = lower(ch);
        }
        out[k] = 0;
        found = k > 0;
    }
    mdbuf_free(&v);
    return found;
}

static void render_pre(const hnode *n, ctx *c)
{
    mdbuf raw, code;
    mdbuf_init(&raw);
    mdbuf_init(&code);
    collect_pre(n, &raw);
    for (size_t i = 0; i < raw.len; i++) {
        unsigned char ch = (unsigned char)raw.data[i];
        if (ch == '\r') {
            mdbuf_putc(&code, '\n');
            if (i + 1 < raw.len && raw.data[i + 1] == '\n') i++;
        } else if (ch == 0xC2 && i + 1 < raw.len && (unsigned char)raw.data[i + 1] == 0xA0) {
            mdbuf_putc(&code, ' ');
            i++;
        } else {
            mdbuf_putc(&code, (char)ch);
        }
    }
    size_t a = 0, b = code.len;
    if (b && code.data[0] == '\n') a = 1; /* the newline right after <pre> */
    while (b > a && (code.data[b - 1] == '\n' || code.data[b - 1] == ' ' || code.data[b - 1] == '\t')) {
        /* keep trailing blanks of the last line only when they are not
         * followed by anything */
        if (code.data[b - 1] != '\n') {
            size_t k = b;
            while (k > a && code.data[k - 1] != '\n') k--;
            if (k < b && !all_blank(code.data + k, b - k)) break;
        }
        b--;
    }
    int has_text = 0;
    for (size_t i = a; i < b; i++)
        if (!is_space(code.data[i])) has_text = 1;
    if (has_text) {
        char lang[32] = "";
        if (!lang_from(n, lang, sizeof lang)) {
            const hnode *k = n->first;
            while (k && blank_text(k)) k = k->next;
            if (!(k && is_name(k, "code") && lang_from(k, lang, sizeof lang))) {
                for (const hnode *u = n->parent; u && !lang[0]; u = u->parent)
                    if (is_name(u, "div")) lang_from(u, lang, sizeof lang);
            }
        }
        size_t longest = 0, run = 0;
        for (size_t i = a; i < b; i++) {
            run = code.data[i] == '`' ? run + 1 : 0;
            if (run > longest) longest = run;
        }
        size_t fl = longest >= 3 ? longest + 1 : 3;
        mdbuf o;
        mdbuf_init(&o);
        for (size_t k = 0; k < fl; k++) mdbuf_putc(&o, '`');
        mdbuf_puts(&o, lang);
        mdbuf_putc(&o, '\n');
        mdbuf_put(&o, code.data + a, b - a);
        mdbuf_putc(&o, '\n');
        for (size_t k = 0; k < fl; k++) mdbuf_putc(&o, '`');
        flush(c);
        emit(c, o.data, K_OTHER, 0);
        mdbuf_free(&o);
    }
    mdbuf_free(&raw);
    mdbuf_free(&code);
}

static void render_blockquote(const hnode *n, style st, ctx *c)
{
    ctx q;
    ctx_init(&q, c->cv, 0, 0);
    walk_children(n, st, &q);
    flush(&q);
    if (q.out.len) {
        mdbuf o;
        mdbuf_init(&o);
        put_prefixed(&o, q.out.data, "> ", "> ");
        flush(c);
        emit(c, o.data, K_OTHER, 0);
        mdbuf_free(&o);
    }
    ctx_free(&q);
}

static char *render_item(const hnode *li, style st, ctx *c)
{
    ctx s;
    ctx_init(&s, c->cv, 0, 0);
    s.in_li = 1;
    if (li->kind == N_TEXT) walk(li, st, &s);
    else walk_children(li, st, &s);
    flush(&s);
    char *r = s.out.data ? md_xstrndup(s.out.data, s.out.len) : md_xstrndup("", 0);
    ctx_free(&s);
    return r;
}

static int is_list(const hnode *n)
{
    return is_name(n, "ul") || is_name(n, "ol") || is_name(n, "menu") || is_name(n, "dir");
}

/* The list as Markdown, NULL when it has no items. */
static char *render_list_text(const hnode *n, style st, ctx *c, char bullet, char delim)
{
    int ordered = is_name(n, "ol");
    long start = 1;
    mdbuf v;
    mdbuf_init(&v);
    if (ordered && attr(n, "start", &v) && v.data) {
        start = strtol(v.data, NULL, 10);
        if (start < 0 || start > 999999999) start = 1;
    }
    mdbuf_free(&v);

    char **items = NULL;
    size_t ni = 0, cap = 0;
    for (const hnode *k = n->first; k; k = k->next) {
        if (blank_text(k)) continue;
        char *text;
        if (is_list(k)) {
            /* a list right inside a list (Google Docs): it belongs to the item before */
            text = render_list_text(k, st, c, '-', '.');
            if (!text) continue;
            if (ni) {
                mdbuf j;
                mdbuf_init(&j);
                mdbuf_puts(&j, items[ni - 1]);
                if (j.len) mdbuf_putc(&j, '\n');
                mdbuf_puts(&j, text);
                free(items[ni - 1]);
                free(text);
                items[ni - 1] = mdbuf_detach(&j);
                continue;
            }
        } else {
            text = render_item(k, st, c);
        }
        if (ni == cap) {
            cap = cap ? cap * 2 : 8;
            items = (char **)md_xrealloc(items, cap * sizeof *items);
        }
        items[ni++] = text;
    }
    if (!ni) {
        free(items);
        return NULL;
    }
    int loose = 0;
    for (size_t i = 0; i < ni; i++)
        if (strstr(items[i], "\n\n")) loose = 1;
    mdbuf o;
    mdbuf_init(&o);
    for (size_t i = 0; i < ni; i++) {
        char marker[24], indent[24];
        if (ordered) {
            mdbuf m;
            mdbuf_init(&m);
            mdbuf_printf(&m, "%ld%c ", start + (long)i, delim);
            memcpy(marker, m.data, m.len + 1);
            mdbuf_free(&m);
        } else {
            marker[0] = bullet;
            marker[1] = ' ';
            marker[2] = 0;
        }
        size_t w = strlen(marker);
        memset(indent, ' ', w);
        indent[w] = 0;
        if (i) mdbuf_puts(&o, loose ? "\n\n" : "\n");
        put_prefixed(&o, items[i], marker, indent);
        free(items[i]);
    }
    free(items);
    return mdbuf_detach(&o);
}

static void render_list(const hnode *n, style st, ctx *c)
{
    int ordered = is_name(n, "ol");
    char marker = ordered ? '.' : '-';
    flush(c);
    /* two lists in a row would merge: the second one uses another marker */
    if (c->last_kind == K_LIST && c->last_marker == marker) marker = ordered ? ')' : '*';
    char *text = render_list_text(n, st, c, ordered ? '-' : marker, ordered ? marker : '.');
    if (text) emit(c, text, K_LIST, marker);
    free(text);
}

/* ---- tables ---- */

typedef struct hrow {
    const hnode **cell;
    size_t n, cap;
} hrow;

static void collect_rows(const hnode *n, hrow **rows, size_t *nr, size_t *cap, const hnode **caption)
{
    for (const hnode *k = n->first; k; k = k->next) {
        if (k->kind != N_ELEM) continue;
        if (is_name(k, "tr")) {
            if (*nr == *cap) {
                *cap = *cap ? *cap * 2 : 8;
                *rows = (hrow *)md_xrealloc(*rows, *cap * sizeof **rows);
            }
            hrow *r = &(*rows)[(*nr)++];
            memset(r, 0, sizeof *r);
            for (const hnode *d = k->first; d; d = d->next) {
                if (!is_name(d, "td") && !is_name(d, "th")) continue;
                if (r->n == r->cap) {
                    r->cap = r->cap ? r->cap * 2 : 8;
                    r->cell = (const hnode **)md_xrealloc((void *)r->cell, r->cap * sizeof *r->cell);
                }
                r->cell[r->n++] = d;
            }
        } else if (is_name(k, "thead") || is_name(k, "tbody") || is_name(k, "tfoot")) {
            collect_rows(k, rows, nr, cap, caption);
        } else if (is_name(k, "caption")) {
            *caption = k;
        }
    }
}

static int span_of(const hnode *cell)
{
    mdbuf v;
    mdbuf_init(&v);
    int s = 1;
    if (attr(cell, "colspan", &v) && v.data) s = atoi(v.data);
    mdbuf_free(&v);
    return s < 1 ? 1 : s > 64 ? 64 : s;
}

static md_align cell_align(const hnode *cell)
{
    mdbuf v;
    mdbuf_init(&v);
    char css[32] = "";
    const char *a = NULL;
    if (attr(cell, "align", &v) && v.data) a = v.data;
    else if (css_of(cell, "text-align", css, sizeof css)) a = css;
    md_align r = MD_ALIGN_NONE;
    if (a) {
        char low[16];
        size_t k = 0;
        for (; a[k] && k + 1 < sizeof low; k++) low[k] = lower(a[k]);
        low[k] = 0;
        if (strcmp(low, "center") == 0 || strcmp(low, "middle") == 0) r = MD_ALIGN_CENTER;
        else if (strcmp(low, "right") == 0 || strcmp(low, "end") == 0) r = MD_ALIGN_RIGHT;
        else if (strcmp(low, "left") == 0) r = MD_ALIGN_LEFT;
    }
    mdbuf_free(&v);
    return r;
}

static char *cell_text(const hnode *cell, style st, ctx *c)
{
    ctx s;
    ctx_init(&s, c->cv, 1, 1);
    walk_children(cell, st, &s);
    char *md = render_inline(&s.p, 1);
    ctx_free(&s);
    return md;
}

static void render_table(const hnode *n, style st, ctx *c)
{
    hrow *rows = NULL;
    size_t nr = 0, cap = 0, cells = 0;
    const hnode *caption = NULL;
    collect_rows(n, &rows, &nr, &cap, &caption);
    for (size_t r = 0; r < nr; r++) cells += rows[r].n;
    if (cells <= 1) {
        /* a layout table: its content is ordinary text */
        if (caption) walk(caption, st, c);
        for (size_t r = 0; r < nr; r++)
            for (size_t k = 0; k < rows[r].n; k++) walk(rows[r].cell[k], st, c);
    } else {
        flush(c);
        if (caption) {
            ctx s;
            ctx_init(&s, c->cv, 1, 0);
            walk_children(caption, st, &s);
            char *md = render_inline(&s.p, 0);
            emit(c, md, K_PARA, 0);
            free(md);
            ctx_free(&s);
        }
        size_t ncols = 0;
        char ***text = (char ***)md_xcalloc(nr, sizeof *text);
        size_t *width = (size_t *)md_xcalloc(nr, sizeof *width);
        for (size_t r = 0; r < nr; r++) {
            size_t w = 0;
            for (size_t k = 0; k < rows[r].n; k++) w += (size_t)span_of(rows[r].cell[k]);
            text[r] = (char **)md_xcalloc(w + 1, sizeof **text);
            for (size_t k = 0; k < rows[r].n; k++) {
                text[r][width[r]++] = cell_text(rows[r].cell[k], st, c);
                for (int s = span_of(rows[r].cell[k]); s > 1; s--) text[r][width[r]++] = md_xstrndup("", 0);
            }
            if (width[r] > ncols) ncols = width[r];
        }
        if (ncols > 64) ncols = 64;
        md_align *al = (md_align *)md_xcalloc(ncols + 1, sizeof *al);
        if (nr) {
            size_t col = 0;
            for (size_t k = 0; k < rows[0].n && col < ncols; k++) {
                md_align a = cell_align(rows[0].cell[k]);
                for (int s = span_of(rows[0].cell[k]); s > 0 && col < ncols; s--) al[col++] = a;
            }
        }
        mdbuf o;
        mdbuf_init(&o);
        for (size_t r = 0; r < nr; r++) {
            if (r) mdbuf_putc(&o, '\n');
            for (size_t k = 0; k < ncols; k++) {
                mdbuf_puts(&o, "| ");
                if (k < width[r]) mdbuf_puts(&o, text[r][k]);
                mdbuf_putc(&o, ' ');
            }
            mdbuf_putc(&o, '|');
            if (r == 0) {
                static const char *d[] = {"---", ":---", ":---:", "---:"};
                mdbuf_putc(&o, '\n');
                for (size_t k = 0; k < ncols; k++) {
                    mdbuf_puts(&o, "| ");
                    mdbuf_puts(&o, d[al[k]]);
                    mdbuf_putc(&o, ' ');
                }
                mdbuf_putc(&o, '|');
            }
        }
        if (ncols) emit(c, o.data, K_OTHER, 0);
        mdbuf_free(&o);
        for (size_t r = 0; r < nr; r++) {
            for (size_t k = 0; k < width[r]; k++) free(text[r][k]);
            free(text[r]);
        }
        free(text);
        free(width);
        free(al);
    }
    for (size_t r = 0; r < nr; r++) free((void *)rows[r].cell);
    free(rows);
}

/* ---- inline pieces ---- */

static void add_image(const hnode *n, const style *st, ctx *c)
{
    mdbuf src, alt, title;
    mdbuf_init(&src);
    mdbuf_init(&alt);
    mdbuf_init(&title);
    attr(n, "src", &src);
    attr(n, "alt", &alt);
    attr(n, "title", &title);
    size_t a = 0;
    while (a < src.len && is_space(src.data[a])) a++;
    int data = src.len - a >= 5 && find_ci(src.data + a, 5, 0, "data:") == 0;
    if (src.len == a || data) {
        /* no picture that a Markdown file could point at: keep its text */
        if (alt.len) add_text(c, st, alt.data, alt.len);
    } else {
        mdbuf o;
        mdbuf_init(&o);
        mdbuf_puts(&o, "![");
        int sp = 0;
        for (size_t i = 0; i < alt.len; i++) {
            char ch = alt.data[i];
            if (is_space(ch)) {
                if (!sp && o.len > 2) mdbuf_putc(&o, ' ');
                sp = 1;
                continue;
            }
            sp = 0;
            if (ch == '\\' || ch == '[' || ch == ']' || ch == '*' || ch == '_' || ch == '`') mdbuf_putc(&o, '\\');
            mdbuf_putc(&o, ch);
        }
        while (o.len > 2 && o.data[o.len - 1] == ' ') o.len--;
        mdbuf_puts(&o, "](");
        char *u = md_xstrndup(src.data + a, src.len - a);
        size_t ul = strlen(u);
        while (ul && is_space(u[ul - 1])) u[--ul] = 0;
        write_url(&o, u);
        free(u);
        if (title.len) {
            mdbuf_puts(&o, " \"");
            for (size_t i = 0; i < title.len; i++) {
                if (title.data[i] == '"' || title.data[i] == '\\') mdbuf_putc(&o, '\\');
                mdbuf_putc(&o, is_space(title.data[i]) ? ' ' : title.data[i]);
            }
            mdbuf_putc(&o, '"');
        }
        mdbuf_putc(&o, ')');
        add_raw(c, st, o.data, o.len);
        mdbuf_free(&o);
    }
    mdbuf_free(&src);
    mdbuf_free(&alt);
    mdbuf_free(&title);
}

static void add_break(ctx *c, const style *st)
{
    para *p = &c->p;
    if (c->flatten || st->heading) {
        add_chars(c, st, " ", 1);
        return;
    }
    if (!para_has_content(p)) return;
    if (p->n && p->v[p->n - 1].kind == IT_BREAK) {
        /* two breaks in a row: a new paragraph */
        flush(c);
        return;
    }
    item *last = &p->v[p->n - 1];
    if (last->kind == IT_TEXT)
        while (last->len && p->text.data[last->off + last->len - 1] == ' ') last->len--;
    para_push(p, IT_BREAK, 0, NULL, 0);
    p->space = 1;
}

static void apply_css(const hnode *n, style *st)
{
    mdbuf v;
    mdbuf_init(&v);
    if (attr(n, "style", &v) && v.data && v.len) {
        char x[128];
        if (css_get(v.data, "font-weight", x, sizeof x)) {
            int num = atoi(x);
            if (strcmp(x, "bold") == 0 || strcmp(x, "bolder") == 0 || num >= 600) st->flags |= MD_RUN_BOLD;
            else if (strcmp(x, "normal") == 0 || strcmp(x, "lighter") == 0 || (num > 0 && num < 600))
                st->flags &= ~(unsigned)MD_RUN_BOLD;
        }
        if (css_get(v.data, "font-style", x, sizeof x)) {
            if (strncmp(x, "italic", 6) == 0 || strncmp(x, "oblique", 7) == 0) st->flags |= MD_RUN_ITALIC;
            else if (strcmp(x, "normal") == 0) st->flags &= ~(unsigned)MD_RUN_ITALIC;
        }
        if ((css_get(v.data, "text-decoration", x, sizeof x) && strstr(x, "line-through")) ||
            (css_get(v.data, "text-decoration-line", x, sizeof x) && strstr(x, "line-through")))
            st->flags |= MD_RUN_STRIKE;
        if (css_get(v.data, "font-family", x, sizeof x)) {
            static const char *const mono[] = {"monospace", "courier", "consolas", "menlo", "monaco",
                                               "lucida console", "source code", NULL};
            for (int k = 0; mono[k]; k++)
                if (strstr(x, mono[k])) st->flags |= MD_RUN_CODE;
        }
    }
    mdbuf_free(&v);
}

static int hidden(const hnode *n)
{
    char x[64];
    mdbuf v;
    mdbuf_init(&v);
    int h = 0;
    if (attr(n, "style", &v) && v.data) {
        if (css_get(v.data, "display", x, sizeof x) && strcmp(x, "none") == 0) h = 1;
        if (css_get(v.data, "mso-hide", x, sizeof x) && strcmp(x, "all") == 0) h = 1;
        if (css_get(v.data, "mso-list", x, sizeof x) && strcmp(x, "ignore") == 0) h = 1; /* Word's numbering */
    }
    if (!h && attr(n, "hidden", &v)) h = 1;
    mdbuf_free(&v);
    if (!h && (has_class(n, "mw-editsection") || has_class(n, "visually-hidden") || has_class(n, "sr-only"))) h = 1;
    return h;
}

static void walk(const hnode *n, style st, ctx *c)
{
    if (n->kind == N_TEXT) {
        add_text(c, &st, n->text, n->tlen);
        return;
    }
    const char *name = n->name;
    if (in_list(name, dropped) || office_tag(name) || hidden(n)) return;

    /* tag semantics, then the inline style on top */
    if (!strcmp(name, "b") || !strcmp(name, "strong")) st.flags |= MD_RUN_BOLD;
    else if (!strcmp(name, "i") || !strcmp(name, "em") || !strcmp(name, "cite") || !strcmp(name, "var") ||
             !strcmp(name, "dfn"))
        st.flags |= MD_RUN_ITALIC;
    else if (!strcmp(name, "s") || !strcmp(name, "strike") || !strcmp(name, "del"))
        st.flags |= MD_RUN_STRIKE;
    else if (!strcmp(name, "code") || !strcmp(name, "kbd") || !strcmp(name, "samp") || !strcmp(name, "tt"))
        st.flags |= MD_RUN_CODE;
    else if (!strcmp(name, "a")) {
        mdbuf href;
        mdbuf_init(&href);
        if (attr(n, "href", &href) && href.len) {
            size_t a = 0, b = href.len;
            while (a < b && is_space(href.data[a])) a++;
            while (b > a && is_space(href.data[b - 1])) b--;
            if (b > a) {
                mdbuf u;
                mdbuf_init(&u);
                for (size_t i = a; i < b; i++) {
                    if (c->cell && href.data[i] == '|') mdbuf_puts(&u, "%7C");
                    else if (href.data[i] == '\n' || href.data[i] == '\r' || href.data[i] == '\t') continue;
                    else mdbuf_putc(&u, href.data[i]);
                }
                st.url = pool_add(c->cv, mdbuf_detach(&u));
                st.link = ++c->cv->links;
            }
        }
        mdbuf_free(&href);
    }
    apply_css(n, &st);

    if (!strcmp(name, "br")) {
        add_break(c, &st);
        return;
    }
    if (!strcmp(name, "img")) {
        add_image(n, &st, c);
        return;
    }
    if (!strcmp(name, "input")) {
        mdbuf v;
        mdbuf_init(&v);
        if (attr(n, "type", &v) && v.data && find_ci(v.data, v.len, 0, "checkbox") == 0 && v.len == 8) {
            int checked = attr(n, "checked", &v);
            add_raw(c, &st, checked ? "[x] " : "[ ] ", 4);
        }
        mdbuf_free(&v);
        return;
    }
    if (c->flatten) {
        /* one line: blocks are separated by a blank */
        int block = in_list(name, blocks) || is_list(n) || !strcmp(name, "table") || !strcmp(name, "pre") ||
                    !strcmp(name, "blockquote") || !strcmp(name, "hr") || (name[0] == 'h' && name[1] >= '1' &&
                    name[1] <= '6' && !name[2]);
        if (!strcmp(name, "pre")) st.flags |= MD_RUN_CODE;
        if (block) add_chars(c, &st, " ", 1);
        walk_children(n, st, c);
        if (block) add_chars(c, &st, " ", 1);
        return;
    }
    if (name[0] == 'h' && name[1] >= '1' && name[1] <= '6' && !name[2]) {
        render_heading(n, st, c, name[1] - '0');
        return;
    }
    if (!strcmp(name, "hr")) {
        flush(c);
        emit(c, "---", K_OTHER, 0);
        return;
    }
    if (is_list(n)) {
        render_list(n, st, c);
        return;
    }
    if (!strcmp(name, "blockquote")) {
        render_blockquote(n, st, c);
        return;
    }
    if (!strcmp(name, "pre") || !strcmp(name, "listing") || !strcmp(name, "plaintext")) {
        render_pre(n, c);
        return;
    }
    if (!strcmp(name, "table")) {
        render_table(n, st, c);
        return;
    }
    if (in_list(name, blocks)) {
        flush(c);
        walk_children(n, st, c);
        flush(c);
        return;
    }
    walk_children(n, st, c); /* inline element */
}

/* ------------------------------------------------------------------------ */
/* Entry points                                                             */
/* ------------------------------------------------------------------------ */

char *md_from_html(const char *html, size_t len)
{
    if (!html) len = 0;
    hnode *root = build_tree(html ? html : "", len);
    group_word_lists(root);
    conv cv;
    memset(&cv, 0, sizeof cv);
    ctx c;
    ctx_init(&c, &cv, 0, 0);
    style st;
    memset(&st, 0, sizeof st);
    walk_children(root, st, &c);
    flush(&c);
    while (c.out.len && (c.out.data[c.out.len - 1] == '\n' || c.out.data[c.out.len - 1] == ' ')) c.out.len--;
    char *r = md_xstrndup(c.out.data ? c.out.data : "", c.out.len);
    ctx_free(&c);
    for (size_t i = 0; i < cv.n; i++) free(cv.pool[i]);
    free(cv.pool);
    node_free(root);
    return r;
}

/* The number after "Name:" in the CF_HTML header, or -1. */
static long header_num(const char *cf, size_t len, const char *name)
{
    size_t hdr = 0;
    while (hdr < len && cf[hdr] != '<') hdr++;
    size_t i = find_ci(cf, hdr, 0, name);
    if (i >= hdr) return -1;
    i += strlen(name);
    long v = 0;
    int digits = 0;
    while (i < hdr && cf[i] >= '0' && cf[i] <= '9' && digits < 12) {
        v = v * 10 + (cf[i] - '0');
        i++;
        digits++;
    }
    return digits ? v : -1;
}

const char *md_cf_html_fragment(const char *cf, size_t len, size_t *frag_len)
{
    size_t dummy;
    if (!frag_len) frag_len = &dummy;
    if (!cf || !len) {
        *frag_len = 0;
        return cf;
    }
    size_t s = find_ci(cf, len, 0, "<!--startfragment");
    if (s < len) {
        size_t a = find_ci(cf, len, s, "-->");
        if (a < len) {
            a += 3;
            size_t e = find_ci(cf, len, a, "<!--endfragment");
            if (e >= len) {
                long ef = header_num(cf, len, "endfragment:");
                e = ef >= (long)a && (size_t)ef <= len ? (size_t)ef : len;
            }
            *frag_len = e - a;
            return cf + a;
        }
    }
    long sf = header_num(cf, len, "startfragment:"), ef = header_num(cf, len, "endfragment:");
    if (sf >= 0 && ef >= sf && (size_t)ef <= len) {
        *frag_len = (size_t)(ef - sf);
        return cf + sf;
    }
    size_t body = find_ci(cf, len, 0, "<body");
    if (body < len) {
        size_t a = find_ci(cf, len, body, ">");
        if (a < len) {
            a++;
            size_t e = find_ci(cf, len, a, "</body");
            *frag_len = e - a;
            return cf + a;
        }
    }
    size_t a = 0;
    while (a < len && cf[a] != '<') a++;
    if (a == len) a = 0; /* no markup at all: everything */
    *frag_len = len - a;
    return cf + a;
}

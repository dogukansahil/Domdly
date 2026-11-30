/*
 * Domdly - a lightweight Markdown reader and editor
 * Copyright (C) 2026 Dogukan Sahil and Domdly contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Parser regression tests. Each case renders Markdown to HTML and compares
 * the result with the expected output. Portable C99, runs on every OS.
 */
#include <stdio.h>
#include <string.h>

#include "core/markdown.h"
#include "core/mdbuf.h"
#include "core/render_html.h"
#include "core/render_rtf.h"
#include "core/md_write.h"
#include "core/md_html.h"
#include "core/md_edit.h"
#include "core/html2md.h"

#include <stdlib.h>

typedef struct test_case {
    const char *name;
    const char *md;
    const char *html;
} test_case;

static const test_case cases[] = {
    {"paragraph", "Hello world", "<p>Hello world</p>\n"},
    {"two paragraphs", "one\n\ntwo", "<p>one</p>\n<p>two</p>\n"},
    {"soft break", "a\nb", "<p>a\nb</p>\n"},
    {"hard break spaces", "a  \nb", "<p>a<br />\nb</p>\n"},
    {"hard break backslash", "a\\\nb", "<p>a<br />\nb</p>\n"},
    {"atx headings", "# One\n### Three ###", "<h1 id=\"one\">One</h1>\n<h3 id=\"three\">Three</h3>\n"},
    {"atx needs space", "#nope", "<p>#nope</p>\n"},
    {"setext", "Title\n=====\nSub\n---", "<h1 id=\"title\">Title</h1>\n<h2 id=\"sub\">Sub</h2>\n"},
    {"emphasis", "*a* _b_ **c** __d__", "<p><em>a</em> <em>b</em> <strong>c</strong> <strong>d</strong></p>\n"},
    {"nested emphasis", "***both***", "<p><em><strong>both</strong></em></p>\n"},
    {"intraword underscore", "snake_case_name", "<p>snake_case_name</p>\n"},
    {"intraword star", "a*b*c", "<p>a<em>b</em>c</p>\n"},
    {"unmatched", "*open", "<p>*open</p>\n"},
    {"strike", "~~gone~~", "<p><del>gone</del></p>\n"},
    {"code span", "use `x < y` here", "<p>use <code>x &lt; y</code> here</p>\n"},
    {"code span backticks", "`` a ` b ``", "<p><code>a ` b</code></p>\n"},
    {"escapes", "\\*not\\* \\# \\[x]", "<p>*not* # [x]</p>\n"},
    {"entities", "&copy; &amp; &#65; &#x42; &bogus;", "<p>\xC2\xA9 &amp; A B &amp;bogus;</p>\n"},
    {"inline link", "[Domdly](https://example.com \"Home\")",
     "<p><a href=\"https://example.com\" title=\"Home\">Domdly</a></p>\n"},
    {"link with emphasis", "[*em* text](/x)", "<p><a href=\"/x\"><em>em</em> text</a></p>\n"},
    {"reference link", "[a][ref] and [ref]\n\n[ref]: https://r.example \"T\"",
     "<p><a href=\"https://r.example\" title=\"T\">a</a> and <a href=\"https://r.example\" title=\"T\">ref</a></p>\n"},
    {"image", "![alt *x*](img.png)", "<p><img src=\"img.png\" alt=\"alt x\" /></p>\n"},
    {"autolink", "<https://a.example/b>", "<p><a href=\"https://a.example/b\">https://a.example/b</a></p>\n"},
    {"email autolink", "<me@example.com>", "<p><a href=\"mailto:me@example.com\">me@example.com</a></p>\n"},
    {"bare url", "see https://example.com/x.", "<p>see <a href=\"https://example.com/x\">https://example.com/x</a>.</p>\n"},
    {"www url", "www.example.com", "<p><a href=\"http://www.example.com\">www.example.com</a></p>\n"},
    {"unsafe link", "[x](javascript:alert(1))", "<p><a href=\"\">x</a></p>\n"},
    {"blockquote", "> quote\n> more", "<blockquote>\n<p>quote\nmore</p>\n</blockquote>\n"},
    {"lazy blockquote", "> quote\nlazy", "<blockquote>\n<p>quote\nlazy</p>\n</blockquote>\n"},
    {"nested blockquote", "> a\n>> b", "<blockquote>\n<p>a</p>\n<blockquote>\n<p>b</p>\n</blockquote>\n</blockquote>\n"},
    {"bullet list", "- a\n- b", "<ul>\n<li>a</li>\n<li>b</li>\n</ul>\n"},
    {"ordered list", "3. a\n4. b", "<ol start=\"3\">\n<li>a</li>\n<li>b</li>\n</ol>\n"},
    {"loose list", "- a\n\n- b", "<ul>\n<li>\n<p>a</p>\n</li>\n<li>\n<p>b</p>\n</li>\n</ul>\n"},
    {"nested list", "- a\n  - b\n- c", "<ul>\n<li>a\n<ul>\n<li>b</li>\n</ul>\n</li>\n<li>c</li>\n</ul>\n"},
    {"list marker change", "- a\n* b", "<ul>\n<li>a</li>\n</ul>\n<ul>\n<li>b</li>\n</ul>\n"},
    {"list interrupts paragraph", "text\n- item", "<p>text</p>\n<ul>\n<li>item</li>\n</ul>\n"},
    {"number does not interrupt", "text\n2. no", "<p>text\n2. no</p>\n"},
    {"task list", "- [ ] todo\n- [x] done",
     "<ul class=\"task-list\">\n<li class=\"task-list-item\"><input type=\"checkbox\" disabled /> todo</li>\n"
     "<li class=\"task-list-item\"><input type=\"checkbox\" disabled checked /> done</li>\n</ul>\n"},
    {"list with code", "- item\n\n  ```\n  code\n  ```",
     "<ul>\n<li>\n<p>item</p>\n<pre><code>code\n</code></pre>\n</li>\n</ul>\n"},
    {"fenced code", "```c\nint x;\n```", "<pre><code class=\"language-c\">int x;\n</code></pre>\n"},
    {"tilde fence", "~~~\na\n\nb\n~~~", "<pre><code>a\n\nb\n</code></pre>\n"},
    {"unclosed fence", "```\nopen", "<pre><code>open\n</code></pre>\n"},
    {"indented code", "    code\n    more", "<pre><code>code\nmore\n</code></pre>\n"},
    {"tab expansion", "\tcode", "<pre><code>code\n</code></pre>\n"},
    {"thematic breaks", "***\n- - -\n___", "<hr />\n<hr />\n<hr />\n"},
    {"table", "| a | b |\n|:--|--:|\n| 1 | 2 |\n| 3 |",
     "<table>\n<thead>\n<tr>\n<th style=\"text-align:left\">a</th>\n<th style=\"text-align:right\">b</th>\n</tr>\n"
     "</thead>\n<tbody>\n<tr>\n<td style=\"text-align:left\">1</td>\n<td style=\"text-align:right\">2</td>\n</tr>\n"
     "<tr>\n<td style=\"text-align:left\">3</td>\n<td style=\"text-align:right\"></td>\n</tr>\n</tbody>\n</table>\n"},
    {"table escaped pipe", "a | b\n--- | ---\n`x\\|y` | *z*",
     "<table>\n<thead>\n<tr>\n<th>a</th>\n<th>b</th>\n</tr>\n</thead>\n<tbody>\n<tr>\n<td><code>x|y</code></td>\n"
     "<td><em>z</em></td>\n</tr>\n</tbody>\n</table>\n"},
    {"html block", "<div align=\"center\">\n<b>hi</b>\n</div>", "<div align=\"center\">\n<b>hi</b>\n</div>\n"},
    {"inline html", "a <kbd>Ctrl</kbd> b", "<p>a <kbd>Ctrl</kbd> b</p>\n"},
    {"html escaping", "a < b & c > d", "<p>a &lt; b &amp; c &gt; d</p>\n"},
    {"utf8 heading slug", "# Merhaba Dünya", "<h1 id=\"merhaba-dünya\">Merhaba Dünya</h1>\n"},
    {"crlf input", "a\r\n\r\nb\r\n", "<p>a</p>\n<p>b</p>\n"},
    {"deep nesting", ">>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>>x", NULL},
    {"empty", "", ""},
};

static int run_case(const test_case *t)
{
    md_node *doc = md_parse(t->md, strlen(t->md));
    mdbuf out;
    mdbuf_init(&out);
    md_render_html(doc, &out);

    /* The RTF renderer must handle every case without crashing either. */
    mdbuf rtf;
    mdbuf_init(&rtf);
    md_rtf_options opt;
    md_rtf_default_options(&opt, 0);
    md_render_rtf(doc, &opt, &rtf);
    int rtf_ok = rtf.len > 10 && memcmp(rtf.data, "{\\rtf1", 6) == 0 && rtf.data[rtf.len - 1] == '}';
    mdbuf_free(&rtf);

    md_free(doc);
    const char *got = out.data ? out.data : "";
    int ok = rtf_ok && (t->html == NULL || strcmp(got, t->html) == 0);
    if (!ok) {
        printf("FAIL: %s\n--- input ---\n%s\n--- expected ---\n%s--- got ---\n%s---\n", t->name, t->md,
               t->html ? t->html : "(anything)", got);
        if (!rtf_ok) printf("(RTF output malformed)\n");
    }
    mdbuf_free(&out);
    return ok;
}

typedef struct marker_log {
    int lines[16];
    int count;
} marker_log;

static void log_marker(void *user, int line)
{
    marker_log *m = (marker_log *)user;
    if (m->count < 16) m->lines[m->count] = line;
    m->count++;
}

/* Block markers let the editor and the reading view scroll to the same
 * block; they must arrive in order with correct source lines. */
static int run_marker_test(void)
{
    const char *md = "# A\n\npara\n\n- x\n- y\n\n> q\n\n| a |\n|---|\n| b |";
    static const int expect[] = {0, 2, 4, 5, 7, 9, 11};
    md_node *doc = md_parse(md, strlen(md));
    md_rtf_options opt;
    md_rtf_default_options(&opt, 0);
    marker_log log;
    memset(&log, 0, sizeof log);
    opt.block_marker = log_marker;
    opt.user = &log;
    mdbuf rtf;
    mdbuf_init(&rtf);
    md_render_rtf(doc, &opt, &rtf);
    int hidden = 0;
    for (const char *p = rtf.data; (p = strstr(p, "{\\v\\u-8191?}")) != NULL; p++) hidden++;
    mdbuf_free(&rtf);
    md_free(doc);
    int ok = log.count == 7 && hidden == 7;
    for (int i = 0; ok && i < 7; i++) ok = log.lines[i] == expect[i];
    if (!ok) {
        printf("FAIL: block markers (%d callbacks, %d in RTF):", log.count, hidden);
        for (int i = 0; i < log.count && i < 16; i++) printf(" %d", log.lines[i]);
        printf("\n");
    }
    return ok;
}

/* ---- Markdown writer: Markdown -> styled runs -> Markdown keeps the meaning */

typedef struct run_list {
    md_run v[128];
    size_t n;
} run_list;

static void collect_runs(const md_node *parent, unsigned flags, const char *url, run_list *out)
{
    for (const md_node *c = parent->first; c && out->n < 128; c = c->next) {
        md_run *r = &out->v[out->n];
        switch (c->type) {
        case MD_TEXT:
            r->text = c->text;
            r->len = c->len;
            r->flags = flags;
            r->url = url;
            out->n++;
            break;
        case MD_SOFTBREAK:
            r->text = " ";
            r->len = 1;
            r->flags = flags;
            r->url = url;
            out->n++;
            break;
        case MD_LINEBREAK:
            r->text = "";
            r->len = 0;
            r->flags = MD_RUN_BREAK;
            r->url = NULL;
            out->n++;
            break;
        case MD_CODE:
            r->text = c->text;
            r->len = c->len;
            r->flags = flags | MD_RUN_CODE;
            r->url = url;
            out->n++;
            break;
        case MD_EMPH: collect_runs(c, flags | MD_RUN_ITALIC, url, out); break;
        case MD_STRONG: collect_runs(c, flags | MD_RUN_BOLD, url, out); break;
        case MD_STRIKE: collect_runs(c, flags | MD_RUN_STRIKE, url, out); break;
        case MD_LINK: collect_runs(c, flags | MD_RUN_LINK, c->url, out); break;
        default: collect_runs(c, flags, url, out); break;
        }
    }
}

static void html_of(const char *md, mdbuf *out)
{
    md_node *doc = md_parse(md, strlen(md));
    md_render_html(doc, out);
    md_free(doc);
}

static int run_writer_tests(void)
{
    static const char *inputs[] = {
        "Plain **bold** *it* ~~st~~ `code` [link](https://x.y) and <https://a.b> end",
        "a*b*c **x _y_ z** under_score 2*3 = 6",
        "Literal \\*stars\\* and \\[brackets\\] and \\<tag> &amp;copy; &copy;",
        "\\# not a heading",
        "1\\. not a list",
        "\\- dash and \\+ plus",
        "`` a`b `` and ` `` `",
        "[**bold link**](http://e.com/a_(b)) after",
        "line one\\\nline two",
        "Tom & Jerry ~ tilde_ and_ _under",
        "***both*** and **bold *nested* end**",
        "**bold **then plain",
        "[a link with `code`](u) and [x](<a b>)",
    };
    int ok = 1;
    for (size_t t = 0; t < sizeof inputs / sizeof inputs[0]; t++) {
        md_node *doc = md_parse(inputs[t], strlen(inputs[t]));
        run_list runs;
        runs.n = 0;
        if (doc->first) collect_runs(doc->first, 0, NULL, &runs);
        mdbuf md, a, b;
        mdbuf_init(&md);
        mdbuf_init(&a);
        mdbuf_init(&b);
        md_write_inline(runs.v, runs.n, 0, NULL, 1, &md);
        html_of(inputs[t], &a);
        html_of(md.data ? md.data : "", &b);
        if (!a.data || !b.data || strcmp(a.data, b.data) != 0) {
            printf("FAIL: writer round trip %u\n  in:   %s\n  out:  %s\n  html: %s  got:  %s", (unsigned)t, inputs[t],
                   md.data ? md.data : "", a.data ? a.data : "", b.data ? b.data : "");
            ok = 0;
        }
        mdbuf_free(&md);
        mdbuf_free(&a);
        mdbuf_free(&b);
        md_free(doc);
    }
    /* table cells escape pipes, breaks carry the container prefix */
    {
        md_run r[3] = {{"a|b", 3, 0, NULL}, {"", 0, MD_RUN_BREAK, NULL}, {"c", 1, MD_RUN_BOLD, NULL}};
        mdbuf o;
        mdbuf_init(&o);
        md_write_inline(r, 3, 1, "> ", 1, &o);
        if (!o.data || strcmp(o.data, "a\\|b\\\n> **c**") != 0) {
            printf("FAIL: writer cell/break: %s\n", o.data ? o.data : "");
            ok = 0;
        }
        mdbuf_free(&o);
    }
    return ok;
}

/* ---- HTML inside Markdown: md_expand_html() --------------------------------- */

static void dump(const md_node *n, mdbuf *o)
{
    static const char *names[] = {"DOC",  "P",    "H",    "QUOTE", "LIST", "LI",   "CODEBLOCK", "HTML", "HR",
                                  "TABLE", "TR",  "TD",   "T",     "SB",   "BR",   "CODE",      "EM",   "STRONG",
                                  "S",     "LINK", "IMG", "HTMLI"};
    mdbuf_puts(o, names[n->type]);
    if (n->type == MD_HEADING) mdbuf_printf(o, "%d", n->level);
    if (n->align == MD_ALIGN_CENTER) mdbuf_puts(o, "^");
    if (n->type == MD_TABLE) mdbuf_printf(o, "%d", n->columns);
    if (n->url) mdbuf_printf(o, "(%s)", n->url);
    if ((n->type == MD_TEXT || n->type == MD_CODE) && n->text) {
        mdbuf_putc(o, '"');
        mdbuf_put(o, n->text, n->len);
        mdbuf_putc(o, '"');
    }
    if (n->first) {
        mdbuf_putc(o, '{');
        for (const md_node *c = n->first; c; c = c->next) {
            dump(c, o);
            if (c->next) mdbuf_putc(o, ',');
        }
        mdbuf_putc(o, '}');
    }
}

static int run_html_tests(void)
{
    static const char *hcases[][2] = {
        {"<p align=\"center\">\n  <img src=\"logo.png\" alt=\"Logo\">\n</p>\n",
         "DOC{HTML{P^{IMG(logo.png){T\"Logo\"}}}}"},
        {"<div><b>Bold</b> and <a href=\"https://x.y\">link</a><br>next</div>\n",
         "DOC{HTML{P{STRONG{T\"Bold\"},T\" and \",LINK(https://x.y){T\"link\"},BR,T\"next\"}}}"},
        {"<script>alert(1)</script>\n", "DOC{HTML}"},
        {"Press <kbd>Ctrl</kbd>+<kbd>S</kbd> to <b>save</b><!-- c --> <span>now</span>.",
         "DOC{P{T\"Press \",CODE\"Ctrl\",T\"+\",CODE\"S\",T\" to \",STRONG{T\"save\"},T\" \",T\"now\",T\".\"}}"},
        {"<table><tr><th>A</th><th>B</th></tr><tr><td>1</td></tr></table>\n",
         "DOC{HTML{TABLE2{TR{TD{T\"A\"},TD{T\"B\"}},TR{TD{T\"1\"},TD}}}}"},
        {"<ul><li>one</li><li><i>two</i></li></ul>\n", "DOC{HTML{LIST{LI{P{T\"one\"}},LI{P{EM{T\"two\"}}}}}}"},
        {"a <script>x</script> b", "DOC{P{T\"a \",T\" b\"}}"},
        {"<h2 align=\"center\">Title &amp; more</h2>\n", "DOC{HTML{H2^{T\"Title & more\"}}}"},
    };
    int ok = 1;
    for (size_t i = 0; i < sizeof hcases / sizeof hcases[0]; i++) {
        md_node *doc = md_parse(hcases[i][0], strlen(hcases[i][0]));
        md_expand_html(doc);
        mdbuf o;
        mdbuf_init(&o);
        dump(doc, &o);
        if (!o.data || strcmp(o.data, hcases[i][1]) != 0) {
            printf("FAIL: html %u\n  want: %s\n  got:  %s\n", (unsigned)i, hcases[i][1], o.data ? o.data : "");
            ok = 0;
        }
        mdbuf_free(&o);
        md_free(doc);
    }
    return ok;
}

/* Block ranges and the raw (edit in place) region of the RTF renderer. */
static int run_raw_test(void)
{
    const char *md = "# Title\n\nfirst para\nsecond line\n\n\n- a\n\n- b\n\nlast";
    md_node *doc = md_parse(md, strlen(md));
    int ok = 1, f = -1, l = -1, n = -1;
    ok &= md_line_count(md, strlen(md)) == 11;
    f = l = 3;
    ok &= md_block_span(doc, md, strlen(md), &f, &l, &n) && f == 2 && l == 3 && n == 6;
    f = l = 7;
    ok &= md_block_span(doc, md, strlen(md), &f, &l, &n) && f == 6 && l == 8 && n == 10;
    f = l = 10;
    ok &= md_block_span(doc, md, strlen(md), &f, &l, &n) && f == 10 && l == 10 && n == 11;
    f = 4;
    l = 5; /* blank lines only */
    ok &= !md_block_span(doc, md, strlen(md), &f, &l, &n) && f == 4 && l == 5 && n == 6;
    {
        /* a paragraph that grew into the line above is taken in whole */
        const char *m2 = "a\nb\n\nc";
        md_node *d2 = md_parse(m2, strlen(m2));
        int g = 1, h = 1, e = 0;
        ok &= md_block_span(d2, m2, strlen(m2), &g, &h, &e) && g == 0 && h == 1 && e == 3;
        md_free(d2);
    }
    if (!ok) printf("FAIL: md_block_span (%d %d %d)\n", f, l, n);

    md_rtf_options opt;
    md_rtf_default_options(&opt, 0);
    marker_log log;
    memset(&log, 0, sizeof log);
    opt.block_marker = log_marker;
    opt.user = &log;
    opt.raw_line = 2;
    opt.raw_end = 6;
    opt.raw_text = "first *para*\nsecond {x}";
    opt.raw_len = strlen(opt.raw_text);
    mdbuf rtf;
    mdbuf_init(&rtf);
    md_render_rtf(doc, &opt, &rtf);
    const char *a = strstr(rtf.data, "\\u-8190?");
    const char *t = strstr(rtf.data, "first *para*\\par");
    const char *t2 = strstr(rtf.data, "second \\{x\\}\\par");
    const char *b = strstr(rtf.data, "\\u-8189?");
    int raw_ok = a && t && t2 && b && a < t && t < t2 && t2 < b && strstr(rtf.data, "Title") &&
                 strstr(rtf.data, "last") && !strstr(rtf.data, "{\\i para}");
    raw_ok &= log.count == 5 && log.lines[0] == 0 && log.lines[1] == 2 && log.lines[2] == 6;
    if (!raw_ok) printf("FAIL: raw region (%d markers)\n", log.count);
    mdbuf_free(&rtf);
    md_free(doc);
    return ok && raw_ok;
}

/* ---- Source editing helpers: md_edit.h -------------------------------------- */

static size_t g_passed, g_total;

static void count(int ok)
{
    g_total++;
    if (ok) g_passed++;
}

static int same_str(const char *got, const char *want)
{
    if (!got || !want) return got == want;
    return strcmp(got, want) == 0;
}

typedef struct table_case {
    const char *name, *in;
    md_table_op op;
    int row, col;
    const char *want; /* NULL: refused */
    int want_row, want_col;
} table_case;

#define T1 "a | b\n:-:|--:\n1 | `x\\|y`\n3"

static void run_table_tests(void)
{
    static const table_case tc[] = {
        {"row above", T1, MD_TABLE_ROW_ABOVE, 2, 1,
         "| a | b |\n| :---: | ---: |\n| 1 | `x\\|y` |\n|  |  |\n| 3 |  |", 2, 1},
        {"row above header", T1, MD_TABLE_ROW_ABOVE, 0, 1,
         "| a | b |\n| :---: | ---: |\n|  |  |\n| 1 | `x\\|y` |\n| 3 |  |", 1, 1},
        {"row below last", T1, MD_TABLE_ROW_BELOW, 2, 0,
         "| a | b |\n| :---: | ---: |\n| 1 | `x\\|y` |\n| 3 |  |\n|  |  |", 3, 0},
        {"row below header", T1, MD_TABLE_ROW_BELOW, 0, 0,
         "| a | b |\n| :---: | ---: |\n|  |  |\n| 1 | `x\\|y` |\n| 3 |  |", 1, 0},
        {"col left", T1, MD_TABLE_COL_LEFT, 1, 0,
         "|  | a | b |\n| --- | :---: | ---: |\n|  | 1 | `x\\|y` |\n|  | 3 |  |", 1, 0},
        {"col right", T1, MD_TABLE_COL_RIGHT, 1, 1,
         "| a | b |  |\n| :---: | ---: | --- |\n| 1 | `x\\|y` |  |\n| 3 |  |  |", 1, 2},
        {"col right middle", T1, MD_TABLE_COL_RIGHT, 0, 0,
         "| a |  | b |\n| :---: | --- | ---: |\n| 1 |  | `x\\|y` |\n| 3 |  |  |", 0, 1},
        {"delete header", T1, MD_TABLE_DEL_ROW, 0, 1, "| 1 | `x\\|y` |\n| :---: | ---: |\n| 3 |  |", 0, 1},
        {"delete last row", T1, MD_TABLE_DEL_ROW, 2, 0, "| a | b |\n| :---: | ---: |\n| 1 | `x\\|y` |", 1, 0},
        {"delete middle row", T1, MD_TABLE_DEL_ROW, 1, 1, "| a | b |\n| :---: | ---: |\n| 3 |  |", 1, 1},
        {"delete last col", T1, MD_TABLE_DEL_COL, 1, 1, "| a |\n| :---: |\n| 1 |\n| 3 |", 1, 0},
        {"delete first col", T1, MD_TABLE_DEL_COL, 2, 0, "| b |\n| ---: |\n| `x\\|y` |\n|  |", 2, 0},
        {"delete table", T1, MD_TABLE_DEL_TABLE, 1, 1, "", 0, 0},
        {"align left", T1, MD_TABLE_ALIGN_LEFT, 0, 0,
         "| a | b |\n| :--- | ---: |\n| 1 | `x\\|y` |\n| 3 |  |", 0, 0},
        {"align none", T1, MD_TABLE_ALIGN_NONE, 1, 1, "| a | b |\n| :---: | --- |\n| 1 | `x\\|y` |\n| 3 |  |", 1, 1},
        {"align center", T1, MD_TABLE_ALIGN_CENTER, 1, 1,
         "| a | b |\n| :---: | :---: |\n| 1 | `x\\|y` |\n| 3 |  |", 1, 1},
        {"align right", T1, MD_TABLE_ALIGN_RIGHT, 2, 0,
         "| a | b |\n| ---: | ---: |\n| 1 | `x\\|y` |\n| 3 |  |", 2, 0},
        {"only row deleted", "| a |\n|---|", MD_TABLE_DEL_ROW, 0, 0, "", 0, 0},
        {"only col deleted", "| a |\n|---|\n| 1 |", MD_TABLE_DEL_COL, 1, 0, "", 0, 0},
        {"crlf, extra cells, stops at blank", "| h1 | h2 |\r\n|---|---|\r\n| x | y | extra |\r\n\r\nafter",
         MD_TABLE_ROW_BELOW, 0, 1, "| h1 | h2 |\n| --- | --- |\n|  |  |\n| x | y | extra |", 1, 1},
        {"escaped trailing pipe", "| a |\n| - |\n| b \\| |", MD_TABLE_ALIGN_CENTER, 0, 0,
         "| a |\n| :---: |\n| b \\| |", 0, 0},
        {"row out of range", T1, MD_TABLE_ROW_ABOVE, 3, 0, NULL, 0, 0},
        {"col out of range", T1, MD_TABLE_COL_LEFT, 0, 2, NULL, 0, 0},
        {"negative row", T1, MD_TABLE_DEL_ROW, -1, 0, NULL, 0, 0},
        {"not a table", "just text\nmore", MD_TABLE_ROW_ABOVE, 0, 0, NULL, 0, 0},
        {"header and delimiter differ", "a | b | c\n--|--\n1|2", MD_TABLE_ROW_BELOW, 0, 0, NULL, 0, 0},
        {"bad delimiter", "a | b\n--|x-\n1|2", MD_TABLE_ROW_BELOW, 0, 0, NULL, 0, 0},
    };
    for (size_t i = 0; i < sizeof tc / sizeof tc[0]; i++) {
        int r = -7, c = -7;
        char *got = md_table_edit(tc[i].in, strlen(tc[i].in), tc[i].op, tc[i].row, tc[i].col, &r, &c);
        int ok = same_str(got, tc[i].want) && (!tc[i].want || (r == tc[i].want_row && c == tc[i].want_col));
        if (!ok)
            printf("FAIL: table %s\n  want (%d,%d): %s\n  got  (%d,%d): %s\n", tc[i].name, tc[i].want_row,
                   tc[i].want_col, tc[i].want ? tc[i].want : "(NULL)", r, c, got ? got : "(NULL)");
        count(ok);
        free(got);
    }

    /* new tables */
    {
        char *a = md_table_new(2, 2), *b = md_table_new(1, 3), *z = md_table_new(0, 0);
        int ok = same_str(a, "| Column 1 | Column 2 |\n| --- | --- |\n|  |  |") &&
                 same_str(b, "| Column 1 | Column 2 | Column 3 |\n| --- | --- | --- |") &&
                 same_str(z, "| Column 1 |\n| --- |");
        if (!ok) printf("FAIL: md_table_new\n%s\n%s\n%s\n", a, b, z);
        count(ok);
        /* a new table is a table and its cells can be found */
        size_t s = 0, e = 0;
        ok = md_table_cell_span(a, strlen(a), 1, 1, &s, &e) && s == e && a[s - 2] == '|' && a[s - 1] == ' ';
        md_node *doc = md_parse(a, strlen(a));
        ok &= doc->first && doc->first->type == MD_TABLE && doc->first->columns == 2;
        md_free(doc);
        if (!ok) printf("FAIL: md_table_new is a table\n");
        count(ok);
        free(a);
        free(b);
        free(z);
    }

    /* caret positions */
    {
        const char *t = "| a | b |\n| --- | --- |\n| 1 |  |";
        static const struct {
            size_t off;
            int row, col;
        } at[] = {{0, 0, 0}, {2, 0, 0}, {3, 0, 0}, {4, 0, 1}, {6, 0, 1}, {8, 0, 1}, {9, 0, 1},  {12, 0, 0},
                  {16, 0, 1}, {24, 1, 0}, {26, 1, 0}, {28, 1, 1}, {30, 1, 1}, {31, 1, 1}, {500, 1, 1}};
        int ok = 1;
        for (size_t i = 0; i < sizeof at / sizeof at[0]; i++) {
            int r = -1, c = -1;
            if (!md_table_cell_at(t, strlen(t), at[i].off, &r, &c) || r != at[i].row || c != at[i].col) {
                printf("FAIL: cell_at offset %u: got (%d,%d) want (%d,%d)\n", (unsigned)at[i].off, r, c, at[i].row,
                       at[i].col);
                ok = 0;
            }
        }
        /* escaped pipes and no outer pipes */
        const char *u = "x \\| y | z\n--|--\nw";
        int r = -1, c = -1;
        ok &= md_table_cell_at(u, strlen(u), 3, &r, &c) && r == 0 && c == 0;
        ok &= md_table_cell_at(u, strlen(u), 8, &r, &c) && r == 0 && c == 1;
        ok &= md_table_cell_at(u, strlen(u), 17, &r, &c) && r == 1 && c == 0;
        ok &= !md_table_cell_at("no table", 8, 0, &r, &c);
        if (!ok) printf("FAIL: cell_at escaped\n");
        count(ok);

        size_t s = 0, e = 0;
        ok = md_table_cell_span(t, strlen(t), 0, 0, &s, &e) && s == 2 && e == 3;
        ok &= md_table_cell_span(t, strlen(t), 0, 1, &s, &e) && s == 6 && e == 7;
        ok &= md_table_cell_span(t, strlen(t), 1, 0, &s, &e) && s == 26 && e == 27;
        ok &= md_table_cell_span(t, strlen(t), 1, 1, &s, &e) && s == 30 && e == 30;
        ok &= !md_table_cell_span(t, strlen(t), 1, 2, &s, &e);
        ok &= !md_table_cell_span(t, strlen(t), 2, 0, &s, &e);
        ok &= !md_table_cell_span(t, strlen(t), -1, 0, &s, &e);
        ok &= md_table_cell_span(u, strlen(u), 0, 0, &s, &e) && s == 0 && e == 6; /* "x \| y" */
        ok &= md_table_cell_span(u, strlen(u), 1, 0, &s, &e) && s == 17 && e == 18;
        ok &= !md_table_cell_span(u, strlen(u), 1, 1, &s, &e); /* ragged row */
        const char *v = "|a||\n|-|-|\n";
        ok &= md_table_cell_span(v, strlen(v), 0, 1, &s, &e) && s == 3 && e == 3; /* no blank to skip */
        if (!ok) printf("FAIL: cell_span\n");
        count(ok);

        /* every cell of an edited table maps back to itself */
        char *w = md_table_edit(T1, strlen(T1), MD_TABLE_COL_RIGHT, 0, 0, NULL, NULL);
        ok = w != NULL;
        for (int rr = 0; ok && rr < 3; rr++)
            for (int cc = 0; ok && cc < 3; cc++) {
                int r2 = -1, c2 = -1;
                ok = md_table_cell_span(w, strlen(w), rr, cc, &s, &e) && md_table_cell_at(w, strlen(w), s, &r2, &c2) &&
                     r2 == rr && c2 == cc;
            }
        if (!ok) printf("FAIL: cell_span/cell_at agree\n%s\n", w ? w : "");
        count(ok);
        free(w);
    }
}

typedef struct move_case {
    const char *name, *in;
    int line, dir;
    const char *want; /* NULL: refused */
    int want_line;
} move_case;

#define DOC1 "# A\n\npara\n\n```\ncode\n```"
#define LIST1 "- a\n- b\n  - c\n  - d\n- e"
#define TAB1 "# H\n\n| a |\n|---|\n| 1 |\n\npara"

static void run_move_tests(void)
{
    static const move_case mc[] = {
        {"paragraph up", DOC1, 2, -1, "para\n\n# A\n\n```\ncode\n```", 0},
        {"heading down", DOC1, 0, 1, "para\n\n# A\n\n```\ncode\n```", 2},
        {"code block up from inside", DOC1, 5, -1, "# A\n\n```\ncode\n```\n\npara", 2},
        {"first block up", DOC1, 0, -1, NULL, 0},
        {"last block down", DOC1, 6, 1, NULL, 0},
        {"blank line", DOC1, 1, 1, NULL, 0},
        {"line past the end", DOC1, 40, 1, NULL, 0},
        {"item with children down", LIST1, 1, 1, "- a\n- e\n- b\n  - c\n  - d", 2},
        {"last item up past children", LIST1, 4, -1, "- a\n- e\n- b\n  - c\n  - d", 1},
        {"nested item down", LIST1, 2, 1, "- a\n- b\n  - d\n  - c\n- e", 3},
        {"nested item up", LIST1, 3, -1, "- a\n- b\n  - d\n  - c\n- e", 2},
        {"last nested item down", LIST1, 3, 1, NULL, 0},
        {"first nested item up", LIST1, 2, -1, NULL, 0},
        {"first item up", LIST1, 0, -1, NULL, 0},
        {"last item down", LIST1, 4, 1, NULL, 0},
        {"ordered keeps numbers", "1. a\n2. b\n3. c", 2, -1, "1. a\n2. c\n3. b", 1},
        {"ordered from 5", "5) a\n6) b", 0, 1, "5) b\n6) a", 1},
        {"loose list keeps spacing", "- a\n\n- b\n\n- c", 4, -1, "- a\n\n- c\n\n- b", 2},
        {"tight item past loose gap", "- a\n- b\n\n- c\n", 3, -1, "- a\n- c\n\n- b\n", 1},
        {"item with two paragraphs", "1. one\n\n   more\n2. two", 2, 1, "1. two\n2. one\n\n   more", 1},
        {"list in quote", "> - a\n> - b", 1, -1, "> - b\n> - a", 0},
        {"paragraph past a list gets a blank", "para\n- a\n- b", 0, 1, "- a\n- b\n\npara", 3},
        {"no blank needed", "text\n# H", 1, -1, "# H\ntext", 0},
        {"table up", TAB1, 3, -1, "| a |\n|---|\n| 1 |\n\n# H\n\npara", 0},
        {"table down", TAB1, 4, 1, "# H\n\npara\n\n| a |\n|---|\n| 1 |", 4},
        {"setext heading", "Title\n=====\n\ntext", 1, 1, "text\n\nTitle\n=====", 2},
        {"crlf", "a\r\n\r\nb\r\n", 0, 1, "b\n\na\n", 2},
        {"item sharing a line moves the outer item", "- - a\n  - b\n- c", 0, 1, "- c\n- - a\n  - b", 1},
        {"inner item after a shared line", "- - a\n  - b\n- c", 1, 1, NULL, 0},
        {"quote down", "> q\n> r\n\nafter", 1, 1, "after\n\n> q\n> r", 2},
    };
    for (size_t i = 0; i < sizeof mc / sizeof mc[0]; i++) {
        int nl = -7;
        char *got = md_move_block(mc[i].in, strlen(mc[i].in), mc[i].line, mc[i].dir, &nl);
        int ok = same_str(got, mc[i].want) && (!mc[i].want || nl == mc[i].want_line);
        if (!ok)
            printf("FAIL: move %s\n  want (%d): %s\n  got  (%d): %s\n", mc[i].name, mc[i].want_line,
                   mc[i].want ? mc[i].want : "(NULL)", nl, got ? got : "(NULL)");
        count(ok);
        free(got);
    }

    /* Every move of a richer document can be undone by the opposite move. */
    static const char *doc =
        "# Title\n\nIntro text\nsecond line\n\n- one\n- two\n  - two.a\n  - two.b\n\n    deep para\n- three\n\n"
        "1. first\n2. second\n\n> quote\n> - in quote\n> - more\n\n```c\nint x;\n\nint y;\n```\n\n| a | b |\n"
        "|---|---|\n| 1 | 2 |\n\n---\n\nEnd\n";
    int lines = md_line_count(doc, strlen(doc)), ok = 1, moved = 0;
    for (int l = 0; l < lines; l++)
        for (int d = -1; d <= 1; d += 2) {
            int nl = -1, back_line = -1;
            char *m = md_move_block(doc, strlen(doc), l, d, &nl);
            if (!m) continue;
            moved++;
            if (md_line_count(m, strlen(m)) != lines) { /* a blank line was added */
                free(m);
                continue;
            }
            char *back = md_move_block(m, strlen(m), nl, -d, &back_line);
            if (!same_str(back, doc)) {
                printf("FAIL: move undo line %d dir %d\n--- moved ---\n%s\n--- back ---\n%s\n", l, d, m,
                       back ? back : "(NULL)");
                ok = 0;
            }
            free(back);
            free(m);
        }
    if (moved < 20) {
        printf("FAIL: only %d moves\n", moved);
        ok = 0;
    }
    count(ok);
}

/* ---- HTML to Markdown: html2md.h -------------------------------------------- */

static void run_html2md_tests(void)
{
    static const char *hc[][3] = {
        {"basic", "<p>Hello <b>world</b> &amp; <i>you</i></p><p>Second<br>line</p>",
         "Hello **world** & *you*\n\nSecond\\\nline"},
        {"whitespace", "plain text\n with   spaces\t<span> </span> <span>end</span>", "plain text with spaces end"},
        {"empty", "", ""},
        {"only blanks", "<p>   </p><br><br><div>&nbsp;</div>", ""},
        {"two breaks split a paragraph", "<div>a<br><br>b</div>", "a\n\nb"},
        {"scripts and styles dropped", "<style>p{}</style><p>x <code>  </code> y</p><script>evil()</script>",
         "x y"},
        {"chrome fragment",
         "<html><head><meta charset=utf-8><title>T</title></head><body><!--StartFragment--><span style=\"color: "
         "rgb(31, 35, 40); font-family: -apple-system, sans-serif; font-style: normal; font-weight: 400; display: "
         "inline !important;\">Copied <strong>text</strong></span><br class=\"Apple-interchange-newline\">"
         "<!--EndFragment--></body></html>",
         "Copied **text**"},
        {"firefox fragment",
         "<html><body>\r\n<!--StartFragment--><h1>Title</h1>\r\n<p>Para with <em>em</em>.</p><!--EndFragment-->\r\n"
         "</body>\r\n</html>",
         "# Title\n\nPara with *em*."},
        {"google docs",
         "<meta charset=\"utf-8\"><b style=\"font-weight:normal;\" id=\"docs-internal-guid-1a2b\"><p dir=\"ltr\" "
         "style=\"line-height:1.38;\"><span style=\"font-size:11pt;font-weight:700;\">Bold</span><span "
         "style=\"font-weight:400;\"> normal </span><span style=\"font-style:italic;\">it</span><span "
         "style=\"text-decoration:line-through;\">x</span></p><br><ul><li dir=\"ltr\" aria-level=\"1\"><p "
         "role=\"presentation\"><span>one</span></p></li><ul><li aria-level=\"2\"><p><span>sub</span></p></li></ul>"
         "<li><p><span>two</span></p></li></ul><h2><span style=\"font-weight:400\">Head</span></h2></b>",
         "**Bold** normal *it*~~x~~\n\n- one\n  - sub\n- two\n\n## Head"},
        {"word bullets",
         "<!--[if gte mso 9]><xml><w:WordDocument></w:WordDocument></xml><![endif]-->"
         "<p class=MsoListParagraphCxSpFirst style='text-indent:-18.0pt;mso-list:l0 level1 lfo1'><![if "
         "!supportLists]><span style='font-family:Symbol'><span style='mso-list:Ignore'>\xC2\xB7<span "
         "style='font:7.0pt \"Times New Roman\"'>&nbsp;&nbsp;&nbsp; </span></span></span><![endif]>First<o:p></o:p></p>\n"
         "<p class=MsoListParagraphCxSpMiddle style='mso-list:l0 level2 lfo1'><!--[if !supportLists]--><span "
         "style='mso-list:Ignore'>o<span>&nbsp; </span></span><!--[endif]-->Sub<o:p></o:p></p>\n"
         "<p class=MsoListParagraphCxSpLast style='mso-list:l0 level1 lfo1'><span "
         "style='mso-list:Ignore'>\xC2\xB7&nbsp;</span>Second</p>\n"
         "<p class=MsoNormal><b style='mso-bidi-font-weight:normal'>Bold<o:p></o:p></b> <span "
         "style='font-weight:bold'>too</span></p><p class=MsoNormal><o:p>&nbsp;</o:p></p>",
         "- First\n  - Sub\n- Second\n\n**Bold** **too**"},
        {"word numbers",
         "<p class=MsoNormal><span lang=TR>Smart <st1:place>Paris</st1:place></span></p>"
         "<p class=MsoListParagraphCxSpFirst style='mso-list:l1 level1 lfo2'><![if !supportLists]><span "
         "style='mso-list:Ignore'>1.<span style='font:7.0pt'>&nbsp;&nbsp; </span></span><![endif]>One</p>"
         "<p class=MsoListParagraphCxSpLast style='mso-list:l1 level1 lfo2'><![if !supportLists]><span "
         "style='mso-list:Ignore'>2.<span>&nbsp;</span></span><![endif]>Two</p>",
         "Smart Paris\n\n1. One\n2. Two"},
        {"table",
         "<table><thead><tr><th align=\"left\">A</th><th style=\"text-align:center\">B|x</th></tr></thead><tbody>"
         "<tr><td><p>1</p><p>2</p></td><td><code>c|d</code></td></tr><tr><td>x</td></tr></tbody></table>",
         "| A | B\\|x |\n| :--- | :---: |\n| 1 2 | `c\\|d` |\n| x |  |"},
        {"wikipedia",
         "<table class=\"wikitable\"><caption>Planets</caption><tbody><tr><th>Name</th><th>Moons</th></tr><tr>"
         "<th>Earth</th><td>1<sup class=\"reference\"><a href=\"#cite_note-1\">[1]</a></sup></td></tr><tr><th>Mars"
         "</th><td colspan=\"2\">2</td></tr></tbody></table><h2><span class=\"mw-headline\">See also</span><span "
         "class=\"mw-editsection\"><span>[</span><a href=\"/w/index.php?action=edit\">edit</a><span>]</span></span>"
         "</h2>",
         "Planets\n\n| Name | Moons |  |\n| --- | --- | --- |\n| Earth | 1[\\[1\\]](#cite_note-1) |  |\n"
         "| Mars | 2 |  |\n\n## See also"},
        {"layout table", "<table><tr><td>only cell <b>bold</b></td></tr></table>", "only cell **bold**"},
        {"github code",
         "<div class=\"highlight highlight-source-python notranslate\"><pre><span class=\"pl-k\">def</span> f():\n"
         "    <span>return</span> 1 &lt; 2\n</pre><clipboard-copy><svg><path d=\"M0\"></path></svg>"
         "</clipboard-copy></div>",
         "```python\ndef f():\n    return 1 < 2\n```"},
        {"pre with fences", "<pre>```\nfence inside\n```</pre>", "````\n```\nfence inside\n```\n````"},
        {"github heading and tasks",
         "<div class=\"markdown-heading\"><h2 class=\"heading-element\">Tasks</h2><a class=\"anchor\" "
         "href=\"#tasks\"><svg class=\"octicon\"><path d=\"m\"></path></svg></a></div>"
         "<ul class=\"contains-task-list\"><li class=\"task-list-item\"><input type=\"checkbox\" disabled "
         "checked> done</li><li><input type=checkbox>todo</li></ul>",
         "## Tasks\n\n- [x] done\n- [ ] todo"},
        {"nested lists and code in an item",
         "<ul><li>a<ul><li>b<ul><li>c</li></ul></li></ul></li><li><p>para</p><pre><code class=\"language-c\">int "
         "x;\nint y;</code></pre></li></ul>",
         "- a\n  - b\n    - c\n\n- para\n\n  ```c\n  int x;\n  int y;\n  ```"},
        {"ordered lists",
         "<ol start=3><li>a</li><li>b<ol><li>c</li></ol></li></ol><ol><li>new</li></ol><ul><li>x</li></ul>"
         "<ul><li>y</li></ul>",
         "3. a\n4. b\n   1. c\n\n1) new\n\n- x\n\n* y"},
        {"quote, rule, heading", "<blockquote><p>q1</p><p>q2</p></blockquote><hr><h3>Title <b>bold</b></h3>",
         "> q1\n>\n> q2\n\n---\n\n### Title bold"},
        {"escapes", "<p># not heading, 1. not list, *stars* [x] `tick`</p><p>- dash</p><p>2. two</p>",
         "\\# not heading, 1. not list, \\*stars\\* \\[x\\] \\`tick\\`\n\n\\- dash\n\n2\\. two"},
        {"more escapes", "<p>+ plus</p><p>=== eq</p><p>***</p><p>a < b &lt;tag&gt; _x_ ~~no~~</p>",
         "\\+ plus\n\n\\=== eq\n\n\\*\\*\\*\n\na < b \\<tag> \\_x\\_ \\~\\~no\\~\\~"},
        {"links and pictures",
         "<p><a href=\"https://x.y\"><img src=\"b.svg\" alt=\"badge\"></a> and <a href=\"rel/page.html\">rel</a> "
         "<img src=\"data:image/png;base64,AAA\" alt=\"inline\"> <img src=\"a b.png\" alt=\"[x]\" title='T'></p>",
         "[![badge](b.svg)](https://x.y) and [rel](rel/page.html) inline ![\\[x\\]](<a b.png> \"T\")"},
        {"link targets",
         "<a href=\"https://example.com/a b\">sp</a> <a href=\"https://e.com/x_(y)\">par</a> <a "
         "href=\"https://e.com\">https://e.com</a> <a name=\"top\">anchor</a>",
         "[sp](<https://example.com/a b>) [par](https://e.com/x_(y)) <https://e.com> anchor"},
        {"styles", "<p><span style=\"font-family:'Courier New'\">mono</span> and <s>gone</s> <u>under</u> "
                   "<span style=\"display:none\">hidden</span><kbd>Ctrl</kbd></p>",
         "`mono` and ~~gone~~ under `Ctrl`"},
        {"heading is not bold", "<h1 style=\"font-weight:700\"><b>Big</b></h1>", "# Big"},
        {"unclosed tags", "<div>unclosed <b>bold <i>both</div><p>after", "unclosed **bold *both***\n\nafter"},
        {"implied ends", "<ul><li>one<li>two</ul><p>a<p>b<table><tr><td>1<td>2<tr><td>3</table>",
         "- one\n- two\n\na\n\nb\n\n| 1 | 2 |\n| --- | --- |\n| 3 |  |"},
        {"bad markup", "<p a=\"x>y\">ok</p><<>> <!-- never closed", "ok\n\n<<>>"},
    };
    for (size_t i = 0; i < sizeof hc / sizeof hc[0]; i++) {
        char *got = md_from_html(hc[i][1], strlen(hc[i][1]));
        int ok = same_str(got, hc[i][2]);
        if (!ok)
            printf("FAIL: html2md %s\n--- want ---\n%s\n--- got ---\n%s\n---\n", hc[i][0], hc[i][2],
                   got ? got : "(NULL)");
        count(ok);
        free(got);
    }

    /* The Markdown parses back into the blocks the HTML had. */
    {
        static const char *html =
            "<h1>Proj</h1><p>Intro <a href=\"x\">link</a></p><ul><li>a</li><li>b<ul><li>c</li></ul></li></ul>"
            "<pre><code>x</code></pre><blockquote><p>q</p><ul><li>in</li></ul></blockquote><table><tr><th>a</th>"
            "<th>b</th></tr><tr><td>1</td><td>2</td></tr></table><hr><ol><li>one</li></ol><p># literal</p>"
            "<p>- also literal</p><p>Line<br>break</p>";
        static const md_type want[] = {MD_HEADING, MD_PARAGRAPH, MD_LIST, MD_CODE_BLOCK, MD_BLOCKQUOTE, MD_TABLE,
                                       MD_THEMATIC_BREAK, MD_LIST, MD_PARAGRAPH, MD_PARAGRAPH, MD_PARAGRAPH};
        char *md = md_from_html(html, strlen(html));
        md_node *doc = md_parse(md, strlen(md));
        int ok = 1, k = 0;
        for (const md_node *c = doc->first; c; c = c->next, k++)
            if (k >= (int)(sizeof want / sizeof want[0]) || c->type != want[k]) ok = 0;
        ok &= k == (int)(sizeof want / sizeof want[0]);
        const md_node *list = doc->first ? doc->first->next ? doc->first->next->next : NULL : NULL;
        ok &= list && list->type == MD_LIST && list->tight && list->last && list->last->last &&
              list->last->last->type == MD_LIST; /* "c" nested in "b" */
        const md_node *last = doc->last;
        ok &= last && last->first && last->first->next && last->first->next->type == MD_LINEBREAK;
        const md_node *quote = doc->first ? doc->first->next->next->next->next : NULL;
        ok &= quote && quote->type == MD_BLOCKQUOTE && quote->last && quote->last->type == MD_LIST;
        if (!ok) printf("FAIL: html2md round trip\n%s\n", md);
        count(ok);
        md_free(doc);
        free(md);
    }

    /* Hostile input never crashes and always gives a string. */
    {
        mdbuf deep;
        mdbuf_init(&deep);
        for (int i = 0; i < 3000; i++) mdbuf_puts(&deep, i % 3 == 0 ? "<div>" : i % 3 == 1 ? "<ul><li>" : "<b>");
        mdbuf_puts(&deep, "x");
        static const char *junk[] = {"<", "<a", "</", "<!--", "<![if x]>", "<p", "&", "&#x110000;", "<td>a",
                                     "<li>a<li>b", "</p></li></ul>", "<pre>", "<table><tr></tr></table>",
                                     "<a href>x</a>", "<img>", "<script>never closed", "<p style=\";;:;\">s"};
        int ok = 1;
        char *m = md_from_html(deep.data, deep.len);
        ok &= m && strstr(m, "x") != NULL;
        free(m);
        for (size_t i = 0; i < sizeof junk / sizeof junk[0]; i++) {
            m = md_from_html(junk[i], strlen(junk[i]));
            ok &= m != NULL;
            free(m);
        }
        m = md_from_html(NULL, 0);
        ok &= m && !*m;
        free(m);
        if (!ok) printf("FAIL: html2md hostile input\n");
        count(ok);
        mdbuf_free(&deep);
    }

    /* CF_HTML clipboard fragments */
    {
        static const char *cf1 = "Version:0.9\r\nStartHTML:0000000105\r\nEndHTML:0000000199\r\n"
                                 "StartFragment:0000000141\r\nEndFragment:0000000163\r\n<html><body>\r\n"
                                 "<!--StartFragment--><b>hi</b><!--EndFragment-->\r\n</body>\r\n</html>";
        static const char *cf2 = "Version:0.9\r\nStartFragment:0000000063\r\nEndFragment:0000000073\r\n<p>abc</p>";
        static const char *cf3 = "Version:0.9\r\n<html><BODY class=x><i>b</i></body></html>";
        static const char *cf4 = "Version:0.9\r\nStartHTML:-1\r\n<p>rest</p>";
        size_t n = 0;
        const char *f;
        int ok = 1;
        f = md_cf_html_fragment(cf1, strlen(cf1), &n);
        ok &= n == 9 && memcmp(f, "<b>hi</b>", 9) == 0;
        f = md_cf_html_fragment(cf2, strlen(cf2), &n);
        ok &= n == 10 && memcmp(f, "<p>abc</p>", 10) == 0;
        f = md_cf_html_fragment(cf3, strlen(cf3), &n);
        ok &= n == 8 && memcmp(f, "<i>b</i>", 8) == 0;
        f = md_cf_html_fragment(cf4, strlen(cf4), &n);
        ok &= n == 11 && memcmp(f, "<p>rest</p>", 11) == 0;
        f = md_cf_html_fragment("plain", 5, &n);
        ok &= f != NULL && n == 5;
        if (!ok) printf("FAIL: md_cf_html_fragment\n");
        count(ok);
    }
}

int main(void)
{
    size_t total = sizeof cases / sizeof cases[0] + 4, passed = 0;
    for (size_t i = 0; i + 4 < total; i++) passed += (size_t)run_case(&cases[i]);
    passed += (size_t)run_html_tests();
    passed += (size_t)run_writer_tests();
    passed += (size_t)run_marker_test();
    passed += (size_t)run_raw_test();
    run_table_tests();
    run_move_tests();
    run_html2md_tests();
    passed += g_passed;
    total += g_total;
    printf("%zu/%zu tests passed\n", passed, total);
    return passed == total ? 0 : 1;
}

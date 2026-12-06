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
#include "core/md_highlight.h"

#include <stdlib.h>
#include <time.h>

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
    /* YAML front matter: hidden in HTML */
    {"front matter", "---\ntitle: x\n---\n# H", "<h1 id=\"h\">H</h1>\n"},
    {"front matter dots", "---\na: b\n...\ntext", "<p>text</p>\n"},
    {"front matter empty", "---\n---\ntext", "<p>text</p>\n"},
    {"front matter crlf", "---\r\na: b\r\n---\r\nx\r\n", "<p>x</p>\n"},
    {"front matter bom", "\xEF\xBB\xBF---\na: b\n---\nx", "<p>x</p>\n"},
    {"front matter unclosed", "---\ntitle", "<hr />\n<p>title</p>\n"},
    {"front matter not first line", "text\n---\na: b\n---", "<h2 id=\"text\">text</h2>\n<h2 id=\"a-b\">a: b</h2>\n"},
    {"front matter after blank", "\n---\na\n---", "<hr />\n<h2 id=\"a\">a</h2>\n"},
    {"front matter dots do not open", "...\na\n...", "<p>...\na\n...</p>\n"},
    /* footnotes */
    {"footnote", "a[^1]\n\n[^1]: note",
     "<p>a<sup class=\"footnote-ref\"><a href=\"#fn-1\" id=\"fnref-1\">1</a></sup></p>\n"
     "<section class=\"footnotes\">\n<ol>\n<li id=\"fn-1\">\n<p>note <a href=\"#fnref-1\" class=\"footnote-backref\">"
     "\xE2\x86\xA9</a></p>\n</li>\n</ol>\n</section>\n"},
    {"footnote undefined", "a[^x] b [^] [^ y]", "<p>a[^x] b [^] [^ y]</p>\n"},
    {"footnote order", "b[^b] a[^a]\n\n[^a]: A\n[^b]: B",
     "<p>b<sup class=\"footnote-ref\"><a href=\"#fn-b\" id=\"fnref-b\">1</a></sup> a<sup class=\"footnote-ref\">"
     "<a href=\"#fn-a\" id=\"fnref-a\">2</a></sup></p>\n<section class=\"footnotes\">\n<ol>\n"
     "<li id=\"fn-b\">\n<p>B <a href=\"#fnref-b\" class=\"footnote-backref\">\xE2\x86\xA9</a></p>\n</li>\n"
     "<li id=\"fn-a\">\n<p>A <a href=\"#fnref-a\" class=\"footnote-backref\">\xE2\x86\xA9</a></p>\n</li>\n"
     "</ol>\n</section>\n"},
    {"footnote ids escaped", "r[^A<b\"]\n\n[^a<B\"]: n",
     "<p>r<sup class=\"footnote-ref\"><a href=\"#fn-a.3cb.22\" id=\"fnref-a.3cb.22\">1</a></sup></p>\n"
     "<section class=\"footnotes\">\n<ol>\n<li id=\"fn-a.3cb.22\">\n<p>n <a href=\"#fnref-a.3cb.22\" "
     "class=\"footnote-backref\">\xE2\x86\xA9</a></p>\n</li>\n</ol>\n</section>\n"},
    {"footnote repeated in table list quote", "| a |\n|---|\n| x[^1] |\n\n- i[^1]\n\n> q[^1]\n\n[^1]: n",
     "<table>\n<thead>\n<tr>\n<th>a</th>\n</tr>\n</thead>\n<tbody>\n<tr>\n<td>x<sup class=\"footnote-ref\">"
     "<a href=\"#fn-1\" id=\"fnref-1\">1</a></sup></td>\n</tr>\n</tbody>\n</table>\n"
     "<ul>\n<li>i<sup class=\"footnote-ref\"><a href=\"#fn-1\" id=\"fnref-1-2\">1</a></sup></li>\n</ul>\n"
     "<blockquote>\n<p>q<sup class=\"footnote-ref\"><a href=\"#fn-1\" id=\"fnref-1-3\">1</a></sup></p>\n</blockquote>\n"
     "<section class=\"footnotes\">\n<ol>\n<li id=\"fn-1\">\n<p>n <a href=\"#fnref-1\" class=\"footnote-backref\">"
     "\xE2\x86\xA9</a> <a href=\"#fnref-1-2\" class=\"footnote-backref\">\xE2\x86\xA9<sup>2</sup></a> "
     "<a href=\"#fnref-1-3\" class=\"footnote-backref\">\xE2\x86\xA9<sup>3</sup></a></p>\n</li>\n</ol>\n</section>\n"},
    {"footnote multi paragraph", "x[^n]\n\n[^n]: one\n    more\n\n    two\n\n        code\nafter",
     "<p>x<sup class=\"footnote-ref\"><a href=\"#fn-n\" id=\"fnref-n\">1</a></sup></p>\n<p>after</p>\n"
     "<section class=\"footnotes\">\n<ol>\n<li id=\"fn-n\">\n<p>one\nmore</p>\n<p>two</p>\n"
     "<pre><code>code\n</code></pre>\n<p><a href=\"#fnref-n\" class=\"footnote-backref\">\xE2\x86\xA9</a></p>\n"
     "</li>\n</ol>\n</section>\n"},
    {"footnote interrupts paragraph", "t[^1]\n[^1]: n\nlazy",
     "<p>t<sup class=\"footnote-ref\"><a href=\"#fn-1\" id=\"fnref-1\">1</a></sup></p>\n"
     "<section class=\"footnotes\">\n<ol>\n<li id=\"fn-1\">\n<p>n\nlazy <a href=\"#fnref-1\" "
     "class=\"footnote-backref\">\xE2\x86\xA9</a></p>\n</li>\n</ol>\n</section>\n"},
    {"footnote definition in quote", "> a[^q]\n>\n> [^q]: in quote",
     "<blockquote>\n<p>a<sup class=\"footnote-ref\"><a href=\"#fn-q\" id=\"fnref-q\">1</a></sup></p>\n</blockquote>\n"
     "<section class=\"footnotes\">\n<ol>\n<li id=\"fn-q\">\n<p>in quote <a href=\"#fnref-q\" "
     "class=\"footnote-backref\">\xE2\x86\xA9</a></p>\n</li>\n</ol>\n</section>\n"},
    {"footnote unreferenced", "text\n\n[^1]: never", "<p>text</p>\n"},
    {"footnote in code and escaped", "`[^1]` \\[^1]\n\n[^1]: n", "<p><code>[^1]</code> [^1]</p>\n"},
    {"footnote inside note", "a[^1]\n\n[^1]: see[^2]\n[^2]: deep",
     "<p>a<sup class=\"footnote-ref\"><a href=\"#fn-1\" id=\"fnref-1\">1</a></sup></p>\n"
     "<section class=\"footnotes\">\n<ol>\n<li id=\"fn-1\">\n<p>see<sup class=\"footnote-ref\"><a href=\"#fn-2\" "
     "id=\"fnref-2\">2</a></sup> <a href=\"#fnref-1\" class=\"footnote-backref\">\xE2\x86\xA9</a></p>\n</li>\n"
     "<li id=\"fn-2\">\n<p>deep <a href=\"#fnref-2\" class=\"footnote-backref\">\xE2\x86\xA9</a></p>\n</li>\n"
     "</ol>\n</section>\n"},
    {"footnote not a link", "[^1](http://x)\n\n[^1]: n",
     "<p><sup class=\"footnote-ref\"><a href=\"#fn-1\" id=\"fnref-1\">1</a></sup>(<a href=\"http://x\">http://x</a>)</p>\n"
     "<section class=\"footnotes\">\n<ol>\n<li id=\"fn-1\">\n<p>n <a href=\"#fnref-1\" "
     "class=\"footnote-backref\">\xE2\x86\xA9</a></p>\n</li>\n</ol>\n</section>\n"},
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

/* Footnote link addresses for collect_runs(), kept until the program ends. */
static const char *footnote_url(const char *label)
{
    static char store[16][64];
    static int next;
    mdbuf b;
    mdbuf_init(&b);
    md_footnote_link(label, strlen(label), &b);
    char *slot = store[next++ % 16];
    snprintf(slot, 64, "%s", b.data);
    mdbuf_free(&b);
    return slot;
}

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
        case MD_FOOTNOTE_REF: /* as the Read view gets it: its number, linked to the label */
            r->text = "1";
            r->len = 1;
            r->flags = flags | MD_RUN_LINK;
            r->url = footnote_url(c->info);
            out->n++;
            break;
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
    static const char *names[MD_TYPE_COUNT] = {
        "DOC", "P",  "H",  "QUOTE", "LIST", "LI", "CODEBLOCK", "HTML", "HR",   "TABLE", "TR",    "TD", "FM",
        "FN",  "T",  "SB", "BR",    "CODE", "EM", "STRONG",    "S",    "LINK", "IMG",   "HTMLI", "FNREF"};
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

/* ---- Front matter, footnotes, syntax highlighting ------------------------- */

static void run_front_matter_tests(void)
{
    /* the node: raw YAML, source lines */
    {
        const char *md = "---\ntitle: x\ntags: [a, b]\n---\n\n# H";
        md_node *doc = md_parse(md, strlen(md));
        const md_node *fm = doc->first;
        int ok = fm && fm->type == MD_FRONT_MATTER && fm->line == 0 && fm->end_line == 3 && fm->len == 22 &&
                 memcmp(fm->text, "title: x\ntags: [a, b]\n", 22) == 0;
        ok &= fm && fm->next && fm->next->type == MD_HEADING && fm->next->line == 5;
        int f = 1, l = 1, e = 0;
        ok &= md_block_span(doc, md, strlen(md), &f, &l, &e) && f == 0 && l == 3 && e == 5;
        if (!ok) printf("FAIL: front matter node\n");
        count(ok);
        md_free(doc);
    }
    /* CRLF and "..." closer keep line numbers */
    {
        const char *md = "---\r\na: 1\r\n...\r\npara\r\n";
        md_node *doc = md_parse(md, strlen(md));
        const md_node *fm = doc->first;
        int ok = fm && fm->type == MD_FRONT_MATTER && fm->end_line == 2 && fm->len == 5 && fm->next &&
                 fm->next->type == MD_PARAGRAPH && fm->next->line == 3;
        if (!ok) printf("FAIL: front matter crlf\n");
        count(ok);
        md_free(doc);
    }
    /* unclosed or not on the first line: no front matter */
    {
        static const char *no[] = {"---\na: b\n", "x\n---\na: b\n---\n", " ---\na\n---", "----\na\n----"};
        int ok = 1;
        for (size_t i = 0; i < sizeof no / sizeof no[0]; i++) {
            md_node *doc = md_parse(no[i], strlen(no[i]));
            for (const md_node *c = doc->first; c; c = c->next)
                if (c->type == MD_FRONT_MATTER) ok = 0;
            md_free(doc);
        }
        if (!ok) printf("FAIL: front matter false positive\n");
        count(ok);
    }
    /* key/value parsing */
    {
        const char *yaml = "title: \"Hello: \\\"world\\\"\"\n"
                           "single: 'it''s'\n"
                           "tags: [a, \"b, c\", 'd']\n"
                           "list:\n  - one\n  - \"two\"\n\n  - three\n"
                           "dash:\n- x\n- y\n"
                           "empty:\n"
                           "# a comment\n"
                           "num: 42 # trailing comment\n"
                           "text: |\n  line one\n  line two\n"
                           "folded: >\n  a\n  b\n"
                           "map:\n  k: v\n  k2: v2\n"
                           "not a pair\n"
                           "url: http://x.y/z\n"
                           "\"quoted key\": v\r\n";
        static const char *want[][2] = {
            {"title", "Hello: \"world\""}, {"single", "it's"}, {"tags", "a, b, c, d"}, {"list", "one, two, three"},
            {"dash", "x, y"}, {"empty", ""}, {"num", "42"}, {"text", "line one\nline two"}, {"folded", "a b"},
            {"map", "k: v, k2: v2"}, {"", "not a pair"}, {"url", "http://x.y/z"}, {"quoted key", "v"}};
        size_t n = 0;
        md_property *p = md_properties_parse(yaml, strlen(yaml), &n);
        int ok = n == sizeof want / sizeof want[0];
        for (size_t i = 0; ok && i < n; i++) {
            if (strcmp(p[i].key, want[i][0]) != 0 || strcmp(p[i].value, want[i][1]) != 0) {
                printf("  property %u: [%s] = [%s]\n", (unsigned)i, p[i].key, p[i].value);
                ok = 0;
            }
        }
        if (!ok) printf("FAIL: front matter properties (%u)\n", (unsigned)n);
        count(ok);
        md_properties_free(p, n);
        p = md_properties_parse("", 0, &n);
        ok = p == NULL && n == 0;
        md_properties_free(p, n);
        p = md_front_matter_properties(NULL, &n);
        ok &= p == NULL && n == 0;
        if (!ok) printf("FAIL: front matter properties empty\n");
        count(ok);
    }
    /* RTF: a properties box with one marker; hidden for printing */
    {
        const char *md = "---\ntitle: My {doc}\ntags: [x, y]\n---\n\npara";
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
        const char *k = strstr(rtf.data, "tags\\cell");
        int ok = strstr(rtf.data, "My \\{doc\\}\\cell") && k && strstr(k, "x, y\\cell") &&
                 strstr(rtf.data, "\\clcbpat9") && strstr(rtf.data, "\\fs18\\cf8 ");
        ok &= log.count == 2 && log.lines[0] == 0 && log.lines[1] == 5;
        mdbuf_free(&rtf);
        opt.hide_front_matter = 1;
        memset(&log, 0, sizeof log);
        mdbuf_init(&rtf);
        md_render_rtf(doc, &opt, &rtf);
        ok &= !strstr(rtf.data, "title") && strstr(rtf.data, "para") && log.count == 1 && log.lines[0] == 5;
        mdbuf_free(&rtf);
        /* raw region over the front matter */
        opt.hide_front_matter = 0;
        opt.raw_line = 0;
        opt.raw_end = 5;
        opt.raw_text = "---\ntitle: My {doc}\ntags: [x, y]\n---";
        opt.raw_len = strlen(opt.raw_text);
        memset(&log, 0, sizeof log);
        mdbuf_init(&rtf);
        md_render_rtf(doc, &opt, &rtf);
        const char *a = strstr(rtf.data, "\\u-8190?"), *b = strstr(rtf.data, "\\u-8189?");
        ok &= a && b && a < b && !strstr(rtf.data, "\\clcbpat9") && strstr(rtf.data, "tags: [x, y]\\par") &&
              log.count == 2 && log.lines[0] == 0 && log.lines[1] == 5;
        if (!ok) printf("FAIL: front matter RTF\n%s\n", rtf.data);
        count(ok);
        mdbuf_free(&rtf);
        md_free(doc);
    }
    /* md_move_block keeps working next to front matter */
    {
        const char *md = "---\na: b\n---\none\n\ntwo";
        int nl = -1;
        char *r = md_move_block(md, strlen(md), 5, -1, &nl);
        int ok = r && strcmp(r, "---\na: b\n---\ntwo\n\none") == 0 && nl == 3;
        if (!ok) printf("FAIL: move next to front matter: %s\n", r ? r : "(null)");
        count(ok);
        free(r);
    }
}

typedef struct node_log {
    md_type types[16];
    int lines[16], ends[16];
    int count;
} node_log;

static void log_node(void *user, const md_node *n)
{
    node_log *m = (node_log *)user;
    if (m->count < 16) {
        m->types[m->count] = n->type;
        m->lines[m->count] = n->line;
        m->ends[m->count] = n->end_line;
    }
    m->count++;
}

static void log_node_marker(void *user, int line)
{
    (void)user;
    (void)line;
}

static void run_footnote_tests(void)
{
    /* tree: numbers, reference counts, chain, lines */
    {
        const char *md = "a[^x] b[^y] c[^X]\n\n[^y]: Y\n\n[^x]: X1\n    X2\n\n    X3\n\n[^z]: unused\n[^x]: duplicate";
        md_node *doc = md_parse(md, strlen(md));
        const md_node *p = doc->first;
        const md_node *dy = p ? p->next : NULL;
        const md_node *dx = dy ? dy->next : NULL;
        const md_node *dz = dx ? dx->next : NULL;
        const md_node *dup = dz ? dz->next : NULL;
        int ok = p && dy && dx && dz && dup && !dup->next;
        ok = ok && dy->type == MD_FOOTNOTE_DEF && dy->line == 2 && dy->end_line == 2 && dy->start == 2 && dy->level == 1;
        ok = ok && dx->line == 4 && dx->end_line == 7 && dx->start == 1 && dx->level == 2 && strcmp(dx->info, "x") == 0;
        ok = ok && dx->first && dx->first->type == MD_PARAGRAPH && dx->first->line == 4 && dx->first->end_line == 5 &&
             dx->last->type == MD_PARAGRAPH && dx->last->line == 7;
        ok = ok && dz->start == 0 && dz->line == 9 && dup->start == 0 && dup->line == 10 && dup->first &&
             dup->first->first && dup->first->first->type == MD_TEXT; /* inlines parsed too */
        ok = ok && doc->note == dx && dx->note == dy && dy->note == NULL;
        /* references */
        const md_node *r1 = NULL, *r2 = NULL, *r3 = NULL;
        for (const md_node *c = p ? p->first : NULL; c; c = c->next)
            if (c->type == MD_FOOTNOTE_REF) {
                if (!r1) r1 = c;
                else if (!r2) r2 = c;
                else r3 = c;
            }
        ok = ok && r1 && r2 && r3 && r1->start == 1 && r1->level == 1 && r1->note == dx && r2->start == 2 &&
             r2->note == dy && r3->start == 1 && r3->level == 2 && strcmp(r3->info, "X") == 0 && !r1->first;
        /* md_block_span: a definition with its continuation is one block */
        int f = 5, l = 5, e = 0;
        ok &= md_block_span(doc, md, strlen(md), &f, &l, &e) && f == 4 && l == 7 && e == 9;
        if (!ok) printf("FAIL: footnote tree\n");
        count(ok);

        /* RTF: superscript links, notes at the end with one marker each */
        md_rtf_options opt;
        md_rtf_default_options(&opt, 0);
        node_log nl;
        memset(&nl, 0, sizeof nl);
        opt.block_marker = log_node_marker;
        opt.block_node = log_node;
        opt.user = &nl;
        mdbuf rtf;
        mdbuf_init(&rtf);
        md_render_rtf(doc, &opt, &rtf);
        const char *ref = strstr(rtf.data, "{\\field{\\*\\fldinst{HYPERLINK \"#domdly-footnote:x\"}}{\\fldrslt{\\super\\cf3 1}}}");
        const char *n1 = strstr(rtf.data, "1.\\tab X1");
        const char *n2 = strstr(rtf.data, "2.\\tab Y");
        ok = ref && strstr(rtf.data, "HYPERLINK \"#domdly-footnote:X\"") && n1 && n2 && ref < n1 && n1 < n2 &&
             strstr(rtf.data, "X3") && !strstr(rtf.data, "unused") && !strstr(rtf.data, "duplicate") &&
             strstr(rtf.data, "\\fs18");
        int hidden = 0;
        for (const char *q = rtf.data; (q = strstr(q, "{\\v\\u-8191?}")) != NULL; q++) hidden++;
        ok &= nl.count == 3 && hidden == 3 && nl.types[0] == MD_PARAGRAPH && nl.types[1] == MD_FOOTNOTE_DEF &&
              nl.lines[1] == 4 && nl.ends[1] == 7 && nl.types[2] == MD_FOOTNOTE_DEF && nl.lines[2] == 2;
        if (!ok) printf("FAIL: footnote RTF (%d markers)\n%s\n", nl.count, rtf.data);
        count(ok);
        mdbuf_free(&rtf);

        /* raw region over one definition: shown among the notes */
        opt.raw_line = 2;
        opt.raw_end = 4;
        opt.raw_text = "[^y]: Y";
        opt.raw_len = strlen(opt.raw_text);
        memset(&nl, 0, sizeof nl);
        mdbuf_init(&rtf);
        md_render_rtf(doc, &opt, &rtf);
        const char *a = strstr(rtf.data, "\\u-8190?"), *b = strstr(rtf.data, "\\u-8189?");
        n1 = strstr(rtf.data, "1.\\tab X1");
        ok = a && b && n1 && n1 < a && a < b && strstr(rtf.data, "[^y]: Y\\par") && !strstr(rtf.data, "2.\\tab");
        if (!ok) printf("FAIL: footnote raw region\n%s\n", rtf.data);
        count(ok);
        mdbuf_free(&rtf);

        /* raw region over the paragraph: in place, notes still at the end */
        opt.raw_line = 0;
        opt.raw_end = 2;
        opt.raw_text = "a[^x] b[^y] c[^X]";
        opt.raw_len = strlen(opt.raw_text);
        mdbuf_init(&rtf);
        md_render_rtf(doc, &opt, &rtf);
        a = strstr(rtf.data, "\\u-8190?");
        n1 = strstr(rtf.data, "1.\\tab X1");
        ok = a && n1 && a < n1 && strstr(rtf.data, "2.\\tab Y");
        if (!ok) printf("FAIL: footnote raw paragraph\n");
        count(ok);
        mdbuf_free(&rtf);
        md_free(doc);
    }

    /* md_write: a footnote link run comes back as [^label] */
    {
        mdbuf url;
        mdbuf_init(&url);
        md_footnote_link("a%b\xC3\xBC\"", 6, &url);
        mdbuf lab;
        mdbuf_init(&lab);
        int ok = url.data && strcmp(url.data, "#domdly-footnote:a%25b%C3%BC%22") == 0 &&
                 md_footnote_link_label(url.data, &lab) && lab.len == 6 && memcmp(lab.data, "a%b\xC3\xBC\"", 6) == 0 &&
                 !md_footnote_link_label("#other", &lab);
        mdbuf_free(&lab);
        md_run r[5] = {{"see", 3, MD_RUN_BOLD, NULL},
                       {"1", 1, MD_RUN_BOLD | MD_RUN_LINK, url.data},
                       {" and ", 5, 0, NULL},
                       {"2", 1, MD_RUN_FOOTNOTE, "n2"},
                       {" [^3] typed", 11, 0, NULL}};
        mdbuf o;
        mdbuf_init(&o);
        md_write_inline(r, 5, 0, NULL, 1, &o);
        ok &= o.data && strcmp(o.data, "**see[^a%bü\"]** and [^n2] \\[^3\\] typed") == 0;
        if (!ok) printf("FAIL: writer footnotes: %s\n", o.data ? o.data : "");
        count(ok);
        mdbuf_free(&o);
        mdbuf_free(&url);
    }
    /* round trip through runs */
    {
        static const char *inputs[] = {"Text[^n] and **bold[^n]** end", "*it[^Note]* [link](u)[^n] `[^n]`",
                                       "[^n] at the start, \\[^n] escaped"};
        int ok = 1;
        for (size_t t = 0; t < sizeof inputs / sizeof inputs[0]; t++) {
            mdbuf src, md, a, b;
            mdbuf_init(&src);
            mdbuf_init(&md);
            mdbuf_init(&a);
            mdbuf_init(&b);
            mdbuf_printf(&src, "%s\n\n[^n]: one\n[^note]: two", inputs[t]);
            md_node *doc = md_parse(src.data, src.len);
            run_list runs;
            runs.n = 0;
            collect_runs(doc->first, 0, NULL, &runs);
            md_write_inline(runs.v, runs.n, 0, NULL, 1, &md);
            mdbuf_puts(&md, "\n\n[^n]: one\n[^note]: two");
            html_of(src.data, &a);
            html_of(md.data, &b);
            if (strcmp(a.data, b.data) != 0) {
                printf("FAIL: footnote round trip\n  in:  %s\n  out: %s\n", src.data, md.data);
                ok = 0;
            }
            md_free(doc);
            mdbuf_free(&src);
            mdbuf_free(&md);
            mdbuf_free(&a);
            mdbuf_free(&b);
        }
        count(ok);
    }
    /* html2md keeps working, md_move_block moves a definition as a block */
    {
        const char *md = "a[^1]\n\n[^1]: one\n    two\n\nlast";
        int nl = -1;
        char *r = md_move_block(md, strlen(md), 3, 1, &nl);
        int ok = r && strcmp(r, "a[^1]\n\nlast\n\n[^1]: one\n    two") == 0 && nl == 4;
        if (!ok) printf("FAIL: move footnote definition: %s\n", r ? r : "(null)");
        count(ok);
        free(r);
    }
}

static const char *const hl_names[MD_HL_COUNT] = {
    "HM", "H", "SETEXT", "EM", "STRONG", "STRIKE", "CODE", "FENCE", "CB", "QM", "LM", "TASK",
    "LT", "LU", "IMG", "FNREF", "FNDEF", "FM", "FMKEY", "HTML", "HR", "PIPE", "ESC"};

typedef struct hl_log {
    mdbuf out;
    const char *text;
    size_t last_start, last_len;
    int sorted, breaks, count;
} hl_log;

static void hl_collect(void *user, const md_hl_span *s)
{
    hl_log *L = (hl_log *)user;
    if (L->count && (s->start < L->last_start || (s->start == L->last_start && s->len > L->last_len))) L->sorted = 0;
    for (size_t i = 0; i < s->len; i++)
        if (L->text[s->start + i] == '\n' || L->text[s->start + i] == '\r') L->breaks = 1;
    if (!s->len) L->breaks = 1;
    L->last_start = s->start;
    L->last_len = s->len;
    L->count++;
    if (L->out.len) mdbuf_putc(&L->out, ' ');
    mdbuf_puts(&L->out, hl_names[s->kind]);
    if (s->level) mdbuf_printf(&L->out, "%d", s->level);
    mdbuf_putc(&L->out, ':');
    mdbuf_put(&L->out, L->text + s->start, s->len);
}

static char *hl_string(const char *text, int first, int end, int *well_formed)
{
    hl_log L;
    memset(&L, 0, sizeof L);
    mdbuf_init(&L.out);
    L.text = text;
    L.sorted = 1;
    md_highlight_lines(text, strlen(text), first, end, hl_collect, &L);
    if (well_formed) *well_formed = L.sorted && !L.breaks;
    if (!L.out.data) mdbuf_puts(&L.out, "");
    return mdbuf_detach(&L.out);
}

static void run_highlight_tests(void)
{
    static const char *hl_cases[][2] = {
        {"# Title *x*\n\nSub\n---", "HM1:# H1:Title *x* EM:*x* H2:Sub SETEXT2:---"},
        {"## Closed ##", "HM2:## H2:Closed HM2:##"},
        {"a **b** _c_ ~~d~~ `e` \\*", "STRONG:**b** EM:_c_ STRIKE:~~d~~ CODE:`e` ESC:\\*"},
        {"*a\nb*", "EM:*a EM:b*"},
        {"> *q\n> r*", "QM:> EM:*q EM:> r* QM:>"},
        {"- [ ] task\n- [x] done\n1. one", "LM:- TASK:[ ] LM:- TASK:[x] LM:1."},
        {"[t](http://u \"T\") ![i](p.png) <https://a.b> www.x.org <b>",
         "LT:[t] LU:(http://u \"T\") IMG:![i](p.png) LU:<https://a.b> LU:www.x.org HTML:<b>"},
        {"[r][ref]\n\n[ref]: http://x \"t\"", "LT:[r] LU:[ref] LT:[ref] LU:http://x"},
        {"x[^1]\n\n[^1]: note *n*\n    more", "FNREF:[^1] FNDEF:[^1]: EM:*n*"},
        {"```c\nint *a*;\n\n```\nafter *x*", "FENCE:```c CB:int *a*; FENCE:``` EM:*x*"},
        {"~~~\nopen\n# not heading", "FENCE:~~~ CB:open CB:# not heading"},
        {"    code *x*\n\npara", "CB:code *x*"},
        {"para\n    lazy *x*", "EM:*x*"},
        {"---\ntitle: x\nlist:\n  - a\n---\n# H", "FM:--- FM:title: x FMKEY:title: FM:list: FMKEY:list: FM:  - a FM:--- HM1:# H1:H"},
        {"---\nno: close", "HR:--- "},
        {"text\n---\nkey: v\n---", "H2:text SETEXT2:--- H2:key: v SETEXT2:---"},
        {"***\n- - -", "HR:*** HR:- - -"},
        {"| a | *b* |\n|---|:-:|\n| `c|` | d |\n\nnot | table", "PIPE:| PIPE:| EM:*b* PIPE:| PIPE:|---|:-:| PIPE:| PIPE:| PIPE:| PIPE:|"},
        {"<div>\n*x*\n</div>\n\n*y*", "HTML:<div> HTML:*x* HTML:</div> EM:*y*"},
        {"<!-- a\n\nb -->\n*z*", "HTML:<!-- a HTML:b --> EM:*z*"},
        {"- item\n\n  ```\n  code\n  ```\n- next", "LM:- FENCE:``` CB:code FENCE:``` LM:-"},
        {"> ```\n> code\n> ```\nout", "QM:> FENCE:``` QM:> CB:code QM:> FENCE:```"},
        {"a\r\n# h\r\n\r\n*e*\r\n", "HM1:# H1:h EM:*e*"},
        {"***strong em***", "EM:***strong em*** STRONG:**strong em**"},
        {"`unclosed and *em*", "EM:*em*"},
        /* ordered list items after the first (regression) */
        {"1. first\n2. second\n3. *third*", "LM:1. LM:2. LM:3. EM:*third*"},
        {"1) a\n2) b", "LM:1) LM:2)"},
        {"1. a\n\n2. b\n\n10. c", "LM:1. LM:2. LM:10."},
        {"1. a\n   1. x\n   2. y\n2. b", "LM:1. LM:1. LM:2. LM:2."},
        {"- a\n  1. nested\n  2. more", "LM:- LM:1. LM:2."},
        {"- a\n  2. is text, as in markdown.c", "LM:-"}, /* only "1." interrupts a paragraph */
        {"> 1. a\n> 2. b", "QM:> LM:1. QM:> LM:2."},
        {"- [ ] a\n- [x] b\n3. c", "LM:- TASK:[ ] LM:- TASK:[x] LM:3."},
        {"text\n2. not a list", ""},
    };
    int ok = 1;
    for (size_t i = 0; i < sizeof hl_cases / sizeof hl_cases[0]; i++) {
        int wf = 0;
        char *got = hl_string(hl_cases[i][0], 0, -1, &wf);
        /* trailing blanks in the expectation stand for nothing */
        size_t wl = strlen(hl_cases[i][1]);
        while (wl && hl_cases[i][1][wl - 1] == ' ') wl--;
        if (strlen(got) != wl || memcmp(got, hl_cases[i][1], wl) != 0 || !wf) {
            printf("FAIL: highlight %u%s\n  in:   %s\n  want: %.*s\n  got:  %s\n", (unsigned)i,
                   wf ? "" : " (order or line break)", hl_cases[i][0], (int)wl, hl_cases[i][1], got);
            ok = 0;
        }
        free(got);
    }
    count(ok);

    /* a line range gives the spans of those lines only, with the right state */
    {
        const char *md = "# A\n```\ncode\n# in fence\n```\n*e* and\n*f*\n\n## B";
        char *r1 = hl_string(md, 3, 4, NULL);
        char *r2 = hl_string(md, 6, 7, NULL);
        char *r3 = hl_string(md, 8, -1, NULL);
        char *r4 = hl_string(md, 20, -1, NULL);
        int rok = strcmp(r1, "CB:# in fence") == 0 && strcmp(r2, "EM:*f*") == 0 && strcmp(r3, "HM2:## H2:B") == 0 &&
                  strcmp(r4, "") == 0;
        /* a range starting at the second item of an ordered list */
        const char *ol = "1. first\n2. second\n3. third\n\n> 1. a\n> 2. b";
        char *r5 = hl_string(ol, 1, 2, NULL);
        char *r6 = hl_string(ol, 1, -1, NULL);
        char *r7 = hl_string(ol, 5, -1, NULL);
        rok &= strcmp(r5, "LM:2.") == 0 && strcmp(r6, "LM:2. LM:3. QM:> LM:1. QM:> LM:2.") == 0 &&
               strcmp(r7, "QM:> LM:2.") == 0;
        if (!rok) printf("  ordered ranges: [%s] [%s] [%s]\n", r5, r6, r7);
        free(r5);
        free(r6);
        free(r7);
        if (!rok) printf("FAIL: highlight range: [%s] [%s] [%s] [%s]\n", r1, r2, r3, r4);
        count(rok);
        free(r1);
        free(r2);
        free(r3);
        free(r4);
    }

    /* robustness: every prefix of a tricky document and some noise */
    {
        const char *md = "---\na: [b\n---\n> - [x] *a `b` [c](d \"e\") ![f](g) <h> \\\n> ```\n| x |\n|--|\n"
                         "[^1]: y\n    z\n<!-- q\n\n# [^]: ~~s~~ **t*u_v__ ***\r\n\r\n    code\n\t- tab\n";
        int rob = 1;
        size_t n = strlen(md);
        for (size_t k = 0; k <= n && rob; k++) {
            char *cut = (char *)malloc(k + 1);
            memcpy(cut, md, k);
            cut[k] = 0;
            int wf = 0;
            char *got = hl_string(cut, 0, -1, &wf);
            if (!wf) {
                printf("FAIL: highlight prefix %u: %s\n", (unsigned)k, got);
                rob = 0;
            }
            free(got);
            free(cut);
        }
        unsigned seed = 12345;
        char noise[4096];
        for (int round = 0; round < 50 && rob; round++) {
            static const char alphabet[] = "*_~`[]()!<>#-+|\\:^ \n\r\tab1.x";
            for (size_t i = 0; i + 1 < sizeof noise; i++) {
                seed = seed * 1103515245u + 12345u;
                noise[i] = alphabet[(seed >> 16) % (sizeof alphabet - 1)];
            }
            noise[sizeof noise - 1] = 0;
            int wf = 0;
            char *got = hl_string(noise, 0, -1, &wf);
            if (!wf) {
                printf("FAIL: highlight noise round %d\n", round);
                rob = 0;
            }
            free(got);
        }
        size_t cnt = 0;
        md_hl_span *all = md_highlight_spans("# x", 3, &cnt);
        rob &= all && cnt == 2 && all[0].kind == MD_HL_HEADING_MARK && all[1].kind == MD_HL_HEADING && all[1].level == 1;
        free(all);
        all = md_highlight_spans("", 0, &cnt);
        rob &= !all && cnt == 0;
        if (!rob) printf("FAIL: highlight robustness\n");
        count(rob);
    }
}

static void count_span(void *user, const md_hl_span *s)
{
    (void)s;
    (*(size_t *)user)++;
}

/* Timing only (never fails): a full highlight and a full parse of ~1 MB. */
static void run_highlight_timing(void)
{
    static const char *chunk =
        "# Heading with *emphasis* and `code`\n\n"
        "A paragraph with **strong**, _em_, ~~strike~~, a [link](https://example.com \"t\"), an image\n"
        "![alt](pic.png), a footnote[^1], <kbd>html</kbd> and \\*escapes\\* over two lines.\n\n"
        "> A quote with *style*\n> - and a list\n\n"
        "- item one\n- [ ] task two\n  continued\n1. ordered\n\n"
        "| a | b |\n|---|:-:|\n| `x` | **y** |\n\n"
        "```c\nint main(void) { return *p; }\n```\n\n"
        "    indented code\n\n---\n\n[^1]: The note text.\n\n";
    mdbuf doc;
    mdbuf_init(&doc);
    while (doc.len < 1024 * 1024) mdbuf_puts(&doc, chunk);
    size_t spans = 0;
    clock_t t0 = clock();
    md_highlight(doc.data, doc.len, count_span, &spans);
    clock_t t1 = clock();
    md_node *tree = md_parse(doc.data, doc.len);
    clock_t t2 = clock();
    md_free(tree);
    printf("timing: highlight %.0f KB in %.1f ms (%u spans), md_parse %.1f ms\n", doc.len / 1024.0,
           (double)(t1 - t0) * 1000.0 / CLOCKS_PER_SEC, (unsigned)spans, (double)(t2 - t1) * 1000.0 / CLOCKS_PER_SEC);
    mdbuf_free(&doc);

    /* hostile paragraphs (one long line each) must stay fast as well */
    static const char *const bad[] = {"[a](", "*a ", "a* ", "`a ``", "<a ", "[^x", "![", "_a_b ", ")"};
    double worst = 0;
    for (size_t k = 0; k < sizeof bad / sizeof bad[0]; k++) {
        mdbuf_init(&doc);
        if (k == sizeof bad / sizeof bad[0] - 1) mdbuf_puts(&doc, "http://x");
        while (doc.len < 256 * 1024) mdbuf_puts(&doc, bad[k]);
        spans = 0;
        t0 = clock();
        md_highlight(doc.data, doc.len, count_span, &spans);
        double ms = (double)(clock() - t0) * 1000.0 / CLOCKS_PER_SEC;
        if (ms > worst) worst = ms;
        mdbuf_free(&doc);
    }
    printf("timing: worst hostile 256 KB line highlighted in %.1f ms\n", worst);
}

/* ---- Embedded pictures: md_base64, md_image_mime, read_image ---------------- */

static void embed_check(int ok, const char *name)
{
    count(ok);
    if (!ok) printf("FAIL embed: %s\n", name);
}

static int fake_reads;

/* A fake file system: "/doc/a.png" is a PNG, "/doc/b.jpg" a JPEG, "/doc/c.svg"
 * an SVG, "/doc/t.txt" text; anything else is missing. */
static int fake_read(void *ctx, const char *path, mdbuf *out)
{
    (void)ctx;
    fake_reads++;
    if (!strcmp(path, "/doc/a.png") || !strcmp(path, "/abs/a.png") || !strcmp(path, "C:/pics/a.png")) {
        mdbuf_put(out, "\x89PNG\r\n\x1A\n\0\0", 10);
        return 1;
    }
    if (!strcmp(path, "/doc/my pic.png")) {
        mdbuf_put(out, "\x89PNG\r\n\x1A\nzz", 10);
        return 1;
    }
    if (!strcmp(path, "/doc/b.jpg")) {
        mdbuf_put(out, "\xFF\xD8\xFF\xE0", 4);
        return 1;
    }
    if (!strcmp(path, "/doc/c.svg")) {
        mdbuf_puts(out, "<?xml version=\"1.0\"?>\n<svg xmlns=\"http://www.w3.org/2000/svg\"/>");
        return 1;
    }
    if (!strcmp(path, "/doc/t.txt")) {
        mdbuf_puts(out, "hello");
        return 1;
    }
    return 0;
}

static char *embed_html(const char *md, const char *base)
{
    md_html_options opt;
    memset(&opt, 0, sizeof opt);
    opt.read_image = fake_read;
    opt.base_dir = base;
    md_node *doc = md_parse(md, strlen(md));
    mdbuf out;
    mdbuf_init(&out);
    md_render_html_ex(doc, &opt, &out);
    md_free(doc);
    return mdbuf_detach(&out);
}

static void run_embed_tests(void)
{
    /* RFC 4648 section 10 */
    static const char *const in[] = {"", "f", "fo", "foo", "foob", "fooba", "foobar"};
    static const char *const want[] = {"", "Zg==", "Zm8=", "Zm9v", "Zm9vYg==", "Zm9vYmE=", "Zm9vYmFy"};
    for (int i = 0; i < 7; i++) {
        mdbuf b;
        mdbuf_init(&b);
        md_base64((const unsigned char *)in[i], strlen(in[i]), &b);
        embed_check(same_str(b.data ? b.data : "", want[i]), want[i]);
        mdbuf_free(&b);
    }
    {
        mdbuf b;
        mdbuf_init(&b);
        md_base64((const unsigned char *)"\xFF\xFE\x00", 3, &b);
        embed_check(same_str(b.data, "//4A"), "base64 high bytes");
        mdbuf_free(&b);
    }

    struct {
        const char *data;
        size_t len;
        const char *mime;
    } sniff[] = {
        {"\x89PNG\r\n\x1A\n....", 12, "image/png"},
        {"\xFF\xD8\xFF\xDB", 4, "image/jpeg"},
        {"GIF89a..", 8, "image/gif"},
        {"GIF87a..", 8, "image/gif"},
        {"RIFF\x10\0\0\0WEBPVP8 ", 16, "image/webp"},
        {"BM\x36\0\0\0\0\0\0\0\x36\0\0\0\x28\0\0\0\x01\0\0\0\x01\0\0\0", 26, "image/bmp"},
        {"\0\0\1\0\1\0", 6, "image/x-icon"},
        {"<svg xmlns=\"http://www.w3.org/2000/svg\"></svg>", 0, "image/svg+xml"},
        {"\xEF\xBB\xBF<?xml version=\"1.0\"?>\n<!-- c -->\n<!DOCTYPE svg>\n<SVG>", 0, "image/svg+xml"},
        {"<?xml version=\"1.0\"?><html>", 0, NULL},
        {"<svgx>", 0, NULL},
        {"\x89PNG", 4, NULL},
        {"hello world", 0, NULL},
        {"BM", 2, NULL},
        {"", 0, NULL},
    };
    for (size_t i = 0; i < sizeof sniff / sizeof sniff[0]; i++) {
        size_t n = sniff[i].len ? sniff[i].len : strlen(sniff[i].data);
        const char *m = md_image_mime((const unsigned char *)sniff[i].data, n);
        embed_check(same_str(m, sniff[i].mime), sniff[i].mime ? sniff[i].mime : "sniff none");
    }

    /* local path rules */
    struct {
        const char *url, *base, *path;
    } paths[] = {
        {"pics/a.png", "/doc", "/doc/pics/a.png"},
        {"./a.png", "/doc/", "/doc/a.png"},
        {"my%20pic.png", "/doc", "/doc/my pic.png"},
        {"/abs/a.png", "/doc", "/abs/a.png"},
        {"C:/pics/a.png", NULL, "C:/pics/a.png"},
        {"C:\\pics\\a.png", "/doc", "C:\\pics\\a.png"},
        {"file:///home/u/a.png", NULL, "/home/u/a.png"},
        {"file:///C:/x/a%20b.png", NULL, "C:/x/a b.png"},
        {"file://localhost/srv/a.png", NULL, "/srv/a.png"},
        {"file://server/share/a.png", NULL, "//server/share/a.png"},
        {"https://example.com/a.png", "/doc", NULL},
        {"http://example.com/a.png", "/doc", NULL},
        {"//example.com/a.png", "/doc", NULL},
        {"data:image/png;base64,AAAA", "/doc", NULL},
        {"javascript:alert(1)", "/doc", NULL},
        {"a.png", NULL, NULL},
        {"a%00.png", "/doc", NULL},
        {"", "/doc", NULL},
    };
    for (size_t i = 0; i < sizeof paths / sizeof paths[0]; i++) {
        mdbuf b;
        mdbuf_init(&b);
        int ok = md_image_local_path(paths[i].url, paths[i].base, &b);
        embed_check(paths[i].path ? ok && same_str(b.data, paths[i].path) : !ok && b.len == 0, paths[i].url);
        mdbuf_free(&b);
    }

    char *h;
    h = embed_html("![a](a.png) ![b](b.jpg) ![c](c.svg)", "/doc");
    embed_check(strstr(h, "<img src=\"data:image/png;base64,iVBORw0KGgoAAA==\" alt=\"a\" />") != NULL, "md png");
    embed_check(strstr(h, "<img src=\"data:image/jpeg;base64,/9j/4A==\" alt=\"b\" />") != NULL, "md jpeg");
    embed_check(strstr(h, "src=\"data:image/svg+xml;base64,") != NULL, "md svg");
    free(h);
    h = embed_html("![w](https://example.com/w.png) ![m](missing.png) ![t](t.txt) ![j](javascript:alert(1))",
                   "/doc");
    embed_check(strstr(h, "src=\"https://example.com/w.png\"") != NULL, "remote untouched");
    embed_check(strstr(h, "src=\"missing.png\"") != NULL, "missing kept");
    embed_check(strstr(h, "src=\"t.txt\"") != NULL, "unknown type kept");
    embed_check(strstr(h, "<img src=\"\" alt=\"j\" />") != NULL, "unsafe still rejected");
    embed_check(strstr(h, "data:") == NULL, "nothing embedded");
    free(h);
    /* an svg data: URL written in the document stays rejected */
    h = embed_html("![s](data:image/svg+xml;base64,PHN2Zz4=)", "/doc");
    embed_check(strstr(h, "<img src=\"\"") != NULL, "written svg data url rejected");
    free(h);
    /* file: URLs are embedded, but kept empty (unsafe) when they cannot be */
    h = embed_html("![f](file:///abs/a.png) ![g](file:///nope.png)", NULL);
    embed_check(strstr(h, "<img src=\"data:image/png;base64,") != NULL, "file url embedded");
    embed_check(strstr(h, "<img src=\"\" alt=\"g\"") != NULL, "missing file url empty");
    free(h);
    /* relative paths without a base folder keep their path, and no read */
    fake_reads = 0;
    h = embed_html("![a](a.png) ![r](https://x.y/r.png)", NULL);
    embed_check(strstr(h, "src=\"a.png\"") != NULL && fake_reads == 0, "no base no read");
    free(h);
    h = embed_html("![p](my%20pic.png)", "/doc");
    embed_check(strstr(h, "src=\"data:image/png;base64,") != NULL, "percent decoded");
    free(h);
    /* inline and block HTML */
    h = embed_html("<p align=\"center\"><img src=\"a.png\" width=\"80\"></p>\n\nx <img alt='q' SRC=b.jpg /> "
                   "<img src=\"https://x.y/r.png\"> <img src='gone.png'>",
                   "/doc");
    embed_check(strstr(h, "<img src=\"data:image/png;base64,iVBORw0KGgoAAA==\" width=\"80\">") != NULL,
                "html block img");
    embed_check(strstr(h, "<img alt='q' src=\"data:image/jpeg;base64,/9j/4A==\" />") != NULL, "inline img");
    embed_check(strstr(h, "<img src=\"https://x.y/r.png\">") != NULL, "html remote untouched");
    embed_check(strstr(h, "<img src='gone.png'>") != NULL, "html missing kept");
    free(h);
    /* without a reader everything is as before */
    {
        md_node *doc = md_parse("![a](a.png) <img src=\"a.png\">", 29);
        mdbuf a, b;
        mdbuf_init(&a);
        mdbuf_init(&b);
        md_render_html(doc, &a);
        md_render_html_ex(doc, NULL, &b);
        embed_check(same_str(a.data, b.data) && strstr(a.data, "data:") == NULL, "no reader");
        mdbuf_free(&a);
        mdbuf_free(&b);
        md_free(doc);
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
    run_front_matter_tests();
    run_footnote_tests();
    run_highlight_tests();
    run_highlight_timing();
    run_embed_tests();
    passed += g_passed;
    total += g_total;
    printf("%zu/%zu tests passed\n", passed, total);
    return passed == total ? 0 : 1;
}

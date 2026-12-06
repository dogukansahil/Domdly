/*
 * Domdly - a lightweight Markdown reader and editor
 * Copyright (C) 2026 Dogukan Sahil and Domdly contributors
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "render_html.h"

#include <string.h>

static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

static int starts_with_ci(const char *s, const char *prefix)
{
    while (*prefix) {
        if (lower((unsigned char)*s) != *prefix) return 0;
        s++;
        prefix++;
    }
    return 1;
}

int md_url_is_safe(const char *url, int is_image)
{
    const char *p = url;
    while (*p == ' ' || *p == '\t') p++;
    if (starts_with_ci(p, "javascript:") || starts_with_ci(p, "vbscript:") || starts_with_ci(p, "file:"))
        return 0;
    if (starts_with_ci(p, "data:")) {
        if (!is_image) return 0;
        return starts_with_ci(p, "data:image/png") || starts_with_ci(p, "data:image/gif") ||
               starts_with_ci(p, "data:image/jpeg") || starts_with_ci(p, "data:image/webp");
    }
    return 1;
}

static void esc(mdbuf *o, const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        switch (c) {
        case '&': mdbuf_puts(o, "&amp;"); break;
        case '<': mdbuf_puts(o, "&lt;"); break;
        case '>': mdbuf_puts(o, "&gt;"); break;
        case '"': mdbuf_puts(o, "&quot;"); break;
        default: mdbuf_putc(o, c); break;
        }
    }
}

static void esc_url(mdbuf *o, const char *url)
{
    static const char hex[] = "0123456789ABCDEF";
    for (const unsigned char *p = (const unsigned char *)url; *p; p++) {
        unsigned char c = *p;
        if (c == '&') mdbuf_puts(o, "&amp;");
        else if (c == '"') mdbuf_puts(o, "%22");
        else if (c == '<') mdbuf_puts(o, "%3C");
        else if (c == '>') mdbuf_puts(o, "%3E");
        else if (c <= ' ' || c == '\\' || c == '`' || c >= 0x7F) {
            mdbuf_putc(o, '%');
            mdbuf_putc(o, hex[c >> 4]);
            mdbuf_putc(o, hex[c & 15]);
        } else {
            mdbuf_putc(o, (char)c);
        }
    }
}

/* ---- embedded pictures ------------------------------------------------ */

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    c = lower(c);
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

/* "scheme:" with at least two characters, so "C:/x" is a drive letter */
static int has_scheme(const char *u)
{
    const char *c = u;
    if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z'))) return 0;
    while ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '+' ||
           *c == '-' || *c == '.')
        c++;
    return *c == ':' && c - u > 1;
}

static int is_drive(const char *p)
{
    return ((p[0] >= 'a' && p[0] <= 'z') || (p[0] >= 'A' && p[0] <= 'Z')) && p[1] == ':' &&
           (p[2] == '/' || p[2] == '\\');
}

int md_image_local_path(const char *url, const char *base_dir, mdbuf *out)
{
    const char *u = url;
    if (!u) return 0;
    while (*u == ' ' || *u == '\t') u++;
    if (starts_with_ci(u, "file:")) {
        u += 5;
        if (u[0] == '/' && u[1] == '/') {
            if (starts_with_ci(u + 2, "localhost/")) u += 11;
            else if (u[2] == '/') u += 2;
            /* file://server/share keeps its two slashes */
        }
        if (u[0] == '/' && is_drive(u + 1)) u++; /* file:///C:/x */
    } else if (has_scheme(u)) {
        return 0;
    } else if (u[0] == '/' && u[1] == '/') {
        return 0; /* protocol-relative web address */
    }
    if (!*u) return 0;

    mdbuf path;
    mdbuf_init(&path);
    for (const char *p = u; *p; p++) {
        if (*p == '%' && hexval((unsigned char)p[1]) >= 0 && hexval((unsigned char)p[2]) >= 0) {
            int c = hexval((unsigned char)p[1]) * 16 + hexval((unsigned char)p[2]);
            if (c == 0) {
                mdbuf_free(&path);
                return 0;
            }
            mdbuf_putc(&path, (char)c);
            p += 2;
        } else {
            mdbuf_putc(&path, *p);
        }
    }
    const char *d = path.data;
    int absolute = d[0] == '/' || d[0] == '\\' || is_drive(d);
    if (!absolute) {
        if (!base_dir || !*base_dir) {
            mdbuf_free(&path);
            return 0;
        }
        size_t bl = strlen(base_dir);
        mdbuf_put(out, base_dir, bl);
        if (base_dir[bl - 1] != '/' && base_dir[bl - 1] != '\\') mdbuf_putc(out, '/');
        while (d[0] == '.' && (d[1] == '/' || d[1] == '\\')) d += 2;
    }
    mdbuf_puts(out, d);
    mdbuf_free(&path);
    return 1;
}

static int has_bytes(const unsigned char *d, size_t len, size_t at, const char *s)
{
    size_t n = strlen(s);
    return len >= at + n && memcmp(d + at, s, n) == 0;
}

/* SVG: optional BOM, white space, <?xml ...?>, comments and a doctype, then
 * an <svg element, within the first 4 KB. */
static int is_svg(const unsigned char *d, size_t len)
{
    size_t i = 0, lim = len < 4096 ? len : 4096;
    if (has_bytes(d, len, 0, "\xEF\xBB\xBF")) i = 3;
    for (;;) {
        while (i < lim && (d[i] == ' ' || d[i] == '\t' || d[i] == '\r' || d[i] == '\n')) i++;
        if (i >= lim || d[i] != '<') return 0;
        if (i + 4 < lim && lower(d[i + 1]) == 's' && lower(d[i + 2]) == 'v' && lower(d[i + 3]) == 'g' &&
            (d[i + 4] == ' ' || d[i + 4] == '>' || d[i + 4] == '\t' || d[i + 4] == '\r' || d[i + 4] == '\n' ||
             d[i + 4] == '/'))
            return 1;
        const char *end;
        if (has_bytes(d, lim, i, "<?")) end = "?>";
        else if (has_bytes(d, lim, i, "<!--")) end = "-->";
        else if (has_bytes(d, lim, i, "<!")) end = ">";
        else return 0;
        size_t el = strlen(end), j = i + 2;
        while (j + el <= lim && memcmp(d + j, end, el) != 0) j++;
        if (j + el > lim) return 0;
        i = j + el;
    }
}

const char *md_image_mime(const unsigned char *d, size_t len)
{
    if (!d) return NULL;
    if (has_bytes(d, len, 0, "\x89PNG\r\n\x1A\n")) return "image/png";
    if (has_bytes(d, len, 0, "\xFF\xD8\xFF")) return "image/jpeg";
    if (has_bytes(d, len, 0, "GIF87a") || has_bytes(d, len, 0, "GIF89a")) return "image/gif";
    if (has_bytes(d, len, 0, "RIFF") && has_bytes(d, len, 8, "WEBP")) return "image/webp";
    if (has_bytes(d, len, 0, "BM") && len >= 26) return "image/bmp";
    if (len >= 6 && d[0] == 0 && d[1] == 0 && d[2] == 1 && d[3] == 0 && (d[4] || d[5])) return "image/x-icon";
    if (is_svg(d, len)) return "image/svg+xml";
    return NULL;
}

/* Writes the data: URL of a local picture (it needs no escaping: base64 and
 * the MIME types above have no special characters) and returns 1, or
 * returns 0 to keep the URL. */
static int embed_image(const char *url, const md_html_options *opt, mdbuf *o)
{
    if (!opt || !opt->read_image || !url) return 0;
    mdbuf path, data;
    mdbuf_init(&path);
    if (!md_image_local_path(url, opt->base_dir, &path)) return 0;
    mdbuf_init(&data);
    int ok = 0;
    if (opt->read_image(opt->image_ctx, path.data, &data) && data.len <= MD_HTML_EMBED_MAX) {
        const char *mime = md_image_mime((const unsigned char *)data.data, data.len);
        if (mime) {
            mdbuf_puts(o, "data:");
            mdbuf_puts(o, mime);
            mdbuf_puts(o, ";base64,");
            md_base64((const unsigned char *)data.data, data.len, o);
            ok = 1;
        }
    }
    mdbuf_free(&data);
    mdbuf_free(&path);
    return ok;
}

static int is_space(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

static int name_is(const char *s, size_t n, const char *name)
{
    size_t k = 0;
    for (; k < n && name[k]; k++)
        if (lower((unsigned char)s[k]) != name[k]) return 0;
    return k == n && !name[k];
}

/* HTML from the document is written as it is, except that the src of each
 * <img> tag becomes the embedded picture when there is one. In the value
 * only the common &amp; is decoded. */
static void put_html(mdbuf *o, const char *s, size_t n, const md_html_options *opt)
{
    size_t i = 0, done = 0;
    if (!opt || !opt->read_image) {
        mdbuf_put(o, s, n);
        return;
    }
    while (i < n) {
        if (s[i] != '<' || i + 4 >= n || !name_is(s + i + 1, 3, "img") ||
            !(is_space((unsigned char)s[i + 4]) || s[i + 4] == '/' || s[i + 4] == '>')) {
            i++;
            continue;
        }
        /* walk the attributes of this tag */
        size_t j = i + 4;
        while (j < n && s[j] != '>') {
            while (j < n && (is_space((unsigned char)s[j]) || s[j] == '/')) j++;
            size_t name = j;
            while (j < n && !is_space((unsigned char)s[j]) && s[j] != '=' && s[j] != '>' && s[j] != '/') j++;
            size_t name_len = j - name;
            if (!name_len) {
                if (j < n && s[j] != '>') j++;
                continue;
            }
            while (j < n && is_space((unsigned char)s[j])) j++;
            if (j >= n || s[j] != '=') continue; /* attribute without a value */
            j++;
            while (j < n && is_space((unsigned char)s[j])) j++;
            size_t vs, ve, next;
            if (j < n && (s[j] == '"' || s[j] == '\'')) {
                char q = s[j];
                vs = j + 1;
                ve = vs;
                while (ve < n && s[ve] != q) ve++;
                if (ve >= n) {
                    j = n; /* unterminated: leave the rest alone */
                    break;
                }
                next = ve + 1;
            } else {
                vs = j;
                ve = vs;
                while (ve < n && !is_space((unsigned char)s[ve]) && s[ve] != '>') ve++;
                next = ve;
            }
            if (name_is(s + name, name_len, "src")) {
                mdbuf url, data;
                mdbuf_init(&url);
                mdbuf_init(&data);
                for (size_t k = vs; k < ve; k++) {
                    if (s[k] == '&' && ve - k >= 5 && memcmp(s + k, "&amp;", 5) == 0) {
                        mdbuf_putc(&url, '&');
                        k += 4;
                    } else {
                        mdbuf_putc(&url, s[k]);
                    }
                }
                if (url.data && embed_image(url.data, opt, &data)) {
                    mdbuf_put(o, s + done, name - done);
                    mdbuf_puts(o, "src=\"");
                    mdbuf_put(o, data.data, data.len);
                    mdbuf_putc(o, '"');
                    done = next;
                }
                mdbuf_free(&data);
                mdbuf_free(&url);
            }
            j = next;
        }
        i = j;
    }
    mdbuf_put(o, s + done, n - done);
}

static void render_inlines(const md_node *parent, mdbuf *o, const md_html_options *opt);

/* Footnote ids: "fn-" or "fnref-" and the label, lower-cased; bytes that are
 * not letters, digits, '-', '_' or UTF-8 are written as ".HH", so different
 * labels never share an id and no id can break out of its attribute. */
static void note_id(mdbuf *o, const char *prefix, const char *label, int occurrence)
{
    static const char hex[] = "0123456789abcdef";
    mdbuf_puts(o, prefix);
    for (const unsigned char *p = (const unsigned char *)(label ? label : ""); *p; p++) {
        unsigned char c = (unsigned char)lower(*p);
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c >= 0x80) {
            mdbuf_putc(o, (char)c);
        } else {
            mdbuf_putc(o, '.');
            mdbuf_putc(o, hex[c >> 4]);
            mdbuf_putc(o, hex[c & 15]);
        }
    }
    if (occurrence > 1) mdbuf_printf(o, "-%d", occurrence);
}

static void render_inline(const md_node *n, mdbuf *o, const md_html_options *opt)
{
    switch (n->type) {
    case MD_FOOTNOTE_REF: {
        /* the definition's label, so every reference uses the same id */
        const char *label = n->note && n->note->info ? n->note->info : n->info;
        mdbuf_puts(o, "<sup class=\"footnote-ref\"><a href=\"#");
        note_id(o, "fn-", label, 0);
        mdbuf_puts(o, "\" id=\"");
        note_id(o, "fnref-", label, n->level);
        mdbuf_printf(o, "\">%d</a></sup>", n->start);
        break;
    }
    case MD_TEXT:
        esc(o, n->text, n->len);
        break;
    case MD_SOFTBREAK:
        mdbuf_putc(o, '\n');
        break;
    case MD_LINEBREAK:
        mdbuf_puts(o, "<br />\n");
        break;
    case MD_CODE:
        mdbuf_puts(o, "<code>");
        esc(o, n->text, n->len);
        mdbuf_puts(o, "</code>");
        break;
    case MD_EMPH:
        mdbuf_puts(o, "<em>");
        render_inlines(n, o, opt);
        mdbuf_puts(o, "</em>");
        break;
    case MD_STRONG:
        mdbuf_puts(o, "<strong>");
        render_inlines(n, o, opt);
        mdbuf_puts(o, "</strong>");
        break;
    case MD_STRIKE:
        mdbuf_puts(o, "<del>");
        render_inlines(n, o, opt);
        mdbuf_puts(o, "</del>");
        break;
    case MD_LINK:
        mdbuf_puts(o, "<a href=\"");
        if (md_url_is_safe(n->url, 0)) esc_url(o, n->url);
        mdbuf_putc(o, '"');
        if (n->title) {
            mdbuf_puts(o, " title=\"");
            esc(o, n->title, strlen(n->title));
            mdbuf_putc(o, '"');
        }
        mdbuf_putc(o, '>');
        render_inlines(n, o, opt);
        mdbuf_puts(o, "</a>");
        break;
    case MD_IMAGE: {
        mdbuf alt;
        mdbuf_init(&alt);
        md_plain_text(n, &alt);
        mdbuf_puts(o, "<img src=\"");
        if (!embed_image(n->url, opt, o) && md_url_is_safe(n->url, 1)) esc_url(o, n->url);
        mdbuf_puts(o, "\" alt=\"");
        esc(o, alt.data ? alt.data : "", alt.len);
        mdbuf_putc(o, '"');
        if (n->title) {
            mdbuf_puts(o, " title=\"");
            esc(o, n->title, strlen(n->title));
            mdbuf_putc(o, '"');
        }
        mdbuf_puts(o, " />");
        mdbuf_free(&alt);
        break;
    }
    case MD_HTML_INLINE:
        put_html(o, n->text, n->len, opt);
        break;
    default:
        render_inlines(n, o, opt);
        break;
    }
}

static void render_inlines(const md_node *parent, mdbuf *o, const md_html_options *opt)
{
    for (const md_node *c = parent->first; c; c = c->next) render_inline(c, o, opt);
}

static const char *align_attr(md_align a)
{
    switch (a) {
    case MD_ALIGN_LEFT: return " style=\"text-align:left\"";
    case MD_ALIGN_CENTER: return " style=\"text-align:center\"";
    case MD_ALIGN_RIGHT: return " style=\"text-align:right\"";
    default: return "";
    }
}

static void render_block(const md_node *n, mdbuf *o, int tight, const md_html_options *opt);

static void render_children(const md_node *n, mdbuf *o, int tight, const md_html_options *opt)
{
    for (const md_node *c = n->first; c; c = c->next) render_block(c, o, tight, opt);
}

static void render_block(const md_node *n, mdbuf *o, int tight, const md_html_options *opt)
{
    switch (n->type) {
    case MD_DOCUMENT:
        render_children(n, o, 0, opt);
        break;
    case MD_PARAGRAPH:
        if (tight) {
            render_inlines(n, o, opt);
            if (n->next) mdbuf_putc(o, '\n');
        } else {
            mdbuf_puts(o, "<p>");
            render_inlines(n, o, opt);
            mdbuf_puts(o, "</p>\n");
        }
        break;
    case MD_HEADING: {
        mdbuf slug;
        mdbuf_init(&slug);
        md_heading_slug(n, &slug);
        mdbuf_printf(o, "<h%d", n->level);
        if (slug.len) {
            mdbuf_puts(o, " id=\"");
            esc(o, slug.data, slug.len);
            mdbuf_putc(o, '"');
        }
        mdbuf_putc(o, '>');
        render_inlines(n, o, opt);
        mdbuf_printf(o, "</h%d>\n", n->level);
        mdbuf_free(&slug);
        break;
    }
    case MD_BLOCKQUOTE:
        mdbuf_puts(o, "<blockquote>\n");
        render_children(n, o, 0, opt);
        mdbuf_puts(o, "</blockquote>\n");
        break;
    case MD_LIST: {
        int has_task = 0;
        for (const md_node *it = n->first; it; it = it->next)
            if (it->task) has_task = 1;
        if (n->ordered) {
            if (n->start != 1) mdbuf_printf(o, "<ol start=\"%d\">\n", n->start);
            else mdbuf_puts(o, "<ol>\n");
        } else {
            mdbuf_puts(o, has_task ? "<ul class=\"task-list\">\n" : "<ul>\n");
        }
        for (const md_node *it = n->first; it; it = it->next) {
            if (it->task) {
                mdbuf_puts(o, "<li class=\"task-list-item\"><input type=\"checkbox\" disabled");
                if (it->task == MD_TASK_DONE) mdbuf_puts(o, " checked");
                mdbuf_puts(o, " /> ");
            } else {
                mdbuf_puts(o, "<li>");
            }
            if (!n->tight && it->first) mdbuf_putc(o, '\n');
            for (const md_node *c = it->first; c; c = c->next) {
                if (n->tight && c->type != MD_PARAGRAPH && c->prev && c->prev->type == MD_PARAGRAPH)
                    ; /* newline already written after the paragraph */
                else if (n->tight && c->type != MD_PARAGRAPH && !c->prev)
                    mdbuf_putc(o, '\n');
                render_block(c, o, n->tight, opt);
            }
            mdbuf_puts(o, "</li>\n");
        }
        mdbuf_puts(o, n->ordered ? "</ol>\n" : "</ul>\n");
        break;
    }
    case MD_CODE_BLOCK: {
        mdbuf_puts(o, "<pre><code");
        if (n->info && *n->info) {
            size_t k = 0;
            while (n->info[k] && n->info[k] != ' ') k++;
            mdbuf_puts(o, " class=\"language-");
            esc(o, n->info, k);
            mdbuf_putc(o, '"');
        }
        mdbuf_putc(o, '>');
        esc(o, n->text, n->len);
        mdbuf_puts(o, "</code></pre>\n");
        break;
    }
    case MD_HTML_BLOCK:
        put_html(o, n->text, n->len, opt);
        break;
    case MD_THEMATIC_BREAK:
        mdbuf_puts(o, "<hr />\n");
        break;
    case MD_TABLE: {
        mdbuf_puts(o, "<table>\n");
        int body_open = 0;
        for (const md_node *row = n->first; row; row = row->next) {
            if (row->header) mdbuf_puts(o, "<thead>\n");
            else if (!body_open) {
                mdbuf_puts(o, "<tbody>\n");
                body_open = 1;
            }
            mdbuf_puts(o, "<tr>\n");
            for (const md_node *cell = row->first; cell; cell = cell->next) {
                const char *tag = row->header ? "th" : "td";
                mdbuf_printf(o, "<%s%s>", tag, align_attr(cell->align));
                render_inlines(cell, o, opt);
                mdbuf_printf(o, "</%s>\n", tag);
            }
            mdbuf_puts(o, "</tr>\n");
            if (row->header) mdbuf_puts(o, "</thead>\n");
        }
        if (body_open) mdbuf_puts(o, "</tbody>\n");
        mdbuf_puts(o, "</table>\n");
        break;
    }
    default:
        break;
    }
}

static void backrefs(const md_node *def, mdbuf *o, int lead)
{
    for (int k = 1; k <= def->level; k++) {
        mdbuf_puts(o, k > 1 || lead ? " <a href=\"#" : "<a href=\"#");
        note_id(o, "fnref-", def->info, k);
        mdbuf_puts(o, "\" class=\"footnote-backref\">\xE2\x86\xA9");
        if (k > 1) mdbuf_printf(o, "<sup>%d</sup>", k);
        mdbuf_puts(o, "</a>");
    }
}

/* The referenced footnotes, in number order, as GitHub writes them. */
static void render_footnotes(const md_node *doc, mdbuf *o, const md_html_options *opt)
{
    if (!doc->note) return;
    mdbuf_puts(o, "<section class=\"footnotes\">\n<ol>\n");
    for (const md_node *d = doc->note; d; d = d->note) {
        mdbuf_puts(o, "<li id=\"");
        note_id(o, "fn-", d->info, 0);
        mdbuf_puts(o, "\">\n");
        for (const md_node *c = d->first; c; c = c->next) {
            if (c == d->last && c->type == MD_PARAGRAPH) {
                mdbuf_puts(o, "<p>");
                render_inlines(c, o, opt);
                backrefs(d, o, 1);
                mdbuf_puts(o, "</p>\n");
            } else {
                render_block(c, o, 0, opt);
            }
        }
        if (!d->last || d->last->type != MD_PARAGRAPH) {
            mdbuf_puts(o, "<p>");
            backrefs(d, o, 0);
            mdbuf_puts(o, "</p>\n");
        }
        mdbuf_puts(o, "</li>\n");
    }
    mdbuf_puts(o, "</ol>\n</section>\n");
}

/* Front matter is metadata and footnote definitions are written at the end,
 * so render_block() skips both where they stand. */
void md_render_html_ex(const md_node *doc, const md_html_options *opt, mdbuf *out)
{
    render_block(doc, out, 0, opt);
    if (doc->type == MD_DOCUMENT) render_footnotes(doc, out, opt);
}

static const char page_css[] =
    ":root{color-scheme:light dark;--fg:#1f2328;--bg:#ffffff;--muted:#59636e;--border:#d1d9e0;"
    "--code-bg:#f2f4f7;--link:#0969da}"
    "@media (prefers-color-scheme:dark){:root{--fg:#e6edf3;--bg:#16181d;--muted:#9198a1;"
    "--border:#3d444d;--code-bg:#262b33;--link:#4493f8}}"
    "*{box-sizing:border-box}"
    "body{margin:0;background:var(--bg);color:var(--fg);font:16px/1.6 system-ui,-apple-system,"
    "\"Segoe UI\",Roboto,\"Noto Sans\",sans-serif}"
    "main{max-width:860px;margin:0 auto;padding:32px 20px 64px}"
    "h1,h2,h3,h4,h5,h6{line-height:1.25;margin:1.5em 0 .6em}"
    "h1,h2{padding-bottom:.3em;border-bottom:1px solid var(--border)}"
    "h1:first-child,h2:first-child{margin-top:0}"
    "a{color:var(--link)}"
    "code,pre{font-family:ui-monospace,\"Cascadia Mono\",Consolas,\"DejaVu Sans Mono\",monospace;"
    "font-size:.9em}"
    "code{background:var(--code-bg);padding:.15em .35em;border-radius:5px}"
    "pre{background:var(--code-bg);padding:14px 16px;border-radius:8px;overflow:auto;line-height:1.45}"
    "pre code{background:none;padding:0}"
    "blockquote{margin:0 0 1em;padding:0 1em;color:var(--muted);border-left:4px solid var(--border)}"
    "table{border-collapse:collapse;display:block;overflow:auto;margin:0 0 1em}"
    "th,td{border:1px solid var(--border);padding:6px 13px}"
    "th{background:var(--code-bg)}"
    "img{max-width:100%}"
    "hr{border:0;border-top:1px solid var(--border);margin:24px 0}"
    "ul.task-list{list-style:none;padding-left:1.2em}"
    "li.task-list-item input{margin:0 .4em 0 -1.2em}"
    "sup{line-height:0}"
    ".footnote-ref a,.footnote-backref{text-decoration:none}"
    ".footnotes{margin-top:2.5em;padding-top:.8em;border-top:1px solid var(--border);font-size:.875em;"
    "color:var(--muted)}"
    ".footnotes ol{padding-left:1.5em}";

void md_render_html(const md_node *doc, mdbuf *out) { md_render_html_ex(doc, NULL, out); }

void md_render_html_page_ex(const md_node *doc, const char *title, const md_html_options *opt, mdbuf *out)
{
    mdbuf_puts(out, "<!DOCTYPE html>\n<html>\n<head>\n<meta charset=\"utf-8\" />\n"
                    "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\" />\n"
                    "<meta name=\"generator\" content=\"Domdly\" />\n"
                    /* HTML from the document is kept as written; scripts, plugins and
                     * frames in it are blocked when the page is opened in a browser */
                    "<meta http-equiv=\"Content-Security-Policy\" content=\"script-src 'none'; object-src 'none'; "
                    "frame-src 'none'; base-uri 'none'; form-action 'none'\" />\n<title>");
    esc(out, title ? title : "", title ? strlen(title) : 0);
    mdbuf_puts(out, "</title>\n<style>");
    mdbuf_puts(out, page_css);
    mdbuf_puts(out, "</style>\n</head>\n<body>\n<main>\n");
    md_render_html_ex(doc, opt, out);
    mdbuf_puts(out, "</main>\n</body>\n</html>\n");
}

void md_render_html_page(const md_node *doc, const char *title, mdbuf *out)
{
    md_render_html_page_ex(doc, title, NULL, out);
}

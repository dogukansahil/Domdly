/* Domdly - HTML to Markdown, for pasting from web pages and word processors.
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef DOMDLY_HTML2MD_H
#define DOMDLY_HTML2MD_H

#include <stddef.h>

/* Turns an HTML fragment (UTF-8) into Markdown: headings, paragraphs,
 * bold/italic/strikethrough (tags and inline font-weight/font-style/
 * text-decoration styles, as Word and Google Docs write them), inline code,
 * links, images, line breaks, horizontal rules, nested bulleted, numbered
 * and task lists, block quotes, preformatted code (a fenced block) and
 * tables (the first row becomes the header, a cell's content is flattened
 * to one line, pipes are escaped). Scripts, styles, comments (including
 * Word's conditional comments), head, meta and Office namespaced tags
 * (o:p ...) are dropped; entities are decoded; whitespace is collapsed as a
 * browser would. Characters that would turn into Markdown syntax are
 * escaped where needed. Returns malloc'd Markdown without trailing blank
 * lines, or NULL on allocation failure. Never fails on bad HTML. */
char *md_from_html(const char *html, size_t len);

/* Windows clipboard "HTML Format" (CF_HTML) carries a header with byte
 * offsets. Returns a pointer into `cf` to the fragment between
 * <!--StartFragment--> and <!--EndFragment--> (or the StartFragment /
 * EndFragment offsets, or the <body>, or everything after the header as a
 * fallback) and its length in *frag_len. Never returns NULL for len > 0. */
const char *md_cf_html_fragment(const char *cf, size_t len, size_t *frag_len);

#endif

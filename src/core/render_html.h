/*
 * Domdly - a lightweight Markdown reader and editor
 * Copyright (C) 2026 Dogukan Sahil and Domdly contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * HTML renderer (portable C99). Used for "Export as HTML" and for tests.
 */
#ifndef DOMDLY_RENDER_HTML_H
#define DOMDLY_RENDER_HTML_H

#include "markdown.h"
#include "mdbuf.h"

/* Largest picture that is embedded into a page (bytes); bigger files keep
 * their path. */
#define MD_HTML_EMBED_MAX (20u * 1024u * 1024u)

/* Reads the picture at path (UTF-8, as md_image_local_path() makes it) into
 * out and returns 1, or returns 0 to keep the image's path (missing or
 * unreadable file, or larger than MD_HTML_EMBED_MAX: check the size before
 * reading). */
typedef int (*md_image_reader)(void *ctx, const char *path, mdbuf *out);

typedef struct md_html_options {
    /* With read_image set, local pictures (relative paths, absolute paths
     * and file: URLs, in Markdown images and in <img src> of inline HTML)
     * are embedded as data: URLs, so the page shows them on its own. Web
     * addresses are never passed on. Data that is not a known picture type
     * keeps its path too. NULL keeps every path as written. */
    md_image_reader read_image;
    void *image_ctx;
    /* Folder that relative paths are resolved against (UTF-8, normally the
     * document's folder). NULL or "": relative pictures keep their path. */
    const char *base_dir;
} md_html_options;

/* Renders the document body (no <html>/<head>). YAML front matter is left
 * out (it is metadata, so exported HTML and PDF do not show it); referenced
 * footnotes follow the body as <section class="footnotes"> in GitHub's
 * markup, with references written as <sup class="footnote-ref">. */
void md_render_html(const md_node *doc, mdbuf *out);

/* Renders a complete HTML5 page with a built-in style sheet that follows the
 * reader's light/dark preference. title is UTF-8. */
void md_render_html_page(const md_node *doc, const char *title, mdbuf *out);

/* The same with options (opt may be NULL: paths are kept). */
void md_render_html_ex(const md_node *doc, const md_html_options *opt, mdbuf *out);
void md_render_html_page_ex(const md_node *doc, const char *title, const md_html_options *opt, mdbuf *out);

/* Returns 1 when a link destination is considered safe to follow or emit
 * (rejects javascript:, vbscript:, file:, data: other than raster images,
 * etc.). Pictures embedded through md_html_options are written by the
 * renderer itself and do not pass through this check. */
int md_url_is_safe(const char *url, int is_image);

/* MIME type of a picture from its first bytes: image/png, image/jpeg,
 * image/gif, image/webp, image/bmp, image/x-icon or image/svg+xml; NULL
 * when the data is none of these. */
const char *md_image_mime(const unsigned char *data, size_t len);

/* Turns an image URL into a local file path: file: URLs lose their scheme
 * (file:///C:/a.png -> C:/a.png, file:///home/a.png -> /home/a.png,
 * file://server/share/a.png -> //server/share/a.png), %XX escapes are
 * decoded and a relative path is joined to base_dir with '/'. Returns 1 and
 * appends the path to out, or returns 0 (out unchanged) for web addresses
 * and other schemes, data: URLs, protocol-relative "//host/..." URLs,
 * relative paths without base_dir and paths that decode to a NUL byte. */
int md_image_local_path(const char *url, const char *base_dir, mdbuf *out);

#endif

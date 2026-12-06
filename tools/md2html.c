/*
 * Domdly - a lightweight Markdown reader and editor
 * Copyright (C) 2026 Dogukan Sahil and Domdly contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * md2html: tiny command line front end for the portable core.
 * Converts a Markdown file to a standalone HTML page. It builds on every
 * platform with a C99 compiler and doubles as a portability check.
 *
 * Usage: md2html [--body] [--no-embed] <input.md> [output.html]
 * Local pictures are embedded into the page as data: URLs unless --no-embed
 * is given; see usage() below.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/markdown.h"
#include "core/mdbuf.h"
#include "core/render_html.h"

static int read_all(FILE *f, mdbuf *out)
{
    char chunk[65536];
    size_t n;
    while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) mdbuf_put(out, chunk, n);
    return !ferror(f);
}

/* md_image_reader: the whole file, if it is not larger than
 * MD_HTML_EMBED_MAX. */
static int read_image(void *ctx, const char *path, mdbuf *out)
{
    (void)ctx;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    char chunk[65536];
    size_t n;
    int ok = 1;
    while ((n = fread(chunk, 1, sizeof chunk, f)) > 0) {
        if (out->len + n > MD_HTML_EMBED_MAX) {
            ok = 0;
            break;
        }
        mdbuf_put(out, chunk, n);
    }
    if (ferror(f)) ok = 0;
    fclose(f);
    return ok;
}

static void usage(FILE *f)
{
    fprintf(f,
            "usage: md2html [--body] [--no-embed] <input.md> [output.html]\n"
            "\n"
            "Converts Markdown to HTML. Without output.html the page is written to\n"
            "standard output; input.md may be - for standard input.\n"
            "\n"
            "  --body      write only the body, without <html>, <head> and style sheet\n"
            "  --no-embed  keep picture paths as written; by default local pictures\n"
            "              (PNG, JPEG, GIF, WebP, BMP, ICO, SVG; relative to the\n"
            "              input file's folder, absolute or file: URLs; up to 20 MB\n"
            "              each) are embedded as data: URLs, so the page is complete\n"
            "              on its own. Web addresses are never fetched.\n"
            "  --help      show this help\n");
}

static const char *base_name(const char *path)
{
    const char *b = path;
    for (const char *p = path; *p; p++)
        if (*p == '/' || *p == '\\') b = p + 1;
    return b;
}

int main(int argc, char **argv)
{
    int body_only = 0, embed = 1, arg = 1;
    for (; arg < argc && argv[arg][0] == '-' && argv[arg][1] == '-'; arg++) {
        if (strcmp(argv[arg], "--body") == 0) body_only = 1;
        else if (strcmp(argv[arg], "--no-embed") == 0) embed = 0;
        else if (strcmp(argv[arg], "--help") == 0) {
            usage(stdout);
            return 0;
        } else {
            fprintf(stderr, "md2html: unknown option %s\n", argv[arg]);
            usage(stderr);
            return 2;
        }
    }
    if (argc - arg < 1 || argc - arg > 2) {
        usage(stderr);
        return 2;
    }
    const char *in_path = argv[arg];
    FILE *in = strcmp(in_path, "-") == 0 ? stdin : fopen(in_path, "rb");
    if (!in) {
        perror(in_path);
        return 1;
    }
    mdbuf src;
    mdbuf_init(&src);
    int ok = read_all(in, &src);
    if (in != stdin) fclose(in);
    if (!ok) {
        fprintf(stderr, "md2html: read error\n");
        return 1;
    }

    /* pictures are found relative to the input file's folder */
    char base[4096];
    if (strcmp(in_path, "-") == 0) {
        snprintf(base, sizeof base, ".");
    } else {
        size_t dir = (size_t)(base_name(in_path) - in_path);
        if (dir == 0) snprintf(base, sizeof base, ".");
        else if (dir < sizeof base) snprintf(base, sizeof base, "%.*s", (int)dir, in_path);
        else embed = 0;
    }
    md_html_options opt;
    memset(&opt, 0, sizeof opt);
    if (embed) {
        opt.read_image = read_image;
        opt.base_dir = base;
    }

    md_node *doc = md_parse(src.data ? src.data : "", src.len);
    mdbuf html;
    mdbuf_init(&html);
    if (body_only) {
        md_render_html_ex(doc, &opt, &html);
    } else {
        char title[256];
        snprintf(title, sizeof title, "%s", base_name(in_path));
        char *dot = strrchr(title, '.');
        if (dot) *dot = '\0';
        md_render_html_page_ex(doc, title, &opt, &html);
    }
    md_free(doc);

    FILE *out = (argc - arg == 2) ? fopen(argv[arg + 1], "wb") : stdout;
    if (!out) {
        perror(argv[arg + 1]);
        return 1;
    }
    fwrite(html.data ? html.data : "", 1, html.len, out);
    if (out != stdout) fclose(out);
    mdbuf_free(&html);
    mdbuf_free(&src);
    return 0;
}

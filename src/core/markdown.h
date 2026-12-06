/*
 * Domdly - a lightweight Markdown reader and editor
 * Copyright (C) 2026 Dogukan Sahil and Domdly contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Markdown parser. Turns UTF-8 Markdown text into a document tree.
 * Supports CommonMark-style blocks and inlines plus the common GitHub
 * extensions (tables, task lists, strikethrough, bare URL autolinks,
 * footnotes) and YAML front matter.
 *
 * Portable C99: this module must never include platform headers so it can
 * be shared by the Windows, Linux and macOS front ends.
 */
#ifndef DOMDLY_MARKDOWN_H
#define DOMDLY_MARKDOWN_H

#include <stddef.h>

typedef enum md_type {
    /* blocks */
    MD_DOCUMENT,
    MD_PARAGRAPH,
    MD_HEADING,
    MD_BLOCKQUOTE,
    MD_LIST,
    MD_ITEM,
    MD_CODE_BLOCK,
    MD_HTML_BLOCK,
    MD_THEMATIC_BREAK,
    MD_TABLE,
    MD_TABLE_ROW,
    MD_TABLE_CELL,
    MD_FRONT_MATTER, /* YAML front matter, see below */
    MD_FOOTNOTE_DEF, /* footnote definition (container of blocks), see below */
    /* inlines */
    MD_TEXT,
    MD_SOFTBREAK,
    MD_LINEBREAK,
    MD_CODE,
    MD_EMPH,
    MD_STRONG,
    MD_STRIKE,
    MD_LINK,
    MD_IMAGE,
    MD_HTML_INLINE,
    MD_FOOTNOTE_REF /* footnote reference, see below */
} md_type;

/* Number of node types (array size for per-type tables). Block types come
 * before MD_TEXT, inline types from MD_TEXT on. */
#define MD_TYPE_COUNT (MD_FOOTNOTE_REF + 1)

typedef enum md_align {
    MD_ALIGN_NONE,
    MD_ALIGN_LEFT,
    MD_ALIGN_CENTER,
    MD_ALIGN_RIGHT
} md_align;

enum { MD_TASK_NONE = 0, MD_TASK_OPEN = 1, MD_TASK_DONE = 2 };

typedef struct md_node {
    md_type type;
    struct md_node *parent, *first, *last, *prev, *next;

    char  *text;   /* TEXT, CODE, CODE_BLOCK, HTML_*: literal content (not NUL-safe, use len) */
    size_t len;
    char  *url;    /* LINK, IMAGE */
    char  *title;  /* LINK, IMAGE (may be NULL) */
    char  *info;   /* CODE_BLOCK: fence info string (may be NULL);
                      FOOTNOTE_DEF / FOOTNOTE_REF: the label as written */

    int level;     /* HEADING: 1..6; FOOTNOTE_REF: 1 for the first reference
                      to its note, 2 for the second...; FOOTNOTE_DEF: number of
                      references to it */
    int ordered;   /* LIST */
    int start;     /* LIST: first number of an ordered list; FOOTNOTE_DEF and
                      FOOTNOTE_REF: footnote number (1 based, 0 = never
                      referenced) */
    int tight;     /* LIST */
    char marker;   /* LIST: '-', '+', '*', '.' or ')' */
    int task;      /* ITEM: MD_TASK_* */
    md_align align;/* TABLE_CELL; PARAGRAPH and HEADING made from HTML */
    int header;    /* TABLE_ROW / TABLE_CELL: part of the header row */
    int columns;   /* TABLE */
    int line;      /* blocks: 0-based source line where the block starts */
    int end_line;  /* leaf blocks and table rows: last source line of the block */
    int from_html; /* made from HTML by md_expand_html() */
    int width;     /* IMAGE from HTML: width="..." in pixels, 0 = natural */
    struct md_node *note; /* not owned: DOCUMENT: footnote 1; FOOTNOTE_DEF:
                             the next footnote in number order; FOOTNOTE_REF:
                             its definition. NULL when there is none. */
} md_node;

/*
 * YAML front matter (Obsidian, Hugo, Jekyll): a "---" line as the very first
 * line of the document, closed by a later "---" or "..." line, becomes one
 * MD_FRONT_MATTER block, the first child of the document. text/len hold the
 * raw YAML between the two delimiter lines (each line ending in a newline),
 * line is 0 and end_line the closing delimiter line. Without a closing line the
 * text is ordinary Markdown. md_render_html() leaves it out of the body;
 * md_render_rtf() shows it as a small properties box.
 *
 * Footnotes (GitHub style): "[^label]: text" starts an MD_FOOTNOTE_DEF block
 * where it is written (top level or inside a container), with its content
 * (the text after the colon, lines indented by four spaces, lazy
 * continuation lines) parsed as child blocks; line and end_line span its
 * source lines. Labels are matched like link labels (case and white space
 * insensitive); the first definition of a label wins. "[^label]" in text
 * becomes an MD_FOOTNOTE_REF inline node (no children) when a definition
 * with that label exists, and stays literal text otherwise. Notes are
 * numbered in the order of their first reference. Renderers skip the
 * definitions where they stand and show the referenced ones at the end of
 * the document in number order: doc->note is footnote 1 and each
 * definition's note is the next one. Definitions that are never referenced
 * have start == 0 and are not shown.
 */

/* Parses len bytes of UTF-8 text. Never returns NULL. */
md_node *md_parse(const char *src, size_t len);

/* Frees a node and all of its descendants (siblings are not touched). */
void md_free(md_node *node);

/* Appends the plain text of all descendants of node to out (used for image
 * alt text, heading anchors and table sizing). Returns the new length. */
struct mdbuf;
void md_plain_text(const md_node *node, struct mdbuf *out);

/* Writes a GitHub-style anchor slug for a heading into out. */
void md_heading_slug(const md_node *heading, struct mdbuf *out);

/* Widens the source line range [*first, *last] of doc (parsed from text) to
 * whole top-level blocks: every block with content on those lines is
 * covered from its first to its last non-blank line. *end becomes the line
 * where the next top-level block starts (or the line count), so the blocks
 * starting on lines *first .. *end - 1 are exactly the ones in the range.
 * Returns 0 when no block touches the range. */
int md_block_span(const md_node *doc, const char *text, size_t len, int *first, int *last, int *end);

/* Decodes the HTML entity at s[0] == '&' into out. Returns the bytes
 * consumed, or 0 when s does not start with a known entity. */
size_t md_decode_entity(const char *s, size_t n, struct mdbuf *out);

/* One top-level entry of front matter, ready for display. */
typedef struct md_property {
    char *key;   /* "" when the line is not "key: value" (value holds the line) */
    char *value; /* display text: quotes removed, lists joined with ", " */
} md_property;

/* Parses the top-level "key: value" entries of YAML front matter. Quoted
 * strings are unquoted, inline lists "[a, b]" and block lists ("key:"
 * followed by "  - item" lines) become "a, b", block scalars ("|", ">")
 * and other nested lines are joined, comments are dropped; a line that is
 * none of these is returned with an empty key. Returns a malloc'ed array
 * (free it with md_properties_free()) and sets *count; NULL when empty. */
md_property *md_properties_parse(const char *yaml, size_t len, size_t *count);
/* The same for an MD_FRONT_MATTER node (NULL and *count = 0 for others). */
md_property *md_front_matter_properties(const md_node *front_matter, size_t *count);
void md_properties_free(md_property *props, size_t count);

/* Footnote references are shown by md_render_rtf() as links whose address
 * is MD_FOOTNOTE_LINK_PREFIX followed by the label (bytes outside printable
 * ASCII and the characters %, ", \, {, } written as %XX). md_write_inline() turns a
 * link run with such an address back into "[^label]". */
#define MD_FOOTNOTE_LINK_PREFIX "#domdly-footnote:"
/* Appends the link address for a footnote label to out. */
void md_footnote_link(const char *label, size_t len, struct mdbuf *out);
/* Decodes the label from such an address into out; returns 0 when url does
 * not start with MD_FOOTNOTE_LINK_PREFIX. */
int md_footnote_link_label(const char *url, struct mdbuf *out);

/* Number of source lines in text ('\n', '\r\n' or '\r' separated). */
int md_line_count(const char *text, size_t len);

#endif

/*
 * Domdly - a lightweight Markdown reader and editor
 * Copyright (C) 2026 Dogukan Sahil and Domdly contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Syntax highlighting for the Markdown source (Edit view), shared by the
 * front ends. A single forward scan over the lines with a small amount of
 * state (front matter, fenced code, HTML blocks, tables, list and quote
 * containers) and an inline scanner for paragraphs, headings and table
 * cells. It never fails: partial or invalid Markdown only gives fewer or
 * different spans. Cost is linear in the length of the text (a full pass
 * over 1 MB takes a few milliseconds, see tests/test_markdown.c).
 *
 * Portable C99: no platform headers, no I/O.
 */
#ifndef DOMDLY_MD_HIGHLIGHT_H
#define DOMDLY_MD_HIGHLIGHT_H

#include <stddef.h>

typedef enum md_hl_kind {
    MD_HL_HEADING_MARK,     /* the "#" run of an ATX heading (and closing #s); level set */
    MD_HL_HEADING,          /* heading text, ATX or setext; level set */
    MD_HL_SETEXT,           /* setext underline ("===" or "---"); level set */
    MD_HL_EMPH,             /* *emphasis*, markers included */
    MD_HL_STRONG,           /* **strong**, markers included */
    MD_HL_STRIKE,           /* ~~strikethrough~~, markers included */
    MD_HL_CODE,             /* `inline code`, backticks included */
    MD_HL_FENCE,            /* opening or closing code fence line, info string included */
    MD_HL_CODE_BLOCK,       /* content of a fenced or indented code block (one span per line) */
    MD_HL_QUOTE_MARK,       /* ">" of a block quote */
    MD_HL_LIST_MARK,        /* "-", "+", "*", "1." or "1)" of a list item */
    MD_HL_TASK,             /* "[ ]" or "[x]" of a task list item */
    MD_HL_LINK_TEXT,        /* "[text]" of a link or of a link reference definition */
    MD_HL_LINK_URL,         /* "(url "title")", "[ref]", <autolink>, bare URL, definition target */
    MD_HL_IMAGE,            /* a whole image, "![alt](src)" */
    MD_HL_FOOTNOTE_REF,     /* "[^label]" */
    MD_HL_FOOTNOTE_DEF,     /* "[^label]:" starting a footnote definition */
    MD_HL_FRONT_MATTER,     /* one line of YAML front matter, delimiters included */
    MD_HL_FRONT_MATTER_KEY, /* "key:" at the start of a front matter line */
    MD_HL_HTML,             /* an inline HTML tag or comment, or a line of an HTML block */
    MD_HL_RULE,             /* thematic break */
    MD_HL_TABLE_PIPE,       /* "|" of a table row; the whole delimiter row */
    MD_HL_ESCAPE,           /* backslash escape such as "\*" */
    MD_HL_COUNT
} md_hl_kind;

typedef struct md_hl_span {
    size_t start; /* byte offset in the text */
    size_t len;   /* bytes, never 0; never includes a line break */
    int kind;     /* md_hl_kind */
    int level;    /* heading level for HEADING, HEADING_MARK and SETEXT; 0 otherwise */
} md_hl_span;

typedef void (*md_hl_func)(void *user, const md_hl_span *span);

/* Reports the spans of text (UTF-8, any line endings) in order of their
 * start offset; of two spans with the same start the longer comes first.
 * Spans nest (emphasis inside a heading, a quote marker inside emphasis
 * that runs over two lines), so painting them in the order given leaves
 * the innermost style on top. Text without a span is plain. */
void md_highlight(const char *text, size_t len, md_hl_func cb, void *user);

/* The same, limited to source lines first_line .. end_line - 1 (0 based;
 * a negative end_line means to the end): only spans that touch those lines
 * are reported (a span that starts on an earlier line, such as emphasis in
 * a paragraph, is reported whole). The state at first_line (inside a fence,
 * front matter, an HTML block...) is always worked out from the start of
 * the text, but only with the cheap line scan, so a front end can repaint
 * just the lines that changed, or only the visible ones; repainting from
 * the first changed line to the end of the visible area is always right. */
void md_highlight_lines(const char *text, size_t len, int first_line, int end_line, md_hl_func cb, void *user);

/* Convenience: all spans of md_highlight() in a malloc'ed array (free()
 * it); *count receives their number. NULL when there are none. */
md_hl_span *md_highlight_spans(const char *text, size_t len, size_t *count);

#endif

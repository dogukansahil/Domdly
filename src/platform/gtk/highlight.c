/*
 * Domdly - a lightweight Markdown reader and editor
 * Copyright (C) 2026 Dogukan Sahil and Domdly contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Syntax coloring of the Edit view, see highlight.h.
 */
#include "highlight.h"

#include <string.h>

#include "core/md_highlight.h"

/* Tag priority follows creation order (later wins), so the kinds that sit
 * inside others (markers, code, links) are created after the kinds that
 * surround them (headings, emphasis, front matter). */
static const int g_order[MD_HL_COUNT] = {
    MD_HL_FRONT_MATTER, MD_HL_CODE_BLOCK, MD_HL_HEADING,   MD_HL_SETEXT,       MD_HL_EMPH,       MD_HL_STRONG,
    MD_HL_STRIKE,       MD_HL_LINK_TEXT, MD_HL_IMAGE,     MD_HL_LINK_URL,     MD_HL_FOOTNOTE_REF, MD_HL_FOOTNOTE_DEF,
    MD_HL_HTML,         MD_HL_CODE,      MD_HL_ESCAPE,    MD_HL_FENCE,        MD_HL_RULE,       MD_HL_TABLE_PIPE,
    MD_HL_QUOTE_MARK,   MD_HL_LIST_MARK, MD_HL_TASK,      MD_HL_HEADING_MARK, MD_HL_FRONT_MATTER_KEY,
};

static GtkTextTag *hl_tag(GtkTextBuffer *b, int kind)
{
    char name[16];
    g_snprintf(name, sizeof name, "hl-%d", kind);
    return gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(b), name);
}

void hl_set_theme(GtkTextBuffer *b, const hl_theme *t)
{
    if (!hl_tag(b, MD_HL_HEADING))
        for (int i = 0; i < MD_HL_COUNT; i++) {
            char name[16];
            g_snprintf(name, sizeof name, "hl-%d", g_order[i]);
            gtk_text_buffer_create_tag(b, name, NULL);
        }
    struct {
        int kind;
        const char *fg;
        int weight, italic, strike;
        const char *bg;
    } st[] = {
        {MD_HL_HEADING_MARK, t->muted, PANGO_WEIGHT_BOLD, 0, 0, NULL},
        {MD_HL_HEADING, t->accent, PANGO_WEIGHT_BOLD, 0, 0, NULL},
        {MD_HL_SETEXT, t->muted, PANGO_WEIGHT_BOLD, 0, 0, NULL},
        {MD_HL_EMPH, NULL, 0, 1, 0, NULL},
        {MD_HL_STRONG, NULL, PANGO_WEIGHT_BOLD, 0, 0, NULL},
        {MD_HL_STRIKE, t->muted, 0, 0, 1, NULL},
        {MD_HL_CODE, t->code, 0, 0, 0, t->code_bg},
        {MD_HL_FENCE, t->muted, 0, 0, 0, NULL},
        {MD_HL_CODE_BLOCK, t->code, 0, 0, 0, NULL},
        {MD_HL_QUOTE_MARK, t->accent, PANGO_WEIGHT_BOLD, 0, 0, NULL},
        {MD_HL_LIST_MARK, t->accent, PANGO_WEIGHT_BOLD, 0, 0, NULL},
        {MD_HL_TASK, t->accent, 0, 0, 0, NULL},
        {MD_HL_LINK_TEXT, t->link, 0, 0, 0, NULL},
        {MD_HL_LINK_URL, t->muted, 0, 0, 0, NULL},
        {MD_HL_IMAGE, t->link, 0, 1, 0, NULL},
        {MD_HL_FOOTNOTE_REF, t->link, 0, 0, 0, NULL},
        {MD_HL_FOOTNOTE_DEF, t->link, PANGO_WEIGHT_BOLD, 0, 0, NULL},
        {MD_HL_FRONT_MATTER, t->muted, 0, 0, 0, NULL},
        {MD_HL_FRONT_MATTER_KEY, t->accent, 0, 0, 0, NULL},
        {MD_HL_HTML, t->html, 0, 0, 0, NULL},
        {MD_HL_RULE, t->muted, 0, 0, 0, NULL},
        {MD_HL_TABLE_PIPE, t->muted, 0, 0, 0, NULL},
        {MD_HL_ESCAPE, t->muted, 0, 0, 0, NULL},
    };
    for (size_t i = 0; i < G_N_ELEMENTS(st); i++) {
        GtkTextTag *tag = hl_tag(b, st[i].kind);
        if (!tag) continue;
        g_object_set(tag, "foreground", st[i].fg, "foreground-set", st[i].fg != NULL, "background", st[i].bg,
                     "background-set", st[i].bg != NULL, NULL);
        if (st[i].weight) g_object_set(tag, "weight", st[i].weight, NULL);
        else g_object_set(tag, "weight-set", FALSE, NULL);
        if (st[i].italic) g_object_set(tag, "style", PANGO_STYLE_ITALIC, NULL);
        else g_object_set(tag, "style-set", FALSE, NULL);
        if (st[i].strike) g_object_set(tag, "strikethrough", TRUE, NULL);
        else g_object_set(tag, "strikethrough-set", FALSE, NULL);
    }
}

static void line_iter(GtkTextBuffer *b, int line, GtkTextIter *it)
{
    if (line < 0) gtk_text_buffer_get_start_iter(b, it);
    else if (line >= gtk_text_buffer_get_line_count(b)) gtk_text_buffer_get_end_iter(b, it);
    else gtk_text_buffer_get_iter_at_line(b, it, line);
}

void hl_clear(GtkTextBuffer *b, int first, int end)
{
    if (!hl_tag(b, MD_HL_HEADING)) return;
    GtkTextIter s, e;
    line_iter(b, first, &s);
    if (end < 0) gtk_text_buffer_get_end_iter(b, &e);
    else line_iter(b, end, &e);
    for (int i = 0; i < MD_HL_COUNT; i++) gtk_text_buffer_remove_tag(b, hl_tag(b, i), &s, &e);
}

/* Spans arrive in order of their start offset, so the line of each offset
 * is found by moving forward through the text: linear over the whole pass. */
typedef struct hl_ctx {
    GtkTextBuffer *b;
    const char *text;
    size_t len;
    int line;          /* line that holds `ls` */
    size_t ls, le;     /* byte range of that line (le = its line break or len) */
    GtkTextIter it;    /* start of `line` in the buffer */
    int lines;         /* lines of the buffer */
    size_t count;
    GtkTextTag *tags[MD_HL_COUNT];
} hl_ctx;

static void seek_line(hl_ctx *c, size_t off)
{
    int moved = 0;
    while (off > c->le && c->le < c->len) { /* past this line's break: next line */
        c->ls = c->le + 1;
        const char *nl = memchr(c->text + c->ls, '\n', c->len - c->ls);
        c->le = nl ? (size_t)(nl - c->text) : c->len;
        c->line++;
        moved = 1;
    }
    if (moved) line_iter(c->b, c->line, &c->it);
}

/* Buffer position of byte off, which lies on the current line. */
static void at_byte(hl_ctx *c, size_t off, GtkTextIter *out)
{
    *out = c->it;
    if (c->line >= c->lines) return;
    size_t idx = off - c->ls;
    int max = gtk_text_iter_get_bytes_in_line(out);
    while (idx > 0 && off < c->len && ((unsigned char)c->text[off] & 0xC0) == 0x80) { /* never inside a character */
        idx--;
        off--;
    }
    if ((int)idx > max) idx = (size_t)max;
    gtk_text_iter_set_line_index(out, (gint)idx);
}

static void on_span(void *user, const md_hl_span *sp)
{
    hl_ctx *c = (hl_ctx *)user;
    if (sp->kind < 0 || sp->kind >= MD_HL_COUNT || sp->start >= c->len) return;
    size_t end = sp->start + sp->len > c->len ? c->len : sp->start + sp->len;
    seek_line(c, sp->start);
    GtkTextIter s, e;
    at_byte(c, sp->start, &s);
    if (end > c->le) end = c->le; /* spans never cross a line break */
    at_byte(c, end, &e);
    gtk_text_buffer_apply_tag(c->b, c->tags[sp->kind], &s, &e);
    c->count++;
}

size_t hl_apply(GtkTextBuffer *b, const char *text, size_t len, int first, int end)
{
    if (!hl_tag(b, MD_HL_HEADING)) return 0;
    hl_clear(b, first, end);
    hl_ctx c;
    memset(&c, 0, sizeof c);
    c.b = b;
    c.text = text;
    c.len = len;
    c.lines = gtk_text_buffer_get_line_count(b);
    const char *nl = memchr(text, '\n', len);
    c.le = nl ? (size_t)(nl - text) : len;
    gtk_text_buffer_get_start_iter(b, &c.it);
    for (int i = 0; i < MD_HL_COUNT; i++) c.tags[i] = hl_tag(b, i);
    md_highlight_lines(text, len, first < 0 ? 0 : first, end, on_span, &c);
    return c.count;
}

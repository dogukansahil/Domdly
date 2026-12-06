/*
 * Domdly - a lightweight Markdown reader and editor
 * Copyright (C) 2026 Dogukan Sahil and Domdly contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Syntax coloring of the Edit view (GTK front end): the spans of
 * core/md_highlight.h become text tags of the source buffer. Tags only
 * change how the text looks: they are not part of the text, so they never
 * reach the undo stack, the clipboard (copies are plain text) or the file.
 */
#ifndef DOMDLY_GTK_HIGHLIGHT_H
#define DOMDLY_GTK_HIGHLIGHT_H

#include <gtk/gtk.h>
#include <stddef.h>

/* Colours of one theme ("#rrggbb"). */
typedef struct hl_theme {
    const char *muted;   /* markers, front matter, URLs, table pipes */
    const char *accent;  /* headings, list and quote markers, front matter keys */
    const char *link;    /* link text, images, footnotes */
    const char *code;    /* inline code and code blocks */
    const char *code_bg; /* background of inline code */
    const char *html;    /* HTML tags */
} hl_theme;

/* Creates the tags of b on first use and gives them the colours of t. */
void hl_set_theme(GtkTextBuffer *b, const hl_theme *t);

/* Removes the coloring from source lines first .. end - 1 (end < 0: to the
 * end of the buffer). */
void hl_clear(GtkTextBuffer *b, int first, int end);

/* Colors source lines first .. end - 1 of b (end < 0: to the end); text and
 * len are the whole text of b (gtk_text_buffer_get_text, no hidden
 * characters). Old coloring on those lines is removed first. Returns the
 * number of spans applied. */
size_t hl_apply(GtkTextBuffer *b, const char *text, size_t len, int first, int end);

#endif

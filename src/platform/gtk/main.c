/*
 * Domdly - a lightweight Markdown reader and editor
 * Copyright (C) 2026 Dogukan Sahil and Domdly contributors
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Linux front end, built on GTK 3 (the toolkit of the Debian desktop, linked
 * from the system, nothing copied into this project). Same model as on
 * Windows: every tab holds the Markdown source in an Edit view and shows it
 * formatted in a Read view; Ctrl+E switches between them and keeps the same
 * block on screen. The parser and the HTML renderer are the shared core.
 */
#include <gtk/gtk.h>
#include <cairo-pdf.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <glib/gstdio.h>

#include "core/markdown.h"
#include "core/mdbuf.h"
#include "core/render_html.h"
#include "core/md_html.h"
#include "core/md_edit.h"
#include "core/html2md.h"
#include "core/md_write.h"
#include "version.h"
#include "highlight.h"
#include "../../../tools/icon_art.h"

enum { VIEW_EDIT = 0, VIEW_READ = 1 };
#define READ_MARGIN 56
enum { THEME_SYSTEM = 0, THEME_LIGHT = 1, THEME_DARK = 2, THEME_NIGHT = 3 };

/* ---- one tab ------------------------------------------------------------- */

typedef struct undo_step {
    int insert; /* 1 insert, 0 delete */
    int offset;
    char *text;
    int group; /* changes made by one command share a group: undone together */
} undo_step;

typedef struct doc {
    GtkWidget *page, *fmt, *stack, *edit, *read; /* page = formatting toolbar + stack */
    GtkTextBuffer *ebuf, *rbuf;
    GtkWidget *tab_label, *tab_box;
    char *path;
    int crlf;
    int read_stale;
    GArray *mark_lines; /* source line of each block, in order */
    GPtrArray *marks;   /* GtkTextMark at each block start in the Read view */
    GPtrArray *undo, *redo;
    int in_undo;
    int group_id, group_count; /* the user action being recorded */
    char *rec_name;     /* file name of its crash recovery copy, NULL = none written */
    guint rec_timer;    /* writes the recovery copy after typing stops */
    guint save_timer;   /* Auto Save after typing stops */
    int read_click;     /* Read view: buffer offset of the last right click */
    GPtrArray *note_marks; /* Read view: mark of footnote n at index n - 1 */
    guint hl_timer;     /* syntax coloring after typing stops */
    int hl_busy;        /* coloring is being applied (not an edit) */
    /* the file on disk, to notice changes made by other programs (Syncthing...) */
    GFileMonitor *mon;  /* watches the folder of the file (atomic saves rename into it) */
    guint mon_timer;    /* checks the file a moment after the last event */
    int disk_known;     /* the stamp below describes the file as last loaded or saved */
    gint64 disk_mtime;  /* microseconds */
    goffset disk_size;
    char *disk_hash;    /* SHA-256 of the bytes */
    int disk_missing;   /* the file was deleted or moved away */
    int disk_conflict;  /* changed on disk while the tab had unsaved changes: ask */
    int disk_gone_mod;  /* marked modified only because the file went away (no typing since) */
    int reloading;      /* the text is being replaced from disk */
    int paste_read;     /* the paste being handled came to the Read view */
    int read_keep_line; /* after a reload: source line to bring back to the top of the Read view */
    /* editing in the Read view (see "Editing in the Read view" below) */
    GArray *blks;       /* rblk of each block, parallel to marks */
    int wys_dirty;      /* block whose text changed in the Read view, -1 = none */
    guint wys_timer;    /* writes that block back after a pause */
    GtkTextBuffer *cell_dirty; /* table cell whose text changed */
    guint cell_timer;
    int wys_busy;       /* the program itself changes the Read buffer */
    int wys_writing;    /* a Read view change is being written into the source */
    int ins_k;          /* block of the insertion being made */
    GtkTextMark *pend;  /* an empty new paragraph that exists once something is typed */
    int pend_k;         /* Backspace on it puts the caret at the end of this block, -1 = stays */
    int pend_line;      /* the source line the new block goes on (in front of what is there) */
    int pend_sep;       /* a blank line is needed in front of it */
    char pend_pfx[128]; /* its container prefix ("> ", list indentation) */
    int raw_line, raw_last; /* blocks shown as Markdown source: lines raw_line..raw_last, -1 = none */
    int raw_note;       /* the source region is a footnote: it is shown with the notes */
    int raw_done;       /* rendering: the region was written */
    guint raw_idle;     /* closes the region after the caret left it */
    unsigned ins_toggle; /* Ctrl+B... without a selection: MD_RUN_* flags flipped for the next typing */
    int ins_at;         /* where that typing goes */
    guint flush_idle;
    int no_welcome;     /* everything was deleted in the Read view: an empty page, no hint */
    int btn1;           /* the left button is down in the Read view */
    int clicked;        /* a click just placed the caret (a picture or the like opens as source) */
    double keep_y;      /* where the caret was on screen before rendering again */
    guint keep_idle;
    int undo_dir;       /* the Read view's pending Ctrl+Z (0) or Ctrl+Y (1) */
} doc;

/* ---- application state --------------------------------------------------- */

static GtkApplication *g_app;
static GtkWidget *g_win, *g_header, *g_notebook, *g_status, *g_zoom_label, *g_btn_edit, *g_btn_read, *g_theme_btn;
static GtkWidget *g_search_bar, *g_search_entry;
static GtkWidget *g_path_btn, *g_path_label;
static int g_fmt_bar = 1; /* the formatting toolbar is shown */
static int g_autosave;    /* Auto Save: documents with a path save themselves */
static int g_syntax = 1;  /* syntax coloring of the Edit view */
static int g_in_prompt;   /* a save prompt is open (no Auto Save on focus loss then) */
static char *g_note;      /* a short message shown in the status bar for a few seconds */
static guint g_note_timer;
static GtkCssProvider *g_css;
static int g_view = VIEW_EDIT, g_theme = THEME_SYSTEM, g_zoom = 100, g_switching;
static char *g_settings_path;

/* Files sidebar (left): lazy file tree of the workspace folder. */
enum { TC_NAME, TC_PATH, TC_DIR, TC_MD, TC_N };
#define TREE_MIN_WIDTH 160
#define TREE_MAX_ENTRIES 5000
static GtkWidget *g_paned, *g_side, *g_tree, *g_tree_stack, *g_tree_head, *g_tree_icon, *g_tree_menu, *g_tree_follow;
static GtkTreeStore *g_tree_store;
static int g_tree_open, g_tree_width = 240, g_tree_dbl, g_tree_press_exp;
static char *g_tree_root; /* pinned folder, NULL = follow the open file */
static char *g_tree_cur;  /* folder the tree shows now */
static char *g_tree_press;

/* The sidebar shows either the files or the outline (the headings of the
 * active document). */
enum { SIDE_FILES = 0, SIDE_OUTLINE = 1 };
static int g_side_mode = SIDE_FILES;
static GtkWidget *g_side_stack, *g_side_btn_files, *g_side_btn_outline, *g_outline, *g_outline_stack;
static GArray *g_outline_lines; /* source line of each row of the outline */
static guint g_outline_timer;

/* Closed tabs, newest last, for Ctrl+Shift+T: saved documents by path,
 * never saved ones by their text. */
typedef struct closed_tab {
    char *path, *text;
} closed_tab;
static GQueue g_closed = G_QUEUE_INIT;
#define CLOSED_MAX 25

typedef struct palette {
    const char *bg, *fg, *muted, *heading, *link, *code_bg, *quote, *rule, *head_bg, *bar;
} palette;

static const palette light_pal = {"#ffffff", "#1f2328", "#6e7781", "#1f2328", "#0969da",
                                  "#f0f2f5", "#59636e", "#d1d9e0", "#f6f8fa", "#f6f7f9"};
static const palette dark_pal = {"#16181d", "#e6edf3", "#9198a1", "#f0f6fc", "#4493f8",
                                 "#262b33", "#9198a1", "#3d444d", "#22272e", "#1e2127"};
static const palette night_pal = {"#000000", "#c8c8c8", "#8c8c8c", "#e6e6e6", "#6ea0f0",
                                  "#141414", "#8c8c8c", "#2a2a2a", "#111111", "#0a0a0a"};

static int is_dark(void)
{
    if (g_theme == THEME_DARK || g_theme == THEME_NIGHT) return 1;
    if (g_theme == THEME_LIGHT) return 0;
    gboolean dark = FALSE;
    g_object_get(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", &dark, NULL);
    char *name = NULL;
    g_object_get(gtk_settings_get_default(), "gtk-theme-name", &name, NULL);
    int d = dark || (name && strstr(name, "dark"));
    g_free(name);
    return d;
}

static const palette *pal(void) { return g_theme == THEME_NIGHT ? &night_pal : is_dark() ? &dark_pal : &light_pal; }

static doc *current_doc(void)
{
    int n = gtk_notebook_get_current_page(GTK_NOTEBOOK(g_notebook));
    if (n < 0) return NULL;
    GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(g_notebook), n);
    return page ? (doc *)g_object_get_data(G_OBJECT(page), "doc") : NULL;
}

static doc *nth_doc(int i)
{
    GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(g_notebook), i);
    return page ? (doc *)g_object_get_data(G_OBJECT(page), "doc") : NULL;
}

static char *buffer_text(GtkTextBuffer *b)
{
    GtkTextIter s, e;
    gtk_text_buffer_get_bounds(b, &s, &e);
    return gtk_text_buffer_get_text(b, &s, &e, FALSE);
}

static void tree_sync(const doc *d);
static void tree_refresh(void);
static void wys_flush(doc *d);
static void wys_cancel(doc *d);
static void wys_flush_all(void);
static void hl_schedule(doc *d, guint ms);

static const char *doc_name(const doc *d) { return d->path ? strrchr(d->path, '/') ? strrchr(d->path, '/') + 1 : d->path : "Untitled"; }

/* ---- settings (~/.config/domdly/settings.ini) ----------------------------- */

static void settings_save(void)
{
    GKeyFile *k = g_key_file_new();
    g_key_file_set_integer(k, "view", "mode", g_view);
    g_key_file_set_integer(k, "view", "theme", g_theme);
    g_key_file_set_integer(k, "view", "zoom", g_zoom);
    g_key_file_set_boolean(k, "view", "tree_open", g_tree_open);
    g_key_file_set_boolean(k, "view", "format_bar", g_fmt_bar);
    g_key_file_set_integer(k, "view", "tree_width", g_tree_width);
    g_key_file_set_string(k, "view", "tree_root", g_tree_root ? g_tree_root : "");
    g_key_file_set_string(k, "view", "side_mode", g_side_mode == SIDE_OUTLINE ? "outline" : "files");
    g_key_file_set_boolean(k, "edit", "auto_save", g_autosave);
    g_key_file_set_boolean(k, "view", "syntax", g_syntax);
    int n =gtk_notebook_get_n_pages(GTK_NOTEBOOK(g_notebook));
    GPtrArray *tabs = g_ptr_array_new();
    int active = 0;
    for (int i = 0; i < n; i++) {
        doc *d = nth_doc(i);
        if (!d || !d->path) continue;
        if (i == gtk_notebook_get_current_page(GTK_NOTEBOOK(g_notebook))) active = (int)tabs->len;
        g_ptr_array_add(tabs, d->path);
    }
    g_key_file_set_string_list(k, "session", "tabs", (const char *const *)tabs->pdata, tabs->len);
    g_key_file_set_integer(k, "session", "active", active);
    g_ptr_array_free(tabs, TRUE);
    char *dir = g_path_get_dirname(g_settings_path);
    g_mkdir_with_parents(dir, 0700);
    g_free(dir);
    g_key_file_save_to_file(k, g_settings_path, NULL);
    g_key_file_free(k);
}

/* ---- theme and CSS -------------------------------------------------------- */

static void apply_css(void)
{
    const palette *p = pal();
    g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", is_dark(), NULL);
    char *css = g_strdup_printf("textview, textview text { background-color: %s; color: %s; font-size: %.1fpt; }\n"
                                "textview.edit, textview.edit text { font-family: monospace; }\n"
                                ".domdly-bar { background-color: %s; padding: 2px 8px; }\n"
                                ".domdly-cell { border: 1px solid %s; }\n"
                                ".domdly-head { background-color: %s; font-weight: bold; }\n"
                                ".domdly-side { background-color: %s; border-right: 1px solid %s; }\n"
                                "treeview.domdly-tree, treeview.domdly-tree:backdrop { background-color: %s; }\n"
                                "treeview.domdly-tree:selected, treeview.domdly-tree:selected:focus, "
                                "treeview.domdly-tree:selected:backdrop { background-color: %s; color: %s; }\n"
                                ".domdly-sidehead { background-image: none; background-color: transparent; border: none; "
                                "border-radius: 0; box-shadow: none; padding: 5px 10px; font-weight: bold; color: %s; }\n"
                                ".domdly-sidehead:hover { background-color: %s; }\n"
                                "button.domdly-seg:checked { background-image: none; background-color: #2f6feb; "
                                "color: #ffffff; }\n"
                                ".domdly-fmt { background-color: %s; border-bottom: 1px solid %s; padding: 3px 28px; }\n"
                                ".domdly-fmt button { min-height: 0; min-width: 0; padding: 3px 7px; color: %s; }\n"
                                ".domdly-fmt button:hover { color: %s; }\n"
                                ".domdly-fmt separator { margin: 6px 5px; }\n"
                                ".domdly-fmt button:disabled { opacity: 0.35; }\n"
                                "%s",
                                p->bg, p->fg, 11.0 * g_zoom / 100.0, p->bar, p->rule, p->head_bg, p->bar, p->rule, p->bar,
                                p->rule, p->fg, p->fg, p->rule, p->bg, p->rule, p->muted, p->fg,
                                g_theme == THEME_NIGHT ? "window, headerbar, notebook, notebook header, notebook tab "
                                                         "{ background-color: #0a0a0a; background-image: none; color: #d6d6d6; }\n"
                                                       : "");
    char *more = g_strdup_printf(".domdly-sideswitch { margin: 6px 8px 4px 8px; }\n"
                                 ".domdly-sideswitch button { min-height: 0; padding: 2px 8px; }\n"
                                 "list.domdly-outline, list.domdly-outline row { background-color: %s; }\n"
                                 "list.domdly-outline row:hover { background-color: %s; }\n"
                                 "list.domdly-outline row:selected, list.domdly-outline row:selected:focus "
                                 "{ background-color: %s; color: %s; }\n"
                                 ".domdly-ol1 { font-weight: bold; }\n"
                                 ".domdly-ol2 { font-weight: 600; }\n"
                                 ".domdly-ol4, .domdly-ol5, .domdly-ol6 { color: %s; }\n"
                                 ".domdly-slash list row { padding: 4px 10px; }\n"
                                 ".domdly-slash .domdly-hint { font-size: 90%%; }\n"
                                 ".domdly-props { background-color: %s; border: 1px solid %s; border-radius: 6px; }\n"
                                 ".domdly-props label { font-size: 90%%; }\n"
                                 ".domdly-props label.domdly-prop-key { color: %s; }\n"
                                 ".domdly-cell textview, .domdly-cell textview text { background-color: transparent; }\n"
                                 ".domdly-head textview text { font-weight: bold; }\n",
                                 p->bar, p->head_bg, p->rule, p->fg, p->muted, p->head_bg, p->rule, p->muted);
    char *all = g_strconcat(css, more, NULL);
    gtk_css_provider_load_from_data(g_css, all, -1, NULL);
    g_free(all);
    g_free(more);
    g_free(css);
}

/* ---- the Read view --------------------------------------------------------- */

typedef struct render_ctx {
    doc *d;
    GtkTextBuffer *buf; /* the Read view, or a table cell */
    const char *src;    /* the source being shown */
    size_t src_len;
    GtkTextIter it;
    GtkTextTag *stack[16];
    int depth;
    int list_depth;
    int quote;
    char *base_dir;
} render_ctx;

static GtkTextTag *tag(doc *d, const char *name)
{
    GtkTextTagTable *t = gtk_text_buffer_get_tag_table(d->rbuf);
    return gtk_text_tag_table_lookup(t, name);
}

/* Tags are created once per buffer; their colours follow the theme. */
static void ensure_tags(doc *d)
{
    const palette *p = pal();
    static const double scale[6] = {2.0, 1.6, 1.35, 1.18, 1.05, 1.0};
    GtkTextTagTable *t = gtk_text_buffer_get_tag_table(d->rbuf);
    if (!gtk_text_tag_table_lookup(t, "bold")) {
        gtk_text_buffer_create_tag(d->rbuf, "bold", "weight", PANGO_WEIGHT_BOLD, NULL);
        gtk_text_buffer_create_tag(d->rbuf, "italic", "style", PANGO_STYLE_ITALIC, NULL);
        gtk_text_buffer_create_tag(d->rbuf, "strike", "strikethrough", TRUE, NULL);
        gtk_text_buffer_create_tag(d->rbuf, "code", "family", "monospace", NULL);
        gtk_text_buffer_create_tag(d->rbuf, "link", "underline", PANGO_UNDERLINE_SINGLE, NULL);
        gtk_text_buffer_create_tag(d->rbuf, "para", "pixels-below-lines", 10, NULL);
        gtk_text_buffer_create_tag(d->rbuf, "tight", "pixels-below-lines", 3, NULL);
        /* tag margins replace the view's margin (READ_MARGIN), they do not add to it */
        gtk_text_buffer_create_tag(d->rbuf, "codeblock", "family", "monospace", "left-margin", READ_MARGIN + 16,
                                   "right-margin", READ_MARGIN + 16,
                                   "pixels-above-lines", 4, "pixels-below-lines", 12, NULL);
        gtk_text_buffer_create_tag(d->rbuf, "quote", "left-margin", READ_MARGIN + 24, NULL);
        gtk_text_buffer_create_tag(d->rbuf, "muted", NULL);
        gtk_text_buffer_create_tag(d->rbuf, "center", "justification", GTK_JUSTIFY_CENTER, NULL);
        gtk_text_buffer_create_tag(d->rbuf, "right", "justification", GTK_JUSTIFY_RIGHT, NULL);
        for (int i = 1; i <= 6; i++) {
            char name[8];
            g_snprintf(name, sizeof name, "h%d", i);
            gtk_text_buffer_create_tag(d->rbuf, name, "weight", PANGO_WEIGHT_BOLD, "scale", scale[i - 1],
                                       "pixels-above-lines", i <= 2 ? 18 : 12, "pixels-below-lines", 8, NULL);
        }
        for (int i = 1; i <= 8; i++) {
            char name[8];
            g_snprintf(name, sizeof name, "li%d", i);
            gtk_text_buffer_create_tag(d->rbuf, name, "left-margin", READ_MARGIN + 6 + 24 * i, "indent", -22, NULL);
        }
        /* footnotes: a raised small number in the text, the notes at the end in a smaller font */
        gtk_text_buffer_create_tag(d->rbuf, "fnref", "rise", 5 * PANGO_SCALE, "scale", 0.72, NULL);
        gtk_text_buffer_create_tag(d->rbuf, "notes", "scale", 0.88, NULL);
        gtk_text_buffer_create_tag(d->rbuf, "notesrule", "pixels-above-lines", 22, "pixels-below-lines", 6, NULL);
        gtk_text_buffer_create_tag(d->rbuf, "props", "pixels-below-lines", 14, NULL);
        /* blocks opened as Markdown source (pictures, HTML, front matter, footnotes) */
        gtk_text_buffer_create_tag(d->rbuf, "rawsrc", "family", "monospace", "left-margin", READ_MARGIN + 16,
                                   "right-margin", READ_MARGIN + 16, "pixels-above-lines", 4, "pixels-below-lines", 12,
                                   NULL);
    }
    g_object_set(tag(d, "rawsrc"), "paragraph-background", p->code_bg, NULL);
    g_object_set(tag(d, "fnref"), "foreground", p->link, NULL);
    g_object_set(tag(d, "link"), "foreground", p->link, NULL);
    g_object_set(tag(d, "code"), "background", p->code_bg, NULL);
    g_object_set(tag(d, "codeblock"), "paragraph-background", p->code_bg, NULL);
    g_object_set(tag(d, "quote"), "foreground", p->quote, NULL);
    g_object_set(tag(d, "muted"), "foreground", p->muted, NULL);
    for (int i = 1; i <= 6; i++) {
        char name[8];
        g_snprintf(name, sizeof name, "h%d", i);
        g_object_set(tag(d, name), "foreground", i == 6 ? p->muted : p->heading, NULL);
    }
}

static void insert(render_ctx *c, const char *s, gssize n)
{
    GtkTextMark *m = gtk_text_buffer_create_mark(c->buf, NULL, &c->it, TRUE);
    gtk_text_buffer_insert(c->buf, &c->it, s, n);
    GtkTextIter start;
    gtk_text_buffer_get_iter_at_mark(c->buf, &start, m);
    for (int i = 0; i < c->depth; i++) gtk_text_buffer_apply_tag(c->buf, c->stack[i], &start, &c->it);
    gtk_text_buffer_delete_mark(c->buf, m);
}

static void push(render_ctx *c, GtkTextTag *t)
{
    if (t && c->depth < 16) c->stack[c->depth++] = t;
}

static void pop(render_ctx *c, int to) { c->depth = to; }

static void inlines(render_ctx *c, const md_node *parent);

static void insert_image(render_ctx *c, const md_node *n)
{
    char *path = NULL;
    if (n->url && md_url_is_safe(n->url, 1) && !strstr(n->url, "://")) {
        char *unesc = g_uri_unescape_string(n->url, NULL);
        path = g_path_is_absolute(unesc ? unesc : n->url) ? g_strdup(unesc ? unesc : n->url)
                                                         : g_build_filename(c->base_dir, unesc ? unesc : n->url, NULL);
        g_free(unesc);
    }
    GdkPixbuf *pb = path ? gdk_pixbuf_new_from_file(path, NULL) : NULL;
    g_free(path);
    if (pb) {
        int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb), maxw = 760 * g_zoom / 100;
        if (n->width > 0 && n->width * g_zoom / 100 < maxw) maxw = n->width * g_zoom / 100; /* width="..." */
        if (w > maxw) {
            GdkPixbuf *s = gdk_pixbuf_scale_simple(pb, maxw, h * maxw / w, GDK_INTERP_BILINEAR);
            g_object_unref(pb);
            pb = s;
        }
        /* the picture takes the surrounding tags too (alignment, list indent) */
        GtkTextMark *m = gtk_text_buffer_create_mark(c->buf, NULL, &c->it, TRUE);
        gtk_text_buffer_insert_pixbuf(c->buf, &c->it, pb);
        GtkTextIter start;
        gtk_text_buffer_get_iter_at_mark(c->buf, &start, m);
        for (int i = 0; i < c->depth; i++) gtk_text_buffer_apply_tag(c->buf, c->stack[i], &start, &c->it);
        gtk_text_buffer_delete_mark(c->buf, m);
        g_object_unref(pb);
        return;
    }
    mdbuf alt;
    mdbuf_init(&alt);
    md_plain_text(n, &alt);
    int keep = c->depth;
    push(c, tag(c->d, "muted"));
    insert(c, "[Image", -1);
    if (alt.len) {
        insert(c, ": ", -1);
        insert(c, alt.data, (gssize)alt.len);
    }
    insert(c, "]", -1);
    pop(c, keep);
    mdbuf_free(&alt);
}

static void inline_node(render_ctx *c, const md_node *n)
{
    int keep = c->depth;
    switch (n->type) {
    case MD_TEXT: insert(c, n->text, (gssize)n->len); break;
    case MD_SOFTBREAK: insert(c, " ", 1); break;
    case MD_LINEBREAK: insert(c, "\n", 1); break;
    case MD_CODE:
        push(c, tag(c->d, "code"));
        insert(c, n->text, (gssize)n->len);
        break;
    case MD_EMPH:
        push(c, tag(c->d, "italic"));
        inlines(c, n);
        break;
    case MD_STRONG:
        push(c, tag(c->d, "bold"));
        inlines(c, n);
        break;
    case MD_STRIKE:
        push(c, tag(c->d, "strike"));
        inlines(c, n);
        break;
    case MD_LINK:
        if (n->url && md_url_is_safe(n->url, 0)) {
            GtkTextTag *t = gtk_text_buffer_create_tag(c->buf, NULL, NULL);
            g_object_set_data_full(G_OBJECT(t), "url", g_strdup(n->url), g_free);
            push(c, tag(c->d, "link"));
            push(c, t);
        }
        inlines(c, n);
        break;
    case MD_IMAGE: insert_image(c, n); break;
    case MD_FOOTNOTE_REF: { /* a raised number; a click jumps to the note at the end */
        char num[16];
        g_snprintf(num, sizeof num, "%d", n->start);
        GtkTextTag *t = gtk_text_buffer_create_tag(c->buf, NULL, NULL);
        g_object_set_data(G_OBJECT(t), "note", GINT_TO_POINTER(n->start));
        if (n->info) { /* the label, so the run reader can write "[^label]" back */
            mdbuf u;
            mdbuf_init(&u);
            md_footnote_link(n->info, strlen(n->info), &u);
            g_object_set_data_full(G_OBJECT(t), "fnurl", g_strndup(u.data ? u.data : "", u.len), g_free);
            mdbuf_free(&u);
        }
        push(c, tag(c->d, "fnref"));
        push(c, t);
        insert(c, num, -1);
        break;
    }
    case MD_HTML_INLINE:
        if (n->len >= 4 && g_ascii_strncasecmp(n->text, "<br", 3) == 0) insert(c, "\n", 1);
        break;
    default: inlines(c, n); break;
    }
    pop(c, keep);
}

static void inlines(render_ctx *c, const md_node *parent)
{
    for (const md_node *n = parent->first; n; n = n->next) inline_node(c, n);
}

/* What each block of the Read view stands for, so it can be edited like a
 * document and written back as Markdown (the same model as rendering with
 * block markers on Windows). Kept parallel to doc.marks. */
enum { RB_NONE, RB_PARA, RB_HEADING, RB_ITEM, RB_CODE, RB_TABLE, RB_HR, RB_META, RB_VERBATIM, RB_RAW };
typedef struct rblk {
    int kind, editable;
    int line, end;   /* source lines of the block's own text */
    int cline, cend; /* code blocks: the content lines (without fences) */
    int level, setext, task, note, top;
    char pfx[128];   /* first line prefix, the block's own syntax included */
    char cpfx[128];  /* container prefix only ("> ", list indentation) */
    char cont[128];  /* prefix of continuation lines */
    GtkTextMark *s, *e; /* its editable text in the Read view: [s, e) */
    GtkWidget *grid; /* tables: the grid of cells */
} rblk;

static rblk *blk(doc *d, int k) { return &g_array_index(d->blks, rblk, k); }

static const char *src_line_at(const char *src, size_t n, int line, size_t *len)
{
    size_t i = 0;
    for (int cur = 0; cur < line; cur++) {
        while (i < n && src[i] != '\n') i++;
        if (i >= n) {
            *len = 0;
            return NULL;
        }
        i++;
    }
    size_t e = i;
    while (e < n && src[e] != '\n') e++;
    *len = e - i;
    return src + i;
}

static size_t skip_blanks(const char *s, size_t n, size_t i)
{
    while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
    return i;
}

/* The list marker of an item's first line: "- ", "12. ", "- [x] " ... */
static size_t skip_item_marker(const char *s, size_t n, size_t i, int task)
{
    i = skip_blanks(s, n, i);
    if (i < n && s[i] >= '0' && s[i] <= '9') {
        while (i < n && s[i] >= '0' && s[i] <= '9') i++;
        if (i < n && (s[i] == '.' || s[i] == ')')) i++;
    } else if (i < n && (s[i] == '-' || s[i] == '+' || s[i] == '*')) {
        i++;
    }
    i = skip_blanks(s, n, i);
    if (task && i + 2 < n && s[i] == '[' && s[i + 2] == ']') i = skip_blanks(s, n, i + 3);
    return i;
}

/* Length of the container prefix (block quotes, list items) of `line` for a
 * block inside node's ancestors. */
static size_t skip_containers(const char *s, size_t n, const md_node *node, int line)
{
    const md_node *chain[64];
    int depth = 0;
    for (const md_node *p = node->parent; p && p->type != MD_DOCUMENT && depth < 64; p = p->parent) chain[depth++] = p;
    size_t i = 0;
    while (depth-- > 0) {
        const md_node *a = chain[depth];
        if (a->type == MD_BLOCKQUOTE) {
            size_t j = i, k = 0;
            while (j < n && s[j] == ' ' && k < 3) j++, k++;
            if (j < n && s[j] == '>') {
                j++;
                if (j < n && s[j] == ' ') j++;
                i = j;
            }
        } else if (a->type == MD_ITEM) {
            i = a->line == line ? skip_item_marker(s, n, i, a->task) : skip_blanks(s, n, i);
        }
    }
    return i;
}

static int has_unsafe_inline(const md_node *n)
{
    for (const md_node *c = n->first; c; c = c->next)
        if (c->type == MD_IMAGE || c->type == MD_HTML_INLINE || c->from_html || has_unsafe_inline(c)) return 1;
    return 0;
}

static void set_prefix(char *dst, const char *s, size_t n)
{
    if (n > 127) n = 127;
    memcpy(dst, s, n);
    dst[n] = 0;
}

/* Fills in what block n is, from the node and its source line. */
static void blk_describe(rblk *b, const md_node *n, const char *src, size_t src_len)
{
    b->line = n->line;
    b->end = n->end_line >= n->line ? n->end_line : n->line;
    b->editable = 1;
    b->top = n->parent && n->parent->type == MD_DOCUMENT;
    const md_node *inl = n;
    switch (n->type) {
    case MD_PARAGRAPH: b->kind = RB_PARA; break;
    case MD_HEADING:
        b->kind = RB_HEADING;
        b->level = n->level;
        break;
    case MD_ITEM:
        b->kind = RB_ITEM;
        b->task = n->task;
        if (n->first && n->first->type == MD_PARAGRAPH && n->first->line == n->line) {
            inl = n->first;
            b->end = n->first->end_line;
        } else if (n->first) {
            b->editable = 0; /* an item that starts with a code block or a list */
        } else {
            b->end = n->line;
        }
        break;
    case MD_CODE_BLOCK: b->kind = RB_CODE; break;
    case MD_TABLE: b->kind = RB_TABLE; b->editable = 0; inl = NULL; break;
    case MD_THEMATIC_BREAK: b->kind = RB_HR; b->editable = 0; inl = NULL; break;
    case MD_HTML_BLOCK: b->kind = RB_VERBATIM; b->editable = 0; inl = NULL; break;
    case MD_FRONT_MATTER:
    case MD_FOOTNOTE_DEF:
        b->kind = RB_META;
        b->note = n->type == MD_FOOTNOTE_DEF;
        b->editable = 0;
        inl = NULL;
        break;
    default: b->editable = 0; inl = NULL; break;
    }
    if (inl && has_unsafe_inline(inl)) b->editable = 0; /* pictures and HTML: edited as Markdown */
    size_t len;
    const char *s = src ? src_line_at(src, src_len, b->line, &len) : NULL;
    if (!s) {
        b->editable = 0;
        return;
    }
    size_t c = skip_containers(s, len, n, b->line), own = c;
    set_prefix(b->cpfx, s, c);
    switch (b->kind) {
    case RB_HEADING: {
        size_t j = skip_blanks(s, len, c);
        if (j < len && s[j] == '#') {
            while (j < len && s[j] == '#') j++;
            own = skip_blanks(s, len, j);
        } else {
            b->setext = 1;
            own = j;
        }
        break;
    }
    case RB_ITEM: own = skip_item_marker(s, len, c, b->task); break;
    case RB_PARA: own = skip_blanks(s, len, c); break;
    case RB_CODE: {
        size_t j = skip_blanks(s, len, c);
        if (j + 2 < len && ((s[j] == '`' && s[j + 1] == '`' && s[j + 2] == '`') || (s[j] == '~' && s[j + 1] == '~' && s[j + 2] == '~'))) {
            b->cline = b->line + 1; /* fenced: the content sits between the fence lines */
            b->cend = b->end;
            size_t el;
            const char *e = src_line_at(src, src_len, b->end, &el);
            size_t k = e ? skip_blanks(e, el, skip_containers(e, el, n, b->end)) : 0;
            if (b->end > b->line && e && k < el && (e[k] == '`' || e[k] == '~')) b->cend = b->end - 1;
            set_prefix(b->cont, s, j);
        } else { /* indented */
            b->cline = b->line;
            b->cend = b->end;
            char tmp[160];
            g_snprintf(tmp, sizeof tmp, "%s    ", b->cpfx);
            set_prefix(b->cont, tmp, strlen(tmp));
        }
        break;
    }
    default: break;
    }
    if (own > 127) {
        b->editable = 0;
        return;
    }
    set_prefix(b->pfx, s, own);
    if (b->kind != RB_CODE) { /* continuation lines keep the quote markers and indent the rest */
        size_t k;
        for (k = 0; b->pfx[k]; k++) b->cont[k] = b->pfx[k] == '>' ? '>' : ' ';
        b->cont[k] = 0;
    }
}

static void mark_block(render_ctx *c, const md_node *n)
{
    GtkTextMark *m = gtk_text_buffer_create_mark(c->d->rbuf, NULL, &c->it, TRUE);
    g_ptr_array_add(c->d->marks, m);
    int line = n->line;
    g_array_append_val(c->d->mark_lines, line);
    rblk b;
    memset(&b, 0, sizeof b);
    blk_describe(&b, n, c->src, c->src_len);
    b.s = gtk_text_buffer_create_mark(c->d->rbuf, NULL, &c->it, TRUE);
    /* left gravity while rendering (text is added behind it); render_read()
       gives it right gravity afterwards, so typing at the end extends the block */
    b.e = gtk_text_buffer_create_mark(c->d->rbuf, NULL, &c->it, TRUE);
    g_array_append_val(c->d->blks, b);
}

/* The editable text of the last block starts / ends here. */
static void blk_text_start(render_ctx *c)
{
    if (!c->d->blks->len) return;
    rblk *b = blk(c->d, (int)c->d->blks->len - 1);
    gtk_text_buffer_move_mark(c->d->rbuf, b->s, &c->it);
    gtk_text_buffer_move_mark(c->d->rbuf, b->e, &c->it);
}

static void blk_text_end(render_ctx *c)
{
    if (!c->d->blks->len) return;
    gtk_text_buffer_move_mark(c->d->rbuf, blk(c->d, (int)c->d->blks->len - 1)->e, &c->it);
}

static void blocks(render_ctx *c, const md_node *parent);
static void block(render_ctx *c, const md_node *n);

static void cell_changed(GtkTextBuffer *b, gpointer data);
static gboolean cell_key(GtkWidget *w, GdkEventKey *ev, gpointer data);
static void cell_popup(GtkTextView *v, GtkWidget *popup, gpointer data);
static void cell_paste(GtkTextView *v, gpointer data);
static gboolean cell_focus_in(GtkWidget *w, GdkEventFocus *ev, gpointer data);

/* Pixel width a cell asks for: its text on one line, at most about 40
 * characters (longer text wraps). */
#define CELL_PAD_X 10 /* a cell's padding (an event box does not apply CSS padding to its child) */
#define CELL_PAD_Y 4

static int cell_width(GtkWidget *view, const char *text, int bold)
{
    PangoLayout *l = gtk_widget_create_pango_layout(view, text && *text ? text : "M");
    int w = 0, h = 0, mw = 0;
    if (bold) { /* header cells are drawn bold */
        PangoAttrList *at = pango_attr_list_new();
        pango_attr_list_insert(at, pango_attr_weight_new(PANGO_WEIGHT_BOLD));
        pango_layout_set_attributes(l, at);
        pango_attr_list_unref(at);
    }
    pango_layout_get_pixel_size(l, &w, &h);
    pango_layout_set_text(l, "MMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMMM", -1);
    pango_layout_get_pixel_size(l, &mw, &h);
    g_object_unref(l);
    if (w > mw * 3 / 4) w = mw * 3 / 4;
    return w + 6 + 2 * CELL_PAD_X;
}

/* Every cell is a small text view with its own buffer that shares the Read
 * view's tag table, so the cell text is drawn and read back exactly like the
 * text around the table. Cells of tables inside quotes or lists are not
 * editable (their source lines carry a prefix). */
static void block_table(render_ctx *c, const md_node *t)
{
    GtkTextChildAnchor *a = gtk_text_buffer_create_child_anchor(c->d->rbuf, &c->it);
    GtkWidget *grid = gtk_grid_new();
    rblk *tb = blk(c->d, (int)c->d->blks->len - 1);
    tb->grid = grid;
    int k = (int)c->d->blks->len - 1, r = 0;
    for (const md_node *row = t->first; row; row = row->next, r++) {
        int col = 0;
        for (const md_node *cell = row->first; cell; cell = cell->next, col++) {
            GtkTextBuffer *cb = gtk_text_buffer_new(gtk_text_buffer_get_tag_table(c->d->rbuf));
            render_ctx cc;
            memset(&cc, 0, sizeof cc);
            cc.d = c->d;
            cc.buf = cb;
            cc.base_dir = c->base_dir;
            gtk_text_buffer_get_start_iter(cb, &cc.it);
            inlines(&cc, cell);
            GtkWidget *v = gtk_text_view_new_with_buffer(cb);
            g_object_unref(cb);
            gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(v), GTK_WRAP_WORD_CHAR);
            gtk_text_view_set_justification(GTK_TEXT_VIEW(v), cell->align == MD_ALIGN_RIGHT    ? GTK_JUSTIFY_RIGHT
                                                              : cell->align == MD_ALIGN_CENTER ? GTK_JUSTIFY_CENTER
                                                                                               : GTK_JUSTIFY_LEFT);
            int editable = tb->top && !has_unsafe_inline(cell);
            gtk_text_view_set_editable(GTK_TEXT_VIEW(v), editable);
            gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(v), editable);
            gtk_text_view_set_accepts_tab(GTK_TEXT_VIEW(v), FALSE);
            char *plain = buffer_text(cb);
            gtk_text_view_set_left_margin(GTK_TEXT_VIEW(v), CELL_PAD_X);
            gtk_text_view_set_right_margin(GTK_TEXT_VIEW(v), CELL_PAD_X);
            gtk_text_view_set_top_margin(GTK_TEXT_VIEW(v), CELL_PAD_Y);
            gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(v), CELL_PAD_Y);
            gtk_widget_set_size_request(v, cell_width(v, plain, row->header), -1);
            g_free(plain);
            g_object_set_data(G_OBJECT(cb), "doc", c->d);
            g_object_set_data(G_OBJECT(cb), "row", GINT_TO_POINTER(r));
            g_object_set_data(G_OBJECT(cb), "col", GINT_TO_POINTER(col));
            g_object_set_data(G_OBJECT(cb), "blk", GINT_TO_POINTER(k));
            g_object_set_data(G_OBJECT(v), "doc", c->d);
            g_signal_connect(cb, "changed", G_CALLBACK(cell_changed), c->d);
            g_signal_connect(v, "key-press-event", G_CALLBACK(cell_key), c->d);
            g_signal_connect(v, "populate-popup", G_CALLBACK(cell_popup), c->d);
            g_signal_connect(v, "paste-clipboard", G_CALLBACK(cell_paste), c->d);
            g_signal_connect(v, "focus-in-event", G_CALLBACK(cell_focus_in), c->d);
            GtkWidget *box = gtk_event_box_new(); /* draws the border and the header background */
            GtkStyleContext *sc = gtk_widget_get_style_context(box);
            gtk_style_context_add_class(sc, "domdly-cell");
            if (row->header) gtk_style_context_add_class(sc, "domdly-head");
            gtk_container_add(GTK_CONTAINER(box), v);
            gtk_grid_attach(GTK_GRID(grid), box, col, r, 1, 1);
        }
    }
    gtk_widget_show_all(grid);
    gtk_text_view_add_child_at_anchor(GTK_TEXT_VIEW(c->d->read), grid, a);
    blk_text_end(c); /* [s, e) holds the anchor: the caret can stand in front of it or behind it */
    insert(c, "\n", 1);
}

/* The text view of cell (row, col) of the grid of a table, or NULL. */
static GtkWidget *grid_cell(GtkWidget *grid, int row, int col)
{
    GtkWidget *box = grid ? gtk_grid_get_child_at(GTK_GRID(grid), col, row) : NULL;
    return box ? gtk_bin_get_child(GTK_BIN(box)) : NULL;
}

static gboolean on_props_press(GtkWidget *w, GdkEventButton *ev, gpointer data);

/* YAML front matter: a small muted box of key / value rows at the top, like
 * Obsidian's properties, anchored in the text the way tables are. */
static void block_props(render_ctx *c, const md_node *n)
{
    size_t count = 0;
    md_property *props = md_front_matter_properties(n, &count);
    if (!props) return; /* nothing to show; the block mark stays for the mapping */
    int start = gtk_text_iter_get_offset(&c->it);
    GtkTextChildAnchor *a = gtk_text_buffer_create_child_anchor(c->d->rbuf, &c->it);
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(grid), 28);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 4);
    gtk_widget_set_margin_start(grid, 14);
    gtk_widget_set_margin_end(grid, 14);
    gtk_widget_set_margin_top(grid, 9);
    gtk_widget_set_margin_bottom(grid, 9);
    for (size_t i = 0; i < count; i++) {
        GtkWidget *v = gtk_label_new(props[i].value);
        gtk_label_set_xalign(GTK_LABEL(v), 0);
        gtk_label_set_line_wrap(GTK_LABEL(v), TRUE);
        gtk_label_set_max_width_chars(GTK_LABEL(v), 64);
        gtk_label_set_selectable(GTK_LABEL(v), FALSE);
        if (props[i].key[0]) {
            GtkWidget *k = gtk_label_new(props[i].key);
            gtk_label_set_xalign(GTK_LABEL(k), 0);
            gtk_label_set_yalign(GTK_LABEL(k), 0);
            gtk_style_context_add_class(gtk_widget_get_style_context(k), "domdly-prop-key");
            gtk_grid_attach(GTK_GRID(grid), k, 0, (int)i, 1, 1);
            gtk_grid_attach(GTK_GRID(grid), v, 1, (int)i, 1, 1);
        } else { /* a line that is not "key: value" spans both columns */
            gtk_grid_attach(GTK_GRID(grid), v, 0, (int)i, 2, 1);
        }
    }
    md_properties_free(props, count);
    GtkWidget *box = gtk_event_box_new(); /* draws the background and the border */
    gtk_style_context_add_class(gtk_widget_get_style_context(box), "domdly-props");
    gtk_widget_set_size_request(box, 320, -1);
    gtk_container_add(GTK_CONTAINER(box), grid);
    gtk_widget_show_all(box);
    gtk_text_view_add_child_at_anchor(GTK_TEXT_VIEW(c->d->read), box, a);
    g_signal_connect(box, "button-press-event", G_CALLBACK(on_props_press), c->d); /* opens the source */
    blk_text_end(c);
    int keep = c->depth;
    push(c, tag(c->d, "props"));
    insert(c, "\n", 1);
    pop(c, keep);
    GtkTextIter from; /* the spacing below is a paragraph property: the anchor needs the tag too */
    gtk_text_buffer_get_iter_at_offset(c->d->rbuf, &from, start);
    gtk_text_buffer_apply_tag(c->d->rbuf, tag(c->d, "props"), &from, &c->it);
}

/* The referenced footnotes after the body, in number order (doc->note
 * chain): a short rule, then each note as a numbered paragraph in a smaller
 * font. Every note gets a block mark for its source line, and its mark is
 * kept in note_marks so a click on a reference can scroll to it. */
/* Blocks that cannot be written back faithfully (pictures, HTML, front
 * matter, footnotes) are edited as Markdown: the region raw_line..raw_last
 * is shown as its source text, editable, until the caret leaves it. */
static void block_raw(render_ctx *c)
{
    doc *d = c->d;
    d->raw_done = 1;
    GtkTextMark *m = gtk_text_buffer_create_mark(d->rbuf, NULL, &c->it, TRUE);
    g_ptr_array_add(d->marks, m);
    g_array_append_val(d->mark_lines, d->raw_line);
    rblk b;
    memset(&b, 0, sizeof b);
    b.kind = RB_RAW;
    b.editable = 1;
    b.top = 1;
    b.line = b.cline = d->raw_line;
    b.end = b.cend = d->raw_last;
    b.s = gtk_text_buffer_create_mark(d->rbuf, NULL, &c->it, TRUE);
    b.e = gtk_text_buffer_create_mark(d->rbuf, NULL, &c->it, TRUE);
    g_array_append_val(d->blks, b);
    GString *t = g_string_new("");
    for (int l = d->raw_line; l <= d->raw_last; l++) {
        size_t n;
        const char *p = src_line_at(c->src, c->src_len, l, &n);
        if (!p) break;
        if (l > d->raw_line) g_string_append_c(t, '\n');
        g_string_append_len(t, p, (gssize)n);
    }
    int keep = c->depth;
    c->depth = 0; /* plain source text, whatever surrounds it */
    push(c, tag(d, "rawsrc"));
    insert(c, t->str, (gssize)t->len);
    blk_text_end(c);
    insert(c, "\n", 1);
    c->depth = keep;
    g_string_free(t, TRUE);
}

static void block_notes(render_ctx *c, const md_node *doc_node)
{
    if (!doc_node->note) return;
    int keep = c->depth;
    push(c, tag(c->d, "muted"));
    push(c, tag(c->d, "notesrule"));
    insert(c, "────────────\n", -1);
    pop(c, keep);
    for (const md_node *def = doc_node->note; def; def = def->note) {
        if (c->d->raw_line >= 0 && c->d->raw_note && def->line >= c->d->raw_line && def->line <= c->d->raw_last) {
            if (!c->d->raw_done) block_raw(c); /* the note is being edited as Markdown */
            continue;
        }
        mark_block(c, def);
        g_ptr_array_add(c->d->note_marks, g_ptr_array_index(c->d->marks, c->d->marks->len - 1));
        push(c, tag(c->d, "notes"));
        push(c, tag(c->d, "li1"));
        int k2 = c->depth;
        push(c, tag(c->d, "tight"));
        char num[16];
        g_snprintf(num, sizeof num, "%d.  ", def->start);
        int k3 = c->depth;
        push(c, tag(c->d, "muted"));
        insert(c, num, -1);
        pop(c, k3);
        const md_node *child = def->first;
        if (child && child->type == MD_PARAGRAPH) {
            inlines(c, child);
            child = child->next;
        }
        blk_text_end(c);
        insert(c, "\n", 1);
        pop(c, k2);
        for (; child; child = child->next) block(c, child); /* more paragraphs, a list, code... */
        pop(c, keep);
    }
}

static void block_list(render_ctx *c, const md_node *list)
{
    int number = list->ordered ? list->start : 0;
    c->list_depth++;
    char tname[8];
    g_snprintf(tname, sizeof tname, "li%d", c->list_depth > 8 ? 8 : c->list_depth);
    for (const md_node *item = list->first; item; item = item->next, number++) {
        int keep = c->depth;
        push(c, tag(c->d, tname));
        push(c, tag(c->d, list->tight ? "tight" : "para"));
        mark_block(c, item);
        char bullet[32];
        /* the bullet hangs in the negative indent of the item tag */
        if (item->task) g_snprintf(bullet, sizeof bullet, "%s ", item->task == MD_TASK_DONE ? "☑" : "☐");
        else if (list->ordered) g_snprintf(bullet, sizeof bullet, "%d%c ", number, list->marker == ')' ? ')' : '.');
        else g_snprintf(bullet, sizeof bullet, "%s  ", (c->list_depth % 3) == 1 ? "•" : (c->list_depth % 3) == 2 ? "◦" : "▪");
        insert(c, bullet, -1);
        blk_text_start(c);
        const md_node *child = item->first;
        if (child && child->type == MD_PARAGRAPH && child->line == item->line) {
            inlines(c, child);
            child = child->next;
        }
        blk_text_end(c);
        insert(c, "\n", 1);
        pop(c, keep);
        for (; child; child = child->next) {
            int k2 = c->depth;
            push(c, tag(c->d, tname));
            if (child->type == MD_PARAGRAPH) {
                push(c, tag(c->d, "para"));
                mark_block(c, child);
                inlines(c, child);
                blk_text_end(c);
                insert(c, "\n", 1);
            } else if (child->type == MD_LIST) {
                pop(c, k2);
                block_list(c, child); /* nested list */
            } else {
                block(c, child); /* code block, quote... inside the item */
            }
            pop(c, k2);
        }
    }
    c->list_depth--;
}

static void block(render_ctx *c, const md_node *n)
{
    int keep = c->depth;
    switch (n->type) {
    case MD_PARAGRAPH:
        if (!n->from_html) mark_block(c, n);
        push(c, tag(c->d, "para"));
        if (n->align == MD_ALIGN_CENTER || n->align == MD_ALIGN_RIGHT)
            push(c, tag(c->d, n->align == MD_ALIGN_CENTER ? "center" : "right"));
        inlines(c, n);
        if (!n->from_html) blk_text_end(c);
        insert(c, "\n", 1);
        break;
    case MD_HEADING: {
        char name[8];
        g_snprintf(name, sizeof name, "h%d", n->level < 1 ? 1 : n->level > 6 ? 6 : n->level);
        if (!n->from_html) mark_block(c, n);
        push(c, tag(c->d, name));
        if (n->align == MD_ALIGN_CENTER || n->align == MD_ALIGN_RIGHT)
            push(c, tag(c->d, n->align == MD_ALIGN_CENTER ? "center" : "right"));
        inlines(c, n);
        if (!n->from_html) blk_text_end(c);
        insert(c, "\n", 1);
        break;
    }
    case MD_CODE_BLOCK: {
        mark_block(c, n);
        push(c, tag(c->d, "codeblock"));
        size_t len = n->len;
        while (len && n->text[len - 1] == '\n') len--;
        insert(c, n->text ? n->text : "", (gssize)len);
        blk_text_end(c);
        insert(c, "\n", 1);
        break;
    }
    case MD_THEMATIC_BREAK:
        mark_block(c, n);
        push(c, tag(c->d, "muted"));
        push(c, tag(c->d, "para"));
        insert(c, "─────────────────"
                  "───────────────",
               -1);
        blk_text_end(c);
        insert(c, "\n", 1);
        break;
    case MD_BLOCKQUOTE:
        push(c, tag(c->d, "quote"));
        blocks(c, n);
        break;
    case MD_LIST: block_list(c, n); break;
    case MD_TABLE:
        mark_block(c, n);
        block_table(c, n);
        break;
    case MD_FRONT_MATTER:
        mark_block(c, n);
        block_props(c, n);
        break;
    case MD_FOOTNOTE_DEF: break; /* shown with the notes at the end (block_notes) */
    case MD_HTML_BLOCK: {
        mark_block(c, n);
        if (n->from_html) { /* HTML shown through the nodes md_expand_html() made */
            int k = (int)c->d->blks->len - 1;
            blocks(c, n);
            gtk_text_buffer_move_mark(c->d->rbuf, blk(c->d, k)->e, &c->it);
            break;
        }
        push(c, tag(c->d, "muted"));
        push(c, tag(c->d, "code"));
        push(c, tag(c->d, "para"));
        size_t len = n->len;
        while (len && n->text[len - 1] == '\n') len--;
        insert(c, n->text, (gssize)len);
        blk_text_end(c);
        insert(c, "\n", 1);
        break;
    }
    default: break;
    }
    pop(c, keep);
}

static void blocks(render_ctx *c, const md_node *parent)
{
    if (!parent) return;
    doc *d = c->d;
    for (const md_node *n = parent->first; n; n = n->next) {
        if (parent->type == MD_DOCUMENT && d->raw_line >= 0 && n->line >= d->raw_line && n->line <= d->raw_last) {
            if (!d->raw_note && !d->raw_done) block_raw(c); /* shown as Markdown source */
            continue;
        }
        block(c, n);
    }
}

static void collect_nameless(GtkTextTag *t, gpointer data)
{
    char *name = NULL;
    g_object_get(t, "name", &name, NULL);
    if (!name) g_ptr_array_add((GPtrArray *)data, t);
    g_free(name);
}

static void render_read(doc *d)
{
    wys_flush(d); /* typing not written back yet goes into the source first */
    ensure_tags(d);
    char *text = buffer_text(d->ebuf);
    md_node *tree = md_parse(text, strlen(text));
    md_expand_html(tree); /* HTML in the document is shown, safely */
    for (guint i = 0; i < d->marks->len; i++) gtk_text_buffer_delete_mark(d->rbuf, g_ptr_array_index(d->marks, i));
    for (guint i = 0; i < d->blks->len; i++) {
        gtk_text_buffer_delete_mark(d->rbuf, blk(d, (int)i)->s);
        gtk_text_buffer_delete_mark(d->rbuf, blk(d, (int)i)->e);
    }
    g_array_set_size(d->blks, 0);
    if (d->pend) gtk_text_buffer_delete_mark(d->rbuf, d->pend);
    d->pend = NULL;
    d->wys_dirty = -1;
    d->ins_toggle = 0;
    g_ptr_array_set_size(d->marks, 0);
    g_ptr_array_set_size(d->note_marks, 0);
    g_array_set_size(d->mark_lines, 0);
    d->wys_busy++;
    gtk_text_buffer_set_text(d->rbuf, "", 0);
    /* the nameless tags (one per link or footnote reference) of the last rendering */
    GPtrArray *old = g_ptr_array_new();
    gtk_text_tag_table_foreach(gtk_text_buffer_get_tag_table(d->rbuf), collect_nameless, old);
    for (guint i = 0; i < old->len; i++)
        gtk_text_tag_table_remove(gtk_text_buffer_get_tag_table(d->rbuf), g_ptr_array_index(old, i));
    g_ptr_array_free(old, TRUE);
    render_ctx c;
    memset(&c, 0, sizeof c);
    c.d = d;
    c.buf = d->rbuf;
    c.src = text;
    c.src_len = strlen(text);
    c.base_dir = d->path ? g_path_get_dirname(d->path) : g_get_current_dir();
    gtk_text_buffer_get_start_iter(d->rbuf, &c.it);
    d->raw_done = 0;
    blocks(&c, tree);
    block_notes(&c, tree);
    if (d->raw_line >= 0 && !d->raw_done) block_raw(&c);
    if (!tree->first && !d->no_welcome) {
        push(&c, tag(d, "muted"));
        insert(&c, "Nothing to read yet. Start typing, press Ctrl+E to write Markdown, or open a file with Ctrl+O.", -1);
    }
    /* the end of each block's text moves with typing at its end from now on */
    for (guint i = 0; i < d->blks->len; i++) {
        rblk *b = blk(d, (int)i);
        GtkTextIter it;
        gtk_text_buffer_get_iter_at_mark(d->rbuf, &it, b->e);
        gtk_text_buffer_delete_mark(d->rbuf, b->e);
        b->e = gtk_text_buffer_create_mark(d->rbuf, NULL, &it, FALSE);
    }
    d->wys_busy--;
    g_free(c.base_dir);
    g_free(text);
    md_free(tree);
    d->read_stale = 0;
}

/* ---- status, title, tab label ---------------------------------------------- */

static int count_words(const char *s)
{
    int w = 0, in = 0;
    for (; *s; s++) {
        int sp = *s == ' ' || *s == '\n' || *s == '\t' || *s == '\r';
        if (!sp && !in) w++;
        in = !sp;
    }
    return w;
}

static void update_status(void)
{
    doc *d = current_doc();
    if (!d) return;
    char *text = buffer_text(d->ebuf);
    int words = count_words(text);
    g_free(text);
    char *s;
    if (g_view == VIEW_READ) {
        s = g_strdup_printf("%d word%s  ·  %d min read  ·  Ctrl+click opens a link  ·  Ctrl+E shows the Markdown",
                            words, words == 1 ? "" : "s", words / 200 + 1);
    } else {
        GtkTextIter it;
        gtk_text_buffer_get_iter_at_mark(d->ebuf, &it, gtk_text_buffer_get_insert(d->ebuf));
        s = g_strdup_printf("Ln %d, Col %d  ·  %d word%s  ·  UTF-8  ·  %s", gtk_text_iter_get_line(&it) + 1,
                            gtk_text_iter_get_line_offset(&it) + 1, words, words == 1 ? "" : "s", d->crlf ? "CRLF" : "LF");
    }
    gtk_label_set_text(GTK_LABEL(g_status), g_note ? g_note : s);
    g_free(s);
    char z[16];
    g_snprintf(z, sizeof z, "%d%%", g_zoom);
    gtk_label_set_text(GTK_LABEL(g_zoom_label), z);
}

static gboolean note_expired(gpointer data)
{
    (void)data;
    g_note_timer = 0;
    g_free(g_note);
    g_note = NULL;
    update_status();
    return G_SOURCE_REMOVE;
}

/* Shows msg in the status bar for a few seconds (caret moves do not hide it). */
static void status_note(const char *msg)
{
    g_free(g_note);
    g_note = g_strdup(msg);
    if (g_note_timer) g_source_remove(g_note_timer);
    g_note_timer = g_timeout_add_seconds(6, note_expired, NULL);
    gtk_label_set_text(GTK_LABEL(g_status), g_note);
}

static void update_title(doc *d)
{
    if (!d) return;
    int mod = gtk_text_buffer_get_modified(d->ebuf);
    char *label = g_strdup_printf("%s%s", doc_name(d), mod ? " ●" : "");
    gtk_label_set_text(GTK_LABEL(d->tab_label), label);
    g_free(label);
    if (d == current_doc()) {
        gtk_header_bar_set_title(GTK_HEADER_BAR(g_header), doc_name(d));
        char *sub = d->path ? g_path_get_dirname(d->path) : NULL;
        gtk_header_bar_set_subtitle(GTK_HEADER_BAR(g_header), sub ? sub : "Domdly " DOMDLY_VERSION_STR);
        g_free(sub);
        char *wt = g_strdup_printf("%s%s - Domdly", mod ? "● " : "", doc_name(d));
        gtk_window_set_title(GTK_WINDOW(g_win), wt);
        g_free(wt);
        if (g_path_btn) {
            gtk_label_set_text(GTK_LABEL(g_path_label), d->path ? d->path : "");
            gtk_widget_set_visible(g_path_btn, d->path != NULL);
        }
    }
}

/* Clicking the path in the status bar opens the folder that holds the file. */
static void on_path_clicked(GtkButton *b, gpointer data)
{
    (void)b;
    (void)data;
    doc *d = current_doc();
    if (!d || !d->path) return;
    char *dir = g_path_get_dirname(d->path);
    char *uri = g_filename_to_uri(dir, NULL, NULL);
    if (uri) gtk_show_uri_on_window(GTK_WINDOW(g_win), uri, GDK_CURRENT_TIME, NULL);
    g_free(uri);
    g_free(dir);
}

/* ---- switching Edit / Read, keeping the block on screen -------------------- */

static int top_line_of_edit(doc *d)
{
    GdkRectangle r;
    gtk_text_view_get_visible_rect(GTK_TEXT_VIEW(d->edit), &r);
    GtkTextIter it;
    gtk_text_view_get_line_at_y(GTK_TEXT_VIEW(d->edit), &it, r.y, NULL);
    return gtk_text_iter_get_line(&it);
}

/* The Read view block that shows source line `line`: the one starting last
 * at or before it. Footnotes are drawn at the end of the document but keep
 * their own (earlier) lines, so the marks are not in line order: the
 * highest line wins, the first of equal lines. -1 when there is none. */
static int mark_for_line(doc *d, int line)
{
    int best = -1, best_line = -1;
    for (guint i = 0; i < d->mark_lines->len; i++) {
        int ml = g_array_index(d->mark_lines, int, i);
        if (ml <= line && ml > best_line) {
            best = (int)i;
            best_line = ml;
        }
    }
    return best;
}

/* Source line of the block at the top of the Read view, -1 when unknown. */
static int read_top_line(doc *d)
{
    if (!d->marks->len) return -1;
    GdkRectangle r;
    gtk_text_view_get_visible_rect(GTK_TEXT_VIEW(d->read), &r);
    GtkTextIter top;
    gtk_text_view_get_line_at_y(GTK_TEXT_VIEW(d->read), &top, r.y, NULL);
    int off = gtk_text_iter_get_offset(&top), line = -1;
    for (guint i = 0; i < d->marks->len; i++) {
        GtkTextIter m;
        gtk_text_buffer_get_iter_at_mark(d->rbuf, &m, g_ptr_array_index(d->marks, i));
        if (gtk_text_iter_get_offset(&m) <= off) line = g_array_index(d->mark_lines, int, i);
    }
    return line;
}

static int read_caret_source(doc *d, int *line, int *col);
static void read_caret_from_source(doc *d, int line, int col);

static void show_view(doc *d, int view)
{
    if (view == VIEW_READ) {
        int line = top_line_of_edit(d);
        int was_edit = gtk_stack_get_visible_child(GTK_STACK(d->stack)) != gtk_widget_get_parent(d->read);
        if (d->read_stale) render_read(d);
        gtk_stack_set_visible_child_name(GTK_STACK(d->stack), "read");
        int best = mark_for_line(d, line);
        if (best >= 0)
            gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(d->read), g_ptr_array_index(d->marks, best), 0, TRUE, 0, 0);
        if (was_edit) { /* the caret goes to the same place in the formatted text */
            GtkTextIter it;
            gtk_text_buffer_get_iter_at_mark(d->ebuf, &it, gtk_text_buffer_get_insert(d->ebuf));
            read_caret_from_source(d, gtk_text_iter_get_line(&it), gtk_text_iter_get_line_offset(&it));
        }
        gtk_widget_grab_focus(d->read);
    } else {
        int line = -1;
        if (gtk_stack_get_visible_child(GTK_STACK(d->stack)) == gtk_widget_get_parent(d->read)) {
            line = read_top_line(d);
            wys_flush(d);
            int cl, cc;
            if (read_caret_source(d, &cl, &cc) && cl < gtk_text_buffer_get_line_count(d->ebuf)) {
                GtkTextIter it, end;
                gtk_text_buffer_get_iter_at_line(d->ebuf, &it, cl);
                end = it;
                if (!gtk_text_iter_ends_line(&end)) gtk_text_iter_forward_to_line_end(&end);
                gtk_text_buffer_get_iter_at_line_offset(d->ebuf, &it, cl, MIN(cc, gtk_text_iter_get_line_offset(&end)));
                gtk_text_buffer_place_cursor(d->ebuf, &it);
            }
        }
        gtk_stack_set_visible_child_name(GTK_STACK(d->stack), "edit");
        hl_schedule(d, 0); /* a large document is colored around what is on screen */
        if (line >= 0) {
            GtkTextIter it;
            gtk_text_buffer_get_iter_at_line(d->ebuf, &it, line);
            GtkTextMark *m = gtk_text_buffer_create_mark(d->ebuf, NULL, &it, TRUE);
            gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(d->edit), m, 0, TRUE, 0, 0);
            gtk_text_buffer_delete_mark(d->ebuf, m);
        }
        gtk_widget_grab_focus(d->edit);
    }
}

static void set_view(int view)
{
    g_view = view;
    g_switching = 1;
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g_btn_edit), view == VIEW_EDIT);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g_btn_read), view == VIEW_READ);
    g_switching = 0;
    doc *d = current_doc();
    if (d) show_view(d, view);
    update_status();
    settings_save();
}

static void on_view_toggled(GtkToggleButton *b, gpointer data)
{
    (void)data;
    if (g_switching) return;
    int want = b == GTK_TOGGLE_BUTTON(g_btn_read) ? VIEW_READ : VIEW_EDIT;
    if (!gtk_toggle_button_get_active(b)) want = want == VIEW_READ ? VIEW_EDIT : VIEW_READ;
    set_view(want);
}

/* ---- undo for the Edit view (GTK 3 text views have none) ------------------- */

static void undo_free(gpointer p)
{
    undo_step *u = (undo_step *)p;
    g_free(u->text);
    g_free(u);
}

static void record(doc *d, int insert_, int offset, const char *text)
{
    if (d->in_undo) return;
    g_ptr_array_set_size(d->redo, 0);
    /* merge typing into one step (only the first change of a user action
       may join the step before it) */
    if (d->undo->len && (!d->group_id || !d->group_count)) {
        undo_step *last = g_ptr_array_index(d->undo, d->undo->len - 1);
        if (insert_ && last->insert && !last->group && strlen(text) == 1 && text[0] != '\n' &&
            !strchr(last->text, '\n') && last->offset + (int)g_utf8_strlen(last->text, -1) == offset) {
            char *t = g_strconcat(last->text, text, NULL);
            g_free(last->text);
            last->text = t;
            return;
        }
    }
    undo_step *u = g_new0(undo_step, 1);
    u->insert = insert_;
    u->offset = offset;
    u->text = g_strdup(text);
    u->group = d->group_id;
    if (d->group_id) d->group_count++;
    g_ptr_array_add(d->undo, u);
}

/* Everything between begin-user-action and end-user-action of the buffer
 * (a formatting command, a paste, a table edit...) is one undo step. */
static void on_begin_action(GtkTextBuffer *b, gpointer data)
{
    (void)b;
    doc *d = (doc *)data;
    static int next_group;
    d->group_id = ++next_group;
    d->group_count = 0;
}

static void on_end_action(GtkTextBuffer *b, gpointer data)
{
    (void)b;
    doc *d = (doc *)data;
    if (d->group_id && d->group_count == 1 && d->undo->len) { /* a single change: an ordinary step, so typing merges */
        undo_step *last = g_ptr_array_index(d->undo, d->undo->len - 1);
        if (last->group == d->group_id) last->group = 0;
    }
    d->group_id = 0;
    d->group_count = 0;
}

static void on_insert_text(GtkTextBuffer *b, GtkTextIter *at, gchar *text, gint len, gpointer data)
{
    (void)b;
    char *t = g_strndup(text, (gsize)len);
    record((doc *)data, 1, gtk_text_iter_get_offset(at), t);
    g_free(t);
}

static void on_delete_range(GtkTextBuffer *b, GtkTextIter *s, GtkTextIter *e, gpointer data)
{
    char *t = gtk_text_buffer_get_text(b, s, e, FALSE);
    record((doc *)data, 0, gtk_text_iter_get_offset(s), t);
    g_free(t);
}

static void undo_redo(doc *d, int redo)
{
    GPtrArray *from = redo ? d->redo : d->undo, *to = redo ? d->undo : d->redo;
    if (!from->len) return;
    int group = ((undo_step *)g_ptr_array_index(from, from->len - 1))->group;
    d->in_undo = 1;
    do { /* every change of one group together */
        undo_step *u = g_ptr_array_steal_index(from, from->len - 1);
        GtkTextIter s, e;
        gtk_text_buffer_get_iter_at_offset(d->ebuf, &s, u->offset);
        int do_insert = redo ? u->insert : !u->insert;
        if (do_insert) {
            gtk_text_buffer_insert(d->ebuf, &s, u->text, -1);
        } else {
            gtk_text_buffer_get_iter_at_offset(d->ebuf, &e, u->offset + (int)g_utf8_strlen(u->text, -1));
            gtk_text_buffer_delete(d->ebuf, &s, &e);
        }
        gtk_text_buffer_get_iter_at_offset(d->ebuf, &s, u->offset + (do_insert ? (int)g_utf8_strlen(u->text, -1) : 0));
        gtk_text_buffer_place_cursor(d->ebuf, &s);
        g_ptr_array_add(to, u);
    } while (group && from->len && ((undo_step *)g_ptr_array_index(from, from->len - 1))->group == group);
    d->in_undo = 0;
}

/* ---- syntax coloring of the Edit view --------------------------------------------
 * core/md_highlight.h finds the spans, highlight.c turns them into tags of
 * the source buffer. Tags are not text: no undo step, no "modified", and
 * copies stay plain text. Small documents are colored whole; in a large one
 * only the lines around the visible part are (again after scrolling), so
 * typing stays quick in a file of several megabytes. */

#define HL_DELAY_MS 150
#define HL_FULL_CHARS 120000 /* documents up to this many characters are colored whole (about 30 ms) */
#define HL_MARGIN_LINES 250  /* large documents: lines colored above and below the screen */

static const hl_theme hl_light = {"#8c959f", "#0550ae", "#0969da", "#953800", "#eff1f3", "#116329"};
static const hl_theme hl_dark = {"#7d8590", "#79c0ff", "#4493f8", "#e3a46f", "#262b33", "#7ee787"};
static const hl_theme hl_night = {"#6c6c6c", "#8fb4f0", "#6ea0f0", "#c9a072", "#161616", "#86b98e"};

static const hl_theme *hl_colors(void) { return g_theme == THEME_NIGHT ? &hl_night : is_dark() ? &hl_dark : &hl_light; }

/* Applying or removing tags is not an edit: whatever the buffer does with
 * its modified flag meanwhile is undone, and on_changed ignores it. */
static void hl_paint(doc *d, int clear_all)
{
    GtkTextBuffer *b = d->ebuf;
    gboolean mod = gtk_text_buffer_get_modified(b);
    d->hl_busy = 1;
    if (clear_all) {
        hl_clear(b, 0, -1);
    } else {
        int first = 0, end = -1;
        if (gtk_text_buffer_get_char_count(b) > HL_FULL_CHARS) {
            GdkRectangle r;
            GtkTextIter top, bottom;
            gtk_text_view_get_visible_rect(GTK_TEXT_VIEW(d->edit), &r);
            if (gtk_widget_get_mapped(d->edit) && r.height > 1) {
                gtk_text_view_get_line_at_y(GTK_TEXT_VIEW(d->edit), &top, r.y, NULL);
                gtk_text_view_get_line_at_y(GTK_TEXT_VIEW(d->edit), &bottom, r.y + r.height, NULL);
            } else { /* not on screen (yet): around the caret, where the view will open */
                gtk_text_buffer_get_iter_at_mark(b, &top, gtk_text_buffer_get_insert(b));
                bottom = top;
            }
            first = MAX(0, gtk_text_iter_get_line(&top) - HL_MARGIN_LINES);
            end = gtk_text_iter_get_line(&bottom) + 2 * HL_MARGIN_LINES + 1;
        }
        gint64 t0 = g_get_monotonic_time();
        char *text = buffer_text(b);
        size_t len = strlen(text);
        size_t n = hl_apply(b, text, len, first, end);
        g_free(text);
        if (g_getenv("DOMDLY_HL_TIMING"))
            g_printerr("hl: %zu bytes, lines %d..%d, %zu spans, %.1f ms\n", len, first, end, n,
                       (g_get_monotonic_time() - t0) / 1000.0);
    }
    if (gtk_text_buffer_get_modified(b) != mod) gtk_text_buffer_set_modified(b, mod);
    d->hl_busy = 0;
}

static gboolean hl_fire(gpointer data)
{
    doc *d = (doc *)data;
    d->hl_timer = 0;
    if (g_syntax) hl_paint(d, 0);
    return G_SOURCE_REMOVE;
}

static void hl_schedule(doc *d, guint ms)
{
    if (!g_syntax) return;
    if (d->hl_timer) g_source_remove(d->hl_timer);
    d->hl_timer = g_timeout_add(ms, hl_fire, d);
}

static void hl_cancel(doc *d)
{
    if (d->hl_timer) g_source_remove(d->hl_timer);
    d->hl_timer = 0;
}

/* Large documents: the newly visible lines get their colors after a scroll. */
static void on_edit_scrolled(GtkAdjustment *a, gpointer data)
{
    (void)a;
    doc *d = (doc *)data;
    if (g_syntax && gtk_text_buffer_get_char_count(d->ebuf) > HL_FULL_CHARS) hl_schedule(d, 60);
}

/* ---- tabs ------------------------------------------------------------------ */

static void recovery_schedule(doc *d);
static void recovery_remove(doc *d);
static void autosave_schedule(doc *d);
static void autosave_cancel(doc *d);
static void outline_schedule(void);
static void outline_highlight(void);
static void slash_update(doc *d);

static void on_changed(GtkTextBuffer *b, gpointer data)
{
    (void)b;
    doc *d = (doc *)data;
    if (d->hl_busy) return; /* coloring, not an edit */
    if (!d->reloading) d->disk_gone_mod = 0; /* typed after the file went away: a real change */
    if (!d->wys_writing) d->read_stale = 1; /* a change written from the Read view is shown there already */
    update_title(d);
    update_status();
    recovery_schedule(d);
    autosave_schedule(d);
    if (d == current_doc()) outline_schedule();
    slash_update(d);
    hl_schedule(d, HL_DELAY_MS);
}

static void on_modified(GtkTextBuffer *b, gpointer data)
{
    doc *d = (doc *)data;
    if (d->hl_busy) return;
    update_title(d);
    if (gtk_text_buffer_get_modified(b)) {
        recovery_schedule(d);
    } else { /* saved, or a fresh text: no recovery copy needed any more */
        recovery_remove(d);
        autosave_cancel(d);
    }
}

static void on_mark_set(GtkTextBuffer *b, GtkTextIter *it, GtkTextMark *m, gpointer data)
{
    (void)it;
    if (m != gtk_text_buffer_get_insert(b)) return;
    update_status();
    doc *d = (doc *)data;
    if (d == current_doc()) outline_highlight();
    slash_update(d);
}

static gboolean open_link_at(doc *d, GtkTextIter *it)
{
    for (GSList *l = gtk_text_iter_get_tags(it), *p = l; p; p = p->next) {
        const char *url = g_object_get_data(G_OBJECT(p->data), "url");
        if (!url) continue;
        if (url[0] == '#') {
            g_slist_free(l);
            return TRUE;
        }
        char *full = NULL;
        if (!strstr(url, "://") && !g_str_has_prefix(url, "mailto:") && d->path) {
            char *dir = g_path_get_dirname(d->path);
            char *path = g_build_filename(dir, url, NULL);
            full = g_filename_to_uri(path, NULL, NULL);
            g_free(dir);
            g_free(path);
        }
        gtk_show_uri_on_window(GTK_WINDOW(g_win), full ? full : url, GDK_CURRENT_TIME, NULL);
        g_free(full);
        g_slist_free(l);
        return TRUE;
    }
    return FALSE;
}

/* A footnote reference under it: scrolls the Read view to the note. */
static gboolean jump_to_note_at(doc *d, GtkTextIter *it)
{
    int note = 0;
    GSList *l = gtk_text_iter_get_tags(it);
    for (GSList *p = l; p; p = p->next)
        if (g_object_get_data(G_OBJECT(p->data), "note")) note = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(p->data), "note"));
    g_slist_free(l);
    if (note < 1 || note > (int)d->note_marks->len) return FALSE;
    gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(d->read), g_ptr_array_index(d->note_marks, note - 1), 0, TRUE, 0, 0.1);
    return TRUE;
}

/* Ctrl+click opens a link; a click (with or without Ctrl) on a footnote
 * number jumps to the note. */
static gboolean on_read_click(GtkWidget *w, GdkEventButton *ev, gpointer data)
{
    doc *d = (doc *)data;
    if (ev->type != GDK_BUTTON_RELEASE || ev->button != 1) return FALSE;
    int bx, by;
    gtk_text_view_window_to_buffer_coords(GTK_TEXT_VIEW(w), GTK_TEXT_WINDOW_WIDGET, (int)ev->x, (int)ev->y, &bx, &by);
    GtkTextIter it;
    gtk_text_view_get_iter_at_location(GTK_TEXT_VIEW(w), &it, bx, by);
    if (!gtk_text_buffer_get_has_selection(d->rbuf) && jump_to_note_at(d, &it)) return TRUE;
    if (!(ev->state & GDK_CONTROL_MASK)) return FALSE;
    return open_link_at(d, &it);
}

static gboolean slash_key(doc *d, GdkEventKey *ev);
static void paste_plain(doc *d);
static gboolean table_tab(doc *d, int back);
static void move_block(doc *d, int dir);

/* Keys of the Edit view: the slash menu, Ctrl+Shift+V, and Enter in a list
 * (continues it; Enter on an empty item ends the list). */
static gboolean on_edit_key(GtkWidget *w, GdkEventKey *ev, gpointer data)
{
    (void)w;
    doc *d = (doc *)data;
    if (slash_key(d, ev)) return TRUE;
    GdkModifierType mods = ev->state & gtk_accelerator_get_default_mod_mask();
    if ((ev->keyval == GDK_KEY_Tab || ev->keyval == GDK_KEY_ISO_Left_Tab || ev->keyval == GDK_KEY_KP_Tab) &&
        !(mods & (GDK_CONTROL_MASK | GDK_MOD1_MASK)))
        return table_tab(d, ev->keyval == GDK_KEY_ISO_Left_Tab || (mods & GDK_SHIFT_MASK)); /* cells; else a tab */
    if (mods == GDK_MOD1_MASK && (ev->keyval == GDK_KEY_Up || ev->keyval == GDK_KEY_Down || ev->keyval == GDK_KEY_KP_Up ||
                                  ev->keyval == GDK_KEY_KP_Down)) {
        move_block(d, ev->keyval == GDK_KEY_Up || ev->keyval == GDK_KEY_KP_Up ? -1 : 1);
        return TRUE;
    }
    if (mods == (GDK_CONTROL_MASK | GDK_SHIFT_MASK) && (ev->keyval == GDK_KEY_V || ev->keyval == GDK_KEY_v)) {
        paste_plain(d);
        return TRUE;
    }
    if ((ev->keyval != GDK_KEY_Return && ev->keyval != GDK_KEY_KP_Enter) || (ev->state & (GDK_SHIFT_MASK | GDK_CONTROL_MASK)))
        return FALSE;
    GtkTextIter cur, ls;
    gtk_text_buffer_get_iter_at_mark(d->ebuf, &cur, gtk_text_buffer_get_insert(d->ebuf));
    ls = cur;
    gtk_text_iter_set_line_offset(&ls, 0);
    char *line = gtk_text_buffer_get_text(d->ebuf, &ls, &cur, FALSE);
    const char *p = line;
    while (*p == ' ') p++;
    const char *m = p;
    char next[64] = "";
    if ((*m == '-' || *m == '*' || *m == '+') && m[1] == ' ') {
        m += 2;
        if (!strncmp(m, "[ ] ", 4) || !strncmp(m, "[x] ", 4) || !strncmp(m, "[X] ", 4)) m += 4;
        g_snprintf(next, sizeof next, "%.*s%c %s", (int)(p - line), line, *p, m - p > 2 ? "[ ] " : "");
    } else if (g_ascii_isdigit(*m)) {
        int n = atoi(m);
        while (g_ascii_isdigit(*m)) m++;
        if ((*m == '.' || *m == ')') && m[1] == ' ') {
            char delim = *m;
            m += 2;
            g_snprintf(next, sizeof next, "%.*s%d%c ", (int)(p - line), line, n + 1, delim);
        } else {
            m = p;
        }
    }
    gboolean handled = FALSE;
    if (next[0]) {
        if (!*m) { /* empty item: remove the marker */
            gtk_text_buffer_delete(d->ebuf, &ls, &cur);
        } else {
            char *ins = g_strconcat("\n", next, NULL);
            gtk_text_buffer_insert_at_cursor(d->ebuf, ins, -1);
            g_free(ins);
        }
        handled = TRUE;
    }
    g_free(line);
    return handled;
}

static void close_tab(doc *d);

/* ---- formatting the Markdown source ------------------------------------------
 * The same commands as the Windows version, applied to the Edit view: inline
 * marks wrap (or unwrap) the selection, line commands toggle a prefix on every
 * selected line. All of it is one undo step. */

static void fmt_wrap(doc *d, const char *mark, const char *placeholder)
{
    GtkTextBuffer *b = d->ebuf;
    GtkTextIter s, e;
    int n = (int)strlen(mark);
    gtk_text_buffer_begin_user_action(b);
    if (!gtk_text_buffer_get_selection_bounds(b, &s, &e)) {
        char *t = g_strconcat(mark, placeholder, mark, NULL);
        int at = gtk_text_iter_get_offset(&s);
        gtk_text_buffer_insert(b, &s, t, -1);
        g_free(t);
        gtk_text_buffer_get_iter_at_offset(b, &s, at + n);
        gtk_text_buffer_get_iter_at_offset(b, &e, at + n + (int)g_utf8_strlen(placeholder, -1));
        gtk_text_buffer_select_range(b, &s, &e);
        gtk_text_buffer_end_user_action(b);
        return;
    }
    int so = gtk_text_iter_get_offset(&s), eo = gtk_text_iter_get_offset(&e);
    GtkTextIter bs = s, ae = e;
    gtk_text_iter_backward_chars(&bs, n);
    gtk_text_iter_forward_chars(&ae, n);
    char *before = gtk_text_buffer_get_text(b, &bs, &s, FALSE), *after = gtk_text_buffer_get_text(b, &e, &ae, FALSE);
    char *inner = gtk_text_buffer_get_text(b, &s, &e, FALSE);
    size_t il = strlen(inner);
    if (so >= n && !strcmp(before, mark) && !strcmp(after, mark)) { /* marks just outside: remove them */
        gtk_text_buffer_delete(b, &e, &ae);
        gtk_text_buffer_get_iter_at_offset(b, &s, so);
        gtk_text_buffer_get_iter_at_offset(b, &bs, so - n);
        gtk_text_buffer_delete(b, &bs, &s);
        so -= n;
        eo -= n;
    } else if (il >= 2 * (size_t)n && !strncmp(inner, mark, n) && !strcmp(inner + il - n, mark)) { /* inside */
        gtk_text_buffer_get_iter_at_offset(b, &ae, eo);
        gtk_text_buffer_get_iter_at_offset(b, &e, eo - n);
        gtk_text_buffer_delete(b, &e, &ae);
        gtk_text_buffer_get_iter_at_offset(b, &s, so);
        gtk_text_buffer_get_iter_at_offset(b, &bs, so + n);
        gtk_text_buffer_delete(b, &s, &bs);
        eo -= 2 * n;
    } else {
        gtk_text_buffer_insert(b, &e, mark, -1);
        gtk_text_buffer_get_iter_at_offset(b, &s, so);
        gtk_text_buffer_insert(b, &s, mark, -1);
        so += n;
        eo += n;
    }
    g_free(before);
    g_free(after);
    g_free(inner);
    gtk_text_buffer_get_iter_at_offset(b, &s, so);
    gtk_text_buffer_get_iter_at_offset(b, &e, eo);
    gtk_text_buffer_select_range(b, &s, &e);
    gtk_text_buffer_end_user_action(b);
}

enum { PFX_HEADING, PFX_QUOTE, PFX_BULLET, PFX_NUMBER, PFX_TASK };

/* Length of the block prefix at the start of line l (after indentation), and
   which kind it is (-1 for none). */
static int line_prefix(const char *l, int *kind, int *level)
{
    const char *p = l;
    *kind = -1;
    *level = 0;
    while (*p == ' ') p++;
    const char *q = p;
    if (*q == '#') {
        while (*q == '#') q++;
        if (*q == ' ' && q - p <= 6) {
            *kind = PFX_HEADING;
            *level = (int)(q - p);
            return (int)(q + 1 - l);
        }
        return 0;
    }
    if (*q == '>' ) {
        *kind = PFX_QUOTE;
        return (int)(q + (q[1] == ' ' ? 2 : 1) - l);
    }
    if ((*q == '-' || *q == '*' || *q == '+') && q[1] == ' ') {
        if (q[2] == '[' && (q[3] == ' ' || q[3] == 'x' || q[3] == 'X') && q[4] == ']' && q[5] == ' ') {
            *kind = PFX_TASK;
            return (int)(q + 6 - l);
        }
        *kind = PFX_BULLET;
        return (int)(q + 2 - l);
    }
    if (g_ascii_isdigit(*q)) {
        while (g_ascii_isdigit(*q)) q++;
        if ((*q == '.' || *q == ')') && q[1] == ' ') {
            *kind = PFX_NUMBER;
            return (int)(q + 2 - l);
        }
    }
    return 0;
}

static void fmt_prefix(doc *d, int kind, int level)
{
    GtkTextBuffer *b = d->ebuf;
    GtkTextIter s, e;
    gtk_text_buffer_get_selection_bounds(b, &s, &e);
    int first = gtk_text_iter_get_line(&s), last = gtk_text_iter_get_line(&e);
    if (last > first && gtk_text_iter_starts_line(&e)) last--;
    /* when every line already has this prefix, the command removes it */
    int all = 1;
    for (int i = first; i <= last && all; i++) {
        GtkTextIter a, z;
        gtk_text_buffer_get_iter_at_line(b, &a, i);
        z = a;
        if (!gtk_text_iter_ends_line(&z)) gtk_text_iter_forward_to_line_end(&z);
        char *t = gtk_text_buffer_get_text(b, &a, &z, FALSE);
        int k, lv;
        line_prefix(t, &k, &lv);
        if (k != kind || (kind == PFX_HEADING && lv != level)) all = 0;
        g_free(t);
    }
    gtk_text_buffer_begin_user_action(b);
    for (int i = first, num = 1; i <= last; i++, num++) {
        GtkTextIter a, z;
        gtk_text_buffer_get_iter_at_line(b, &a, i);
        z = a;
        if (!gtk_text_iter_ends_line(&z)) gtk_text_iter_forward_to_line_end(&z);
        char *t = gtk_text_buffer_get_text(b, &a, &z, FALSE);
        int k, lv, len = line_prefix(t, &k, &lv);
        int indent = 0;
        while (t[indent] == ' ') indent++;
        if (k < 0) len = indent;
        char np[32] = "";
        if (!all) {
            switch (kind) {
            case PFX_HEADING: g_snprintf(np, sizeof np, "%.*s ", level, "######"); break;
            case PFX_QUOTE: g_strlcpy(np, "> ", sizeof np); break;
            case PFX_BULLET: g_strlcpy(np, "- ", sizeof np); break;
            case PFX_NUMBER: g_snprintf(np, sizeof np, "%d. ", num); break;
            default: g_strlcpy(np, "- [ ] ", sizeof np); break;
            }
        }
        GtkTextIter ps, pe;
        gtk_text_buffer_get_iter_at_line_offset(b, &ps, i, indent);
        gtk_text_buffer_get_iter_at_line_index(b, &pe, i, len);
        gtk_text_buffer_delete(b, &ps, &pe);
        gtk_text_buffer_insert(b, &ps, np, -1);
        g_free(t);
    }
    gtk_text_buffer_end_user_action(b);
}

/* Inserts text on lines of its own at the caret (code block, rule) and selects
   the part between pre and post. */
static void fmt_block(doc *d, const char *pre, const char *placeholder, const char *post)
{
    GtkTextBuffer *b = d->ebuf;
    GtkTextIter s, e;
    int had = gtk_text_buffer_get_selection_bounds(b, &s, &e);
    char *body = had ? gtk_text_buffer_get_text(b, &s, &e, FALSE) : g_strdup(placeholder);
    gtk_text_buffer_begin_user_action(b);
    if (had) gtk_text_buffer_delete(b, &s, &e);
    const char *lead = gtk_text_iter_starts_line(&s) ? "" : "\n";
    int at = gtk_text_iter_get_offset(&s) + (int)g_utf8_strlen(lead, -1) + (int)g_utf8_strlen(pre, -1);
    char *t = g_strconcat(lead, pre, body, post, NULL);
    gtk_text_buffer_insert(b, &s, t, -1);
    gtk_text_buffer_get_iter_at_offset(b, &s, at);
    gtk_text_buffer_get_iter_at_offset(b, &e, at + (int)g_utf8_strlen(body, -1));
    gtk_text_buffer_select_range(b, &s, &e);
    gtk_text_buffer_end_user_action(b);
    g_free(t);
    g_free(body);
}

static void fmt_link(doc *d)
{
    GtkTextBuffer *b = d->ebuf;
    GtkTextIter s, e;
    int had = gtk_text_buffer_get_selection_bounds(b, &s, &e);
    char *label = had ? gtk_text_buffer_get_text(b, &s, &e, FALSE) : g_strdup("link text");
    gtk_text_buffer_begin_user_action(b);
    if (had) gtk_text_buffer_delete(b, &s, &e);
    int at = gtk_text_iter_get_offset(&s), ll = (int)g_utf8_strlen(label, -1);
    char *t = g_strconcat("[", label, "](https://)", NULL);
    gtk_text_buffer_insert(b, &s, t, -1);
    /* with a label, the address is selected for typing; without, the label */
    int a = had ? at + ll + 3 : at + 1, z = had ? at + ll + 11 : at + 1 + ll;
    gtk_text_buffer_get_iter_at_offset(b, &s, a);
    gtk_text_buffer_get_iter_at_offset(b, &e, z);
    gtk_text_buffer_select_range(b, &s, &e);
    gtk_text_buffer_end_user_action(b);
    g_free(t);
    g_free(label);
}

static void wys_command(doc *d, const char *name);

/* Runs a formatting command by its action name; returns 0 if it is not one. */
static int format_command(const char *name)
{
    static const char *const names[] = {"bold", "italic", "strike", "code", "link", "h1", "h2", "h3",
                                        "quote", "bullet", "numbered", "task", "codeblock", "hr"};
    int id = -1;
    for (int i = 0; i < (int)G_N_ELEMENTS(names); i++)
        if (!strcmp(name, names[i])) id = i;
    if (id < 0) return 0;
    doc *d = current_doc();
    if (!d) return 1;
    if (g_view == VIEW_READ) { /* edited like a document there */
        wys_command(d, name);
        return 1;
    }
    switch (id) {
    case 0: fmt_wrap(d, "**", "bold text"); break;
    case 1: fmt_wrap(d, "*", "italic text"); break;
    case 2: fmt_wrap(d, "~~", "struck text"); break;
    case 3: fmt_wrap(d, "`", "code"); break;
    case 4: fmt_link(d); break;
    case 5: case 6: case 7: fmt_prefix(d, PFX_HEADING, id - 4); break;
    case 8: fmt_prefix(d, PFX_QUOTE, 0); break;
    case 9: fmt_prefix(d, PFX_BULLET, 0); break;
    case 10: fmt_prefix(d, PFX_NUMBER, 0); break;
    case 11: fmt_prefix(d, PFX_TASK, 0); break;
    case 12: fmt_block(d, "```\n", "code", "\n```\n"); break;
    default: fmt_block(d, "\n---\n", "", "\n"); break;
    }
    gtk_widget_grab_focus(d->edit);
    return 1;
}

/* Toolbar icons drawn with cairo, so they look the same on every desktop
   theme and need no icon files. */
enum { FI_BULLETS = 1, FI_NUMBERS, FI_TASK, FI_QUOTE, FI_LINK, FI_HR, FI_TABLE };

static void rounded(cairo_t *cr, double x, double y, double w, double h, double r)
{
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
    cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
    cairo_close_path(cr);
}

static gboolean fmt_icon_draw(GtkWidget *w, cairo_t *cr, gpointer data)
{
    int kind = GPOINTER_TO_INT(data);
    GdkRGBA c;
    gtk_style_context_get_color(gtk_widget_get_style_context(gtk_widget_get_parent(w)),
                                gtk_widget_get_state_flags(gtk_widget_get_parent(w)), &c);
    gdk_cairo_set_source_rgba(cr, &c);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_set_line_width(cr, 1.6);
    switch (kind) {
    case FI_BULLETS:
        for (int i = 0; i < 3; i++) {
            cairo_move_to(cr, 7.5, 4 + i * 5);
            cairo_line_to(cr, 16.5, 4 + i * 5);
        }
        cairo_stroke(cr);
        for (int i = 0; i < 3; i++) {
            cairo_new_sub_path(cr);
            cairo_arc(cr, 3.5, 4 + i * 5, 1.5, 0, 2 * G_PI);
        }
        cairo_fill(cr);
        break;
    case FI_NUMBERS:
        cairo_move_to(cr, 8, 5.5);
        cairo_line_to(cr, 16.5, 5.5);
        cairo_move_to(cr, 8, 12.5);
        cairo_line_to(cr, 16.5, 12.5);
        cairo_stroke(cr);
        cairo_set_line_width(cr, 1.3);
        cairo_move_to(cr, 2.2, 3.4); /* 1 */
        cairo_line_to(cr, 3.8, 2.4);
        cairo_line_to(cr, 3.8, 8.4);
        cairo_move_to(cr, 1.8, 10.2); /* 2 */
        cairo_line_to(cr, 5.2, 10.2);
        cairo_line_to(cr, 5.2, 12.2);
        cairo_line_to(cr, 1.8, 15.4);
        cairo_line_to(cr, 5.4, 15.4);
        cairo_stroke(cr);
        break;
    case FI_TASK:
        rounded(cr, 2.5, 2.5, 13, 13, 2.5);
        cairo_move_to(cr, 5.5, 9);
        cairo_line_to(cr, 8, 11.5);
        cairo_line_to(cr, 12.5, 6.5);
        cairo_stroke(cr);
        break;
    case FI_QUOTE:
        cairo_set_line_width(cr, 2.2);
        cairo_move_to(cr, 2.5, 2.5);
        cairo_line_to(cr, 2.5, 15.5);
        cairo_stroke(cr);
        cairo_set_line_width(cr, 1.6);
        cairo_move_to(cr, 7, 4);
        cairo_line_to(cr, 16.5, 4);
        cairo_move_to(cr, 7, 9);
        cairo_line_to(cr, 16.5, 9);
        cairo_move_to(cr, 7, 14);
        cairo_line_to(cr, 12.5, 14);
        cairo_stroke(cr);
        break;
    case FI_LINK:
        cairo_translate(cr, 9, 9);
        cairo_rotate(cr, -G_PI / 4);
        rounded(cr, -8.4, -3, 9.4, 6, 3);
        rounded(cr, -1, -3, 9.4, 6, 3);
        cairo_stroke(cr);
        break;
    case FI_TABLE:
        rounded(cr, 2, 3, 14, 12, 2);
        cairo_move_to(cr, 2, 7);
        cairo_line_to(cr, 16, 7);
        cairo_move_to(cr, 2, 11);
        cairo_line_to(cr, 16, 11);
        cairo_move_to(cr, 6.7, 7);
        cairo_line_to(cr, 6.7, 15);
        cairo_move_to(cr, 11.3, 7);
        cairo_line_to(cr, 11.3, 15);
        cairo_stroke(cr);
        break;
    default: /* FI_HR */
        cairo_set_line_width(cr, 1.0);
        cairo_move_to(cr, 4, 3.5);
        cairo_line_to(cr, 14, 3.5);
        cairo_move_to(cr, 4, 14.5);
        cairo_line_to(cr, 14, 14.5);
        cairo_stroke(cr);
        cairo_set_line_width(cr, 2.0);
        cairo_move_to(cr, 1.5, 9);
        cairo_line_to(cr, 16.5, 9);
        cairo_stroke(cr);
        break;
    }
    return FALSE;
}

static void on_table_button(GtkButton *b, gpointer data);

static GtkWidget *fmt_bar_new(void)
{
    static const struct {
        const char *action, *markup, *tip;
        int icon;
    } items[] = {
        {"bold", "<b>B</b>", "Bold (Ctrl+B)", 0},
        {"italic", "<i><span font_family=\"serif\">I</span></i>", "Italic (Ctrl+I)", 0},
        {"strike", "<s>S</s>", "Strikethrough (Ctrl+Shift+X)", 0},
        {"code", "<tt><b>&lt;/&gt;</b></tt>", "Inline code (Ctrl+`)", 0},
        {NULL, NULL, NULL, 0},
        {"h1", "<b>H1</b>", "Heading 1 (Ctrl+1)", 0},
        {"h2", "<b>H2</b>", "Heading 2 (Ctrl+2)", 0},
        {"h3", "<b>H3</b>", "Heading 3 (Ctrl+3)", 0},
        {NULL, NULL, NULL, 0},
        {"bullet", NULL, "Bulleted list", FI_BULLETS},
        {"numbered", NULL, "Numbered list", FI_NUMBERS},
        {"task", NULL, "Task list", FI_TASK},
        {"quote", NULL, "Quote (Ctrl+Shift+Q)", FI_QUOTE},
        {NULL, NULL, NULL, 0},
        {"link", NULL, "Link (Ctrl+K)", FI_LINK},
        {"codeblock", "<tt><b>{}</b></tt>", "Code block (Ctrl+Shift+`)", 0},
        {"hr", NULL, "Horizontal rule", FI_HR},
        {"tablepick", NULL, "Table", FI_TABLE},
    };
    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_style_context_add_class(gtk_widget_get_style_context(bar), "domdly-fmt");
    for (int i = 0; i < (int)G_N_ELEMENTS(items); i++) {
        if (!items[i].action) {
            gtk_box_pack_start(GTK_BOX(bar), gtk_separator_new(GTK_ORIENTATION_VERTICAL), FALSE, FALSE, 0);
            continue;
        }
        GtkWidget *b = gtk_button_new();
        gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
        gtk_widget_set_focus_on_click(b, FALSE); /* the editor keeps the caret */
        gtk_widget_set_tooltip_text(b, items[i].tip);
        char full[32];
        g_snprintf(full, sizeof full, "app.%s", items[i].action);
        if (!strcmp(items[i].action, "tablepick")) /* opens the size picker under itself */
            g_signal_connect(b, "clicked", G_CALLBACK(on_table_button), NULL);
        else
            gtk_actionable_set_action_name(GTK_ACTIONABLE(b), full);
        GtkWidget *child;
        if (items[i].icon) {
            child = gtk_drawing_area_new();
            gtk_widget_set_size_request(child, 18, 18);
            g_signal_connect(child, "draw", G_CALLBACK(fmt_icon_draw), GINT_TO_POINTER(items[i].icon));
        } else {
            child = gtk_label_new(NULL);
            gtk_label_set_markup(GTK_LABEL(child), items[i].markup);
            gtk_widget_set_size_request(child, 18, 18);
        }
        gtk_container_add(GTK_CONTAINER(b), child);
        gtk_box_pack_start(GTK_BOX(bar), b, FALSE, FALSE, 0);
    }
    gtk_widget_set_no_show_all(bar, FALSE);
    return bar;
}

static void fmt_bar_toggle(void)
{
    g_fmt_bar = !g_fmt_bar;
    int n = gtk_notebook_get_n_pages(GTK_NOTEBOOK(g_notebook));
    for (int i = 0; i < n; i++) {
        doc *d = nth_doc(i);
        if (d) gtk_widget_set_visible(d->fmt, g_fmt_bar);
    }
    settings_save();
}

static void on_tab_close(GtkButton *b, gpointer data)
{
    (void)b;
    close_tab((doc *)data);
}

static gboolean on_tab_middle(GtkWidget *w, GdkEventButton *ev, gpointer data)
{
    (void)w;
    if (ev->type == GDK_BUTTON_RELEASE && ev->button == 2) {
        close_tab((doc *)data);
        return TRUE;
    }
    return FALSE;
}

static void on_drop(GtkWidget *w, GdkDragContext *ctx, gint x, gint y, GtkSelectionData *sel, guint info, guint t,
                    gpointer data);

/* The views wrap their text, so they never scroll sideways; but scrolling
 * to a mark with an x alignment can still shift the Read view by its margin
 * while an anchored widget (the properties box) is being sized. */
static void no_side_scroll(GtkAdjustment *a, gpointer data)
{
    (void)data;
    if (gtk_adjustment_get_value(a) != 0) gtk_adjustment_set_value(a, 0);
}

static GtkWidget *scrolled(GtkWidget *child)
{
    GtkWidget *s = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(s), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(s), child);
    g_signal_connect(gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(child)), "value-changed", G_CALLBACK(no_side_scroll), NULL);
    return s;
}

static int offers_files(GdkDragContext *ctx)
{
    GdkAtom want = gdk_atom_intern_static_string("text/uri-list");
    for (GList *l = gdk_drag_context_list_targets(ctx); l; l = l->next)
        if (GDK_POINTER_TO_ATOM(l->data) == want) return 1;
    return 0;
}

/* A read-only text view (the Read view) turns every drop down by itself, so
   files are accepted here before it gets the chance. */
static gboolean on_drag_motion(GtkWidget *w, GdkDragContext *ctx, gint x, gint y, guint t, gpointer data)
{
    (void)w;
    (void)x;
    (void)y;
    (void)data;
    if (!offers_files(ctx)) return FALSE;
    gdk_drag_status(ctx, GDK_ACTION_COPY, t);
    return TRUE;
}

static gboolean on_drag_drop(GtkWidget *w, GdkDragContext *ctx, gint x, gint y, guint t, gpointer data)
{
    (void)x;
    (void)y;
    (void)data;
    if (!offers_files(ctx)) return FALSE;
    gtk_drag_get_data(w, ctx, gdk_atom_intern_static_string("text/uri-list"), t);
    return TRUE;
}

static void accept_files(GtkWidget *w)
{
    static GtkTargetEntry targets[] = {{(gchar *)"text/uri-list", 0, 0}};
    gtk_drag_dest_set(w, GTK_DEST_DEFAULT_ALL, targets, 1, GDK_ACTION_COPY);
    g_signal_connect(w, "drag-motion", G_CALLBACK(on_drag_motion), NULL);
    g_signal_connect(w, "drag-drop", G_CALLBACK(on_drag_drop), NULL);
    g_signal_connect(w, "drag-data-received", G_CALLBACK(on_drop), NULL);
}

static void on_edit_popup(GtkTextView *v, GtkWidget *popup, gpointer data);
static void on_read_popup(GtkTextView *v, GtkWidget *popup, gpointer data);
static gboolean on_view_press(GtkWidget *w, GdkEventButton *ev, gpointer data);
static gboolean on_edit_focus_out(GtkWidget *w, GdkEventFocus *ev, gpointer data);
static void on_paste(GtkTextView *v, gpointer data);
static gboolean on_read_key(GtkWidget *w, GdkEventKey *ev, gpointer data);
static gboolean on_read_button(GtkWidget *w, GdkEventButton *ev, gpointer data);
static void on_read_cut(GtkTextView *v, gpointer data);
static void on_read_insert(GtkTextBuffer *b, GtkTextIter *at, gchar *text, gint len, gpointer data);
static void on_read_inserted(GtkTextBuffer *b, GtkTextIter *at, gchar *text, gint len, gpointer data);
static void on_read_delete(GtkTextBuffer *b, GtkTextIter *s, GtkTextIter *e, gpointer data);
static void on_read_deleted(GtkTextBuffer *b, GtkTextIter *s, GtkTextIter *e, gpointer data);
static void on_read_mark_set(GtkTextBuffer *b, GtkTextIter *it, GtkTextMark *m, gpointer data);

static doc *new_tab(void)
{
    doc *d = g_new0(doc, 1);
    d->marks = g_ptr_array_new();
    d->note_marks = g_ptr_array_new();
    d->mark_lines = g_array_new(FALSE, FALSE, sizeof(int));
    d->undo = g_ptr_array_new_with_free_func(undo_free);
    d->redo = g_ptr_array_new_with_free_func(undo_free);
    d->read_stale = 1;
    d->blks = g_array_new(FALSE, TRUE, sizeof(rblk));
    d->wys_dirty = -1;
    d->ins_k = -1;
    d->raw_line = d->raw_last = -1;

    d->edit = gtk_text_view_new();
    d->ebuf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(d->edit));
    gtk_style_context_add_class(gtk_widget_get_style_context(d->edit), "edit");
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(d->edit), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(d->edit), 40);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(d->edit), 40);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(d->edit), 20);
    gtk_text_view_set_pixels_below_lines(GTK_TEXT_VIEW(d->edit), 3);

    d->read = gtk_text_view_new();
    d->rbuf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(d->read));
    /* edited like a document: changes are written back into the source */
    gtk_text_view_set_editable(GTK_TEXT_VIEW(d->read), TRUE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(d->read), TRUE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(d->read), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(d->read), READ_MARGIN);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(d->read), READ_MARGIN);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(d->read), 24);
    gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(d->read), 40);
    g_signal_connect(d->read, "button-press-event", G_CALLBACK(on_read_button), d);
    g_signal_connect(d->read, "button-release-event", G_CALLBACK(on_read_button), d);
    g_signal_connect(d->read, "button-release-event", G_CALLBACK(on_read_click), d);

    d->stack = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(d->stack), GTK_STACK_TRANSITION_TYPE_CROSSFADE);
    gtk_stack_set_transition_duration(GTK_STACK(d->stack), 120);
    gtk_stack_add_named(GTK_STACK(d->stack), scrolled(d->edit), "edit");
    gtk_stack_add_named(GTK_STACK(d->stack), scrolled(d->read), "read");
    hl_set_theme(d->ebuf, hl_colors());
    g_signal_connect(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(d->edit)), "value-changed", G_CALLBACK(on_edit_scrolled), d);
    g_signal_connect(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(d->edit)), "changed", G_CALLBACK(on_edit_scrolled), d);
    d->page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    d->fmt = fmt_bar_new();
    gtk_box_pack_start(GTK_BOX(d->page), d->fmt, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(d->page), d->stack, TRUE, TRUE, 0);
    g_object_set_data(G_OBJECT(d->page), "doc", d);
    accept_files(d->edit);
    accept_files(d->read);

    g_signal_connect(d->ebuf, "changed", G_CALLBACK(on_changed), d);
    g_signal_connect(d->ebuf, "modified-changed", G_CALLBACK(on_modified), d);
    g_signal_connect(d->ebuf, "mark-set", G_CALLBACK(on_mark_set), d);
    g_signal_connect(d->ebuf, "insert-text", G_CALLBACK(on_insert_text), d);
    g_signal_connect(d->ebuf, "delete-range", G_CALLBACK(on_delete_range), d);
    g_signal_connect(d->ebuf, "begin-user-action", G_CALLBACK(on_begin_action), d);
    g_signal_connect(d->ebuf, "end-user-action", G_CALLBACK(on_end_action), d);
    g_signal_connect(d->edit, "paste-clipboard", G_CALLBACK(on_paste), d);
    g_signal_connect(d->read, "paste-clipboard", G_CALLBACK(on_paste), d);
    g_signal_connect(d->read, "key-press-event", G_CALLBACK(on_read_key), d);
    g_signal_connect(d->read, "cut-clipboard", G_CALLBACK(on_read_cut), d);
    g_signal_connect(d->rbuf, "insert-text", G_CALLBACK(on_read_insert), d);
    g_signal_connect_after(d->rbuf, "insert-text", G_CALLBACK(on_read_inserted), d);
    g_signal_connect(d->rbuf, "delete-range", G_CALLBACK(on_read_delete), d);
    g_signal_connect_after(d->rbuf, "delete-range", G_CALLBACK(on_read_deleted), d);
    g_signal_connect(d->rbuf, "mark-set", G_CALLBACK(on_read_mark_set), d);
    g_signal_connect(d->edit, "key-press-event", G_CALLBACK(on_edit_key), d);
    g_signal_connect(d->edit, "focus-out-event", G_CALLBACK(on_edit_focus_out), d);
    g_signal_connect(d->edit, "populate-popup", G_CALLBACK(on_edit_popup), d);
    g_signal_connect(d->read, "populate-popup", G_CALLBACK(on_read_popup), d);
    g_signal_connect(d->edit, "button-press-event", G_CALLBACK(on_view_press), d);
    g_signal_connect(d->read, "button-press-event", G_CALLBACK(on_view_press), d);

    d->tab_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *ev = gtk_event_box_new();
    d->tab_label = gtk_label_new("Untitled");
    gtk_container_add(GTK_CONTAINER(ev), d->tab_label);
    g_signal_connect(ev, "button-release-event", G_CALLBACK(on_tab_middle), d);
    GtkWidget *close = gtk_button_new_from_icon_name("window-close-symbolic", GTK_ICON_SIZE_MENU);
    gtk_button_set_relief(GTK_BUTTON(close), GTK_RELIEF_NONE);
    gtk_widget_set_tooltip_text(close, "Close tab (Ctrl+W)");
    g_signal_connect(close, "clicked", G_CALLBACK(on_tab_close), d);
    gtk_box_pack_start(GTK_BOX(d->tab_box), ev, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(d->tab_box), close, FALSE, FALSE, 0);
    gtk_widget_show_all(d->tab_box);

    gtk_widget_show_all(d->page);
    gtk_widget_set_visible(d->fmt, g_fmt_bar);
    int n = gtk_notebook_append_page(GTK_NOTEBOOK(g_notebook), d->page, d->tab_box);
    gtk_notebook_set_tab_reorderable(GTK_NOTEBOOK(g_notebook), d->page, TRUE);
    gtk_notebook_set_current_page(GTK_NOTEBOOK(g_notebook), n);
    show_view(d, g_view);
    update_title(d);
    return d;
}

static int doc_is_blank(doc *d)
{
    return !d->path && gtk_text_buffer_get_char_count(d->ebuf) == 0 && !gtk_text_buffer_get_modified(d->ebuf);
}

static void set_doc_text(doc *d, const char *text)
{
    d->in_undo = 1;
    gtk_text_buffer_set_text(d->ebuf, text, -1);
    d->in_undo = 0;
    g_ptr_array_set_size(d->undo, 0);
    g_ptr_array_set_size(d->redo, 0);
    gtk_text_buffer_set_modified(d->ebuf, FALSE);
    GtkTextIter s;
    gtk_text_buffer_get_start_iter(d->ebuf, &s);
    gtk_text_buffer_place_cursor(d->ebuf, &s);
    d->read_stale = 1;
    d->raw_line = d->raw_last = -1;
    d->no_welcome = 0;
    hl_cancel(d);
    if (g_syntax) hl_paint(d, 0); /* colored at once, not after the typing pause */
}

static void disk_remember(doc *d, const char *path, const char *data, gsize len);
static void disk_watch(doc *d);
static void disk_unwatch(doc *d);

/* Reads a Markdown file: the text as UTF-8 with \n line ends (a BOM dropped,
 * Windows-1252 converted), *crlf set when the file uses CRLF, and the bytes
 * as they are on disk in *raw / *raw_len (for the change stamp). NULL on a
 * read error. */
static char *read_doc_file(const char *path, int *crlf, char **raw, gsize *raw_len, GError **err)
{
    char *data = NULL;
    gsize len = 0;
    if (!g_file_get_contents(path, &data, &len, err)) return NULL;
    char *text = data;
    if (len >= 3 && (unsigned char)data[0] == 0xEF && (unsigned char)data[1] == 0xBB && (unsigned char)data[2] == 0xBF)
        text = data + 3;
    char *utf8 = g_utf8_validate(text, -1, NULL) ? g_strdup(text)
                                                  : g_convert(text, -1, "UTF-8", "WINDOWS-1252", NULL, NULL, NULL);
    if (!utf8) utf8 = g_strdup("");
    *crlf = strstr(utf8, "\r\n") != NULL;
    if (*crlf) { /* keep \n inside, restore CRLF when saving */
        char *o = utf8, *w = utf8;
        for (; *o; o++)
            if (*o != '\r') *w++ = *o;
        *w = 0;
    }
    if (raw) {
        *raw = data;
        *raw_len = len;
    } else {
        g_free(data);
    }
    return utf8;
}

static void open_path(const char *path)
{
    char *full = g_canonicalize_filename(path, NULL);
    int n = gtk_notebook_get_n_pages(GTK_NOTEBOOK(g_notebook));
    for (int i = 0; i < n; i++) {
        doc *o = nth_doc(i);
        if (o && o->path && strcmp(o->path, full) == 0) {
            gtk_notebook_set_current_page(GTK_NOTEBOOK(g_notebook), i);
            g_free(full);
            return;
        }
    }
    char *raw = NULL;
    gsize raw_len = 0;
    int crlf = 0;
    GError *err = NULL;
    char *utf8 = read_doc_file(full, &crlf, &raw, &raw_len, &err);
    if (!utf8) {
        GtkWidget *m = gtk_message_dialog_new(GTK_WINDOW(g_win), GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_OK,
                                              "Could not open %s", full);
        gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(m), "%s", err ? err->message : "");
        gtk_dialog_run(GTK_DIALOG(m));
        gtk_widget_destroy(m);
        g_clear_error(&err);
        g_free(full);
        return;
    }
    doc *d = current_doc();
    if (!d || !doc_is_blank(d)) d = new_tab();
    g_free(d->path);
    d->path = full;
    d->crlf = crlf;
    set_doc_text(d, utf8);
    g_free(utf8);
    disk_remember(d, full, raw, raw_len);
    g_free(raw);
    disk_watch(d);
    gtk_recent_manager_add_item(gtk_recent_manager_get_default(), g_filename_to_uri(full, NULL, NULL));
    show_view(d, g_view);
    update_title(d);
    update_status();
    tree_sync(d);
}

/* ---- saving ------------------------------------------------------------------ */

static int g_quiet_save; /* write errors go to the status bar (Auto Save) */

/* The text as Save writes it (CRLF restored when the file had it). */
static GString *doc_bytes(doc *d)
{
    wys_flush(d);
    char *text = buffer_text(d->ebuf);
    GString *out = g_string_sized_new(strlen(text) + 16);
    for (const char *p = text; *p; p++) {
        if (*p == '\n' && d->crlf) g_string_append_c(out, '\r');
        g_string_append_c(out, *p);
    }
    g_free(text);
    return out;
}

static int write_markdown(doc *d, const char *path)
{
    GString *out = doc_bytes(d);
    GError *err = NULL;
    int ok = g_file_set_contents(path, out->str, (gssize)out->len, &err);
    if (ok) disk_remember(d, path, out->str, out->len); /* our own save is not a change on disk */
    g_string_free(out, TRUE);
    if (!ok && g_quiet_save) { /* Auto Save: a note instead of a dialog every second */
        char *msg = g_strdup_printf("Auto Save could not write %s: %s", path, err ? err->message : "");
        status_note(msg);
        g_free(msg);
        g_clear_error(&err);
    } else if (!ok) {
        GtkWidget *m = gtk_message_dialog_new(GTK_WINDOW(g_win), GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_OK,
                                              "Could not save %s", path);
        gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(m), "%s", err ? err->message : "");
        gtk_dialog_run(GTK_DIALOG(m));
        gtk_widget_destroy(m);
        g_clear_error(&err);
    }
    return ok;
}

/* md_image_reader for HTML export: a local picture file, up to
 * MD_HTML_EMBED_MAX bytes. */
static int export_read_image(void *ctx, const char *path, mdbuf *out)
{
    (void)ctx;
    GStatBuf st;
    if (g_stat(path, &st) != 0 || !S_ISREG(st.st_mode) || (unsigned long long)st.st_size > MD_HTML_EMBED_MAX)
        return 0;
    char *data = NULL;
    gsize n = 0;
    if (!g_file_get_contents(path, &data, &n, NULL)) return 0;
    int ok = n <= MD_HTML_EMBED_MAX;
    if (ok) mdbuf_put(out, data, n);
    g_free(data);
    return ok;
}

/* The document as a complete HTML page. Local pictures are embedded (data:
 * URLs) so the file can be sent on its own; web addresses stay as written. */
static int export_html_text(const char *text, const doc *d, const char *path)
{
    md_node *tree = md_parse(text, strlen(text));
    char *base = d->path ? g_path_get_dirname(d->path) : NULL; /* unsaved: relative paths stay */
    md_html_options opt;
    memset(&opt, 0, sizeof opt);
    opt.read_image = export_read_image;
    opt.base_dir = base;
    mdbuf html;
    mdbuf_init(&html);
    md_render_html_page_ex(tree, doc_name(d), &opt, &html);
    md_free(tree);
    g_free(base);
    int ok = g_file_set_contents(path, html.data ? html.data : "", (gssize)html.len, NULL);
    mdbuf_free(&html);
    return ok;
}

static void export_html(doc *d, const char *path)
{
    wys_flush(d);
    char *text = buffer_text(d->ebuf);
    export_html_text(text, d, path);
    g_free(text);
}

/* PDF: the document laid out with Pango, page by page, onto a cairo PDF
 * surface (A4, always in the light colours). */
typedef struct pdf_ctx {
    cairo_t *cr;
    double y, width, margin, page_h;
    char *base_dir;
    PangoAlignment align; /* for the next paragraph (HTML align="...") */
    int page;    /* page being laid out, from 0 */
    int target;  /* PDF_ALL_PAGES, PDF_COUNT_ONLY, or the one page to draw (printing) */
    int clipped; /* drawing is clipped away (a page other than the target) */
    double fs;   /* font size factor (smaller for the footnotes) */
} pdf_ctx;

enum { PDF_ALL_PAGES = -1, PDF_COUNT_ONLY = -2 };

/* Printing draws one page at a time: the whole document is laid out every
 * time, and everything outside the wanted page is clipped away, so pages
 * break at exactly the same places in the PDF, the count and the print. */
static void pdf_clip_state(pdf_ctx *p)
{
    if (p->target == PDF_ALL_PAGES) return;
    int hide = p->page != p->target;
    if (hide && !p->clipped) {
        cairo_save(p->cr);
        cairo_new_path(p->cr);
        cairo_rectangle(p->cr, 0, 0, 0, 0);
        cairo_clip(p->cr);
        p->clipped = 1;
    } else if (!hide && p->clipped) {
        cairo_restore(p->cr);
        p->clipped = 0;
    }
}

static void pdf_new_page(pdf_ctx *p)
{
    if (p->target == PDF_ALL_PAGES) cairo_show_page(p->cr);
    p->page++;
    p->y = p->margin;
    pdf_clip_state(p);
}

static void pdf_markup(const md_node *parent, GString *o)
{
    for (const md_node *n = parent->first; n; n = n->next) {
        switch (n->type) {
        case MD_TEXT: {
            char *e = g_markup_escape_text(n->text, (gssize)n->len);
            g_string_append(o, e);
            g_free(e);
            break;
        }
        case MD_SOFTBREAK: g_string_append_c(o, ' '); break;
        case MD_LINEBREAK: g_string_append_c(o, '\n'); break;
        case MD_CODE: {
            char *e = g_markup_escape_text(n->text, (gssize)n->len);
            g_string_append_printf(o, "<span font_family=\"monospace\" background=\"#f0f2f5\">%s</span>", e);
            g_free(e);
            break;
        }
        case MD_EMPH: g_string_append(o, "<i>"); pdf_markup(n, o); g_string_append(o, "</i>"); break;
        case MD_STRONG: g_string_append(o, "<b>"); pdf_markup(n, o); g_string_append(o, "</b>"); break;
        case MD_STRIKE: g_string_append(o, "<s>"); pdf_markup(n, o); g_string_append(o, "</s>"); break;
        case MD_LINK:
            g_string_append(o, "<span foreground=\"#0969da\" underline=\"single\">");
            pdf_markup(n, o);
            g_string_append(o, "</span>");
            break;
        case MD_IMAGE: break;
        case MD_FOOTNOTE_REF: g_string_append_printf(o, "<sup><span foreground=\"#0969da\">%d</span></sup>", n->start); break;
        default: pdf_markup(n, o); break;
        }
    }
}

static void pdf_text(pdf_ctx *p, const char *markup, double indent, double size, double space_after)
{
    PangoLayout *l = pango_cairo_create_layout(p->cr);
    PangoFontDescription *f = pango_font_description_from_string("Sans");
    pango_font_description_set_absolute_size(f, size * p->fs * PANGO_SCALE);
    pango_layout_set_font_description(l, f);
    pango_font_description_free(f);
    pango_layout_set_width(l, (int)((p->width - indent) * PANGO_SCALE));
    pango_layout_set_wrap(l, PANGO_WRAP_WORD_CHAR);
    pango_layout_set_markup(l, markup, -1);
    pango_layout_set_alignment(l, p->align);
    p->align = PANGO_ALIGN_LEFT;
    int w, h;
    pango_layout_get_pixel_size(l, &w, &h);
    if (p->y + h > p->page_h - p->margin && p->y > p->margin) {
        pdf_new_page(p);
    }
    cairo_set_source_rgb(p->cr, 0.12, 0.14, 0.16);
    cairo_move_to(p->cr, p->margin + indent, p->y);
    pango_cairo_show_layout(p->cr, l);
    p->y += h + space_after;
    g_object_unref(l);
}

static void pdf_blocks(pdf_ctx *p, const md_node *parent, double indent, int depth);

static void pdf_block(pdf_ctx *p, const md_node *n, double indent, int depth)
{
    GString *m = g_string_new(NULL);
    switch (n->type) {
    case MD_PARAGRAPH:
        pdf_markup(n, m);
        p->align = n->align == MD_ALIGN_CENTER ? PANGO_ALIGN_CENTER : n->align == MD_ALIGN_RIGHT ? PANGO_ALIGN_RIGHT : PANGO_ALIGN_LEFT;
        pdf_text(p, m->str, indent, 10.5, 8);
        break;
    case MD_HEADING: {
        static const double sz[6] = {22, 18, 15, 13, 11.5, 10.5};
        int lv = n->level < 1 ? 1 : n->level > 6 ? 6 : n->level;
        p->y += lv <= 2 ? 10 : 6;
        g_string_append(m, "<b>");
        pdf_markup(n, m);
        g_string_append(m, "</b>");
        p->align = n->align == MD_ALIGN_CENTER ? PANGO_ALIGN_CENTER : n->align == MD_ALIGN_RIGHT ? PANGO_ALIGN_RIGHT : PANGO_ALIGN_LEFT;
        pdf_text(p, m->str, indent, sz[lv - 1], 6);
        break;
    }
    case MD_CODE_BLOCK: {
        size_t len = n->len;
        while (len && n->text[len - 1] == '\n') len--;
        char *e = g_markup_escape_text(n->text ? n->text : "", (gssize)len);
        g_string_append_printf(m, "<span font_family=\"monospace\">%s</span>", e);
        g_free(e);
        pdf_text(p, m->str, indent + 12, 9.5, 10);
        break;
    }
    case MD_THEMATIC_BREAK:
        cairo_set_source_rgb(p->cr, 0.82, 0.85, 0.88);
        cairo_rectangle(p->cr, p->margin + indent, p->y + 4, p->width - indent, 1);
        cairo_fill(p->cr);
        p->y += 14;
        break;
    case MD_BLOCKQUOTE: pdf_blocks(p, n, indent + 18, depth); break;
    case MD_LIST: {
        int num = n->ordered ? n->start : 0;
        for (const md_node *it = n->first; it; it = it->next, num++) {
            GString *li = g_string_new(NULL);
            if (it->task) g_string_append(li, it->task == MD_TASK_DONE ? "☑  " : "☐  ");
            else if (n->ordered) g_string_append_printf(li, "%d.  ", num);
            else g_string_append(li, "•  ");
            const md_node *c = it->first;
            if (c && c->type == MD_PARAGRAPH) {
                pdf_markup(c, li);
                c = c->next;
            }
            pdf_text(p, li->str, indent + 14, 10.5, 3);
            g_string_free(li, TRUE);
            for (; c; c = c->next) pdf_block(p, c, indent + 28, depth + 1);
        }
        p->y += 5;
        break;
    }
    case MD_TABLE: {
        int cols = n->columns > 0 ? n->columns : 1;
        PangoTabArray *tabs = pango_tab_array_new(cols, TRUE);
        for (int i = 0; i < cols; i++) pango_tab_array_set_tab(tabs, i, PANGO_TAB_LEFT, (int)(i * (p->width - indent) / cols));
        for (const md_node *row = n->first; row; row = row->next) {
            GString *r = g_string_new(NULL);
            if (row->header) g_string_append(r, "<b>");
            for (const md_node *cell = row->first; cell; cell = cell->next) {
                pdf_markup(cell, r);
                if (cell->next) g_string_append_c(r, '\t');
            }
            if (row->header) g_string_append(r, "</b>");
            PangoLayout *l = pango_cairo_create_layout(p->cr);
            PangoFontDescription *f = pango_font_description_from_string("Sans");
            pango_font_description_set_absolute_size(f, 10 * p->fs * PANGO_SCALE);
            pango_layout_set_font_description(l, f);
            pango_font_description_free(f);
            pango_layout_set_tabs(l, tabs);
            pango_layout_set_markup(l, r->str, -1);
            int w, h;
            pango_layout_get_pixel_size(l, &w, &h);
            if (p->y + h > p->page_h - p->margin) {
                pdf_new_page(p);
            }
            cairo_set_source_rgb(p->cr, 0.12, 0.14, 0.16);
            cairo_move_to(p->cr, p->margin + indent, p->y);
            pango_cairo_show_layout(p->cr, l);
            p->y += h + 4;
            cairo_set_source_rgb(p->cr, 0.85, 0.87, 0.9);
            cairo_rectangle(p->cr, p->margin + indent, p->y - 2, p->width - indent, 0.6);
            cairo_fill(p->cr);
            g_object_unref(l);
            g_string_free(r, TRUE);
        }
        pango_tab_array_free(tabs);
        p->y += 8;
        break;
    }
    case MD_HTML_BLOCK: {
        if (n->from_html) {
            pdf_blocks(p, n, indent, depth);
            break;
        }
        char *e = g_markup_escape_text(n->text ? n->text : "", (gssize)n->len);
        g_string_append_printf(m, "<span font_family=\"monospace\" foreground=\"#6e7781\">%s</span>", e);
        g_free(e);
        pdf_text(p, m->str, indent, 9.5, 8);
        break;
    }
    default: break;
    }
    /* pictures of a paragraph, drawn after its text */
    if (n->type == MD_PARAGRAPH)
        for (const md_node *c = n->first; c; c = c->next) {
            if (c->type != MD_IMAGE || !c->url || strstr(c->url, "://")) continue;
            char *path = g_path_is_absolute(c->url) ? g_strdup(c->url) : g_build_filename(p->base_dir, c->url, NULL);
            GdkPixbuf *pb = gdk_pixbuf_new_from_file(path, NULL);
            g_free(path);
            if (!pb) continue;
            double w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb), s = 0.75;
            if (c->width > 0 && c->width * 0.75 < w * s) s = c->width * 0.75 / w; /* width="..." from HTML */
            if (w * s > p->width - indent) s = (p->width - indent) / w;
            if (p->y + h * s > p->page_h - p->margin) {
                pdf_new_page(p);
            }
            cairo_save(p->cr);
            cairo_translate(p->cr, p->margin + indent, p->y);
            cairo_scale(p->cr, s, s);
            gdk_cairo_set_source_pixbuf(p->cr, pb, 0, 0);
            cairo_paint(p->cr);
            cairo_restore(p->cr);
            p->y += h * s + 10;
            g_object_unref(pb);
        }
    g_string_free(m, TRUE);
}

static void pdf_blocks(pdf_ctx *p, const md_node *parent, double indent, int depth)
{
    for (const md_node *n = parent->first; n; n = n->next) pdf_block(p, n, indent, depth);
}

/* The footnotes after the body: a short rule, then the referenced notes in
 * number order in a smaller font. (Front matter is not printed at all:
 * pdf_block skips it like the definitions where they stand.) */
static void pdf_notes(pdf_ctx *p, const md_node *doc_node)
{
    if (!doc_node->note) return;
    p->y += 12;
    if (p->y + 40 > p->page_h - p->margin) pdf_new_page(p);
    cairo_set_source_rgb(p->cr, 0.75, 0.78, 0.82);
    cairo_rectangle(p->cr, p->margin, p->y, 140, 0.6);
    cairo_fill(p->cr);
    p->y += 10;
    p->fs = 0.86;
    for (const md_node *def = doc_node->note; def; def = def->note) {
        GString *li = g_string_new(NULL);
        g_string_append_printf(li, "<span foreground=\"#6e7781\">%d.</span>  ", def->start);
        const md_node *c = def->first;
        if (c && c->type == MD_PARAGRAPH) {
            pdf_markup(c, li);
            c = c->next;
        }
        pdf_text(p, li->str, 0, 10.5, 4);
        g_string_free(li, TRUE);
        for (; c; c = c->next) pdf_block(p, c, 16, 1);
    }
    p->fs = 1;
}

/* Lays the document out on cr, a page of W x H points (always the light
 * colours). Returns the number of pages. */
static int pdf_render(cairo_t *cr, double W, double H, doc *d, int target)
{
    wys_flush(d);
    const double M = 54;
    pdf_ctx p;
    memset(&p, 0, sizeof p);
    p.cr = cr;
    p.margin = M;
    p.y = M;
    p.width = W - 2 * M;
    p.page_h = H;
    p.target = target;
    p.base_dir = d->path ? g_path_get_dirname(d->path) : g_get_current_dir();
    p.align = PANGO_ALIGN_LEFT;
    p.fs = 1;
    pdf_clip_state(&p);
    char *text = buffer_text(d->ebuf);
    md_node *tree = md_parse(text, strlen(text));
    md_expand_html(tree);
    g_free(text);
    pdf_blocks(&p, tree, 0, 0);
    pdf_notes(&p, tree);
    md_free(tree);
    g_free(p.base_dir);
    if (p.clipped) cairo_restore(cr);
    return p.page + 1;
}

static int export_pdf(doc *d, const char *path)
{
    const double W = 595.28, H = 841.89;
    cairo_surface_t *s = cairo_pdf_surface_create(path, W, H);
    if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(s);
        return 0;
    }
    cairo_pdf_surface_set_metadata(s, CAIRO_PDF_METADATA_TITLE, doc_name(d));
    cairo_pdf_surface_set_metadata(s, CAIRO_PDF_METADATA_CREATOR, "Domdly " DOMDLY_VERSION_STR);
    cairo_t *cr = cairo_create(s);
    pdf_render(cr, W, H, d, PDF_ALL_PAGES);
    cairo_destroy(cr);
    cairo_surface_finish(s);
    int ok = cairo_surface_status(s) == CAIRO_STATUS_SUCCESS;
    cairo_surface_destroy(s);
    return ok;
}

/* ---- printing (the same layout as the PDF export) ----------------------------- */

static GtkPrintSettings *g_print_settings; /* kept between prints of this session */

static void on_begin_print(GtkPrintOperation *op, GtkPrintContext *pc, gpointer data)
{
    int n = pdf_render(gtk_print_context_get_cairo_context(pc), gtk_print_context_get_width(pc),
                       gtk_print_context_get_height(pc), (doc *)data, PDF_COUNT_ONLY);
    gtk_print_operation_set_n_pages(op, n > 0 ? n : 1);
}

static void on_draw_page(GtkPrintOperation *op, GtkPrintContext *pc, gint page, gpointer data)
{
    (void)op;
    pdf_render(gtk_print_context_get_cairo_context(pc), gtk_print_context_get_width(pc),
               gtk_print_context_get_height(pc), (doc *)data, page);
}

static void print_doc(doc *d)
{
    if (!d) return;
    GtkPrintOperation *op = gtk_print_operation_new();
    if (!g_print_settings) {
        g_print_settings = gtk_print_settings_new();
        char *base = g_strdup(doc_name(d));
        char *dot = strrchr(base, '.');
        if (dot && dot != base) *dot = 0;
        gtk_print_settings_set(g_print_settings, GTK_PRINT_SETTINGS_OUTPUT_BASENAME, base);
        g_free(base);
    }
    gtk_print_operation_set_print_settings(op, g_print_settings);
    gtk_print_operation_set_use_full_page(op, TRUE); /* our own margins, as in the PDF */
    gtk_print_operation_set_unit(op, GTK_UNIT_POINTS);
    gtk_print_operation_set_job_name(op, doc_name(d));
    gtk_print_operation_set_embed_page_setup(op, TRUE);
    g_signal_connect(op, "begin-print", G_CALLBACK(on_begin_print), d);
    g_signal_connect(op, "draw-page", G_CALLBACK(on_draw_page), d);
    GError *err = NULL;
    GtkPrintOperationResult r = gtk_print_operation_run(op, GTK_PRINT_OPERATION_ACTION_PRINT_DIALOG, GTK_WINDOW(g_win), &err);
    if (r == GTK_PRINT_OPERATION_RESULT_APPLY) {
        g_object_unref(g_print_settings);
        g_print_settings = g_object_ref(gtk_print_operation_get_print_settings(op));
    } else if (r == GTK_PRINT_OPERATION_RESULT_ERROR) {
        GtkWidget *m = gtk_message_dialog_new(GTK_WINDOW(g_win), GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_OK,
                                              "Could not print %s", doc_name(d));
        gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(m), "%s", err ? err->message : "");
        gtk_dialog_run(GTK_DIALOG(m));
        gtk_widget_destroy(m);
    }
    g_clear_error(&err);
    g_object_unref(op);
}

/* Reopens the most recently closed tab. A file that was moved or deleted
 * since is skipped (and said so in the status bar); the one before it is
 * tried instead. */
static void reopen_closed(void)
{
    char *missing = NULL;
    closed_tab *c;
    while ((c = g_queue_pop_tail(&g_closed)) != NULL) {
        int ok = 0;
        if (c->path) {
            if (g_file_test(c->path, G_FILE_TEST_IS_REGULAR)) {
                open_path(c->path);
                ok = 1;
            } else {
                g_free(missing);
                missing = g_path_get_basename(c->path);
            }
        } else if (c->text) {
            doc *d = current_doc();
            if (!d || !doc_is_blank(d)) d = new_tab();
            set_doc_text(d, c->text);
            gtk_text_buffer_set_modified(d->ebuf, TRUE); /* still unsaved */
            show_view(d, g_view);
            update_title(d);
            ok = 1;
        }
        g_free(c->path);
        g_free(c->text);
        g_free(c);
        if (ok) break;
    }
    if (missing) {
        char *msg = g_strdup_printf("%s was moved or deleted, so it could not be reopened.", missing);
        status_note(msg);
        g_free(msg);
        g_free(missing);
    }
}

static GtkFileFilter *filter(const char *name, const char *pattern)
{
    GtkFileFilter *f = gtk_file_filter_new();
    gtk_file_filter_set_name(f, name);
    gtk_file_filter_add_pattern(f, pattern);
    return f;
}

/* ---- files changed on disk -----------------------------------------------------------
 * Every tab with a file remembers what the file was when it was last loaded
 * or saved (modification time, size and a SHA-256 of the bytes) and watches
 * the folder that holds it (sync tools such as Syncthing, and many editors,
 * save by writing a temporary file and renaming it over the old one). A
 * moment after an event, and whenever the window gets the focus, the file is
 * compared again:
 *  - tab without unsaved changes: the new text is loaded silently, as one
 *    undo step, with the caret and the view kept on the same lines;
 *  - tab with unsaved changes: the user is asked (when the tab is, or
 *    becomes, the active one) to reload or to keep their version;
 *  - file gone: the text stays and the tab counts as modified.
 * Save and Auto Save look first and never overwrite a change made elsewhere
 * without asking. Our own saves update the stamp, so they never look like a
 * change. */

enum { DISK_SAME, DISK_CHANGED, DISK_GONE };
#define DISK_DELAY_MS 350 /* after the last event in the folder */

static int doc_alive(const doc *d);
static int g_disk_asking; /* a reload question is open */

static int disk_stat(const char *path, gint64 *mtime, goffset *size)
{
    GFile *f = g_file_new_for_path(path);
    GFileInfo *fi = g_file_query_info(f,
                                      G_FILE_ATTRIBUTE_STANDARD_TYPE "," G_FILE_ATTRIBUTE_STANDARD_SIZE
                                      "," G_FILE_ATTRIBUTE_TIME_MODIFIED "," G_FILE_ATTRIBUTE_TIME_MODIFIED_USEC,
                                      G_FILE_QUERY_INFO_NONE, NULL, NULL);
    g_object_unref(f);
    if (!fi) return 0;
    int ok = g_file_info_get_file_type(fi) == G_FILE_TYPE_REGULAR;
    *mtime = (gint64)g_file_info_get_attribute_uint64(fi, G_FILE_ATTRIBUTE_TIME_MODIFIED) * G_USEC_PER_SEC +
             g_file_info_get_attribute_uint32(fi, G_FILE_ATTRIBUTE_TIME_MODIFIED_USEC);
    *size = g_file_info_get_size(fi);
    g_object_unref(fi);
    return ok;
}

static char *hash_bytes(const char *data, gsize len)
{
    return g_compute_checksum_for_data(G_CHECKSUM_SHA256, (const guchar *)data, len);
}

/* The file at path holds these bytes now (just loaded or written). */
static void disk_remember(doc *d, const char *path, const char *data, gsize len)
{
    g_free(d->disk_hash);
    d->disk_hash = hash_bytes(data, len);
    d->disk_known = disk_stat(path, &d->disk_mtime, &d->disk_size);
    d->disk_missing = !d->disk_known;
    d->disk_conflict = 0;
    d->disk_gone_mod = 0;
}

/* The file as it is now counts as seen (Keep my version, a recovered tab):
 * a later save overwrites it without asking, a later change is noticed. */
static void disk_adopt(doc *d)
{
    char *data = NULL;
    gsize len = 0;
    if (d->path && g_file_get_contents(d->path, &data, &len, NULL)) {
        disk_remember(d, d->path, data, len);
        g_free(data);
    } else {
        d->disk_known = 0;
        d->disk_missing = d->path != NULL;
    }
}

/* Compares the file with the stamp of the last load or save. */
static int disk_state(doc *d)
{
    if (!d->path) return DISK_SAME;
    gint64 mt;
    goffset sz;
    if (!disk_stat(d->path, &mt, &sz)) return DISK_GONE;
    if (d->disk_known && mt == d->disk_mtime && sz == d->disk_size) return DISK_SAME;
    if (d->disk_known && d->disk_hash) {
        char *data = NULL;
        gsize len = 0;
        if (g_file_get_contents(d->path, &data, &len, NULL)) {
            char *h = hash_bytes(data, len);
            int same = !strcmp(h, d->disk_hash);
            g_free(h);
            g_free(data);
            if (same) { /* touched, not changed */
                d->disk_mtime = mt;
                d->disk_size = sz;
                return DISK_SAME;
            }
        }
    }
    return DISK_CHANGED;
}

/* 1 when the file holds exactly what Save would write now. */
static int disk_matches_text(doc *d, char **data_out, gsize *len_out)
{
    char *data = NULL;
    gsize len = 0;
    if (!d->path || !g_file_get_contents(d->path, &data, &len, NULL)) return 0;
    GString *mine = doc_bytes(d);
    int same = mine->len == len && memcmp(mine->str, data, len) == 0;
    g_string_free(mine, TRUE);
    if (same && data_out) {
        *data_out = data;
        *len_out = len;
    } else {
        g_free(data);
    }
    return same;
}

static gboolean read_keep_idle(gpointer data)
{
    doc *d = (doc *)data;
    if (!doc_alive(d) || d->read_keep_line < 0) return G_SOURCE_REMOVE;
    int k = mark_for_line(d, d->read_keep_line);
    d->read_keep_line = -1;
    if (k >= 0) gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(d->read), g_ptr_array_index(d->marks, k), 0, TRUE, 0, 0);
    return G_SOURCE_REMOVE;
}

/* Replaces the text with the file: only the part that differs, as one undo
 * step (Ctrl+Z brings the old text back), with the caret and the top of the
 * view kept on the same lines. */
static void disk_reload(doc *d)
{
    int crlf = 0;
    char *raw = NULL;
    gsize raw_len = 0;
    char *text = d->path ? read_doc_file(d->path, &crlf, &raw, &raw_len, NULL) : NULL;
    if (!text) return; /* gone in between: the next check says so */
    GtkTextBuffer *b = d->ebuf;
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_mark(b, &it, gtk_text_buffer_get_insert(b));
    int cl = gtk_text_iter_get_line(&it), cc = gtk_text_iter_get_line_offset(&it);
    int top = top_line_of_edit(d);
    int rtop = d == current_doc() && g_view == VIEW_READ ? read_top_line(d) : -1;
    char *old = buffer_text(b);
    size_t ol = strlen(old), nl = strlen(text), p = 0, s = 0;
    while (p < ol && p < nl && old[p] == text[p]) p++;
    while (p > 0 && ((unsigned char)old[p] & 0xC0) == 0x80) p--; /* at a character start */
    while (s < ol - p && s < nl - p && old[ol - 1 - s] == text[nl - 1 - s]) s++;
    while (s > 0 && ((unsigned char)old[ol - s] & 0xC0) == 0x80) s--;
    GtkTextIter a, e;
    d->reloading = 1;
    gtk_text_buffer_begin_user_action(b);
    gtk_text_buffer_get_iter_at_offset(b, &a, (gint)g_utf8_strlen(old, (gssize)p));
    gtk_text_buffer_get_iter_at_offset(b, &e, (gint)g_utf8_strlen(old, (gssize)(ol - s)));
    if (ol - s > p) gtk_text_buffer_delete(b, &a, &e);
    if (nl - s > p) gtk_text_buffer_insert(b, &a, text + p, (gint)(nl - s - p));
    gtk_text_buffer_end_user_action(b);
    d->reloading = 0;
    d->crlf = crlf;
    gtk_text_buffer_set_modified(b, FALSE);
    disk_remember(d, d->path, raw, raw_len);
    int lines = gtk_text_buffer_get_line_count(b);
    gtk_text_buffer_get_iter_at_line(b, &it, cl < lines ? cl : lines - 1);
    if (!gtk_text_iter_ends_line(&it)) {
        GtkTextIter end = it;
        gtk_text_iter_forward_to_line_end(&end);
        if (cc < gtk_text_iter_get_line_offset(&end)) gtk_text_iter_set_line_offset(&it, cc);
        else it = end;
    }
    gtk_text_buffer_place_cursor(b, &it);
    if (top > 0) {
        GtkTextIter t;
        gtk_text_buffer_get_iter_at_line(b, &t, top);
        GtkTextMark *m = gtk_text_buffer_create_mark(b, NULL, &t, TRUE);
        gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(d->edit), m, 0, TRUE, 0, 0);
        gtk_text_buffer_delete_mark(b, m);
    }
    if (rtop >= 0) { /* the Read view shows the new text at the same block, once it is laid out */
        render_read(d);
        d->read_keep_line = rtop;
        g_idle_add_full(G_PRIORITY_LOW, read_keep_idle, d, NULL);
    }
    update_title(d);
    g_free(old);
    g_free(text);
    g_free(raw);
}

static void disk_reloaded_note(doc *d)
{
    if (d == current_doc()) {
        status_note("Reloaded: file changed on disk");
    } else {
        char *msg = g_strdup_printf("Reloaded %s: file changed on disk", doc_name(d));
        status_note(msg);
        g_free(msg);
    }
}

static gboolean disk_ask_idle(gpointer data);

/* Looks at the file of d and does what the comment above says. */
static void disk_check(doc *d)
{
    wys_flush(d);
    if (!d->path || d->reloading) return;
    int st = disk_state(d);
    if (st == DISK_SAME) return;
    if (st == DISK_GONE) {
        if (d->disk_missing) return;
        d->disk_missing = 1;
        d->disk_known = 0;
        if (!gtk_text_buffer_get_modified(d->ebuf)) {
            gtk_text_buffer_set_modified(d->ebuf, TRUE); /* the text exists only here now */
            d->disk_gone_mod = 1;
        }
        char *msg = g_strdup_printf("%s was deleted or moved on disk; the text is kept here, Save writes it again",
                                    doc_name(d));
        status_note(msg);
        g_free(msg);
        return;
    }
    char *data = NULL;
    gsize len = 0;
    if (disk_matches_text(d, &data, &len)) { /* the same text as this tab: nothing to do */
        disk_remember(d, d->path, data, len);
        g_free(data);
        gtk_text_buffer_set_modified(d->ebuf, FALSE);
        return;
    }
    if (!gtk_text_buffer_get_modified(d->ebuf) || d->disk_gone_mod) {
        disk_reload(d);
        disk_reloaded_note(d);
        return;
    }
    if (!d->disk_conflict) {
        d->disk_conflict = 1;
        if (d == current_doc()) g_idle_add(disk_ask_idle, NULL);
    }
}

/* The tab has unsaved changes and its file changed: reload or keep? */
static void disk_ask(doc *d)
{
    g_disk_asking = 1;
    g_in_prompt = 1;
    GtkWidget *m = gtk_message_dialog_new(GTK_WINDOW(g_win), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE,
                                          "%s changed on disk", doc_name(d));
    gtk_message_dialog_format_secondary_text(
        GTK_MESSAGE_DIALOG(m), "Another program or a sync service changed the file while this tab has unsaved changes.\n\n"
                               "Reload from disk to get the new version (Ctrl+Z brings your text back), or keep your "
                               "version (saving it then replaces the file).");
    gtk_dialog_add_buttons(GTK_DIALOG(m), "_Keep My Version", GTK_RESPONSE_REJECT, "_Reload from Disk", GTK_RESPONSE_ACCEPT,
                           NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(m), GTK_RESPONSE_REJECT);
    int r = gtk_dialog_run(GTK_DIALOG(m));
    gtk_widget_destroy(m);
    g_in_prompt = 0;
    g_disk_asking = 0;
    if (!doc_alive(d)) return;
    d->disk_conflict = 0;
    if (r == GTK_RESPONSE_ACCEPT) {
        if (disk_state(d) == DISK_GONE) {
            disk_check(d);
        } else {
            disk_reload(d);
            disk_reloaded_note(d);
        }
    } else { /* also Esc: nothing is lost */
        disk_adopt(d);
        status_note("Kept your version; Save replaces the file on disk");
        autosave_schedule(d); /* Auto Save writes it now that the question is answered */
    }
}

static gboolean disk_ask_idle(gpointer data)
{
    (void)data;
    doc *d = g_win ? current_doc() : NULL;
    if (d && d->disk_conflict && !g_disk_asking && !g_in_prompt && gtk_window_is_active(GTK_WINDOW(g_win))) disk_ask(d);
    return G_SOURCE_REMOVE;
}

/* Save: 1 = go on writing. When the file changed since it was loaded or
 * saved here, the user chooses: overwrite, reload, or cancel. */
static int disk_save_ok(doc *d)
{
    if (disk_state(d) != DISK_CHANGED || disk_matches_text(d, NULL, NULL)) return 1;
    g_disk_asking = 1;
    g_in_prompt = 1;
    GtkWidget *m = gtk_message_dialog_new(GTK_WINDOW(g_win), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE,
                                          "%s changed on disk", doc_name(d));
    gtk_message_dialog_format_secondary_text(
        GTK_MESSAGE_DIALOG(m), "Another program or a sync service changed the file since it was opened or last saved "
                               "here.\n\nOverwrite it with this tab's text, or reload it from disk (Ctrl+Z brings your "
                               "text back)?");
    gtk_dialog_add_buttons(GTK_DIALOG(m), "_Cancel", GTK_RESPONSE_CANCEL, "_Reload", GTK_RESPONSE_REJECT, "_Overwrite",
                           GTK_RESPONSE_ACCEPT, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(m), GTK_RESPONSE_CANCEL);
    int r = gtk_dialog_run(GTK_DIALOG(m));
    gtk_widget_destroy(m);
    g_in_prompt = 0;
    g_disk_asking = 0;
    if (r == GTK_RESPONSE_ACCEPT) return 1;
    if (r == GTK_RESPONSE_REJECT) {
        disk_reload(d);
        disk_reloaded_note(d);
    }
    return 0;
}

static gboolean disk_fire(gpointer data)
{
    doc *d = (doc *)data;
    d->mon_timer = 0;
    disk_check(d);
    return G_SOURCE_REMOVE;
}

static void on_disk_event(GFileMonitor *m, GFile *f, GFile *other, GFileMonitorEvent ev, gpointer data)
{
    (void)m;
    doc *d = (doc *)data;
    if (!d->path || ev == G_FILE_MONITOR_EVENT_PRE_UNMOUNT || ev == G_FILE_MONITOR_EVENT_UNMOUNTED) return;
    char *a = f ? g_file_get_path(f) : NULL, *b = other ? g_file_get_path(other) : NULL;
    int hit = (a && !strcmp(a, d->path)) || (b && !strcmp(b, d->path));
    g_free(a);
    g_free(b);
    if (!hit) return;
    if (d->mon_timer) g_source_remove(d->mon_timer);
    d->mon_timer = g_timeout_add(DISK_DELAY_MS, disk_fire, d);
}

static void disk_unwatch(doc *d)
{
    if (d->mon_timer) {
        g_source_remove(d->mon_timer);
        d->mon_timer = 0;
    }
    if (!d->mon) return;
    g_signal_handlers_disconnect_by_data(d->mon, d);
    g_file_monitor_cancel(d->mon);
    g_object_unref(d->mon);
    d->mon = NULL;
}

/* Watches the folder of the file: a rename over the file (an atomic save)
 * is seen there, where a watch on the file itself could lose track. */
static void disk_watch(doc *d)
{
    disk_unwatch(d);
    if (!d->path) return;
    char *dir = g_path_get_dirname(d->path);
    GFile *f = g_file_new_for_path(dir);
    d->mon = g_file_monitor_directory(f, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
    g_object_unref(f);
    g_free(dir);
    if (d->mon) g_signal_connect(d->mon, "changed", G_CALLBACK(on_disk_event), d);
}

/* The window got the focus: every tab looks at its file (folders on network
 * or Windows drives may send no events at all). */
static void disk_check_all(void)
{
    int n = gtk_notebook_get_n_pages(GTK_NOTEBOOK(g_notebook));
    for (int i = 0; i < n; i++) {
        doc *d = nth_doc(i);
        if (d) disk_check(d);
    }
    g_idle_add(disk_ask_idle, NULL);
}

/* One dialog for every format: Markdown, PDF or HTML. */
static int save_doc(doc *d, int save_as)
{
    if (!d) return 0;
    wys_flush(d);
    if (d->path && !save_as) {
        if (!disk_save_ok(d)) return 0; /* changed on disk since: overwrite, reload or cancel */
        if (!write_markdown(d, d->path)) return 0;
        gtk_text_buffer_set_modified(d->ebuf, FALSE);
        tree_refresh();
        return 1;
    }
    GtkFileChooserNative *dlg =
        gtk_file_chooser_native_new("Save as", GTK_WINDOW(g_win), GTK_FILE_CHOOSER_ACTION_SAVE, "_Save", "_Cancel");
    GtkFileChooser *fc = GTK_FILE_CHOOSER(dlg);
    gtk_file_chooser_set_do_overwrite_confirmation(fc, TRUE);
    GtkFileFilter *fmd = filter("Markdown (*.md)", "*.md"), *fpdf = filter("PDF document (*.pdf)", "*.pdf"),
                  *fhtml = filter("HTML page (*.html)", "*.html");
    gtk_file_chooser_add_filter(fc, fmd);
    gtk_file_chooser_add_filter(fc, fpdf);
    gtk_file_chooser_add_filter(fc, fhtml);
    char *base = g_strdup(doc_name(d));
    if (!d->path) {
        g_free(base);
        base = g_strdup("Untitled.md");
    }
    gtk_file_chooser_set_current_name(fc, base);
    g_free(base);
    if (d->path) {
        char *dir = g_path_get_dirname(d->path);
        gtk_file_chooser_set_current_folder(fc, dir);
        g_free(dir);
    }
    int ok = 0;
    if (gtk_native_dialog_run(GTK_NATIVE_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        char *path = gtk_file_chooser_get_filename(fc);
        GtkFileFilter *chosen = gtk_file_chooser_get_filter(fc);
        char *final = NULL;
        if (chosen == fpdf && !g_str_has_suffix(path, ".pdf")) final = g_strconcat(path, ".pdf", NULL);
        else if (chosen == fhtml && !g_str_has_suffix(path, ".html")) final = g_strconcat(path, ".html", NULL);
        else final = g_strdup(path);
        if (g_str_has_suffix(final, ".pdf")) {
            ok = export_pdf(d, final);
        } else if (g_str_has_suffix(final, ".html") || g_str_has_suffix(final, ".htm")) {
            export_html(d, final);
            ok = 1;
        } else if ((ok = write_markdown(d, final))) {
            g_free(d->path);
            d->path = g_strdup(final);
            gtk_text_buffer_set_modified(d->ebuf, FALSE);
            d->read_stale = 1;
            disk_watch(d);
            update_title(d);
        }
        g_free(final);
        g_free(path);
    }
    g_object_unref(dlg);
    if (ok) {
        tree_sync(d);
        tree_refresh();
    }
    return ok;
}

/* ---- crash recovery and Auto Save ----------------------------------------------
 * While a tab has unsaved changes, its text is copied about 2 s after typing
 * stops to $XDG_STATE_HOME/domdly/recovery/ (one file per tab, written to a
 * temporary file and renamed over the old copy). The copy goes away when the
 * tab is saved or discarded and at a normal exit; whatever is left at the
 * next start was lost in a crash and is opened again as unsaved tabs.
 *
 * File format: the line "DOMDLY-RECOVERY 1", then "path=<file URI or
 * empty>" and "crlf=<0|1>", an empty line, then the text as it was. */

#define REC_MAGIC "DOMDLY-RECOVERY 1\n"
#define REC_DELAY_MS 2000
#define AUTOSAVE_DELAY_MS 1000

static char *recovery_dir(void)
{
    const char *x = g_getenv("XDG_STATE_HOME");
    if (x && g_path_is_absolute(x)) return g_build_filename(x, "domdly", "recovery", NULL);
    return g_build_filename(g_get_home_dir(), ".local", "state", "domdly", "recovery", NULL);
}

static void recovery_unlink(const char *name)
{
    char *dir = recovery_dir();
    char *f = g_build_filename(dir, name, NULL);
    g_remove(f);
    g_free(f);
    g_free(dir);
}

static void recovery_remove(doc *d)
{
    if (d->rec_timer) {
        g_source_remove(d->rec_timer);
        d->rec_timer = 0;
    }
    if (!d->rec_name) return;
    recovery_unlink(d->rec_name);
    g_free(d->rec_name);
    d->rec_name = NULL;
}

static void recovery_write(doc *d)
{
    wys_flush(d);
    if (!gtk_text_buffer_get_modified(d->ebuf) || (!d->path && gtk_text_buffer_get_char_count(d->ebuf) == 0)) {
        recovery_remove(d);
        return;
    }
    char *dir = recovery_dir();
    if (g_mkdir_with_parents(dir, 0700) != 0) {
        g_free(dir);
        return;
    }
    if (!d->rec_name) {
        static unsigned counter;
        d->rec_name = g_strdup_printf("%d-%" G_GINT64_FORMAT "-%u.md", (int)getpid(), g_get_real_time(), ++counter);
    }
    char *uri = d->path ? g_filename_to_uri(d->path, NULL, NULL) : NULL;
    char *text = buffer_text(d->ebuf);
    GString *o = g_string_new(REC_MAGIC);
    g_string_append_printf(o, "path=%s\ncrlf=%d\n\n", uri ? uri : "", d->crlf);
    g_string_append(o, text);
    char *f = g_build_filename(dir, d->rec_name, NULL);
    g_file_set_contents(f, o->str, (gssize)o->len, NULL); /* temp file + rename */
    g_free(f);
    g_string_free(o, TRUE);
    g_free(text);
    g_free(uri);
    g_free(dir);
}

static gboolean recovery_fire(gpointer data)
{
    doc *d = (doc *)data;
    d->rec_timer = 0;
    recovery_write(d);
    return G_SOURCE_REMOVE;
}

static void recovery_schedule(doc *d)
{
    if (d->rec_timer) g_source_remove(d->rec_timer);
    d->rec_timer = gtk_text_buffer_get_modified(d->ebuf) ? g_timeout_add(REC_DELAY_MS, recovery_fire, d) : 0;
}

/* A recovery file of a Domdly that is still running (a second instance
 * without D-Bus, for example) belongs to that one. */
static int recovery_owner_alive(const char *name)
{
    int pid = atoi(name);
    if (pid <= 0 || pid == (int)getpid()) return 0;
    char proc[64], *comm = NULL;
    g_snprintf(proc, sizeof proc, "/proc/%d/comm", pid);
    int alive = 0;
    if (g_file_get_contents(proc, &comm, NULL, NULL)) {
        alive = g_str_has_prefix(comm, "domdly");
        g_free(comm);
    }
    return alive;
}

static gint str_cmp(gconstpointer a, gconstpointer b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* Opens what a crash left behind as unsaved tabs; a document that the session
 * already opened gets the recovered text in its own tab. Returns how many. */
static int recovery_load(void)
{
    char *dir = recovery_dir();
    GDir *gd = g_dir_open(dir, 0, NULL);
    if (!gd) {
        g_free(dir);
        return 0;
    }
    GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
    const char *name;
    while ((name = g_dir_read_name(gd)) != NULL)
        if (g_str_has_suffix(name, ".md") && !recovery_owner_alive(name)) g_ptr_array_add(names, g_strdup(name));
    g_dir_close(gd);
    g_ptr_array_sort(names, str_cmp);
    int count = 0;
    for (guint i = 0; i < names->len; i++) {
        const char *nm = g_ptr_array_index(names, i);
        char *f = g_build_filename(dir, nm, NULL), *data = NULL;
        int ok = g_file_get_contents(f, &data, NULL, NULL) && g_str_has_prefix(data, REC_MAGIC);
        g_free(f);
        char *body = ok ? strstr(data, "\n\n") : NULL;
        if (!body || !g_utf8_validate(body + 2, -1, NULL)) {
            g_free(data);
            continue; /* not ours or damaged: left alone */
        }
        *body = 0;
        body += 2;
        char *path = NULL;
        int crlf = 0;
        char **lines = g_strsplit(data, "\n", -1);
        for (int k = 0; lines[k]; k++) {
            if (g_str_has_prefix(lines[k], "path=") && lines[k][5] && !path)
                path = g_filename_from_uri(lines[k] + 5, NULL, NULL);
            else if (g_str_has_prefix(lines[k], "crlf="))
                crlf = atoi(lines[k] + 5) != 0;
        }
        g_strfreev(lines);
        doc *d = NULL;
        int n = gtk_notebook_get_n_pages(GTK_NOTEBOOK(g_notebook));
        for (int k = 0; k < n && path; k++) {
            doc *o = nth_doc(k);
            if (o && o->path && strcmp(o->path, path) == 0) {
                d = o;
                gtk_notebook_set_current_page(GTK_NOTEBOOK(g_notebook), k);
            }
        }
        if (!d) {
            d = current_doc();
            if (!d || !doc_is_blank(d) || d->rec_name) d = new_tab();
            g_free(d->path);
            d->path = path ? g_canonicalize_filename(path, NULL) : NULL;
            disk_adopt(d); /* the recovered text is newer than the file as it is now */
            disk_watch(d);
        }
        g_free(path);
        d->crlf = crlf;
        set_doc_text(d, body);
        gtk_text_buffer_set_modified(d->ebuf, TRUE);
        recovery_write(d); /* adopt it under this run's name, then drop the old copy */
        if (d->rec_name && strcmp(d->rec_name, nm) != 0) recovery_unlink(nm);
        show_view(d, g_view);
        update_title(d);
        g_free(data);
        count++;
    }
    g_ptr_array_free(names, TRUE);
    g_free(dir);
    return count;
}

static void autosave_cancel(doc *d)
{
    if (d->save_timer) {
        g_source_remove(d->save_timer);
        d->save_timer = 0;
    }
}

/* Auto Save: a document that has a file is written without asking. */
static void autosave_now(doc *d)
{
    autosave_cancel(d);
    if (!d->path || !gtk_text_buffer_get_modified(d->ebuf)) return;
    if (disk_state(d) == DISK_CHANGED) { /* never over a change made elsewhere: ask instead */
        disk_check(d);
        return;
    }
    g_quiet_save = 1;
    if (write_markdown(d, d->path)) gtk_text_buffer_set_modified(d->ebuf, FALSE);
    g_quiet_save = 0;
}

static gboolean autosave_fire(gpointer data)
{
    doc *d = (doc *)data;
    d->save_timer = 0;
    autosave_now(d);
    return G_SOURCE_REMOVE;
}

static void autosave_schedule(doc *d)
{
    autosave_cancel(d);
    if (g_autosave && d->path && gtk_text_buffer_get_modified(d->ebuf))
        d->save_timer = g_timeout_add(AUTOSAVE_DELAY_MS, autosave_fire, d);
}

static void autosave_all(void)
{
    int n = gtk_notebook_get_n_pages(GTK_NOTEBOOK(g_notebook));
    for (int i = 0; i < n; i++) {
        doc *d = nth_doc(i);
        if (d) autosave_now(d);
    }
}

static void on_autosave_state(GSimpleAction *a, GVariant *v, gpointer data)
{
    (void)data;
    g_autosave = g_variant_get_boolean(v);
    g_simple_action_set_state(a, v);
    status_note(g_autosave ? "Auto Save is on: documents that have a file are saved as you type."
                           : "Auto Save is off.");
    settings_save();
}

/* 1 = fine to close (saved or discarded), 0 = cancelled. */
static int confirm_close(doc *d)
{
    if (!gtk_text_buffer_get_modified(d->ebuf)) return 1;
    GtkWidget *m = gtk_message_dialog_new(GTK_WINDOW(g_win), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE,
                                          "Save changes to %s?", doc_name(d));
    gtk_dialog_add_buttons(GTK_DIALOG(m), "Do_n't Save", GTK_RESPONSE_NO, "_Cancel", GTK_RESPONSE_CANCEL, "_Save",
                           GTK_RESPONSE_YES, NULL);
    g_in_prompt = 1;
    int r = gtk_dialog_run(GTK_DIALOG(m));
    g_in_prompt = 0;
    gtk_widget_destroy(m);
    if (r == GTK_RESPONSE_YES) return save_doc(d, 0);
    return r == GTK_RESPONSE_NO;
}

static void close_tab(doc *d)
{
    int page = gtk_notebook_page_num(GTK_NOTEBOOK(g_notebook), d->page);
    if (page < 0) return;
    wys_flush(d);
    gtk_notebook_set_current_page(GTK_NOTEBOOK(g_notebook), page);
    /* Closing the one empty tab that is left closes the window, like a
       browser: Ctrl+W pressed once more after the last document is gone. */
    if (gtk_notebook_get_n_pages(GTK_NOTEBOOK(g_notebook)) == 1 && !d->path &&
        gtk_text_buffer_get_char_count(d->ebuf) == 0 && !gtk_text_buffer_get_modified(d->ebuf)) {
        gtk_window_close(GTK_WINDOW(g_win));
        return;
    }
    if (!confirm_close(d)) return;
    recovery_remove(d); /* saved or discarded */
    autosave_cancel(d);
    if (d->path || gtk_text_buffer_get_char_count(d->ebuf) > 0) { /* remember it for Ctrl+Shift+T */
        closed_tab *c = g_new0(closed_tab, 1);
        if (d->path) c->path = g_strdup(d->path);
        else c->text = buffer_text(d->ebuf);
        g_queue_push_tail(&g_closed, c);
        if (g_queue_get_length(&g_closed) > CLOSED_MAX) {
            closed_tab *old = g_queue_pop_head(&g_closed);
            g_free(old->path);
            g_free(old->text);
            g_free(old);
        }
    }
    if (gtk_notebook_get_n_pages(GTK_NOTEBOOK(g_notebook)) == 1) { /* keep one empty tab */
        disk_unwatch(d);
        d->disk_known = d->disk_missing = d->disk_conflict = d->disk_gone_mod = 0;
        g_free(d->path);
        d->path = NULL;
        d->crlf = 0;
        set_doc_text(d, "");
        update_title(d);
        show_view(d, g_view);
        return;
    }
    gtk_notebook_remove_page(GTK_NOTEBOOK(g_notebook), page);
    recovery_remove(d);
    autosave_cancel(d);
    disk_unwatch(d);
    hl_cancel(d);
    wys_cancel(d);
    g_free(d->disk_hash);
    g_free(d->rec_name);
    g_ptr_array_free(d->marks, TRUE);
    g_ptr_array_free(d->note_marks, TRUE);
    g_array_free(d->mark_lines, TRUE);
    g_array_free(d->blks, TRUE);
    g_ptr_array_free(d->undo, TRUE);
    g_ptr_array_free(d->redo, TRUE);
    g_free(d->path);
    g_free(d);
    settings_save();
}

/* Pictures dropped on the document are linked from it as Markdown images,
 * ![name](path), instead of being opened. */
static int is_image_name(const char *name)
{
    static const char *const ext[] = {".png", ".jpg", ".jpeg", ".gif", ".bmp", ".webp", ".svg"};
    char *low = g_ascii_strdown(name, -1);
    int hit = 0;
    for (size_t i = 0; i < G_N_ELEMENTS(ext); i++)
        if (g_str_has_suffix(low, ext[i])) hit = 1;
    g_free(low);
    return hit;
}

/* file relative to folder dir ("img/a.png", "../pics/a.png"); the full path
   when the two share nothing but the root. */
static char *relative_path(const char *dir, const char *file)
{
    size_t i = 0, last = 0;
    while (dir[i] && file[i] && dir[i] == file[i]) {
        if (dir[i] == '/') last = i + 1;
        i++;
    }
    if (!dir[i] && file[i] == '/') last = i + 1;
    if (last <= 1) return g_strdup(file);
    GString *out = g_string_new("");
    const char *r = last > strlen(dir) ? "" : dir + last;
    if (*r) {
        g_string_append(out, "../");
        for (const char *q = r; *q; q++)
            if (*q == '/' && q[1]) g_string_append(out, "../");
    }
    g_string_append(out, file + last);
    return g_string_free(out, FALSE);
}

/* "![name](path)": relative to the document once it is saved, with spaces
   and brackets percent-encoded so that it stays a valid Markdown link. */
static void append_image_md(GString *o, const doc *d, const char *file)
{
    char *dir = d && d->path ? g_path_get_dirname(d->path) : NULL;
    char *rel = dir ? relative_path(dir, file) : g_strdup(file);
    char *name = g_path_get_basename(file);
    char *dot = strrchr(name, '.');
    if (dot && dot != name) *dot = 0;
    g_string_append(o, "![");
    for (const char *c = name; *c; c++) {
        if (*c == '[' || *c == ']' || *c == '\\') g_string_append_c(o, '\\');
        g_string_append_c(o, *c);
    }
    g_string_append(o, "](");
    for (const unsigned char *c = (const unsigned char *)rel; *c; c++) {
        if (*c == ' ' || *c == '(' || *c == ')' || *c == '<' || *c == '>' || *c == '%') g_string_append_printf(o, "%%%02X", *c);
        else g_string_append_c(o, (char)*c);
    }
    g_string_append_c(o, ')');
    g_free(name);
    g_free(rel);
    g_free(dir);
}

/* Inserts the links where they were dropped: at that spot of the source in
   the Edit view, or as a paragraph after the block under the pointer in the
   Read view. x < 0: where the caret is instead (a paste). */
static void insert_images(doc *d, GtkWidget *w, int x, int y, const char *md)
{
    GtkTextBuffer *b = d->ebuf;
    GtkTextIter at;
    if (w != d->edit) wys_flush(d); /* typing not written back yet goes first */
    gtk_text_buffer_begin_user_action(b);
    if (w == d->edit) {
        if (x < 0) {
            gtk_text_buffer_delete_selection(b, TRUE, TRUE);
            gtk_text_buffer_get_iter_at_mark(b, &at, gtk_text_buffer_get_insert(b));
        } else {
            int bx, by;
            gtk_text_view_window_to_buffer_coords(GTK_TEXT_VIEW(d->edit), GTK_TEXT_WINDOW_WIDGET, x, y, &bx, &by);
            gtk_text_view_get_iter_at_location(GTK_TEXT_VIEW(d->edit), &at, bx, by);
        }
        gtk_text_buffer_insert(b, &at, md, -1);
        gtk_text_buffer_place_cursor(b, &at);
        if (x < 0) gtk_text_view_scroll_mark_onscreen(GTK_TEXT_VIEW(d->edit), gtk_text_buffer_get_insert(b));
    } else {
        int next = -1; /* source line of the block after the one under the pointer */
        if (w == d->read && d->marks->len) {
            GtkTextIter it;
            if (x < 0) {
                gtk_text_buffer_get_iter_at_mark(d->rbuf, &it, gtk_text_buffer_get_insert(d->rbuf));
            } else {
                int bx, by;
                gtk_text_view_window_to_buffer_coords(GTK_TEXT_VIEW(d->read), GTK_TEXT_WINDOW_WIDGET, x, y, &bx, &by);
                gtk_text_view_get_iter_at_location(GTK_TEXT_VIEW(d->read), &it, bx, by);
            }
            int off = gtk_text_iter_get_offset(&it), k = -1;
            for (guint i = 0; i < d->marks->len; i++) {
                GtkTextIter m;
                gtk_text_buffer_get_iter_at_mark(d->rbuf, &m, g_ptr_array_index(d->marks, i));
                if (gtk_text_iter_get_offset(&m) <= off) k = (int)i;
            }
            if (k >= 0) { /* the nearest block below in the source (footnotes sit at the end of the view) */
                int cur = g_array_index(d->mark_lines, int, k);
                for (guint i = 0; i < d->mark_lines->len; i++) {
                    int ml = g_array_index(d->mark_lines, int, i);
                    if (ml > cur && (next < 0 || ml < next)) next = ml;
                }
            }
        } else if (w != d->read) {
            gtk_text_buffer_get_iter_at_mark(b, &at, gtk_text_buffer_get_insert(b));
            next = gtk_text_iter_get_line(&at) + 1; /* window edge: below the caret line */
        }
        GString *t = g_string_new("");
        if (next >= 0 && next < gtk_text_buffer_get_line_count(b)) {
            gtk_text_buffer_get_iter_at_line(b, &at, next);
            for (const char *q = md; *q; q++) {
                g_string_append_c(t, *q);
                if (*q == '\n') g_string_append_c(t, '\n');
            }
            g_string_append(t, "\n\n");
        } else {
            gtk_text_buffer_get_end_iter(b, &at);
            if (!gtk_text_iter_starts_line(&at)) g_string_append_c(t, '\n');
            if (gtk_text_buffer_get_char_count(b) > 0) g_string_append_c(t, '\n');
            for (const char *q = md; *q; q++) {
                g_string_append_c(t, *q);
                if (*q == '\n') g_string_append_c(t, '\n');
            }
            g_string_append_c(t, '\n');
        }
        gtk_text_buffer_insert(b, &at, t->str, -1);
        g_string_free(t, TRUE);
    }
    gtk_text_buffer_end_user_action(b);
    if (g_view == VIEW_READ) {
        render_read(d);
        d->read_stale = 0;
    }
}

static void on_drop(GtkWidget *w, GdkDragContext *ctx, gint x, gint y, GtkSelectionData *sel, guint info, guint t,
                    gpointer data)
{
    (void)info;
    (void)data;
    /* A text view asks for the dropped data a second time on its own; the
       same drop (same context) is handled once. */
    static GdkDragContext *last;
    static guint last_t;
    if (ctx == last && t == last_t) {
        g_signal_stop_emission_by_name(w, "drag-data-received");
        return;
    }
    last = ctx;
    last_t = t;
    doc *d = current_doc();
    GString *imgs = g_string_new("");
    char **uris = gtk_selection_data_get_uris(sel);
    for (int i = 0; uris && uris[i]; i++) {
        char *path = g_filename_from_uri(uris[i], NULL, NULL);
        if (path && d && is_image_name(path)) {
            if (imgs->len) g_string_append_c(imgs, '\n');
            append_image_md(imgs, d, path);
        } else if (path) {
            open_path(path);
        }
        g_free(path);
    }
    g_strfreev(uris);
    if (imgs->len && d) insert_images(d, w, x, y, imgs->str);
    g_string_free(imgs, TRUE);
    gtk_drag_finish(ctx, TRUE, FALSE, t);
    g_signal_stop_emission_by_name(w, "drag-data-received");
}

/* ---- pasting -------------------------------------------------------------------- */

static int doc_alive(const doc *d)
{
    int n = gtk_notebook_get_n_pages(GTK_NOTEBOOK(g_notebook));
    for (int i = 0; i < n; i++)
        if (nth_doc(i) == d) return 1;
    return 0;
}

static void wys_paste_md(doc *d, const char *md);
static void paste_plain_read_got(GtkClipboard *cb, const gchar *text, gpointer data);

static void paste_plain_got(GtkClipboard *cb, const gchar *text, gpointer data)
{
    (void)cb;
    doc *d = (doc *)data;
    if (!text || !doc_alive(d)) return;
    char *clean = g_strdup(text), *w = clean; /* the buffer keeps \n only */
    for (const char *r = text; *r; r++)
        if (*r != '\r') *w++ = *r;
    *w = 0;
    if (d->paste_read) { /* the Read view reads pasted text as Markdown, as on Windows */
        wys_paste_md(d, clean);
        g_free(clean);
        return;
    }
    GtkTextBuffer *b = d->ebuf;
    gtk_text_buffer_begin_user_action(b);
    gtk_text_buffer_delete_selection(b, TRUE, TRUE);
    gtk_text_buffer_insert_interactive_at_cursor(b, clean, -1, TRUE);
    gtk_text_buffer_end_user_action(b);
    gtk_text_view_scroll_mark_onscreen(GTK_TEXT_VIEW(d->edit), gtk_text_buffer_get_insert(b));
    g_free(clean);
}

/* Ctrl+Shift+V: the clipboard as plain text, never converted. (Phase B: the
 * ordinary Paste turns HTML on the clipboard into Markdown with
 * md_from_html() of core/html2md.h; this command stays as it is.) */
static void paste_plain(doc *d)
{
    if (!d) return;
    if (g_view == VIEW_READ) {
        gtk_clipboard_request_text(gtk_widget_get_clipboard(d->read, GDK_SELECTION_CLIPBOARD), paste_plain_read_got, d);
        return;
    }
    gtk_clipboard_request_text(gtk_widget_get_clipboard(d->edit, GDK_SELECTION_CLIPBOARD), paste_plain_got, d);
}

/* ---- tables in the Edit view ----------------------------------------------------
 * The table under the caret is found by parsing; its lines go through
 * md_table_edit() of the core and come back as one replacement (one undo
 * step). Tables inside quotes or lists are left alone (their lines carry a
 * prefix). */

typedef struct table_pos {
    int first, last; /* source lines */
    int cols;
} table_pos;

static int find_table_in(const md_node *parent, int line, table_pos *tp, int top)
{
    for (const md_node *n = parent->first; n; n = n->next) {
        if (n->type == MD_TABLE && n->line <= line && line <= n->end_line) {
            tp->first = n->line;
            tp->last = n->end_line;
            tp->cols = n->columns;
            return top ? 1 : -1;
        }
        if (n->type == MD_BLOCKQUOTE || n->type == MD_LIST || n->type == MD_ITEM) {
            int r = find_table_in(n, line, tp, 0);
            if (r) return r;
        }
    }
    return 0;
}

/* 1 = the caret line is in a top-level table, -1 = in a nested one, 0 = none. */
static int table_at_line(doc *d, int line, table_pos *tp)
{
    char *text = buffer_text(d->ebuf);
    md_node *tree = md_parse(text, strlen(text));
    g_free(text);
    int r = find_table_in(tree, line, tp, 1);
    md_free(tree);
    return r;
}

static void line_bounds(GtkTextBuffer *b, int first, int last, GtkTextIter *s, GtkTextIter *e)
{
    gtk_text_buffer_get_iter_at_line(b, s, first);
    gtk_text_buffer_get_iter_at_line(b, e, last);
    if (!gtk_text_iter_ends_line(e)) gtk_text_iter_forward_to_line_end(e);
}

/* Iterator at byte `off` of `text`, which starts at line `first`. */
static void iter_at_byte(GtkTextBuffer *b, int first, const char *text, size_t off, GtkTextIter *it)
{
    gtk_text_buffer_get_iter_at_line(b, it, first);
    gtk_text_iter_forward_chars(it, (gint)g_utf8_strlen(text, (gssize)off));
}

/* Selects the text of cell (row, col) of the table that starts at line first. */
static int table_select_cell(doc *d, int first, const char *table, int row, int col)
{
    size_t s, e;
    if (!md_table_cell_span(table, strlen(table), row, col, &s, &e)) return 0;
    GtkTextIter a, z;
    iter_at_byte(d->ebuf, first, table, s, &a);
    iter_at_byte(d->ebuf, first, table, e, &z);
    gtk_text_buffer_select_range(d->ebuf, &z, &a); /* caret at the end of the cell text */
    gtk_text_view_scroll_mark_onscreen(GTK_TEXT_VIEW(d->edit), gtk_text_buffer_get_insert(d->ebuf));
    return 1;
}

/* Text of the table and the cell that holds the caret. */
static char *table_current(doc *d, table_pos *tp, int *row, int *col)
{
    GtkTextIter cur, s, e;
    gtk_text_buffer_get_iter_at_mark(d->ebuf, &cur, gtk_text_buffer_get_insert(d->ebuf));
    if (table_at_line(d, gtk_text_iter_get_line(&cur), tp) != 1) return NULL;
    line_bounds(d->ebuf, tp->first, tp->last, &s, &e);
    char *table = gtk_text_buffer_get_text(d->ebuf, &s, &e, FALSE);
    if (gtk_text_iter_compare(&cur, &e) > 0) cur = e;
    char *before = gtk_text_buffer_get_text(d->ebuf, &s, &cur, FALSE);
    size_t off = strlen(before);
    g_free(before);
    if (!md_table_cell_at(table, strlen(table), off, row, col)) {
        g_free(table);
        return NULL;
    }
    return table;
}

/* Replaces the lines of the table with `repl` (one undo step); an empty
 * replacement removes the lines. */
static void table_replace(doc *d, const table_pos *tp, const char *repl)
{
    GtkTextBuffer *b = d->ebuf;
    GtkTextIter s, e;
    line_bounds(b, tp->first, tp->last, &s, &e);
    if (!*repl && !gtk_text_iter_is_end(&e)) gtk_text_iter_forward_char(&e); /* and its line break */
    gtk_text_buffer_begin_user_action(b);
    gtk_text_buffer_delete(b, &s, &e);
    gtk_text_buffer_insert(b, &s, repl, -1);
    gtk_text_buffer_end_user_action(b);
}

static int table_op(doc *d, md_table_op op)
{
    table_pos tp;
    int row, col, nr = 0, nc = 0;
    char *table = table_current(d, &tp, &row, &col);
    if (!table) return 0;
    char *out = md_table_edit(table, strlen(table), op, row, col, &nr, &nc);
    g_free(table);
    if (!out) return 0;
    table_replace(d, &tp, out);
    if (*out) table_select_cell(d, tp.first, out, nr, nc);
    g_free(out);
    return 1;
}

/* Tab / Shift+Tab in a table: the next or previous cell, its text selected.
 * Tab in the last cell adds a row. Returns 0 outside a table. */
static gboolean table_tab(doc *d, int back)
{
    table_pos tp;
    int row, col;
    char *table = table_current(d, &tp, &row, &col);
    if (!table) return FALSE;
    size_t s, e, n = strlen(table);
    int cols = tp.cols > 0 ? tp.cols : 1;
    if (back) {
        if (col > 0) table_select_cell(d, tp.first, table, row, col - 1);
        else if (row > 0) table_select_cell(d, tp.first, table, row - 1, cols - 1);
    } else if (col + 1 < cols && md_table_cell_span(table, n, row, col + 1, &s, &e)) {
        table_select_cell(d, tp.first, table, row, col + 1);
    } else if (md_table_cell_span(table, n, row + 1, 0, &s, &e)) {
        table_select_cell(d, tp.first, table, row + 1, 0);
    } else { /* the last cell: a new row */
        int nr = 0, nc = 0;
        char *out = md_table_edit(table, n, MD_TABLE_ROW_BELOW, row, col, &nr, &nc);
        if (out && *out) {
            table_replace(d, &tp, out);
            table_select_cell(d, tp.first, out, nr, 0);
        }
        g_free(out);
    }
    g_free(table);
    return TRUE;
}

/* A new table as a block of its own at the caret line: on an empty line it
 * takes that line, otherwise it goes below the line; blank lines keep it
 * apart from its neighbours. The first header cell is selected. Done inside
 * the caller's user action when there is one. */
static void table_insert(doc *d, int rows, int cols)
{
    char *table = md_table_new(rows, cols);
    if (!table) return;
    GtkTextBuffer *b = d->ebuf;
    GtkTextIter cur, ls, le;
    gtk_text_buffer_get_iter_at_mark(b, &cur, gtk_text_buffer_get_insert(b));
    int line = gtk_text_iter_get_line(&cur);
    line_bounds(b, line, line, &ls, &le);
    char *t = gtk_text_buffer_get_text(b, &ls, &le, FALSE);
    int blank = !*g_strstrip(t);
    g_free(t);
    int nlines = gtk_text_buffer_get_line_count(b);
    /* the lines around the new table */
    int above = blank ? line - 1 : line, below = blank ? line + 1 : line + 1;
    int need_above = 0, need_below = 0;
    if (above >= 0) {
        GtkTextIter a, z;
        line_bounds(b, above, above, &a, &z);
        char *x = gtk_text_buffer_get_text(b, &a, &z, FALSE);
        need_above = *g_strstrip(x) != 0;
        g_free(x);
    }
    if (below < nlines) {
        GtkTextIter a, z;
        line_bounds(b, below, below, &a, &z);
        char *x = gtk_text_buffer_get_text(b, &a, &z, FALSE);
        need_below = *g_strstrip(x) != 0;
        g_free(x);
    }
    gtk_text_buffer_begin_user_action(b);
    GtkTextIter at;
    if (blank) {
        gtk_text_buffer_delete(b, &ls, &le);
        at = ls;
    } else {
        at = le; /* end of the caret line */
        need_above = 1;
    }
    GString *ins = g_string_new("");
    if (!blank) g_string_append_c(ins, '\n');
    if (need_above) g_string_append_c(ins, '\n');
    int first = gtk_text_iter_get_line(&at) + (!blank ? 1 : 0) + (need_above ? 1 : 0);
    g_string_append(ins, table);
    if (need_below) g_string_append_c(ins, '\n'); /* the old line break follows: one blank line */
    gtk_text_buffer_insert(b, &at, ins->str, -1);
    g_string_free(ins, TRUE);
    table_select_cell(d, first, table, 0, 0);
    gtk_text_buffer_end_user_action(b);
    g_free(table);
}

/* ---- table size picker --------------------------------------------------------- */

#define PICK_N 8
#define PICK_CELL 20

static struct {
    GtkWidget *pop, *area, *label;
    doc *d;
    int rows, cols;               /* chosen size, 0 = none yet */
    GtkTextMark *del_s, *del_e;   /* "/table" typed in the slash menu, removed with the insert */
    int done;
} g_pick;

static void pick_label(void)
{
    char s[64];
    if (g_pick.rows && g_pick.cols) g_snprintf(s, sizeof s, "%d × %d", g_pick.cols, g_pick.rows);
    else g_strlcpy(s, "Insert Table", sizeof s);
    gtk_label_set_text(GTK_LABEL(g_pick.label), s);
    gtk_widget_queue_draw(g_pick.area);
}

static gboolean pick_draw(GtkWidget *w, cairo_t *cr, gpointer data)
{
    (void)data;
    GdkRGBA fg;
    GtkStyleContext *sc = gtk_widget_get_style_context(w);
    gtk_style_context_get_color(sc, gtk_style_context_get_state(sc), &fg);
    for (int r = 0; r < PICK_N; r++)
        for (int c = 0; c < PICK_N; c++) {
            double x = c * PICK_CELL + 1.5, y = r * PICK_CELL + 1.5, s = PICK_CELL - 4;
            int on = r < g_pick.rows && c < g_pick.cols;
            rounded(cr, x, y, s, s, 2.5);
            if (on) {
                cairo_set_source_rgba(cr, 0.184, 0.435, 0.922, 0.85); /* #2f6feb */
                cairo_fill_preserve(cr);
                cairo_set_source_rgba(cr, 0.184, 0.435, 0.922, 1);
            } else {
                cairo_set_source_rgba(cr, fg.red, fg.green, fg.blue, 0.35);
            }
            cairo_set_line_width(cr, 1);
            cairo_stroke(cr);
        }
    return FALSE;
}

static void pick_set(int rows, int cols)
{
    g_pick.rows = CLAMP(rows, 1, PICK_N);
    g_pick.cols = CLAMP(cols, 1, PICK_N);
    pick_label();
}

static void read_table_spot(doc *d);
static gboolean read_table_inserted(gpointer data);

static void pick_insert(void)
{
    doc *d = g_pick.d;
    if (!d || !doc_alive(d) || !g_pick.rows || !g_pick.cols) return;
    g_pick.done = 1;
    GtkTextBuffer *b = d->ebuf;
    gtk_text_buffer_begin_user_action(b); /* removing "/table" and the table: one undo step */
    if (g_pick.del_s) {
        GtkTextIter s, e;
        gtk_text_buffer_get_iter_at_mark(b, &s, g_pick.del_s);
        gtk_text_buffer_get_iter_at_mark(b, &e, g_pick.del_e);
        gtk_text_buffer_delete(b, &s, &e);
        gtk_text_buffer_place_cursor(b, &s);
    }
    table_insert(d, g_pick.rows, g_pick.cols);
    gtk_text_buffer_end_user_action(b);
    gtk_popover_popdown(GTK_POPOVER(g_pick.pop));
    if (g_view == VIEW_READ) g_idle_add(read_table_inserted, d); /* shown, the caret in its first cell */
}

static gboolean pick_motion(GtkWidget *w, GdkEventMotion *ev, gpointer data)
{
    (void)w;
    (void)data;
    pick_set((int)(ev->y / PICK_CELL) + 1, (int)(ev->x / PICK_CELL) + 1);
    return TRUE;
}

static gboolean pick_release(GtkWidget *w, GdkEventButton *ev, gpointer data)
{
    (void)w;
    (void)data;
    if (ev->button != 1) return FALSE;
    pick_set((int)(ev->y / PICK_CELL) + 1, (int)(ev->x / PICK_CELL) + 1);
    pick_insert();
    return TRUE;
}

static gboolean pick_key(GtkWidget *w, GdkEventKey *ev, gpointer data)
{
    (void)w;
    (void)data;
    int r = g_pick.rows ? g_pick.rows : 1, c = g_pick.cols ? g_pick.cols : 1;
    switch (ev->keyval) {
    case GDK_KEY_Up: case GDK_KEY_KP_Up: pick_set(r - 1, c); return TRUE;
    case GDK_KEY_Down: case GDK_KEY_KP_Down: pick_set(r + 1, c); return TRUE;
    case GDK_KEY_Left: case GDK_KEY_KP_Left: pick_set(r, c - 1); return TRUE;
    case GDK_KEY_Right: case GDK_KEY_KP_Right: pick_set(r, c + 1); return TRUE;
    case GDK_KEY_Return: case GDK_KEY_KP_Enter: case GDK_KEY_space:
        pick_set(r, c);
        pick_insert();
        return TRUE;
    case GDK_KEY_Escape: gtk_popover_popdown(GTK_POPOVER(g_pick.pop)); return TRUE;
    default: return FALSE;
    }
}

static gboolean destroy_later(gpointer w)
{
    gtk_widget_destroy(GTK_WIDGET(w));
    return G_SOURCE_REMOVE;
}

static void pick_closed(GtkPopover *p, gpointer data)
{
    (void)p;
    (void)data;
    doc *d = g_pick.d;
    if (d && doc_alive(d)) {
        if (g_pick.del_s && !g_pick.done) { /* cancelled from the slash menu: "/table" goes away too */
            GtkTextIter s, e;
            gtk_text_buffer_get_iter_at_mark(d->ebuf, &s, g_pick.del_s);
            gtk_text_buffer_get_iter_at_mark(d->ebuf, &e, g_pick.del_e);
            gtk_text_buffer_begin_user_action(d->ebuf);
            gtk_text_buffer_delete(d->ebuf, &s, &e);
            gtk_text_buffer_end_user_action(d->ebuf);
        }
        if (g_pick.del_s) gtk_text_buffer_delete_mark(d->ebuf, g_pick.del_s);
        if (g_pick.del_e) gtk_text_buffer_delete_mark(d->ebuf, g_pick.del_e);
        gtk_widget_grab_focus(g_view == VIEW_READ ? d->read : d->edit);
    }
    GtkWidget *pop = g_pick.pop;
    memset(&g_pick, 0, sizeof g_pick);
    /* "closed" can come from inside an event of the picker itself (a click
       or Enter), so the popover is destroyed once that event is over */
    if (pop) g_idle_add(destroy_later, pop);
}

/* Rectangle of the caret (or of iterator it) in the Edit view's widget coordinates. */
static void caret_rect(doc *d, GtkTextIter *it, GdkRectangle *r)
{
    GtkTextView *v = GTK_TEXT_VIEW(d->edit);
    gtk_text_view_get_iter_location(v, it, r);
    int wx, wy;
    gtk_text_view_buffer_to_window_coords(v, GTK_TEXT_WINDOW_WIDGET, r->x, r->y, &wx, &wy);
    r->x = wx;
    r->y = wy;
    if (r->width < 1) r->width = 1;
}

/* Opens the 8 x 8 size picker under `anchor` (the toolbar button), or at the
 * caret when anchor is NULL. del_s/del_e (may be NULL): text removed when
 * the table goes in. */
static void table_picker(doc *d, GtkWidget *anchor, GtkTextIter *del_s, GtkTextIter *del_e)
{
    if (!d || g_pick.pop) return; /* one picker at a time */
    if (g_view == VIEW_READ) read_table_spot(d); /* the table goes below the block of the caret */
    memset(&g_pick, 0, sizeof g_pick);
    g_pick.d = d;
    if (del_s && del_e) {
        g_pick.del_s = gtk_text_buffer_create_mark(d->ebuf, NULL, del_s, TRUE);
        g_pick.del_e = gtk_text_buffer_create_mark(d->ebuf, NULL, del_e, FALSE);
    }
    g_pick.pop = gtk_popover_new(anchor ? anchor : g_view == VIEW_READ ? d->read : d->edit);
    if (!anchor && g_view == VIEW_READ) {
        GdkRectangle r;
        GtkTextIter it;
        gtk_text_buffer_get_iter_at_mark(d->rbuf, &it, gtk_text_buffer_get_insert(d->rbuf));
        gtk_text_view_get_iter_location(GTK_TEXT_VIEW(d->read), &it, &r);
        int wx, wy;
        gtk_text_view_buffer_to_window_coords(GTK_TEXT_VIEW(d->read), GTK_TEXT_WINDOW_WIDGET, r.x, r.y, &wx, &wy);
        r.x = wx;
        r.y = wy;
        if (r.width < 1) r.width = 1;
        gtk_popover_set_pointing_to(GTK_POPOVER(g_pick.pop), &r);
    } else if (!anchor) {
        GtkTextIter it;
        GdkRectangle r;
        gtk_text_buffer_get_iter_at_mark(d->ebuf, &it, gtk_text_buffer_get_insert(d->ebuf));
        if (del_s) it = *del_s;
        caret_rect(d, &it, &r);
        gtk_popover_set_pointing_to(GTK_POPOVER(g_pick.pop), &r);
    }
    gtk_popover_set_position(GTK_POPOVER(g_pick.pop), GTK_POS_BOTTOM);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(box), 10);
    g_pick.area = gtk_drawing_area_new();
    gtk_widget_set_size_request(g_pick.area, PICK_N * PICK_CELL, PICK_N * PICK_CELL);
    gtk_widget_set_can_focus(g_pick.area, TRUE);
    gtk_widget_add_events(g_pick.area, GDK_POINTER_MOTION_MASK | GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
                                           GDK_KEY_PRESS_MASK);
    g_signal_connect(g_pick.area, "draw", G_CALLBACK(pick_draw), NULL);
    g_signal_connect(g_pick.area, "motion-notify-event", G_CALLBACK(pick_motion), NULL);
    g_signal_connect(g_pick.area, "button-release-event", G_CALLBACK(pick_release), NULL);
    g_signal_connect(g_pick.area, "key-press-event", G_CALLBACK(pick_key), NULL);
    g_pick.label = gtk_label_new("");
    gtk_box_pack_start(GTK_BOX(box), g_pick.area, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), g_pick.label, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(g_pick.pop), box);
    g_signal_connect(g_pick.pop, "closed", G_CALLBACK(pick_closed), NULL);
    pick_label();
    gtk_widget_show_all(box);
    gtk_popover_popup(GTK_POPOVER(g_pick.pop));
    gtk_widget_grab_focus(g_pick.area);
}

static void on_table_button(GtkButton *b, gpointer data)
{
    (void)data;
    doc *d = current_doc();
    if (d) table_picker(d, GTK_WIDGET(b), NULL, NULL);
}

/* ---- moving blocks (Alt+Up / Alt+Down) ------------------------------------------- */

static void move_block(doc *d, int dir)
{
    if (!d) return;
    GtkTextBuffer *b = d->ebuf;
    GtkTextIter s, e;
    gtk_text_buffer_get_selection_bounds(b, &s, &e);
    int line = gtk_text_iter_get_line(&s), col = gtk_text_iter_get_line_offset(&s);
    GtkTextIter ls, le;
    line_bounds(b, line, line, &ls, &le);
    char *line_text = gtk_text_buffer_get_text(b, &ls, &le, FALSE);
    char *old = buffer_text(b);
    size_t olen = strlen(old);
    int new_line = -1;
    char *nw = md_move_block(old, olen, line, dir, &new_line);
    if (!nw) {
        g_free(old);
        g_free(line_text);
        gtk_widget_error_bell(d->edit);
        return;
    }
    /* replace only what changed: the common start and end stay */
    size_t nlen = strlen(nw), pre = 0, suf = 0;
    while (pre < olen && pre < nlen && old[pre] == nw[pre]) pre++;
    while (pre && ((unsigned char)old[pre] & 0xC0) == 0x80) pre--;
    while (suf < olen - pre && suf < nlen - pre && old[olen - 1 - suf] == nw[nlen - 1 - suf]) suf++;
    while (suf && ((unsigned char)old[olen - suf] & 0xC0) == 0x80) suf--;
    GtkTextIter a, z;
    gtk_text_buffer_get_iter_at_offset(b, &a, (gint)g_utf8_strlen(old, (gssize)pre));
    gtk_text_buffer_get_iter_at_offset(b, &z, (gint)g_utf8_strlen(old, (gssize)(olen - suf)));
    gtk_text_buffer_begin_user_action(b);
    gtk_text_buffer_delete(b, &a, &z);
    gtk_text_buffer_insert(b, &a, nw + pre, (gint)(nlen - suf - pre));
    gtk_text_buffer_end_user_action(b);
    /* the caret goes back onto its own line inside the moved block */
    int target = new_line, n = gtk_text_buffer_get_line_count(b);
    for (int k = new_line; k >= 0 && k < n; k++) {
        GtkTextIter p, q;
        line_bounds(b, k, k, &p, &q);
        char *t = gtk_text_buffer_get_text(b, &p, &q, FALSE);
        int same = strcmp(t, line_text) == 0;
        g_free(t);
        if (same) {
            target = k;
            break;
        }
    }
    if (target >= 0 && target < n) {
        GtkTextIter it;
        gtk_text_buffer_get_iter_at_line(b, &it, target);
        GtkTextIter end = it;
        if (!gtk_text_iter_ends_line(&end)) gtk_text_iter_forward_to_line_end(&end);
        int len = gtk_text_iter_get_line_offset(&end);
        gtk_text_buffer_get_iter_at_line_offset(b, &it, target, MIN(col, len));
        gtk_text_buffer_place_cursor(b, &it);
        gtk_text_view_scroll_mark_onscreen(GTK_TEXT_VIEW(d->edit), gtk_text_buffer_get_insert(b));
    }
    g_free(nw);
    g_free(old);
    g_free(line_text);
}

/* ---- pasting HTML as Markdown ----------------------------------------------------- */

/* Clipboard HTML: UTF-8, or UTF-16 (with a BOM or with NUL bytes) as some
 * browsers send it. Returns UTF-8 or NULL. */
static char *html_to_utf8(const guchar *data, gint len)
{
    if (!data || len <= 0) return NULL;
    int utf16 = 0, be = 0;
    if (len >= 2 && data[0] == 0xFF && data[1] == 0xFE) utf16 = 1;
    else if (len >= 2 && data[0] == 0xFE && data[1] == 0xFF) utf16 = be = 1;
    else if (len >= 4 && len % 2 == 0 && (memchr(data, 0, (size_t)len) != NULL)) {
        utf16 = 1;
        be = data[0] == 0 && data[1] != 0;
    }
    if (!utf16) {
        char *s = g_strndup((const char *)data, (gsize)len);
        if (!g_utf8_validate(s, -1, NULL)) {
            char *c = g_convert(s, -1, "UTF-8", "WINDOWS-1252", NULL, NULL, NULL);
            g_free(s);
            s = c;
        }
        return s;
    }
    glong n = len / 2;
    gunichar2 *u = g_new(gunichar2, n + 1);
    for (glong i = 0; i < n; i++)
        u[i] = be ? (gunichar2)(data[2 * i] << 8 | data[2 * i + 1]) : (gunichar2)(data[2 * i + 1] << 8 | data[2 * i]);
    u[n] = 0;
    glong start = u[0] == 0xFEFF ? 1 : 0;
    char *s = g_utf16_to_utf8(u + start, n - start, NULL, NULL, NULL);
    g_free(u);
    return s;
}

static void paste_insert(doc *d, const char *text)
{
    GtkTextBuffer *b = d->ebuf;
    gtk_text_buffer_begin_user_action(b);
    gtk_text_buffer_delete_selection(b, TRUE, TRUE);
    gtk_text_buffer_insert_interactive_at_cursor(b, text, -1, TRUE);
    gtk_text_buffer_end_user_action(b);
    gtk_text_view_scroll_mark_onscreen(GTK_TEXT_VIEW(d->edit), gtk_text_buffer_get_insert(b));
}

static int line_is_blank(GtkTextBuffer *b, int line)
{
    if (line < 0 || line >= gtk_text_buffer_get_line_count(b)) return 1;
    GtkTextIter s, e;
    line_bounds(b, line, line, &s, &e);
    char *t = gtk_text_buffer_get_text(b, &s, &e, FALSE);
    int blank = !*g_strstrip(t);
    g_free(t);
    return blank;
}

/* Markdown made from pasted HTML. Blocks (more than one paragraph, or a
 * heading, list, table, quote, fence or rule) get blank lines around them
 * so they do not run into the text before or after the caret; a single
 * plain paragraph goes in where the caret is. One undo step. */
static void paste_insert_md(doc *d, const char *md, int block)
{
    if (!block) {
        paste_insert(d, md);
        return;
    }
    GtkTextBuffer *b = d->ebuf;
    gtk_text_buffer_begin_user_action(b);
    gtk_text_buffer_delete_selection(b, TRUE, TRUE);
    GtkTextIter cur, ls, le;
    gtk_text_buffer_get_iter_at_mark(b, &cur, gtk_text_buffer_get_insert(b));
    int line = gtk_text_iter_get_line(&cur);
    line_bounds(b, line, line, &ls, &le);
    char *before = gtk_text_buffer_get_text(b, &ls, &cur, FALSE), *after = gtk_text_buffer_get_text(b, &cur, &le, FALSE);
    const char *pre = "", *post = "";
    if (*g_strstrip(before)) pre = "\n\n";             /* mid-line: a new line and a blank one */
    else if (!line_is_blank(b, line - 1)) pre = "\n"; /* line start under a text line */
    if (*g_strstrip(after)) post = "\n\n";             /* the rest of the line goes below, apart */
    else if (!line_is_blank(b, line + 1)) post = "\n"; /* the old line break follows: one blank line */
    g_free(before);
    g_free(after);
    char *t = g_strconcat(pre, md, NULL);
    gtk_text_buffer_insert_interactive_at_cursor(b, t, -1, TRUE);
    g_free(t);
    if (*post) { /* after the caret, so the caret stays at the end of the pasted text */
        GtkTextIter at;
        gtk_text_buffer_get_iter_at_mark(b, &at, gtk_text_buffer_get_insert(b));
        int off = gtk_text_iter_get_offset(&at);
        gtk_text_buffer_insert(b, &at, post, -1);
        gtk_text_buffer_get_iter_at_offset(b, &at, off);
        gtk_text_buffer_place_cursor(b, &at);
    }
    gtk_text_buffer_end_user_action(b);
    gtk_text_view_scroll_mark_onscreen(GTK_TEXT_VIEW(d->edit), gtk_text_buffer_get_insert(b));
}

static void paste_html_got(GtkClipboard *cb, GtkSelectionData *sel, gpointer data)
{
    doc *d = (doc *)data;
    if (!doc_alive(d)) return;
    char *html = sel ? html_to_utf8(gtk_selection_data_get_data(sel), gtk_selection_data_get_length(sel)) : NULL;
    char *md = html ? md_from_html(html, strlen(html)) : NULL;
    g_free(html);
    if (md) { /* drop leading/trailing blank space, keep the inner text */
        char *p = md;
        while (*p == '\n') p++;
        if (*p) {
            char *clean = g_strdup(p), *w = clean;
            for (const char *r = clean; *r; r++)
                if (*r != '\r') *w++ = *r;
            *w = 0;
            while (w > clean && w[-1] == '\n') *--w = 0;
            md_node *tree = md_parse(clean, strlen(clean));
            int block = tree->first && (tree->first->next || tree->first->type != MD_PARAGRAPH);
            md_free(tree);
            if (d->paste_read) wys_paste_md(d, clean);
            else paste_insert_md(d, clean, block);
            g_free(clean);
            free(md);
            return;
        }
        free(md);
    }
    gtk_clipboard_request_text(cb, paste_plain_got, d); /* nothing usable in the HTML: the plain text */
}

/* ---- pasting pictures --------------------------------------------------------------
 * A screenshot on the clipboard (a picture and no text) is saved as a PNG
 * next to the document, named after the time (Pasted-20261206-143005.png,
 * then -2, -3... when that exists), and linked from the document at the
 * caret, the way a dropped picture is. A document that was never saved is
 * saved first (Save As), so the picture has a folder to go to; cancelling
 * that pastes nothing. Copied picture files are linked like dropped ones. */

static void paste_image_save(doc *d, const guchar *png, gsize png_len, GdkPixbuf *pb)
{
    if (!d->path) {
        save_doc(d, 1);
        if (!doc_alive(d) || !d->path) return;
    }
    char *dir = g_path_get_dirname(d->path);
    GDateTime *now = g_date_time_new_now_local();
    char *stamp = g_date_time_format(now, "%Y%m%d-%H%M%S");
    g_date_time_unref(now);
    char *file = NULL;
    for (int i = 1; i < 1000; i++) {
        char *name = i == 1 ? g_strdup_printf("Pasted-%s.png", stamp) : g_strdup_printf("Pasted-%s-%d.png", stamp, i);
        g_free(file);
        file = g_build_filename(dir, name, NULL);
        g_free(name);
        if (!g_file_test(file, G_FILE_TEST_EXISTS)) break;
    }
    GError *err = NULL;
    int ok = png ? g_file_set_contents(file, (const char *)png, (gssize)png_len, &err)
                 : gdk_pixbuf_save(pb, file, "png", &err, NULL);
    char *msg;
    if (ok) {
        GString *md = g_string_new("");
        append_image_md(md, d, file);
        insert_images(d, d->paste_read ? d->read : d->edit, -1, -1, md->str);
        g_string_free(md, TRUE);
        char *base = g_path_get_basename(file);
        msg = g_strdup_printf("Pasted picture saved as %s", base);
        g_free(base);
        tree_refresh();
    } else {
        msg = g_strdup_printf("Could not save the pasted picture: %s", err ? err->message : "");
        g_clear_error(&err);
    }
    status_note(msg);
    g_free(msg);
    g_free(file);
    g_free(stamp);
    g_free(dir);
}

static void paste_pixbuf_got(GtkClipboard *cb, GdkPixbuf *pb, gpointer data)
{
    (void)cb;
    doc *d = (doc *)data;
    if (!pb || !doc_alive(d)) return;
    g_object_ref(pb);
    paste_image_save(d, NULL, 0, pb);
    g_object_unref(pb);
}

/* image/png on the clipboard: the bytes are written as they are. */
static void paste_png_got(GtkClipboard *cb, GtkSelectionData *sel, gpointer data)
{
    doc *d = (doc *)data;
    if (!doc_alive(d)) return;
    gint len = sel ? gtk_selection_data_get_length(sel) : -1;
    const guchar *bytes = sel ? gtk_selection_data_get_data(sel) : NULL;
    if (!bytes || len < 8 || memcmp(bytes, "\x89PNG\r\n\x1a\n", 8) != 0) { /* not really PNG: decode it */
        gtk_clipboard_request_image(cb, paste_pixbuf_got, d);
        return;
    }
    guchar *copy = g_malloc((gsize)len);
    memcpy(copy, bytes, (size_t)len);
    paste_image_save(d, copy, (gsize)len, NULL);
    g_free(copy);
}

/* Copied files: pictures are linked like dropped ones; anything else is
 * pasted as text (the Read view takes only pictures). */
static void paste_uris_got(GtkClipboard *cb, gchar **uris, gpointer data)
{
    doc *d = (doc *)data;
    if (!doc_alive(d)) return;
    GString *md = g_string_new("");
    int all = uris && uris[0], count = 0;
    for (int i = 0; uris && uris[i]; i++) {
        char *path = g_filename_from_uri(uris[i], NULL, NULL);
        if (path && is_image_name(path) && g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
            if (md->len) g_string_append_c(md, '\n');
            append_image_md(md, d, path);
            count++;
        } else {
            all = 0;
        }
        g_free(path);
    }
    if (all && count) {
        insert_images(d, d->paste_read ? d->read : d->edit, -1, -1, md->str);
        char *msg = g_strdup_printf("Linked %d picture%s", count, count == 1 ? "" : "s");
        status_note(msg);
        g_free(msg);
    } else {
        gtk_clipboard_request_text(cb, paste_plain_got, d);
    }
    g_string_free(md, TRUE);
}

/* What the clipboard holds decides the kind of paste. */
static void paste_targets_got(GtkClipboard *cb, GdkAtom *atoms, gint n, gpointer data)
{
    doc *d = (doc *)data;
    if (!doc_alive(d)) return;
    GdkAtom html = gdk_atom_intern_static_string("text/html"), png = gdk_atom_intern_static_string("image/png");
    int has_html = 0, has_png = 0;
    for (gint i = 0; i < n; i++) {
        if (atoms[i] == html) has_html = 1;
        if (atoms[i] == png) has_png = 1;
    }
    int has_text = atoms && n > 0 && gtk_targets_include_text(atoms, n);
    int has_image = atoms && n > 0 && gtk_targets_include_image(atoms, n, FALSE);
    int has_uris = atoms && n > 0 && gtk_targets_include_uri(atoms, n);
    /* a copy from a Domdly text view is plain Markdown already */
    GObject *owner = gtk_clipboard_get_owner(cb);
    int ours = owner && GTK_IS_TEXT_BUFFER(owner);
    if (has_image && !has_text && !has_html) { /* a screenshot */
        if (has_png) gtk_clipboard_request_contents(cb, png, paste_png_got, d);
        else gtk_clipboard_request_image(cb, paste_pixbuf_got, d);
        return;
    }
    if (has_uris && !has_html && !ours) {
        gtk_clipboard_request_uris(cb, paste_uris_got, d);
        return;
    }
    if (has_html && !ours) gtk_clipboard_request_contents(cb, html, paste_html_got, d);
    else gtk_clipboard_request_text(cb, paste_plain_got, d);
}

/* Ctrl+V and Paste: HTML (from a browser or a word processor) becomes
 * Markdown, a picture is saved next to the document and linked, anything
 * else is pasted as text. In the Read view only pictures are pasted (as a
 * paragraph after the block that holds the caret). */
static void on_paste(GtkTextView *v, gpointer data)
{
    g_signal_stop_emission_by_name(v, "paste-clipboard");
    doc *d = (doc *)data;
    d->paste_read = GTK_WIDGET(v) == d->read;
    if (!d->paste_read && !gtk_text_view_get_editable(v)) return;
    gtk_clipboard_request_targets(gtk_widget_get_clipboard(GTK_WIDGET(v), GDK_SELECTION_CLIPBOARD), paste_targets_got, d);
}

/* Something Paste can use is on the clipboard: text, or a picture. */
static int clipboard_has_paste(GtkWidget *w, int pictures_only)
{
    GtkClipboard *cb = gtk_widget_get_clipboard(w, GDK_SELECTION_CLIPBOARD);
    if (!pictures_only && gtk_clipboard_wait_is_text_available(cb)) return 1;
    return gtk_clipboard_wait_is_image_available(cb) || gtk_clipboard_wait_is_uris_available(cb);
}

/* ---- context menus ------------------------------------------------------------- */

/* Read view: the block under the pointer opens in the Edit view, with the
 * caret at its first line. */
static void edit_here(doc *d)
{
    int line = -1;
    for (guint i = 0; i < d->marks->len; i++) {
        GtkTextIter m;
        gtk_text_buffer_get_iter_at_mark(d->rbuf, &m, g_ptr_array_index(d->marks, i));
        if (gtk_text_iter_get_offset(&m) <= d->read_click) line = g_array_index(d->mark_lines, int, i);
    }
    set_view(VIEW_EDIT);
    if (line < 0) return;
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_line(d->ebuf, &it, line);
    gtk_text_buffer_place_cursor(d->ebuf, &it);
    gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(d->edit), gtk_text_buffer_get_insert(d->ebuf), 0.1, FALSE, 0, 0);
}

static void cell_job_later(doc *d, GtkTextBuffer *cb, int op);

static void ctx_activate(GtkMenuItem *item, gpointer data)
{
    const char *cmd = (const char *)data;
    doc *d = g_object_get_data(G_OBJECT(item), "doc");
    GtkWidget *view = g_object_get_data(G_OBJECT(item), "view");
    if (!d || !doc_alive(d)) return;
    if (!strcmp(cmd, "cut")) g_signal_emit_by_name(view, "cut-clipboard");
    else if (!strcmp(cmd, "copy")) g_signal_emit_by_name(view, "copy-clipboard");
    else if (!strcmp(cmd, "paste")) g_signal_emit_by_name(view, "paste-clipboard");
    else if (!strcmp(cmd, "pasteplain")) paste_plain(d);
    else if (!strcmp(cmd, "selectall")) g_signal_emit_by_name(view, "select-all", TRUE);
    else if (!strcmp(cmd, "edithere")) edit_here(d);
    else if (!strcmp(cmd, "celltableop"))
        cell_job_later(d, gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)), GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "op")) - 1);
    else if (!strcmp(cmd, "tableop")) table_op(d, (md_table_op)(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "op")) - 1));
    else g_action_group_activate_action(G_ACTION_GROUP(g_app), cmd, NULL); /* same as the shortcut */
}

/* One menu entry; `keys` is only shown (the shortcut itself is handled by
 * the application or the text view), written the way the tooltips write it. */
static GtkWidget *ctx_item(GtkWidget *menu, const char *label, const char *keys, const char *cmd, int sensitive, doc *d,
                           GtkWidget *view)
{
    GtkWidget *it = gtk_menu_item_new();
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 24);
    GtkWidget *l = gtk_label_new_with_mnemonic(label);
    gtk_label_set_mnemonic_widget(GTK_LABEL(l), it);
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_box_pack_start(GTK_BOX(box), l, TRUE, TRUE, 0);
    if (keys) {
        GtkWidget *k = gtk_label_new(keys);
        gtk_style_context_add_class(gtk_widget_get_style_context(k), "dim-label");
        gtk_box_pack_end(GTK_BOX(box), k, FALSE, FALSE, 0);
    }
    gtk_container_add(GTK_CONTAINER(it), box);
    gtk_widget_show_all(box);
    gtk_widget_set_sensitive(it, sensitive);
    if (cmd) {
        g_object_set_data(G_OBJECT(it), "doc", d);
        g_object_set_data(G_OBJECT(it), "view", view);
        g_signal_connect(it, "activate", G_CALLBACK(ctx_activate), (gpointer)cmd);
    }
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), it);
    gtk_widget_show(it);
    return it;
}

static void ctx_sep(GtkWidget *menu)
{
    GtkWidget *s = gtk_separator_menu_item_new();
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), s);
    gtk_widget_show(s);
}

/* When the caret is in a table: a "Table" submenu with the row, column and
 * alignment commands (md_table_edit() of the core). */
static void ctx_table_menu(GtkWidget *menu, doc *d)
{
    static const struct {
        const char *label;
        md_table_op op;
    } ops[] = {
        {"Insert Row _Above", MD_TABLE_ROW_ABOVE}, {"Insert Row _Below", MD_TABLE_ROW_BELOW},
        {"Insert Column _Left", MD_TABLE_COL_LEFT}, {"Insert Column _Right", MD_TABLE_COL_RIGHT},
        {NULL, 0},
        {"_Delete Row", MD_TABLE_DEL_ROW}, {"Delete _Column", MD_TABLE_DEL_COL}, {"Delete _Table", MD_TABLE_DEL_TABLE},
        {NULL, 0},
        {"Align Column L_eft", MD_TABLE_ALIGN_LEFT}, {"Align Column Ce_nter", MD_TABLE_ALIGN_CENTER},
        {"Align Column Ri_ght", MD_TABLE_ALIGN_RIGHT},
    };
    GtkTextIter cur;
    gtk_text_buffer_get_iter_at_mark(d->ebuf, &cur, gtk_text_buffer_get_insert(d->ebuf));
    table_pos tp;
    int where = table_at_line(d, gtk_text_iter_get_line(&cur), &tp);
    if (!where) return;
    ctx_sep(menu);
    GtkWidget *ti = ctx_item(menu, "T_able", NULL, NULL, where == 1, d, d->edit);
    if (where != 1) { /* a table inside a quote or a list: its lines carry a prefix */
        gtk_widget_set_tooltip_text(ti, "Tables inside quotes and lists are edited in their Markdown");
        return;
    }
    GtkWidget *sub = gtk_menu_new();
    for (size_t i = 0; i < G_N_ELEMENTS(ops); i++) {
        if (!ops[i].label) {
            ctx_sep(sub);
            continue;
        }
        GtkWidget *it = ctx_item(sub, ops[i].label, NULL, "tableop", 1, d, d->edit);
        g_object_set_data(G_OBJECT(it), "op", GINT_TO_POINTER((int)ops[i].op + 1));
    }
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(ti), sub);
}

static void destroy_child(GtkWidget *w, gpointer data)
{
    (void)data;
    gtk_widget_destroy(w);
}

static void on_edit_popup(GtkTextView *v, GtkWidget *popup, gpointer data)
{
    doc *d = (doc *)data;
    if (!GTK_IS_MENU(popup)) return; /* touch selection popovers keep GTK's own items */
    gtk_container_foreach(GTK_CONTAINER(popup), destroy_child, NULL);
    GtkWidget *w = GTK_WIDGET(v);
    int sel = gtk_text_buffer_get_has_selection(d->ebuf);
    int clip = gtk_clipboard_wait_is_text_available(gtk_widget_get_clipboard(w, GDK_SELECTION_CLIPBOARD));
    int any = clip || clipboard_has_paste(w, 1); /* a screenshot pastes too */
    ctx_item(popup, "_Undo", "Ctrl+Z", "undo", d->undo->len > 0, d, w);
    ctx_item(popup, "_Redo", "Ctrl+Y", "redo", d->redo->len > 0, d, w);
    ctx_sep(popup);
    ctx_item(popup, "Cu_t", "Ctrl+X", "cut", sel, d, w);
    ctx_item(popup, "_Copy", "Ctrl+C", "copy", sel, d, w);
    ctx_item(popup, "_Paste", "Ctrl+V", "paste", any, d, w);
    ctx_item(popup, "Paste as Plain _Text", "Ctrl+Shift+V", "pasteplain", clip, d, w);
    ctx_item(popup, "Select _All", "Ctrl+A", "selectall", 1, d, w);
    ctx_sep(popup);
    ctx_item(popup, "_Bold", "Ctrl+B", "bold", 1, d, w);
    ctx_item(popup, "_Italic", "Ctrl+I", "italic", 1, d, w);
    ctx_item(popup, "_Strikethrough", "Ctrl+Shift+X", "strike", 1, d, w);
    ctx_item(popup, "Inline C_ode", "Ctrl+`", "code", 1, d, w);
    ctx_item(popup, "_Link", "Ctrl+K", "link", 1, d, w);
    ctx_sep(popup);
    GtkWidget *para = gtk_menu_new();
    ctx_item(para, "Heading _1", "Ctrl+1", "h1", 1, d, w);
    ctx_item(para, "Heading _2", "Ctrl+2", "h2", 1, d, w);
    ctx_item(para, "Heading _3", "Ctrl+3", "h3", 1, d, w);
    ctx_sep(para);
    ctx_item(para, "_Bulleted List", NULL, "bullet", 1, d, w);
    ctx_item(para, "_Numbered List", NULL, "numbered", 1, d, w);
    ctx_item(para, "_Task List", NULL, "task", 1, d, w);
    ctx_item(para, "_Quote", "Ctrl+Shift+Q", "quote", 1, d, w);
    ctx_item(para, "_Code Block", "Ctrl+Shift+`", "codeblock", 1, d, w);
    ctx_item(para, "_Insert Table...", NULL, "table", 1, d, w);
    ctx_sep(para);
    ctx_item(para, "Move Block _Up", "Alt+Up", "moveup", 1, d, w);
    ctx_item(para, "Move Block _Down", "Alt+Down", "movedown", 1, d, w);
    GtkWidget *pi = ctx_item(popup, "_Paragraph", NULL, NULL, 1, d, w);
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(pi), para);
    ctx_table_menu(popup, d);
}

static void on_read_popup(GtkTextView *v, GtkWidget *popup, gpointer data)
{
    doc *d = (doc *)data;
    if (!GTK_IS_MENU(popup)) return;
    gtk_container_foreach(GTK_CONTAINER(popup), destroy_child, NULL);
    GtkWidget *w = GTK_WIDGET(v);
    int sel = gtk_text_buffer_get_has_selection(d->rbuf);
    int clip = gtk_clipboard_wait_is_text_available(gtk_widget_get_clipboard(w, GDK_SELECTION_CLIPBOARD));
    ctx_item(popup, "_Undo", "Ctrl+Z", "undo", d->undo->len > 0 || d->wys_dirty >= 0, d, w);
    ctx_item(popup, "_Redo", "Ctrl+Y", "redo", d->redo->len > 0, d, w);
    ctx_sep(popup);
    ctx_item(popup, "Cu_t", "Ctrl+X", "cut", sel, d, w);
    ctx_item(popup, "_Copy", "Ctrl+C", "copy", sel, d, w);
    ctx_item(popup, "_Paste", "Ctrl+V", "paste", clip || clipboard_has_paste(w, 1), d, w);
    ctx_item(popup, "Paste as Plain _Text", "Ctrl+Shift+V", "pasteplain", clip, d, w);
    ctx_item(popup, "Select _All", "Ctrl+A", "selectall", 1, d, w);
    ctx_sep(popup);
    ctx_item(popup, "_Bold", "Ctrl+B", "bold", 1, d, w);
    ctx_item(popup, "_Italic", "Ctrl+I", "italic", 1, d, w);
    ctx_item(popup, "_Strikethrough", "Ctrl+Shift+X", "strike", 1, d, w);
    ctx_item(popup, "Inline C_ode", "Ctrl+`", "code", 1, d, w);
    ctx_item(popup, "_Link", "Ctrl+K", "link", 1, d, w);
    ctx_sep(popup);
    GtkWidget *para = gtk_menu_new();
    ctx_item(para, "Heading _1", "Ctrl+1", "h1", 1, d, w);
    ctx_item(para, "Heading _2", "Ctrl+2", "h2", 1, d, w);
    ctx_item(para, "Heading _3", "Ctrl+3", "h3", 1, d, w);
    ctx_sep(para);
    ctx_item(para, "_Bulleted List", NULL, "bullet", 1, d, w);
    ctx_item(para, "_Numbered List", NULL, "numbered", 1, d, w);
    ctx_item(para, "_Task List", NULL, "task", 1, d, w);
    ctx_item(para, "_Quote", "Ctrl+Shift+Q", "quote", 1, d, w);
    ctx_item(para, "_Code Block", "Ctrl+Shift+`", "codeblock", 1, d, w);
    ctx_item(para, "_Insert Table...", NULL, "table", 1, d, w);
    ctx_sep(para);
    ctx_item(para, "Move Block _Up", "Alt+Up", "moveup", 1, d, w);
    ctx_item(para, "Move Block _Down", "Alt+Down", "movedown", 1, d, w);
    GtkWidget *pi = ctx_item(popup, "_Paragraph", NULL, NULL, 1, d, w);
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(pi), para);
    ctx_sep(popup);
    ctx_item(popup, "_Edit This Here", NULL, "edithere", d->marks->len > 0, d, w);
}

/* A table cell: clipboard, character styles and the table commands. */
static void cell_popup(GtkTextView *v, GtkWidget *popup, gpointer data)
{
    doc *d = (doc *)data;
    if (!GTK_IS_MENU(popup)) return;
    gtk_container_foreach(GTK_CONTAINER(popup), destroy_child, NULL);
    GtkWidget *w = GTK_WIDGET(v);
    int ed = gtk_text_view_get_editable(v), sel = gtk_text_buffer_get_has_selection(gtk_text_view_get_buffer(v));
    ctx_item(popup, "_Undo", "Ctrl+Z", "undo", d->undo->len > 0 || d->cell_dirty, d, w);
    ctx_item(popup, "_Redo", "Ctrl+Y", "redo", d->redo->len > 0, d, w);
    ctx_sep(popup);
    ctx_item(popup, "Cu_t", "Ctrl+X", "cut", ed && sel, d, w);
    ctx_item(popup, "_Copy", "Ctrl+C", "copy", sel, d, w);
    ctx_item(popup, "_Paste", "Ctrl+V", "paste", ed, d, w);
    ctx_sep(popup);
    ctx_item(popup, "_Bold", "Ctrl+B", "bold", ed, d, w);
    ctx_item(popup, "_Italic", "Ctrl+I", "italic", ed, d, w);
    ctx_item(popup, "_Strikethrough", "Ctrl+Shift+X", "strike", ed, d, w);
    ctx_item(popup, "Inline C_ode", "Ctrl+`", "code", ed, d, w);
    static const struct {
        const char *label;
        md_table_op op;
    } ops[] = {
        {"Insert Row _Above", MD_TABLE_ROW_ABOVE}, {"Insert Row _Below", MD_TABLE_ROW_BELOW},
        {"Insert Column _Left", MD_TABLE_COL_LEFT}, {"Insert Column _Right", MD_TABLE_COL_RIGHT},
        {NULL, 0},
        {"_Delete Row", MD_TABLE_DEL_ROW}, {"Delete _Column", MD_TABLE_DEL_COL}, {"Delete _Table", MD_TABLE_DEL_TABLE},
        {NULL, 0},
        {"Align Column L_eft", MD_TABLE_ALIGN_LEFT}, {"Align Column Ce_nter", MD_TABLE_ALIGN_CENTER},
        {"Align Column Ri_ght", MD_TABLE_ALIGN_RIGHT},
    };
    ctx_sep(popup);
    GtkWidget *ti = ctx_item(popup, "T_able", NULL, NULL, ed, d, w);
    if (!ed) {
        gtk_widget_set_tooltip_text(ti, "Tables inside quotes and lists are edited in their Markdown");
        return;
    }
    GtkWidget *sub = gtk_menu_new();
    for (size_t i = 0; i < G_N_ELEMENTS(ops); i++) {
        if (!ops[i].label) {
            ctx_sep(sub);
            continue;
        }
        GtkWidget *it = ctx_item(sub, ops[i].label, NULL, "celltableop", 1, d, w);
        g_object_set_data(G_OBJECT(it), "op", GINT_TO_POINTER((int)ops[i].op + 1));
    }
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(ti), sub);
}

/* A right click outside the selection first moves the caret there (Edit
 * view), so the menu acts on the spot that was clicked; in the Read view it
 * remembers the spot for "Edit This Here". */
static gboolean on_view_press(GtkWidget *w, GdkEventButton *ev, gpointer data)
{
    doc *d = (doc *)data;
    if (ev->type != GDK_BUTTON_PRESS || !gdk_event_triggers_context_menu((GdkEvent *)ev)) return FALSE;
    GtkTextView *v = GTK_TEXT_VIEW(w);
    GtkTextWindowType wt = gtk_text_view_get_window_type(v, ev->window);
    if (wt != GTK_TEXT_WINDOW_TEXT) wt = GTK_TEXT_WINDOW_WIDGET;
    int bx, by;
    gtk_text_view_window_to_buffer_coords(v, wt, (int)ev->x, (int)ev->y, &bx, &by);
    GtkTextIter it, s, e;
    gtk_text_view_get_iter_at_location(v, &it, bx, by);
    if (w == d->edit) {
        if (!gtk_text_buffer_get_selection_bounds(d->ebuf, &s, &e) || !gtk_text_iter_in_range(&it, &s, &e))
            gtk_text_buffer_place_cursor(d->ebuf, &it);
    } else {
        d->read_click = gtk_text_iter_get_offset(&it);
        if (!gtk_text_buffer_get_selection_bounds(d->rbuf, &s, &e) || !gtk_text_iter_in_range(&it, &s, &e))
            gtk_text_buffer_place_cursor(d->rbuf, &it); /* Paste Picture goes after this block */
    }
    return FALSE; /* GTK goes on and opens the menu */
}

/* ---- slash menu --------------------------------------------------------------------
 * "/" typed on an empty line opens a small list of blocks to insert. The
 * text view keeps the focus: typing goes on into the document and filters
 * the list, Up/Down choose, Enter or Tab apply, Esc closes. */

typedef struct slash_cmd {
    const char *name, *hint, *action;
} slash_cmd;

static const slash_cmd g_slash_cmds[] = {
    {"Heading 1", "Ctrl+1", "h1"},
    {"Heading 2", "Ctrl+2", "h2"},
    {"Heading 3", "Ctrl+3", "h3"},
    {"Bulleted List", "- item", "bullet"},
    {"Numbered List", "1. item", "numbered"},
    {"Task List", "- [ ] item", "task"},
    {"Quote", "Ctrl+Shift+Q", "quote"},
    {"Code Block", "Ctrl+Shift+`", "codeblock"},
    {"Table", "Choose a size", "table"},
    {"Horizontal Rule", "---", "hr"},
    {"Image", "Choose a picture", "image"},
    {"Link", "Ctrl+K", "link"},
};
#define SLASH_N ((int)G_N_ELEMENTS(g_slash_cmds))

static struct {
    doc *d;               /* the tab whose menu is open, NULL = closed */
    GtkWidget *pop, *list, *none;
    GtkWidget *rows[SLASH_N];
    GtkTextMark *mark;    /* just before the "/" */
    int shown[SLASH_N];   /* rows that match the query */
    int sel;              /* chosen command, -1 = none */
    int read;             /* opened in the Read view: the query is read from the source line */
} g_slash;

static void slash_apply_read(doc *d, GtkTextIter *slash_at, const char *a);

static void slash_close(void)
{
    if (!g_slash.d) return;
    doc *d = g_slash.d;
    g_slash.d = NULL;
    g_slash.read = 0;
    if (g_slash.pop) gtk_widget_destroy(g_slash.pop);
    g_slash.pop = g_slash.list = g_slash.none = NULL;
    if (g_slash.mark) gtk_text_buffer_delete_mark(d->ebuf, g_slash.mark);
    g_slash.mark = NULL;
}

static void slash_select(int i)
{
    g_slash.sel = i;
    if (i >= 0) gtk_list_box_select_row(GTK_LIST_BOX(g_slash.list), GTK_LIST_BOX_ROW(g_slash.rows[i]));
    else gtk_list_box_unselect_all(GTK_LIST_BOX(g_slash.list));
}

/* Re-reads the query after the "/" and filters the list; closes the menu
 * when the "/" is gone, the caret left its line or a space was typed. */
static void slash_update(doc *d)
{
    if (!g_slash.d || g_slash.d != d) return;
    GtkTextBuffer *b = d->ebuf;
    GtkTextIter s, cur, after;
    gtk_text_buffer_get_iter_at_mark(b, &s, g_slash.mark);
    gtk_text_buffer_get_iter_at_mark(b, &cur, gtk_text_buffer_get_insert(b));
    if (g_slash.read) { /* the Read view: the query is the rest of the source line */
        cur = s;
        if (!gtk_text_iter_ends_line(&cur)) gtk_text_iter_forward_to_line_end(&cur);
    }
    after = s;
    if (gtk_text_iter_get_char(&s) != '/' || !gtk_text_iter_forward_char(&after) ||
        gtk_text_iter_get_line(&cur) != gtk_text_iter_get_line(&s) ||
        gtk_text_iter_compare(&cur, &after) < 0 || (!g_slash.read && gtk_text_buffer_get_has_selection(b))) {
        slash_close();
        return;
    }
    char *q = gtk_text_buffer_get_text(b, &after, &cur, FALSE);
    int space = 0;
    for (const char *p = q; *p; p++)
        if (g_ascii_isspace(*p)) space = 1;
    if (space) {
        g_free(q);
        slash_close();
        return;
    }
    char *fq = g_utf8_casefold(q, -1);
    int first = -1, keep = 0;
    for (int i = 0; i < SLASH_N; i++) {
        char *fn = g_utf8_casefold(g_slash_cmds[i].name, -1);
        g_slash.shown[i] = strstr(fn, fq) != NULL;
        g_free(fn);
        gtk_widget_set_visible(g_slash.rows[i], g_slash.shown[i]);
        if (g_slash.shown[i] && first < 0) first = i;
        if (g_slash.shown[i] && i == g_slash.sel) keep = 1;
    }
    gtk_widget_set_visible(g_slash.none, first < 0);
    slash_select(keep ? g_slash.sel : first);
    g_free(fq);
    g_free(q);
}

static void slash_insert_image(doc *d)
{
    GtkFileChooserNative *dlg = gtk_file_chooser_native_new("Insert Picture", GTK_WINDOW(g_win),
                                                            GTK_FILE_CHOOSER_ACTION_OPEN, "_Insert", "_Cancel");
    gtk_file_chooser_set_select_multiple(GTK_FILE_CHOOSER(dlg), TRUE);
    GtkFileFilter *f = gtk_file_filter_new();
    gtk_file_filter_set_name(f, "Pictures");
    static const char *const pats[] = {"*.png", "*.jpg", "*.jpeg", "*.gif", "*.bmp", "*.webp", "*.svg",
                                       "*.PNG", "*.JPG", "*.JPEG", "*.GIF"};
    for (size_t i = 0; i < G_N_ELEMENTS(pats); i++) gtk_file_filter_add_pattern(f, pats[i]);
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dlg), f);
    if (d->path) {
        char *dir = g_path_get_dirname(d->path);
        gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(dlg), dir);
        g_free(dir);
    }
    if (gtk_native_dialog_run(GTK_NATIVE_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT && doc_alive(d)) {
        GSList *files = gtk_file_chooser_get_filenames(GTK_FILE_CHOOSER(dlg));
        GString *md = g_string_new("");
        for (GSList *l = files; l; l = l->next) {
            if (md->len) g_string_append_c(md, '\n');
            append_image_md(md, d, l->data);
        }
        g_slist_free_full(files, g_free);
        gtk_text_buffer_insert_at_cursor(d->ebuf, md->str, -1); /* inside the slash menu's user action */
        g_string_free(md, TRUE);
    }
    g_object_unref(dlg);
    if (doc_alive(d)) gtk_widget_grab_focus(d->edit);
}

/* Removes "/query" and runs the chosen command at that spot. */
static void slash_apply(int i)
{
    doc *d = g_slash.d;
    if (!d || i < 0 || i >= SLASH_N) return;
    GtkTextBuffer *b = d->ebuf;
    GtkTextIter s, cur;
    gtk_text_buffer_get_iter_at_mark(b, &s, g_slash.mark);
    gtk_text_buffer_get_iter_at_mark(b, &cur, gtk_text_buffer_get_insert(b));
    int read = g_slash.read;
    slash_close();
    const char *a = g_slash_cmds[i].action;
    if (read) {
        slash_apply_read(d, &s, a);
        return;
    }
    if (!strcmp(a, "table")) { /* the size picker removes "/table" when the table goes in */
        table_picker(d, NULL, &s, &cur);
        return;
    }
    gtk_text_buffer_begin_user_action(b); /* removing "/query" and the command: one undo step */
    gtk_text_buffer_delete(b, &s, &cur);
    if (!strcmp(a, "image")) slash_insert_image(d);
    else g_action_group_activate_action(G_ACTION_GROUP(g_app), a, NULL);
    gtk_text_buffer_end_user_action(b);
    gtk_widget_grab_focus(d->edit);
}

static void on_slash_row(GtkListBox *box, GtkListBoxRow *row, gpointer data)
{
    (void)box;
    (void)data;
    for (int i = 0; i < SLASH_N; i++)
        if (g_slash.rows[i] == GTK_WIDGET(row)) slash_apply(i);
}

static void slash_open(doc *d, GtkTextIter *slash_at)
{
    slash_close();
    GtkTextView *v = GTK_TEXT_VIEW(d->edit);
    g_slash.d = d;
    g_slash.sel = 0;
    g_slash.read = 0;
    g_slash.mark = gtk_text_buffer_create_mark(d->ebuf, NULL, slash_at, TRUE);
    g_slash.pop = gtk_popover_new(d->edit);
    gtk_popover_set_modal(GTK_POPOVER(g_slash.pop), FALSE); /* the text view keeps the keyboard */
    gtk_popover_set_position(GTK_POPOVER(g_slash.pop), GTK_POS_BOTTOM);
    gtk_style_context_add_class(gtk_widget_get_style_context(g_slash.pop), "domdly-slash");
    g_slash.list = gtk_list_box_new();
    gtk_widget_set_can_focus(g_slash.list, FALSE);
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(g_slash.list), GTK_SELECTION_SINGLE);
    g_signal_connect(g_slash.list, "row-activated", G_CALLBACK(on_slash_row), NULL);
    for (int i = 0; i < SLASH_N; i++) {
        GtkWidget *row = gtk_list_box_row_new(), *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 18);
        GtkWidget *name = gtk_label_new(g_slash_cmds[i].name), *hint = gtk_label_new(g_slash_cmds[i].hint);
        gtk_label_set_xalign(GTK_LABEL(name), 0);
        gtk_style_context_add_class(gtk_widget_get_style_context(hint), "dim-label");
        gtk_style_context_add_class(gtk_widget_get_style_context(hint), "domdly-hint");
        gtk_box_pack_start(GTK_BOX(box), name, TRUE, TRUE, 0);
        gtk_box_pack_end(GTK_BOX(box), hint, FALSE, FALSE, 0);
        gtk_container_add(GTK_CONTAINER(row), box);
        gtk_widget_set_can_focus(row, FALSE);
        gtk_container_add(GTK_CONTAINER(g_slash.list), row);
        g_slash.rows[i] = row;
        g_slash.shown[i] = 1;
    }
    g_slash.none = gtk_label_new("No matching block");
    gtk_style_context_add_class(gtk_widget_get_style_context(g_slash.none), "dim-label");
    gtk_widget_set_margin_top(g_slash.none, 6);
    gtk_widget_set_margin_bottom(g_slash.none, 6);
    GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_pack_start(GTK_BOX(outer), g_slash.list, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(outer), g_slash.none, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(g_slash.pop), outer);
    GdkRectangle r;
    gtk_text_view_get_iter_location(v, slash_at, &r);
    int wx, wy;
    gtk_text_view_buffer_to_window_coords(v, GTK_TEXT_WINDOW_WIDGET, r.x, r.y, &wx, &wy);
    r.x = wx;
    r.y = wy;
    if (r.width < 1) r.width = 1;
    gtk_popover_set_pointing_to(GTK_POPOVER(g_slash.pop), &r);
    gtk_widget_show_all(g_slash.pop);
    gtk_widget_hide(g_slash.none);
    slash_select(0);
}

/* Keys while the menu is open, and "/" that opens it. Returns TRUE when the
 * key was used. */
static gboolean slash_key(doc *d, GdkEventKey *ev)
{
    GdkModifierType mods = ev->state & gtk_accelerator_get_default_mod_mask();
    if (g_slash.d == d) {
        int n_shown = 0;
        for (int i = 0; i < SLASH_N; i++) n_shown += g_slash.shown[i];
        switch (ev->keyval) {
        case GDK_KEY_Escape: slash_close(); return TRUE;
        case GDK_KEY_Up:
        case GDK_KEY_KP_Up:
        case GDK_KEY_Down:
        case GDK_KEY_KP_Down: {
            if (!n_shown) return TRUE;
            int step = ev->keyval == GDK_KEY_Up || ev->keyval == GDK_KEY_KP_Up ? -1 : 1, i = g_slash.sel;
            do i = (i + step + SLASH_N) % SLASH_N;
            while (!g_slash.shown[i]);
            slash_select(i);
            return TRUE;
        }
        case GDK_KEY_Return:
        case GDK_KEY_KP_Enter:
        case GDK_KEY_Tab:
        case GDK_KEY_ISO_Left_Tab:
            if (n_shown && g_slash.sel >= 0) {
                slash_apply(g_slash.sel);
                return TRUE;
            }
            slash_close();
            return FALSE;
        default: return FALSE; /* typed into the document; slash_update filters */
        }
    }
    if ((ev->keyval != GDK_KEY_slash && ev->keyval != GDK_KEY_KP_Divide) || (mods & (GDK_CONTROL_MASK | GDK_MOD1_MASK)))
        return FALSE;
    GtkTextBuffer *b = d->ebuf;
    if (gtk_text_buffer_get_has_selection(b)) return FALSE;
    GtkTextIter cur, ls, le;
    gtk_text_buffer_get_iter_at_mark(b, &cur, gtk_text_buffer_get_insert(b));
    ls = le = cur;
    gtk_text_iter_set_line_offset(&ls, 0);
    if (!gtk_text_iter_ends_line(&le)) gtk_text_iter_forward_to_line_end(&le);
    char *line = gtk_text_buffer_get_text(b, &ls, &le, FALSE);
    int empty = !*g_strstrip(line); /* only white space around the caret */
    g_free(line);
    if (!empty) return FALSE;
    int at = gtk_text_iter_get_offset(&cur);
    gtk_text_buffer_begin_user_action(b);
    gtk_text_buffer_insert_interactive_at_cursor(b, "/", 1, TRUE);
    gtk_text_buffer_end_user_action(b);
    GtkTextIter s;
    gtk_text_buffer_get_iter_at_offset(b, &s, at);
    slash_open(d, &s);
    return TRUE;
}

static gboolean on_edit_focus_out(GtkWidget *w, GdkEventFocus *ev, gpointer data)
{
    (void)w;
    (void)ev;
    if (g_slash.d == (doc *)data) slash_close();
    return FALSE;
}

/* ---- editing in the Read view ----------------------------------------------------
 * The Read view is edited like a word processor, as on Windows. Every block
 * has an rblk (kind, source lines, line prefix) and two marks around its
 * editable text. Typing inside a block is done by the text view itself;
 * after a short pause, or when the caret leaves the block, the block is read
 * back run by run (its text tags), turned into Markdown with
 * md_write_inline() and only its source lines are replaced in the Edit view,
 * which stays the one copy of the document (undo, Auto Save, recovery and
 * syntax coloring see an ordinary change). Structural edits (Enter, joining
 * blocks, pasting, list and heading commands) are made in the source and the
 * view is rendered again with the caret put back at the same visible offset
 * of the same block. Blocks that cannot be written back faithfully
 * (pictures, HTML, front matter, footnotes) open as Markdown source. */

#define WYS_DELAY_MS 400
#define CARET_END (1 << 29)

static int mark_offset(GtkTextBuffer *b, GtkTextMark *m)
{
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_mark(b, &it, m);
    return gtk_text_iter_get_offset(&it);
}

static int caret_off(doc *d) { return mark_offset(d->rbuf, gtk_text_buffer_get_insert(d->rbuf)); }
static int blk_s(doc *d, int k) { return mark_offset(d->rbuf, blk(d, k)->s); }
static int blk_e(doc *d, int k) { return mark_offset(d->rbuf, blk(d, k)->e); }
static int blk_m(doc *d, int k) { return mark_offset(d->rbuf, g_ptr_array_index(d->marks, k)); }
static int nblk(doc *d) { return (int)d->blks->len; }

static int is_textual(doc *d, int k)
{
    if (k < 0 || k >= nblk(d)) return 0;
    rblk *b = blk(d, k);
    return b->editable && (b->kind == RB_PARA || b->kind == RB_HEADING || b->kind == RB_ITEM);
}

/* Typed into by the text view itself: text, code and Markdown source. */
static int is_native(doc *d, int k)
{
    if (k < 0 || k >= nblk(d)) return 0;
    rblk *b = blk(d, k);
    return b->editable && (is_textual(d, k) || b->kind == RB_CODE || b->kind == RB_RAW);
}

/* The editable block whose text holds offset off (its ends included), -1 = none. */
static int blk_at(doc *d, int off)
{
    int best = -1;
    for (int k = 0; k < nblk(d); k++) {
        if (!is_native(d, k)) continue;
        int s = blk_s(d, k);
        if (s > off) break; /* blocks are in view order */
        if (off >= s && off <= blk_e(d, k)) best = k;
    }
    return best;
}

/* The block whose mark is the last one at or before off, -1 = none. */
static int blk_by_mark(doc *d, int off)
{
    int best = -1;
    for (int k = 0; k < nblk(d); k++) {
        if (blk_m(d, k) > off) break;
        best = k;
    }
    return best;
}

static int raw_blk(doc *d)
{
    for (int k = 0; k < nblk(d); k++)
        if (blk(d, k)->kind == RB_RAW) return k;
    return -1;
}

/* ---- reading styled runs ---- */

typedef struct runs {
    md_run *v;
    size_t n, cap;
} runs;

static void runs_free(runs *r)
{
    for (size_t i = 0; i < r->n; i++) {
        g_free((char *)r->v[i].text);
        g_free((char *)r->v[i].url);
    }
    g_free(r->v);
    memset(r, 0, sizeof *r);
}

static void runs_push(runs *r, const char *t, size_t len, unsigned flags, const char *url)
{
    if (r->n == r->cap) {
        r->cap = r->cap ? r->cap * 2 : 32;
        r->v = g_renew(md_run, r->v, r->cap);
    }
    md_run *x = &r->v[r->n++];
    x->text = g_strndup(t ? t : "", len);
    x->len = len;
    x->flags = flags;
    x->url = url ? g_strdup(url) : NULL;
}

/* Plain text as runs: '\n' becomes a hard line break. */
static void runs_plain(runs *r, const char *t, unsigned flags, const char *url)
{
    const char *p = t;
    for (;;) {
        const char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        if (n) runs_push(r, p, n, flags, url);
        if (!nl) break;
        runs_push(r, NULL, 0, MD_RUN_BREAK, NULL);
        p = nl + 1;
    }
}

static unsigned tag_flags(GtkTextBuffer *b, GSList *tags, const char **url)
{
    GtkTextTagTable *tt = gtk_text_buffer_get_tag_table(b);
    GtkTextTag *bold = gtk_text_tag_table_lookup(tt, "bold"), *ital = gtk_text_tag_table_lookup(tt, "italic"),
               *strike = gtk_text_tag_table_lookup(tt, "strike"), *code = gtk_text_tag_table_lookup(tt, "code");
    unsigned f = 0;
    *url = NULL;
    for (GSList *p = tags; p; p = p->next) {
        GtkTextTag *t = p->data;
        if (t == bold) f |= MD_RUN_BOLD;
        else if (t == ital) f |= MD_RUN_ITALIC;
        else if (t == strike) f |= MD_RUN_STRIKE;
        else if (t == code) f |= MD_RUN_CODE;
        else if (g_object_get_data(G_OBJECT(t), "url")) {
            f |= MD_RUN_LINK;
            *url = g_object_get_data(G_OBJECT(t), "url");
        } else if (g_object_get_data(G_OBJECT(t), "fnurl")) { /* written back as [^label] */
            f |= MD_RUN_LINK;
            *url = g_object_get_data(G_OBJECT(t), "fnurl");
        }
    }
    return f;
}

/* Appends the runs of [a, z) of buffer b. */
static void collect_runs(GtkTextBuffer *b, const GtkTextIter *a, const GtkTextIter *z, runs *r)
{
    GtkTextIter it = *a;
    while (gtk_text_iter_compare(&it, z) < 0) {
        GtkTextIter nx = it;
        if (!gtk_text_iter_forward_to_tag_toggle(&nx, NULL) || gtk_text_iter_compare(&nx, z) > 0) nx = *z;
        if (gtk_text_iter_equal(&nx, &it)) break;
        GSList *tags = gtk_text_iter_get_tags(&it);
        const char *url;
        unsigned f = tag_flags(b, tags, &url);
        g_slist_free(tags);
        char *t = gtk_text_iter_get_text(&it, &nx);
        runs_plain(r, t, f, url);
        g_free(t);
        it = nx;
    }
}

static void range_iters(doc *d, int a, int z, GtkTextIter *ia, GtkTextIter *iz)
{
    gtk_text_buffer_get_iter_at_offset(d->rbuf, ia, a);
    gtk_text_buffer_get_iter_at_offset(d->rbuf, iz, z);
}

static void collect_range(doc *d, int a, int z, runs *r)
{
    GtkTextIter ia, iz;
    if (z <= a) return;
    range_iters(d, a, z, &ia, &iz);
    collect_runs(d->rbuf, &ia, &iz, r);
}

/* ---- writing Markdown ---- */

/* The first line's prefix: setext headings become ATX headings. */
static void blk_lead(const rblk *B, mdbuf *o)
{
    if (B->kind == RB_HEADING && B->setext) {
        mdbuf_puts(o, B->cpfx);
        for (int i = 0; i < B->level; i++) mdbuf_putc(o, '#');
        mdbuf_putc(o, ' ');
    } else {
        mdbuf_puts(o, B->pfx);
    }
}

static void put_rstrip(mdbuf *o, const char *s)
{
    size_t n = strlen(s);
    while (n && s[n - 1] == ' ') n--;
    mdbuf_put(o, s, n);
}

/* The prefix for a new list item after B ("[x]" becomes "[ ]", "1." becomes
 * "2.", as Enter does in the Edit view). */
static void next_item_prefix(const rblk *B, mdbuf *o)
{
    const char *p = B->pfx;
    size_t c = strlen(B->cpfx);
    if (c > strlen(p)) c = strlen(p);
    mdbuf_put(o, p, c);
    for (size_t i = c; p[i]; i++) {
        if (i == c + strspn(p + c, " ") && g_ascii_isdigit(p[i])) { /* the number of an ordered item */
            size_t j = i;
            while (g_ascii_isdigit(p[j]) && j - i < 9) j++;
            if (p[j] == '.' || p[j] == ')') {
                char num[16];
                g_snprintf(num, sizeof num, "%ld", atol(p + i) + 1);
                mdbuf_puts(o, num);
                i = j - 1;
                continue;
            }
        }
        if (p[i] == '[' && (p[i + 1] == 'x' || p[i + 1] == 'X') && p[i + 2] == ']') {
            mdbuf_puts(o, "[ ]");
            i += 2;
        } else {
            mdbuf_putc(o, p[i]);
        }
    }
}

/* Inline Markdown of the Read view range [a, z) of block B. */
static void blk_inline(doc *d, const rblk *B, int a, int z, int close, mdbuf *o)
{
    runs r = {0};
    collect_range(d, a, z, &r);
    md_write_inline(r.v, r.n, 0, B->cont, close, o);
    runs_free(&r);
}

/* Plain text written so that it stays plain (escaped). */
static void put_plain(mdbuf *o, const char *text, const char *cont)
{
    runs r = {0};
    runs_plain(&r, text, 0, NULL);
    md_write_inline(r.v, r.n, 0, cont, 1, o);
    runs_free(&r);
}

static int count_nl(const char *s)
{
    int n = 0;
    for (; s && *s; s++)
        if (*s == '\n') n++;
    return n;
}

static int nchars(const char *s) { return s ? (int)g_utf8_strlen(s, -1) : 0; }

/* The complete source lines of block k as the Read view shows it now. */
static char *serialize_block(doc *d, int k)
{
    const rblk *B = blk(d, k);
    int s = blk_s(d, k), e = blk_e(d, k);
    mdbuf o;
    mdbuf_init(&o);
    if (B->kind == RB_CODE || B->kind == RB_RAW) {
        GtkTextIter a, z;
        range_iters(d, s, e, &a, &z);
        char *t = gtk_text_iter_get_text(&a, &z);
        if (B->kind == RB_RAW) {
            mdbuf_puts(&o, t);
        } else {
            mdbuf_puts(&o, B->cont);
            for (const char *p = t; *p; p++) {
                mdbuf_putc(&o, *p);
                if (*p == '\n') mdbuf_puts(&o, B->cont);
            }
        }
        g_free(t);
    } else {
        blk_lead(B, &o);
        blk_inline(d, B, s, e, 1, &o);
    }
    char *out = g_strndup(o.data ? o.data : "", o.len);
    mdbuf_free(&o);
    return out;
}

/* ---- changing the source ---- */

static int src_lines(doc *d) { return gtk_text_buffer_get_line_count(d->ebuf); }

/* Replaces source lines l1..l2 (l2 < l1: inserts before line l1; l1 past
 * the end: appends) with '\n' separated text, as one undo step that changes
 * only the part that differs. Blocks after the change move along. */
static void splice_source(doc *d, int l1, int l2, const char *text)
{
    GtkTextBuffer *b = d->ebuf;
    int lines = src_lines(d), insert = l2 < l1;
    d->wys_writing++;
    gtk_text_buffer_begin_user_action(b);
    if (l1 >= lines) {
        GtkTextIter end;
        gtk_text_buffer_get_end_iter(b, &end);
        char *t = gtk_text_buffer_get_char_count(b) ? g_strconcat("\n", text, NULL) : g_strdup(text);
        gtk_text_buffer_insert(b, &end, t, -1);
        g_free(t);
        insert = 1;
        l1 = lines;
    } else if (insert) {
        GtkTextIter at;
        gtk_text_buffer_get_iter_at_line(b, &at, l1);
        char *t = g_strconcat(text, "\n", NULL);
        gtk_text_buffer_insert(b, &at, t, -1);
        g_free(t);
    } else {
        GtkTextIter s, e;
        line_bounds(b, l1, l2, &s, &e);
        char *old = gtk_text_buffer_get_text(b, &s, &e, FALSE);
        size_t ol = strlen(old), nl = strlen(text), p = 0, q = 0;
        while (p < ol && p < nl && old[p] == text[p]) p++;
        while (p && ((unsigned char)old[p] & 0xC0) == 0x80) p--;
        while (q < ol - p && q < nl - p && old[ol - 1 - q] == text[nl - 1 - q]) q++;
        while (q && ((unsigned char)old[ol - q] & 0xC0) == 0x80) q--;
        int so = gtk_text_iter_get_offset(&s);
        GtkTextIter a, z;
        gtk_text_buffer_get_iter_at_offset(b, &a, so + (int)g_utf8_strlen(old, (gssize)p));
        gtk_text_buffer_get_iter_at_offset(b, &z, so + (int)g_utf8_strlen(old, (gssize)(ol - q)));
        if (ol - q > p) gtk_text_buffer_delete(b, &a, &z);
        if (nl - q > p) gtk_text_buffer_insert(b, &a, text + p, (gint)(nl - q - p));
        g_free(old);
    }
    gtk_text_buffer_end_user_action(b);
    d->wys_writing--;
    int delta = count_nl(text) + 1 - (insert ? 0 : l2 - l1 + 1), after = insert ? l1 - 1 : l2;
    for (int k = 0; k < nblk(d); k++) {
        rblk *B = blk(d, k);
        if (B->line > after) {
            B->line += delta;
            B->end += delta;
            B->cline += delta;
            B->cend += delta;
            g_array_index(d->mark_lines, int, k) += delta;
        }
    }
    if (d->raw_line > after) d->raw_line += delta;
    if (d->raw_last > after) d->raw_last += delta;
    if (d->pend && d->pend_line > after) d->pend_line += delta;
}

/* Removes source lines l1..l2 completely, as one undo step. */
static void delete_source_lines(doc *d, int l1, int l2)
{
    GtkTextBuffer *b = d->ebuf;
    int lines = src_lines(d);
    GtkTextIter s, e;
    if (l2 + 1 < lines) {
        gtk_text_buffer_get_iter_at_line(b, &s, l1);
        gtk_text_buffer_get_iter_at_line(b, &e, l2 + 1);
    } else if (l1 > 0) {
        gtk_text_buffer_get_iter_at_line(b, &s, l1 - 1);
        if (!gtk_text_iter_ends_line(&s)) gtk_text_iter_forward_to_line_end(&s);
        gtk_text_buffer_get_end_iter(b, &e);
    } else {
        gtk_text_buffer_get_bounds(b, &s, &e);
    }
    d->wys_writing++;
    gtk_text_buffer_begin_user_action(b);
    gtk_text_buffer_delete(b, &s, &e);
    gtk_text_buffer_end_user_action(b);
    d->wys_writing--;
    int delta = -(l2 - l1 + 1);
    for (int k = 0; k < nblk(d); k++) {
        rblk *B = blk(d, k);
        if (B->line > l2) {
            B->line += delta;
            B->end += delta;
            B->cline += delta;
            B->cend += delta;
            g_array_index(d->mark_lines, int, k) += delta;
        }
    }
    if (d->raw_line > l2) d->raw_line += delta;
    if (d->raw_last > l2) d->raw_last += delta;
    if (d->pend && d->pend_line > l2) d->pend_line += delta;
    else if (d->pend && d->pend_line >= l1) d->pend_line = l1;
}

/* Writes the cell of a table whose text changed into the source. */
static void wys_flush_cell(doc *d)
{
    if (d->cell_timer) g_source_remove(d->cell_timer);
    d->cell_timer = 0;
    GtkTextBuffer *cb = d->cell_dirty;
    d->cell_dirty = NULL;
    if (!cb) return;
    int k = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(cb), "blk"));
    int row = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(cb), "row")), col = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(cb), "col"));
    if (k >= 0 && k < nblk(d) && blk(d, k)->kind == RB_TABLE && blk(d, k)->top) {
        const rblk *B = blk(d, k);
        GtkTextIter a, z;
        gtk_text_buffer_get_bounds(cb, &a, &z);
        runs r = {0};
        collect_runs(cb, &a, &z, &r);
        for (size_t i = 0; i < r.n; i++) /* a cell has one line */
            if (r.v[i].flags & MD_RUN_BREAK) {
                r.v[i].flags = 0;
                g_free((char *)r.v[i].text);
                r.v[i].text = g_strdup(" ");
                r.v[i].len = 1;
            }
        mdbuf o;
        mdbuf_init(&o);
        md_write_inline(r.v, r.n, 1, NULL, 1, &o);
        runs_free(&r);
        char *cell = g_strndup(o.data ? o.data : "", o.len);
        mdbuf_free(&o);
        GtkTextIter ts, te;
        line_bounds(d->ebuf, B->line, B->end, &ts, &te);
        char *table = gtk_text_buffer_get_text(d->ebuf, &ts, &te, FALSE);
        size_t cs, ce;
        if (md_table_cell_span(table, strlen(table), row, col, &cs, &ce) &&
            (ce - cs != strlen(cell) || memcmp(table + cs, cell, ce - cs) != 0)) {
            /* the new table text: before + cell + after, then one line replacement */
            GString *nt = g_string_new_len(table, (gssize)cs);
            g_string_append(nt, cell);
            g_string_append(nt, table + ce);
            splice_source(d, B->line, B->end, nt->str);
            g_string_free(nt, TRUE);
        }
        g_free(table);
        g_free(cell);
    }
    g_object_unref(cb);
}

/* Writes the changed block back into the source. */
static void wys_flush(doc *d)
{
    if (!d || !d->blks) return;
    if (d->wys_timer) g_source_remove(d->wys_timer);
    d->wys_timer = 0;
    wys_flush_cell(d);
    int k = d->wys_dirty;
    d->wys_dirty = -1;
    if (k < 0 || k >= nblk(d)) return;
    rblk *B = blk(d, k);
    char *t = serialize_block(d, k);
    int n = count_nl(t) + 1;
    if (B->kind == RB_CODE) {
        int closed = B->end > B->cend;
        splice_source(d, B->cline, B->cend, t);
        B->cend = B->cline + n - 1;
        B->end = B->cend + (closed ? 1 : 0);
    } else {
        splice_source(d, B->line, B->end, t);
        B->end = B->line + n - 1;
        if (B->kind == RB_RAW) {
            B->cend = B->end;
            d->raw_last = B->end;
        }
    }
    g_free(t);
}

static void wys_cancel(doc *d)
{
    if (d->wys_timer) g_source_remove(d->wys_timer);
    if (d->cell_timer) g_source_remove(d->cell_timer);
    if (d->raw_idle) g_source_remove(d->raw_idle);
    if (d->keep_idle) g_source_remove(d->keep_idle);
    if (d->flush_idle) g_source_remove(d->flush_idle);
    d->wys_timer = d->cell_timer = d->raw_idle = d->keep_idle = d->flush_idle = 0;
    if (d->cell_dirty) g_object_unref(d->cell_dirty);
    d->cell_dirty = NULL;
}

static gboolean wys_fire(gpointer data)
{
    doc *d = (doc *)data;
    d->wys_timer = 0;
    wys_flush(d);
    return G_SOURCE_REMOVE;
}

/* Block k changed in the Read view: written back after a pause. */
static void wys_touch(doc *d, int k)
{
    if (d->wys_dirty >= 0 && d->wys_dirty != k) wys_flush(d);
    d->wys_dirty = k;
    if (d->wys_timer) g_source_remove(d->wys_timer);
    d->wys_timer = g_timeout_add(WYS_DELAY_MS, wys_fire, d);
}

static void wys_flush_all(void)
{
    int n = gtk_notebook_get_n_pages(GTK_NOTEBOOK(g_notebook));
    for (int i = 0; i < n; i++) wys_flush(nth_doc(i));
}

/* ---- rendering again with the caret kept ---- */

static gboolean caret_keep_idle(gpointer data)
{
    doc *d = (doc *)data;
    d->keep_idle = 0;
    gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(d->read), gtk_text_buffer_get_insert(d->rbuf), 0, TRUE, 0, d->keep_y);
    return G_SOURCE_REMOVE;
}

/* Where the caret is on screen, as the yalign of scroll_to_mark. */
static double caret_yalign(doc *d)
{
    GdkRectangle vis, r;
    gtk_text_view_get_visible_rect(GTK_TEXT_VIEW(d->read), &vis);
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_mark(d->rbuf, &it, gtk_text_buffer_get_insert(d->rbuf));
    gtk_text_view_get_iter_location(GTK_TEXT_VIEW(d->read), &it, &r);
    if (vis.height < 10 || r.y < vis.y || r.y > vis.y + vis.height) return 0.3;
    double y = (double)(r.y - vis.y) / vis.height;
    return y < 0 ? 0 : y > 0.9 ? 0.9 : y;
}

/* The caret on visible offset off of the block that starts on source line `line`. */
static void place_caret_at(doc *d, int line, int off)
{
    int k = -1;
    for (int j = 0; j < nblk(d); j++)
        if (g_array_index(d->mark_lines, int, j) == line && (k < 0 || is_native(d, j))) {
            k = j;
            if (is_native(d, j)) break;
        }
    if (k < 0) k = mark_for_line(d, line);
    GtkTextIter it;
    if (k < 0) {
        gtk_text_buffer_get_start_iter(d->rbuf, &it);
    } else {
        int s = blk_s(d, k), e = blk_e(d, k);
        int pos = off >= CARET_END || s + off > e ? e : s + (off < 0 ? 0 : off);
        gtk_text_buffer_get_iter_at_offset(d->rbuf, &it, pos);
    }
    d->wys_busy++;
    gtk_text_buffer_place_cursor(d->rbuf, &it);
    d->wys_busy--;
}

static void keep_caret_on_screen(doc *d, double y)
{
    d->keep_y = y;
    if (!d->keep_idle) d->keep_idle = g_idle_add_full(G_PRIORITY_LOW, caret_keep_idle, d, NULL);
}

static void wys_render_at(doc *d, int line, int off)
{
    double y = caret_yalign(d);
    render_read(d);
    place_caret_at(d, line, off);
    keep_caret_on_screen(d, y);
    if (g_view == VIEW_READ && d == current_doc()) gtk_widget_grab_focus(d->read);
}

/* ---- the selection ---- */

/* Block of the selection start (or -1), the block of its end in *k2. A
 * selection that starts on a bullet or ends past the last block is narrowed
 * to the text. */
static int edit_target(doc *d, int *sa, int *sb, int *k2)
{
    GtkTextIter a, z;
    gtk_text_buffer_get_selection_bounds(d->rbuf, &a, &z);
    *sa = gtk_text_iter_get_offset(&a);
    *sb = gtk_text_iter_get_offset(&z);
    if (*sa != *sb) {
        int k = blk_by_mark(d, *sa);
        if (k >= 0 && is_native(d, k) && *sa < blk_s(d, k)) *sa = blk_s(d, k);
        int last = nblk(d) - 1;
        while (last >= 0 && blk(d, last)->note) last--;
        if (last >= 0 && is_native(d, last) && *sb > blk_e(d, last)) *sb = blk_e(d, last);
        int j = blk_by_mark(d, *sb); /* ending on a bullet: at the start of that item's text */
        if (j >= 0 && is_native(d, j) && *sb < blk_s(d, j)) *sb = blk_s(d, j);
        if (*sb < *sa) *sb = *sa;
    }
    *k2 = blk_at(d, *sb);
    return blk_at(d, *sa);
}

/* Is the whole document selected (Ctrl+A)? */
static int all_selected(doc *d)
{
    GtkTextIter a, z;
    if (!gtk_text_buffer_get_selection_bounds(d->rbuf, &a, &z)) return 0;
    if (!nblk(d)) return gtk_text_iter_is_start(&a) && gtk_text_iter_is_end(&z);
    return gtk_text_iter_get_offset(&a) <= blk_m(d, 0) && gtk_text_iter_get_offset(&z) >= blk_e(d, nblk(d) - 1) &&
           (nblk(d) > 1 || gtk_text_iter_get_offset(&a) <= blk_s(d, 0));
}

static int pend_off(doc *d) { return d->pend ? mark_offset(d->rbuf, d->pend) : -1; }

/* ---- structural edits ---- */

static int top_span(doc *d, int line, int last_line, int *first, int *last)
{
    char *text = buffer_text(d->ebuf);
    size_t len = strlen(text);
    md_node *tree = md_parse(text, len);
    int f = line, l = last_line < line ? line : last_line, e = 0;
    int ok = md_block_span(tree, text, len, &f, &l, &e);
    md_free(tree);
    g_free(text);
    *first = ok ? f : line;
    *last = ok ? l : (last_line < line ? line : last_line);
    return ok;
}

/* Replaces the whole document (Ctrl+A, then Delete, typing or Paste): an
 * empty page in which typing starts, or what was typed. One undo step. */
static void op_replace_all(doc *d, const char *text, int is_md)
{
    wys_flush(d);
    d->raw_line = d->raw_last = -1;
    mdbuf o;
    mdbuf_init(&o);
    if (is_md) mdbuf_puts(&o, text);
    else put_plain(&o, text, NULL);
    GtkTextIter end;
    gtk_text_buffer_get_end_iter(d->ebuf, &end);
    int final_nl = gtk_text_iter_backward_char(&end) && gtk_text_iter_get_char(&end) == '\n';
    if (final_nl && o.len && o.data[o.len - 1] != '\n') mdbuf_putc(&o, '\n'); /* the file still ends with a line break */
    char *md = g_strndup(o.data ? o.data : "", o.len);
    mdbuf_free(&o);
    splice_source(d, 0, src_lines(d) - 1, md);
    d->no_welcome = 1;
    int nl = count_nl(md);
    wys_render_at(d, is_md ? nl : 0, is_md ? CARET_END : nchars(text));
    if (is_md && nblk(d)) { /* pasted: the caret after the last block */
        int last = nblk(d) - 1;
        while (last > 0 && blk(d, last)->note) last--;
        GtkTextIter it;
        gtk_text_buffer_get_iter_at_offset(d->rbuf, &it, blk_e(d, last));
        gtk_text_buffer_place_cursor(d->rbuf, &it);
    }
    g_free(md);
}

/* A new block on source line `at` (blank lines keep it apart). */
static void new_block_at(doc *d, int at, const char *md, int caret)
{
    int lines = src_lines(d);
    if (at < 0) at = 0;
    if (at > lines) at = lines;
    if (gtk_text_buffer_get_char_count(d->ebuf) == 0) {
        op_replace_all(d, md, 1);
        return;
    }
    int blank_before = at == 0 || line_is_blank(d->ebuf, at - 1);
    int blank_after = at >= lines || line_is_blank(d->ebuf, at);
    GString *o = g_string_new("");
    if (!blank_before) g_string_append_c(o, '\n');
    g_string_append(o, md);
    if (!blank_after) g_string_append_c(o, '\n');
    int line = at + (blank_before ? 0 : 1);
    if (at >= lines && !blank_before) line = lines + 1;
    splice_source(d, at, at - 1, o->str);
    g_string_free(o, TRUE);
    d->raw_line = d->raw_last = -1;
    wys_render_at(d, line, caret);
}

/* Is source line l empty apart from the quote markers of prefix pfx? */
static int line_is_sep(doc *d, int l, const char *pfx)
{
    if (!strchr(pfx, '>')) return line_is_blank(d->ebuf, l);
    if (l < 0 || l >= src_lines(d)) return 1;
    GtkTextIter s, e;
    line_bounds(d->ebuf, l, l, &s, &e);
    char *t = gtk_text_buffer_get_text(d->ebuf, &s, &e, FALSE);
    int sep = t[strspn(t, " \t>")] == '\0';
    g_free(t);
    return sep;
}

/* Something typed into the new empty paragraph: it becomes a block on
 * source line pend_line, with blank lines keeping it apart. */
static void op_pending_type(doc *d, const char *text, int is_md)
{
    if (!d->pend) return;
    int at = d->pend_line, sep = d->pend_sep;
    char pfx[128];
    g_strlcpy(pfx, d->pend_pfx, sizeof pfx);
    char cont[128];
    size_t i;
    for (i = 0; pfx[i]; i++) cont[i] = pfx[i] == '>' ? '>' : ' ';
    cont[i] = 0;
    if (at < 0) at = 0;
    if (at > src_lines(d)) at = src_lines(d);
    if (gtk_text_buffer_get_char_count(d->ebuf) == 0) {
        op_replace_all(d, text, is_md);
        return;
    }
    mdbuf o;
    mdbuf_init(&o);
    if (sep) {
        put_rstrip(&o, pfx);
        mdbuf_putc(&o, '\n');
    }
    mdbuf_puts(&o, pfx);
    if (is_md) mdbuf_puts(&o, text);
    else put_plain(&o, text, cont);
    if (at < src_lines(d) && !line_is_sep(d, at, pfx)) { /* keep it apart from what follows */
        mdbuf_putc(&o, '\n');
        put_rstrip(&o, pfx);
    }
    char *t = g_strndup(o.data, o.len);
    mdbuf_free(&o);
    int line = at + (sep ? 1 : 0);
    if (at >= src_lines(d) && !sep) line = at + 1; /* appended behind the last line */
    splice_source(d, at, at - 1, t);
    g_free(t);
    d->raw_line = d->raw_last = -1;
    wys_render_at(d, line, is_md ? CARET_END : nchars(text));
}

static void drop_pend(doc *d)
{
    if (!d->pend) return;
    int p = pend_off(d);
    GtkTextIter a, z;
    range_iters(d, p, p + 1, &a, &z);
    d->wys_busy++;
    gtk_text_buffer_delete(d->rbuf, &a, &z);
    gtk_text_buffer_delete_mark(d->rbuf, d->pend);
    d->pend = NULL;
    d->wys_busy--;
}

/* An empty paragraph shown at view offset p (the start of a line) that
 * becomes a block on source line `line` once something is typed (see
 * op_pending_type). Block marks that stand at p move behind the new line.
 * The caret goes to view offset caret, counted after the insertion
 * (-1 = onto the new paragraph). */
static void pend_make(doc *d, int p, int line, const char *pfx, int sep, int back_k, int caret)
{
    drop_pend(d); /* one at a time (p was computed without it: callers drop first) */
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_offset(d->rbuf, &it, p);
    p = gtk_text_iter_get_offset(&it);
    d->wys_busy++;
    if (strchr(pfx, '>')) gtk_text_buffer_insert_with_tags_by_name(d->rbuf, &it, "\n", 1, "para", "quote", NULL);
    else gtk_text_buffer_insert_with_tags_by_name(d->rbuf, &it, "\n", 1, "para", NULL);
    /* marks with left gravity stayed in front of the new line */
    for (int j = 0; j < nblk(d); j++) {
        GtkTextMark *ms[2] = {g_ptr_array_index(d->marks, j), blk(d, j)->s};
        for (int i = 0; i < 2; i++) /* the end marks have right gravity: they moved */
            if (mark_offset(d->rbuf, ms[i]) == p) {
                GtkTextIter q;
                gtk_text_buffer_get_iter_at_offset(d->rbuf, &q, p + 1);
                gtk_text_buffer_move_mark(d->rbuf, ms[i], &q);
            }
    }
    gtk_text_buffer_get_iter_at_offset(d->rbuf, &it, p);
    d->pend = gtk_text_buffer_create_mark(d->rbuf, NULL, &it, TRUE);
    d->pend_k = back_k;
    d->pend_line = line;
    d->pend_sep = sep;
    g_strlcpy(d->pend_pfx, pfx, sizeof d->pend_pfx);
    gtk_text_buffer_get_iter_at_offset(d->rbuf, &it, caret < 0 ? p : caret);
    gtk_text_buffer_place_cursor(d->rbuf, &it);
    d->wys_busy--;
}

/* The view offset of the start of the line after block k's text. */
static int line_after_blk(doc *d, int k)
{
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_offset(d->rbuf, &it, blk_e(d, k));
    if (!gtk_text_iter_starts_line(&it) || (blk_e(d, k) == blk_m(d, k) && gtk_text_iter_get_char(&it) == '\n'))
        gtk_text_iter_forward_line(&it); /* (HTML shown as blocks ends at the start of the next line) */
    return gtk_text_iter_get_offset(&it);
}

/* The source line after the last top-level block that is not a footnote. */
static int body_end_line(doc *d)
{
    int line = -1;
    for (int k = 0; k < nblk(d); k++) {
        rblk *B = blk(d, k);
        if (B->note || !B->top) continue;
        int f, l;
        top_span(d, B->line, B->end, &f, &l);
        if (l > line) line = l;
    }
    return line + 1;
}

/* Enter at the end of block k (or Ctrl+Enter anywhere in it): an empty
 * paragraph below it. Text keeps its container (a quote, a list item);
 * behind a table, code block, picture or the like, and behind a footnote,
 * it is a top-level paragraph. */
static void make_pend(doc *d, int k)
{
    drop_pend(d);
    rblk B = *blk(d, k);
    int line, f, l;
    const char *pfx = B.cpfx;
    if (B.note) {
        line = body_end_line(d);
        pfx = "";
    } else if (B.kind == RB_META) {
        line = B.end + 1;
        pfx = "";
    } else if (is_textual(d, k)) {
        line = B.end + 1;
    } else {
        top_span(d, B.line, B.end, &f, &l);
        line = l + 1;
        pfx = "";
    }
    int at = k;
    if (B.note) /* shown where it goes: after the body, in front of the notes */
        while (at > 0 && blk(d, at)->note) at--;
    pend_make(d, line_after_blk(d, at), line, pfx, line > 0 && !line_is_sep(d, line - 1, pfx), at, -1);
}

/* Enter at the start of block k: an empty paragraph above it; the caret
 * stays with text, as in a word processor. */
static void make_pend_before(doc *d, int k)
{
    drop_pend(d);
    rblk B = *blk(d, k);
    int line = B.line, f, l;
    const char *pfx = B.cpfx;
    if (!is_textual(d, k)) {
        top_span(d, B.line, B.end, &f, &l);
        line = f;
        pfx = "";
    }
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_offset(d->rbuf, &it, blk_m(d, k));
    gtk_text_iter_set_line_offset(&it, 0);
    /* in front of a table, rule or picture the caret goes onto the new line
       (typing on a picture would open its source) */
    int p = gtk_text_iter_get_offset(&it), caret = is_textual(d, k) ? blk_s(d, k) + 1 : -1;
    int back = k - 1;
    if (back >= 0 && !is_native(d, back)) back = -1;
    pend_make(d, p, line, pfx, line > 0 && !line_is_sep(d, line - 1, pfx), back, caret);
}

/* Enter in the middle of a block: two blocks. */
static void op_split(doc *d, int k, int a, int c, int b)
{
    rblk B = *blk(d, k);
    /* spaces and a line break at the split stay with the first part: Markdown
       would drop them at the start of the second (Backspace joins back the same) */
    GtkTextIter ci;
    gtk_text_buffer_get_iter_at_offset(d->rbuf, &ci, c);
    while (c < b && (gtk_text_iter_get_char(&ci) == ' ' || gtk_text_iter_get_char(&ci) == '\n')) {
        c++;
        gtk_text_iter_forward_char(&ci);
    }
    if (c >= b && B.kind != RB_ITEM) { /* only spaces behind the caret: as at the end */
        make_pend(d, k);
        return;
    }
    mdbuf o;
    mdbuf_init(&o);
    blk_lead(&B, &o);
    blk_inline(d, &B, a, c, 1, &o);
    int next = B.line + count_nl(o.data) + 1;
    mdbuf_putc(&o, '\n');
    if (B.kind == RB_ITEM) {
        next_item_prefix(&B, &o);
    } else {
        put_rstrip(&o, B.cpfx);
        mdbuf_putc(&o, '\n');
        mdbuf_puts(&o, B.cpfx);
        next++;
    }
    blk_inline(d, &B, c, b, 1, &o);
    char *t = g_strndup(o.data, o.len);
    mdbuf_free(&o);
    splice_source(d, B.line, B.end, t);
    g_free(t);
    d->raw_line = d->raw_last = -1;
    wys_render_at(d, next, 0);
}

static int lines_blank_between(doc *d, int from, int to)
{
    for (int l = from; l < to; l++)
        if (!line_is_blank(d->ebuf, l)) return 0;
    return 1;
}

/* Joins block k into block j (j before k). */
static void op_merge(doc *d, int j, int k)
{
    if (!is_textual(d, j) || !is_textual(d, k) || !lines_blank_between(d, blk(d, j)->end + 1, blk(d, k)->line)) return;
    rblk J = *blk(d, j), K = *blk(d, k);
    int ja = blk_s(d, j), jb = blk_e(d, j), ka = blk_s(d, k), kb = blk_e(d, k);
    runs r = {0};
    collect_range(d, ja, jb, &r);
    collect_range(d, ka, kb, &r);
    mdbuf o;
    mdbuf_init(&o);
    blk_lead(&J, &o);
    md_write_inline(r.v, r.n, 0, J.cont, 1, &o);
    runs_free(&r);
    char *t = g_strndup(o.data, o.len);
    mdbuf_free(&o);
    splice_source(d, J.line, K.end, t);
    g_free(t);
    d->raw_line = d->raw_last = -1;
    wys_render_at(d, J.line, jb - ja);
}

/* Backspace at the start of a block: a heading becomes a paragraph, a list
 * item leaves its list, a paragraph joins the block before it. */
static void op_backspace_start(doc *d, int k)
{
    rblk B = *blk(d, k);
    if (B.kind == RB_HEADING || B.kind == RB_ITEM) {
        mdbuf o;
        mdbuf_init(&o);
        int line = B.line;
        if (B.kind == RB_ITEM && B.line > 0 && !line_is_blank(d->ebuf, B.line - 1)) { /* apart from the item before */
            put_rstrip(&o, B.cpfx);
            mdbuf_putc(&o, '\n');
            line++;
        }
        mdbuf_puts(&o, B.cpfx);
        blk_inline(d, &B, blk_s(d, k), blk_e(d, k), 1, &o);
        if (B.kind == RB_ITEM && B.end + 1 < src_lines(d) && !line_is_blank(d->ebuf, B.end + 1)) { /* and the one after */
            mdbuf_putc(&o, '\n');
            put_rstrip(&o, B.cpfx);
        }
        char *t = g_strndup(o.data, o.len);
        mdbuf_free(&o);
        splice_source(d, B.line, B.end, t);
        g_free(t);
        d->raw_line = d->raw_last = -1;
        wys_render_at(d, line, 0);
        return;
    }
    if (B.kind == RB_PARA && k > 0) op_merge(d, k - 1, k);
}

/* Replaces the selection, which may cover several blocks, with Markdown
 * (pasted) or with plain typed text. */
static int op_replace(doc *d, int ka, int sa, int kb, int sb, const char *text, int is_md)
{
    if (!is_textual(d, ka) || !is_textual(d, kb)) return 0;
    rblk A = *blk(d, ka), Bb = *blk(d, kb);
    runs left = {0}, right = {0};
    collect_range(d, blk_s(d, ka), sa, &left);
    collect_range(d, sb, blk_e(d, kb), &right);
    int caret = sa - blk_s(d, ka);
    mdbuf o;
    mdbuf_init(&o);
    blk_lead(&A, &o);
    if (is_md) {
        md_write_inline(left.v, left.n, 0, A.cont, 1, &o);
        mdbuf_puts(&o, text);
        md_write_inline(right.v, right.n, 0, A.cont, 1, &o);
        caret += nchars(text);
    } else {
        runs all = {0};
        for (size_t i = 0; i < left.n; i++) runs_push(&all, left.v[i].text, left.v[i].len, left.v[i].flags, left.v[i].url);
        unsigned style = left.n ? left.v[left.n - 1].flags & ~(unsigned)MD_RUN_BREAK : 0;
        if (*text) runs_plain(&all, text, style, left.n ? left.v[left.n - 1].url : NULL);
        caret += nchars(text);
        for (size_t i = 0; i < right.n; i++) runs_push(&all, right.v[i].text, right.v[i].len, right.v[i].flags, right.v[i].url);
        md_write_inline(all.v, all.n, 0, A.cont, 1, &o);
        runs_free(&all);
    }
    runs_free(&left);
    runs_free(&right);
    char *t = g_strndup(o.data ? o.data : "", o.len);
    mdbuf_free(&o);
    splice_source(d, A.line, Bb.end, t);
    g_free(t);
    d->raw_line = d->raw_last = -1;
    wys_render_at(d, A.line, caret);
    return 1;
}

static void raw_open_lines(doc *d, int first, int last, int note, int caret);

/* Blocks that cannot be written back faithfully open as Markdown source. */
static void raw_open(doc *d, int k, int caret)
{
    wys_flush(d);
    rblk B = *blk(d, k);
    int first = B.line, last = B.end;
    if (B.kind == RB_META && !B.note) first = 0; /* front matter */
    else top_span(d, B.line, B.end, &first, &last);
    raw_open_lines(d, first, last, B.note, caret);
}

static void raw_open_lines(doc *d, int first, int last, int note, int caret)
{
    d->raw_line = first;
    d->raw_last = last;
    d->raw_note = note;
    wys_render_at(d, first, caret);
}

/* The caret left the source region: it is formatted again. */
static void raw_close(doc *d)
{
    int pos = caret_off(d), kr = raw_blk(d);
    int k = blk_by_mark(d, pos), line = -1, off = 0;
    if (k == kr) k = -1;
    if (k >= 0) {
        off = pos - blk_s(d, k);
        if (off < 0) off = 0;
    }
    wys_flush(d);
    if (k >= 0) line = g_array_index(d->mark_lines, int, k);
    else if (kr >= 0) line = blk(d, kr)->line;
    d->raw_line = d->raw_last = -1;
    wys_render_at(d, line < 0 ? 0 : line, off);
}

static int openable(doc *d, int k)
{
    if (k < 0 || k >= nblk(d)) return 0;
    rblk *b = blk(d, k);
    return b->kind == RB_META || b->kind == RB_VERBATIM ||
           (!b->editable && (b->kind == RB_PARA || b->kind == RB_HEADING || b->kind == RB_ITEM));
}

/* Typing where no block takes it: in front of or behind a table, rule or
 * code block, at the end of the document, on the bullet of an item. */
static void wys_insert_outside(doc *d, int pos, const char *text, int is_md)
{
    if (!nblk(d)) {
        op_replace_all(d, text, is_md);
        return;
    }
    if (d->pend && pos == pend_off(d)) {
        op_pending_type(d, text, is_md);
        return;
    }
    if (!is_md && text[strspn(text, " \t")] == '\0') return; /* spaces alone make no block */
    int k = blk_by_mark(d, pos), at;
    const char *md = text;
    mdbuf o;
    mdbuf_init(&o);
    if (!is_md) {
        put_plain(&o, text, NULL);
        md = o.data ? o.data : "";
    }
    int caret = is_md ? CARET_END : nchars(text);
    if (k < 0) {
        int f, l;
        top_span(d, blk(d, 0)->line, blk(d, 0)->line, &f, &l);
        at = blk(d, 0)->kind == RB_META && !blk(d, 0)->note ? blk(d, 0)->end + 1 : f;
    } else {
        rblk B = *blk(d, k);
        int m = blk_m(d, k), s = blk_s(d, k), e = blk_e(d, k);
        if (is_native(d, k) && pos >= m && pos <= s) { /* on the bullet: into the text */
            mdbuf_free(&o);
            GtkTextIter it;
            gtk_text_buffer_get_iter_at_offset(d->rbuf, &it, s);
            gtk_text_buffer_place_cursor(d->rbuf, &it);
            if (is_md) op_replace(d, k, s, k, s, text, 1);
            else gtk_text_buffer_insert_interactive_at_cursor(d->rbuf, text, -1, TRUE);
            return;
        }
        int before = 0;
        if (pos <= e && (B.kind == RB_TABLE || B.kind == RB_HR || B.kind == RB_META) && !B.note) {
            before = pos == m && B.kind != RB_META;
        } else if (pos <= e && openable(d, k)) { /* typed on a picture or HTML: its source opens and takes it */
            mdbuf_free(&o);
            raw_open(d, k, 0);
            if (raw_blk(d) >= 0) gtk_text_buffer_insert_interactive_at_cursor(d->rbuf, text, -1, TRUE);
            return;
        }
        int f, l;
        if (B.note) {
            at = src_lines(d);
        } else {
            top_span(d, B.line, B.kind == RB_CODE || B.kind == RB_TABLE || B.kind == RB_RAW ? B.end : B.line, &f, &l);
            at = before ? f : l + 1;
            if (B.kind == RB_META && !B.note) at = B.end + 1;
        }
    }
    char *copy = g_strdup(md);
    mdbuf_free(&o);
    new_block_at(d, at, copy, caret);
    g_free(copy);
}

typedef struct outside_job {
    doc *d;
    int pos, is_md;
    char *text;
} outside_job;

static gboolean outside_idle(gpointer data)
{
    outside_job *j = data;
    if (doc_alive(j->d)) wys_insert_outside(j->d, j->pos, j->text, j->is_md);
    g_free(j->text);
    g_free(j);
    return G_SOURCE_REMOVE;
}

/* ---- the buffer's own changes ---- */

static int is_inline_tag(GtkTextBuffer *b, GtkTextTag *t)
{
    GtkTextTagTable *tt = gtk_text_buffer_get_tag_table(b);
    return t == gtk_text_tag_table_lookup(tt, "bold") || t == gtk_text_tag_table_lookup(tt, "italic") ||
           t == gtk_text_tag_table_lookup(tt, "strike") || t == gtk_text_tag_table_lookup(tt, "code");
}

static GtkTextTag *url_tag(GSList *tags)
{
    for (GSList *p = tags; p; p = p->next)
        if (g_object_get_data(G_OBJECT(p->data), "url")) return p->data;
    return NULL;
}

/* Typed text takes the paragraph look of its block and the character look
 * of the character before it (at the start of a block: the one after it),
 * as in a word processor; a link continues only inside the link. Ctrl+B and
 * the like without a selection flip a style for this typing. */
static void apply_insert_tags(doc *d, int k, int so, int eo)
{
    GtkTextBuffer *b = d->rbuf;
    int s = blk_s(d, k), e = blk_e(d, k);
    GtkTextIter a, z, at;
    range_iters(d, so, eo, &a, &z);
    gtk_text_buffer_get_iter_at_offset(b, &at, e);
    GSList *block_tags = gtk_text_iter_get_tags(&at); /* the block's line break */
    GSList *prev = NULL, *next = NULL;
    if (so > s) {
        GtkTextIter p;
        gtk_text_buffer_get_iter_at_offset(b, &p, so - 1);
        prev = gtk_text_iter_get_tags(&p);
    }
    if (eo < e) next = gtk_text_iter_get_tags(&z);
    GtkTextTagTable *tt = gtk_text_buffer_get_tag_table(b);
    unsigned style = 0;
    const char *names[4] = {"bold", "italic", "strike", "code"};
    unsigned bits[4] = {MD_RUN_BOLD, MD_RUN_ITALIC, MD_RUN_STRIKE, MD_RUN_CODE};
    GSList *src = prev ? prev : next;
    for (int i = 0; i < 4; i++)
        if (g_slist_find(src, gtk_text_tag_table_lookup(tt, names[i]))) style |= bits[i];
    if (d->ins_toggle && so == d->ins_at) style ^= d->ins_toggle;
    d->ins_toggle = 0;
    GtkTextTag *link = url_tag(prev);
    if (!link || link != url_tag(next)) link = NULL;
    gtk_text_buffer_remove_all_tags(b, &a, &z);
    GtkTextTag *fnref = gtk_text_tag_table_lookup(tt, "fnref"), *lk = gtk_text_tag_table_lookup(tt, "link");
    for (GSList *p = block_tags; p; p = p->next) {
        GtkTextTag *t = p->data;
        char *name = NULL;
        g_object_get(t, "name", &name, NULL);
        int keep = name && !is_inline_tag(b, t) && t != fnref && t != lk;
        g_free(name);
        if (keep) gtk_text_buffer_apply_tag(b, t, &a, &z);
    }
    for (int i = 0; i < 4; i++)
        if (style & bits[i]) gtk_text_buffer_apply_tag(b, gtk_text_tag_table_lookup(tt, names[i]), &a, &z);
    if (link) {
        gtk_text_buffer_apply_tag(b, lk, &a, &z);
        gtk_text_buffer_apply_tag(b, link, &a, &z);
    }
    g_slist_free(block_tags);
    g_slist_free(prev);
    g_slist_free(next);
}

static void on_read_insert(GtkTextBuffer *b, GtkTextIter *at, gchar *text, gint len, gpointer data)
{
    doc *d = (doc *)data;
    d->ins_k = -1;
    if (d->wys_busy) return;
    int pos = gtk_text_iter_get_offset(at), k = blk_at(d, pos);
    if (k >= 0) {
        d->ins_k = k;
        return;
    }
    /* not inside a block: made in the source once this signal is over */
    g_signal_stop_emission_by_name(b, "insert-text");
    outside_job *j = g_new0(outside_job, 1);
    j->d = d;
    j->pos = pos;
    j->text = g_strndup(text, (gsize)len);
    g_idle_add(outside_idle, j);
}

static void on_read_inserted(GtkTextBuffer *b, GtkTextIter *at, gchar *text, gint len, gpointer data)
{
    doc *d = (doc *)data;
    if (d->wys_busy || d->ins_k < 0) return;
    int k = d->ins_k;
    d->ins_k = -1;
    int eo = gtk_text_iter_get_offset(at), so = eo - (int)g_utf8_strlen(text, len);
    apply_insert_tags(d, k, so, eo);
    gtk_text_buffer_get_iter_at_offset(b, at, eo); /* tags were changed: the iterator again */
    wys_touch(d, k);
    if (g_slash.d == d) wys_flush(d); /* the slash menu filters by the source */
}

static void on_read_delete(GtkTextBuffer *b, GtkTextIter *s, GtkTextIter *e, gpointer data)
{
    doc *d = (doc *)data;
    d->ins_k = -1;
    if (d->wys_busy) return;
    int so = gtk_text_iter_get_offset(s), eo = gtk_text_iter_get_offset(e);
    if (so > eo) {
        int t = so;
        so = eo;
        eo = t;
    }
    int k = blk_at(d, so);
    if (k >= 0 && so >= blk_s(d, k) && eo <= blk_e(d, k)) {
        d->ins_k = k;
        return;
    }
    g_signal_stop_emission_by_name(b, "delete-range"); /* markers, bullets, tables and spacing stay */
}

static void on_read_deleted(GtkTextBuffer *b, GtkTextIter *s, GtkTextIter *e, gpointer data)
{
    (void)b;
    (void)s;
    (void)e;
    doc *d = (doc *)data;
    if (d->wys_busy || d->ins_k < 0) return;
    int k = d->ins_k;
    d->ins_k = -1;
    wys_touch(d, k);
    if (g_slash.d == d) wys_flush(d);
}

static void slash_close(void);

/* The caret below the last block (a click there, Ctrl+End) goes to the end
 * of its text, as on Windows, so Enter visibly makes a new line and typing
 * continues the block. Returns 1 when it moved. */
static int caret_below_end(doc *d)
{
    int pos = caret_off(d);
    if (pos > 0 && pos == gtk_text_buffer_get_char_count(d->rbuf)) {
        GtkTextIter it;
        gtk_text_buffer_get_iter_at_offset(d->rbuf, &it, pos - 1);
        int j = blk_by_mark(d, pos);
        if (gtk_text_iter_get_char(&it) == '\n' &&
            ((d->pend && pend_off(d) == pos - 1) || (is_textual(d, j) && blk_e(d, j) == pos - 1))) {
            d->wys_busy++;
            gtk_text_buffer_place_cursor(d->rbuf, &it);
            d->wys_busy--;
            return 1;
        }
    }
    return 0;
}

/* After a click or a caret move: a source region the caret left is
 * formatted again; a click on a picture, HTML, the properties or a footnote
 * opens it as source. */
static gboolean caret_check_idle(gpointer data)
{
    doc *d = (doc *)data;
    d->raw_idle = 0;
    if (!doc_alive(d) || d->btn1) return G_SOURCE_REMOVE;
    if (gtk_text_buffer_get_has_selection(d->rbuf)) {
        d->clicked = 0;
        return G_SOURCE_REMOVE;
    }
    int pos = caret_off(d), kr = raw_blk(d);
    if (caret_below_end(d)) pos--;
    if (kr >= 0 && (pos < blk_s(d, kr) || pos > blk_e(d, kr))) {
        raw_close(d);
        pos = caret_off(d);
    }
    if (d->clicked) {
        d->clicked = 0;
        int k = blk_by_mark(d, pos);
        if (k >= 0 && openable(d, k) && pos <= MAX(blk_e(d, k), blk_m(d, k) + 1) && raw_blk(d) < 0) {
            raw_open(d, k, 0);
        } else if (k >= 0 && blk(d, k)->kind == RB_ITEM && blk(d, k)->task && pos < blk_s(d, k) &&
                   pos >= blk_m(d, k)) { /* the check box of a task flips */
            rblk B = *blk(d, k);
            wys_flush(d);
            mdbuf o;
            mdbuf_init(&o);
            for (const char *p = B.pfx; *p; p++) {
                if (p[0] == '[' && p[1] && p[2] == ']') {
                    mdbuf_puts(&o, p[1] == ' ' ? "[x]" : "[ ]");
                    p += 2;
                } else {
                    mdbuf_putc(&o, *p);
                }
            }
            blk_inline(d, &B, blk_s(d, k), blk_e(d, k), 1, &o);
            char *t = g_strndup(o.data, o.len);
            mdbuf_free(&o);
            splice_source(d, B.line, B.end, t);
            g_free(t);
            wys_render_at(d, B.line, CARET_END);
        }
    }
    return G_SOURCE_REMOVE;
}

static void caret_check_later(doc *d)
{
    if (!d->raw_idle) d->raw_idle = g_idle_add(caret_check_idle, d);
}

static void on_read_mark_set(GtkTextBuffer *b, GtkTextIter *it, GtkTextMark *m, gpointer data)
{
    doc *d = (doc *)data;
    if (m != gtk_text_buffer_get_insert(b) || d->wys_busy) return;
    int pos = gtk_text_iter_get_offset(it);
    if (d->ins_toggle && pos != d->ins_at) d->ins_toggle = 0;
    int k = d->wys_dirty;
    if (k >= 0 && k < nblk(d) && (pos < blk_s(d, k) || pos > blk_e(d, k))) wys_flush(d); /* the block was left */
    if (g_slash.d == d) {
        int kk = blk_at(d, pos);
        GtkTextIter sm;
        gtk_text_buffer_get_iter_at_mark(d->ebuf, &sm, g_slash.mark);
        if (kk < 0 || blk(d, kk)->line != gtk_text_iter_get_line(&sm)) slash_close();
    }
    if ((d->raw_line >= 0 || pos == gtk_text_buffer_get_char_count(b)) && !d->btn1) caret_check_later(d);
}

static gboolean on_read_button(GtkWidget *w, GdkEventButton *ev, gpointer data)
{
    (void)w;
    doc *d = (doc *)data;
    if (ev->button != 1) return FALSE;
    if (ev->type == GDK_BUTTON_PRESS) {
        d->btn1 = 1;
    } else if (ev->type == GDK_BUTTON_RELEASE) {
        d->btn1 = 0;
        if (!(ev->state & GDK_CONTROL_MASK)) d->clicked = 1;
        caret_check_later(d);
    }
    return FALSE;
}

static gboolean props_open_idle(gpointer data)
{
    doc *d = (doc *)data;
    if (!doc_alive(d)) return G_SOURCE_REMOVE;
    for (int k = 0; k < nblk(d); k++)
        if (blk(d, k)->kind == RB_META && !blk(d, k)->note) {
            raw_open(d, k, 0);
            break;
        }
    return G_SOURCE_REMOVE;
}

static gboolean on_props_press(GtkWidget *w, GdkEventButton *ev, gpointer data)
{
    (void)w;
    if (ev->button == 1 && ev->type == GDK_BUTTON_PRESS) g_idle_add(props_open_idle, data); /* the box goes away */
    return FALSE;
}

/* ---- keys ---- */

static void wys_enter(doc *d, int shift);
static void wys_ctrl_enter(doc *d);

static int wys_delete(doc *d, int back)
{
    if (all_selected(d)) {
        op_replace_all(d, "", 0);
        return 1;
    }
    int sa, sb, k2, k = edit_target(d, &sa, &sb, &k2);
    if (d->pend && sa == sb && sa == pend_off(d)) {
        int pk = d->pend_k;
        drop_pend(d);
        if (back && pk >= 0 && pk < nblk(d)) {
            GtkTextIter it;
            gtk_text_buffer_get_iter_at_offset(d->rbuf, &it, blk_e(d, pk));
            gtk_text_buffer_place_cursor(d->rbuf, &it);
        }
        return 1;
    }
    if (d->pend && sa == sb && sa == pend_off(d) + (back ? 1 : -1)) { /* next to it: the empty paragraph goes */
        drop_pend(d);
        return 1;
    }
    if (k < 0) {
        if (sa == sb) { /* between blocks: the caret goes to the text next to it */
            int j = blk_by_mark(d, sa);
            if (back && j >= 0 && is_native(d, j) && sa > blk_e(d, j)) {
                GtkTextIter it;
                gtk_text_buffer_get_iter_at_offset(d->rbuf, &it, blk_e(d, j));
                gtk_text_buffer_place_cursor(d->rbuf, &it);
            } else if (back && j >= 0 && is_native(d, j) && sa <= blk_s(d, j) && j > 0 && is_textual(d, j)) {
                wys_flush(d);
                op_backspace_start(d, j);
            } else if (!back && j + 1 < nblk(d) && is_native(d, j + 1) && blk_m(d, j + 1) <= sa + 1) {
                GtkTextIter it;
                gtk_text_buffer_get_iter_at_offset(d->rbuf, &it, blk_s(d, j + 1));
                gtk_text_buffer_place_cursor(d->rbuf, &it);
            }
        } else if (k2 >= 0) {
            int j = blk_by_mark(d, sa);
            if (j >= 0 && is_textual(d, j) && is_textual(d, k2)) {
                wys_flush(d);
                op_replace(d, j, blk_s(d, j), k2, sb, "", 0);
            }
        }
        return 1;
    }
    int kind = blk(d, k)->kind;
    if (sa != sb) {
        if (k2 == k) return 0; /* inside one block: the text view does it */
        if (k2 >= 0) {
            wys_flush(d);
            if (!op_replace(d, k, sa, k2, sb, "", 0)) gtk_widget_error_bell(d->read);
        }
        return 1;
    }
    int s = blk_s(d, k), e = blk_e(d, k);
    if (back && sa == s) {
        wys_flush(d);
        if (kind == RB_CODE || kind == RB_RAW) return 1;
        op_backspace_start(d, k);
        return 1;
    }
    if (!back && sa >= e) {
        wys_flush(d);
        if (is_textual(d, k) && k + 1 < nblk(d) && blk(d, k + 1)->kind == RB_PARA && blk(d, k + 1)->editable) op_merge(d, k, k + 1);
        return 1;
    }
    return 0;
}

static void wys_enter(doc *d, int shift)
{
    if (all_selected(d)) {
        op_replace_all(d, "", 0);
        return;
    }
    if (!gtk_text_buffer_get_has_selection(d->rbuf)) caret_below_end(d);
    int sa, sb, k2, k = edit_target(d, &sa, &sb, &k2);
    if (d->pend && sa == sb && sa == pend_off(d)) { /* Enter on the empty paragraph */
        if (strchr(d->pend_pfx, '>') && d->pend_k >= 0 && d->pend_k < nblk(d) && blk(d, d->pend_k)->end + 1 == d->pend_line) {
            /* inside a quote: the paragraph leaves it, as an empty item ends a list */
            int f, l, p = sa, back = d->pend_k;
            rblk B = *blk(d, back);
            drop_pend(d);
            top_span(d, B.line, B.end, &f, &l);
            pend_make(d, p, l + 1, "", !line_is_blank(d->ebuf, l), back, -1);
        }
        return; /* otherwise one empty paragraph is enough */
    }
    if (d->pend) { /* an empty paragraph elsewhere goes */
        drop_pend(d);
        k = edit_target(d, &sa, &sb, &k2);
    }
    if (k < 0 && sa == sb) {
        int j = blk_by_mark(d, sa);
        if (j < 0) return;
        if (is_native(d, j) && sa < blk_s(d, j)) { /* on the bullet: at the start of the item's text */
            k = j;
            sa = sb = blk_s(d, j);
        } else if (blk(d, j)->kind == RB_RAW) {
            return;
        } else {
            /* in front of or behind a table, rule, picture, HTML, the properties,
               behind the last block: an empty paragraph there */
            wys_flush(d);
            rblk *B = blk(d, j);
            if (!is_native(d, j) && sa == blk_m(d, j) && sa < blk_e(d, j) && B->kind != RB_META && !B->note) make_pend_before(d, j);
            else make_pend(d, j);
            return;
        }
    }
    if (k < 0) return;
    int kind = blk(d, k)->kind;
    if (!is_textual(d, k)) return;
    if (sa != sb) {
        if (k2 < 0) return;
        wys_flush(d);
        if (op_replace(d, k, sa, k2, sb, "", 0)) wys_enter(d, shift);
        return;
    }
    if (shift && kind != RB_HEADING) { /* a line break inside the block (a heading has none: Enter) */
        gtk_text_buffer_insert_interactive_at_cursor(d->rbuf, "\n", 1, TRUE);
        return;
    }
    wys_flush(d);
    int s = blk_s(d, k), e = blk_e(d, k);
    if (kind == RB_ITEM && s == e) { /* Enter on an empty item ends the list */
        rblk B = *blk(d, k);
        int prev_line = -1;
        if (k > 0 && is_textual(d, k - 1)) prev_line = g_array_index(d->mark_lines, int, k - 1);
        delete_source_lines(d, B.line, B.end);
        d->raw_line = d->raw_last = -1;
        wys_render_at(d, prev_line >= 0 ? prev_line : B.line, CARET_END);
        if (prev_line >= 0) {
            int pos = caret_off(d), pk = blk_at(d, pos);
            if (pk >= 0 && is_textual(d, pk)) {
                make_pend(d, pk); /* the new paragraph goes after the list (an item's cpfx is its container's) */
            }
        }
        return;
    }
    if (kind != RB_ITEM && sa >= e) make_pend(d, k);
    else if (kind != RB_ITEM && sa <= s) make_pend_before(d, k);
    else op_split(d, k, s, sa, e);
}

/* Ctrl+Enter: an empty paragraph after the block at the caret, wherever the
 * caret is in it (the way out of a code block, a table or a source region). */
static void wys_ctrl_enter(doc *d)
{
    int pos = caret_off(d);
    if (d->pend && pos == pend_off(d)) return;
    drop_pend(d);
    pos = caret_off(d);
    int j = blk_by_mark(d, pos);
    if (j < 0) return;
    wys_flush(d);
    if (blk(d, j)->kind == RB_RAW) { /* formatted again first */
        int line = blk(d, j)->line;
        d->raw_line = d->raw_last = -1;
        wys_render_at(d, line, CARET_END);
        j = blk_by_mark(d, caret_off(d));
        if (j < 0) return;
    }
    make_pend(d, j);
}

/* Alt+Up / Alt+Down in the Read view. */
static void wys_move_block(doc *d, int dir)
{
    wys_flush(d);
    int pos = caret_off(d), k = blk_by_mark(d, pos);
    if (k < 0) return;
    int line = blk(d, k)->line, off = MAX(0, pos - blk_s(d, k));
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_line(d->ebuf, &it, line);
    gtk_text_buffer_place_cursor(d->ebuf, &it);
    guint before = d->undo->len;
    move_block(d, dir);
    if (d->undo->len == before) return; /* it could not move */
    gtk_text_buffer_get_iter_at_mark(d->ebuf, &it, gtk_text_buffer_get_insert(d->ebuf));
    d->raw_line = d->raw_last = -1;
    wys_render_at(d, gtk_text_iter_get_line(&it), off);
}

static void slash_open_read(doc *d, int k);
static void focus_cell(GtkWidget *c, int select);

static gboolean on_read_key(GtkWidget *w, GdkEventKey *ev, gpointer data)
{
    (void)w;
    doc *d = (doc *)data;
    if (g_slash.d == d && slash_key(d, ev)) return TRUE;
    GdkModifierType mods = ev->state & gtk_accelerator_get_default_mod_mask();
    int ctrl = (mods & GDK_CONTROL_MASK) != 0, alt = (mods & GDK_MOD1_MASK) != 0, shift = (mods & GDK_SHIFT_MASK) != 0;
    guint kv = ev->keyval;
    if (kv == GDK_KEY_Escape && d->raw_line >= 0) {
        int kr = raw_blk(d), line = d->raw_line;
        if (kr >= 0) line = blk(d, kr)->line;
        wys_flush(d);
        d->raw_line = d->raw_last = -1;
        wys_render_at(d, line, 0);
        return TRUE;
    }
    if (alt && !ctrl && (kv == GDK_KEY_Up || kv == GDK_KEY_Down || kv == GDK_KEY_KP_Up || kv == GDK_KEY_KP_Down)) {
        wys_move_block(d, kv == GDK_KEY_Up || kv == GDK_KEY_KP_Up ? -1 : 1);
        return TRUE;
    }
    if (ctrl && shift && (kv == GDK_KEY_V || kv == GDK_KEY_v)) {
        paste_plain(d);
        return TRUE;
    }
    int enter = kv == GDK_KEY_Return || kv == GDK_KEY_KP_Enter || kv == GDK_KEY_ISO_Enter;
    if (enter && !ctrl && !alt) {
        int sa, sb, k2, k = edit_target(d, &sa, &sb, &k2);
        if (k >= 0 && k2 == k && (blk(d, k)->kind == RB_CODE || blk(d, k)->kind == RB_RAW)) return FALSE; /* a new line */
        wys_enter(d, shift);
        return TRUE;
    }
    if (enter) { /* Ctrl+Enter: a new paragraph after the block (the text view would add a line break) */
        if (ctrl && !alt && !shift) wys_ctrl_enter(d);
        return TRUE;
    }
    if ((kv == GDK_KEY_BackSpace || kv == GDK_KEY_Delete || kv == GDK_KEY_KP_Delete) && !alt)
        return wys_delete(d, kv == GDK_KEY_BackSpace) ? TRUE : FALSE;
    if ((kv == GDK_KEY_Tab || kv == GDK_KEY_ISO_Left_Tab || kv == GDK_KEY_KP_Tab) && !ctrl && !alt) {
        int k = blk_at(d, caret_off(d));
        if (k >= 0 && (blk(d, k)->kind == RB_CODE || blk(d, k)->kind == RB_RAW) && kv != GDK_KEY_ISO_Left_Tab) return FALSE;
        if (k < 0) { /* in front of a table: into its first cell */
            int j = blk_by_mark(d, caret_off(d));
            if (j >= 0 && blk(d, j)->kind == RB_TABLE) {
                focus_cell(grid_cell(blk(d, j)->grid, 0, 0), 1);
            }
        }
        return TRUE;
    }
    gunichar uc = gdk_keyval_to_unicode(kv);
    if (uc >= 0x20 && uc != 0x7F && !ctrl && !alt) {
        char u[8];
        u[g_unichar_to_utf8(uc, u)] = 0;
        if (all_selected(d)) {
            op_replace_all(d, u, 0);
            return TRUE;
        }
        int sa, sb, k2, k = edit_target(d, &sa, &sb, &k2);
        if (sa != sb) {
            if (k >= 0 && k2 == k) return FALSE; /* the text view replaces it */
            int j = k >= 0 ? k : blk_by_mark(d, sa);
            if (j >= 0 && is_textual(d, j) && k2 >= 0 && is_textual(d, k2)) {
                wys_flush(d);
                op_replace(d, j, MAX(sa, blk_s(d, j)), k2, sb, u, 0);
            }
            return TRUE;
        }
        if (uc == '/' && k < 0) { /* "/" starting a new paragraph: the slash menu */
            wys_insert_outside(d, sa, "/", 0);
            int nk = blk_at(d, caret_off(d));
            if (nk >= 0 && blk(d, nk)->kind == RB_PARA && blk_e(d, nk) - blk_s(d, nk) == 1) slash_open_read(d, nk);
            return TRUE;
        }
    }
    return FALSE;
}

static void on_read_cut(GtkTextView *v, gpointer data)
{
    doc *d = (doc *)data;
    int sa, sb, k2, k = edit_target(d, &sa, &sb, &k2);
    if (!all_selected(d) && k >= 0 && k2 == k) return; /* inside one block: the text view cuts */
    g_signal_stop_emission_by_name(v, "cut-clipboard");
    gtk_text_buffer_copy_clipboard(d->rbuf, gtk_widget_get_clipboard(GTK_WIDGET(v), GDK_SELECTION_CLIPBOARD));
    wys_delete(d, 1);
}

/* ---- commands ---- */

static int is_cell_view(doc *d, GtkWidget *w)
{
    return w && GTK_IS_TEXT_VIEW(w) && w != d->read && w != d->edit && g_object_get_data(G_OBJECT(w), "doc") == d;
}

static GtkWidget *focused_cell(doc *d)
{
    GtkWidget *w = g_win ? gtk_window_get_focus(GTK_WINDOW(g_win)) : NULL;
    return is_cell_view(d, w) ? w : NULL;
}

static void cell_changed(GtkTextBuffer *b, gpointer data);

/* Flips a character style on [a, z) of buffer b: off when all of it has it. */
static void toggle_tag(GtkTextBuffer *b, const char *name, GtkTextIter *a, GtkTextIter *z)
{
    GtkTextTag *t = gtk_text_tag_table_lookup(gtk_text_buffer_get_tag_table(b), name);
    int all = 1;
    for (GtkTextIter it = *a; gtk_text_iter_compare(&it, z) < 0 && all; gtk_text_iter_forward_char(&it))
        if (!gtk_text_iter_has_tag(&it, t)) all = 0;
    if (all) gtk_text_buffer_remove_tag(b, t, a, z);
    else gtk_text_buffer_apply_tag(b, t, a, z);
}

static const char *line_cmd_prefix(const char *name)
{
    static const char *const n[] = {"h1", "h2", "h3", "bullet", "numbered", "task", "quote"};
    static const char *const p[] = {"# ", "## ", "### ", "- ", "1. ", "- [ ] ", "> "};
    for (int i = 0; i < 7; i++)
        if (!strcmp(name, n[i])) return p[i];
    return NULL;
}

/* Selects text in the source region (after a link or picture was written). */
static void raw_select(doc *d, const char *what)
{
    int kr = raw_blk(d);
    if (kr < 0) return;
    GtkTextIter a, z, ms, me;
    range_iters(d, blk_s(d, kr), blk_e(d, kr), &a, &z);
    if (gtk_text_iter_forward_search(&a, what, 0, &ms, &me, &z)) gtk_text_buffer_select_range(d->rbuf, &ms, &me);
}

/* Formatting commands (toolbar, shortcuts, menus) in the Read view. */
static void wys_command(doc *d, const char *name)
{
    static const char *const inl[] = {"bold", "italic", "strike", "code"};
    static const unsigned bits[] = {MD_RUN_BOLD, MD_RUN_ITALIC, MD_RUN_STRIKE, MD_RUN_CODE};
    int which = -1;
    for (int i = 0; i < 4; i++)
        if (!strcmp(name, inl[i])) which = i;
    GtkWidget *cell = focused_cell(d);
    if (cell) {
        GtkTextBuffer *cb = gtk_text_view_get_buffer(GTK_TEXT_VIEW(cell));
        GtkTextIter a, z;
        if (which >= 0 && gtk_text_view_get_editable(GTK_TEXT_VIEW(cell)) && gtk_text_buffer_get_selection_bounds(cb, &a, &z)) {
            toggle_tag(cb, inl[which], &a, &z);
            cell_changed(cb, d);
        }
        return;
    }
    int sa, sb, k2, k = edit_target(d, &sa, &sb, &k2);
    if (which >= 0) {
        if (k < 0 || k2 != k || !is_textual(d, k)) return;
        if (sa == sb) { /* for the next typing */
            d->ins_toggle ^= bits[which];
            d->ins_at = sa;
            return;
        }
        GtkTextIter a, z;
        range_iters(d, sa, sb, &a, &z);
        toggle_tag(d->rbuf, inl[which], &a, &z);
        wys_touch(d, k);
        return;
    }
    const char *pre = line_cmd_prefix(name);
    if (pre) {
        if (d->pend && sa == sb && sa == pend_off(d)) { /* the new paragraph becomes a heading or an item */
            if (strcmp(name, "quote")) op_pending_type(d, pre, 1);
            return;
        }
        if (!nblk(d)) {
            if (strcmp(name, "quote")) op_replace_all(d, pre, 1);
            return;
        }
        if (!is_textual(d, k)) return;
        wys_flush(d);
        rblk B = *blk(d, k);
        int off = sa - blk_s(d, k);
        GtkTextIter a, z;
        line_bounds(d->ebuf, B.line, B.end, &a, &z);
        gtk_text_buffer_select_range(d->ebuf, &a, &z);
        int kind = !strcmp(name, "quote") ? PFX_QUOTE : !strcmp(name, "bullet") ? PFX_BULLET
                 : !strcmp(name, "numbered") ? PFX_NUMBER : !strcmp(name, "task") ? PFX_TASK : PFX_HEADING;
        d->wys_writing++;
        fmt_prefix(d, kind, kind == PFX_HEADING ? name[1] - '0' : 0);
        d->wys_writing--;
        d->raw_line = d->raw_last = -1;
        wys_render_at(d, B.line, off);
        return;
    }
    if (!strcmp(name, "codeblock") || !strcmp(name, "hr")) {
        wys_flush(d);
        int code = name[0] == 'c', kk = k >= 0 ? k : blk_by_mark(d, sa), at, back = 0;
        if (kk >= 0 && blk(d, kk)->note) kk = -1;
        if (kk >= 0) {
            int f, l;
            rblk *B = blk(d, kk);
            top_span(d, B->line, B->kind == RB_CODE || B->kind == RB_TABLE || B->kind == RB_RAW ? B->end : B->line, &f, &l);
            at = l + 1;
            back = B->line;
        } else {
            at = src_lines(d);
        }
        if (gtk_text_buffer_get_char_count(d->ebuf) == 0) {
            op_replace_all(d, code ? "```\n\n```" : "---", 1);
            if (code) wys_render_at(d, 0, 0);
            return;
        }
        int blank_before = at == 0 || line_is_blank(d->ebuf, at - 1);
        GString *t = g_string_new(blank_before ? "" : "\n");
        g_string_append(t, code ? "```\n\n```" : "---");
        if (at < src_lines(d) && !line_is_blank(d->ebuf, at)) g_string_append_c(t, '\n');
        int line = at + (blank_before ? 0 : 1);
        if (at >= src_lines(d) && !blank_before) line = src_lines(d) + 1;
        splice_source(d, at, at - 1, t->str);
        g_string_free(t, TRUE);
        d->raw_line = d->raw_last = -1;
        wys_render_at(d, code ? line : (kk >= 0 ? back : line), code ? 0 : CARET_END);
        return;
    }
    if (!strcmp(name, "link")) {
        if (!is_textual(d, k) || k2 != k) return;
        wys_flush(d);
        rblk B = *blk(d, k);
        mdbuf o;
        mdbuf_init(&o);
        blk_lead(&B, &o);
        blk_inline(d, &B, blk_s(d, k), sa, 1, &o);
        mdbuf_putc(&o, '[');
        if (sb > sa) blk_inline(d, &B, sa, sb, 1, &o);
        else mdbuf_puts(&o, "text");
        mdbuf_puts(&o, "](https://)");
        blk_inline(d, &B, sb, blk_e(d, k), 1, &o);
        char *t = g_strndup(o.data, o.len);
        mdbuf_free(&o);
        splice_source(d, B.line, B.end, t);
        g_free(t);
        int f, l;
        top_span(d, B.line, B.line, &f, &l);
        raw_open_lines(d, f, l, 0, 0);
        raw_select(d, "https://");
    }
}

static gboolean undo_idle(gpointer data)
{
    doc *d = (doc *)data;
    int redo = d->undo_dir;
    d->flush_idle = 0;
    if (!doc_alive(d)) return G_SOURCE_REMOVE;
    wys_flush(d);
    if (!(redo ? d->redo : d->undo)->len) return G_SOURCE_REMOVE;
    undo_redo(d, redo);
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_mark(d->ebuf, &it, gtk_text_buffer_get_insert(d->ebuf));
    d->raw_line = d->raw_last = -1;
    d->no_welcome = 0;
    wys_render_at(d, gtk_text_iter_get_line(&it), 0);
    return G_SOURCE_REMOVE;
}

/* Ctrl+Z / Ctrl+Y in the Read view: the source's undo, then the view again
 * (after the key, so a table cell that has the focus is not destroyed
 * inside its own handler). */
static void wys_undo(doc *d, int redo)
{
    if (d->flush_idle) return;
    d->undo_dir = redo;
    d->flush_idle = g_idle_add(undo_idle, d);
}

/* Pasted Markdown at the selection of the Read view. */
static void wys_paste_md(doc *d, const char *md)
{
    if (!md || !*md) return;
    if (all_selected(d)) {
        op_replace_all(d, md, 1);
        return;
    }
    int sa, sb, k2, k = edit_target(d, &sa, &sb, &k2);
    if (d->pend && sa == sb && sa == pend_off(d)) {
        op_pending_type(d, md, 1);
    } else if (k >= 0 && k2 == k && (blk(d, k)->kind == RB_CODE || blk(d, k)->kind == RB_RAW)) {
        gtk_text_buffer_delete_selection(d->rbuf, TRUE, TRUE);
        gtk_text_buffer_insert_interactive_at_cursor(d->rbuf, md, -1, TRUE);
    } else if (k >= 0 && k2 >= 0) {
        wys_flush(d);
        op_replace(d, k, sa, k2, sb, md, 1);
    } else if (sa == sb && k < 0) {
        wys_insert_outside(d, sa, md, 1);
    }
}

/* Ctrl+Shift+V in the Read view: the text stays plain (escaped); every line
 * becomes a paragraph of its own. */
static void paste_plain_read_got(GtkClipboard *cb, const gchar *text, gpointer data)
{
    (void)cb;
    doc *d = (doc *)data;
    if (!text || !doc_alive(d)) return;
    mdbuf o;
    mdbuf_init(&o);
    int lines = 0;
    char **parts = g_strsplit(text, "\n", -1);
    for (int i = 0; parts[i]; i++) {
        char *l = g_strstrip(parts[i]);
        size_t n = strlen(l);
        if (n && l[n - 1] == '\r') l[n - 1] = 0;
        if (!*l) continue;
        if (lines++) mdbuf_puts(&o, "\n\n");
        put_plain(&o, l, NULL);
    }
    g_strfreev(parts);
    char *md = g_strndup(o.data ? o.data : "", o.len);
    mdbuf_free(&o);
    wys_paste_md(d, md);
    g_free(md);
}

/* ---- table cells ---- */

static gboolean cell_fire(gpointer data)
{
    doc *d = (doc *)data;
    d->cell_timer = 0;
    wys_flush_cell(d);
    return G_SOURCE_REMOVE;
}

static void cell_changed(GtkTextBuffer *b, gpointer data)
{
    doc *d = (doc *)data;
    if (d->cell_dirty && d->cell_dirty != b) wys_flush_cell(d);
    if (!d->cell_dirty) d->cell_dirty = g_object_ref(b);
    if (d->cell_timer) g_source_remove(d->cell_timer);
    d->cell_timer = g_timeout_add(WYS_DELAY_MS, cell_fire, d);
}

static gboolean cell_focus_in(GtkWidget *w, GdkEventFocus *ev, gpointer data)
{
    (void)w;
    (void)ev;
    doc *d = (doc *)data;
    if (d->wys_dirty >= 0) wys_flush(d);
    return FALSE;
}

static void focus_cell(GtkWidget *c, int select)
{
    if (!c) return;
    gtk_widget_grab_focus(c);
    GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(c));
    GtkTextIter a, z;
    gtk_text_buffer_get_bounds(b, &a, &z);
    if (select) gtk_text_buffer_select_range(b, &z, &a);
    else gtk_text_buffer_place_cursor(b, &z);
}

typedef struct cell_job {
    doc *d;
    int k, row, col, op; /* op: md_table_op, or -1 = only focus (row, col) */
} cell_job;

/* A table command for the cell at (row, col) of table block k: made in the
 * source by the Edit view's table code, then the Read view again with the
 * caret in the cell it names. Runs from an idle callback: the cell that has
 * the focus is destroyed by rendering. */
static gboolean cell_job_idle(gpointer data)
{
    cell_job *j = data;
    doc *d = j->d;
    if (doc_alive(d) && j->k < nblk(d) && blk(d, j->k)->kind == RB_TABLE) {
        wys_flush(d);
        rblk B = *blk(d, j->k);
        GtkTextIter ts, te;
        line_bounds(d->ebuf, B.line, B.end, &ts, &te);
        char *table = gtk_text_buffer_get_text(d->ebuf, &ts, &te, FALSE);
        size_t cs, ce;
        if (md_table_cell_span(table, strlen(table), j->row, j->col, &cs, &ce)) {
            GtkTextIter it;
            iter_at_byte(d->ebuf, B.line, table, cs, &it);
            gtk_text_buffer_place_cursor(d->ebuf, &it);
            int line = B.line, row = j->row, col = j->col, first = j->op == -2;
            if (first) j->op = MD_TABLE_ROW_BELOW; /* the new row's first cell gets the caret */
            if (j->op == MD_TABLE_DEL_TABLE) {
                table_op(d, MD_TABLE_DEL_TABLE);
                d->raw_line = d->raw_last = -1;
                wys_render_at(d, line, 0);
            } else if (table_op(d, (md_table_op)j->op)) {
                table_pos tp;
                char *t2 = table_current(d, &tp, &row, &col);
                g_free(t2);
                if (j->op == MD_TABLE_ROW_BELOW || j->op == MD_TABLE_ROW_ABOVE) col = first ? 0 : j->col;
                d->raw_line = d->raw_last = -1;
                wys_render_at(d, line, 0);
                for (int k = 0; k < nblk(d); k++)
                    if (blk(d, k)->kind == RB_TABLE && blk(d, k)->line == line) focus_cell(grid_cell(blk(d, k)->grid, row, col), 0);
            }
        }
        g_free(table);
    }
    g_free(j);
    return G_SOURCE_REMOVE;
}

static void cell_job_later(doc *d, GtkTextBuffer *cb, int op)
{
    cell_job *j = g_new0(cell_job, 1);
    j->d = d;
    j->k = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(cb), "blk"));
    j->row = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(cb), "row"));
    j->col = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(cb), "col"));
    j->op = op;
    g_idle_add(cell_job_idle, j);
}

static gboolean cell_key(GtkWidget *w, GdkEventKey *ev, gpointer data)
{
    doc *d = (doc *)data;
    GtkTextBuffer *cb = gtk_text_view_get_buffer(GTK_TEXT_VIEW(w));
    int k = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(cb), "blk"));
    int row = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(cb), "row")), col = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(cb), "col"));
    if (k >= nblk(d)) return FALSE;
    GtkWidget *grid = blk(d, k)->grid;
    GdkModifierType mods = ev->state & gtk_accelerator_get_default_mod_mask();
    guint kv = ev->keyval;
    int editable = gtk_text_view_get_editable(GTK_TEXT_VIEW(w));
    if ((kv == GDK_KEY_Tab || kv == GDK_KEY_ISO_Left_Tab || kv == GDK_KEY_KP_Tab) && !(mods & (GDK_CONTROL_MASK | GDK_MOD1_MASK))) {
        wys_flush_cell(d);
        int back = kv == GDK_KEY_ISO_Left_Tab || (mods & GDK_SHIFT_MASK);
        GtkWidget *next = NULL;
        if (back) next = col > 0 ? grid_cell(grid, row, col - 1) : row > 0 ? grid_cell(grid, row - 1, 64) : NULL;
        else next = grid_cell(grid, row, col + 1) ? grid_cell(grid, row, col + 1) : grid_cell(grid, row + 1, 0);
        if (back && !next && col == 0 && row > 0) { /* the last cell of the row above */
            for (int c = 63; c >= 0 && !next; c--) next = grid_cell(grid, row - 1, c);
        }
        if (next) focus_cell(next, 1);
        else if (!back && editable) cell_job_later(d, cb, -2); /* the last cell adds a row */
        return TRUE;
    }
    if (kv == GDK_KEY_Return || kv == GDK_KEY_KP_Enter || kv == GDK_KEY_ISO_Enter) {
        if (!(mods & (GDK_CONTROL_MASK | GDK_MOD1_MASK))) {
            if (editable) cell_job_later(d, cb, -2); /* a new row below, as on Windows */
        } else if (mods == GDK_CONTROL_MASK) { /* Ctrl+Enter: a new paragraph after the table */
            wys_flush_cell(d);
            GtkTextIter it;
            gtk_text_buffer_get_iter_at_offset(d->rbuf, &it, blk_e(d, k));
            gtk_text_buffer_place_cursor(d->rbuf, &it);
            gtk_widget_grab_focus(d->read);
            wys_ctrl_enter(d);
        }
        return TRUE; /* a cell has no line breaks */
    }
    if ((kv == GDK_KEY_Up || kv == GDK_KEY_Down) && !mods) {
        GtkTextIter it;
        gtk_text_buffer_get_iter_at_mark(cb, &it, gtk_text_buffer_get_insert(cb));
        int up = kv == GDK_KEY_Up;
        if (up ? gtk_text_view_backward_display_line(GTK_TEXT_VIEW(w), &it) : gtk_text_view_forward_display_line(GTK_TEXT_VIEW(w), &it))
            return FALSE; /* within the cell */
        GtkWidget *next = grid_cell(grid, row + (up ? -1 : 1), col);
        if (next) {
            wys_flush_cell(d);
            focus_cell(next, 0);
            return TRUE;
        }
    }
    if (kv == GDK_KEY_Escape || ((kv == GDK_KEY_Up || kv == GDK_KEY_Down) && !mods)) { /* out of the table */
        wys_flush_cell(d);
        GtkTextIter it;
        gtk_text_buffer_get_iter_at_offset(d->rbuf, &it, kv == GDK_KEY_Up ? blk_m(d, k) : blk_e(d, k));
        gtk_text_buffer_place_cursor(d->rbuf, &it);
        gtk_widget_grab_focus(d->read);
        return TRUE;
    }
    return FALSE;
}

static void cell_paste_got(GtkClipboard *cb, const gchar *text, gpointer data)
{
    (void)cb;
    GtkWidget *v = data;
    if (text) {
        char *t = g_strdup(text);
        for (char *p = t; *p; p++)
            if (*p == '\n' || *p == '\r' || *p == '\t') *p = ' ';
        GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(v));
        gtk_text_buffer_delete_selection(b, TRUE, TRUE);
        gtk_text_buffer_insert_interactive_at_cursor(b, t, -1, TRUE);
        g_free(t);
    }
    g_object_unref(v);
}

/* A cell holds one line of text: pasted line breaks become spaces. */
static void cell_paste(GtkTextView *v, gpointer data)
{
    (void)data;
    g_signal_stop_emission_by_name(v, "paste-clipboard");
    if (!gtk_text_view_get_editable(v)) return;
    gtk_clipboard_request_text(gtk_widget_get_clipboard(GTK_WIDGET(v), GDK_SELECTION_CLIPBOARD), cell_paste_got, g_object_ref(v));
}

/* ---- the slash menu in the Read view ---- */

/* "/" typed as a new paragraph (block k holds just the "/"): the slash menu
 * of the Edit view, reading its query from the source line. */
static void slash_open_read(doc *d, int k)
{
    wys_flush(d);
    rblk *B = blk(d, k);
    GtkTextIter at;
    gtk_text_buffer_get_iter_at_line_index(d->ebuf, &at, B->line, (gint)strlen(B->pfx));
    if (gtk_text_iter_get_char(&at) != '/') return;
    slash_open(d, &at);
    if (!g_slash.pop) return;
    g_slash.read = 1;
    gtk_popover_set_relative_to(GTK_POPOVER(g_slash.pop), d->read);
    GtkTextIter it;
    GdkRectangle r;
    gtk_text_buffer_get_iter_at_offset(d->rbuf, &it, blk_s(d, k));
    gtk_text_view_get_iter_location(GTK_TEXT_VIEW(d->read), &it, &r);
    int wx, wy;
    gtk_text_view_buffer_to_window_coords(GTK_TEXT_VIEW(d->read), GTK_TEXT_WINDOW_WIDGET, r.x, r.y, &wx, &wy);
    r.x = wx;
    r.y = wy;
    if (r.width < 1) r.width = 1;
    gtk_popover_set_pointing_to(GTK_POPOVER(g_slash.pop), &r);
}

/* The chosen block replaces the "/query" paragraph. */
static void slash_apply_read(doc *d, GtkTextIter *slash_at, const char *a)
{
    wys_flush(d);
    int line = gtk_text_iter_get_line(slash_at);
    GtkTextIter ls = *slash_at, le = *slash_at;
    gtk_text_iter_set_line_offset(&ls, 0);
    if (!gtk_text_iter_ends_line(&le)) gtk_text_iter_forward_to_line_end(&le);
    char *pfx = gtk_text_buffer_get_text(d->ebuf, &ls, slash_at, FALSE);
    const char *pre = line_cmd_prefix(a);
    GString *t = g_string_new(pfx);
    int off = 0, raw = 0, select = 0;
    if (pre && strcmp(a, "quote")) g_string_append(t, pre);
    else if (pre) { g_string_append(t, "> Quote"); select = 5; }
    else if (!strcmp(a, "codeblock")) g_string_append(t, "```\n\n```");
    else if (!strcmp(a, "hr")) { g_string_append(t, "---"); off = CARET_END; }
    else if (!strcmp(a, "link")) { g_string_append(t, "[text](https://)"); raw = 1; }
    splice_source(d, line, line, t->str);
    g_string_free(t, TRUE);
    g_free(pfx);
    d->raw_line = d->raw_last = -1;
    if (!strcmp(a, "table")) { /* the size picker puts the table on the now empty line */
        GtkTextIter it;
        gtk_text_buffer_get_iter_at_line(d->ebuf, &it, line);
        gtk_text_buffer_place_cursor(d->ebuf, &it);
        wys_render_at(d, line, 0);
        table_picker(d, NULL, NULL, NULL);
        return;
    }
    if (!strcmp(a, "image")) {
        GtkTextIter it;
        gtk_text_buffer_get_iter_at_line(d->ebuf, &it, line);
        gtk_text_buffer_place_cursor(d->ebuf, &it);
        slash_insert_image(d);
        wys_render_at(d, line, CARET_END);
        return;
    }
    if (raw) {
        raw_open_lines(d, line, line, 0, 0);
        raw_select(d, "https://");
        return;
    }
    wys_render_at(d, line, off);
    if (select) {
        int k = blk_at(d, caret_off(d));
        if (k >= 0) {
            GtkTextIter x, y;
            range_iters(d, blk_s(d, k), blk_e(d, k), &x, &y);
            gtk_text_buffer_select_range(d->rbuf, &y, &x);
        }
    }
}

/* Read view caret <-> source position, for Ctrl+E. */
static int read_caret_source(doc *d, int *line, int *col)
{
    int pos = caret_off(d), k = blk_at(d, pos);
    if (k < 0) return 0;
    rblk *B = blk(d, k);
    int s = blk_s(d, k);
    if (B->kind == RB_CODE || B->kind == RB_RAW) {
        GtkTextIter a, z;
        range_iters(d, s, pos, &a, &z);
        char *t = gtk_text_iter_get_text(&a, &z);
        const char *last = strrchr(t, '\n');
        *line = B->cline + count_nl(t);
        *col = nchars(last ? last + 1 : t) + (B->kind == RB_CODE ? nchars(B->cont) : 0);
        g_free(t);
        return 1;
    }
    mdbuf o;
    mdbuf_init(&o);
    blk_lead(B, &o);
    blk_inline(d, B, s, pos, 0, &o);
    char *t = g_strndup(o.data ? o.data : "", o.len);
    mdbuf_free(&o);
    const char *last = strrchr(t, '\n');
    *line = B->line + count_nl(t);
    *col = nchars(last ? last + 1 : t);
    g_free(t);
    return 1;
}

static void read_caret_from_source(doc *d, int line, int col)
{
    int k = -1;
    for (int j = 0; j < nblk(d); j++) {
        rblk *B = blk(d, j);
        if (is_native(d, j) && !B->note && B->line <= line && line <= B->end) k = j;
    }
    if (k < 0) return;
    rblk *B = blk(d, k);
    int s = blk_s(d, k), e = blk_e(d, k), off = 0;
    GtkTextIter ls, it;
    if (B->kind == RB_CODE || B->kind == RB_RAW) {
        if (line < B->cline) {
            off = 0;
        } else {
            gtk_text_buffer_get_iter_at_line(d->ebuf, &ls, B->cline);
            int c0 = gtk_text_iter_get_offset(&ls);
            gtk_text_buffer_get_iter_at_line(d->ebuf, &it, line);
            int skip = B->kind == RB_CODE ? nchars(B->cont) : 0;
            off = gtk_text_iter_get_offset(&it) - c0 - (line - B->cline) * skip + MAX(0, col - skip);
        }
    } else if (e - s <= 3000) {
        gtk_text_buffer_get_iter_at_line(d->ebuf, &ls, B->line);
        gtk_text_buffer_get_iter_at_line(d->ebuf, &it, line);
        int target = gtk_text_iter_get_offset(&it) + col - gtk_text_iter_get_offset(&ls);
        for (int o = 0; o <= e - s; o++) {
            mdbuf m;
            mdbuf_init(&m);
            blk_lead(B, &m);
            blk_inline(d, B, s, s + o, 0, &m);
            int n = (int)g_utf8_strlen(m.data ? m.data : "", (gssize)m.len);
            mdbuf_free(&m);
            if (n > target) break;
            off = o;
        }
    }
    gtk_text_buffer_get_iter_at_offset(d->rbuf, &it, MIN(s + off, e));
    d->wys_busy++;
    gtk_text_buffer_place_cursor(d->rbuf, &it);
    d->wys_busy--;
}


/* The Read view's table command: the Edit view's insertion code puts the
 * table below the line of the source caret, so that caret goes to the end
 * of the block that holds the Read view's caret. */
static void read_table_spot(doc *d)
{
    wys_flush(d);
    int k = d->pend ? d->pend_k : blk_by_mark(d, caret_off(d)), at;
    if (k >= 0 && !blk(d, k)->note) {
        int f, l;
        rblk *B = blk(d, k);
        top_span(d, B->line, B->kind == RB_CODE || B->kind == RB_TABLE || B->kind == RB_RAW ? B->end : B->line, &f, &l);
        at = l;
    } else {
        at = src_lines(d) - 1;
    }
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_line(d->ebuf, &it, at < 0 ? 0 : at);
    if (!gtk_text_iter_ends_line(&it)) gtk_text_iter_forward_to_line_end(&it);
    gtk_text_buffer_place_cursor(d->ebuf, &it);
}

static gboolean read_table_inserted(gpointer data)
{
    doc *d = (doc *)data;
    if (!doc_alive(d)) return G_SOURCE_REMOVE;
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_mark(d->ebuf, &it, gtk_text_buffer_get_insert(d->ebuf));
    table_pos tp;
    int line = gtk_text_iter_get_line(&it);
    if (table_at_line(d, line, &tp)) line = tp.first;
    d->raw_line = d->raw_last = -1;
    d->no_welcome = 0;
    wys_render_at(d, line, 0);
    for (int k = 0; k < nblk(d); k++)
        if (blk(d, k)->kind == RB_TABLE && blk(d, k)->line == line) focus_cell(grid_cell(blk(d, k)->grid, 0, 0), 1);
    return G_SOURCE_REMOVE;
}

/* ---- Files sidebar ----------------------------------------------------------- */

static int is_md_name(const char *name)
{
    static const char *const ext[] = {".md", ".markdown", ".mdown", ".mkd", ".txt"};
    char *low = g_ascii_strdown(name, -1);
    int hit = 0;
    for (size_t i = 0; i < G_N_ELEMENTS(ext); i++)
        if (g_str_has_suffix(low, ext[i])) hit = 1;
    g_free(low);
    return hit;
}

typedef struct tree_ent {
    char *name, *key, *path;
    int dir;
} tree_ent;

static void tree_ent_free(gpointer p)
{
    tree_ent *e = (tree_ent *)p;
    g_free(e->name);
    g_free(e->key);
    g_free(e->path);
    g_free(e);
}

static gint tree_ent_cmp(gconstpointer a, gconstpointer b)
{
    const tree_ent *x = *(tree_ent *const *)a, *y = *(tree_ent *const *)b;
    if (x->dir != y->dir) return y->dir - x->dir; /* folders first */
    return strcmp(x->key, y->key);
}

/* Fills the children of `parent` (NULL = top level) with the entries of `dir`.
 * Folders get a placeholder child so the expander shows; they load on expand. */
static void tree_fill(GtkTreeIter *parent, const char *dir)
{
    GtkTreeIter c;
    while (parent && gtk_tree_model_iter_children(GTK_TREE_MODEL(g_tree_store), &c, parent))
        gtk_tree_store_remove(g_tree_store, &c);
    GDir *gd = g_dir_open(dir, 0, NULL);
    if (!gd) return;
    GPtrArray *list = g_ptr_array_new_with_free_func(tree_ent_free);
    const char *name;
    while ((name = g_dir_read_name(gd)) != NULL && list->len < TREE_MAX_ENTRIES) {
        if (name[0] == '.') continue;
        tree_ent *e = g_new0(tree_ent, 1);
        e->path = g_build_filename(dir, name, NULL);
        e->name = g_filename_display_name(name);
        e->key = g_utf8_collate_key_for_filename(e->name, -1);
        e->dir = g_file_test(e->path, G_FILE_TEST_IS_DIR);
        g_ptr_array_add(list, e);
    }
    g_dir_close(gd);
    g_ptr_array_sort(list, tree_ent_cmp);
    for (guint i = 0; i < list->len; i++) {
        tree_ent *e = g_ptr_array_index(list, i);
        GtkTreeIter it, dummy;
        gtk_tree_store_append(g_tree_store, &it, parent);
        gtk_tree_store_set(g_tree_store, &it, TC_NAME, e->name, TC_PATH, e->path, TC_DIR, e->dir, TC_MD,
                           !e->dir && is_md_name(e->name), -1);
        if (e->dir) gtk_tree_store_append(g_tree_store, &dummy, &it);
    }
    g_ptr_array_free(list, TRUE);
}

static gboolean on_tree_test_expand(GtkTreeView *v, GtkTreeIter *it, GtkTreePath *tp, gpointer data)
{
    (void)v;
    (void)tp;
    (void)data;
    GtkTreeIter c;
    GtkTreeModel *m = GTK_TREE_MODEL(g_tree_store);
    if (gtk_tree_model_iter_children(m, &c, it)) {
        char *cp = NULL;
        gtk_tree_model_get(m, &c, TC_PATH, &cp, -1);
        if (!cp) { /* still the placeholder */
            char *path = NULL;
            gtk_tree_model_get(m, it, TC_PATH, &path, -1);
            if (path) tree_fill(it, path);
            g_free(path);
        }
        g_free(cp);
    }
    return FALSE;
}

/* Finds the row of `target`; with expand set, opens the folders on the way. */
static gboolean tree_find(const char *target, GtkTreeIter *out, int expand)
{
    GtkTreeModel *m = GTK_TREE_MODEL(g_tree_store);
    GtkTreeIter it, parent;
    int have_parent = 0;
    for (;;) {
        gboolean ok = have_parent ? gtk_tree_model_iter_children(m, &it, &parent) : gtk_tree_model_get_iter_first(m, &it);
        int found = 0;
        while (ok) {
            char *p = NULL;
            gtk_tree_model_get(m, &it, TC_PATH, &p, -1);
            if (p) {
                size_t n = strlen(p);
                if (strcmp(p, target) == 0) {
                    g_free(p);
                    *out = it;
                    return TRUE;
                }
                if (strncmp(p, target, n) == 0 && target[n] == '/') found = 1;
            }
            g_free(p);
            if (found) break;
            ok = gtk_tree_model_iter_next(m, &it);
        }
        if (!found) return FALSE;
        if (expand) {
            GtkTreePath *tp = gtk_tree_model_get_path(m, &it);
            gtk_tree_view_expand_row(GTK_TREE_VIEW(g_tree), tp, FALSE);
            gtk_tree_path_free(tp);
        }
        parent = it;
        have_parent = 1;
    }
}

/* Selects the row of `path` (the active tab's file). */
static void tree_reveal(const char *path, int expand, int scroll)
{
    if (!path || !g_tree_cur) return;
    GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(g_tree));
    GtkTreeIter it;
    if (!tree_find(path, &it, expand)) {
        gtk_tree_selection_unselect_all(sel);
        return;
    }
    GtkTreePath *tp = gtk_tree_model_get_path(GTK_TREE_MODEL(g_tree_store), &it);
    gtk_tree_selection_select_path(sel, tp);
    if (scroll) gtk_tree_view_scroll_to_cell(GTK_TREE_VIEW(g_tree), tp, NULL, FALSE, 0, 0);
    gtk_tree_path_free(tp);
}

static void tree_rebuild(void)
{
    gtk_tree_store_clear(g_tree_store);
    if (g_tree_cur) {
        tree_fill(NULL, g_tree_cur);
        char *base = g_path_get_basename(g_tree_cur);
        char *disp = g_filename_display_name(base);
        gtk_button_set_label(GTK_BUTTON(g_tree_head), disp);
        gtk_widget_set_tooltip_text(g_tree_head, g_tree_cur);
        g_free(disp);
        g_free(base);
    } else {
        gtk_button_set_label(GTK_BUTTON(g_tree_head), "Files");
        gtk_widget_set_tooltip_text(g_tree_head, NULL);
    }
    GtkWidget *lbl = gtk_bin_get_child(GTK_BIN(g_tree_head));
    if (GTK_IS_LABEL(lbl)) {
        gtk_label_set_xalign(GTK_LABEL(lbl), 0);
        gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
    }
    gtk_stack_set_visible_child_name(GTK_STACK(g_tree_stack), g_tree_cur ? "tree" : "hint");
}

/* Picks the root (pin, else the active file's folder, else the previous one)
 * and shows the active file in the tree. */
static void tree_sync(const doc *d)
{
    if (!g_tree_open || !g_tree) return;
    if (!d) d = current_doc();
    char *want = NULL;
    if (g_tree_root && *g_tree_root) want = g_strdup(g_tree_root);
    else if (d && d->path) want = g_path_get_dirname(d->path);
    if (want && (!g_tree_cur || strcmp(want, g_tree_cur) != 0)) {
        g_free(g_tree_cur);
        g_tree_cur = want;
        tree_rebuild();
    } else {
        g_free(want);
    }
    if (d && d->path) tree_reveal(d->path, 1, 1);
}

static void tree_collect_expanded(GtkTreeView *v, GtkTreePath *tp, gpointer data)
{
    (void)v;
    GtkTreeIter it;
    GtkTreeModel *m = GTK_TREE_MODEL(g_tree_store);
    char *p = NULL;
    if (gtk_tree_model_get_iter(m, &it, tp)) gtk_tree_model_get(m, &it, TC_PATH, &p, -1);
    if (p) g_ptr_array_add((GPtrArray *)data, p);
}

static gint str_len_cmp(gconstpointer a, gconstpointer b)
{
    return (gint)strlen(*(char *const *)a) - (gint)strlen(*(char *const *)b);
}

/* Reloads the folders from disk and keeps the expanded ones expanded. */
static void tree_refresh(void)
{
    if (!g_tree_open || !g_tree || !g_tree_cur) return;
    GPtrArray *open = g_ptr_array_new_with_free_func(g_free);
    gtk_tree_view_map_expanded_rows(GTK_TREE_VIEW(g_tree), tree_collect_expanded, open);
    g_ptr_array_sort(open, str_len_cmp); /* parents before children */
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(gtk_widget_get_parent(g_tree)));
    double pos = gtk_adjustment_get_value(adj);
    tree_rebuild();
    for (guint i = 0; i < open->len; i++) {
        GtkTreeIter it;
        if (tree_find(g_ptr_array_index(open, i), &it, 1)) {
            GtkTreePath *tp = gtk_tree_model_get_path(GTK_TREE_MODEL(g_tree_store), &it);
            gtk_tree_view_expand_row(GTK_TREE_VIEW(g_tree), tp, FALSE);
            gtk_tree_path_free(tp);
        }
    }
    g_ptr_array_free(open, TRUE);
    gtk_adjustment_set_value(adj, pos);
    doc *d = current_doc();
    if (d && d->path) tree_reveal(d->path, 0, 0);
}

/* ---- Outline (the sidebar's second mode) ------------------------------------------ */

static int outline_visible(void) { return g_outline && g_tree_open && g_side_mode == SIDE_OUTLINE; }

static void outline_collect(const md_node *parent, GtkWidget *list)
{
    for (const md_node *n = parent->first; n; n = n->next) {
        if (n->type == MD_HEADING && !n->from_html) {
            mdbuf t;
            mdbuf_init(&t);
            md_plain_text(n, &t);
            char *text = g_strndup(t.data ? t.data : "", t.len);
            mdbuf_free(&t);
            g_strstrip(text);
            int lv = n->level < 1 ? 1 : n->level > 6 ? 6 : n->level;
            GtkWidget *l = gtk_label_new(*text ? text : "(empty heading)");
            gtk_label_set_xalign(GTK_LABEL(l), 0);
            gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
            gtk_widget_set_tooltip_text(l, text);
            gtk_widget_set_margin_start(l, 12 + 14 * (lv - 1));
            gtk_widget_set_margin_end(l, 8);
            gtk_widget_set_margin_top(l, lv == 1 ? 5 : 3);
            gtk_widget_set_margin_bottom(l, 3);
            char cls[16];
            g_snprintf(cls, sizeof cls, "domdly-ol%d", lv);
            gtk_style_context_add_class(gtk_widget_get_style_context(l), cls);
            gtk_container_add(GTK_CONTAINER(list), l);
            int line = n->line;
            g_array_append_val(g_outline_lines, line);
            g_free(text);
        } else if (n->type == MD_BLOCKQUOTE || n->type == MD_LIST || n->type == MD_ITEM) {
            outline_collect(n, list);
        }
    }
}

static void outline_scroll_to(GtkWidget *row)
{
    GtkWidget *sw = gtk_widget_get_ancestor(g_outline, GTK_TYPE_SCROLLED_WINDOW);
    if (!sw || !gtk_widget_get_realized(row)) return;
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(sw));
    GtkAllocation a;
    gtk_widget_get_allocation(row, &a);
    double v = gtk_adjustment_get_value(adj), page = gtk_adjustment_get_page_size(adj);
    if (a.y < v) gtk_adjustment_set_value(adj, a.y);
    else if (a.y + a.height > v + page) gtk_adjustment_set_value(adj, a.y + a.height - page);
}

/* Selects the heading that holds the caret (Edit view). */
static void outline_highlight(void)
{
    if (!outline_visible() || g_view != VIEW_EDIT) return;
    doc *d = current_doc();
    if (!d) return;
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_mark(d->ebuf, &it, gtk_text_buffer_get_insert(d->ebuf));
    int line = gtk_text_iter_get_line(&it), k = -1;
    for (guint i = 0; i < g_outline_lines->len; i++)
        if (g_array_index(g_outline_lines, int, i) <= line) k = (int)i;
    GtkListBoxRow *row = k >= 0 ? gtk_list_box_get_row_at_index(GTK_LIST_BOX(g_outline), k) : NULL;
    if (row) {
        if (gtk_list_box_get_selected_row(GTK_LIST_BOX(g_outline)) != row) {
            gtk_list_box_select_row(GTK_LIST_BOX(g_outline), row);
            outline_scroll_to(GTK_WIDGET(row));
        }
    } else {
        gtk_list_box_unselect_all(GTK_LIST_BOX(g_outline));
    }
}

static void outline_rebuild(void)
{
    if (g_outline_timer) {
        g_source_remove(g_outline_timer);
        g_outline_timer = 0;
    }
    if (!outline_visible()) return;
    GList *kids = gtk_container_get_children(GTK_CONTAINER(g_outline));
    for (GList *l = kids; l; l = l->next) gtk_widget_destroy(GTK_WIDGET(l->data));
    g_list_free(kids);
    g_array_set_size(g_outline_lines, 0);
    doc *d = current_doc();
    if (d) {
        char *text = buffer_text(d->ebuf);
        md_node *tree = md_parse(text, strlen(text)); /* setext headings too */
        g_free(text);
        outline_collect(tree, g_outline);
        md_free(tree);
    }
    gtk_widget_show_all(g_outline);
    gtk_stack_set_visible_child_name(GTK_STACK(g_outline_stack), g_outline_lines->len ? "list" : "hint");
    outline_highlight();
}

static gboolean outline_fire(gpointer data)
{
    (void)data;
    g_outline_timer = 0;
    outline_rebuild();
    return G_SOURCE_REMOVE;
}

static void outline_schedule(void)
{
    if (!outline_visible()) return;
    if (g_outline_timer) g_source_remove(g_outline_timer);
    g_outline_timer = g_timeout_add(300, outline_fire, NULL);
}

/* A click on a heading: its line near the top of the Edit view, or the
 * heading near the top of the Read view. */
static void on_outline_row(GtkListBox *box, GtkListBoxRow *row, gpointer data)
{
    (void)box;
    (void)data;
    doc *d = current_doc();
    int k = gtk_list_box_row_get_index(row);
    if (!d || k < 0 || k >= (int)g_outline_lines->len) return;
    int line = g_array_index(g_outline_lines, int, k);
    if (g_view == VIEW_EDIT) {
        GtkTextIter it;
        gtk_text_buffer_get_iter_at_line(d->ebuf, &it, line);
        gtk_text_buffer_place_cursor(d->ebuf, &it);
        gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(d->edit), gtk_text_buffer_get_insert(d->ebuf), 0, TRUE, 0, 0.05);
        gtk_widget_grab_focus(d->edit);
    } else {
        if (d->read_stale) render_read(d);
        int best = -1;
        for (guint i = 0; i < d->mark_lines->len; i++) {
            int ml = g_array_index(d->mark_lines, int, i);
            if (ml <= line && (best < 0 || ml > g_array_index(d->mark_lines, int, best))) best = (int)i;
        }
        if (best >= 0)
            gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(d->read), g_ptr_array_index(d->marks, best), 0, TRUE, 0, 0.02);
        gtk_widget_grab_focus(d->read);
    }
}

static void side_show_mode(void)
{
    if (!g_side_stack || !gtk_widget_get_visible(g_side)) return;
    gtk_stack_set_visible_child_name(GTK_STACK(g_side_stack), g_side_mode == SIDE_OUTLINE ? "outline" : "files");
}

static int g_side_switching;

static void side_set_mode(int mode)
{
    g_side_mode = mode;
    g_side_switching = 1;
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g_side_btn_files), mode == SIDE_FILES);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g_side_btn_outline), mode == SIDE_OUTLINE);
    g_side_switching = 0;
    side_show_mode();
    if (mode == SIDE_OUTLINE) outline_rebuild();
    else tree_sync(NULL);
    settings_save();
}

static void on_side_toggled(GtkToggleButton *b, gpointer data)
{
    (void)data;
    if (g_side_switching) return;
    int want = b == GTK_TOGGLE_BUTTON(g_side_btn_outline) ? SIDE_OUTLINE : SIDE_FILES;
    if (!gtk_toggle_button_get_active(b)) want = want == SIDE_OUTLINE ? SIDE_FILES : SIDE_OUTLINE;
    side_set_mode(want);
}

static void tree_set_open(int open)
{
    g_tree_open = open;
    if (g_side) {
        if (open) {
            /* show_all skips a widget marked no-show-all, so lift it briefly */
            gtk_widget_set_no_show_all(g_side, FALSE);
            gtk_widget_show_all(g_side);
            gtk_widget_set_no_show_all(g_side, TRUE);
            gtk_paned_set_position(GTK_PANED(g_paned), g_tree_width);
            side_show_mode(); /* a stack shows only a visible child, so after show_all */
        } else {
            gtk_widget_hide(g_side);
        }
    }
    GAction *a = g_action_map_lookup_action(G_ACTION_MAP(g_app), "tree");
    if (a) g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_boolean(open));
    if (g_tree_icon) gtk_widget_queue_draw(g_tree_icon);
    if (open) {
        tree_rebuild();
        tree_sync(NULL);
        outline_rebuild();
    }
    settings_save();
}

static void on_tree_state(GSimpleAction *a, GVariant *v, gpointer data)
{
    (void)a;
    (void)data;
    tree_set_open(g_variant_get_boolean(v));
}

static void on_tree_pos(GObject *o, GParamSpec *ps, gpointer data)
{
    (void)o;
    (void)ps;
    (void)data;
    if (!g_tree_open || !g_side || !gtk_widget_get_mapped(g_side)) return;
    int pos = gtk_paned_get_position(GTK_PANED(g_paned));
    if (pos >= TREE_MIN_WIDTH) g_tree_width = pos;
}

static void on_win_active(GObject *o, GParamSpec *ps, gpointer data)
{
    (void)ps;
    (void)data;
    if (gtk_window_is_active(GTK_WINDOW(o))) {
        tree_refresh();
        disk_check_all(); /* changes made elsewhere while away */
    }
    else if (g_autosave && !g_in_prompt) autosave_all(); /* Auto Save when the window loses focus */
}

static void tree_row_info(GtkTreePath *tp, char **path, int *dir, int *md)
{
    GtkTreeIter it;
    GtkTreeModel *m = GTK_TREE_MODEL(g_tree_store);
    gboolean d = FALSE, k = FALSE;
    *path = NULL;
    *dir = *md = 0;
    if (tp && gtk_tree_model_get_iter(m, &it, tp)) gtk_tree_model_get(m, &it, TC_PATH, path, TC_DIR, &d, TC_MD, &k, -1);
    *dir = d;
    *md = k;
}

static void tree_toggle_row(GtkTreePath *tp)
{
    if (gtk_tree_view_row_expanded(GTK_TREE_VIEW(g_tree), tp)) gtk_tree_view_collapse_row(GTK_TREE_VIEW(g_tree), tp);
    else gtk_tree_view_expand_row(GTK_TREE_VIEW(g_tree), tp, FALSE);
}

static void tree_launch(const char *path)
{
    char *uri = g_filename_to_uri(path, NULL, NULL);
    if (uri) g_app_info_launch_default_for_uri(uri, NULL, NULL);
    g_free(uri);
}

/* The press only records what is under the pointer (and whether the expander
 * arrow already toggled the row); the release acts on it. */
/* F5 lists the folder again, as on Windows. */
static gboolean on_tree_key(GtkWidget *w, GdkEventKey *ev, gpointer data)
{
    (void)w;
    (void)data;
    if (ev->keyval != GDK_KEY_F5) return FALSE;
    tree_refresh();
    return TRUE;
}

static gboolean on_tree_press(GtkWidget *w, GdkEventButton *ev, gpointer data)
{
    (void)data;
    if (ev->button != 1) return FALSE;
    if (ev->type == GDK_2BUTTON_PRESS) g_tree_dbl = 1;
    if (ev->type != GDK_BUTTON_PRESS) return FALSE;
    g_free(g_tree_press);
    g_tree_press = NULL;
    GtkTreePath *tp = NULL;
    if (gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(w), (int)ev->x, (int)ev->y, &tp, NULL, NULL, NULL)) {
        int dir, md;
        tree_row_info(tp, &g_tree_press, &dir, &md);
        g_tree_press_exp = gtk_tree_view_row_expanded(GTK_TREE_VIEW(w), tp);
        gtk_tree_path_free(tp);
    }
    return FALSE;
}

static gboolean on_tree_release(GtkWidget *w, GdkEventButton *ev, gpointer data)
{
    (void)data;
    if (ev->button != 1 || (ev->state & (GDK_SHIFT_MASK | GDK_CONTROL_MASK))) return FALSE;
    if (g_tree_dbl) { /* second click of a double click: row-activated handles it */
        g_tree_dbl = 0;
        return FALSE;
    }
    GtkTreePath *tp = NULL;
    if (!gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(w), (int)ev->x, (int)ev->y, &tp, NULL, NULL, NULL)) return FALSE;
    char *path;
    int dir, md;
    tree_row_info(tp, &path, &dir, &md);
    if (path && g_tree_press && strcmp(path, g_tree_press) == 0) {
        if (dir) {
            if (gtk_tree_view_row_expanded(GTK_TREE_VIEW(w), tp) == g_tree_press_exp) tree_toggle_row(tp);
        } else if (md) {
            open_path(path);
        }
    }
    g_free(path);
    gtk_tree_path_free(tp);
    return FALSE;
}

static void on_tree_activated(GtkTreeView *v, GtkTreePath *tp, GtkTreeViewColumn *col, gpointer data)
{
    (void)v;
    (void)col;
    (void)data;
    char *path;
    int dir, md;
    tree_row_info(tp, &path, &dir, &md);
    if (path) {
        if (dir) {
            if (!g_tree_dbl) tree_toggle_row(tp); /* Enter; a double click already toggled on release */
        } else if (md) {
            open_path(path);
        } else {
            tree_launch(path);
        }
    }
    g_free(path);
}

static void tree_cell_data(GtkTreeViewColumn *col, GtkCellRenderer *r, GtkTreeModel *m, GtkTreeIter *it, gpointer data)
{
    (void)col;
    (void)data;
    gboolean dir = FALSE, md = FALSE;
    char *path = NULL;
    gtk_tree_model_get(m, it, TC_DIR, &dir, TC_MD, &md, TC_PATH, &path, -1);
    doc *d = current_doc();
    int active = path && d && d->path && strcmp(path, d->path) == 0; /* the open document is bold */
    g_object_set(r, "foreground", dir || md ? pal()->fg : pal()->muted, "weight",
                 active ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_NORMAL, NULL);
    g_free(path);
}

static void on_tree_menu(GtkMenuItem *item, gpointer data)
{
    (void)item;
    int which = GPOINTER_TO_INT(data);
    if (which == 0) { /* Open Folder... */
        GtkFileChooserNative *dlg = gtk_file_chooser_native_new("Open Folder", GTK_WINDOW(g_win),
                                                                GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER, "_Open", "_Cancel");
        if (g_tree_cur) gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(dlg), g_tree_cur);
        if (gtk_native_dialog_run(GTK_NATIVE_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
            char *dir = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dlg));
            if (dir) {
                g_free(g_tree_root);
                g_tree_root = dir;
                tree_sync(NULL);
                settings_save();
            }
        }
        g_object_unref(dlg);
    } else if (which == 1) { /* Follow Open File */
        g_free(g_tree_root);
        g_tree_root = NULL;
        tree_sync(NULL);
        settings_save();
    } else if (which == 2) {
        tree_refresh();
    } else if (which == 3 && g_tree_cur) {
        tree_launch(g_tree_cur);
    }
}

static void on_tree_head(GtkButton *b, gpointer data)
{
    (void)data;
    gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(g_tree_follow), !(g_tree_root && *g_tree_root));
    gtk_widget_show_all(g_tree_menu);
    gtk_menu_popup_at_widget(GTK_MENU(g_tree_menu), GTK_WIDGET(b), GDK_GRAVITY_SOUTH_WEST, GDK_GRAVITY_NORTH_WEST, NULL);
}

static GtkWidget *tree_menu_item(GtkWidget *menu, GtkWidget *item, int which)
{
    g_signal_connect(item, "activate", G_CALLBACK(on_tree_menu), GINT_TO_POINTER(which));
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
    return item;
}

static GtkWidget *build_sidebar(void)
{
    g_side = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(g_side), "domdly-side");
    gtk_widget_set_size_request(g_side, TREE_MIN_WIDTH, -1);
    gtk_widget_set_no_show_all(g_side, TRUE);

    GtkWidget *sw_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_set_homogeneous(GTK_BOX(sw_row), TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(sw_row), "linked");
    gtk_style_context_add_class(gtk_widget_get_style_context(sw_row), "domdly-sideswitch");
    g_side_btn_files = gtk_toggle_button_new_with_label("Files");
    g_side_btn_outline = gtk_toggle_button_new_with_label("Outline");
    gtk_widget_set_tooltip_text(g_side_btn_files, "Files of the folder (Ctrl+Shift+B)");
    gtk_widget_set_tooltip_text(g_side_btn_outline, "Headings of this document (Ctrl+Shift+O)");
    GtkWidget *side_btns[2] = {g_side_btn_files, g_side_btn_outline};
    for (int i = 0; i < 2; i++) {
        gtk_style_context_add_class(gtk_widget_get_style_context(side_btns[i]), "domdly-seg");
        gtk_widget_set_focus_on_click(side_btns[i], FALSE);
        g_signal_connect(side_btns[i], "toggled", G_CALLBACK(on_side_toggled), NULL);
        gtk_box_pack_start(GTK_BOX(sw_row), side_btns[i], TRUE, TRUE, 0);
    }
    g_side_switching = 1; /* no settings_save() before the session is restored */
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(side_btns[g_side_mode == SIDE_OUTLINE]), TRUE);
    g_side_switching = 0;
    gtk_box_pack_start(GTK_BOX(g_side), sw_row, FALSE, FALSE, 0);
    GtkWidget *files = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

    g_tree_head = gtk_button_new_with_label("Files");
    gtk_button_set_relief(GTK_BUTTON(g_tree_head), GTK_RELIEF_NONE);
    gtk_style_context_add_class(gtk_widget_get_style_context(g_tree_head), "domdly-sidehead");
    g_signal_connect(g_tree_head, "clicked", G_CALLBACK(on_tree_head), NULL);
    gtk_box_pack_start(GTK_BOX(files), g_tree_head, FALSE, FALSE, 0);

    g_tree_menu = gtk_menu_new();
    tree_menu_item(g_tree_menu, gtk_menu_item_new_with_label("Open Folder..."), 0);
    g_tree_follow = tree_menu_item(g_tree_menu, gtk_check_menu_item_new_with_label("Follow Open File"), 1);
    tree_menu_item(g_tree_menu, gtk_menu_item_new_with_label("Refresh"), 2);
    tree_menu_item(g_tree_menu, gtk_menu_item_new_with_label("Show in File Manager"), 3);
    gtk_menu_attach_to_widget(GTK_MENU(g_tree_menu), g_tree_head, NULL);

    g_tree_store = gtk_tree_store_new(TC_N, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_BOOLEAN, G_TYPE_BOOLEAN);
    g_tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(g_tree_store));
    gtk_style_context_add_class(gtk_widget_get_style_context(g_tree), "domdly-tree");
    gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(g_tree), FALSE);
    gtk_tree_view_set_enable_search(GTK_TREE_VIEW(g_tree), FALSE);
    GtkCellRenderer *r = gtk_cell_renderer_text_new();
    g_object_set(r, "ellipsize", PANGO_ELLIPSIZE_END, "ypad", 1, NULL);
    GtkTreeViewColumn *col = gtk_tree_view_column_new_with_attributes("Name", r, "text", TC_NAME, NULL);
    gtk_tree_view_column_set_expand(col, TRUE);
    gtk_tree_view_column_set_cell_data_func(col, r, tree_cell_data, NULL, NULL);
    gtk_tree_view_append_column(GTK_TREE_VIEW(g_tree), col);
    g_signal_connect(g_tree, "test-expand-row", G_CALLBACK(on_tree_test_expand), NULL);
    g_signal_connect(g_tree, "button-press-event", G_CALLBACK(on_tree_press), NULL);
    g_signal_connect(g_tree, "button-release-event", G_CALLBACK(on_tree_release), NULL);
    g_signal_connect(g_tree, "row-activated", G_CALLBACK(on_tree_activated), NULL);
    g_signal_connect(g_tree, "key-press-event", G_CALLBACK(on_tree_key), NULL);

    GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(sw), g_tree);
    GtkWidget *hint = gtk_label_new("Open a file or choose a folder");
    gtk_style_context_add_class(gtk_widget_get_style_context(hint), "dim-label");
    gtk_label_set_line_wrap(GTK_LABEL(hint), TRUE);
    gtk_widget_set_margin_start(hint, 12);
    gtk_widget_set_margin_end(hint, 12);
    gtk_widget_set_margin_top(hint, 12);
    gtk_widget_set_halign(hint, GTK_ALIGN_START);
    gtk_widget_set_valign(hint, GTK_ALIGN_START);
    g_tree_stack = gtk_stack_new();
    gtk_stack_add_named(GTK_STACK(g_tree_stack), sw, "tree");
    gtk_stack_add_named(GTK_STACK(g_tree_stack), hint, "hint");
    gtk_box_pack_start(GTK_BOX(files), g_tree_stack, TRUE, TRUE, 0);

    g_outline_lines = g_array_new(FALSE, FALSE, sizeof(int));
    g_outline = gtk_list_box_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(g_outline), "domdly-outline");
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(g_outline), GTK_SELECTION_SINGLE);
    gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(g_outline), TRUE);
    g_signal_connect(g_outline, "row-activated", G_CALLBACK(on_outline_row), NULL);
    GtkWidget *osw = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(osw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(osw), g_outline);
    GtkWidget *ohint = gtk_label_new("No headings yet. Lines that start with # show up here.");
    gtk_style_context_add_class(gtk_widget_get_style_context(ohint), "dim-label");
    gtk_label_set_line_wrap(GTK_LABEL(ohint), TRUE);
    gtk_label_set_xalign(GTK_LABEL(ohint), 0);
    gtk_widget_set_margin_start(ohint, 12);
    gtk_widget_set_margin_end(ohint, 12);
    gtk_widget_set_margin_top(ohint, 12);
    gtk_widget_set_valign(ohint, GTK_ALIGN_START);
    g_outline_stack = gtk_stack_new();
    gtk_stack_add_named(GTK_STACK(g_outline_stack), osw, "list");
    gtk_stack_add_named(GTK_STACK(g_outline_stack), ohint, "hint");

    g_side_stack = gtk_stack_new();
    gtk_stack_add_named(GTK_STACK(g_side_stack), files, "files");
    gtk_stack_add_named(GTK_STACK(g_side_stack), g_outline_stack, "outline");
    gtk_box_pack_start(GTK_BOX(g_side), g_side_stack, TRUE, TRUE, 0);
    return g_side;
}

/* Sidebar button: a panel outline with a left column (filled while open). */
static gboolean draw_tree_icon(GtkWidget *w, cairo_t *cr, gpointer data)
{
    (void)data;
    GtkStyleContext *sc = gtk_widget_get_style_context(w);
    GdkRGBA fg;
    gtk_style_context_get_color(sc, gtk_style_context_get_state(sc), &fg);
    gdk_cairo_set_source_rgba(cr, &fg);
    double cx = gtk_widget_get_allocated_width(w) / 2.0, cy = gtk_widget_get_allocated_height(w) / 2.0;
    double x0 = cx - 8, y0 = cy - 6.5, bw = 16, bh = 13, col = 5.5;
    cairo_set_line_width(cr, 1.6);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_rectangle(cr, x0, y0, bw, bh);
    cairo_stroke(cr);
    if (g_tree_open) {
        cairo_set_source_rgba(cr, fg.red, fg.green, fg.blue, 0.45);
        cairo_rectangle(cr, x0, y0, col, bh);
        cairo_fill(cr);
        gdk_cairo_set_source_rgba(cr, &fg);
    }
    cairo_move_to(cr, x0 + col, y0);
    cairo_line_to(cr, x0 + col, y0 + bh);
    cairo_stroke(cr);
    return TRUE;
}

/* ---- theme button: sun, half sun and half moon, moon (drawn with cairo) --- */

static gboolean draw_theme(GtkWidget *w, cairo_t *cr, gpointer data)
{
    (void)data;
    GtkStyleContext *sc = gtk_widget_get_style_context(w);
    GdkRGBA fg;
    gtk_style_context_get_color(sc, gtk_style_context_get_state(sc), &fg);
    gdk_cairo_set_source_rgba(cr, &fg);
    double cx = gtk_widget_get_allocated_width(w) / 2.0, cy = gtk_widget_get_allocated_height(w) / 2.0, s = 18;
    int kind = g_theme == THEME_NIGHT ? 2 : is_dark() ? 1 : 0;
    cairo_set_line_width(cr, 1.6);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    if (kind == 0) { /* sun */
        cairo_arc(cr, cx, cy, s * 0.22, 0, 2 * G_PI);
        cairo_fill(cr);
        for (int i = 0; i < 8; i++) {
            double a = i * G_PI / 4;
            cairo_move_to(cr, cx + cos(a) * s * 0.36, cy + sin(a) * s * 0.36);
            cairo_line_to(cr, cx + cos(a) * s * 0.47, cy + sin(a) * s * 0.47);
        }
        cairo_stroke(cr);
    } else if (kind == 1) { /* half sun, half moon */
        cairo_arc(cr, cx - 1, cy, s * 0.25, G_PI / 2, 3 * G_PI / 2);
        cairo_close_path(cr);
        cairo_fill(cr);
        for (int i = 0; i < 3; i++) {
            double a = G_PI * (0.75 + 0.25 * i);
            cairo_move_to(cr, cx - 1 + cos(a) * s * 0.36, cy + sin(a) * s * 0.36);
            cairo_line_to(cr, cx - 1 + cos(a) * s * 0.47, cy + sin(a) * s * 0.47);
        }
        cairo_stroke(cr);
        cairo_set_line_width(cr, s * 0.14);
        cairo_arc(cr, cx + 1, cy, s * 0.29, -G_PI / 2, G_PI / 2);
        cairo_stroke(cr);
    } else { /* moon */
        cairo_push_group(cr);
        cairo_arc(cr, cx, cy, s * 0.42, 0, 2 * G_PI);
        cairo_fill(cr);
        cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
        cairo_arc(cr, cx + s * 0.22, cy - s * 0.18, s * 0.34, 0, 2 * G_PI);
        cairo_fill(cr);
        cairo_pop_group_to_source(cr);
        cairo_paint(cr);
    }
    return TRUE;
}

/* View > Syntax Coloring. */
static void on_syntax_state(GSimpleAction *a, GVariant *v, gpointer data)
{
    (void)data;
    g_syntax = g_variant_get_boolean(v);
    g_simple_action_set_state(a, v);
    int n = gtk_notebook_get_n_pages(GTK_NOTEBOOK(g_notebook));
    for (int i = 0; i < n; i++) {
        doc *d = nth_doc(i);
        if (!d) continue;
        hl_cancel(d);
        hl_paint(d, !g_syntax);
    }
    settings_save();
}

static void refresh_all(void)
{
    apply_css();
    int n = gtk_notebook_get_n_pages(GTK_NOTEBOOK(g_notebook));
    for (int i = 0; i < n; i++) {
        doc *d = nth_doc(i);
        if (!d) continue;
        hl_set_theme(d->ebuf, hl_colors()); /* the tags take the new colours, nothing is re-colored */
        d->read_stale = 1;
        if (g_view == VIEW_READ && d == current_doc()) render_read(d);
    }
    gtk_widget_queue_draw(g_theme_btn);
    if (g_tree) gtk_widget_queue_draw(g_tree);
    if (g_tree_icon) gtk_widget_queue_draw(g_tree_icon);
    update_status();
}

static void set_theme(int t)
{
    g_theme = t;
    const char *tip = t == THEME_NIGHT ? "Night theme; click for Light (Ctrl+Shift+L)"
                      : is_dark()      ? "Dark navy theme; click for Night (Ctrl+Shift+L)"
                                       : "Light theme; click for Dark navy (Ctrl+Shift+L)";
    gtk_widget_set_tooltip_text(g_theme_btn, tip);
    refresh_all();
    settings_save();
}

static void next_theme(void) { set_theme(g_theme == THEME_NIGHT ? THEME_LIGHT : is_dark() ? THEME_NIGHT : THEME_DARK); }

static void set_zoom(int z)
{
    g_zoom = z < 50 ? 50 : z > 300 ? 300 : z;
    refresh_all();
    settings_save();
}

/* ---- find ------------------------------------------------------------------- */

static void find_next(void)
{
    doc *d = current_doc();
    const char *what = gtk_entry_get_text(GTK_ENTRY(g_search_entry));
    if (!d || !*what) return;
    GtkTextBuffer *b = g_view == VIEW_READ ? d->rbuf : d->ebuf;
    GtkTextView *v = GTK_TEXT_VIEW(g_view == VIEW_READ ? d->read : d->edit);
    GtkTextIter from, ms, me;
    gtk_text_buffer_get_selection_bounds(b, NULL, &from);
    if (!gtk_text_iter_forward_search(&from, what, GTK_TEXT_SEARCH_CASE_INSENSITIVE, &ms, &me, NULL)) {
        gtk_text_buffer_get_start_iter(b, &from);
        if (!gtk_text_iter_forward_search(&from, what, GTK_TEXT_SEARCH_CASE_INSENSITIVE, &ms, &me, NULL)) return;
    }
    gtk_text_buffer_select_range(b, &ms, &me);
    gtk_text_view_scroll_to_iter(v, &ms, 0.1, FALSE, 0, 0);
}

/* ---- update check (manual only; never downloads or runs anything) --------------- */

typedef struct update_result {
    int status;     /* HTTP status, 0 on any transport failure */
    char *tag;      /* tag_name value, may be NULL */
    char *url;      /* html_url value, may be NULL */
} update_result;

static int g_update_busy;

static void open_uri(const char *uri)
{
    GError *err = NULL;
    gtk_show_uri_on_window(GTK_WINDOW(g_win), uri, GDK_CURRENT_TIME, &err);
    if (err) g_error_free(err);
}

/* Find the string value of "key" in a raw buffer. Returns a newly allocated string or NULL. */
static char *json_string_value(const char *buf, const char *key)
{
    char *pat = g_strdup_printf("\"%s\"", key);
    const char *p = strstr(buf, pat);
    g_free(pat);
    if (!p) return NULL;
    p += strlen(key) + 2;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return NULL;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != '"') return NULL;
    p++;
    const char *e = p;
    while (*e && *e != '"') {
        if (*e == '\\' && e[1]) e++;
        e++;
    }
    if (*e != '"' || e - p > 512) return NULL;
    return g_strndup(p, (gsize)(e - p));
}

static void update_result_free(gpointer p)
{
    update_result *r = p;
    g_free(r->tag);
    g_free(r->url);
    g_free(r);
}

static void update_thread(GTask *task, gpointer src, gpointer data, GCancellable *cancel)
{
    (void)src;
    (void)data;
    (void)cancel;
    update_result *res = g_new0(update_result, 1);
    GSocketClient *client = g_socket_client_new();
    g_socket_client_set_tls(client, TRUE);
    g_socket_client_set_timeout(client, 15);
    GError *err = NULL;
    GSocketConnection *conn = g_socket_client_connect_to_host(client, "api.github.com", 443, NULL, &err);
    if (conn) {
        char *req = g_strdup_printf("GET /repos/dogukansahil/Domdly/releases/latest HTTP/1.1\r\n"
                                    "Host: api.github.com\r\nUser-Agent: Domdly/%s\r\n"
                                    "Accept: application/vnd.github+json\r\nConnection: close\r\n\r\n",
                                    DOMDLY_VERSION_STR);
        GOutputStream *out = g_io_stream_get_output_stream(G_IO_STREAM(conn));
        GInputStream *in = g_io_stream_get_input_stream(G_IO_STREAM(conn));
        gboolean ok = g_output_stream_write_all(out, req, strlen(req), NULL, NULL, NULL);
        g_free(req);
        GString *resp = g_string_new(NULL);
        if (ok) {
            char chunk[4096];
            while (resp->len < 1024 * 1024) {
                gssize n = g_input_stream_read(in, chunk, sizeof chunk, NULL, NULL);
                if (n <= 0) break;
                g_string_append_len(resp, chunk, n);
            }
        }
        if (resp->len > 12 && !strncmp(resp->str, "HTTP/1.", 7)) {
            res->status = atoi(resp->str + 9);
            const char *body = strstr(resp->str, "\r\n\r\n");
            if (res->status == 200 && body) {
                res->tag = json_string_value(body, "tag_name");
                res->url = json_string_value(body, "html_url");
            }
        }
        g_string_free(resp, TRUE);
        g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
        g_object_unref(conn);
    }
    if (err) g_error_free(err);
    g_object_unref(client);
    g_task_return_pointer(task, res, update_result_free);
}

/* Parse "X.Y.Z" (optional leading v); returns 1 on success. */
static int parse_version(const char *s, int v[3])
{
    if (*s == 'v' || *s == 'V') s++;
    return sscanf(s, "%d.%d.%d", &v[0], &v[1], &v[2]) == 3;
}

static void update_done(GObject *src, GAsyncResult *ar, gpointer data)
{
    (void)src;
    (void)data;
    update_result *r = g_task_propagate_pointer(G_TASK(ar), NULL);
    g_update_busy = 0;
    if (!r) return;
    int cur[3] = {DOMDLY_VERSION_MAJOR, DOMDLY_VERSION_MINOR, DOMDLY_VERSION_PATCH}, nv[3] = {0, 0, 0};
    const char *msg = NULL;
    char *text = NULL;
    const char *b1 = NULL, *b2 = NULL;
    int kind;                                    /* 0 = newer, 1 = current, 2 = no release, 3 = failure */
    if (r->status == 404) {
        kind = 2;
    } else if (r->status == 200 && r->tag && parse_version(r->tag, nv)) {
        kind = (nv[0] > cur[0] || (nv[0] == cur[0] && (nv[1] > cur[1] || (nv[1] == cur[1] && nv[2] > cur[2])))) ? 0 : 1;
    } else {
        kind = 3;
    }
    if (kind == 0) {
        text = g_strdup_printf("Domdly %d.%d.%d is available. You have %s.", nv[0], nv[1], nv[2], DOMDLY_VERSION_STR);
        b1 = "Open Download Page";
        b2 = "Later";
    } else if (kind == 1) {
        text = g_strdup_printf("You have the latest version (%s).", DOMDLY_VERSION_STR);
    } else if (kind == 2) {
        msg = "No release has been published on GitHub yet.";
    } else {
        msg = "Could not reach GitHub.";
        b1 = "Open Releases Page";
        b2 = "Close";
    }
    GtkWidget *dlg = gtk_message_dialog_new(GTK_WINDOW(g_win), GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
                                            kind == 3 ? GTK_MESSAGE_WARNING : GTK_MESSAGE_INFO,
                                            b1 ? GTK_BUTTONS_NONE : GTK_BUTTONS_OK, "%s", text ? text : msg);
    gtk_window_set_title(GTK_WINDOW(dlg), "Check for Updates");
    if (b1) {
        gtk_dialog_add_button(GTK_DIALOG(dlg), b2, GTK_RESPONSE_CLOSE);
        gtk_dialog_add_button(GTK_DIALOG(dlg), b1, GTK_RESPONSE_ACCEPT);
        gtk_dialog_set_default_response(GTK_DIALOG(dlg), GTK_RESPONSE_ACCEPT);
    }
    if (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
        static const char prefix[] = "https://github.com/dogukansahil/Domdly/";
        if (kind == 0 && r->url && g_str_has_prefix(r->url, prefix)) open_uri(r->url);
        else open_uri(DOMDLY_URL_STR "/releases");
    }
    gtk_widget_destroy(dlg);
    g_free(text);
    update_result_free(r);
}

static void check_for_updates(void)
{
    if (g_update_busy) return;
    g_update_busy = 1;
    GTask *task = g_task_new(NULL, NULL, update_done, NULL);
    g_task_run_in_thread(task, update_thread);
    g_object_unref(task);
}

static gboolean on_ver_click(GtkWidget *w, GdkEventButton *ev, gpointer data)
{
    (void)w;
    (void)data;
    if (ev->button == 1) open_uri(DOMDLY_URL_STR);
    return TRUE;
}

static gboolean on_ver_cross(GtkWidget *w, GdkEventCrossing *ev, gpointer data)
{
    (void)data;
    GdkWindow *win = gtk_widget_get_window(w);
    if (!win) return FALSE;
    GdkCursor *c = ev->type == GDK_ENTER_NOTIFY ? gdk_cursor_new_from_name(gdk_window_get_display(win), "pointer") : NULL;
    gdk_window_set_cursor(win, c);
    if (c) g_object_unref(c);
    return FALSE;
}

/* ---- actions and shortcuts ---------------------------------------------------- */

static void act(GSimpleAction *a, GVariant *p, gpointer data)
{
    (void)p;
    (void)data;
    const char *name = g_action_get_name(G_ACTION(a));
    doc *d = current_doc();
    if (!strcmp(name, "new")) {
        new_tab();
        set_view(VIEW_EDIT);
    } else if (!strcmp(name, "open")) {
        GtkFileChooserNative *dlg = gtk_file_chooser_native_new("Open", GTK_WINDOW(g_win), GTK_FILE_CHOOSER_ACTION_OPEN,
                                                                "_Open", "_Cancel");
        gtk_file_chooser_set_select_multiple(GTK_FILE_CHOOSER(dlg), TRUE);
        GtkFileFilter *f = filter("Markdown (*.md)", "*.md");
        gtk_file_filter_add_pattern(f, "*.markdown");
        gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dlg), f);
        gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dlg), filter("All files", "*"));
        if (gtk_native_dialog_run(GTK_NATIVE_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
            GSList *files = gtk_file_chooser_get_filenames(GTK_FILE_CHOOSER(dlg));
            for (GSList *l = files; l; l = l->next) open_path(l->data);
            g_slist_free_full(files, g_free);
        }
        g_object_unref(dlg);
    } else if (!strcmp(name, "save")) {
        save_doc(d, 0);
    } else if (!strcmp(name, "saveas")) {
        save_doc(d, 1);
    } else if (!strcmp(name, "pdf")) {
        if (!d) return;
        GtkFileChooserNative *dlg = gtk_file_chooser_native_new("Export as PDF", GTK_WINDOW(g_win),
                                                                GTK_FILE_CHOOSER_ACTION_SAVE, "_Export", "_Cancel");
        gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(dlg), TRUE);
        char *nm = g_strdup(doc_name(d));
        char *dot = strrchr(nm, '.');
        if (dot) *dot = 0;
        char *pdf = g_strconcat(nm, ".pdf", NULL);
        gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(dlg), pdf);
        g_free(nm);
        g_free(pdf);
        if (gtk_native_dialog_run(GTK_NATIVE_DIALOG(dlg)) == GTK_RESPONSE_ACCEPT) {
            char *path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dlg));
            export_pdf(d, path);
            g_free(path);
        }
        g_object_unref(dlg);
    } else if (!strcmp(name, "table")) {
        table_picker(d, NULL, NULL, NULL);
    } else if (!strcmp(name, "moveup") || !strcmp(name, "movedown")) {
        if (d && g_view == VIEW_READ) wys_move_block(d, name[4] == 'u' ? -1 : 1);
        else move_block(d, name[4] == 'u' ? -1 : 1);
    } else if (!strcmp(name, "print")) {
        print_doc(d);
    } else if (!strcmp(name, "outline")) { /* opens the sidebar on the outline; again closes it */
        if (g_tree_open && g_side_mode == SIDE_OUTLINE) {
            tree_set_open(0);
        } else {
            side_set_mode(SIDE_OUTLINE);
            if (!g_tree_open) tree_set_open(1);
        }
    } else if (format_command(name)) {
    } else if (!strcmp(name, "fmtbar")) {
        fmt_bar_toggle();
    } else if (!strcmp(name, "reopen")) {
        reopen_closed();
    } else if (!strcmp(name, "close")) {
        if (d) close_tab(d);
    } else if (!strcmp(name, "nexttab") || !strcmp(name, "prevtab")) {
        int n = gtk_notebook_get_n_pages(GTK_NOTEBOOK(g_notebook)), c = gtk_notebook_get_current_page(GTK_NOTEBOOK(g_notebook));
        gtk_notebook_set_current_page(GTK_NOTEBOOK(g_notebook), (c + (name[0] == 'n' ? 1 : n - 1)) % n);
    } else if (!strcmp(name, "toggle")) {
        set_view(g_view == VIEW_READ ? VIEW_EDIT : VIEW_READ);
    } else if (!strcmp(name, "theme")) {
        next_theme();
    } else if (!strcmp(name, "zoomin")) {
        set_zoom(g_zoom + 10);
    } else if (!strcmp(name, "zoomout")) {
        set_zoom(g_zoom - 10);
    } else if (!strcmp(name, "zoomreset")) {
        set_zoom(100);
    } else if (!strcmp(name, "undo") || !strcmp(name, "redo")) {
        if (d && g_view == VIEW_EDIT) undo_redo(d, name[0] == 'r');
        else if (d) wys_undo(d, name[0] == 'r');
    } else if (!strcmp(name, "find")) {
        gtk_search_bar_set_search_mode(GTK_SEARCH_BAR(g_search_bar), TRUE);
        gtk_widget_grab_focus(g_search_entry);
    } else if (!strcmp(name, "findnext")) {
        find_next();
    } else if (!strcmp(name, "about")) {
        GdkPixbuf *logo = g_object_get_data(G_OBJECT(g_win), "logo");
        gtk_show_about_dialog(GTK_WINDOW(g_win), "program-name", "Domdly", "version", DOMDLY_VERSION_STR, "comments",
                              "A small, fast Markdown reader and editor written in plain C.", "website",
                              DOMDLY_URL_STR, "copyright", DOMDLY_COPYRIGHT, "license-type", GTK_LICENSE_GPL_3_0_ONLY,
                              "logo", logo, NULL);
    } else if (!strcmp(name, "update")) {
        check_for_updates();
    } else if (!strcmp(name, "quit")) {
        gtk_window_close(GTK_WINDOW(g_win));
    }
}

static void add_action(const char *name, const char *accel1, const char *accel2)
{
    GSimpleAction *a = g_simple_action_new(name, NULL);
    g_signal_connect(a, "activate", G_CALLBACK(act), NULL);
    g_action_map_add_action(G_ACTION_MAP(g_app), G_ACTION(a));
    g_object_unref(a);
    char full[64];
    g_snprintf(full, sizeof full, "app.%s", name);
    const char *accels[3] = {accel1, accel2, NULL};
    if (accel1) gtk_application_set_accels_for_action(g_app, full, accels);
}

static void on_switch_page(GtkNotebook *nb, GtkWidget *page, guint n, gpointer data)
{
    (void)nb;
    (void)n;
    (void)data;
    doc *d = (doc *)g_object_get_data(G_OBJECT(page), "doc");
    if (!d) return;
    slash_close();
    wys_flush_all(); /* typing in the tab that was left goes into its source */
    show_view(d, g_view);
    update_title(d);
    update_status();
    tree_sync(d);
    outline_rebuild();
    if (d->disk_conflict) g_idle_add(disk_ask_idle, NULL); /* its file changed while it was in the background */
}

static gboolean on_scroll(GtkWidget *w, GdkEventScroll *ev, gpointer data)
{
    (void)w;
    (void)data;
    if (!(ev->state & GDK_CONTROL_MASK)) return FALSE;
    double dy = 0;
    if (ev->direction == GDK_SCROLL_UP) dy = -1;
    else if (ev->direction == GDK_SCROLL_DOWN) dy = 1;
    else if (ev->direction == GDK_SCROLL_SMOOTH) gdk_event_get_scroll_deltas((GdkEvent *)ev, NULL, &dy);
    if (dy < 0) set_zoom(g_zoom + 10);
    else if (dy > 0) set_zoom(g_zoom - 10);
    return TRUE;
}

static gboolean on_delete(GtkWidget *w, GdkEvent *e, gpointer data)
{
    (void)w;
    (void)e;
    (void)data;
    int n = gtk_notebook_get_n_pages(GTK_NOTEBOOK(g_notebook));
    for (int i = 0; i < n; i++) {
        doc *d = nth_doc(i);
        if (d && gtk_text_buffer_get_modified(d->ebuf)) {
            gtk_notebook_set_current_page(GTK_NOTEBOOK(g_notebook), i);
            if (!confirm_close(d)) return TRUE;
        }
    }
    /* a normal exit: every document was saved or discarded on purpose */
    for (int i = 0; i < n; i++) {
        doc *d = nth_doc(i);
        if (!d) continue;
        recovery_remove(d);
        autosave_cancel(d);
    }
    settings_save();
    return FALSE;
}

static GdkPixbuf *make_logo(int size)
{
    GdkPixbuf *pb = gdk_pixbuf_new(GDK_COLORSPACE_RGB, TRUE, 8, size, size);
    guchar *px = gdk_pixbuf_get_pixels(pb);
    int stride = gdk_pixbuf_get_rowstride(pb);
    const int ss = 4;
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            double bg = 0, fg = 0;
            for (int sy = 0; sy < ss; sy++)
                for (int sx = 0; sx < ss; sx++) {
                    double u = (x + (sx + 0.5) / ss) / size, v = (y + (sy + 0.5) / ss) / size;
                    if (sd_round_rect(u, v, 0.5, 0.5, 0.47, 0.47, icon_radius) <= 0) {
                        bg += 1;
                        if (in_mark(u, v)) fg += 1;
                    }
                }
            bg /= ss * ss;
            fg /= ss * ss;
            double t = (double)y / (size - 1), k = bg > 0 ? fg / bg : 0;
            guchar *p = px + y * stride + x * 4;
            for (int ch = 0; ch < 3; ch++) {
                double c = icon_top[ch] + (icon_bottom[ch] - icon_top[ch]) * t;
                p[ch] = (guchar)((c * (1 - k) + k) * 255);
            }
            p[3] = (guchar)(bg * 255);
        }
    return pb;
}

static GtkWidget *bar_button(const char *label, const char *tip)
{
    GtkWidget *b = gtk_toggle_button_new_with_label(label);
    gtk_style_context_add_class(gtk_widget_get_style_context(b), "domdly-seg");
    gtk_widget_set_tooltip_text(b, tip);
    return b;
}

static void on_activate(GtkApplication *app, gpointer data);

static void build_window(GtkApplication *app)
{
    g_win = gtk_application_window_new(app);
    gtk_window_set_default_size(GTK_WINDOW(g_win), 1100, 780);
    GdkPixbuf *logo = make_logo(128);
    gtk_window_set_icon(GTK_WINDOW(g_win), logo);
    g_object_set_data_full(G_OBJECT(g_win), "logo", logo, g_object_unref);

    g_header = gtk_header_bar_new();
    gtk_header_bar_set_show_close_button(GTK_HEADER_BAR(g_header), TRUE);
    gtk_header_bar_set_title(GTK_HEADER_BAR(g_header), "Domdly");
    gtk_window_set_titlebar(GTK_WINDOW(g_win), g_header);

    GMenu *menu = g_menu_new();
    GMenu *s1 = g_menu_new(), *s2 = g_menu_new(), *s3 = g_menu_new();
    g_menu_append(s1, "New Tab", "app.new");
    g_menu_append(s1, "Open...", "app.open");
    g_menu_append(s1, "Save", "app.save");
    g_menu_append(s1, "Save As (Markdown, PDF, HTML)...", "app.saveas");
    g_menu_append(s1, "Export as PDF...", "app.pdf");
    g_menu_append(s1, "Print...", "app.print");
    g_menu_append(s1, "Auto Save", "app.autosave");
    g_menu_append(s1, "Close Tab", "app.close");
    g_menu_append(s1, "Reopen Closed Tab", "app.reopen");
    g_menu_append(s2, "Files Sidebar", "app.tree");
    g_menu_append(s2, "Outline", "app.outline");
    g_menu_append(s2, "Formatting Toolbar", "app.fmtbar");
    g_menu_append(s2, "Syntax Coloring", "app.syntax");
    g_menu_append(s2, "Switch Edit / Read", "app.toggle");
    g_menu_append(s2, "Find", "app.find");
    g_menu_append(s2, "Next Theme", "app.theme");
    g_menu_append(s2, "Zoom In", "app.zoomin");
    g_menu_append(s2, "Zoom Out", "app.zoomout");
    g_menu_append(s2, "Reset Zoom", "app.zoomreset");
    g_menu_append(s3, "About Domdly", "app.about");
    g_menu_append(s3, "Check for Updates...", "app.update");
    g_menu_append(s3, "Quit", "app.quit");
    g_menu_append_section(menu, NULL, G_MENU_MODEL(s1));
    g_menu_append_section(menu, NULL, G_MENU_MODEL(s2));
    g_menu_append_section(menu, NULL, G_MENU_MODEL(s3));
    GtkWidget *mb = gtk_menu_button_new();
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(mb), G_MENU_MODEL(menu));
    gtk_button_set_image(GTK_BUTTON(mb), gtk_image_new_from_icon_name("open-menu-symbolic", GTK_ICON_SIZE_BUTTON));
    gtk_widget_set_tooltip_text(mb, "Menu (F10)");
    gtk_header_bar_pack_start(GTK_HEADER_BAR(g_header), mb);
    GtkWidget *tb = gtk_button_new();
    g_tree_icon = gtk_drawing_area_new();
    gtk_widget_set_size_request(g_tree_icon, 22, 22);
    g_signal_connect(g_tree_icon, "draw", G_CALLBACK(draw_tree_icon), NULL);
    gtk_container_add(GTK_CONTAINER(tb), g_tree_icon);
    gtk_actionable_set_action_name(GTK_ACTIONABLE(tb), "app.tree");
    gtk_widget_set_tooltip_text(tb, "Files sidebar (Ctrl+Shift+B)");
    gtk_header_bar_pack_start(GTK_HEADER_BAR(g_header), tb);
    GtkWidget *save = gtk_button_new_with_label("Save as");
    gtk_actionable_set_action_name(GTK_ACTIONABLE(save), "app.saveas");
    gtk_widget_set_tooltip_text(save, "Save a copy as Markdown, PDF or HTML (Ctrl+Shift+S)");
    gtk_header_bar_pack_end(GTK_HEADER_BAR(g_header), save);

    /* small muted version link, left of "Save as" */
    GtkWidget *ver_box = gtk_event_box_new();
    gtk_event_box_set_visible_window(GTK_EVENT_BOX(ver_box), FALSE);
    gtk_widget_add_events(ver_box, GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK | GDK_BUTTON_PRESS_MASK);
    GtkWidget *ver = gtk_label_new("v" DOMDLY_VERSION_STR);
    gtk_container_add(GTK_CONTAINER(ver_box), ver);
    GtkCssProvider *vp = gtk_css_provider_new();
    gtk_css_provider_load_from_data(vp, "label { font-size: 85%; opacity: 0.65; }", -1, NULL);
    gtk_style_context_add_provider(gtk_widget_get_style_context(ver), GTK_STYLE_PROVIDER(vp),
                                   GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(vp);
    gtk_widget_set_tooltip_text(ver_box, "Open Domdly on GitHub");
    g_signal_connect(ver_box, "button-press-event", G_CALLBACK(on_ver_click), NULL);
    g_signal_connect(ver_box, "enter-notify-event", G_CALLBACK(on_ver_cross), NULL);
    g_signal_connect(ver_box, "leave-notify-event", G_CALLBACK(on_ver_cross), NULL);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(g_header), ver_box);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    g_search_bar = gtk_search_bar_new();
    g_search_entry = gtk_search_entry_new();
    gtk_container_add(GTK_CONTAINER(g_search_bar), g_search_entry);
    gtk_search_bar_connect_entry(GTK_SEARCH_BAR(g_search_bar), GTK_ENTRY(g_search_entry));
    g_signal_connect_swapped(g_search_entry, "activate", G_CALLBACK(find_next), NULL);
    gtk_box_pack_start(GTK_BOX(box), g_search_bar, FALSE, FALSE, 0);

    g_notebook = gtk_notebook_new();
    gtk_notebook_set_scrollable(GTK_NOTEBOOK(g_notebook), TRUE);
    gtk_notebook_set_show_border(GTK_NOTEBOOK(g_notebook), FALSE);
    GtkWidget *plus = gtk_button_new_from_icon_name("list-add-symbolic", GTK_ICON_SIZE_MENU);
    gtk_button_set_relief(GTK_BUTTON(plus), GTK_RELIEF_NONE);
    gtk_actionable_set_action_name(GTK_ACTIONABLE(plus), "app.new");
    gtk_widget_set_tooltip_text(plus, "New tab (Ctrl+T)");
    gtk_widget_show(plus);
    gtk_notebook_set_action_widget(GTK_NOTEBOOK(g_notebook), plus, GTK_PACK_END);
    /* after GTK's own handler: only then is the new page the current one (title, status bar, outline) */
    g_signal_connect_after(g_notebook, "switch-page", G_CALLBACK(on_switch_page), NULL);
    gtk_box_pack_start(GTK_BOX(box), g_notebook, TRUE, TRUE, 0);

    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_style_context_add_class(gtk_widget_get_style_context(bar), "domdly-bar");
    g_path_label = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(g_path_label), 0);
    gtk_label_set_ellipsize(GTK_LABEL(g_path_label), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_max_width_chars(GTK_LABEL(g_path_label), 60);
    gtk_widget_show(g_path_label);
    g_path_btn = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(g_path_btn), GTK_RELIEF_NONE);
    gtk_container_add(GTK_CONTAINER(g_path_btn), g_path_label);
    gtk_widget_set_tooltip_text(g_path_btn, "Show this file in its folder");
    gtk_style_context_add_class(gtk_widget_get_style_context(g_path_btn), "dim-label");
    gtk_widget_set_no_show_all(g_path_btn, TRUE); /* shown only while the tab has a file */
    g_signal_connect(g_path_btn, "clicked", G_CALLBACK(on_path_clicked), NULL);
    gtk_box_pack_start(GTK_BOX(bar), g_path_btn, FALSE, TRUE, 0);
    g_status = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(g_status), 0);
    gtk_label_set_ellipsize(GTK_LABEL(g_status), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(g_status), "dim-label");
    gtk_box_pack_start(GTK_BOX(bar), g_status, TRUE, TRUE, 4);
    g_zoom_label = gtk_label_new("100%");
    gtk_widget_set_tooltip_text(g_zoom_label, "Zoom: Ctrl+Plus / Ctrl+Minus / Ctrl+0 (or Ctrl+wheel)");
    gtk_box_pack_start(GTK_BOX(bar), g_zoom_label, FALSE, FALSE, 4);
    GtkWidget *seg = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(seg), "linked");
    g_btn_edit = bar_button("Edit", "Edit the Markdown source (Ctrl+E)");
    g_btn_read = bar_button("Read", "Read the formatted document (Ctrl+E)");
    g_signal_connect(g_btn_edit, "toggled", G_CALLBACK(on_view_toggled), NULL);
    g_signal_connect(g_btn_read, "toggled", G_CALLBACK(on_view_toggled), NULL);
    gtk_box_pack_start(GTK_BOX(seg), g_btn_edit, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(seg), g_btn_read, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), seg, FALSE, FALSE, 4);
    g_theme_btn = gtk_button_new();
    GtkWidget *icon = gtk_drawing_area_new();
    gtk_widget_set_size_request(icon, 22, 22);
    g_signal_connect(icon, "draw", G_CALLBACK(draw_theme), NULL);
    gtk_container_add(GTK_CONTAINER(g_theme_btn), icon);
    gtk_button_set_relief(GTK_BUTTON(g_theme_btn), GTK_RELIEF_NONE);
    gtk_actionable_set_action_name(GTK_ACTIONABLE(g_theme_btn), "app.theme");
    gtk_box_pack_start(GTK_BOX(bar), g_theme_btn, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), bar, FALSE, FALSE, 0);

    g_paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_paned_pack1(GTK_PANED(g_paned), build_sidebar(), FALSE, FALSE);
    gtk_paned_pack2(GTK_PANED(g_paned), box, TRUE, TRUE);
    g_signal_connect(g_paned, "notify::position", G_CALLBACK(on_tree_pos), NULL);
    g_signal_connect(g_win, "notify::is-active", G_CALLBACK(on_win_active), NULL);
    gtk_container_add(GTK_CONTAINER(g_win), g_paned);
    accept_files(g_win);
    g_signal_connect(g_win, "delete-event", G_CALLBACK(on_delete), NULL);
    g_signal_connect(g_win, "scroll-event", G_CALLBACK(on_scroll), NULL);
    gtk_widget_add_events(g_win, GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
    gtk_widget_show_all(g_win);
}

static void on_startup(GApplication *app, gpointer data)
{
    (void)app;
    (void)data;
    g_css = gtk_css_provider_new();
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(g_css),
                                              GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    add_action("new", "<Primary>t", "<Primary>n");
    add_action("open", "<Primary>o", NULL);
    add_action("save", "<Primary>s", NULL);
    add_action("saveas", "<Primary><Shift>s", NULL);
    add_action("pdf", "<Primary><Shift>p", NULL);
    add_action("print", "<Primary>p", NULL);
    add_action("table", NULL, NULL);
    add_action("moveup", NULL, NULL); /* Alt+Up/Down are keys of the Edit view itself */
    add_action("movedown", NULL, NULL);
    add_action("outline", "<Primary><Shift>o", NULL);
    GSimpleAction *as = g_simple_action_new_stateful("autosave", NULL, g_variant_new_boolean(FALSE));
    g_signal_connect(as, "change-state", G_CALLBACK(on_autosave_state), NULL);
    g_action_map_add_action(G_ACTION_MAP(g_app), G_ACTION(as));
    g_object_unref(as);
    GSimpleAction *sy = g_simple_action_new_stateful("syntax", NULL, g_variant_new_boolean(TRUE));
    g_signal_connect(sy, "change-state", G_CALLBACK(on_syntax_state), NULL);
    g_action_map_add_action(G_ACTION_MAP(g_app), G_ACTION(sy));
    g_object_unref(sy);
    add_action("close", "<Primary>w", NULL);
    add_action("reopen", "<Primary><Shift>t", NULL);
    add_action("nexttab", "<Primary>Tab", "<Primary>Page_Down");
    add_action("prevtab", "<Primary><Shift>ISO_Left_Tab", "<Primary>Page_Up");
    add_action("toggle", "<Primary>e", NULL);
    GSimpleAction *ta = g_simple_action_new_stateful("tree", NULL, g_variant_new_boolean(FALSE));
    g_signal_connect(ta, "change-state", G_CALLBACK(on_tree_state), NULL);
    g_action_map_add_action(G_ACTION_MAP(g_app), G_ACTION(ta));
    g_object_unref(ta);
    const char *tree_accels[] = {"<Primary><Shift>b", NULL};
    gtk_application_set_accels_for_action(g_app, "app.tree", tree_accels);
    add_action("theme", "<Primary><Shift>l", NULL);
    add_action("bold", "<Primary>b", NULL);
    add_action("italic", "<Primary>i", NULL);
    add_action("strike", "<Primary><Shift>x", NULL);
    add_action("code", "<Primary>grave", NULL);
    add_action("link", "<Primary>k", NULL);
    add_action("h1", "<Primary>1", NULL);
    add_action("h2", "<Primary>2", NULL);
    add_action("h3", "<Primary>3", NULL);
    add_action("quote", "<Primary><Shift>q", NULL);
    add_action("bullet", NULL, NULL);
    add_action("numbered", NULL, NULL);
    add_action("task", NULL, NULL);
    add_action("codeblock", "<Primary><Shift>asciitilde", NULL);
    add_action("hr", NULL, NULL);
    add_action("fmtbar", NULL, NULL);
    add_action("zoomin", "<Primary>plus", "<Primary>equal");
    add_action("zoomout", "<Primary>minus", NULL);
    add_action("zoomreset", "<Primary>0", NULL);
    add_action("undo", "<Primary>z", NULL);
    add_action("redo", "<Primary>y", "<Primary><Shift>z");
    add_action("find", "<Primary>f", NULL);
    add_action("findnext", "F3", NULL);
    add_action("about", NULL, NULL);
    add_action("update", NULL, NULL);
    add_action("quit", "<Primary>q", NULL);

    g_settings_path = g_build_filename(g_get_user_config_dir(), "domdly", "settings.ini", NULL);
}

static void restore_or_blank(void)
{
    GKeyFile *k = g_key_file_new();
    int restored = 0;
    if (g_key_file_load_from_file(k, g_settings_path, G_KEY_FILE_NONE, NULL)) {
        g_view = g_key_file_get_integer(k, "view", "mode", NULL) == VIEW_READ ? VIEW_READ : VIEW_EDIT;
        g_theme = CLAMP(g_key_file_get_integer(k, "view", "theme", NULL), 0, 3);
        int z = g_key_file_get_integer(k, "view", "zoom", NULL);
        g_zoom = z >= 50 && z <= 300 ? z : 100;
        g_tree_open = g_key_file_get_boolean(k, "view", "tree_open", NULL);
        if (g_key_file_has_key(k, "view", "format_bar", NULL))
            g_fmt_bar = g_key_file_get_boolean(k, "view", "format_bar", NULL);
        int tw = g_key_file_get_integer(k, "view", "tree_width", NULL);
        g_tree_width = tw >= TREE_MIN_WIDTH && tw <= 1200 ? tw : 240;
        char *tr = g_key_file_get_string(k, "view", "tree_root", NULL);
        g_free(g_tree_root);
        g_tree_root = tr && *tr ? tr : NULL;
        if (!g_tree_root) g_free(tr);
        char *sm = g_key_file_get_string(k, "view", "side_mode", NULL);
        g_side_mode = sm && !strcmp(sm, "outline") ? SIDE_OUTLINE : SIDE_FILES;
        g_free(sm);
        g_autosave = g_key_file_get_boolean(k, "edit", "auto_save", NULL);
        if (g_key_file_has_key(k, "view", "syntax", NULL)) g_syntax = g_key_file_get_boolean(k, "view", "syntax", NULL);
        gsize n = 0;
        char **tabs = g_key_file_get_string_list(k, "session", "tabs", &n, NULL);
        int active = g_key_file_get_integer(k, "session", "active", NULL);
        for (gsize i = 0; tabs && i < n; i++)
            if (g_file_test(tabs[i], G_FILE_TEST_IS_REGULAR)) {
                open_path(tabs[i]);
                restored++;
            }
        if (restored && active >= 0 && active < restored) gtk_notebook_set_current_page(GTK_NOTEBOOK(g_notebook), active);
        g_strfreev(tabs);
    }
    g_key_file_free(k);
    int recovered = recovery_load(); /* after the session, so a document opens once */
    if (!restored && !recovered) new_tab();
    GAction *as = g_action_map_lookup_action(G_ACTION_MAP(g_app), "autosave");
    if (as) g_simple_action_set_state(G_SIMPLE_ACTION(as), g_variant_new_boolean(g_autosave));
    GAction *sy = g_action_map_lookup_action(G_ACTION_MAP(g_app), "syntax");
    if (sy) g_simple_action_set_state(G_SIMPLE_ACTION(sy), g_variant_new_boolean(g_syntax));
    g_side_switching = 1;
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g_side_btn_files), g_side_mode == SIDE_FILES);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g_side_btn_outline), g_side_mode == SIDE_OUTLINE);
    g_side_switching = 0;
    tree_set_open(g_tree_open);
    if (recovered) {
        char *msg = g_strdup_printf("Recovered %d unsaved document%s", recovered, recovered == 1 ? "" : "s");
        status_note(msg);
        g_free(msg);
    }
}

static void on_activate(GtkApplication *app, gpointer data)
{
    (void)data;
    if (g_win) {
        gtk_window_present(GTK_WINDOW(g_win));
        return;
    }
    build_window(app);
    restore_or_blank();
    set_theme(g_theme);
    set_view(g_view);
    update_title(current_doc()); /* the restored active tab, not the last one opened */
}

/* Files given on the command line, or by a second start: new tabs. */
static void on_open(GApplication *app, GFile **files, gint n, const gchar *hint, gpointer data)
{
    (void)hint;
    (void)data;
    if (!g_win) {
        build_window(GTK_APPLICATION(app));
        restore_or_blank();
        set_theme(g_theme);
    }
    for (int i = 0; i < n; i++) {
        char *path = g_file_get_path(files[i]);
        if (path) open_path(path);
        g_free(path);
    }
    set_view(g_view);
    update_title(current_doc());
    gtk_window_present(GTK_WINDOW(g_win));
}

int main(int argc, char **argv)
{
    /* domdly file.md --pdf out.pdf (or --html out.html): convert without a
       window */
    for (int i = 1; i + 1 < argc; i++)
        if (!strcmp(argv[i], "--pdf") || !strcmp(argv[i], "--html")) {
            const char *in = NULL;
            for (int j = 1; j < argc; j++)
                if (j != i && j != i + 1 && argv[j][0] != '-') in = argv[j];
            if (!in) return 2;
            char *data = NULL;
            if (!g_file_get_contents(in, &data, NULL, NULL)) return 1;
            doc d;
            memset(&d, 0, sizeof d);
            d.path = g_canonicalize_filename(in, NULL);
            if (argv[i][2] == 'h') { /* HTML needs no display */
                int ok = export_html_text(data, &d, argv[i + 1]);
                g_free(data);
                g_free(d.path);
                return ok ? 0 : 1;
            }
            gtk_init(&argc, &argv);
            d.ebuf = gtk_text_buffer_new(NULL);
            gtk_text_buffer_set_text(d.ebuf, data, -1);
            g_free(data);
            return export_pdf(&d, argv[i + 1]) ? 0 : 1;
        }
    g_set_prgname("domdly");
    g_set_application_name("Domdly");
    g_app = gtk_application_new("io.github.dogukansahil.Domdly", G_APPLICATION_HANDLES_OPEN);
    g_signal_connect(g_app, "startup", G_CALLBACK(on_startup), NULL);
    g_signal_connect(g_app, "activate", G_CALLBACK(on_activate), NULL);
    g_signal_connect(g_app, "open", G_CALLBACK(on_open), NULL);
    int status = g_application_run(G_APPLICATION(g_app), argc, argv);
    g_object_unref(g_app);
    return status;
}

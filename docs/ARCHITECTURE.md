# Domdly architecture

Domdly is split into a portable **core** and one **front end** per operating system. The core knows nothing about windows, files or fonts; the front ends know nothing about Markdown syntax.

```text
          Markdown text (UTF-8)
                   |
                   v
   +-------------------------------+
   | core/markdown.c   md_parse()  |   block pass, then inline pass
   +-------------------------------+
                   |  md_node tree
         +---------+----------+
         v                    v
 core/render_html.c    core/render_rtf.c
 (export, md2html,     (Windows preview,
  tests)                macOS later)
                              |
                              v
               platform/<os>/ front end
```

## Ground rules

1. **No third-party code.** Every line in this repository is original. A front end may only use what its operating system provides (Win32, AppKit, the desktop's native toolkit) plus the C standard library.
2. **The core is portable C99.** Files in `src/core/` must not include platform headers, must not do I/O and must build warning-free with `-std=c99 -Wall -Wextra -Wpedantic` on GCC and Clang and with `/W4` on MSVC.
3. **Front ends are thin.** Anything that could be shared (parsing, rendering, slugs, URL safety checks) belongs in the core.

## The core

| File | Purpose |
| --- | --- |
| `mdbuf.c/.h` | Growable byte buffer, allocation helpers (abort on out-of-memory) and a base64 encoder (`md_base64()`). |
| `markdown.c/.h` | The parser. `md_parse()` returns a tree of `md_node`. |
| `render_html.c/.h` | HTML body or complete page (`md_render_html_page`) with a built-in style sheet; local pictures embedded through a host callback (`md_render_html_page_ex`, see *Single-file HTML export*). |
| `render_rtf.c/.h` | RTF for rich text controls, with color themes and image hooks. |
| `md_html.c/.h` | Turns HTML inside a document into ordinary nodes (`md_expand_html()`), dropping scripts, styles, frames and forms, so viewers show it without a browser engine. |
| `md_write.c/.h` | Markdown writer: turns styled runs (bold, italic, code, links, line breaks) back into Markdown, escaping plain text so it stays plain. |
| `md_edit.c/.h` | Source editing shared by the front ends: new tables, row/column insertion and deletion, column alignment, finding the cell under the caret (`md_table_*`), and moving a block or list item past its neighbour (`md_move_block()`, Alt+Up/Down). |
| `html2md.c/.h` | HTML to Markdown for pasting from web pages, Word and Google Docs (`md_from_html()`), plus the fragment of the Windows `HTML Format` clipboard data (`md_cf_html_fragment()`). Inline text goes through `md_write_inline()`, so escaping matches the Read view. |
| `md_highlight.c/.h` | Syntax highlighting of the source for the Edit view (`md_highlight()`, `md_highlight_lines()`): spans of byte ranges with a kind (heading, emphasis, code, fence, quote and list markers, links, footnotes, front matter, HTML, table pipes...). One linear scan; about 5 ms for 1 MB in a release build. |

### Parsing

The parser runs in two passes.

1. **Blocks.** Tabs are expanded and line endings normalised. Lines are classified (heading, fence, quote, list item, table, HTML, paragraph...). Container blocks such as block quotes and list items *gather* their lines, strip their prefix and parse the result recursively. Line numbers are kept one-to-one, so every block node records the source line where it starts (`md_node.line`).
2. **Inlines.** Paragraphs, headings and table cells are parsed with the CommonMark delimiter-stack algorithm for emphasis, links and images. Link reference definitions are collected during the block pass, so references work wherever they are defined.

Before the block pass, YAML front matter (a `---` first line closed by `---` or `...`) becomes an `MD_FRONT_MATTER` node holding the raw YAML; `md_properties_parse()` turns its top-level `key: value` lines into display pairs (quotes removed, lists joined with commas) for a properties box.

Footnote definitions (`[^label]: text`, with indented continuation lines) are `MD_FOOTNOTE_DEF` container blocks that stay where they are written, so line numbers and block ranges work as for any block. In the inline pass `[^label]` becomes an `MD_FOOTNOTE_REF` when that label is defined (literal text otherwise). Notes are numbered by first reference, and the referenced definitions form a chain through `md_node.note` starting at the document node, which is the order the renderers show them in at the end of the document.

Nesting depth is limited (`MD_MAX_DEPTH`) so hostile input cannot exhaust the stack.

### Rendering

Both renderers walk the same tree. The RTF renderer works around the limits of rich text controls: code blocks, block quotes and horizontal rules are drawn as single-cell tables because cell borders and shading are widely supported while paragraph borders are not.

Front matter is metadata: the HTML export leaves it out, the RTF renderer shows it as a small muted two-column table (or leaves it out with `hide_front_matter`, for PDF). Footnotes follow the body: GitHub's `<section class="footnotes">` with back links in HTML; in RTF a thin rule and a numbered list in a smaller font, each definition one block with one marker. In RTF a reference is a superscript number written as a link to `MD_FOOTNOTE_LINK_PREFIX` plus the label, so the Read view's run reader gets the label back and `md_write_inline()` writes `[^label]` again.

#### Single-file HTML export

An exported page carries its style sheet and, with `md_html_options.read_image` set (`md_render_html_ex()`, `md_render_html_page_ex()`), its local pictures. For every image of the document, Markdown images and the `src` of `<img>` tags in inline and block HTML alike, `md_image_local_path()` decides whether it is local: a relative path (joined to `base_dir`, the document's folder), an absolute path (`/x`, `C:\x`, `\\server\share`) or a `file:` URL, with `%XX` escapes decoded. Web addresses, protocol-relative `//host/...` URLs, other schemes and `data:` URLs are never passed on, so the export never touches the network; a relative path in a document that was never saved stays as it is. The host's reader returns the file's bytes (or refuses), `md_image_mime()` recognises PNG, JPEG, GIF, WebP, BMP, ICO and SVG from the first bytes, and the picture is written as `data:<type>;base64,...` (`md_base64()` in `mdbuf.c`). A missing or unreadable file, a file of another type and a file larger than `MD_HTML_EMBED_MAX` (20 MB) keep their path. Embedded `data:` URLs are written by the renderer itself; a `data:` or `file:` URL written in the document still goes through `md_url_is_safe()`, which keeps rejecting SVG `data:` URLs and `file:` links. The renderer itself does no I/O: Windows reads with `CreateFileW` (UTF-8 paths turned into UTF-16), Linux with `g_file_get_contents()`, `md2html` with `fopen()` (relative to the input file's folder; `--no-embed` keeps paths). *Copy as HTML* keeps the paths as written: the clipboard is for pasting into another document, and embedded pictures could make it many megabytes long. Both apps also convert from the command line without a window: `--html out.html` next to `--pdf out.pdf`.

With `block_marker` set, the RTF renderer also writes one hidden private-use character at the start of every block and reports the block's source line. The host finds those characters in the rendered text to map positions in both directions; this is how Domdly keeps the same block on screen when switching between Edit and Read, and how a click in the Read view finds the block to edit.

### Editing in the Read view

The Read view is edited like a word processor. Every block marker comes with its node (`block_node`), and the parser records where each block ends (`md_node.end_line`), so the front end knows for every block its kind, its source lines and its line prefix (list marker, `>` of a quote, `#` of a heading). Typing happens in the formatted text itself; when the caret leaves a changed block (or after a short pause), the front end reads that block back run by run through the Text Object Model, turns the runs into Markdown with `md_write_inline()` and replaces only that block's lines in the editor. Blocks that were not touched keep their exact source. Structural edits (Enter, joining blocks, pasting, list and heading commands) are made in the source, and the view is rendered again with the caret put back at the same visible offset of the same block.

Blocks that cannot be written back faithfully (pictures, inline HTML) open as Markdown source instead: with `raw_line` set, the RTF renderer replaces the top-level blocks on source lines `raw_line` to `raw_end - 1` with their Markdown source (`raw_text`), framed by two tiny paragraphs that hold the hidden characters `MD_RTF_RAW_START` and `MD_RTF_RAW_END`. `md_block_span()` widens a line range to whole top-level blocks, so the region always covers complete blocks. The Windows front end lets the user type only between the two frame paragraphs, copies every change straight into the editor (the editor's text stays the only copy of the document) and re-renders when the caret leaves the block or a finished block can be formatted.

Images are handled by the host. With `image_placeholder` set, the RTF renderer asks the host about each image and writes a private-use placeholder character; the host later swaps those characters for real pictures. This keeps file access and image decoding out of the core.

## The Windows front end (`src/platform/win32/`)

| File | Purpose |
| --- | --- |
| `main.c` | Main window, Edit / Read views and switching, window chrome (header, status bar, icons drawn as anti-aliased signed distance shapes), menu, commands, find and replace, links, drag and drop. |
| `install.c` | Self-installer: Program Files copy, Start menu shortcut, *Installed apps* entry, *Open with* registration, uninstall. |
| `settings.c` | Per-user settings in `HKEY_CURRENT_USER\Software\Domdly`. |
| `olecb.c` | Minimal `IRichEditOleCallback`: the preview can host pictures; the Edit view takes and gives plain text only. |
| `util.c` | UTF-8/UTF-16 conversion, atomic file writes, text decoding. |
| `Domdly.rc`, `resource.h`, `Domdly.manifest` | Menus, shortcuts, version information, manifest. |

The Edit and Read views are two RichEdit controls (`msftedit.dll`, part of Windows) that occupy the same place; only one is visible. The Edit view runs in rich text mode only so that syntax coloring can be applied (plain text mode has one format for the whole control); its OLE callback lets plain text in and out only, so it still behaves as a plain text editor. Source lines are addressed through the Text Object Model, because RichEdit's own "lines" change with word wrap. The Read view is rendered when it is shown (or after a pause in typing while it is visible): the front end parses the text, renders RTF and streams it into the control; key presses are checked against the block structure before RichEdit sees them, so table cells, markers and spacing paragraphs cannot be damaged. Pictures are inserted through the Text Object Model (`ITextRange2::InsertImage`), which lets Windows decode PNG, JPEG, GIF and BMP.

Each tab owns its own editor control (so undo history and selection stay with the document); the Read view is shared and rendered for the active tab. A second Domdly process hands its files to the running window with `WM_COPYDATA`.

Syntax coloring of the Edit view uses the core's `md_highlight` on the visible lines plus a margin, about 150 ms after typing stops (and after scrolling, loading, switching tabs or themes). The colors are applied through the Text Object Model with undo suspended (`ITextDocument::Undo(tomSuspend)`), the modified flag saved and restored, redrawing frozen and the scroll position kept, so coloring never adds an undo step, marks the document changed or reaches the recovery copy. View > Syntax Coloring turns it off.

Spell checking (View > Spell Check) asks the Windows spell checker (`ISpellChecker`) about the words on screen and draws its own wavy underlines, because RichEdit does not draw them in a plain Win32 window. Text that is not prose is left out: addresses, paths and identifiers; in the Edit view code spans, fenced and indented code, link targets, HTML tags, footnote labels (`[^label]`) and the YAML front matter (found the way the parser finds it); in the Read view code (the monospaced font), hidden text and the front matter's properties box, or its YAML while it is open as Markdown source.

Files changed elsewhere (by another program, or by a sync tool such as Syncthing) are noticed by a worker thread that watches the folders of the open files (`FindFirstChangeNotification`, plus a look every two seconds that also covers network drives) and reports a file whose time or size changed and then held still for a moment; an atomic rename looks like any other change, and a file must be missing twice in a row to count as deleted. Each tab keeps the time, size and a 64-bit FNV hash of the file as last loaded or saved; Domdly's own saves update it, so they never come back as a change. A tab without unsaved changes is reloaded quietly: only the part that differs is replaced, as one undo step, so caret and scroll stay put. A tab with unsaved changes asks (Reload from disk / Keep my version) when it is active. Save and Auto Save compare again before writing; Save then offers Overwrite / Reload / Cancel, and Auto Save leaves such a file alone. The stamp is also stored in the recovery copy.

Pasting a picture (no text or HTML on the clipboard) saves it next to the document as `Pasted-YYYYMMDD-HHMMSS.png` (the clipboard's `PNG` data as it is, otherwise the bitmap encoded with the Windows Imaging Component) and links it like a dropped picture; picture files copied in Explorer are linked where they are. An unsaved document is saved first.

### Saving as PDF

Save as PDF reuses the RTF renderer with the light colors and the page width, loads the result into a hidden RichEdit control and prints it page by page (`EM_FORMATRANGE`) to the *Microsoft Print to PDF* printer, with the output file name set in `DOCINFO`. No dialog appears and no PDF code is needed in Domdly. A future Linux or macOS front end can use the platform's own PDF printing in the same way.

## The Linux front end (`src/platform/gtk/`)

| File | Purpose |
| --- | --- |
| `main.c` | Window, tabs, Edit / Read views, commands, saving, PDF and printing, file watching, pasting, sidebar. |
| `highlight.c/.h` | Syntax coloring of the Edit view: the spans of `md_highlight_lines()` become text tags of the source buffer. |

`main.c` is a GTK 3 application (`GtkApplication`, so a second start hands its files to the running window over D-Bus). Each tab is a `GtkStack` with two `GtkTextView`s: the Edit view holds the source (with a small undo stack, which GTK 3 text views lack, and list continuation on Enter), the Read view is filled by walking the parse tree and applying text tags; tables are `GtkGrid`s of small text views anchored in the text, front matter is a properties box (a `GtkGrid` in a `GtkEventBox`) anchored the same way, pictures are pixbufs. Every block starts with a text mark (`doc.marks`, source line in `doc.mark_lines`), which maps positions between the two views the same way the hidden markers do on Windows. Footnote definitions are skipped where they stand and drawn after the body in number order (the `doc->note` chain), so the marks are not in line order: `mark_for_line()` picks the block with the highest line at or before a source line. A footnote reference is a raised number whose tag carries the note number; a click scrolls to that note's mark (`doc.note_marks`). PDF export lays the tree out with Pango on a cairo PDF surface (front matter left out, notes at the end); printing uses the same layout. The icon is drawn at run time from `tools/icon_art.h`, and `build.sh deb` turns the build into a Debian package with `packaging/linux/domdly.desktop`.

Syntax coloring applies tags only: tags are not text, so they never reach the undo stack (which records `insert-text` and `delete-range`), the modified flag (kept as it was around the painting) or the clipboard (pastes always ask for plain text). Documents up to 120 000 characters are colored whole about 150 ms after typing stops; larger ones only around the visible lines, again after scrolling, so a 5 MB file costs about 40 ms per repaint (most of it copying the buffer text).

Every tab with a file remembers the file's modification time, size and SHA-256 at load and save, and watches its folder with a `GFileMonitor` (sync tools save by renaming a temporary file over the old one). After an event (debounced) and whenever the window gets the focus, the file is compared: a tab without unsaved changes reloads silently, replacing only the part that differs as one undo step and keeping the caret and the view on the same lines; a tab with unsaved changes asks (Reload from disk / Keep my version) when it is or becomes the active tab; a deleted file leaves the text and marks the tab modified. Save asks Overwrite / Reload / Cancel when the file changed since it was loaded or saved here, and Auto Save never writes over such a change. A screenshot pasted from the clipboard is saved as `Pasted-YYYYMMDD-HHMMSS.png` next to the document (Save As first for a new document) and linked through the same code as a dropped picture.

The Read view is edited like a word processor, as on Windows, and the Edit buffer stays the one copy of the document. While the view is drawn, every block also gets an `rblk` (kind, source lines, line prefix and continuation prefix, the same description `block_node_cb` makes on Windows) and two marks around its editable text. Typing inside a block is done by the text view itself: the new text takes the block's paragraph tags and the character tags of the character before it (a link continues only inside the link; Ctrl+B and the like without a selection flip a style for the next typing). After a 400 ms pause, or when the caret leaves the block, the block is read back tag run by tag run (`bold`, `italic`, `strike`, `code`, a link tag's URL, a footnote reference as `[^label]`, a line break as a hard break), turned into Markdown with `md_write_inline()` and only its source lines are replaced in the Edit buffer, changing just the part that differs inside one user action. Undo, the modified flag, Auto Save, recovery and change detection therefore see an ordinary edit. Structural edits are made in the source and followed by a new rendering with the caret on the same visible offset of the same block and on the same height of the screen: Enter splits a block or continues a list (on an empty item it ends the list), Enter at the end of a block makes an empty paragraph that becomes a block when something is typed, Backspace at the start turns a heading into a paragraph, takes an item out of its list or joins a paragraph to the block before it, Delete at the end joins the next paragraph, a selection over several blocks is replaced as a whole, text typed next to a table, rule or code block becomes a new paragraph, Enter at the start of a block or in front of a table, rule or picture opens an empty paragraph above it, Ctrl+Enter opens one after the block, and a click below the last block or Ctrl+End puts the caret at the end of the last text block (`md_block_span()` finds the top-level block). Formatting commands, the slash menu, the table picker, Alt+Up/Down and Ctrl+Z/Ctrl+Y work on the source the same way. Pasted text is read as Markdown, HTML goes through `md_from_html()`, Ctrl+Shift+V keeps text plain. Table cells are small text views that share the Read view's tag table; a cell is written back with `md_table_cell_span()`, Tab moves between cells (the last one adds a row), Enter adds a row and the context menu has the table commands of `md_edit.c`. Blocks that cannot be written back faithfully (pictures, inline and block HTML, the front matter box, footnote definitions) open as their Markdown source in a monospace region when clicked and are formatted again when the caret leaves it or on Escape. Tables inside quotes and lists stay read only in the Read view.

## Adding a front end for another system

A new front end lives in `src/platform/<name>/` and needs to:

1. Provide an editor widget and a way to show rendered output.
2. Call `md_parse()` on the editor text and render the tree:
   - **macOS:** `NSAttributedString` can read RTF directly, so `md_render_rtf()` can be reused as is, with `image_placeholder` mapped to `NSTextAttachment`.
   - **Linux:** done with GTK 3 text tags, see above.
3. Implement file open/save, settings and installation the way the platform expects (for example a `.desktop` file and an install prefix on Linux, an `.app` bundle on macOS).
4. Add the build to `build.sh` and to the CI workflow.

Keep the user-visible behaviour consistent with Windows: the same menus and shortcuts (with the platform's modifier key), the same themes and the same privacy rules (no network access, no remote images).

# Changelog

All notable changes to Domdly are documented in this file. The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

## Versioning

Domdly uses [Semantic Versioning](https://semver.org/) in the form `MAJOR.MINOR.PATCH`:

- **PATCH** (`1.0.0` to `1.0.1`): bug fixes only, no new behaviour.
- **MINOR** (`1.0.1` to `1.1.0`): new features that keep existing files, settings and shortcuts working.
- **MAJOR** (`1.4.2` to `2.0.0`): changes that break something users rely on.

Every change that reaches `main` is listed under *Unreleased* first. A release moves those entries under a new version heading, bumps the number in `src/version.h` (and the manifest and the version in `docs/images/badge-release.svg`, the release badge of the README), and is tagged `vMAJOR.MINOR.PATCH`; the CI then publishes `Domdly.exe`, `md2html.exe` and the Debian package for that tag, with this file's section for that version as the release notes. Version `1.0.0` is the first public release.

## [Unreleased]

## [1.4.0] - 2026-12-16

### Changed

- A new or empty document is a blank page: the Read view no longer shows a welcome page (Windows) or a hint (Linux) in an empty tab, so closing the last document leaves an empty, untitled tab. Typing starts the document at once, and *Save* asks where to save it, as before. The Markdown sample is still in *Help > Markdown Sample*. Windows and Linux.
- README: the size of `Domdly.exe` and of the Debian package, and the memory Domdly uses on Windows with a document open, measured.

### Fixed

- Windows, Read view: a table row or a line that crossed the bottom edge of the page could be drawn into the empty margin above the status bar and stay there while the document scrolled under it, as a copy of the row over the text (#1). The margins above and below the page are now always clean, and a scroll paints the whole view again, so no half-drawn row is moved up with it. Seen most often in virtual machines.

## [1.3.0] - 2026-12-06

### Added

- Files changed on disk: Domdly watches every open file. When another program or device changes it (Syncthing, Dropbox, Git, another editor), a tab without unsaved changes is reloaded on its own, with the caret on the same line, a note in the status bar and one undo step back to the old text. A tab with unsaved changes asks *Reload from disk* or *Keep my version*. Saving over a copy that changed since it was opened asks *Overwrite*, *Reload* or *Cancel* first, and Auto Save never writes over a change made elsewhere. A deleted file keeps its text and is marked as modified. Windows and Linux.
- Syntax coloring in the Edit view: headings, emphasis, inline code and code blocks, links and pictures, list markers and task boxes, quotes, tables, HTML, front matter and footnotes are colored in the Light, Dark navy and Night themes. *View > Syntax Coloring* turns it off. Coloring never adds undo steps or marks the document as modified, and large files are colored around the visible lines. Windows and Linux.
- Pasting pictures: `Ctrl+V` with a screenshot or another picture on the clipboard saves it next to the document as `Pasted-YYYYMMDD-HHMMSS.png` and inserts the Markdown link at the caret (in the Read view, below the current block). A document that was never saved asks for a file name first. Picture files copied in the file manager are linked where they are. Windows and Linux.
- YAML front matter: the `---` block at the top of Obsidian, Hugo and Jekyll notes is recognised instead of being drawn as a rule and a heading. The Read view shows it as a small, muted properties box (click it to edit the YAML); HTML and PDF exports and printing leave it out, and the outline ignores it. Windows and Linux.
- Footnotes in the GitHub style: `[^label]` references become superscript numbers in the order they first appear, and the notes are listed at the end of the document, in the Read view, in PDF and print, and in HTML with back links. A click on a number (`Ctrl`+click on Windows) jumps to its note; `Ctrl`+click on `[^label]` in the Edit view jumps to the definition. Windows and Linux.
- Linux: the Read view can be edited like a word processor, as on Windows: typing, Enter, joining blocks, formatting commands and the formatting toolbar, slash commands, pasting, undo and redo, table cells with Tab and the table commands, task boxes that tick on a click. Pictures, HTML, the front matter and footnote definitions open as Markdown source when clicked.
- HTML export is now a single file: local pictures are embedded in the page (`data:` URLs), so an exported page can be sent on its own. Web pictures stay links, and missing files or files over 20 MB keep their path. *Copy as HTML* keeps paths. Windows and Linux.
- `--html out.html` on the command line converts a document to HTML without opening a window, like `--pdf`. `md2html` embeds pictures too; `--no-embed` keeps the paths.
- Core modules: `md_highlight.c` (the Edit view coloring, shared by every front end), front matter properties (`md_properties_parse()`), footnotes in the parse tree, base64 and picture type detection for the HTML export, with tests (250 in all).

### Fixed

- Linux: after switching tabs, the title, status bar and outline sometimes still showed the previous tab.
- Linux: switching to the Read view with front matter at the top could leave the view scrolled sideways.
- Windows: the spell checker leaves front matter and footnote labels alone.
- Read view, Enter: Enter at the start of a paragraph, heading or quote paragraph now opens an empty paragraph above it instead of leaving stray blank lines in the source; Enter at the end of a paragraph that ends in inline code, at the end of a list item with sub-items, and in a new empty tab without a click work again; an empty list item ends the list without leaving an extra blank line, and a new paragraph after a list item no longer runs into the next item; Enter after an ordered item writes the next number (`3.` after `2.`); Shift+Enter inserts a line break instead of splitting the paragraph. Windows and Linux.
- Linux, Read view: Enter on a rule, picture, HTML block, the properties box, a table edge or after the last block, Ctrl+Enter in code blocks, headings and table cells, Enter on a list bullet, and Enter on an empty paragraph inside a quote (which now leaves the quote) did nothing or inserted a raw line break.
- Windows: in the Dark and Night themes the properties box no longer draws its text in black (RichEdit ignores the text color in cells with a dark shade).

## [1.2.0] - 2026-11-30

### Added

- Tables: a Table button on the formatting toolbar opens an 8 by 8 grid; pick the size with the mouse or the arrow keys and the table is inserted as its own block with the first header cell selected. *Table...* in the Format menu, the context menu and the slash menu open the same picker. Windows and Linux.
- Table commands: with the caret in a table, the context menu offers *Insert Row Above/Below*, *Insert Column Left/Right*, *Delete Row*, *Delete Column*, *Delete Table* and *Align Column Left/Center/Right*. Each is one undo step and the caret lands in the new or nearest cell. Tab and Shift+Tab move between cells in the Edit view too, and Tab in the last cell adds a row. Windows (both views) and Linux (Edit view).
- Context menu on right click, the Menu key and Shift+F10: undo and redo, clipboard commands, *Paste as Plain Text* (`Ctrl+Shift+V`), formatting, a Paragraph submenu and the table commands. Windows and Linux.
- Slash commands: typing `/` at the start of an empty line opens a small menu of headings, lists, quote, code block, table, horizontal rule, picture and link. Typing filters it, Enter or Tab applies, Esc closes it and keeps what was typed. Windows (both views) and Linux (Edit view).
- `Alt+Up` and `Alt+Down` move the block under the caret (a paragraph, heading, code block, table or quote, or a list item with its sub-items) past its neighbour. One undo step. Windows and Linux.
- Pasting from web pages, Word and Google Docs keeps the structure: HTML on the clipboard is turned into Markdown headings, emphasis, links, pictures, lists, quotes, code and tables (`md_from_html()` in the new core module `html2md.c`). `Ctrl+Shift+V` pastes plain text. Windows and Linux.
- Outline: the sidebar has a *Files | Outline* switch. The outline lists the headings of the document, follows the caret and jumps to a heading on a click. `Ctrl+Shift+O` opens it. Windows and Linux.
- Crash recovery: unsaved changes are copied to a recovery folder a few seconds after typing stops (`%LOCALAPPDATA%\Domdly\Recovery` on Windows, `~/.local/state/domdly/recovery` on Linux) and reopened after a crash or power loss, with a note in the status bar. Windows and Linux.
- *Auto Save* in the File menu (off by default): documents that have a file are saved a second after typing stops and when the window loses focus. Windows and Linux.
- Printing with `Ctrl+P` or *Print...* in the File menu, with the same layout as the PDF export. Windows and Linux.
- Windows: spell checking with the dictionaries of Windows, with red wavy underlines in both views (code, links and file names are left alone), suggestions, *Add to Dictionary* and *Ignore* in the context menu. *Spell Check* and *Spell Check Language* in the View menu.
- Core module `md_edit.c`: table creation and editing, cell lookup and block moving for every front end, with tests.

### Fixed

- Windows: in the Read view there was no way to write after a table, code block, horizontal rule or picture at the end of the document, before one at the start, or between two of them. Clicking below the last block, `Ctrl+End`, the arrow keys at the edge of such a block, or `Ctrl+Enter` inside a table or code block now open a new empty paragraph there, as in a word processor. Left empty, it disappears again.
- Linux: formatting commands, pastes and table edits are each one undo step.

## [1.1.2] - 2026-11-27

### Fixed

- Windows: with the whole document selected in the Read view (`Ctrl+A`), Delete, Backspace, Cut, Enter, typing and pasting did nothing, because the selection starts on a hidden block marker in front of the first block. Replacing everything now works as in a word processor: the document becomes empty, or holds only what was typed or pasted, and one `Ctrl+Z` brings the old text back.
- Windows: selections in the Read view that start in front of the first block or a list bullet, or run past the end of the last block (for example with the mouse or `Shift+Ctrl+Home`/`End`), are narrowed to the text they cover, so they can be deleted and replaced too.

## [1.1.1] - 2026-11-27

### Fixed

- Windows: pressing Enter at the end of the last block in the Read view did not move to a new line. The empty paragraph was added, but the caret was pulled back to the end of the block (by the 1.1.0 fix for clicks below the last block), so the next text was appended to the previous line and further presses only piled up invisible empty lines. This also affected ending a list with Enter on an empty last item. The caret now stays in the new paragraph.

## [1.1.0] - 2026-11-27

### Added

- Formatting toolbar: a slim strip under the tabs with bold, italic, strikethrough, inline code, headings 1 to 3, bulleted, numbered and task lists, quote, link, code block and horizontal rule. Each button runs the same command as its shortcut and shows it on hover. The icons are drawn by Domdly itself (no icon files or theme icons). It can be hidden with *Formatting Toolbar* in the View menu, and the choice is remembered. On Windows it works in both views; on Linux it works in the Edit view and is dimmed in the Read view.
- Linux: the formatting commands themselves, with the shortcuts `Ctrl+B`, `Ctrl+I`, `Ctrl+Shift+X`, ``Ctrl+` ``, `Ctrl+K`, `Ctrl+1` to `Ctrl+3` and `Ctrl+Shift+Q`. They toggle like on Windows and are one undo step each.
- Pictures dropped on the document are linked as Markdown images (`![name](path)`) instead of being opened: in the Edit view at the drop point, in the Read view as a new paragraph below the block under the pointer. The path is relative to the document when it has been saved (absolute otherwise), uses forward slashes, and spaces and brackets are percent-encoded. Windows and Linux.
- The full path of the open file is shown at the left end of the status bar, shortened in the middle when it is long. Clicking it shows the file in its folder (Explorer on Windows, the file manager on Linux).
- Closing the last tab when it is empty and unsaved (for example `Ctrl+W` once more after every document is closed) closes the window, like a web browser. Windows and Linux.

### Changed

- Windows: *Save as* moved to the right end of the header with the version number to its left, as on Linux.
- Screenshots in the README show the formatting toolbar and the path in the status bar.
- Release pages now carry the notes of this changelog for that version and short update steps for Windows and Linux, instead of an automatic commit list.

### Fixed

- Linux: files dropped on the Read view were refused, because a read-only text view turns drops down; they are accepted now.
- Windows: the mouse wheel no longer scrolls past the end of the document into an empty page; it stops when the last line reaches the bottom.
- Windows: clicking below the last block in the Read view (or `Ctrl+End`) put a tiny caret into an invisible closing line; the caret now goes to the end of the last block.

## [1.0.0] - 2026-11-26

First public version.

### Added

- Markdown parser written from scratch: CommonMark style blocks and inlines plus tables, task lists, strikethrough and bare URL autolinks.
- Single-page Windows interface with an **Edit** view (Markdown source) and a **Read** view (formatted document). `Ctrl+E` or the status bar switch toggles them and keeps the current block at the same place on screen.
- Editing in the Read view like a word processor: headings, paragraphs, lists, quotes, tables and code blocks are edited in their formatted form, with no Markdown marks on screen. Formatting shortcuts, Enter, Backspace, Tab between table cells, check boxes, paste (read as Markdown) and undo work there; every change is written back as Markdown and untouched blocks stay byte for byte as they were. Blocks with pictures or HTML open as Markdown source when clicked. Links open with Ctrl+click.
- Tabs: any number of documents, each with its own undo history; `Ctrl+T`, `Ctrl+W`, `Ctrl+Tab`, middle click to close. A second start (for example opening a file from Explorer) adds a tab to the running window, and open tabs are restored at the next start.
- Markdown writer in the core (`md_write.c`) that turns styled text back into Markdown, with round-trip tests.
- Modern window chrome drawn by Domdly: header with menu button, file name and version, status bar with position, word count and reading time. Hovering over a button shows its shortcut. The Windows 11 title bar is tinted to match and popup menus follow the theme.
- Three themes on one button in the bottom-right corner (`Ctrl+Shift+L`): Light (sun), Dark navy (half sun, half moon) and Night (moon, pure black); the menu can also follow the Windows setting.
- *Save as* button in the header (`Ctrl+Shift+S`): save the document anywhere as Markdown, or a copy as PDF, HTML or plain text. `Ctrl+Shift+P` exports a PDF directly, and `Domdly.exe file.md --pdf out.pdf` converts from the command line. PDF files are written by the Microsoft Print to PDF printer that ships with Windows.
- The version number in the header is a small link to the project on GitHub, and *Check for Updates on GitHub* in the menu asks GitHub for the latest release when the user picks it (never automatically, nothing is downloaded); a newer version offers to open its release page.
- Files sidebar on Windows and Linux (`Ctrl+Shift+B` or the button next to the menu): a tree of the folder that holds the open document, or of a pinned folder. Closed by default; whether it is open, its width and the pinned folder are remembered. Folders load when expanded, hidden files are left out, Markdown files open in a tab with one click and other files open with their usual program on a double click. The active document is highlighted and the tree refreshes when the window is activated or a file is saved.
- "Drop to open" overlay while a file is dragged over the window.
- Inline display of local PNG, JPEG, GIF and BMP images.
- Clickable links, including links between Markdown files and jumps to headings.
- Formatting commands, automatic list continuation, find and replace, recent files, zoom (also `Ctrl` + mouse wheel) and word wrap.
- Immediate mouse wheel scrolling in both views.
- Export to a standalone HTML page and copy as HTML.
- Self-installer: install to Program Files, Start menu shortcut, Installed apps entry, Open with registration and uninstall.
- `md2html` command line converter and a portable test suite for Windows, Linux and macOS.
- Linux version for Debian and derivatives, built on GTK 3: tabs, Edit and Read views (`Ctrl+E`), light, dark navy and night themes, Save as Markdown, PDF or HTML (`domdly file.md --pdf out.pdf` too), drag and drop, one window for every opened file, restored tabs and the same shortcuts. `./build.sh deb` makes a Debian package with a menu entry and the icon.
- HTML inside Markdown is shown on every system: alignment, pictures with `width`, emphasis, `<kbd>`, line breaks, links, headings, lists, tables and `<details>`. Scripts, styles, frames, embedded objects and forms are dropped with their content; HTML exports keep the HTML as written behind a Content Security Policy that blocks scripts.
- `Ctrl+Shift+T` reopens closed tabs (up to 25, never saved documents included); files moved or deleted in the meantime are skipped with a note in the status bar.
- Separate build outputs: `build/windows/` (`build.bat`) and `build/linux/` (`build.sh`).
- Repository cover image (`docs/images/cover.png`, 1280 x 640) drawn by `tools/mkcover.c`.

[Unreleased]: https://github.com/dogukansahil/Domdly/compare/v1.4.0...HEAD
[1.4.0]: https://github.com/dogukansahil/Domdly/compare/v1.3.0...v1.4.0
[1.3.0]: https://github.com/dogukansahil/Domdly/compare/v1.2.0...v1.3.0
[1.2.0]: https://github.com/dogukansahil/Domdly/compare/v1.1.2...v1.2.0
[1.1.2]: https://github.com/dogukansahil/Domdly/compare/v1.1.1...v1.1.2
[1.1.1]: https://github.com/dogukansahil/Domdly/compare/v1.1.0...v1.1.1
[1.1.0]: https://github.com/dogukansahil/Domdly/compare/v1.0.0...v1.1.0
[1.0.0]: https://github.com/dogukansahil/Domdly/releases/tag/v1.0.0

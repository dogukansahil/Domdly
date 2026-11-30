/* Domdly - Markdown source editing helpers shared by every front end.
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * These functions work on Markdown text only (no platform code). Lines are
 * separated by '\n'; a '\r' before it is tolerated in input but never written.
 * Every returned string is allocated with malloc and owned by the caller. */
#ifndef DOMDLY_MD_EDIT_H
#define DOMDLY_MD_EDIT_H

#include <stddef.h>

/* ---- Tables (GitHub style pipe tables) ---------------------------------- */

/* A new table with `cols` columns and `rows` rows in total, the header row
 * included (rows >= 1, cols >= 1). Header cells read "Column 1",
 * "Column 2", ...; body cells are empty. No trailing newline. Example for
 * rows = 2, cols = 2:
 *   | Column 1 | Column 2 |
 *   | --- | --- |
 *   |  |  |                                                                 */
char *md_table_new(int rows, int cols);

typedef enum md_table_op {
    MD_TABLE_ROW_ABOVE,    /* new empty row above `row` (above the header: below it) */
    MD_TABLE_ROW_BELOW,    /* new empty row below `row` */
    MD_TABLE_COL_LEFT,     /* new empty column left of `col` */
    MD_TABLE_COL_RIGHT,    /* new empty column right of `col` */
    MD_TABLE_DEL_ROW,      /* delete `row`; deleting the header promotes the first body row */
    MD_TABLE_DEL_COL,      /* delete `col` */
    MD_TABLE_DEL_TABLE,    /* the whole table: returns "" */
    MD_TABLE_ALIGN_NONE,   /* delimiter of `col` becomes ---  */
    MD_TABLE_ALIGN_LEFT,   /* :--- */
    MD_TABLE_ALIGN_CENTER, /* :---: */
    MD_TABLE_ALIGN_RIGHT   /* ---: */
} md_table_op;

/* `table` is the text of exactly one table: header line, delimiter line and
 * body lines. Rows are counted without the delimiter line: row 0 is the
 * header, row 1 the first body row. Columns count from 0. Cell text is kept
 * as written (trimmed), escaped pipes (\|) stay escaped, rows with fewer
 * cells are padded. Returns the new table text without a trailing newline,
 * "" when nothing is left (the last row/column deleted, or DEL_TABLE), or
 * NULL when the input is not a table or row/col are out of range.
 * *new_row and *new_col (either may be NULL) receive the cell the caret
 * should go to afterwards (the new cell, or the nearest remaining one). */
char *md_table_edit(const char *table, size_t len, md_table_op op, int row, int col,
                    int *new_row, int *new_col);

/* Row and column (as above) of the cell that holds byte `offset` of
 * `table`. An offset on the delimiter line counts as row 0; offsets on a
 * pipe belong to the cell on its right (the last pipe to the last cell).
 * Returns 1, or 0 when `table` is not a table. */
int md_table_cell_at(const char *table, size_t len, size_t offset, int *row, int *col);

/* Byte range [*start, *end) of the trimmed text of a cell (an empty cell
 * gives start == end, placed after the opening pipe and one space when
 * there is one). Returns 1, or 0 when the cell does not exist. */
int md_table_cell_span(const char *table, size_t len, int row, int col, size_t *start, size_t *end);

/* ---- Moving blocks ------------------------------------------------------ */

/* Moves the block that holds source line `line` (0 based) one step up
 * (dir < 0) or down (dir > 0) past its neighbour: a list item among the
 * items of its list (the innermost item that holds the line, children
 * travel along), any other block among the top-level blocks (blank lines
 * between blocks stay where they are, so spacing is kept). Returns the
 * whole new document, or NULL when the block cannot move that way (already
 * first/last, or the line is blank). *new_line (may be NULL) receives the
 * first line of the moved block in the new text. */
char *md_move_block(const char *src, size_t len, int line, int dir, int *new_line);

#endif

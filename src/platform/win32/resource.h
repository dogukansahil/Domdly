/*
 * Domdly - a lightweight Markdown reader and editor
 * Copyright (C) 2026 Dogukan Sahil and Domdly contributors
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef DOMDLY_RESOURCE_H
#define DOMDLY_RESOURCE_H

#define IDI_APP             1
#define IDR_MENU            100
#define IDR_ACCEL           101
#define IDR_LICENSE         200
#define IDR_SAMPLE          201

/* File */
#define IDM_NEW             1001
#define IDM_OPEN            1002
#define IDM_SAVE            1003
#define IDM_SAVEAS          1004
#define IDM_EXPORT_HTML     1005
#define IDM_RECENT_CLEAR    1006
#define IDM_EXIT            1007
#define IDM_EXPORT_PDF      1008
#define IDM_CLOSE_TAB       1009
#define IDM_NEXT_TAB        1010
#define IDM_PREV_TAB        1011
#define IDM_REOPEN_TAB      1012
#define IDM_PRINT           1013
#define IDM_AUTOSAVE        1014
#define IDM_RECENT_FIRST    1100
#define IDM_RECENT_LAST     1109

/* Edit */
#define IDM_UNDO            1200
#define IDM_REDO            1201
#define IDM_CUT             1202
#define IDM_COPY            1203
#define IDM_PASTE           1204
#define IDM_SELALL          1205
#define IDM_FIND            1206
#define IDM_FINDNEXT        1207
#define IDM_REPLACE         1208
#define IDM_COPY_HTML       1209
#define IDM_PASTE_PLAIN     1210

/* Format */
#define IDM_BOLD            1300
#define IDM_ITALIC          1301
#define IDM_STRIKE          1302
#define IDM_CODE            1303
#define IDM_LINK            1304
#define IDM_H1              1305
#define IDM_H2              1306
#define IDM_H3              1307
#define IDM_QUOTE           1308
#define IDM_BULLET          1309
#define IDM_NUMBERED        1310
#define IDM_TASK            1311
#define IDM_CODEBLOCK       1312
#define IDM_TABLE           1313
#define IDM_HR              1314
#define IDM_IMAGE           1315
#define IDM_MOVE_UP         1316
#define IDM_MOVE_DOWN       1317
#define IDM_TBL_FIRST       1320 /* + md_table_op: table operations 1320 .. 1330 */
#define IDM_TBL_LAST        1330

/* View */
#define IDM_VIEW_SPLIT      1400
#define IDM_VIEW_EDITOR     1401
#define IDM_VIEW_PREVIEW    1402
#define IDM_THEME_SYSTEM    1403
#define IDM_THEME_LIGHT     1404
#define IDM_THEME_DARK      1405
#define IDM_WORDWRAP        1406
#define IDM_SYNC_SCROLL     1407
#define IDM_ZOOM_IN         1408
#define IDM_ZOOM_OUT        1409
#define IDM_ZOOM_RESET      1410
#define IDM_STATUSBAR       1411
#define IDM_TOGGLE_MODE     1412
#define IDM_THEME_TOGGLE    1413
#define IDM_THEME_NIGHT     1414
#define IDM_TOGGLE_TREE     1415
#define IDM_TREE_FOLDER     1416
#define IDM_TREE_FOLLOW     1417
#define IDM_TREE_REFRESH    1418
#define IDM_TREE_REVEAL     1419
#define IDM_TOGGLE_FMTBAR   1420
#define IDM_SPELLCHECK      1421
#define IDM_OUTLINE         1422 /* the sidebar in Outline mode */
#define IDM_SIDE_FILES      1423
#define IDM_SIDE_OUTLINE    1424
#define IDM_SYNTAX_COLOR    1425
#define IDM_SPELL_LANG_AUTO 1430
#define IDM_SPELL_LANG_FIRST 1431 /* languages with a dictionary: 1431 .. 1479 */
#define IDM_SPELL_LANG_LAST 1479

/* Help */
#define IDM_SAMPLE          1500
#define IDM_INSTALL         1501
#define IDM_UNINSTALL       1502
#define IDM_LICENSE         1503
#define IDM_WEBSITE         1504
#define IDM_ABOUT           1505
#define IDM_CHECK_UPDATES   1506

/* Context menu: spelling suggestions for the word under the pointer */
#define IDM_SPELL_FIRST     1600 /* up to five suggestions: 1600 .. 1604 */
#define IDM_SPELL_LAST      1604
#define IDM_SPELL_ADD       1610
#define IDM_SPELL_IGNORE    1611

#endif

#ifndef PLEX_RESOURCE_H
#define PLEX_RESOURCE_H

/* Commands */
#define IDM_FILE_NEW_SESSION      1001
#define IDM_FILE_QUICK_CONNECT    1002
#define IDM_FILE_EXIT             1003
#define IDM_FILE_PROPERTIES       1004

#define IDM_EDIT_COPY             1010
#define IDM_EDIT_PASTE            1011
#define IDM_EDIT_SELECT_ALL       1012
#define IDM_EDIT_FIND             1013
#define IDM_EDIT_FIND_NEXT        1014
#define IDM_EDIT_FIND_PREV        1015
#define IDM_EDIT_FIND_CLEAR       1016

#define IDM_VIEW_PANEL            1020
#define IDM_VIEW_TOOLBAR          1021
#define IDM_VIEW_TABBAR           1022
#define IDM_VIEW_STATUSBAR        1023
#define IDM_VIEW_SPLIT_H          1024
#define IDM_VIEW_SPLIT_V          1025
#define IDM_VIEW_CLOSE_PANE       1026
#define IDM_VIEW_QUICKCMD         1027
#define IDM_VIEW_ZOOM_IN          1028
#define IDM_VIEW_ZOOM_OUT         1029

#define IDM_TOOLS_LOG             1030
#define IDM_TOOLS_DISCONNECT      1031
#define IDM_TOOLS_RECONNECT       1032
#define IDM_TOOLS_OPTIONS         1033
#define IDM_TOOLS_NOTIFY_DONE     1034
#define IDM_TOOLS_XFTP            1052
#define IDM_VIEW_FILEPANEL        1053

#define IDM_TAB_NEW               1040
#define IDM_TAB_CLOSE             1041
#define IDM_TAB_NEXT              1042
#define IDM_TAB_PREV              1043
#define IDM_TAB_GOTO              1044
#define IDM_VIEW_ZOOM_RESET       1045
#define IDM_TAB_DUPLICATE         1046
#define IDM_TAB_DUPLICATE_CHANNEL 1047
#define IDM_VIEW_COLOR_SCHEME     1048
#define IDM_VIEW_ENCODING         1049
#define IDM_VIEW_FONT_SIZE        1051

#define IDM_HELP_ABOUT            1050

/* Quick command triggers: IDM_QUICKCMD_BASE + index (Ctrl+F1..Ctrl+F12). */
#define IDM_QUICKCMD_BASE         1100

/* Icons */
#define IDI_APPICON               101

/* Dialogs */
#define IDD_SESSION               200
#define IDD_QUICK                 201
#define IDD_PROMPT                202
#define IDD_PAGE_CONN             203
#define IDD_PAGE_AUTH             204
#define IDD_PAGE_TERM             205
#define IDD_PAGE_LOG              206
#define IDD_PAGE_APPEAR           208
#define IDD_PAGE_SERIAL           207
#define IDD_PAGE_SSH_TUNNEL       218
#define IDD_FWD_RULE              219
#define IDD_PAGE_SSH_PROXY        220
#define IDD_PAGE_LOGIN_SCRIPT     221
#define IDD_EXPECT_RULE           222
#define IDD_QUICKCMD              209
#define IDD_OPTIONS               210
#define IDD_PAGE_OPT_GEN          211
#define IDD_PAGE_OPT_KEYS         212
#define IDD_PAGE_OPT_NOTIFY       223
#define IDD_KEYMAP                213
#define IDD_KEYMAP_EDIT           214
#define IDD_STARTUP_PICK          215
#define IDD_SESSIONS              216
#define IDD_FIND                  217
#define IDD_FONT_CHOOSER          224

/* Session dialog controls */
#define IDC_NAME                  300
#define IDC_HOST                  302
#define IDC_PORT                  303
#define IDC_USER                  304
#define IDC_AUTH                  305
#define IDC_PASSWORD              306
#define IDC_REMEMBER              307
#define IDC_KEYFILE               308
#define IDC_BROWSE_KEY            309
#define IDC_PASSPHRASE            310
#define IDC_REMEMBER_PASS         311
#define IDC_LOG_AUTO              312
#define IDC_LOGFMT                313
#define IDC_LOG_TS                314
#define IDC_LOGDIR                315
#define IDC_BROWSE_LOG            316
#define IDC_STATIC_AUTH_HINT      317
#define IDC_CAT_TREE              318
#define IDC_PROTO                 319
#define IDC_COLS                  320
#define IDC_ROWS                  321
#define IDC_DESC                  322
#define IDC_PORT_SPIN             323
#define IDC_SESS_SCHEME           324
#define IDC_SESS_FONT             325
#define IDC_SESS_SIZE             326
#define IDC_SESS_CURSOR           327
#define IDC_LOG_TEMPLATE          328
#define IDC_LOG_OVERWRITE         329
#define IDC_LOG_PROMPT            330
#define IDC_LOG_RAW               331
#define IDC_FOLDER                332
#define IDC_SERIAL_PORT           333
#define IDC_SERIAL_BAUD           334
#define IDC_SERIAL_DATA           335
#define IDC_SERIAL_STOP           336
#define IDC_SERIAL_PARITY         337
#define IDC_SERIAL_FLOW           338

/* Quick connect dialog controls */
#define IDC_Q_HOST                340
#define IDC_Q_PORT                341
#define IDC_Q_USER                342
#define IDC_Q_AUTH                343
#define IDC_Q_PASSWORD            344
#define IDC_Q_REMEMBER            345
#define IDC_Q_SAVE                346
#define IDC_Q_NAME                347

/* Prompt dialog controls */
#define IDC_PROMPT_TEXT           360
#define IDC_PROMPT_EDIT           361

/* Session command-completion detection controls */
#define IDC_SESS_CMDMODE_PROMPT   370
#define IDC_SESS_CMDMODE_OSC      371

/* Quick command dialog controls */
#define IDC_QC_NAME               400
#define IDC_QC_TEXT               401
#define IDC_QC_ENTER              402

/* Options dialog controls */
#define IDC_OPT_TAB               420
#define IDC_OPT_DIR               421
#define IDC_OPT_DIR_BROWSE        422
#define IDC_OPT_DIR_RESET         423
#define IDC_OPT_STARTUP_LIST      424
#define IDC_OPT_STARTUP_ADD       425
#define IDC_OPT_STARTUP_DEL       426
#define IDC_OPT_KEY_EDIT          427
#define IDC_OPT_MOUSE_MID         428
#define IDC_OPT_MOUSE_RIGHT       429
#define IDC_OPT_COPY_SELECT       430
#define IDC_OPT_WORD_DELIM        431
#define IDC_OPT_DELIM_RESET       432
#define IDC_OPT_ZMODEM_ENABLE     433
#define IDC_OPT_ZMODEM_DIR        434
#define IDC_OPT_ZMODEM_BROWSE     435
#define IDC_OPT_NOTIFY_AUTO       436
#define IDC_OPT_NOTIFY_MANUAL     437
#define IDC_OPT_NOTIFY_SECONDS    438
#define IDC_OPT_NOTIFY_PROMPT_DELAY 446
#define IDC_OPT_NOTIFY_PROMPT_REGEX 447

/* ZMODEM progress window controls */
#define IDC_ZM_OPEN               470
#define IDC_ZM_CANCEL             471
#define IDC_ZM_TITLE              472
#define IDC_ZM_PROGRESS           473
#define IDC_ZM_DETAIL             474
#define IDC_ZM_AUTOCLOSE          475

/* Keymap editor controls */
#define IDC_KM_LIST               440
#define IDC_KM_FIND               441
#define IDC_KM_NEW                442
#define IDC_KM_EDIT               443
#define IDC_KM_DELETE             444
#define IDC_KM_RESET              445
#define IDC_KM_COMBO              450
#define IDC_KM_TYPE               451
#define IDC_KM_ACTION             452
#define IDC_KM_PARAM              453
#define IDC_KM_HINT               454
#define IDC_KM_ACTION_LABEL       455

/* Startup session picker */
#define IDC_SP_LIST               460

/* 会话 window */
#define IDC_SESS_LIST             500
#define IDC_SESS_AUTOSHOW         501
#define IDC_SESS_NEW              502
#define IDC_SESS_OPEN_DIR         503
#define IDC_SESS_UP               504
#define IDC_SESS_REFRESH          505
#define IDC_SESS_PATH             506
#define IDC_SESS_PROPS            507
#define IDC_SESS_CUT              508
#define IDC_SESS_COPY             509
#define IDC_SESS_PASTE            510
#define IDC_SESS_DELETE           511

/* Find dialog controls */
#define IDC_FIND_TEXT             520
#define IDC_FIND_CASE             521
#define IDC_FIND_WORD             522
#define IDC_FIND_REGEX            523
#define IDC_FIND_NEXT             524
#define IDC_FIND_UP               525
#define IDC_FIND_DOWN             526

/* SSH tunnel (X11 forwarding) controls */
#define IDC_X11_FORWARD           530
#define IDC_X11_XMANAGER          531
#define IDC_X11_DISPLAY_RADIO     532
#define IDC_X11_DISPLAY           533

/* TCP/IP forwarding (tunnel page list + rule dialog) */
#define IDC_FWD_LIST              534
#define IDC_FWD_ADD               535
#define IDC_FWD_EDIT              536
#define IDC_FWD_DEL               537
#define IDC_FR_TYPE               540
#define IDC_FR_SOURCE             541
#define IDC_FR_PORT               542
#define IDC_FR_LOCALONLY          543
#define IDC_FR_HOST               544
#define IDC_FR_TARGETPORT         545
#define IDC_FR_DESC               546
#define IDC_FR_HOST_LABEL         547
#define IDC_FR_TARGETPORT_LABEL   548

/* SSH proxy (session properties page) */
#define IDC_PROXY_ENABLE          549
#define IDC_PROXY_TYPE            550
#define IDC_PROXY_HOST            551
#define IDC_PROXY_PORT            552
#define IDC_PROXY_USER            553
#define IDC_PROXY_PASS            554

/* Logon script page controls */
#define IDC_ES_ENABLE             555
#define IDC_ES_LIST               556
#define IDC_ES_ADD                557
#define IDC_ES_EDIT               558
#define IDC_ES_DEL                559
#define IDC_ES_UP                 560
#define IDC_ES_DOWN               561
#define IDC_ES_RUNSCRIPT          562
#define IDC_ES_SCRIPT             563
#define IDC_ES_BROWSE             564
#define IDC_ER_EXPECT             565
#define IDC_ER_SEND               566
#define IDC_ER_HINT               567
#define IDC_FC_FONT               568
#define IDC_FC_SIZE               569

/* Internal commands posted by the session manager panel */
#define IDC_PANEL_DUPLICATE_INTERNAL 2000
#define IDC_PANEL_DELETE_INTERNAL    2001

#ifndef WS_POPUP
#define WS_POPUP                  0x80000000L
#endif
#ifndef WS_CHILD
#define WS_CHILD                  0x40000000L
#endif
#ifndef WS_CAPTION
#define WS_CAPTION                0x00C00000L
#endif
#ifndef WS_SYSMENU
#define WS_SYSMENU                0x00080000L
#endif
#ifndef WS_TABSTOP
#define WS_TABSTOP                0x00010000L
#endif
#ifndef WS_VSCROLL
#define WS_VSCROLL                0x00200000L
#endif
#ifndef DS_MODALFRAME
#define DS_MODALFRAME             0x80L
#endif
#ifndef ES_AUTOHSCROLL
#define ES_AUTOHSCROLL            0x80L
#endif
#ifndef ES_PASSWORD
#define ES_PASSWORD               0x20L
#endif
#ifndef ES_NUMBER
#define ES_NUMBER                 0x2000L
#endif
#ifndef ES_MULTILINE
#define ES_MULTILINE              0x0004L
#endif
#ifndef ES_AUTOVSCROLL
#define ES_AUTOVSCROLL            0x0040L
#endif
#ifndef IDOK
#define IDOK                      1
#endif
#ifndef IDCANCEL
#define IDCANCEL                  2
#endif
#ifndef CBS_DROPDOWNLIST
#define CBS_DROPDOWNLIST          0x0003L
#endif
#ifndef CBS_DROPDOWN
#define CBS_DROPDOWN              0x0002L
#endif
#ifndef CBS_AUTOHSCROLL
#define CBS_AUTOHSCROLL           0x0040L
#endif
#ifndef BS_AUTOCHECKBOX
#define BS_AUTOCHECKBOX           0x00000003L
#endif
#ifndef BS_AUTORADIOBUTTON
#define BS_AUTORADIOBUTTON        0x00000009L
#endif
#ifndef WS_GROUP
#define WS_GROUP                  0x00020000L
#endif
#ifndef WS_DISABLED
#define WS_DISABLED               0x08000000L
#endif
#ifndef BS_OWNERDRAW
#define BS_OWNERDRAW              0x0000000BL
#endif
#ifndef BS_DEFPUSHBUTTON
#define BS_DEFPUSHBUTTON          0x00000001L
#endif
#ifndef WS_BORDER
#define WS_BORDER                 0x00800000L
#endif
#ifndef WS_CLIPSIBLINGS
#define WS_CLIPSIBLINGS           0x04000000L
#endif
#ifndef DS_CONTROL
#define DS_CONTROL                0x00000400L
#endif
#ifndef WS_EX_CONTROLPARENT
#define WS_EX_CONTROLPARENT       0x00040000L
#endif
#ifndef WS_EX_TOOLWINDOW
#define WS_EX_TOOLWINDOW          0x00000080L
#endif
#ifndef TVS_HASBUTTONS
#define TVS_HASBUTTONS            0x0001L
#endif
#ifndef TVS_HASLINES
#define TVS_HASLINES              0x0002L
#endif
#ifndef TVS_LINESATROOT
#define TVS_LINESATROOT           0x0004L
#endif
#ifndef TVS_SHOWSELALWAYS
#define TVS_SHOWSELALWAYS         0x0020L
#endif
#ifndef TVS_FULLROWSELECT
#define TVS_FULLROWSELECT         0x1000L
#endif
#ifndef LVS_REPORT
#define LVS_REPORT                0x0001L
#endif
#ifndef LVS_SINGLESEL
#define LVS_SINGLESEL             0x0004L
#endif
#ifndef LVS_SHOWSELALWAYS
#define LVS_SHOWSELALWAYS         0x0008L
#endif
#ifndef LBS_NOTIFY
#define LBS_NOTIFY                0x0001L
#endif
#ifndef LBS_NOINTEGRALHEIGHT
#define LBS_NOINTEGRALHEIGHT      0x0100L
#endif

#endif

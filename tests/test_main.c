#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "core/config.h"
#include "core/ini.h"
#include "core/xsh.h"
#include "core/keymap.h"
#include "ui/resource.h"
#include "core/known_hosts.h"
#include "core/logger.h"
#include "core/x11.h"
#include "core/zmodem.h"
#include "core/login_script.h"
#include "core/shell_integration.h"
#include "core/prompt_detect.h"
#include "core/prompt_match.h"
#include "core/encoding.h"
#include "core/xftp.h"
#include "core/ping.h"
#include "core/sftp_util.h"
#include "core/style.h"
#include "term/term.h"
#include <vterm_keycodes.h>

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        g_checks++;                                                              \
        if (!(cond)) {                                                           \
            g_failures++;                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                                        \
    } while (0)

#define FEED(t, s) term_feed((t), (s), strlen(s))

#define CHECK_STR_EQ(a, b)                                                       \
    do {                                                                         \
        g_checks++;                                                              \
        const char *_a = (a);                                                    \
        const char *_b = (b);                                                    \
        if (!_a || !_b || strcmp(_a, _b) != 0) {                                 \
            g_failures++;                                                        \
            fprintf(stderr, "FAIL %s:%d: \"%s\" != \"%s\"\n", __FILE__, __LINE__, \
                    _a ? _a : "(null)", _b ? _b : "(null)");                     \
        }                                                                        \
    } while (0)

static wchar_t g_tmp[MAX_PATH];

static void init_tmp(void) {
    wchar_t base[MAX_PATH];
    GetTempPathW(MAX_PATH, base);
    _snwprintf(g_tmp, MAX_PATH, L"%lsplexshell_test_%lu", base, (unsigned long)GetCurrentProcessId());
    g_tmp[MAX_PATH - 1] = 0;
    CreateDirectoryW(g_tmp, NULL);
    SetEnvironmentVariableW(L"PLEXSHELL_DATA_DIR", g_tmp);
    wchar_t kh[MAX_PATH];
    _snwprintf(kh, MAX_PATH, L"%ls\\known_hosts_test", g_tmp);
    SetEnvironmentVariableW(L"PLEXSHELL_KNOWN_HOSTS", kh);
}

static char *read_file_utf8(const wchar_t *path, size_t *len_out) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER sz;
    GetFileSizeEx(h, &sz);
    char *buf = xmalloc((size_t)sz.QuadPart + 1);
    DWORD rd = 0;
    ReadFile(h, buf, (DWORD)sz.QuadPart, &rd, NULL);
    buf[rd] = 0;
    CloseHandle(h);
    if (len_out) *len_out = rd;
    return buf;
}

static void write_file_utf8(const wchar_t *path, const char *text) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD wr = 0;
    WriteFile(h, text, (DWORD)strlen(text), &wr, NULL);
    CloseHandle(h);
}

static void test_util(void) {
    StrBuf sb;
    sb_init(&sb);
    sb_appendf(&sb, "%s=%d", "x", 42);
    CHECK_STR_EQ(sb.data, "x=42");
    sb_free(&sb);

    uint32_t cp = 0;
    const char *cn = "\xE4\xB8\xAD";
    int n = utf8_decode_one(cn, strlen(cn), &cp);
    CHECK(n == 3 && cp == 0x4E2D);
    char tmp[4];
    CHECK(utf8_encode(cp, tmp) == 3 && memcmp(tmp, cn, 3) == 0);
    CHECK(utf8_strlen("a\xE4\xB8\xADz") == 3);

    wchar_t *w = utf8_to_wide("中文abc");
    CHECK(w != NULL && wcslen(w) == 5);
    char *back = wide_to_utf8(w);
    CHECK_STR_EQ(back, "中文abc");
    free(w);
    free(back);
}

static void test_config_secret(void) {
    Config *cfg = xcalloc(1, sizeof(Config));
    config_defaults(cfg);
    CHECK(cfg->scrollback_lines == 2000);

    Profile *p = xcalloc(1, sizeof(Profile));
    profile_init_defaults(p);
    str_copy(p->name, sizeof p->name, "测试会话");
    str_copy(p->folder, sizeof p->folder, "生产");
    str_copy(p->host, sizeof p->host, "192.0.2.10");
    str_copy(p->username, sizeof p->username, "root");
    p->port = 2222;
    profile_set_password(p, "secret123!", true);
    CHECK(p->remember_password);
    char pw[128] = "";
    CHECK(profile_get_password(p, pw, sizeof pw));
    CHECK_STR_EQ(pw, "secret123!");
    StrBuf err;
    sb_init(&err);
    CHECK(profile_add(cfg, p, &err));
    CHECK(cfg->profile_count == 1);
    CHECK(config_save(cfg));
    CHECK(err.len == 0);
    sb_free(&err);

    char xsh_path[1024] = "";
    CHECK(config_profile_path_utf8(cfg, config_find_profile_by_id(cfg, p->id), xsh_path, sizeof xsh_path));
    CHECK(strstr(xsh_path, "测试会话.xsh") != NULL);
    CHECK(strstr(xsh_path, "生产") != NULL);
    wchar_t wpath[MAX_PATH];
    wchar_t *wu = utf8_to_wide(xsh_path);
    wcscpy(wpath, wu ? wu : L"");
    free(wu);
    CHECK(GetFileAttributesW(wpath) != INVALID_FILE_ATTRIBUTES);
    char *raw = read_file_utf8(wpath, NULL);
    CHECK(raw != NULL);
    if (raw) {
        CHECK(strstr(raw, "secret123!") == NULL);
        CHECK(strstr(raw, "Password=") != NULL);
        CHECK(strstr(raw, "[PlexShell]") != NULL);
        free(raw);
    }
    wchar_t spath[MAX_PATH];
    _snwprintf(spath, MAX_PATH, L"%ls\\settings.ini", g_tmp);
    char *settings = read_file_utf8(spath, NULL);
    CHECK(settings != NULL);
    free(settings);

    Config *cfg2 = xcalloc(1, sizeof(Config));
    config_load(cfg2);
    CHECK(cfg2->profile_count == 1);
    CHECK_STR_EQ(cfg2->profiles[0].name, "测试会话");
    CHECK_STR_EQ(cfg2->profiles[0].folder, "生产");
    CHECK(cfg2->profiles[0].port == 2222);
    char pw2[128] = "";
    CHECK(profile_get_password(&cfg2->profiles[0], pw2, sizeof pw2));
    CHECK_STR_EQ(pw2, "secret123!");
    CHECK(config_find_profile_by_name(cfg2, "测试会话") == 0);
    CHECK(config_find_profile_by_name_in_folder(cfg2, "测试会话", "生产") == 0);

    /* profile without remember must not keep ciphertext */
    Profile q = cfg2->profiles[0];
    profile_set_password(&q, "x", false);
    CHECK(!q.remember_password && q.password_enc[0] == 0);

    char del_path[1024] = "";
    CHECK(config_profile_path_utf8(cfg2, 0, del_path, sizeof del_path));
    CHECK(profile_delete(cfg2, 0));
    CHECK(cfg2->profile_count == 0);
    wchar_t *dwu = utf8_to_wide(del_path);
    if (dwu) {
        CHECK(GetFileAttributesW(dwu) == INVALID_FILE_ATTRIBUTES);
        free(dwu);
    }
    free(cfg2);
    free(p);
    free(cfg);
}

static void test_known_hosts(void) {
    const unsigned char key1[] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
    const unsigned char key2[] = {9, 8, 7, 6, 5, 4, 3, 2, 1};
    char fp[128] = "";
    CHECK(known_hosts_check("example.com", 22, key1, sizeof key1, "ssh-ed25519", fp, sizeof fp) == KH_UNKNOWN);
    CHECK(strncmp(fp, "SHA256:", 7) == 0);
    CHECK(fp[strlen(fp) - 1] != '=');
    char err[128] = "";
    CHECK(known_hosts_add("example.com", 22, key1, sizeof key1, "ssh-ed25519", err, sizeof err));
    CHECK(known_hosts_check("example.com", 22, key1, sizeof key1, "ssh-ed25519", fp, sizeof fp) == KH_OK);
    CHECK(known_hosts_check("example.com", 22, key2, sizeof key2, "ssh-ed25519", fp, sizeof fp) == KH_MISMATCH);
    CHECK(known_hosts_check("other.com", 22, key1, sizeof key1, "ssh-ed25519", fp, sizeof fp) == KH_UNKNOWN);
    CHECK(known_hosts_check("example.com", 2222, key1, sizeof key1, "ssh-ed25519", fp, sizeof fp) == KH_UNKNOWN);
    CHECK(known_hosts_add("example.com", 2222, key2, sizeof key2, "ssh-ed25519", err, sizeof err));
    CHECK(known_hosts_check("example.com", 2222, key2, sizeof key2, "ssh-ed25519", fp, sizeof fp) == KH_OK);
}

static void test_logger(void) {
    wchar_t logdir[MAX_PATH];
    _snwprintf(logdir, MAX_PATH, L"%ls\\logs", g_tmp);
    char dir_utf8[1024];
    char *u = wide_to_utf8(logdir);
    str_copy(dir_utf8, sizeof dir_utf8, u);
    free(u);

    Logger *l = logger_create();
    char path[1024] = "", err[256] = "";
    CHECK(logger_start(l, dir_utf8, "我的会话", "example.com", PLEX_LOG_TXT, true, path, sizeof path, err, sizeof err));
    CHECK(logger_active(l));
    CHECK(strstr(path, "_") != NULL);
    logger_feed(l, "\x1b[32mgreen\x1b[0m text\r\n", strlen("\x1b[32mgreen\x1b[0m text\r\n"));
    logger_feed(l, "中文 line\r\n", strlen("中文 line\r\n"));
    logger_feed(l, "partial", 7);
    logger_stop(l);
    CHECK(!logger_active(l));

    wchar_t wp[MAX_PATH];
    utf8_to_wide_buf(path, wp, MAX_PATH);
    char *txt = read_file_utf8(wp, NULL);
    CHECK(txt != NULL);
    if (txt) {
        CHECK(strstr(txt, "green text\n") != NULL);
        CHECK(strstr(txt, "中文 line\n") != NULL);
        CHECK(strstr(txt, "partial") != NULL);
        CHECK(strstr(txt, "\x1b") == NULL);
        free(txt);
    }

    DeleteFileW(wp);
    CHECK(logger_start(l, dir_utf8, "xss", "example.com", PLEX_LOG_HTML, false, path, sizeof path, err, sizeof err));
    logger_feed(l, "\x1b[1;31m<red&>\x1b[0m\r\n", strlen("\x1b[1;31m<red&>\x1b[0m\r\n"));
    logger_stop(l);
    utf8_to_wide_buf(path, wp, MAX_PATH);
    char *html = read_file_utf8(wp, NULL);
    CHECK(html != NULL);
    if (html) {
        CHECK(strstr(html, "<!DOCTYPE html>") != NULL);
        CHECK(strstr(html, "&lt;red&amp;&gt;") != NULL);
        CHECK(strstr(html, "font-weight:bold") != NULL);
        CHECK(strstr(html, "color:#") != NULL);
        free(html);
    }
    DeleteFileW(wp);
    logger_destroy(l);
}

static void test_term(void) {
    Term *t = term_create(5, 20, 100);
    PlexFrame f;
    term_frame_init(&f);

    FEED(t, "hello\r\n");
    term_snapshot(t, 0, &f);
    CHECK(f.rows == 5 && f.cols == 20);
    CHECK(f.cells[0].ch == 'h' && f.cells[4].ch == 'o');
    CHECK(f.cursor_row == 1 && f.cursor_col == 0);

    /* colors + truecolor */
    FEED(t, "\x1b[31mRED\x1b[0m \x1b[38;2;10;20;30mTC\x1b[0m\r\n");
    term_snapshot(t, 0, &f);
    CHECK(f.cells[1 * 20 + 0].ch == 'R');
    CHECK(f.cells[1 * 20 + 0].fg == 0xCD3131);
    CHECK(f.cells[1 * 20 + 4].ch == 'T');
    CHECK(f.cells[1 * 20 + 4].fg == 0x0A141E);
    CHECK(f.cells[1 * 20 + 5].fg == 0x0A141E);

    /* CJK wide char */
    FEED(t, "\x1b[2;1H\x1b[4h\x1b[32m中\x1b[0m\x1b[4l");
    term_snapshot(t, 0, &f);
    CHECK(f.cells[1 * 20 + 0].ch == 0x4E2D);
    CHECK(f.cells[1 * 20 + 0].width == 2);
    CHECK(f.cells[1 * 20 + 1].width == 0);
    CHECK(f.cells[1 * 20 + 0].fg == 0x0DBC79);

    /* scrollback */
    Term *t2 = term_create(5, 20, 100);
    for (int i = 0; i < 8; i++) {
        char line[64];
        int n = snprintf(line, sizeof line, "L%d\r\n", i);
        term_feed(t2, line, (size_t)n);
    }
    PlexFrame f2;
    term_frame_init(&f2);
    CHECK(term_scroll_seq(t2) > 0);
    term_snapshot(t2, 0, &f2);
    CHECK(f2.sb_count >= 3);
    CHECK(f2.view_top == f2.sb_count);
    StrBuf sb;
    sb_init(&sb);
    term_copy_range(t2, 0, 0, f2.total_lines - 1, 19, &sb);
    CHECK(strstr(sb.data, "L0") != NULL);
    CHECK(strstr(sb.data, "L7") != NULL);
    sb_clear(&sb);
    term_snapshot(t2, 2, &f2);
    CHECK(f2.scroll_offset == 2);
    CHECK(f2.view_top == f2.sb_count - 2);
    CHECK(!f2.cursor_visible);
    term_frame_free(&f2);
    term_destroy(t2);

    /* wrapped line copy should not insert newline in the middle */
    Term *t3 = term_create(6, 20, 100);
    const char *longline = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789abcdefghij\r\n";
    term_feed(t3, longline, strlen(longline));
    PlexFrame f3;
    term_frame_init(&f3);
    term_snapshot(t3, 0, &f3);
    sb_clear(&sb);
    term_copy_range(t3, 0, 0, f3.total_lines - 1, 19, &sb);
    CHECK(strstr(sb.data, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789abcdefghij") != NULL);
    CHECK(strstr(sb.data, "ABCDEFGHIJKLMNOPQRST\nUV") == NULL);
    /* scrolling should keep the wrapped join across scrollback/live boundary */
    for (int i = 0; i < 6; i++) FEED(t3, "\r\n\r\n");
    term_snapshot(t3, 0, &f3);
    sb_clear(&sb);
    term_copy_range(t3, 0, 0, f3.total_lines - 1, 19, &sb);
    CHECK(strstr(sb.data, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789abcdefghij") != NULL);
    term_frame_free(&f3);
    term_destroy(t3);

    /* triple-click logical line: soft-wrapped physical lines expand to one line */
    Term *t4 = term_create(4, 10, 100);
    FEED(t4, "ABCDEFGHIJKLMNOPQRSTUVWXYZ\r\nshort\r\n");
    int lb0 = -1, lb1 = -1;
    term_logical_line_bounds(t4, 0, &lb0, &lb1);
    CHECK(lb0 == 0 && lb1 == 2);
    term_logical_line_bounds(t4, 1, &lb0, &lb1);
    CHECK(lb0 == 0 && lb1 == 2);
    term_logical_line_bounds(t4, 2, &lb0, &lb1);
    CHECK(lb0 == 0 && lb1 == 2);
    term_logical_line_bounds(t4, 3, &lb0, &lb1);
    CHECK(lb0 == 3 && lb1 == 3);
    term_destroy(t4);

    /* alt screen keeps scrollback */
    FEED(t, "\x1b[?1049h");
    term_snapshot(t, 0, &f);
    CHECK(f.alt_screen && f.sb_count == 0);
    FEED(t, "\x1b[?1049l");
    term_snapshot(t, 0, &f);
    CHECK(!f.alt_screen);

    /* input encoding: app cursor, bracketed paste, SGR mouse */
    FEED(t, "\x1b[?1h\x1b[?2004h");
    sb_clear(&sb);
    term_encode_key(t, VTERM_KEY_UP, VTERM_MOD_NONE, &sb);
    CHECK_STR_EQ(sb.data, "\x1bOA");
    sb_clear(&sb);
    term_encode_paste_marker(t, true, &sb);
    CHECK_STR_EQ(sb.data, "\x1b[200~");
    sb_clear(&sb);
    term_encode_paste_marker(t, false, &sb);
    CHECK_STR_EQ(sb.data, "\x1b[201~");
    sb_clear(&sb);
    term_encode_paste_text(t, L"echo 1\necho 2\n", &sb);
    CHECK_STR_EQ(sb.data, "echo 1\recho 2\r");
    sb_clear(&sb);
    term_encode_paste_text(t, L"echo 1\r\necho 2", &sb);
    CHECK_STR_EQ(sb.data, "echo 1\recho 2");
    FEED(t, "\x1b[?1000h\x1b[?1006h");
    CHECK(term_mouse_mode(t) != 0);
    sb_clear(&sb);
    term_mouse_move(t, 2, 3, VTERM_MOD_NONE, &sb);
    term_mouse_button(t, 1, true, VTERM_MOD_NONE, &sb);
    CHECK(strstr(sb.data, "\x1b[<0;4;3M") != NULL);

    /* word selection */
    FEED(t, "\x1b[2J\x1b[H\x1b[?1lhello world\r\n");
    int sl, sc, el, ec;
    CHECK(term_select_word(t, 0, 3, &sl, &sc, &el, &ec));
    CHECK(sl == 0 && sc == 0 && el == 0 && ec == 4);

    /* custom word delimiters affect double-click selection */
    Term *td = term_create(4, 20, 100);
    FEED(td, "\x1b[2J\x1b[Hfoo:bar baz\r\n");
    CHECK(term_select_word_ex(td, 0, 5, ":", &sl, &sc, &el, &ec));
    CHECK(sl == 0 && sc == 4 && el == 0 && ec == 6);
    CHECK(term_select_word_ex(td, 0, 5, "", &sl, &sc, &el, &ec));
    CHECK(sl == 0 && sc == 0 && el == 0 && ec == 6);
    CHECK(term_select_word(td, 0, 8, &sl, &sc, &el, &ec));
    CHECK(sl == 0 && sc == 8 && el == 0 && ec == 10);
    term_destroy(td);

    /* default delimiter set splits on backslash / colon / semicolon but keeps underscore */
    Term *te = term_create(4, 20, 100);
    FEED(te, "\x1b[2J\x1b[H" "a\\b:c;d_e\r\n");
    CHECK(term_select_word(te, 0, 2, &sl, &sc, &el, &ec));
    CHECK(sl == 0 && sc == 2 && el == 0 && ec == 2);
    CHECK(term_select_word(te, 0, 6, &sl, &sc, &el, &ec));
    CHECK(sl == 0 && sc == 6 && el == 0 && ec == 8);
    term_destroy(te);

    sb_free(&sb);
    term_frame_free(&f);
    term_destroy(t);
}

static void test_term_search(void) {
    int l0 = -1, c0 = -1, l1 = -1, c1 = -1;
    Term *t = term_create(6, 40, 100);
    FEED(t, "Hello World\r\nhello there HELLO\r\n");
    /* case-insensitive literal */
    CHECK(term_find(t, "hello", 0, 0, 0, false, false, &l0, &c0, &l1, &c1));
    CHECK(l0 == 0 && c0 == 0 && l1 == 0 && c1 == 4);
    CHECK(term_find(t, "hello", 0, 0, 5, false, false, &l0, &c0, &l1, &c1));
    CHECK(l0 == 1 && c0 == 0 && l1 == 1 && c1 == 4);
    CHECK(term_find(t, "HELLO", PLEX_FIND_CASE, 0, 6, false, false, &l0, &c0, &l1, &c1));
    CHECK(l0 == 1 && c0 == 12 && l1 == 1 && c1 == 16);
    CHECK(term_find(t, "HELLO", 0, 0, 6, false, false, &l0, &c0, &l1, &c1));
    CHECK(l0 == 1 && c0 == 0 && l1 == 1 && c1 == 4);
    /* case-sensitive */
    CHECK(term_find(t, "Hello", PLEX_FIND_CASE, 0, 0, false, false, &l0, &c0, &l1, &c1));
    CHECK(l0 == 0 && c0 == 0 && c1 == 4);
    CHECK(term_find(t, "hello", PLEX_FIND_CASE, 0, 0, false, false, &l0, &c0, &l1, &c1));
    CHECK(l0 == 1 && c0 == 0 && c1 == 4);
    CHECK(!term_find(t, "HeLLo", PLEX_FIND_CASE, 0, 0, false, false, &l0, &c0, &l1, &c1));
    CHECK(term_find(t, "HELLO", PLEX_FIND_CASE, 0, 0, false, false, &l0, &c0, &l1, &c1));
    CHECK(l0 == 1 && c0 == 12 && c1 == 16);
    /* whole word */
    CHECK(!term_find(t, "hell", PLEX_FIND_WORD, 0, 0, false, false, &l0, &c0, &l1, &c1));
    CHECK(term_find(t, "there", PLEX_FIND_WORD, 0, 0, false, false, &l0, &c0, &l1, &c1));
    CHECK(l0 == 1 && c0 == 6 && c1 == 10);
    /* backward */
    CHECK(term_find(t, "hello", 0, 10, 0, true, false, &l0, &c0, &l1, &c1));
    CHECK(l0 == 1 && c0 == 12 && c1 == 16);
    CHECK(term_find(t, "hello", 0, 1, 12, true, false, &l0, &c0, &l1, &c1));
    CHECK(l0 == 1 && c0 == 0 && c1 == 4);
    /* wrap-around */
    CHECK(term_find(t, "hello", 0, 1, 17, false, true, &l0, &c0, &l1, &c1));
    CHECK(l0 == 0 && c0 == 0 && c1 == 4);
    CHECK(!term_find(t, "hello", 0, 1, 17, false, false, &l0, &c0, &l1, &c1));
    CHECK(term_find(t, "hello", 0, 0, 0, true, true, &l0, &c0, &l1, &c1));
    CHECK(l0 == 1 && c0 == 12 && c1 == 16);
    term_destroy(t);

    /* regex */
    Term *tr = term_create(4, 40, 100);
    FEED(tr, "abc123def 05 xyz\r\n");
    CHECK(term_find(tr, "\\d+", PLEX_FIND_REGEX, 0, 0, false, false, &l0, &c0, &l1, &c1));
    CHECK(l0 == 0 && c0 == 3 && c1 == 5);
    CHECK(term_find(tr, "[a-c]+", PLEX_FIND_REGEX, 0, 0, false, false, &l0, &c0, &l1, &c1));
    CHECK(c0 == 0 && c1 == 2);
    CHECK(term_find(tr, "^abc", PLEX_FIND_REGEX, 0, 0, false, false, &l0, &c0, &l1, &c1));
    CHECK(c0 == 0 && c1 == 2);
    CHECK(term_find(tr, "xyz$", PLEX_FIND_REGEX, 0, 0, false, false, &l0, &c0, &l1, &c1));
    CHECK(c0 == 13 && c1 == 15);
    CHECK(term_find(tr, "x.z", PLEX_FIND_REGEX, 0, 0, false, false, &l0, &c0, &l1, &c1));
    CHECK(c0 == 13 && c1 == 15);
    /* literal dot is escaped */
    CHECK(!term_find(tr, "x\\.z", PLEX_FIND_REGEX, 0, 0, false, false, &l0, &c0, &l1, &c1));
    CHECK(term_find(tr, "1.3", PLEX_FIND_REGEX, 0, 0, false, false, &l0, &c0, &l1, &c1));
    CHECK(c0 == 3 && c1 == 5);
    term_destroy(tr);

    /* soft-wrapped match spans physical lines */
    Term *tw = term_create(4, 10, 100);
    FEED(tw, "ABCDEFGHIJKLMNOPQRST\r\n");
    CHECK(term_find(tw, "GHIJKL", 0, 0, 0, false, false, &l0, &c0, &l1, &c1));
    CHECK(l0 == 0 && c0 == 6 && l1 == 1 && c1 == 1);
    term_destroy(tw);

    /* wide characters: returned columns are screen columns */
    Term *tc = term_create(4, 20, 100);
    FEED(tc, "\xe4\xb8\xad\xe6\x96\x87" "abc\r\n");
    CHECK(term_find(tc, "\xe6\x96\x87" "a", 0, 0, 0, false, false, &l0, &c0, &l1, &c1));
    CHECK(l0 == 0 && c0 == 2 && l1 == 0 && c1 == 4);
    term_destroy(tc);

    /* match inside scrollback */
    Term *ts = term_create(5, 20, 100);
    for (int i = 0; i < 8; i++) {
        char line[32];
        int n = snprintf(line, sizeof line, "L%d\r\n", i);
        term_feed(ts, line, (size_t)n);
    }
    PlexFrame fs;
    term_frame_init(&fs);
    term_snapshot(ts, 0, &fs);
    CHECK(fs.sb_count >= 3);
    CHECK(term_find(ts, "L0", 0, 0, 0, false, false, &l0, &c0, &l1, &c1));
    CHECK(l0 == 0 && c0 == 0 && l1 == 0 && c1 == 1);
    CHECK(term_find(ts, "L7", 0, 0, 0, false, false, &l0, &c0, &l1, &c1));
    CHECK(l0 == fs.total_lines - 2 && c0 == 0 && c1 == 1);
    term_frame_free(&fs);
    term_destroy(ts);
}

static void test_term_osc133(void) {
    Term *t = term_create(6, 40, 100);
    TermCmdEvent ev;
    FEED(t, "\x1b]133;A\x07$ \x1b]133;B\x07");
    CHECK(!term_take_cmd_event(t, &ev));
    FEED(t, "echo hi\r\n\x1b]133;C\x07");
    CHECK(term_take_cmd_event(t, &ev));
    CHECK(ev.kind == TERM_CMD_EVENT_START);
    FEED(t, "hi\r\n");
    FEED(t, "\x1b]133;D;0\x07");
    CHECK(term_take_cmd_event(t, &ev));
    CHECK(ev.kind == TERM_CMD_EVENT_DONE && ev.exit_code == 0);
    CHECK(!term_take_cmd_event(t, &ev));

    /* Split ST terminator and non-zero exit code. */
    FEED(t, "\x1b]133;A\x1b");
    FEED(t, "\\\x1b]133;B\x07\x1b]133;C\x1b");
    FEED(t, "\\");
    CHECK(term_take_cmd_event(t, &ev));
    CHECK(ev.kind == TERM_CMD_EVENT_START);
    FEED(t, "\x1b]133;D;130\x1b\\");
    CHECK(term_take_cmd_event(t, &ev));
    CHECK(ev.kind == TERM_CMD_EVENT_DONE && ev.exit_code == 130);
    CHECK(ev.duration_ms <= 10000);
    CHECK(!term_take_cmd_event(t, &ev));

    /* D without a preceding C is ignored; other OSC sequences do not emit events. */
    FEED(t, "\x1b]133;D;1\x07\x1b]0;window title\x07");
    CHECK(!term_take_cmd_event(t, &ev));

    /* Duplicate C while running does not enqueue another START. */
    FEED(t, "\x1b]133;C\x07\x1b]133;C\x07");
    CHECK(term_take_cmd_event(t, &ev));
    CHECK(ev.kind == TERM_CMD_EVENT_START);
    CHECK(!term_take_cmd_event(t, &ev));
    FEED(t, "\x1b]133;D\x07");
    CHECK(term_take_cmd_event(t, &ev));
    CHECK(ev.kind == TERM_CMD_EVENT_DONE && ev.exit_code < 0);
    term_destroy(t);

    Term *p = term_create(6, 40, 100);
    FEED(p, "root@host:~# ");
    CHECK(term_cursor_line_has_text(p));
    FEED(p, "ls\r\n");
    CHECK(!term_cursor_line_has_text(p));
    FEED(p, "$ ");
    CHECK(term_cursor_line_has_text(p));
    term_destroy(p);
}

static void test_shell_integration(void) {
    CHECK(strlen(PLEX_SHELL_INTEGRATION_CMD) < 768);
    CHECK(strstr(PLEX_SHELL_INTEGRATION_CMD, "PROMPT_COMMAND=") != NULL);
    CHECK(strstr(PLEX_SHELL_INTEGRATION_CMD, "PS0=") != NULL);
    CHECK(strstr(PLEX_SHELL_INTEGRATION_CMD, "precmd_functions+=") != NULL);
    CHECK(strstr(PLEX_SHELL_INTEGRATION_CMD, "preexec_functions+=") != NULL);
    CHECK(strstr(PLEX_SHELL_INTEGRATION_CMD, "133;D;%d") != NULL);
    CHECK(strstr(PLEX_SHELL_INTEGRATION_CMD, "133;C") != NULL);
    CHECK(strstr(PLEX_SHELL_INTEGRATION_CMD, "printf '\\r\\033[K'") != NULL);

    const char *cmd = PLEX_SHELL_INTEGRATION_CMD;
    ShellIntroFilter f;
    StrBuf out;
    sb_init(&out);

    /* Echoed bootstrap split across chunks (prompt, leading space, CRLF) is hidden. */
    shell_intro_filter_reset(&f);
    shell_intro_filter_begin(&f, cmd, 1000, 5000);
    CHECK(shell_intro_filter_active(&f));
    shell_intro_filter_feed(&f, "$  ", 3, &out);
    size_t half = strlen(cmd) / 2;
    shell_intro_filter_feed(&f, cmd, half, &out);
    shell_intro_filter_feed(&f, cmd + half, strlen(cmd) - half, &out);
    CHECK(shell_intro_filter_active(&f));
    shell_intro_filter_feed(&f, "\r\n", 2, &out);
    CHECK(shell_intro_filter_active(&f) && !shell_intro_filter_partial(&f));
    CHECK(out.len == 3 && memcmp(out.data, "$  ", 3) == 0);

    /* Input queued before the prompt is ready is echoed by the tty and then
       again by readline; both copies must be hidden. */
    sb_clear(&out);
    shell_intro_filter_begin(&f, cmd, 1500, 5000);
    shell_intro_filter_feed(&f, "$ ", 2, &out);
    shell_intro_filter_feed(&f, cmd, strlen(cmd), &out);
    shell_intro_filter_feed(&f, "\r\n$ ", 4, &out);
    shell_intro_filter_feed(&f, cmd, strlen(cmd), &out);
    shell_intro_filter_feed(&f, "\r\n", 2, &out);
    CHECK(out.len == 4 && memcmp(out.data, "$ $ ", 4) == 0);

    /* Byte-at-a-time echo is still fully suppressed. */
    sb_clear(&out);
    shell_intro_filter_begin(&f, cmd, 2000, 5000);
    shell_intro_filter_feed(&f, "$ ", 2, &out);
    for (size_t i = 0; i < strlen(cmd); i++) shell_intro_filter_feed(&f, cmd + i, 1, &out);
    shell_intro_filter_feed(&f, "\r", 1, &out);
    shell_intro_filter_feed(&f, "\n", 1, &out);
    CHECK(shell_intro_filter_active(&f) && !shell_intro_filter_partial(&f));
    CHECK(out.len == 2 && memcmp(out.data, "$ ", 2) == 0);

    /* Line-editor wrap CR/LF inside the echoed command is still suppressed. */
    sb_clear(&out);
    shell_intro_filter_begin(&f, cmd, 4000, 5000);
    shell_intro_filter_feed(&f, "$ ", 2, &out);
    for (size_t i = 0; i < strlen(cmd); i++) {
        shell_intro_filter_feed(&f, cmd + i, 1, &out);
        if (i == 40 || i == 120) shell_intro_filter_feed(&f, "\r\n", 2, &out);
    }
    shell_intro_filter_feed(&f, "\r\n", 2, &out);
    CHECK(shell_intro_filter_active(&f) && !shell_intro_filter_partial(&f));
    CHECK(out.len == 2 && memcmp(out.data, "$ ", 2) == 0);

    /* Readline wraps long echoes as "<last char>\r<last char>" (real bash 5.3);
       the repeated character after CR must not break the match. */
    sb_clear(&out);
    shell_intro_filter_begin(&f, cmd, 4000, 5000);
    shell_intro_filter_feed(&f, "$ ", 2, &out);
    for (size_t i = 0; i < strlen(cmd); i++) {
        shell_intro_filter_feed(&f, cmd + i, 1, &out);
        if (i == 69 || i == 151 || i == 233 || i == 315 || i == 397) {
            char wrap[2] = { '\r', cmd[i] };
            shell_intro_filter_feed(&f, wrap, 2, &out);
        }
    }
    shell_intro_filter_feed(&f, "\r\n", 2, &out);
    CHECK(shell_intro_filter_active(&f) && !shell_intro_filter_partial(&f));
    CHECK(out.len == 2 && memcmp(out.data, "$ ", 2) == 0);

    /* Mismatch flushes the held prefix and resumes passthrough. */
    sb_clear(&out);
    shell_intro_filter_begin(&f, cmd, 3000, 5000);
    shell_intro_filter_feed(&f, "i", 1, &out);
    CHECK(shell_intro_filter_partial(&f));
    CHECK(out.len == 0);
    shell_intro_filter_feed(&f, "x", 1, &out);
    CHECK(!shell_intro_filter_partial(&f));
    CHECK(out.len == 2 && memcmp(out.data, "ix", 2) == 0);
    shell_intro_filter_feed(&f, "123\r\n", 5, &out);
    CHECK(out.len == 7 && memcmp(out.data, "ix123\r\n", 7) == 0);

    /* Timeout expiration and manual flush release withheld bytes. */
    CHECK(!shell_intro_filter_expired(&f, 7999));
    CHECK(shell_intro_filter_expired(&f, 8000));
    sb_clear(&out);
    shell_intro_filter_begin(&f, cmd, 9000, 5000);
    shell_intro_filter_feed(&f, cmd, 3, &out);
    CHECK(shell_intro_filter_partial(&f) && out.len == 0);
    shell_intro_filter_flush(&f, &out);
    CHECK(!shell_intro_filter_active(&f));
    CHECK(out.len == 3 && memcmp(out.data, cmd, 3) == 0);

    /* A non-newline byte after a complete match is passed through while still
       watching for a duplicate echo. */
    sb_clear(&out);
    shell_intro_filter_begin(&f, cmd, 10000, 5000);
    shell_intro_filter_feed(&f, cmd, strlen(cmd), &out);
    shell_intro_filter_feed(&f, "Z", 1, &out);
    CHECK(shell_intro_filter_active(&f) && !shell_intro_filter_partial(&f));
    CHECK(out.len == 1 && out.data[0] == 'Z');
    sb_free(&out);
}

static void test_prompt_detect(void) {
    PromptDetect d;
    PromptDetectEvent ev;
    unsigned wait = 0;

    /* Prompt match waits for the confirmation delay with no new output. */
    prompt_detect_init(&d, 2);
    ev = prompt_detect_input(&d, "ls\r", 3, 1000);
    CHECK(ev.start && !ev.done);
    CHECK(d.running && !d.prompt_pending);
    ev = prompt_detect_output(&d, false, 1100);
    CHECK(!ev.done && !d.prompt_pending);
    ev = prompt_detect_output(&d, true, 1500);
    CHECK(!ev.done && d.prompt_pending);
    CHECK(!prompt_detect_tick(&d, 0).done);
    ev = prompt_detect_tick(&d, 3499);
    CHECK(!ev.done && d.running);
    CHECK(prompt_detect_wait_ms(&d, 3499, &wait) && wait == 1);
    CHECK(prompt_detect_wait_ms(&d, 2000, &wait) && wait == 1500);
    ev = prompt_detect_tick(&d, 3500);
    CHECK(ev.done && !ev.start && ev.done_ms == 500);
    CHECK(!d.running && !d.prompt_pending);
    CHECK(!prompt_detect_wait_ms(&d, 3600, &wait));

    /* New output resets or cancels a pending prompt match. */
    prompt_detect_reset(&d);
    ev = prompt_detect_input(&d, "sleep 1\n", 8, 0);
    CHECK(ev.start);
    prompt_detect_output(&d, true, 500);
    CHECK(d.prompt_pending);
    prompt_detect_output(&d, false, 1600);
    CHECK(!d.prompt_pending);
    CHECK(!prompt_detect_tick(&d, 9000).done);
    prompt_detect_output(&d, true, 2000);
    CHECK(d.prompt_pending);
    prompt_detect_output(&d, true, 2500);
    CHECK(d.prompt_pending);
    CHECK(!prompt_detect_tick(&d, 4499).done);
    ev = prompt_detect_tick(&d, 4500);
    CHECK(ev.done && ev.done_ms == 2500);
    /* The same tick does not report the command twice. */
    CHECK(!prompt_detect_tick(&d, 5000).done);

    /* Typing at a matched prompt completes the old command right away and a
       following Enter starts the next command. */
    prompt_detect_reset(&d);
    prompt_detect_input(&d, "echo a\r", 7, 0);
    prompt_detect_output(&d, true, 100);
    ev = prompt_detect_input(&d, "pwd\r", 4, 500);
    CHECK(ev.done && ev.start && ev.done_ms == 100);
    CHECK(d.running && !d.prompt_pending);
    prompt_detect_output(&d, true, 700);
    ev = prompt_detect_tick(&d, 2700);
    CHECK(ev.done && !ev.start && ev.done_ms == 200);

    /* Blank Enter, control keys and arrow-key escape sequences do not start
       a command; Ctrl+U clears typed text. */
    prompt_detect_reset(&d);
    ev = prompt_detect_input(&d, "\r\n", 2, 0);
    CHECK(!ev.start && !d.running);
    ev = prompt_detect_input(&d, "\x1b[A\x1b[B\r", 7, 10);
    CHECK(!ev.start && !d.running);
    ev = prompt_detect_input(&d, "abc\x15\r", 5, 20);
    CHECK(!ev.start && !d.running);
    ev = prompt_detect_input(&d, "abc\x03\r", 5, 30);
    CHECK(!ev.start && !d.running);
    ev = prompt_detect_input(&d, "\n", 1, 40);
    CHECK(!ev.start && !d.running);

    /* A pending prompt followed by a blank Enter finishes without starting a
       new command; CRLF is treated as a single newline. */
    prompt_detect_reset(&d);
    prompt_detect_input(&d, "top\r\n", 5, 0);
    CHECK(d.running && !d.prompt_pending);
    prompt_detect_output(&d, true, 200);
    ev = prompt_detect_input(&d, "\r\n", 2, 400);
    CHECK(ev.done && !ev.start && ev.done_ms == 200);
    CHECK(!d.running);

    /* Zero delay completes on the next tick. */
    prompt_detect_reset(&d);
    prompt_detect_set_delay(&d, 0);
    ev = prompt_detect_input(&d, "x\r", 2, 100);
    CHECK(ev.start);
    prompt_detect_output(&d, true, 150);
    ev = prompt_detect_tick(&d, 150);
    CHECK(ev.done && ev.done_ms == 50);
    prompt_detect_set_delay(&d, 99);
    CHECK(d.delay_ms == 30000);
    prompt_detect_set_delay(&d, -5);
    CHECK(d.delay_ms == 0);
}

static void test_prompt_match(void) {
    Config *cfg = xcalloc(1, sizeof(Config));
    config_defaults(cfg);
    PlexPromptMatcher *m = prompt_matcher_for_config(cfg);
    CHECK(m != NULL);
    Term *t = term_create(6, 80, 100);

    FEED(t, "root@host:~# ");
    CHECK(term_prompt_line_match(t, m));
    FEED(t, "ls\r\n");
    CHECK(!term_prompt_line_match(t, m));
    FEED(t, "user@host:/var/log$ ");
    CHECK(term_prompt_line_match(t, m));
    FEED(t, "\r\n[user@host ~]$ ");
    CHECK(term_prompt_line_match(t, m));
    FEED(t, "\r\n[root@host ~] # ");
    CHECK(term_prompt_line_match(t, m));
    FEED(t, "\r\nC:\\Users\\alice> ");
    CHECK(term_prompt_line_match(t, m));
    FEED(t, "\r\nPS C:\\Users\\alice> ");
    CHECK(term_prompt_line_match(t, m));
    FEED(t, "\r\n(venv) PS C:\\Users\\alice> ");
    CHECK(term_prompt_line_match(t, m));
    FEED(t, "\r\n(venv) user@host:~$ ");
    CHECK(term_prompt_line_match(t, m));
    FEED(t, "\r\n# ");
    CHECK(term_prompt_line_match(t, m));
    FEED(t, "\r\nhello world");
    CHECK(!term_prompt_line_match(t, m));
    FEED(t, "\r\nroot@host:~# part-of-command");
    CHECK(!term_prompt_line_match(t, m));
    FEED(t, "\r\nplain output >");
    CHECK(!term_prompt_line_match(t, m));

    /* ANSI-colored prompts match on the visible text only. */
    FEED(t, "\r\n\x1b[32mroot@host\x1b[0m:\x1b[34m~\x1b[0m# ");
    CHECK(term_prompt_line_match(t, m));
    term_prompt_matcher_destroy(m);

    /* Custom regexes are trimmed per line, blank/invalid lines are ignored,
       and match the whole cursor line. */
    str_copy(cfg->prompt_regexes, sizeof cfg->prompt_regexes,
             "  ^my-prompt>\\s*$  \r\n\r\nbroken[\r\n^CUSTOM>$");
    m = prompt_matcher_for_config(cfg);
    CHECK(m != NULL);
    FEED(t, "\r\nmy-prompt> ");
    CHECK(term_prompt_line_match(t, m));
    FEED(t, "\r\nCUSTOM>");
    CHECK(term_prompt_line_match(t, m));
    FEED(t, "\r\nxxCUSTOM>");
    CHECK(!term_prompt_line_match(t, m));
    FEED(t, "\r\nCUSTOM> extra");
    CHECK(!term_prompt_line_match(t, m));
    term_prompt_matcher_destroy(m);
    term_destroy(t);

    /* Built-ins remain available with a NULL config. */
    m = prompt_matcher_for_config(NULL);
    CHECK(m != NULL);
    Term *t2 = term_create(4, 60, 100);
    FEED(t2, "admin@box:~% ");
    CHECK(term_prompt_line_match(t2, m));
    term_prompt_matcher_destroy(m);
    term_destroy(t2);
    free(cfg);
}

static void test_keymap(void) {
    int vk = 0;
    bool ctrl = false, shift = false, alt = false;
    CHECK(keymap_parse_combo("Ctrl+Shift+C", &vk, &ctrl, &shift, &alt));
    CHECK(vk == 'C' && ctrl && shift && !alt);
    CHECK(keymap_parse_combo("ctrl+shift+c", &vk, &ctrl, &shift, &alt));
    CHECK(vk == 'C' && ctrl && shift && !alt);
    CHECK(keymap_parse_combo("Alt+1", &vk, &ctrl, &shift, &alt));
    CHECK(vk == '1' && !ctrl && !shift && alt);
    CHECK(keymap_parse_combo("Ctrl+Tab", &vk, &ctrl, &shift, &alt));
    CHECK(vk == VK_TAB && ctrl && !shift && !alt);
    CHECK(keymap_parse_combo("Ctrl+Insert", &vk, &ctrl, &shift, &alt));
    CHECK(vk == VK_INSERT && ctrl && !shift && !alt);
    CHECK(keymap_parse_combo("F5", &vk, &ctrl, &shift, &alt));
    CHECK(vk == VK_F5 && !ctrl && !shift && !alt);
    CHECK(keymap_parse_combo("Ctrl+Plus", &vk, &ctrl, &shift, &alt));
    CHECK(vk == VK_OEM_PLUS && ctrl);
    CHECK(keymap_parse_combo("Ctrl+NumPlus", &vk, &ctrl, &shift, &alt));
    CHECK(vk == VK_ADD && ctrl);
    CHECK(!keymap_parse_combo("", NULL, NULL, NULL, NULL));
    CHECK(!keymap_parse_combo("Ctrl+", NULL, NULL, NULL, NULL));
    CHECK(!keymap_parse_combo("Hyper+C", NULL, NULL, NULL, NULL));
    CHECK(!keymap_parse_combo("Ctrl+Bogus", NULL, NULL, NULL, NULL));

    char buf[64];
    keymap_format_combo('C', true, true, false, buf, sizeof buf);
    CHECK_STR_EQ(buf, "Ctrl+Shift+C");
    keymap_format_combo(VK_TAB, true, false, false, buf, sizeof buf);
    CHECK_STR_EQ(buf, "Ctrl+Tab");
    keymap_format_combo('1', false, false, true, buf, sizeof buf);
    CHECK_STR_EQ(buf, "Alt+1");
    keymap_format_combo(VK_ADD, true, false, false, buf, sizeof buf);
    CHECK_STR_EQ(buf, "Ctrl+NumPlus");
    keymap_format_combo(VK_F12, false, false, false, buf, sizeof buf);
    CHECK_STR_EQ(buf, "F12");

    CHECK(keymap_match("Ctrl+Shift+C", 'C', true, true, false));
    CHECK(!keymap_match("Ctrl+Shift+C", 'C', true, false, false));
    CHECK(!keymap_match("Ctrl+Shift+C", 'V', true, true, false));

    KeyBinding kb[PLEX_MAX_KEYBINDS];
    int count = 0;
    keymap_set_defaults(kb, &count);
    CHECK(count == 57);
    bool found_copy = false, found_goto = false, found_tab = false;
    bool found_altn = false, found_f1 = false, found_altw = false;
    bool found_find = false, found_f3 = false, found_close = false;
    for (int i = 0; i < count; i++) {
        CHECK(keymap_parse_combo(kb[i].combo, NULL, NULL, NULL, NULL));
        if (keymap_match(kb[i].combo, 'C', true, true, false) && kb[i].action == IDM_EDIT_COPY) found_copy = true;
        if (keymap_match(kb[i].combo, '5', false, false, true) && kb[i].action == IDM_TAB_GOTO &&
            strcmp(kb[i].param, "5") == 0)
            found_goto = true;
        if (keymap_match(kb[i].combo, 'G', false, false, true)) found_tab = true;
        if (keymap_match(kb[i].combo, 'N', false, false, true) && kb[i].action == IDM_FILE_NEW_SESSION) found_altn = true;
        if (keymap_match(kb[i].combo, VK_F1, true, false, false) && kb[i].action == IDM_QUICKCMD_BASE) found_f1 = true;
        if (keymap_match(kb[i].combo, 'W', false, false, true) && kb[i].action == IDM_VIEW_CLOSE_PANE) found_altw = true;
        if (keymap_match(kb[i].combo, 'F', true, false, false) && kb[i].action == IDM_EDIT_FIND) found_find = true;
        if (keymap_match(kb[i].combo, VK_F3, false, true, false) && kb[i].action == IDM_EDIT_FIND_PREV) found_f3 = true;
        if (keymap_match(kb[i].combo, VK_F4, true, true, false) && kb[i].action == IDM_TAB_CLOSE) found_close = true;
    }
    CHECK(found_copy);
    CHECK(found_goto);
    CHECK(!found_tab);
    CHECK(found_altn);
    CHECK(found_f1);
    CHECK(found_altw);
    CHECK(found_find);
    CHECK(found_f3);
    CHECK(found_close);

    int action_count = 0;
    const KeymapAction *actions = keymap_actions(&action_count);
    CHECK(actions != NULL && action_count >= 40);
    CHECK(keymap_find_action(IDM_EDIT_COPY) != NULL);
    CHECK(keymap_find_action(IDM_EDIT_FIND) != NULL);
    CHECK(keymap_find_action(IDM_TAB_GOTO) != NULL);
    CHECK(keymap_find_action(IDM_QUICKCMD_BASE + 11) != NULL);
    CHECK(keymap_find_action(0x7FFFFFFF) == NULL);
}

static void test_config_options(void) {
    Config *def = xcalloc(1, sizeof(Config));
    config_defaults(def);
    CHECK(def->mouse_middle == 0);
    CHECK(def->mouse_right == 1);
    CHECK(def->keybind_count == 57);
    CHECK_STR_EQ(def->word_delimiters, PLEX_WORD_DELIM_DEFAULT);
    CHECK(strchr(def->word_delimiters, '\\') != NULL);
    CHECK(strchr(def->word_delimiters, '@') != NULL);
    CHECK(strchr(def->word_delimiters, '_') == NULL);
    CHECK(def->startup_count == 0);
    CHECK(def->session_dir[0] == 0);
    CHECK(def->notify_auto_close);
    CHECK(def->notify_timeout_sec == 8);
    CHECK(def->notify_prompt_delay_sec == 2);
    CHECK(def->prompt_regexes[0] == 0);
    free(def);

    wchar_t alt[MAX_PATH];
    _snwprintf(alt, MAX_PATH, L"%ls\\alt_sessions", g_tmp);
    char *alt_utf8_w = wide_to_utf8(alt);
    char alt_utf8[512];
    str_copy(alt_utf8, sizeof alt_utf8, alt_utf8_w ? alt_utf8_w : "");
    free(alt_utf8_w);

    Config *cfg = xcalloc(1, sizeof(Config));
    config_defaults(cfg);
    str_copy(cfg->session_dir, sizeof cfg->session_dir, alt_utf8);
    Profile *p = xcalloc(1, sizeof(Profile));
    profile_init_defaults(p);
    str_copy(p->name, sizeof p->name, "选项会话");
    str_copy(p->host, sizeof p->host, "192.0.2.20");
    p->port = 22;
    StrBuf err;
    sb_init(&err);
    CHECK(profile_add(cfg, p, &err));
    CHECK(cfg->profile_count == 1);
    str_copy(cfg->startup_sessions[0], PLEX_PROFILE_ID_LEN, cfg->profiles[0].id);
    cfg->startup_count = 1;
    str_copy(cfg->startup_sessions[1], PLEX_PROFILE_ID_LEN, "missing-id");
    cfg->startup_count = 2;
    cfg->mouse_middle = 2;
    cfg->mouse_right = 0;
    cfg->copy_on_select = true;
    cfg->zmodem_close_on_done = true;
    str_copy(cfg->zmodem_upload_dir, sizeof cfg->zmodem_upload_dir, alt_utf8);
    str_copy(cfg->word_delimiters, sizeof cfg->word_delimiters, ":");
    str_copy(cfg->keybinds[0].combo, sizeof cfg->keybinds[0].combo, "Ctrl+Shift+K");
    cfg->keybinds[0].type = PLEX_KB_TYPE_STRING;
    cfg->keybinds[0].action = 0;
    str_copy(cfg->keybinds[0].param, sizeof cfg->keybinds[0].param, "echo hi\n");
    CHECK(config_save(cfg));
    sb_free(&err);

    wchar_t defini[MAX_PATH];
    _snwprintf(defini, MAX_PATH, L"%ls\\settings.ini", g_tmp);
    wchar_t spath[MAX_PATH];
    _snwprintf(spath, MAX_PATH, L"%ls\\settings.ini", alt);
    char *ini = read_file_utf8(spath, NULL);
    CHECK(ini != NULL);
    CHECK(GetFileAttributesW(defini) == INVALID_FILE_ATTRIBUTES);
    wchar_t ptrpath[MAX_PATH];
    _snwprintf(ptrpath, MAX_PATH, L"%ls\\session_dir.txt", g_tmp);
    char *ptr = read_file_utf8(ptrpath, NULL);
    CHECK(ptr != NULL && strstr(ptr, "alt_sessions") != NULL);
    free(ptr);
    if (ini) {
        CHECK(strstr(ini, "MouseMiddle=2") != NULL);
        CHECK(strstr(ini, "MouseRight=0") != NULL);
        CHECK(strstr(ini, "WordDelimiters=:") != NULL);
        CHECK(strstr(ini, "SessionDir=") != NULL);
        CHECK(strstr(ini, "Combo=Ctrl+Shift+K") != NULL);
        CHECK(strstr(ini, "[StartupSession.0]") != NULL);
        CHECK(strstr(ini, "[KeyBinding.0]") != NULL);
        free(ini);
    }
    char xsh_path2[1024] = "";
    CHECK(config_profile_path_utf8(cfg, config_find_profile_by_name(cfg, "选项会话"), xsh_path2, sizeof xsh_path2));
    CHECK(strstr(xsh_path2, "选项会话.xsh") != NULL);
    wchar_t *xw2 = utf8_to_wide(xsh_path2);
    CHECK(xw2 && GetFileAttributesW(xw2) != INVALID_FILE_ATTRIBUTES);
    free(xw2);

    Config *back = xcalloc(1, sizeof(Config));
    CHECK(config_load(back));
    CHECK(back->profile_count == 1);
    CHECK_STR_EQ(back->profiles[0].name, "选项会话");
    CHECK_STR_EQ(back->session_dir, alt_utf8);
    CHECK(back->startup_count == 2);
    CHECK_STR_EQ(back->startup_sessions[0], cfg->profiles[0].id);
    CHECK_STR_EQ(back->startup_sessions[1], "missing-id");
    CHECK(back->mouse_middle == 2 && back->mouse_right == 0);
    CHECK(back->copy_on_select);
    CHECK(back->zmodem_close_on_done);
    CHECK_STR_EQ(back->zmodem_upload_dir, alt_utf8);
    CHECK_STR_EQ(back->word_delimiters, ":");
    CHECK(back->keybind_count == 57);
    CHECK_STR_EQ(back->keybinds[0].combo, "Ctrl+Shift+K");
    CHECK(back->keybinds[0].type == PLEX_KB_TYPE_STRING);
    CHECK_STR_EQ(back->keybinds[0].param, "echo hi\n");

    /* switch the effective session folder and reload profiles from it */
    wchar_t alt2[MAX_PATH];
    _snwprintf(alt2, MAX_PATH, L"%ls\\alt_sessions2", g_tmp);
    char *alt2_w = wide_to_utf8(alt2);
    char alt2_utf8[512];
    str_copy(alt2_utf8, sizeof alt2_utf8, alt2_w ? alt2_w : "");
    free(alt2_w);
    Config *other = xcalloc(1, sizeof(Config));
    config_defaults(other);
    Profile *q = xcalloc(1, sizeof(Profile));
    profile_init_defaults(q);
    str_copy(q->name, sizeof q->name, "另一个目录会话");
    str_copy(q->host, sizeof q->host, "192.0.2.21");
    str_copy(other->session_dir, sizeof other->session_dir, alt2_utf8);
    sb_init(&err);
    CHECK(profile_add(other, q, &err));
    CHECK(config_save(other));
    sb_free(&err);
    CHECK(config_load_sessions_from_dir(back, alt2_utf8));
    CHECK(back->profile_count == 1);
    CHECK_STR_EQ(back->profiles[0].name, "另一个目录会话");
    CHECK(back->startup_count == 2);
    CHECK(back->keybind_count == 57);

    /* Legacy settings.json is no longer read or migrated. */
    DeleteFileW(ptrpath);
    write_file_utf8(spath,
                    "{\"version\":1,\"keybindings\":[{\"combo\":\"Ctrl+Shift+K\",\"type\":0,\"action\":1010,"
                    "\"param\":\"\"}]}");
    Config *ign = xcalloc(1, sizeof(Config));
    CHECK(config_load(ign));
    CHECK(ign->mouse_middle == 0);
    CHECK(ign->keybind_count == 57);
    CHECK(!str_ieq(ign->keybinds[0].combo, "Ctrl+Shift+K"));
    CHECK(GetFileAttributesW(spath) != INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW(defini) == INVALID_FILE_ATTRIBUTES);
    free(ign);
    DeleteFileW(spath);

    free(q);
    free(other);
    free(back);
    free(p);
    free(cfg);
}

static void zm_test_emit(void *ctx, const char *data, size_t len) {
    StrBuf *sb = (StrBuf *)ctx;
    sb_append(sb, data, len);
}

static bool zm_test_write_file(const wchar_t *path, const unsigned char *data, size_t len) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wr = 0;
    bool ok = len == 0 ? true : (WriteFile(h, data, (DWORD)len, &wr, NULL) && wr == len);
    CloseHandle(h);
    return ok;
}

static unsigned char *zm_test_read_file(const wchar_t *path, size_t *len_out) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz)) {
        CloseHandle(h);
        return NULL;
    }
    size_t len = (size_t)sz.QuadPart;
    unsigned char *buf = xmalloc(len ? len : 1);
    DWORD rd = 0;
    bool ok = len == 0 ? true : (ReadFile(h, buf, (DWORD)len, &rd, NULL) && rd == len);
    CloseHandle(h);
    if (!ok) {
        free(buf);
        return NULL;
    }
    if (len_out) *len_out = len;
    return buf;
}

static bool zm_test_loop(Zmodem *sender, StrBuf *stx, Zmodem *receiver, StrBuf *rtx) {
    for (int step = 0; step < 200000; step++) {
        bool moved = false;
        if (!zmodem_finished(sender)) {
            while (stx->len < 65536 && zmodem_pump(sender)) moved = true;
        }
        if (stx->len > 0 && !zmodem_finished(receiver)) {
            size_t used = zmodem_feed(receiver, (const unsigned char *)stx->data, stx->len);
            if (used >= stx->len) sb_clear(stx);
            else {
                memmove(stx->data, stx->data + used, stx->len - used);
                stx->len -= used;
                stx->data[stx->len] = 0;
            }
            moved = true;
        }
        if (rtx->len > 0 && !zmodem_finished(sender)) {
            size_t used = zmodem_feed(sender, (const unsigned char *)rtx->data, rtx->len);
            if (used >= rtx->len) sb_clear(rtx);
            else {
                memmove(rtx->data, rtx->data + used, rtx->len - used);
                rtx->len -= used;
                rtx->data[rtx->len] = 0;
            }
            moved = true;
        }
        if (zmodem_finished(sender) && zmodem_finished(receiver)) return true;
        if (!moved) return false;
    }
    return false;
}

static void test_zmodem(void) {
    unsigned char v1[] = {0x01, 0x00, 0x00, 0x00, 0x23};
    unsigned char v2[] = {0x08, 0x00, 0x00, 0x00, 0x00};
    unsigned char v3[] = {0x01, 0x00, 0x00, 0x00, 0x20};
    CHECK(zmodem_crc16(v1, 5) == 0xbe50);
    CHECK(zmodem_crc16(v2, 5) == 0x022d);
    CHECK(zmodem_crc16(v3, 5) == 0x8e33);
    CHECK(zmodem_crc32((const unsigned char *)"123456789", 9) == 0xcbf43926u);

    char hdr[40];
    unsigned char zero[4] = {0, 0, 0, 0};
    size_t n = zmodem_build_hex_header(0, zero, hdr, sizeof hdr);
    static const unsigned char exp0[] = {'*', '*', 0x18, 'B', '0', '0', '0', '0', '0', '0', '0',
                                         '0', '0', '0', '0', '0', '0', '0', 0x0d, 0x8a, 0x11};
    CHECK(n == sizeof exp0);
    CHECK(memcmp(hdr, exp0, sizeof exp0) == 0);

    unsigned char zrinit[4] = {0, 0, 0, 0x23};
    n = zmodem_build_hex_header(1, zrinit, hdr, sizeof hdr);
    static const unsigned char exp1[] = {'*', '*', 0x18, 'B', '0', '1', '0', '0', '0', '0', '0', '0',
                                         '2', '3', 'b', 'e', '5', '0', 0x0d, 0x8a, 0x11};
    CHECK(n == sizeof exp1);
    CHECK(memcmp(hdr, exp1, sizeof exp1) == 0);

    unsigned char cancel[ZMODEM_CANCEL_LEN];
    zmodem_cancel_bytes(cancel);
    bool cancel_ok = cancel[16] == 0x03;
    for (int i = 0; i < 8; i++) {
        if (cancel[i] != 0x18 || cancel[8 + i] != 0x08) cancel_ok = false;
    }
    CHECK(cancel_ok);

    /* In-memory sender/receiver loopback with two files. */
    wchar_t src_dir[MAX_PATH], dst_dir[MAX_PATH];
    _snwprintf(src_dir, MAX_PATH, L"%ls\\zm_src", g_tmp);
    _snwprintf(dst_dir, MAX_PATH, L"%ls\\zm_dst", g_tmp);
    win_ensure_dir(src_dir);
    win_ensure_dir(dst_dir);
    const size_t big_len = 153600;
    unsigned char *big = xmalloc(big_len);
    for (size_t i = 0; i < big_len; i++) big[i] = (unsigned char)((i * 37u + 11u) & 0xFF);
    const char *text = "ZMODEM 文本内容 test\r\nline2\n";
    size_t text_len = strlen(text);
    wchar_t src_big[MAX_PATH], src_txt[MAX_PATH], dst_big[MAX_PATH], dst_txt[MAX_PATH];
    _snwprintf(src_big, MAX_PATH, L"%ls\\big.bin", src_dir);
    _snwprintf(src_txt, MAX_PATH, L"%ls\\note.txt", src_dir);
    _snwprintf(dst_big, MAX_PATH, L"%ls\\big.bin", dst_dir);
    _snwprintf(dst_txt, MAX_PATH, L"%ls\\note.txt", dst_dir);
    CHECK(zm_test_write_file(src_big, big, big_len));
    CHECK(zm_test_write_file(src_txt, (const unsigned char *)text, text_len));

    char *src_big_u = wide_to_utf8(src_big);
    char *src_txt_u = wide_to_utf8(src_txt);
    char *dst_dir_u = wide_to_utf8(dst_dir);

    StrBuf stx, rtx;
    sb_init(&stx);
    sb_init(&rtx);
    ZmodemCallbacks scb, rcb;
    memset(&scb, 0, sizeof scb);
    memset(&rcb, 0, sizeof rcb);
    scb.ctx = &stx;
    scb.emit = zm_test_emit;
    Zmodem *sender = zmodem_sender_create(&scb, (const char *const[]){src_big_u, src_txt_u}, 2);
    rcb.ctx = &rtx;
    rcb.emit = zm_test_emit;
    Zmodem *receiver = zmodem_receiver_create(&rcb, dst_dir_u);
    CHECK(sender != NULL && receiver != NULL);

    /* Seed the sender with a ZRINIT header as if the remote `rz` answered. */
    n = zmodem_build_hex_header(1, zrinit, hdr, sizeof hdr);
    zmodem_feed(sender, (const unsigned char *)hdr, n);
    CHECK(zm_test_loop(sender, &stx, receiver, &rtx));
    CHECK(zmodem_finished(sender) && zmodem_succeeded(sender));
    CHECK(zmodem_finished(receiver) && zmodem_succeeded(receiver));
    CHECK(zmodem_message(sender)[0] != 0 && zmodem_message(receiver)[0] != 0);
    CHECK(strstr(zmodem_message(sender), "上传完成") != NULL);
    CHECK(strstr(zmodem_message(receiver), "接收完成") != NULL);

    size_t got_len = 0;
    unsigned char *got = zm_test_read_file(dst_big, &got_len);
    CHECK(got != NULL && got_len == big_len && memcmp(got, big, big_len) == 0);
    free(got);
    got = zm_test_read_file(dst_txt, &got_len);
    CHECK(got != NULL && got_len == text_len && memcmp(got, text, text_len) == 0);
    free(got);

    zmodem_destroy(sender);
    zmodem_destroy(receiver);
    sb_free(&stx);
    sb_free(&rtx);

    /* Receiver ignores leading garbage before the first header. */
    sb_init(&stx);
    sb_init(&rtx);
    ZmodemCallbacks cb2;
    memset(&cb2, 0, sizeof cb2);
    cb2.ctx = &rtx;
    cb2.emit = zm_test_emit;
    receiver = zmodem_receiver_create(&cb2, dst_dir_u);
    const char *junk = "shell prompt $ rz junk\r\n";
    zmodem_feed(receiver, (const unsigned char *)junk, strlen(junk));
    CHECK(!zmodem_finished(receiver));
    n = zmodem_build_hex_header(0, zero, hdr, sizeof hdr);
    zmodem_feed(receiver, (const unsigned char *)hdr, n);
    CHECK(!zmodem_finished(receiver));
    CHECK(rtx.len > 0);
    zmodem_destroy(receiver);
    sb_free(&stx);
    sb_free(&rtx);

    /* Cancel from the peer fails the sender with a cancel message. */
    sb_init(&stx);
    cb2.ctx = &stx;
    cb2.emit = zm_test_emit;
    sender = zmodem_sender_create(&cb2, (const char *const[]){src_big_u}, 1);
    n = zmodem_build_hex_header(1, zrinit, hdr, sizeof hdr);
    zmodem_feed(sender, (const unsigned char *)hdr, n);
    unsigned char zcan_data[4] = {0, 0, 0, 0};
    char zcan[40];
    size_t zn = zmodem_build_hex_header(16 /* ZCAN */, zcan_data, zcan, sizeof zcan);
    zmodem_feed(sender, (const unsigned char *)zcan, zn);
    CHECK(zmodem_finished(sender));
    CHECK(!zmodem_succeeded(sender));
    CHECK(strstr(zmodem_message(sender), "取消") != NULL);
    zmodem_destroy(sender);
    sb_free(&stx);
    sb_free(&rtx);

    /* Receiver failure must drain the rest of a streaming peer's ZMODEM
       data (peer keeps sending after cancel) instead of returning it to the
       terminal; drain ends cleanly after ZFIN/OO. */
    wchar_t drain_dir[MAX_PATH];
    _snwprintf(drain_dir, MAX_PATH, L"%ls\\zm_drain", g_tmp);
    win_ensure_dir(drain_dir);
    wchar_t drain_big[MAX_PATH];
    _snwprintf(drain_big, MAX_PATH, L"%ls\\big.bin", drain_dir);
    DeleteFileW(drain_big);
    char *drain_dir_u = wide_to_utf8(drain_dir);

    StrBuf stx2, rtx2;
    sb_init(&stx2);
    sb_init(&rtx2);
    ZmodemCallbacks cb3, cb4;
    memset(&cb3, 0, sizeof cb3);
    memset(&cb4, 0, sizeof cb4);
    cb3.ctx = &stx2;
    cb3.emit = zm_test_emit;
    cb4.ctx = &rtx2;
    cb4.emit = zm_test_emit;
    sender = zmodem_sender_create(&cb3, (const char *const[]){src_big_u}, 1);
    receiver = zmodem_receiver_create(&cb4, drain_dir_u);
    n = zmodem_build_hex_header(1, zrinit, hdr, sizeof hdr);
    zmodem_feed(sender, (const unsigned char *)hdr, n);
    zmodem_pump(sender);
    CHECK(stx2.len > 0);
    if (stx2.len > 0) {
        zmodem_feed(receiver, (const unsigned char *)stx2.data, stx2.len);
        sb_clear(&stx2);
    }
    CHECK(rtx2.len > 0);
    if (rtx2.len > 0) {
        zmodem_feed(sender, (const unsigned char *)rtx2.data, rtx2.len);
        sb_clear(&rtx2);
    }
    zmodem_pump(sender);
    CHECK(stx2.len > 0);
    if (stx2.len > 0) {
        zmodem_feed(receiver, (const unsigned char *)stx2.data, stx2.len);
        sb_clear(&stx2);
    }
    sb_clear(&rtx2);
    CHECK(!zmodem_finished(receiver));
    CHECK(GetFileAttributesW(drain_big) != INVALID_FILE_ATTRIBUTES);
    zmodem_abort(receiver, "模拟写入失败");
    CHECK(zmodem_finished(receiver) && !zmodem_succeeded(receiver));
    CHECK(zmodem_draining(receiver));
    CHECK(strstr(zmodem_message(receiver), "模拟写入失败") != NULL);
    /* Drop the cancel bytes: the peer ignores them and keeps streaming. */
    sb_clear(&rtx2);
    bool drain_consumed_all = true;
    int drain_steps = 0;
    while ((!zmodem_finished(sender) || zmodem_draining(receiver)) && drain_steps++ < 100000) {
        bool moved = false;
        if (!zmodem_finished(sender)) {
            while (stx2.len < 65536 && zmodem_pump(sender)) moved = true;
        }
        if (stx2.len > 0) {
            size_t used = zmodem_feed(receiver, (const unsigned char *)stx2.data, stx2.len);
            if (zmodem_draining(receiver) && used != stx2.len) drain_consumed_all = false;
            if (used >= stx2.len) sb_clear(&stx2);
            else {
                memmove(stx2.data, stx2.data + used, stx2.len - used);
                stx2.len -= used;
                stx2.data[stx2.len] = 0;
            }
            moved = true;
        }
        if (rtx2.len > 0 && !zmodem_finished(sender)) {
            size_t used = zmodem_feed(sender, (const unsigned char *)rtx2.data, rtx2.len);
            if (used >= rtx2.len) sb_clear(&rtx2);
            else {
                memmove(rtx2.data, rtx2.data + used, rtx2.len - used);
                rtx2.len -= used;
                rtx2.data[rtx2.len] = 0;
            }
            moved = true;
        }
        if (!moved) break;
    }
    CHECK(zmodem_finished(sender));
    CHECK(!zmodem_draining(receiver));
    CHECK(!zmodem_succeeded(receiver));
    CHECK(drain_consumed_all);
    CHECK(GetFileAttributesW(drain_big) == INVALID_FILE_ATTRIBUTES);
    CHECK(strstr(zmodem_message(receiver), "模拟写入失败") != NULL);
    zmodem_destroy(sender);
    zmodem_destroy(receiver);
    sb_free(&stx2);
    sb_free(&rtx2);

    /* ZCAN from the peer also terminates drain mode. */
    sb_init(&stx2);
    memset(&cb4, 0, sizeof cb4);
    cb4.ctx = &stx2;
    cb4.emit = zm_test_emit;
    receiver = zmodem_receiver_create(&cb4, drain_dir_u);
    zmodem_abort(receiver, "模拟失败2");
    CHECK(zmodem_draining(receiver));
    char zcan2[40];
    size_t zc2 = zmodem_build_hex_header(16, zcan_data, zcan2, sizeof zcan2);
    size_t used2 = zmodem_feed(receiver, (const unsigned char *)zcan2, zc2);
    CHECK(used2 == zc2);
    CHECK(!zmodem_draining(receiver) && zmodem_finished(receiver) && !zmodem_succeeded(receiver));
    CHECK(strstr(zmodem_message(receiver), "模拟失败2") != NULL);
    zmodem_destroy(receiver);
    sb_free(&stx2);
    free(drain_dir_u);

    /* Peer ZFIN without the trailing "OO" (lrzsz `sz` flushes "OO" and then
       tcflush()es on a pty, occasionally losing it): the next terminal byte
       completes the receiver successfully and is left for the terminal. */
    sb_init(&stx);
    memset(&cb2, 0, sizeof cb2);
    cb2.ctx = &stx;
    cb2.emit = zm_test_emit;
    receiver = zmodem_receiver_create(&cb2, dst_dir_u);
    char zfin_hdr[40];
    size_t zfin_n = zmodem_build_hex_header(8 /* ZFIN */, zero, zfin_hdr, sizeof zfin_hdr);
    zmodem_feed(receiver, (const unsigned char *)zfin_hdr, zfin_n);
    CHECK(zmodem_waiting_fin_oo(receiver));
    CHECK(!zmodem_finished(receiver));
    CHECK(stx.len == 20); /* receiver replied ZFIN */
    static const char prompt[] = "\x1b]0;root@host: ~\x07root@host:~# ";
    size_t prompt_used = zmodem_feed(receiver, (const unsigned char *)prompt, strlen(prompt));
    CHECK(prompt_used == 0);
    CHECK(zmodem_finished(receiver) && zmodem_succeeded(receiver));
    CHECK(!zmodem_waiting_fin_oo(receiver));
    CHECK(strstr(zmodem_message(receiver), "接收完成") != NULL);
    zmodem_destroy(receiver);

    /* A single stray 'O' does not complete the transfer; the next non-'O'
       byte does (and is not consumed). */
    sb_clear(&stx);
    receiver = zmodem_receiver_create(&cb2, dst_dir_u);
    zmodem_feed(receiver, (const unsigned char *)zfin_hdr, zfin_n);
    size_t one_used = zmodem_feed(receiver, (const unsigned char *)"O", 1);
    CHECK(one_used == 1);
    CHECK(zmodem_waiting_fin_oo(receiver) && !zmodem_finished(receiver));
    size_t x_used = zmodem_feed(receiver, (const unsigned char *)"X", 1);
    CHECK(x_used == 0);
    CHECK(zmodem_finished(receiver) && zmodem_succeeded(receiver));
    zmodem_destroy(receiver);

    /* Silent peer (no "OO" and no prompt): timeout path completes it. */
    receiver = zmodem_receiver_create(&cb2, dst_dir_u);
    zmodem_feed(receiver, (const unsigned char *)zfin_hdr, zfin_n);
    CHECK(zmodem_waiting_fin_oo(receiver));
    zmodem_finish_fin_oo(receiver);
    CHECK(zmodem_finished(receiver) && zmodem_succeeded(receiver));
    CHECK(!zmodem_waiting_fin_oo(receiver));
    CHECK(strstr(zmodem_message(receiver), "接收完成") != NULL);
    zmodem_destroy(receiver);
    sb_free(&stx);

    free(src_big_u);
    free(src_txt_u);
    free(dst_dir_u);
    free(big);
}

static void dir_to_utf8(const wchar_t *w, char *out, size_t cap) {
    char *u = wide_to_utf8(w);
    str_copy(out, cap, u ? u : "");
    free(u);
}

static void test_ini(void) {
    const char *src = "; header comment\r\n[Sec]\r\nA=hello\\nworld\\\\x\r\nB= keep spaces \r\n[Other]\r\nX=1\r\n";
    IniDoc *d = ini_parse(src, strlen(src), true);
    CHECK(d != NULL);
    const char *v = ini_get(d, "sec", "a");
    CHECK(v && strcmp(v, "hello\nworld\\x") == 0);
    v = ini_get(d, "Sec", "b");
    CHECK(v && strcmp(v, "keep spaces") == 0);
    CHECK(ini_has_section(d, "other"));
    CHECK(!ini_has_section(d, "missing"));
    CHECK(ini_set(d, "Sec", "B", "new value"));
    CHECK(strcmp(ini_get(d, "Sec", "B"), "new value") == 0);
    CHECK(ini_set(d, "NewSec", "K", "line1\nline2"));
    CHECK(ini_has_section(d, "NewSec"));
    CHECK(ini_remove(d, "Other", "X"));
    CHECK(ini_get(d, "Other", "X") == NULL);
    size_t len = 0;
    char *out = ini_serialize(d, &len);
    CHECK(out && strstr(out, "; header comment") != NULL);
    CHECK(out && strstr(out, "[Other]") != NULL);
    CHECK(out && strstr(out, "B=new value") != NULL);
    CHECK(out && strstr(out, "K=line1\\nline2") != NULL);
    CHECK(out && strstr(out, "A=hello\\nworld\\\\x") != NULL);
    free(out);
    ini_free(d);

    const char *raw = "[S]\r\nKey=  spaced value  \r\n";
    IniDoc *r = ini_parse(raw, strlen(raw), false);
    v = ini_get(r, "S", "Key");
    CHECK(v && strcmp(v, "  spaced value  ") == 0);
    ini_free(r);

    const char *bom = "\xEF\xBB\xBF[S]\nK=v\n";
    IniDoc *b = ini_parse(bom, strlen(bom), true);
    v = ini_get(b, "S", "K");
    CHECK(v && strcmp(v, "v") == 0);
    ini_free(b);
}

static void test_xsh_crypto_validation(void) {
    char plain[128] = "";
    CHECK(xsh_password_decrypt_with("hIMxIyQ3HbJsVIdbbunHvh7ZAvuN1NSJl8ZFL11+UJ+82+KAixa89O3OTAfRTg==",
                                    "S-1-5-21-917267712-1342860078-1792151419-512", "anyuser", plain, sizeof plain));
    CHECK_STR_EQ(plain, "This is a test");
    CHECK(!xsh_password_decrypt_with("not-base64!!!", "S-1-5-21-917267712-1342860078-1792151419-512", "u", plain,
                                     sizeof plain));

    char b64[1024] = "";
    CHECK(xsh_password_encrypt("p@ss 中文 123", b64, sizeof b64));
    CHECK(b64[0] != 0);
    CHECK(strstr(b64, "p@ss") == NULL);
    char back[128] = "";
    CHECK(xsh_password_decrypt(b64, back, sizeof back));
    CHECK_STR_EQ(back, "p@ss 中文 123");

    StrBuf err;
    sb_init(&err);
    CHECK(xsh_name_is_valid("abc", NULL));
    CHECK(xsh_name_is_valid("中文会话", NULL));
    CHECK(!xsh_name_is_valid("", NULL));
    CHECK(!xsh_name_is_valid("a/b", NULL));
    CHECK(!xsh_name_is_valid("a\\b", NULL));
    CHECK(!xsh_name_is_valid("CON", NULL));
    CHECK(!xsh_name_is_valid("con.txt", NULL));
    CHECK(!xsh_name_is_valid("abc.", NULL));
    CHECK(!xsh_name_is_valid("abc ", NULL));
    char longname[140];
    memset(longname, 'a', 121);
    longname[121] = 0;
    CHECK(!xsh_name_is_valid(longname, NULL));
    memset(longname, 'a', 120);
    longname[120] = 0;
    CHECK(xsh_name_is_valid(longname, NULL));

    CHECK(xsh_folder_is_valid("", NULL));
    CHECK(xsh_folder_is_valid("office", NULL));
    CHECK(xsh_folder_is_valid("office/qn", NULL));
    CHECK(!xsh_folder_is_valid("../office", NULL));
    CHECK(!xsh_folder_is_valid("office/../x", NULL));
    CHECK(!xsh_folder_is_valid("office//qn", NULL));
    CHECK(!xsh_folder_is_valid("office/", NULL));
    CHECK(!xsh_folder_is_valid("office\\qn", NULL));
    CHECK(!xsh_folder_is_valid("bad:name", NULL));
    CHECK(!xsh_name_is_valid("a:b", &err));
    CHECK(err.len > 0);
    sb_free(&err);

    char norm[64] = " \\office\\qn\\ ";
    xsh_normalize_folder(norm, sizeof norm);
    CHECK_STR_EQ(norm, "office/qn");
}

static void test_xsh_profile_roundtrip(void) {
    wchar_t dir[MAX_PATH];
    _snwprintf(dir, MAX_PATH, L"%ls\\xsh_round", g_tmp);
    CreateDirectoryW(dir, NULL);
    wchar_t path[MAX_PATH];
    _snwprintf(path, MAX_PATH, L"%ls\\Fixture.xsh", dir);
    const char *fixture =
        "[SessionInfo]\r\nVersion=5.2\r\nDescription=Xshell session file\r\n"
        "[CONNECTION]\r\nHost=192.0.2.1\r\nPort=2200\r\nProtocol=SSH\r\nDescription=测试说明\r\n"
        "[CONNECTION:AUTHENTICATION]\r\nUserName=alice\r\nMethod=0\r\nPassword=\r\nPassphrase=\r\n"
        "[TERMINAL]\r\nCols=90\r\nRows=30\r\n"
        "[TERMINAL:WINDOW]\r\nFontFace=Courier New\r\nFontSize=11\r\nColorScheme=XTerm\r\n"
        "[LOGGING]\r\nAutoStart=1\r\nFilePath=log_%n.txt\r\nOverwrite=0\r\nTimestamp=1\r\n"
        "[CONNECTION:SSH]\r\nForwardX11=1\r\nForwardToXmanager=1\r\nDisplay=192.0.2.50:2.1\r\n"
        "[Custom]\r\nKeepMe=Yes\r\n";
    write_file_utf8(path, fixture);
    Profile p;
    bool id_added = false;
    CHECK(xsh_profile_load(path, &p, &id_added) == XSH_LOAD_OK);
    CHECK(id_added);
    CHECK(p.id[0] != 0);
    CHECK_STR_EQ(p.name, "Fixture");
    CHECK_STR_EQ(p.host, "192.0.2.1");
    CHECK(p.port == 2200);
    CHECK_STR_EQ(p.username, "alice");
    CHECK_STR_EQ(p.description, "测试说明");
    CHECK(p.cols == 90 && p.rows == 30);
    CHECK_STR_EQ(p.font_family, "Courier New");
    CHECK(p.font_size == 11);
    CHECK(p.log_auto);
    CHECK_STR_EQ(p.log_template, "log_%n.txt");
    CHECK(!p.log_overwrite);
    CHECK(p.log_timestamps);
    CHECK(p.forward_x11);
    CHECK_STR_EQ(p.x11_display, "192.0.2.50:2.1");
    CHECK(p.cmd_detect_mode == PLEX_CMD_DETECT_PROMPT);
    CHECK_STR_EQ(p.color_scheme, "xterm");
    CHECK(p.xsh_utf8);

    profile_set_password(&p, "secret-pw", true);
    str_copy(p.key_path, sizeof p.key_path, "C:\\keys\\id_rsa");
    p.auth_method = PLEX_AUTH_PUBLICKEY;
    profile_set_passphrase(&p, "key-pass", true);
    str_copy(p.color_scheme, sizeof p.color_scheme, "classic");
    p.cursor_style = 2;
    p.cmd_detect_mode = PLEX_CMD_DETECT_OSC133;
    p.log_format = PLEX_LOG_HTML;
    StrBuf err;
    sb_init(&err);
    CHECK(xsh_profile_write(path, &p, p.xsh_utf8, path, &err));
    CHECK(err.len == 0);
    sb_free(&err);

    char *raw = read_file_utf8(path, NULL);
    CHECK(raw != NULL);
    if (raw) {
        CHECK(strstr(raw, "[Custom]") != NULL && strstr(raw, "KeepMe=Yes") != NULL);
        CHECK(strstr(raw, "Version=0.1.0") != NULL);
        CHECK(strstr(raw, "Description=PlexShell session file") != NULL);
        CHECK(strstr(raw, "Xshell session file") == NULL);
        CHECK(strstr(raw, "secret-pw") == NULL);
        CHECK(strstr(raw, "key-pass") == NULL);
        CHECK(strstr(raw, "Description=测试说明") != NULL);
        CHECK(strstr(raw, "[PlexShell]") != NULL);
        CHECK(strstr(raw, "CursorStyle=2") != NULL);
        CHECK(strstr(raw, "CmdDetectMode=osc133") != NULL);
        CHECK(strstr(raw, "LogFormat=html") != NULL);
        CHECK(strstr(raw, "ForwardX11=1") != NULL);
        CHECK(strstr(raw, "ForwardToXmanager=0") != NULL);
        CHECK(strstr(raw, "Display=192.0.2.50:2.1") != NULL);
        free(raw);
    }

    Profile q;
    bool id_added2 = true;
    CHECK(xsh_profile_load(path, &q, &id_added2) == XSH_LOAD_OK);
    CHECK(!id_added2);
    CHECK_STR_EQ(q.id, p.id);
    char pw[128] = "";
    CHECK(profile_get_password(&q, pw, sizeof pw));
    CHECK_STR_EQ(pw, "secret-pw");
    char pp[128] = "";
    CHECK(profile_get_passphrase(&q, pp, sizeof pp));
    CHECK_STR_EQ(pp, "key-pass");
    CHECK(q.auth_method == PLEX_AUTH_PUBLICKEY);
    CHECK_STR_EQ(q.key_path, "C:\\keys\\id_rsa");
    CHECK_STR_EQ(q.description, "测试说明");
    CHECK(q.xsh_utf8);
    CHECK_STR_EQ(q.color_scheme, "classic");
    CHECK(q.cursor_style == 2);
    CHECK(q.cmd_detect_mode == PLEX_CMD_DETECT_OSC133);
    CHECK(q.log_format == PLEX_LOG_HTML);
    CHECK_STR_EQ(p.encoding, "UTF-8");
    CHECK_STR_EQ(q.encoding, "UTF-8");
    str_copy(p.encoding, sizeof p.encoding, "GBK");
    sb_init(&err);
    CHECK(xsh_profile_write(path, &p, p.xsh_utf8, path, &err));
    sb_free(&err);
    raw = read_file_utf8(path, NULL);
    CHECK(raw != NULL && strstr(raw, "CodePage=936") != NULL);
    free(raw);
    CHECK(xsh_profile_load(path, &q, &id_added2) == XSH_LOAD_OK);
    CHECK_STR_EQ(q.encoding, "GBK");
    CHECK(!q.log_overwrite && q.log_timestamps && q.log_auto);
    CHECK(q.forward_x11);
    CHECK_STR_EQ(q.x11_display, "192.0.2.50:2.1");

    wchar_t serial[MAX_PATH];
    _snwprintf(serial, MAX_PATH, L"%ls\\Serial.xsh", dir);
    write_file_utf8(serial,
                    "[CONNECTION]\r\nProtocol=SERIAL\r\nHost=\r\nPort=0\r\nDescription=串口会话\r\n"
                    "[CONNECTION:SERIAL]\r\nBaudRate=12\r\nStopBits=2\r\nFlowCtrl=2\r\nParity=2\r\n"
                    "DataBits=3\r\nComPort=3\r\n");
    Profile sp;
    CHECK(xsh_profile_load(serial, &sp, NULL) == XSH_LOAD_OK);
    CHECK(sp.protocol == PLEX_PROTO_SERIAL);
    CHECK(sp.serial_baud == 115200);
    CHECK(sp.serial_data_bits == 8);
    CHECK(sp.serial_stop_bits == 2);
    CHECK(sp.serial_parity == 2);
    CHECK(sp.serial_flow == 2);
    CHECK_STR_EQ(sp.serial_port, "COM3");
    CHECK_STR_EQ(sp.name, "Serial");
    {
        StrBuf serr;
        sb_init(&serr);
        CHECK(profile_is_valid(&sp, &serr));
        CHECK(serr.len == 0);
        sb_free(&serr);
    }
    sb_init(&err);
    CHECK(xsh_profile_write(serial, &sp, sp.xsh_utf8, serial, &err));
    CHECK(err.len == 0);
    sb_free(&err);
    {
        char *sraw = read_file_utf8(serial, NULL);
        CHECK(sraw != NULL);
        if (sraw) {
            CHECK(strstr(sraw, "Protocol=SERIAL") != NULL);
            CHECK(strstr(sraw, "BaudRate=12") != NULL);
            CHECK(strstr(sraw, "ComPort=3") != NULL);
            CHECK(strstr(sraw, "DataBits=3") != NULL);
            CHECK(strstr(sraw, "StopBits=2") != NULL);
            CHECK(strstr(sraw, "Parity=2") != NULL);
            CHECK(strstr(sraw, "FlowCtrl=2") != NULL);
            free(sraw);
        }
    }
    Profile sp2;
    CHECK(xsh_profile_load(serial, &sp2, NULL) == XSH_LOAD_OK);
    CHECK(sp2.protocol == PLEX_PROTO_SERIAL);
    CHECK(sp2.serial_baud == 115200);
    CHECK(sp2.serial_data_bits == 8);
    CHECK(sp2.serial_stop_bits == 2);
    CHECK(sp2.serial_parity == 2);
    CHECK(sp2.serial_flow == 2);
    CHECK_STR_EQ(sp2.serial_port, "COM3");

    wchar_t serialpipe[MAX_PATH];
    _snwprintf(serialpipe, MAX_PATH, L"%ls\\SerialPipe.xsh", dir);
    write_file_utf8(serialpipe,
                    "[CONNECTION]\r\nProtocol=SERIAL\r\nHost=\r\n"
                    "[CONNECTION:SERIAL]\r\nBaudRate=6\r\nComPort=\\\\.\\pipe\\env-test\r\n");
    Profile spp;
    CHECK(xsh_profile_load(serialpipe, &spp, NULL) == XSH_LOAD_OK);
    CHECK(spp.protocol == PLEX_PROTO_SERIAL);
    CHECK(spp.serial_baud == 9600);
    CHECK_STR_EQ(spp.serial_port, "\\\\.\\pipe\\env-test");
    sb_init(&err);
    CHECK(xsh_profile_write(serialpipe, &spp, spp.xsh_utf8, serialpipe, &err));
    sb_free(&err);
    {
        char *praw = read_file_utf8(serialpipe, NULL);
        CHECK(praw != NULL);
        if (praw) {
            CHECK(strstr(praw, "ComPort=\\\\.\\pipe\\env-test") != NULL);
            free(praw);
        }
    }
    Profile spp2;
    CHECK(xsh_profile_load(serialpipe, &spp2, NULL) == XSH_LOAD_OK);
    CHECK_STR_EQ(spp2.serial_port, "\\\\.\\pipe\\env-test");

    wchar_t unsupported[MAX_PATH];
    _snwprintf(unsupported, MAX_PATH, L"%ls\\Rlogin.xsh", dir);
    write_file_utf8(unsupported, "[CONNECTION]\r\nProtocol=RLOGIN\r\nHost=x\r\n");
    Profile up;
    CHECK(xsh_profile_load(unsupported, &up, NULL) == XSH_LOAD_SKIP);

    wchar_t fresh[MAX_PATH];
    _snwprintf(fresh, MAX_PATH, L"%ls\\Fresh.xsh", dir);
    Profile fp;
    profile_init_defaults(&fp);
    char *id = make_id();
    str_copy(fp.id, sizeof fp.id, id);
    free(id);
    str_copy(fp.name, sizeof fp.name, "Fresh");
    str_copy(fp.host, sizeof fp.host, "192.0.2.9");
    fp.port = 22;
    sb_init(&err);
    CHECK(xsh_profile_write(fresh, &fp, false, NULL, &err));
    sb_free(&err);
    Profile fr;
    bool added3 = true;
    CHECK(xsh_profile_load(fresh, &fr, &added3) == XSH_LOAD_OK);
    CHECK(!added3 && strcmp(fr.id, fp.id) == 0);
    CHECK_STR_EQ(fr.host, "192.0.2.9");
    CHECK_STR_EQ(fr.name, "Fresh");
}

static void test_x11_display(void) {
    X11Display xd;
    char err[128] = "";
    CHECK(x11_parse_display("localhost:0.0", &xd, err, sizeof err));
    CHECK_STR_EQ(xd.host, "localhost");
    CHECK(xd.port == 6000 && xd.screen == 0);
    CHECK(x11_parse_display("127.0.0.1:10.2", &xd, err, sizeof err));
    CHECK_STR_EQ(xd.host, "127.0.0.1");
    CHECK(xd.port == 6010 && xd.screen == 2);
    CHECK(x11_parse_display(":1", &xd, err, sizeof err));
    CHECK_STR_EQ(xd.host, "localhost");
    CHECK(xd.port == 6001 && xd.screen == 0);
    CHECK(x11_parse_display("unix:0", &xd, err, sizeof err));
    CHECK_STR_EQ(xd.host, "localhost");
    CHECK(x11_parse_display("[::1]:2.1", &xd, err, sizeof err));
    CHECK_STR_EQ(xd.host, "::1");
    CHECK(xd.port == 6002 && xd.screen == 1);
    CHECK(x11_parse_display("  myhost:3  ", &xd, err, sizeof err));
    CHECK_STR_EQ(xd.host, "myhost");
    CHECK(xd.port == 6003 && xd.screen == 0);
    CHECK(x11_parse_display("host/unix:4", &xd, err, sizeof err));
    CHECK_STR_EQ(xd.host, "host");
    CHECK(xd.port == 6004);
    CHECK(!x11_parse_display("", &xd, err, sizeof err) && err[0] != 0);
    CHECK(!x11_parse_display("localhost", &xd, err, sizeof err));
    CHECK(!x11_parse_display("localhost:", &xd, err, sizeof err));
    CHECK(!x11_parse_display("localhost:abc", &xd, err, sizeof err));
    CHECK(!x11_parse_display("localhost:0.x", &xd, err, sizeof err));
    CHECK(!x11_parse_display("localhost:59536", &xd, err, sizeof err));
    CHECK(!x11_parse_display("::1:0", &xd, err, sizeof err));

    Profile p;
    profile_init_defaults(&p);
    CHECK(!p.forward_x11);
    CHECK_STR_EQ(p.x11_display, "localhost:0.0");
}

static void test_fwd_rules_xsh(void) {
    Profile defp;
    profile_init_defaults(&defp);
    CHECK(defp.fwd_count == 0);

    wchar_t dir[MAX_PATH];
    _snwprintf(dir, MAX_PATH, L"%ls\\fwd_round", g_tmp);
    CreateDirectoryW(dir, NULL);
    wchar_t path[MAX_PATH];
    _snwprintf(path, MAX_PATH, L"%ls\\Tunnel.xsh", dir);
    const char *fixture =
        "[SessionInfo]\r\nVersion=5.2\r\nDescription=Xshell session file\r\n"
        "[CONNECTION]\r\nHost=192.0.2.10\r\nPort=22\r\nProtocol=SSH\r\nDescription=隧道测试\r\n"
        "[CONNECTION:AUTHENTICATION]\r\nUserName=alice\r\nMethod=0\r\n"
        "[CONNECTION:SSH]\r\nFwdReqCount=3\r\n"
        "FwdReq_0_Incoming=0\r\nFwdReq_0_Source=localhost\r\nFwdReq_0_Port=8080\r\nFwdReq_0_LocalOnly=0\r\n"
        "FwdReq_0_Host=127.0.0.1\r\nFwdReq_0_HostPort=80\r\nFwdReq_0_Description=Web\r\n"
        "FwdReq_1_Incoming=1\r\nFwdReq_1_Source=0.0.0.0\r\nFwdReq_1_Port=9000\r\nFwdReq_1_LocalOnly=1\r\n"
        "FwdReq_1_Host=localhost\r\nFwdReq_1_HostPort=3000\r\nFwdReq_1_Description=Remote HTTP\r\n"
        "FwdReq_2_Incoming=2\r\nFwdReq_2_Source=\r\nFwdReq_2_Port=1080\r\nFwdReq_2_LocalOnly=1\r\n"
        "FwdReq_2_Host=\r\nFwdReq_2_HostPort=0\r\nFwdReq_2_Description=代理\r\n";
    write_file_utf8(path, fixture);
    Profile p;
    CHECK(xsh_profile_load(path, &p, NULL) == XSH_LOAD_OK);
    CHECK(p.fwd_count == 3);
    CHECK(p.fwd_rules[0].type == PLEX_FWD_LOCAL);
    CHECK_STR_EQ(p.fwd_rules[0].source, "localhost");
    CHECK(p.fwd_rules[0].port == 8080);
    CHECK(!p.fwd_rules[0].local_only);
    CHECK_STR_EQ(p.fwd_rules[0].host, "127.0.0.1");
    CHECK(p.fwd_rules[0].target_port == 80);
    CHECK_STR_EQ(p.fwd_rules[0].description, "Web");
    CHECK(p.fwd_rules[1].type == PLEX_FWD_REMOTE);
    CHECK_STR_EQ(p.fwd_rules[1].source, "0.0.0.0");
    CHECK(p.fwd_rules[1].port == 9000);
    CHECK(p.fwd_rules[1].local_only);
    CHECK_STR_EQ(p.fwd_rules[1].host, "localhost");
    CHECK(p.fwd_rules[1].target_port == 3000);
    CHECK_STR_EQ(p.fwd_rules[1].description, "Remote HTTP");
    CHECK(p.fwd_rules[2].type == PLEX_FWD_DYNAMIC);
    CHECK_STR_EQ(p.fwd_rules[2].source, "");
    CHECK(p.fwd_rules[2].port == 1080);
    CHECK(p.fwd_rules[2].local_only);
    CHECK_STR_EQ(p.fwd_rules[2].host, "");
    CHECK(p.fwd_rules[2].target_port == 0);
    CHECK_STR_EQ(p.fwd_rules[2].description, "代理");

    /* Rewrite with a single edited rule: stale FwdReq_* keys must disappear. */
    p.fwd_count = 1;
    str_copy(p.fwd_rules[0].description, sizeof p.fwd_rules[0].description, "网页转发");
    p.fwd_rules[0].local_only = true;
    StrBuf err;
    sb_init(&err);
    CHECK(xsh_profile_write(path, &p, p.xsh_utf8, path, &err));
    CHECK(err.len == 0);
    sb_free(&err);
    char *raw = read_file_utf8(path, NULL);
    CHECK(raw != NULL);
    if (raw) {
        CHECK(strstr(raw, "FwdReqCount=1") != NULL);
        CHECK(strstr(raw, "FwdReq_0_Incoming=0") != NULL);
        CHECK(strstr(raw, "FwdReq_0_Source=localhost") != NULL);
        CHECK(strstr(raw, "FwdReq_0_Port=8080") != NULL);
        CHECK(strstr(raw, "FwdReq_0_LocalOnly=1") != NULL);
        CHECK(strstr(raw, "FwdReq_0_Host=127.0.0.1") != NULL);
        CHECK(strstr(raw, "FwdReq_0_HostPort=80") != NULL);
        CHECK(strstr(raw, "FwdReq_0_Description=网页转发") != NULL);
        CHECK(strstr(raw, "FwdReq_1_") == NULL);
        CHECK(strstr(raw, "FwdReq_2_") == NULL);
        free(raw);
    }
    Profile q;
    CHECK(xsh_profile_load(path, &q, NULL) == XSH_LOAD_OK);
    CHECK(q.fwd_count == 1);
    CHECK(q.fwd_rules[0].local_only);
    CHECK_STR_EQ(q.fwd_rules[0].description, "网页转发");

    /* Write back a Dynamic rule and verify Xshell-compatible empty target fields. */
    q.fwd_count = 2;
    q.fwd_rules[1].type = PLEX_FWD_DYNAMIC;
    q.fwd_rules[1].source[0] = 0;
    q.fwd_rules[1].port = 1080;
    q.fwd_rules[1].local_only = false;
    q.fwd_rules[1].host[0] = 0;
    q.fwd_rules[1].target_port = 0;
    str_copy(q.fwd_rules[1].description, sizeof q.fwd_rules[1].description, "SOCKS");
    sb_init(&err);
    CHECK(xsh_profile_write(path, &q, q.xsh_utf8, path, &err));
    CHECK(err.len == 0);
    sb_free(&err);
    raw = read_file_utf8(path, NULL);
    CHECK(raw != NULL);
    if (raw) {
        CHECK(strstr(raw, "FwdReqCount=2") != NULL);
        CHECK(strstr(raw, "FwdReq_1_Incoming=2") != NULL);
        CHECK(strstr(raw, "FwdReq_1_Port=1080") != NULL);
        CHECK(strstr(raw, "FwdReq_1_LocalOnly=0") != NULL);
        CHECK(strstr(raw, "FwdReq_1_Host=\r\n") != NULL);
        CHECK(strstr(raw, "FwdReq_1_HostPort=0") != NULL);
        CHECK(strstr(raw, "FwdReq_1_Description=SOCKS") != NULL);
        free(raw);
    }
    Profile r;
    CHECK(xsh_profile_load(path, &r, NULL) == XSH_LOAD_OK);
    CHECK(r.fwd_count == 2);
    CHECK(r.fwd_rules[1].type == PLEX_FWD_DYNAMIC);
    CHECK_STR_EQ(r.fwd_rules[1].host, "");
    CHECK(r.fwd_rules[1].target_port == 0);
    CHECK_STR_EQ(r.fwd_rules[1].description, "SOCKS");
}

static void test_proxy_xsh(void) {
    Profile defp;
    profile_init_defaults(&defp);
    CHECK(!defp.proxy_enabled);
    CHECK(defp.proxy_type == PLEX_PROXY_SOCKS5);
    CHECK_STR_EQ(defp.proxy_host, "");
    CHECK(defp.proxy_port == 1080);
    CHECK(!defp.remember_proxy_pass);

    wchar_t dir[MAX_PATH];
    _snwprintf(dir, MAX_PATH, L"%ls\\proxy_round", g_tmp);
    CreateDirectoryW(dir, NULL);
    wchar_t path[MAX_PATH];
    _snwprintf(path, MAX_PATH, L"%ls\\Proxy.xsh", dir);

    char enc[1024] = "";
    CHECK(xsh_password_encrypt("s3cret", enc, sizeof enc));

    char fixture[2048];
    snprintf(fixture, sizeof fixture,
             "[SessionInfo]\r\nVersion=5.2\r\nDescription=Xshell session file\r\n"
             "[CONNECTION]\r\nHost=192.0.2.20\r\nPort=22\r\nProtocol=SSH\r\nDescription=代理测试\r\n"
             "[CONNECTION:AUTHENTICATION]\r\nUserName=alice\r\nMethod=0\r\n"
             "[CONNECTION:PROXY]\r\nStartUp=1\r\nProxy=proxy.example.com:1080\r\n"
             "[PlexShell]\r\nId=11111111-2222-3333-4444-555555555555\r\n"
             "ProxyType=3\r\nProxyHost=proxy.example.com\r\nProxyPort=8080\r\nProxyUser=bob\r\nProxyPass=%s\r\n",
             enc);
    write_file_utf8(path, fixture);
    Profile p;
    CHECK(xsh_profile_load(path, &p, NULL) == XSH_LOAD_OK);
    CHECK(p.proxy_enabled);
    CHECK(p.proxy_type == PLEX_PROXY_HTTP);
    CHECK_STR_EQ(p.proxy_host, "proxy.example.com");
    CHECK(p.proxy_port == 8080);
    CHECK_STR_EQ(p.proxy_user, "bob");
    CHECK(p.remember_proxy_pass);
    char plain[512] = "";
    CHECK(profile_get_proxy_password(&p, plain, sizeof plain));
    CHECK_STR_EQ(plain, "s3cret");
    SecureZeroMemory(plain, sizeof plain);

    /* Write back with SOCKS4A and verify encrypted password (no plaintext). */
    p.proxy_type = PLEX_PROXY_SOCKS4A;
    p.proxy_port = 1081;
    StrBuf err;
    sb_init(&err);
    CHECK(xsh_profile_write(path, &p, p.xsh_utf8, path, &err));
    CHECK(err.len == 0);
    sb_free(&err);
    char *raw = read_file_utf8(path, NULL);
    CHECK(raw != NULL);
    if (raw) {
        CHECK(strstr(raw, "StartUp=1") != NULL);
        CHECK(strstr(raw, "Proxy=proxy.example.com:1081") != NULL);
        CHECK(strstr(raw, "ProxyType=2") != NULL);
        CHECK(strstr(raw, "ProxyHost=proxy.example.com") != NULL);
        CHECK(strstr(raw, "ProxyPort=1081") != NULL);
        CHECK(strstr(raw, "ProxyUser=bob") != NULL);
        CHECK(strstr(raw, "ProxyPass=") != NULL);
        CHECK(strstr(raw, "s3cret") == NULL);
        free(raw);
    }
    Profile q;
    CHECK(xsh_profile_load(path, &q, NULL) == XSH_LOAD_OK);
    CHECK(q.proxy_enabled && q.proxy_type == PLEX_PROXY_SOCKS4A && q.proxy_port == 1081);
    plain[0] = 0;
    CHECK(profile_get_proxy_password(&q, plain, sizeof plain));
    CHECK_STR_EQ(plain, "s3cret");
    SecureZeroMemory(plain, sizeof plain);

    /* Disable and clear proxy: private fields and encrypted password disappear. */
    Profile c;
    profile_init_defaults(&c);
    str_copy(c.id, sizeof c.id, q.id);
    str_copy(c.name, sizeof c.name, "Proxy");
    str_copy(c.host, sizeof c.host, "192.0.2.20");
    StrBuf err2;
    sb_init(&err2);
    CHECK(xsh_profile_write(path, &c, true, path, &err2));
    CHECK(err2.len == 0);
    sb_free(&err2);
    raw = read_file_utf8(path, NULL);
    CHECK(raw != NULL);
    if (raw) {
        CHECK(strstr(raw, "StartUp=0") != NULL);
        CHECK(strstr(raw, "ProxyHost=") == NULL);
        CHECK(strstr(raw, "ProxyPass=") == NULL);
        free(raw);
    }

    /* Legacy-style fallback: only [CONNECTION:PROXY] StartUp=1 Proxy=host:port. */
    const char *legacy =
        "[CONNECTION]\r\nHost=192.0.2.21\r\nPort=22\r\nProtocol=SSH\r\n"
        "[CONNECTION:PROXY]\r\nStartUp=1\r\nProxy=10.0.0.5:1088\r\n";
    write_file_utf8(path, legacy);
    Profile l;
    CHECK(xsh_profile_load(path, &l, NULL) == XSH_LOAD_OK);
    CHECK(l.proxy_enabled);
    CHECK_STR_EQ(l.proxy_host, "10.0.0.5");
    CHECK(l.proxy_port == 1088);

    /* Profile proxy password helpers (DPAPI). */
    Profile s;
    profile_init_defaults(&s);
    profile_set_proxy_password(&s, "pw123", true);
    CHECK(s.remember_proxy_pass);
    plain[0] = 0;
    CHECK(profile_get_proxy_password(&s, plain, sizeof plain));
    CHECK_STR_EQ(plain, "pw123");
    SecureZeroMemory(plain, sizeof plain);
    profile_set_proxy_password(&s, "pw123", false);
    CHECK(!s.remember_proxy_pass);
    CHECK(!profile_get_proxy_password(&s, plain, sizeof plain));
}


typedef struct {
    char buf[2048];
    size_t len;
} LoginCapture;

static void login_capture_cb(void *ctx, const char *data, size_t len) {
    LoginCapture *c = (LoginCapture *)ctx;
    size_t n = len;
    if (c->len + n >= sizeof c->buf) n = sizeof c->buf - 1 - c->len;
    if (n) memcpy(c->buf + c->len, data, n);
    c->len += n;
    c->buf[c->len] = 0;
}

static void test_login_script(void) {
    Profile defp;
    profile_init_defaults(&defp);
    CHECK(!defp.use_expect_send);
    CHECK(defp.expect_send_count == 0);
    CHECK(!defp.use_init_script);
    CHECK_STR_EQ(defp.script_path, "");

    Profile p;
    profile_init_defaults(&p);
    p.use_expect_send = true;
    p.expect_send_count = 2;
    str_copy(p.expect_send[0].expect, sizeof p.expect_send[0].expect, "ogin:");
    str_copy(p.expect_send[0].send, sizeof p.expect_send[0].send, "root");
    str_copy(p.expect_send[1].expect, sizeof p.expect_send[1].expect, "assword:");
    str_copy(p.expect_send[1].send, sizeof p.expect_send[1].send, "p@ss");

    LoginMatcher m;
    LoginCapture cap;
    memset(&cap, 0, sizeof cap);
    login_matcher_reset(&m, &p);
    login_matcher_feed(&m, &p, "Welcome\r\nLOGIN: ", 15, login_capture_cb, &cap);
    CHECK_STR_EQ(cap.buf, "root\r");
    CHECK(!m.done);
    login_matcher_feed(&m, &p, "Pass", 4, login_capture_cb, &cap);
    CHECK_STR_EQ(cap.buf, "root\r");
    login_matcher_feed(&m, &p, "word: ", 6, login_capture_cb, &cap);
    CHECK_STR_EQ(cap.buf, "root\rp@ss\r");
    CHECK(m.done);
    cap.len = 0;
    cap.buf[0] = 0;
    login_matcher_feed(&m, &p, "ogin: assword: ", 15, login_capture_cb, &cap);
    CHECK_STR_EQ(cap.buf, "");

    /* Multiple rules matched in one chunk; reset restarts matching. */
    memset(&cap, 0, sizeof cap);
    login_matcher_reset(&m, &p);
    login_matcher_feed(&m, &p, "login: Password: ", 17, login_capture_cb, &cap);
    CHECK_STR_EQ(cap.buf, "root\rp@ss\r");
    CHECK(m.done);
    memset(&cap, 0, sizeof cap);
    login_matcher_reset(&m, &p);
    login_matcher_feed(&m, &p, "xxlogin:", 8, login_capture_cb, &cap);
    CHECK_STR_EQ(cap.buf, "root\r");

    /* Send text ending in CR is not sent with a duplicate CR. */
    Profile q;
    profile_init_defaults(&q);
    q.use_expect_send = true;
    q.expect_send_count = 1;
    str_copy(q.expect_send[0].expect, sizeof q.expect_send[0].expect, "ready>");
    str_copy(q.expect_send[0].send, sizeof q.expect_send[0].send, "run\r");
    memset(&cap, 0, sizeof cap);
    login_matcher_reset(&m, &q);
    login_matcher_feed(&m, &q, "ready>", 6, login_capture_cb, &cap);
    CHECK_STR_EQ(cap.buf, "run\r");

    /* Disabled rules never send. */
    q.use_expect_send = false;
    memset(&cap, 0, sizeof cap);
    login_matcher_reset(&m, &q);
    login_matcher_feed(&m, &q, "ready>", 6, login_capture_cb, &cap);
    CHECK_STR_EQ(cap.buf, "");

    /* Long expect split across many chunks: keep suffix buffer bounded. */
    Profile lr;
    profile_init_defaults(&lr);
    lr.use_expect_send = true;
    lr.expect_send_count = 1;
    char longexp[100];
    memset(longexp, 'a', sizeof longexp - 1);
    longexp[sizeof longexp - 1] = 0;
    str_copy(lr.expect_send[0].expect, sizeof lr.expect_send[0].expect, longexp);
    str_copy(lr.expect_send[0].send, sizeof lr.expect_send[0].send, "hit");
    memset(&cap, 0, sizeof cap);
    login_matcher_reset(&m, &lr);
    for (int i = 0; i < 300; i++) login_matcher_feed(&m, &lr, "b", 1, login_capture_cb, &cap);
    CHECK_STR_EQ(cap.buf, "");
    login_matcher_feed(&m, &lr, longexp, strlen(longexp), login_capture_cb, &cap);
    CHECK_STR_EQ(cap.buf, "hit\r");

    /* Command script lines: trim, skip blank and '#' comments. */
    const char *script = "# comment\r\n\r\n  ls -la  \r\necho hi\n# tail\n";
    const char *cur = script;
    char line[128];
    CHECK(login_script_next_command(&cur, line, sizeof line));
    CHECK_STR_EQ(line, "ls -la");
    CHECK(login_script_next_command(&cur, line, sizeof line));
    CHECK_STR_EQ(line, "echo hi");
    CHECK(!login_script_next_command(&cur, line, sizeof line));

    /* UTF-8 BOM script file read. */
    wchar_t dir[MAX_PATH];
    _snwprintf(dir, MAX_PATH, L"%ls\\logon_round", g_tmp);
    CreateDirectoryW(dir, NULL);
    wchar_t script_w[MAX_PATH];
    _snwprintf(script_w, MAX_PATH, L"%ls\\Login.txt", dir);
    write_file_utf8(script_w, "\xEF\xBB\xBF# header\r\nwhoami\r\n");
    char *spath = wide_to_utf8(script_w);
    size_t slen = 0;
    char *stext = login_script_read_file(spath, &slen);
    CHECK(stext != NULL);
    if (stext) {
        cur = stext;
        CHECK(login_script_next_command(&cur, line, sizeof line));
        CHECK_STR_EQ(line, "whoami");
        CHECK(!login_script_next_command(&cur, line, sizeof line));
        free(stext);
    }
    free(spath);

    /* .xsh round trip: Xshell-style ExpectSend_Expect_/ExpectSend_Send_ keys. */
    wchar_t path[MAX_PATH];
    _snwprintf(path, MAX_PATH, L"%ls\\Logon.xsh", dir);
    const char *fixture =
        "[SessionInfo]\r\nVersion=5.2\r\nDescription=Xshell session file\r\n"
        "[CONNECTION]\r\nHost=192.0.2.30\r\nPort=22\r\nProtocol=SSH\r\nDescription=\xE7\x99\xBB\xE5\xBD\x95\xE8\x84\x9A\xE6\x9C\xAC\r\n"
        "[CONNECTION:AUTHENTICATION]\r\nUserName=alice\r\nMethod=0\r\n"
        "UseExpectSend=1\r\nExpectSend_Count=2\r\n"
        "ExpectSend_Expect_0=ogin:\r\nExpectSend_Send_0=root\r\n"
        "ExpectSend_Expect_1=assword:\r\nExpectSend_Send_1=p@ss\r\n"
        "UseInitScript=1\r\nScriptPath=D:\\scripts\\login.txt\r\n"
        "[PlexShell]\r\nId=22222222-3333-4444-5555-666666666666\r\n";
    write_file_utf8(path, fixture);
    Profile xp;
    CHECK(xsh_profile_load(path, &xp, NULL) == XSH_LOAD_OK);
    CHECK(xp.use_expect_send);
    CHECK(xp.expect_send_count == 2);
    CHECK_STR_EQ(xp.expect_send[0].expect, "ogin:");
    CHECK_STR_EQ(xp.expect_send[0].send, "root");
    CHECK_STR_EQ(xp.expect_send[1].expect, "assword:");
    CHECK_STR_EQ(xp.expect_send[1].send, "p@ss");
    CHECK(xp.use_init_script);
    CHECK_STR_EQ(xp.script_path, "D:\\scripts\\login.txt");

    /* Shrink to one rule and rewrite: stale rule keys are removed. */
    xp.expect_send_count = 1;
    memset(&xp.expect_send[1], 0, sizeof xp.expect_send[1]);
    xp.script_path[0] = 0;
    xp.use_init_script = false;
    StrBuf err;
    sb_init(&err);
    CHECK(xsh_profile_write(path, &xp, true, path, &err));
    CHECK(err.len == 0);
    sb_free(&err);
    char *raw = read_file_utf8(path, NULL);
    CHECK(raw != NULL);
    if (raw) {
        CHECK(strstr(raw, "UseExpectSend=1") != NULL);
        CHECK(strstr(raw, "ExpectSend_Count=1") != NULL);
        CHECK(strstr(raw, "ExpectSend_Expect_0=ogin:") != NULL);
        CHECK(strstr(raw, "ExpectSend_Send_0=root") != NULL);
        CHECK(strstr(raw, "ExpectSend_Expect_1=") == NULL);
        CHECK(strstr(raw, "ExpectSend_Send_1=") == NULL);
        CHECK(strstr(raw, "UseInitScript=0") != NULL);
        CHECK(strstr(raw, "ScriptPath=D:\\scripts\\login.txt") == NULL);
        free(raw);
    }
    Profile xq;
    CHECK(xsh_profile_load(path, &xq, NULL) == XSH_LOAD_OK);
    CHECK(xq.use_expect_send);
    CHECK(xq.expect_send_count == 1);
    CHECK_STR_EQ(xq.expect_send[0].expect, "ogin:");
    CHECK_STR_EQ(xq.expect_send[0].send, "root");
    CHECK(!xq.use_init_script);
    CHECK_STR_EQ(xq.script_path, "");

    /* Legacy ExpectSend_<n>_Expect / ExpectSend_<n>_Send variant also loads. */
    const char *legacy =
        "[CONNECTION]\r\nHost=192.0.2.31\r\nPort=22\r\nProtocol=SSH\r\n"
        "[CONNECTION:AUTHENTICATION]\r\nUserName=bob\r\nMethod=0\r\n"
        "UseExpectSend=1\r\nExpectSend_Count=1\r\n"
        "ExpectSend_0_Expect=login:\r\nExpectSend_0_Send=admin\r\n";
    write_file_utf8(path, legacy);
    Profile lg;
    CHECK(xsh_profile_load(path, &lg, NULL) == XSH_LOAD_OK);
    CHECK(lg.use_expect_send);
    CHECK(lg.expect_send_count == 1);
    CHECK_STR_EQ(lg.expect_send[0].expect, "login:");
    CHECK_STR_EQ(lg.expect_send[0].send, "admin");
}

static bool add_test_profile(Config *cfg, const char *name, const char *folder, const char *host) {
    Profile p;
    profile_init_defaults(&p);
    str_copy(p.name, sizeof p.name, name);
    str_copy(p.folder, sizeof p.folder, folder);
    str_copy(p.host, sizeof p.host, host);
    str_copy(p.username, sizeof p.username, "root");
    StrBuf err;
    sb_init(&err);
    bool ok = profile_add(cfg, &p, &err);
    sb_free(&err);
    return ok;
}

static void test_config_folders_links(void) {
    wchar_t dir[MAX_PATH];
    _snwprintf(dir, MAX_PATH, L"%ls\\sess_folders", g_tmp);
    char diru[512];
    dir_to_utf8(dir, diru, sizeof diru);

    Config *cfg = xcalloc(1, sizeof(Config));
    config_defaults(cfg);
    str_copy(cfg->session_dir, sizeof cfg->session_dir, diru);
    CHECK(config_load_sessions_from_dir(cfg, diru));
    CHECK(cfg->profile_count == 0);
    CHECK(cfg->session_folder_count == 0);

    CHECK(add_test_profile(cfg, "Alpha", "", "10.0.0.1"));
    CHECK(add_test_profile(cfg, "Beta", "office", "10.0.0.2"));
    CHECK(add_test_profile(cfg, "Gamma", "office/sub", "10.0.0.3"));
    CHECK(add_test_profile(cfg, "Delta", "qn", "10.0.0.4"));
    CHECK(cfg->profile_count == 4);
    CHECK(cfg->session_folder_count == 3);
    CHECK_STR_EQ(cfg->session_folders[0], "office");
    CHECK_STR_EQ(cfg->session_folders[1], "office/sub");
    CHECK_STR_EQ(cfg->session_folders[2], "qn");

    int i_alpha = config_find_profile_by_name_in_folder(cfg, "Alpha", "");
    int i_beta = config_find_profile_by_name_in_folder(cfg, "Beta", "office");
    int i_gamma = config_find_profile_by_name_in_folder(cfg, "Gamma", "office/sub");
    int i_delta = config_find_profile_by_name_in_folder(cfg, "Delta", "qn");
    CHECK(i_alpha >= 0 && i_beta >= 0 && i_gamma >= 0 && i_delta >= 0);
    CHECK(config_find_profile_by_name_in_folder(cfg, "Beta", "") < 0);

    char path[1024] = "";
    CHECK(config_profile_path_utf8(cfg, i_beta, path, sizeof path));
    CHECK(strstr(path, "office") != NULL && strstr(path, "Beta.xsh") != NULL);
    wchar_t *wp = utf8_to_wide(path);
    CHECK(wp && GetFileAttributesW(wp) != INVALID_FILE_ATTRIBUTES);
    free(wp);

    /* Duplicate in the same folder is rejected, other folders are fine. */
    Profile dup = cfg->profiles[i_beta];
    dup.id[0] = 0;
    StrBuf err;
    sb_init(&err);
    CHECK(!profile_add(cfg, &dup, &err));
    CHECK(err.len > 0);
    sb_free(&err);
    CHECK(add_test_profile(cfg, "Beta", "", "10.0.0.5"));
    int i_beta_root = config_find_profile_by_name_in_folder(cfg, "Beta", "");
    CHECK(i_beta_root >= 0);
    char beta_root_path[1024] = "";
    CHECK(config_profile_path_utf8(cfg, i_beta_root, beta_root_path, sizeof beta_root_path));
    CHECK(profile_delete(cfg, i_beta_root));
    wchar_t *wbrp = utf8_to_wide(beta_root_path);
    CHECK(wbrp && GetFileAttributesW(wbrp) == INVALID_FILE_ATTRIBUTES);
    free(wbrp);
    CHECK(cfg->profile_count == 4);

    /* Rename keeps the id and removes the old file. */
    i_alpha = config_find_profile_by_name_in_folder(cfg, "Alpha", "");
    char alpha_id[PLEX_PROFILE_ID_LEN];
    str_copy(alpha_id, sizeof alpha_id, cfg->profiles[i_alpha].id);
    char old_alpha_path[1024] = "";
    CHECK(config_profile_path_utf8(cfg, i_alpha, old_alpha_path, sizeof old_alpha_path));
    Profile up = cfg->profiles[i_alpha];
    str_copy(up.name, sizeof up.name, "Alpha2");
    sb_init(&err);
    CHECK(profile_update(cfg, i_alpha, &up, &err));
    sb_free(&err);
    int i_alpha2 = config_find_profile_by_id(cfg, alpha_id);
    CHECK(i_alpha2 >= 0);
    CHECK_STR_EQ(cfg->profiles[i_alpha2].name, "Alpha2");
    wchar_t *woa = utf8_to_wide(old_alpha_path);
    CHECK(woa && GetFileAttributesW(woa) == INVALID_FILE_ATTRIBUTES);
    free(woa);
    CHECK(config_profile_path_utf8(cfg, i_alpha2, path, sizeof path));
    CHECK(strstr(path, "Alpha2.xsh") != NULL);
    wp = utf8_to_wide(path);
    CHECK(wp && GetFileAttributesW(wp) != INVALID_FILE_ATTRIBUTES);
    free(wp);

    /* Move between folders via session_move_profile. */
    i_delta = config_find_profile_by_name_in_folder(cfg, "Delta", "qn");
    char old_delta_path[1024] = "";
    CHECK(config_profile_path_utf8(cfg, i_delta, old_delta_path, sizeof old_delta_path));
    sb_init(&err);
    CHECK(sessions_move_profile(cfg, i_delta, "office/sub", &err));
    sb_free(&err);
    i_delta = config_find_profile_by_name_in_folder(cfg, "Delta", "office/sub");
    CHECK(i_delta >= 0);
    wchar_t *wod = utf8_to_wide(old_delta_path);
    CHECK(wod && GetFileAttributesW(wod) == INVALID_FILE_ATTRIBUTES);
    free(wod);

    /* Folder operations. */
    sb_init(&err);
    CHECK(sessions_create_folder(cfg, "empty", &err));
    CHECK(sessions_create_folder(cfg, "office/child", &err));
    sb_free(&err);
    wchar_t fdir[MAX_PATH];
    _snwprintf(fdir, MAX_PATH, L"%ls\\empty", dir);
    CHECK(GetFileAttributesW(fdir) != INVALID_FILE_ATTRIBUTES);
    wchar_t fini[MAX_PATH];
    _snwprintf(fini, MAX_PATH, L"%ls\\folder.ini", fdir);
    CHECK(GetFileAttributesW(fini) != INVALID_FILE_ATTRIBUTES);
    bool has_empty = false, has_child = false;
    for (int i = 0; i < cfg->session_folder_count; i++) {
        if (str_ieq(cfg->session_folders[i], "empty")) has_empty = true;
        if (str_ieq(cfg->session_folders[i], "office/child")) has_child = true;
    }
    CHECK(has_empty && has_child);

    sb_init(&err);
    CHECK(sessions_rename_folder(cfg, "empty", "empty2", &err));
    CHECK(!sessions_rename_folder(cfg, "empty2", "qn", &err));
    CHECK(!sessions_rename_folder(cfg, "empty2", "a/b", &err));
    CHECK(!sessions_rename_folder(cfg, "empty2", "bad:name", &err));
    CHECK(!sessions_delete_folder(cfg, "office", &err));
    CHECK(sessions_delete_folder(cfg, "office/child", &err));
    CHECK(sessions_delete_folder(cfg, "empty2", &err));
    sb_free(&err);
    wchar_t edir2[MAX_PATH];
    _snwprintf(edir2, MAX_PATH, L"%ls\\empty2", dir);
    CHECK(GetFileAttributesW(edir2) == INVALID_FILE_ATTRIBUTES);
    bool still_empty = false;
    for (int i = 0; i < cfg->session_folder_count; i++) {
        if (str_ieq(cfg->session_folders[i], "empty2") || str_ieq(cfg->session_folders[i], "office/child")) {
            still_empty = true;
        }
    }
    CHECK(!still_empty);

    /* Add to links moves the .xsh file into Links\. */
    i_gamma = config_find_profile_by_name_in_folder(cfg, "Gamma", "office/sub");
    CHECK(i_gamma >= 0);
    char gamma_id[PLEX_PROFILE_ID_LEN];
    str_copy(gamma_id, sizeof gamma_id, cfg->profiles[i_gamma].id);
    char old_gamma_path[1024] = "";
    CHECK(config_profile_path_utf8(cfg, i_gamma, old_gamma_path, sizeof old_gamma_path));
    sb_init(&err);
    CHECK(sessions_add_to_links(cfg, i_gamma, &err));
    sb_free(&err);
    int i_gamma_links = config_find_profile_by_id(cfg, gamma_id);
    CHECK(i_gamma_links >= 0);
    CHECK_STR_EQ(cfg->profiles[i_gamma_links].folder, "Links");
    wchar_t *wog = utf8_to_wide(old_gamma_path);
    CHECK(wog && GetFileAttributesW(wog) == INVALID_FILE_ATTRIBUTES);
    free(wog);
    CHECK(config_profile_path_utf8(cfg, i_gamma_links, path, sizeof path));
    CHECK(strstr(path, "Links") != NULL && strstr(path, "Gamma.xsh") != NULL);
    wp = utf8_to_wide(path);
    CHECK(wp && GetFileAttributesW(wp) != INVALID_FILE_ATTRIBUTES);
    free(wp);

    /* A same-named profile moved to Links gets a unique name. */
    CHECK(add_test_profile(cfg, "Gamma", "office/sub", "10.0.0.6"));
    int i_gamma2 = config_find_profile_by_name_in_folder(cfg, "Gamma", "office/sub");
    CHECK(i_gamma2 >= 0);
    sb_init(&err);
    CHECK(sessions_add_to_links(cfg, i_gamma2, &err));
    sb_free(&err);
    int i_renamed = config_find_profile_by_name_in_folder(cfg, "Gamma (2)", "Links");
    CHECK(i_renamed >= 0);

    /* Reload from disk: everything persists. */
    Config *cfg2 = xcalloc(1, sizeof(Config));
    config_defaults(cfg2);
    str_copy(cfg2->session_dir, sizeof cfg2->session_dir, diru);
    CHECK(config_load_sessions_from_dir(cfg2, diru));
    CHECK(cfg2->profile_count == cfg->profile_count);
    CHECK(config_find_profile_by_name_in_folder(cfg2, "Alpha2", "") >= 0);
    CHECK(config_find_profile_by_name_in_folder(cfg2, "Beta", "office") >= 0);
    CHECK(config_find_profile_by_name_in_folder(cfg2, "Delta", "office/sub") >= 0);
    CHECK(config_find_profile_by_name_in_folder(cfg2, "Gamma", "Links") >= 0);
    CHECK(config_find_profile_by_name_in_folder(cfg2, "Gamma (2)", "Links") >= 0);
    CHECK(config_find_profile_by_id(cfg2, gamma_id) >= 0);
    bool folder_office = false, folder_sub = false;
    for (int i = 0; i < cfg2->session_folder_count; i++) {
        if (str_ieq(cfg2->session_folders[i], "office")) folder_office = true;
        if (str_ieq(cfg2->session_folders[i], "office/sub")) folder_sub = true;
    }
    CHECK(folder_office && folder_sub);

    /* Delete a linked profile removes the file under Links\. */
    char links_del[1024] = "";
    CHECK(config_profile_path_utf8(cfg2, config_find_profile_by_name_in_folder(cfg2, "Gamma (2)", "Links"), links_del,
                                   sizeof links_del));
    CHECK(profile_delete(cfg2, config_find_profile_by_name_in_folder(cfg2, "Gamma (2)", "Links")));
    wchar_t *wld = utf8_to_wide(links_del);
    CHECK(wld && GetFileAttributesW(wld) == INVALID_FILE_ATTRIBUTES);
    free(wld);
    free(cfg2);
    free(cfg);
}

static void test_links_order_persist(void) {
    wchar_t sdir[MAX_PATH];
    _snwprintf(sdir, MAX_PATH, L"%ls\\sess_links_order", g_tmp);
    char sdiru[512];
    dir_to_utf8(sdir, sdiru, sizeof sdiru);
    Config *cfg = xcalloc(1, sizeof(Config));
    config_defaults(cfg);
    str_copy(cfg->session_dir, sizeof cfg->session_dir, sdiru);
    CHECK(config_load_sessions_from_dir(cfg, sdiru));
    CHECK(add_test_profile(cfg, "Alpha", "Links", "10.0.0.1"));
    CHECK(add_test_profile(cfg, "Beta", "Links", "10.0.0.2"));
    CHECK(add_test_profile(cfg, "Gamma", "Links", "10.0.0.3"));
    CHECK(add_test_profile(cfg, "Other", "", "10.0.0.4"));
    CHECK(cfg->link_order_count == 3);
    char ida[PLEX_PROFILE_ID_LEN], idb[PLEX_PROFILE_ID_LEN], idg[PLEX_PROFILE_ID_LEN];
    int ia = config_find_profile_by_name_in_folder(cfg, "Alpha", "Links");
    int ib = config_find_profile_by_name_in_folder(cfg, "Beta", "Links");
    int ig = config_find_profile_by_name_in_folder(cfg, "Gamma", "Links");
    CHECK(ia >= 0 && ib >= 0 && ig >= 0);
    str_copy(ida, sizeof ida, cfg->profiles[ia].id);
    str_copy(idb, sizeof idb, cfg->profiles[ib].id);
    str_copy(idg, sizeof idg, cfg->profiles[ig].id);
    CHECK_STR_EQ(cfg->link_order[0], ida);

    /* Move Gamma to the front like dragging it on the links bar. */
    int slots[PLEX_MAX_PROFILES];
    int n = 0;
    for (int i = 0; i < cfg->profile_count; i++) {
        if (str_ieq(cfg->profiles[i].folder, "Links")) slots[n++] = i;
    }
    CHECK(n == 3);
    Profile saved = cfg->profiles[slots[2]];
    for (int i = 2; i > 0; i--) cfg->profiles[slots[i]] = cfg->profiles[slots[i - 1]];
    cfg->profiles[slots[0]] = saved;
    config_sync_link_order(cfg);
    CHECK(config_save(cfg));

    Config *back = xcalloc(1, sizeof(Config));
    CHECK(config_load(back));
    CHECK(back->link_order_count == 3);
    CHECK_STR_EQ(back->link_order[0], idg);
    CHECK_STR_EQ(back->link_order[1], ida);
    CHECK_STR_EQ(back->link_order[2], idb);
    int ba = config_find_profile_by_name_in_folder(back, "Alpha", "Links");
    int bb = config_find_profile_by_name_in_folder(back, "Beta", "Links");
    int bg = config_find_profile_by_name_in_folder(back, "Gamma", "Links");
    CHECK(bg >= 0 && ba >= 0 && bb >= 0);
    CHECK(bg < ba && ba < bb);
    free(cfg);
    free(back);
}

static void test_settings_and_migration(void) {
    wchar_t sdir[MAX_PATH];
    _snwprintf(sdir, MAX_PATH, L"%ls\\sess_settings", g_tmp);
    char sdiru[512];
    dir_to_utf8(sdir, sdiru, sizeof sdiru);

    Config *cfg = xcalloc(1, sizeof(Config));
    config_defaults(cfg);
    str_copy(cfg->session_dir, sizeof cfg->session_dir, sdiru);
    cfg->mouse_middle = 2;
    cfg->mouse_right = 0;
    cfg->copy_on_select = true;
    cfg->zmodem_close_on_done = true;
    cfg->notify_auto_close = false;
    cfg->notify_timeout_sec = 15;
    cfg->notify_prompt_delay_sec = 5;
    str_copy(cfg->prompt_regexes, sizeof cfg->prompt_regexes, "^my-prompt>\\s*$\n^CUSTOM>$");
    cfg->zmodem_upload_dir[0] = 0;
    str_copy(cfg->zmodem_upload_dir, sizeof cfg->zmodem_upload_dir, "D:\\up");
    str_copy(cfg->word_delimiters, sizeof cfg->word_delimiters, ":");
    cfg->scrollback_lines = 5000;
    cfg->font_size = 12;
    str_copy(cfg->last_profile, sizeof cfg->last_profile, "id-one");
    str_copy(cfg->keybinds[0].combo, sizeof cfg->keybinds[0].combo, "Ctrl+Shift+K");
    cfg->keybinds[0].type = PLEX_KB_TYPE_STRING;
    cfg->keybinds[0].action = 0;
    str_copy(cfg->keybinds[0].param, sizeof cfg->keybinds[0].param, "echo hi\n");
    cfg->quick_cmd_count = 1;
    str_copy(cfg->quick_cmds[0].name, sizeof cfg->quick_cmds[0].name, "qc");
    str_copy(cfg->quick_cmds[0].text, sizeof cfg->quick_cmds[0].text, "ls -l");
    cfg->quick_cmds[0].enter = true;
    cfg->startup_count = 2;
    str_copy(cfg->startup_sessions[0], PLEX_PROFILE_ID_LEN, "id-one");
    str_copy(cfg->startup_sessions[1], PLEX_PROFILE_ID_LEN, "id-two");
    cfg->restore_count = 1;
    str_copy(cfg->restore_sessions[0].id, sizeof cfg->restore_sessions[0].id, "rid");
    str_copy(cfg->restore_sessions[0].name, sizeof cfg->restore_sessions[0].name, "恢复会话");
    str_copy(cfg->restore_sessions[0].host, sizeof cfg->restore_sessions[0].host, "192.0.2.44");
    cfg->restore_sessions[0].port = 2323;
    cfg->restore_sessions[0].protocol = PLEX_PROTO_TELNET;
    str_copy(cfg->restore_sessions[0].username, sizeof cfg->restore_sessions[0].username, "tuser");
    CHECK(config_save(cfg));

    wchar_t ipath[MAX_PATH];
    _snwprintf(ipath, MAX_PATH, L"%ls\\settings.ini", sdir);
    char *ini = read_file_utf8(ipath, NULL);
    CHECK(ini != NULL);
    wchar_t defipath[MAX_PATH];
    _snwprintf(defipath, MAX_PATH, L"%ls\\settings.ini", g_tmp);
    CHECK(GetFileAttributesW(defipath) == INVALID_FILE_ATTRIBUTES);
    wchar_t ptrpath[MAX_PATH];
    _snwprintf(ptrpath, MAX_PATH, L"%ls\\session_dir.txt", g_tmp);
    char *ptr = read_file_utf8(ptrpath, NULL);
    CHECK(ptr != NULL && strstr(ptr, "sess_settings") != NULL);
    free(ptr);
    if (ini) {
        CHECK(strstr(ini, "[General]") != NULL);
        CHECK(strstr(ini, "MouseMiddle=2") != NULL);
        CHECK(strstr(ini, "MouseRight=0") != NULL);
        CHECK(strstr(ini, "CopyOnSelect=1") != NULL);
        CHECK(strstr(ini, "ScrollbackLines=5000") != NULL);
        CHECK(strstr(ini, "WordDelimiters=:") != NULL);
        CHECK(strstr(ini, "SessionDir=") != NULL);
        CHECK(strstr(ini, "[Zmodem]") != NULL);
        CHECK(strstr(ini, "CloseOnDone=1") != NULL);
        CHECK(strstr(ini, "UploadDir=D:\\\\up") != NULL);
        CHECK(strstr(ini, "[Notify]") != NULL);
        CHECK(strstr(ini, "AutoClose=0") != NULL);
        CHECK(strstr(ini, "TimeoutSec=15") != NULL);
        CHECK(strstr(ini, "PromptDelaySec=5") != NULL);
        CHECK(strstr(ini, "PromptRegexes=") != NULL);
        CHECK(strstr(ini, "[KeyBinding.0]") != NULL);
        CHECK(strstr(ini, "Combo=Ctrl+Shift+K") != NULL);
        CHECK(strstr(ini, "Param=echo hi\\n") != NULL);
        CHECK(strstr(ini, "[QuickCommand.0]") != NULL);
        CHECK(strstr(ini, "Text=ls -l") != NULL);
        CHECK(strstr(ini, "[StartupSession.1]") != NULL);
        CHECK(strstr(ini, "[RestoreSession.0]") != NULL);
        CHECK(strstr(ini, "Host=192.0.2.44") != NULL);
        free(ini);
    }
    wchar_t jpath[MAX_PATH];
    _snwprintf(jpath, MAX_PATH, L"%ls\\settings.json", g_tmp);
    CHECK(GetFileAttributesW(jpath) == INVALID_FILE_ATTRIBUTES);

    Config *back = xcalloc(1, sizeof(Config));
    CHECK(config_load(back));
    CHECK_STR_EQ(back->session_dir, sdiru);
    CHECK(back->mouse_middle == 2 && back->mouse_right == 0);
    CHECK(back->copy_on_select && back->zmodem_close_on_done);
    CHECK(!back->notify_auto_close && back->notify_timeout_sec == 15);
    CHECK(back->notify_prompt_delay_sec == 5);
    CHECK_STR_EQ(back->prompt_regexes, "^my-prompt>\\s*$\n^CUSTOM>$");
    CHECK_STR_EQ(back->zmodem_upload_dir, "D:\\up");
    CHECK_STR_EQ(back->word_delimiters, ":");
    CHECK(back->scrollback_lines == 5000);
    CHECK(back->font_size == 12);
    CHECK_STR_EQ(back->last_profile, "id-one");
    CHECK(back->keybind_count == 57);
    CHECK_STR_EQ(back->keybinds[0].combo, "Ctrl+Shift+K");
    CHECK(back->keybinds[0].type == PLEX_KB_TYPE_STRING);
    CHECK_STR_EQ(back->keybinds[0].param, "echo hi\n");
    CHECK(back->quick_cmd_count == 1);
    CHECK_STR_EQ(back->quick_cmds[0].name, "qc");
    CHECK_STR_EQ(back->quick_cmds[0].text, "ls -l");
    CHECK(back->quick_cmds[0].enter);
    CHECK(back->startup_count == 2);
    CHECK_STR_EQ(back->startup_sessions[0], "id-one");
    CHECK_STR_EQ(back->startup_sessions[1], "id-two");
    CHECK(back->restore_count == 1);
    CHECK_STR_EQ(back->restore_sessions[0].id, "rid");
    CHECK_STR_EQ(back->restore_sessions[0].name, "恢复会话");
    CHECK_STR_EQ(back->restore_sessions[0].host, "192.0.2.44");
    CHECK(back->restore_sessions[0].port == 2323);
    CHECK(back->restore_sessions[0].protocol == PLEX_PROTO_TELNET);
    CHECK_STR_EQ(back->restore_sessions[0].username, "tuser");
    free(back);

    /* settings.ini from an older version in the default directory moves into
       the session directory on load; deleting it from the old directory is
       also covered. */
    DeleteFileW(ptrpath);
    DeleteFileW(ipath);
    DeleteFileW(defipath);
    {
        wchar_t odir[MAX_PATH];
        _snwprintf(odir, MAX_PATH, L"%ls\\old_sess", g_tmp);
        char odiru[512];
        dir_to_utf8(odir, odiru, sizeof odiru);
        CreateDirectoryW(odir, NULL);
        char legacy_ini[1024];
        _snprintf(legacy_ini, sizeof legacy_ini,
                  "[General]\r\nSessionDir=%s\r\nMouseMiddle=2\r\n", odiru);
        write_file_utf8(defipath, legacy_ini);
        Config *mc = xcalloc(1, sizeof(Config));
        CHECK(config_load(mc));
        CHECK_STR_EQ(mc->session_dir, odiru);
        CHECK(mc->mouse_middle == 2);
        wchar_t sp[MAX_PATH];
        _snwprintf(sp, MAX_PATH, L"%ls\\settings.ini", odir);
        CHECK(GetFileAttributesW(sp) != INVALID_FILE_ATTRIBUTES);
        CHECK(GetFileAttributesW(defipath) == INVALID_FILE_ATTRIBUTES);
        char *p = read_file_utf8(ptrpath, NULL);
        CHECK(p != NULL && strstr(p, "old_sess") != NULL);
        free(p);
        config_delete_settings_in_dir(odiru);
        CHECK(GetFileAttributesW(sp) == INVALID_FILE_ATTRIBUTES);
        free(mc);
    }

    /* Legacy sessions.json is ignored and left untouched. */
    wchar_t mdir[MAX_PATH];
    _snwprintf(mdir, MAX_PATH, L"%ls\\sess_migrate", g_tmp);
    CreateDirectoryW(mdir, NULL);
    char mdiru[512];
    dir_to_utf8(mdir, mdiru, sizeof mdiru);
    wchar_t sj[MAX_PATH];
    _snwprintf(sj, MAX_PATH, L"%ls\\sessions.json", mdir);
    write_file_utf8(sj, "{\"profiles\":[{\"id\":\"oldid1\",\"name\":\"旧会话\",\"host\":\"192.0.2.30\"}]}");
    Config *mcfg = xcalloc(1, sizeof(Config));
    config_defaults(mcfg);
    str_copy(mcfg->session_dir, sizeof mcfg->session_dir, mdiru);
    CHECK(config_load_sessions_from_dir(mcfg, mdiru));
    CHECK(mcfg->profile_count == 0);
    CHECK(GetFileAttributesW(sj) != INVALID_FILE_ATTRIBUTES);
    free(mcfg);
    free(cfg);
}

static void test_settings_find_binding_merge(void) {
    /* Settings saved before terminal Find existed must gain
       Ctrl+F / F3 / Shift+F3 defaults on load without overriding custom keys. */
    wchar_t ipath[MAX_PATH], ptr[MAX_PATH];
    _snwprintf(ipath, MAX_PATH, L"%ls\\settings.ini", g_tmp);
    _snwprintf(ptr, MAX_PATH, L"%ls\\session_dir.txt", g_tmp);
    DeleteFileW(ipath);
    DeleteFileW(ptr);

    write_file_utf8(ipath, "[General]\nVersion=2\n[KeyBinding.0]\nCombo=Ctrl+Shift+K\nType=0\nAction=1010\nParam=\n");
    Config *ini = xcalloc(1, sizeof(Config));
    CHECK(config_load(ini));
    bool ini_f = false, ini_f3 = false, ini_sf3 = false;
    for (int i = 0; i < ini->keybind_count; i++) {
        if (keymap_match(ini->keybinds[i].combo, 'F', true, false, false) &&
            ini->keybinds[i].action == IDM_EDIT_FIND)
            ini_f = true;
        if (keymap_match(ini->keybinds[i].combo, VK_F3, false, false, false) &&
            ini->keybinds[i].action == IDM_EDIT_FIND_NEXT)
            ini_f3 = true;
        if (keymap_match(ini->keybinds[i].combo, VK_F3, false, true, false) &&
            ini->keybinds[i].action == IDM_EDIT_FIND_PREV)
            ini_sf3 = true;
    }
    CHECK(ini_f && ini_f3 && ini_sf3);
    CHECK_STR_EQ(ini->keybinds[0].combo, "Ctrl+Shift+K");
    free(ini);
    DeleteFileW(ipath);
    DeleteFileW(ptr);
}

static void test_encoding(void) {
    int count = 0;
    const PlexEncoding *encs = plex_encoding_list(&count);
    CHECK(encs != NULL && count >= 8);
    CHECK(plex_encoding_find("UTF-8") == 0);
    CHECK(plex_encoding_find("utf-8") == 0);
    CHECK(plex_encoding_find("GBK") > 0);
    CHECK(plex_encoding_find("gb2312") == plex_encoding_find("GBK"));
    CHECK(plex_encoding_find("Bogus") == -1);
    CHECK(plex_encoding_find_codepage(936) == plex_encoding_find("GBK"));
    CHECK(plex_encoding_find_codepage(65001) == 0);
    CHECK(plex_encoding_find_codepage(123456) == -1);
    CHECK(plex_encoding_by_index(-5)->codepage == 65001);
    CHECK(plex_encoding_by_index(999)->codepage == 65001);

    /* GBK "中文" split across chunks (even inside one double-byte character). */
    int gbk = plex_encoding_find("GBK");
    PlexDecoder d;
    plex_decoder_init(&d, gbk);
    StrBuf out;
    sb_init(&out);
    const char gbk_bytes[] = {'A', (char)0xD6, (char)0xD0, (char)0xCE, (char)0xC4, 'B'};
    for (size_t i = 0; i < sizeof gbk_bytes; i++) {
        plex_decode(&d, &gbk_bytes[i], 1, &out);
    }
    CHECK(out.len == 8);
    CHECK(memcmp(out.data, "A\xE4\xB8\xAD\xE6\x96\x87" "B", 8) == 0);

    /* GB18030 four-byte sequence roundtrips from encode through split decode. */
    int gb18030 = plex_encoding_find("GB18030");
    const char *ext_b = "\xF0\xA0\x80\x80"; /* U+20000 */
    StrBuf enc;
    sb_init(&enc);
    plex_encode_utf8(gb18030, ext_b, strlen(ext_b), &enc);
    CHECK(enc.len == 4);
    PlexDecoder d2;
    plex_decoder_init(&d2, gb18030);
    StrBuf dec;
    sb_init(&dec);
    for (size_t i = 0; i < enc.len; i++) plex_decode(&d2, &enc.data[i], 1, &dec);
    CHECK(dec.len == 4);
    CHECK(memcmp(dec.data, ext_b, 4) == 0);

    /* Invalid bytes: unknown lead becomes U+FFFD, valid ASCII stays. */
    PlexDecoder d3;
    plex_decoder_init(&d3, gbk);
    StrBuf bad;
    sb_init(&bad);
    const char bad_in[] = {(char)0xFF, 'A', (char)0x81, ' '};
    plex_decode(&d3, bad_in, sizeof bad_in, &bad);
    CHECK(bad.len == 8);
    CHECK(memcmp(bad.data, "\xEF\xBF\xBD" "A" "\xEF\xBF\xBD" " ", 8) == 0);

    /* UTF-8 decoder is a pass-through. */
    PlexDecoder d4;
    plex_decoder_init(&d4, 0);
    StrBuf pass;
    sb_init(&pass);
    plex_decode(&d4, "中文", strlen("中文"), &pass);
    CHECK(pass.len == 6);
    CHECK(memcmp(pass.data, "中文", 6) == 0);

    /* Encoding UTF-8 input to GBK/Shift_JIS bytes. */
    StrBuf gbk_out;
    sb_init(&gbk_out);
    plex_encode_utf8(gbk, "中文A", strlen("中文A"), &gbk_out);
    CHECK(gbk_out.len == 5);
    CHECK(memcmp(gbk_out.data, gbk_bytes + 1, 4) == 0 && gbk_out.data[4] == 'A');
    StrBuf utf8_out;
    sb_init(&utf8_out);
    plex_encode_utf8(0, "中文", strlen("中文"), &utf8_out);
    CHECK(utf8_out.len == 6 && memcmp(utf8_out.data, "中文", 6) == 0);

    sb_free(&out);
    sb_free(&enc);
    sb_free(&dec);
    sb_free(&bad);
    sb_free(&pass);
    sb_free(&gbk_out);
    sb_free(&utf8_out);
}

static void test_font_size_presets(void) {
    int sizes[32];
    int n = plex_font_size_presets(sizes, 32);
    CHECK(n == 18);
    CHECK(sizes[0] == 6 && sizes[1] == 7 && sizes[6] == 12);
    CHECK(sizes[7] == 14 && sizes[14] == 28);
    CHECK(sizes[15] == 36 && sizes[16] == 48 && sizes[17] == 72);
    int prev = 0;
    for (int i = 0; i < n; i++) {
        CHECK(sizes[i] > prev);
        prev = sizes[i];
    }
    int few[3] = {0, 0, 0};
    CHECK(plex_font_size_presets(few, 3) == 3);
    CHECK(few[0] == 6 && few[1] == 7 && few[2] == 8);
    CHECK(plex_font_size_presets(NULL, 0) == 18);
    CHECK(PLEX_FONT_SIZE_MIN == 6 && PLEX_FONT_SIZE_MAX == 200 &&
          PLEX_FONT_SIZE_DEFAULT >= PLEX_FONT_SIZE_MIN && PLEX_FONT_SIZE_DEFAULT <= PLEX_FONT_SIZE_MAX);
}

static void test_theme_presets(void) {
    CHECK(plex_theme_find("classic") == 0);
    int xi = plex_theme_find("xterm");
    CHECK(xi > 0);
    const PlexTheme *x = plex_theme_by_id("xterm");
    CHECK(x != NULL);
    CHECK_STR_EQ(x->id, "xterm");
    CHECK(x->fg == 0xE5E5E5 && x->bg == 0x000000 && x->cursor == 0xE5E5E5);
    CHECK(x->palette[0] == 0x000000 && x->palette[1] == 0xCD0000 && x->palette[2] == 0x00CD00);
    CHECK(x->palette[4] == 0x0000EE && x->palette[8] == 0x7F7F7F && x->palette[12] == 0x5C5CFF);
    CHECK(x->palette[15] == 0xFFFFFF);
    int n = 0;
    const PlexTheme *presets = plex_theme_presets(&n);
    CHECK(presets != NULL && n >= 8);
    int found = 0;
    for (int i = 0; i < n; i++) {
        if (presets[i].id && strcmp(presets[i].id, "xterm") == 0) found++;
    }
    CHECK(found == 1);
    /* Unknown scheme names still fail. */
    CHECK(plex_theme_find("no-such-scheme") < 0);
}

static bool xftp_ini_value(const char *text, const char *key, char *out, size_t cap) {
    if (out && cap) out[0] = 0;
    if (!text || !key || !out || cap == 0) return false;
    char pat[128];
    snprintf(pat, sizeof pat, "\r\n%s=", key);
    const char *hit = strstr(text, pat);
    if (!hit) {
        snprintf(pat, sizeof pat, "%s=", key);
        if (strncmp(text, pat, strlen(pat)) != 0) return false;
        hit = text;
        hit += strlen(key) + 1;
    } else {
        hit += strlen(pat);
    }
    const char *eol = strstr(hit, "\r\n");
    size_t n = eol ? (size_t)(eol - hit) : strlen(hit);
    if (n >= cap) n = cap - 1;
    memcpy(out, hit, n);
    out[n] = 0;
    return true;
}

static void test_xftp_session(void) {
    Profile p;
    profile_init_defaults(&p);
    str_copy(p.name, sizeof p.name, "测试 会话");
    str_copy(p.host, sizeof p.host, "192.0.2.10");
    p.port = 2222;
    p.protocol = PLEX_PROTO_SSH;
    str_copy(p.username, sizeof p.username, "alice");
    p.auth_method = PLEX_AUTH_PASSWORD;

    StrBuf sb;
    sb_init(&sb);
    CHECK(xftp_session_text(&p, "s3cr3t", &sb));
    CHECK(sb.data != NULL);
    CHECK(strstr(sb.data, "[SessionInfo]") != NULL);
    CHECK(strstr(sb.data, "[Connection]") != NULL);
    CHECK(strstr(sb.data, "Protocol=1") != NULL);
    CHECK(strstr(sb.data, "Host=192.0.2.10") != NULL);
    CHECK(strstr(sb.data, "Port=2222") != NULL);
    CHECK(strstr(sb.data, "UserName=alice") != NULL);
    CHECK(strstr(sb.data, "s3cr3t") == NULL);
    char val[512] = "";
    CHECK(xftp_ini_value(sb.data, "Password", val, sizeof val));
    CHECK(val[0] != 0);
    CHECK(strstr(val, "s3cr3t") == NULL);
    char dec[128] = "";
    CHECK(xsh_password_decrypt(val, dec, sizeof dec));
    CHECK_STR_EQ(dec, "s3cr3t");

    /* Empty password leaves Password= empty (Xftp prompts). */
    CHECK(xftp_session_text(&p, "", &sb));
    CHECK(xftp_ini_value(sb.data, "Password", val, sizeof val));
    CHECK(val[0] == 0);
    CHECK(strstr(sb.data, "Password=\r\n") != NULL);

    /* NULL password falls back to the saved password when remembered. */
    CHECK(xftp_session_text(&p, NULL, &sb));
    CHECK(xftp_ini_value(sb.data, "Password", val, sizeof val));
    CHECK(val[0] == 0);
    profile_set_password(&p, "saved-pw", true);
    CHECK(xftp_session_text(&p, NULL, &sb));
    CHECK(xftp_ini_value(sb.data, "Password", val, sizeof val));
    CHECK(val[0] != 0);
    CHECK(strstr(val, "saved-pw") == NULL);
    dec[0] = 0;
    CHECK(xsh_password_decrypt(val, dec, sizeof dec));
    CHECK_STR_EQ(dec, "saved-pw");

    /* Non-SSH or host-less profiles are rejected. */
    Profile t = p;
    t.protocol = PLEX_PROTO_TELNET;
    CHECK(!xftp_session_text(&t, "x", &sb));
    Profile nh = p;
    nh.host[0] = 0;
    CHECK(!xftp_session_text(&nh, "x", &sb));
    sb_free(&sb);

    /* Session-name sanitization for the .xfp file stem. */
    wchar_t wn[128];
    xftp_sanitize_name("a/b:c*d?", wn, 128);
    CHECK(wcscmp(wn, L"a_b_c_d_") == 0);
    xftp_sanitize_name("", wn, 128);
    CHECK(wcscmp(wn, L"session") == 0);
    xftp_sanitize_name("  ...  ", wn, 128);
    CHECK(wcscmp(wn, L"session") == 0);
    xftp_sanitize_name("CON", wn, 128);
    CHECK(wcscmp(wn, L"CON_") == 0);
    xftp_sanitize_name("中文 会话", wn, 128);
    CHECK(wcscmp(wn, L"中文 会话") == 0);
    char longname[140];
    memset(longname, 'a', 120);
    longname[120] = 0;
    xftp_sanitize_name(longname, wn, 128);
    CHECK(wcslen(wn) == 80);

    /* Temp .xfp creation, password never written in clear, and cleanup. */
    wchar_t file[MAX_PATH], dir[MAX_PATH];
    char err[512] = "";
    CHECK(xftp_write_temp_session(&p, "s3cr3t", file, MAX_PATH, dir, MAX_PATH, err, sizeof err));
    CHECK(file[0] != 0 && dir[0] != 0);
    CHECK(GetFileAttributesW(file) != INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW(dir) != INVALID_FILE_ATTRIBUTES);
    char *content = read_file_utf8(file, NULL);
    CHECK(content != NULL);
    if (content) {
        CHECK(strstr(content, "Host=192.0.2.10") != NULL);
        CHECK(strstr(content, "s3cr3t") == NULL);
        CHECK(xftp_ini_value(content, "Password", val, sizeof val));
        CHECK(val[0] != 0);
        free(content);
    }
    xftp_remove_temp_dir(dir);
    CHECK(GetFileAttributesW(file) == INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW(dir) == INVALID_FILE_ATTRIBUTES);

    err[0] = 0;
    CHECK(!xftp_write_temp_session(&t, "x", file, MAX_PATH, dir, MAX_PATH, err, sizeof err));
    CHECK(strstr(err, "SSH") != NULL);

    wchar_t cdir[MAX_PATH] = L"";
    err[0] = 0;
    CHECK(!xftp_open_session(&t, "x", cdir, MAX_PATH, err, sizeof err));
    CHECK(strstr(err, "SSH") != NULL);
    CHECK(cdir[0] == 0);

    wchar_t exe[MAX_PATH] = L"";
    bool found = xftp_find_exe(exe, MAX_PATH);
    if (found) {
        CHECK(GetFileAttributesW(exe) != INVALID_FILE_ATTRIBUTES);
        CHECK(wcsstr(exe, L"Xftp.exe") != NULL || wcsstr(exe, L"xftp.exe") != NULL);
    } else {
        /* Xftp is optional (e.g. GitHub Actions runners); absence must be reported cleanly. */
        CHECK(exe[0] == 0);
    }
}

typedef struct {
    StrBuf sb;
    int calls;
} PingCapture;

static void ping_capture_cb(void *ctx, const char *text) {
    PingCapture *c = (PingCapture *)ctx;
    c->calls++;
    sb_append_str(&c->sb, text);
}

static void test_ping_args(void) {
    PingOptions o;
    char err[320] = "";
    CHECK(ping_parse_args("192.168.1.1", &o, err, sizeof err));
    CHECK_STR_EQ(o.host, "192.168.1.1");
    CHECK(o.count == PLEX_PING_DEFAULT_COUNT && o.timeout_ms == PLEX_PING_DEFAULT_TIMEOUT_MS);
    CHECK(ping_parse_args("  -n 2   192.168.1.1 ", &o, err, sizeof err));
    CHECK(o.count == 2);
    CHECK_STR_EQ(o.host, "192.168.1.1");
    CHECK(ping_parse_args("-c 3 -w 500 example.com", &o, err, sizeof err));
    CHECK(o.count == 3 && o.timeout_ms == 500);
    CHECK_STR_EQ(o.host, "example.com");
    CHECK(ping_parse_args("/n 1 /4 host", &o, err, sizeof err));
    CHECK(o.count == 1 && strcmp(o.host, "host") == 0);
    CHECK(!ping_parse_args("", &o, err, sizeof err));
    CHECK(strstr(err, "用法") != NULL);
    CHECK(!ping_parse_args("-n 0 host", &o, err, sizeof err));
    CHECK(strstr(err, "次数") != NULL);
    CHECK(!ping_parse_args("-n 999 host", &o, err, sizeof err));
    CHECK(!ping_parse_args("-w 50 host", &o, err, sizeof err));
    CHECK(!ping_parse_args("-x host", &o, err, sizeof err));
    CHECK(!ping_parse_args("a b", &o, err, sizeof err));
    CHECK(!ping_parse_args("-6 ::1", &o, err, sizeof err));

    PingCapture cap;
    memset(&cap, 0, sizeof cap);
    sb_init(&cap.sb);
    PingOptions lo;
    CHECK(ping_parse_args("-n 1 -w 1000 127.0.0.1", &lo, err, sizeof err));
    bool reached = ping_run(&lo, NULL, ping_capture_cb, &cap);
    CHECK(reached);
    CHECK(cap.calls > 0);
    CHECK(cap.sb.data != NULL);
    if (cap.sb.data) {
        CHECK(strstr(cap.sb.data, "正在 Ping 127.0.0.1 [127.0.0.1]") != NULL);
        CHECK(strstr(cap.sb.data, "已发送 = 1") != NULL);
        CHECK(strstr(cap.sb.data, "已接收 = 1") != NULL);
        CHECK(strstr(cap.sb.data, "丢失 = 0 (0% 丢失)") != NULL);
    }
    sb_free(&cap.sb);

    /* A pre-signaled cancel event stops before sending any request. */
    PingCapture cap2;
    memset(&cap2, 0, sizeof cap2);
    sb_init(&cap2.sb);
    HANDLE ev = CreateEventW(NULL, TRUE, TRUE, NULL);
    CHECK(ev != NULL);
    CHECK(ping_parse_args("-n 3 -w 100 127.0.0.1", &lo, err, sizeof err));
    CHECK(!ping_run(&lo, ev, ping_capture_cb, &cap2));
    CHECK(cap2.sb.data && strstr(cap2.sb.data, "已发送 = 0") != NULL);
    sb_free(&cap2.sb);
    if (ev) CloseHandle(ev);
}


static void test_sftp_util(void) {
    char buf[512];
    sftp_path_normalize("/a/b/../c//./d/", buf, sizeof buf);
    CHECK(strcmp(buf, "/a/c/d") == 0);
    sftp_path_normalize("", buf, sizeof buf);
    CHECK(strcmp(buf, "/") == 0);
    sftp_path_normalize("a/../../b", buf, sizeof buf);
    CHECK(strcmp(buf, "/b") == 0);
    sftp_path_join("/etc/ssh", "sshd_config", buf, sizeof buf);
    CHECK(strcmp(buf, "/etc/ssh/sshd_config") == 0);
    sftp_path_join("/", "tmp", buf, sizeof buf);
    CHECK(strcmp(buf, "/tmp") == 0);
    sftp_path_join("/etc", "../tmp", buf, sizeof buf);
    CHECK(strcmp(buf, "/tmp") == 0);
    sftp_path_parent("/home/user/file.txt", buf, sizeof buf);
    CHECK(strcmp(buf, "/home/user") == 0);
    sftp_path_parent("/a", buf, sizeof buf);
    CHECK(strcmp(buf, "/") == 0);
    sftp_path_parent("/", buf, sizeof buf);
    CHECK(strcmp(buf, "/") == 0);
    CHECK(strcmp(sftp_path_basename("/home/user/file.txt"), "file.txt") == 0);
    CHECK(strcmp(sftp_path_basename("/"), "/") == 0);
    CHECK(strcmp(sftp_path_basename("plain"), "plain") == 0);
    sftp_format_mode(0040755, buf, sizeof buf);
    CHECK(strcmp(buf, "drwxr-xr-x") == 0);
    sftp_format_mode(0100644, buf, sizeof buf);
    CHECK(strcmp(buf, "-rw-r--r--") == 0);
    sftp_format_mode(0120777, buf, sizeof buf);
    CHECK(strcmp(buf, "lrwxrwxrwx") == 0);
    sftp_format_size(0, buf, sizeof buf);
    CHECK(strcmp(buf, "0 B") == 0);
    sftp_format_size(512, buf, sizeof buf);
    CHECK(strcmp(buf, "512 B") == 0);
    sftp_format_size(1024, buf, sizeof buf);
    CHECK(strcmp(buf, "1.0 KB") == 0);
    sftp_format_size(1536, buf, sizeof buf);
    CHECK(strcmp(buf, "1.5 KB") == 0);
    sftp_format_size(1024ull * 1024ull, buf, sizeof buf);
    CHECK(strcmp(buf, "1.0 MB") == 0);
    sftp_format_time(0, buf, sizeof buf);
    CHECK(buf[0] == 0);
    sftp_format_time(1700000000u, buf, sizeof buf);
    CHECK(strlen(buf) >= 16);
    sftp_sanitize_filename("a/b:c*d?.txt", buf, sizeof buf);
    CHECK(strcmp(buf, "a_b_c_d_.txt") == 0);
    sftp_sanitize_filename(".", buf, sizeof buf);
    CHECK(strcmp(buf, "file") == 0);
    sftp_sanitize_filename("bad.  ", buf, sizeof buf);
    CHECK(strcmp(buf, "bad") == 0);
    sftp_sanitize_filename("\xe4\xb8\xad\xe6\x96\x87.txt", buf, sizeof buf);
    CHECK(strcmp(buf, "\xe4\xb8\xad\xe6\x96\x87.txt") == 0);
    wchar_t wpath[1024], wpath2[1024];
    sftp_edit_local_path("prof1", "/etc/hosts", wpath, 1024);
    sftp_edit_local_path("prof1", "/etc/other", wpath2, 1024);
    CHECK(wcscmp(wpath, wpath2) != 0);
    CHECK(wcsstr(wpath, L"\\edit\\") != NULL);
    CHECK(wcsstr(wpath, L"hosts") != NULL);
    wchar_t exe[MAX_PATH];
    int found = sftp_editor_find(NULL, exe, MAX_PATH);
    CHECK(found == 0 || (found == 2 && GetFileAttributesW(exe) != INVALID_FILE_ATTRIBUTES));
    found = sftp_editor_find("C:\\definitely_missing_editor_xyz.exe", exe, MAX_PATH);
    CHECK(found == 0 || found == 2);
}

int main(void) {
    init_tmp();
    test_util();
    test_config_secret();
    test_known_hosts();
    test_logger();
    test_term();
    test_term_osc133();
    test_shell_integration();
    test_prompt_detect();
    test_prompt_match();
    test_term_search();
    test_keymap();
    test_config_options();
    test_ini();
    test_xsh_crypto_validation();
    test_xsh_profile_roundtrip();
    test_x11_display();
    test_fwd_rules_xsh();
    test_proxy_xsh();
    test_login_script();
    test_config_folders_links();
    test_links_order_persist();
    test_settings_and_migration();
    test_settings_find_binding_merge();
    test_encoding();
    test_font_size_presets();
    test_theme_presets();
    test_xftp_session();
    test_ping_args();
    test_sftp_util();
    test_zmodem();
    printf("plex_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}

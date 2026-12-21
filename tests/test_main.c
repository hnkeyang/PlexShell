#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "core/config.h"
#include "core/known_hosts.h"
#include "core/logger.h"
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

    wchar_t path[MAX_PATH];
    _snwprintf(path, MAX_PATH, L"%ls\\sessions.json", g_tmp);
    char *json = read_file_utf8(path, NULL);
    CHECK(json != NULL);
    if (json) {
        CHECK(strstr(json, "secret123!") == NULL);
        CHECK(strstr(json, "测试会话") != NULL);
        CHECK(strstr(json, "password_enc") != NULL);
        free(json);
    }
    _snwprintf(path, MAX_PATH, L"%ls\\settings.json", g_tmp);
    char *settings = read_file_utf8(path, NULL);
    CHECK(settings != NULL);
    free(settings);

    Config *cfg2 = xcalloc(1, sizeof(Config));
    config_load(cfg2);
    CHECK(cfg2->profile_count == 1);
    CHECK_STR_EQ(cfg2->profiles[0].name, "测试会话");
    CHECK(cfg2->profiles[0].port == 2222);
    char pw2[128] = "";
    CHECK(profile_get_password(&cfg2->profiles[0], pw2, sizeof pw2));
    CHECK_STR_EQ(pw2, "secret123!");
    CHECK(config_find_profile_by_name(cfg2, "测试会话") == 0);

    /* profile without remember must not keep ciphertext */
    Profile q = cfg2->profiles[0];
    profile_set_password(&q, "x", false);
    CHECK(!q.remember_password && q.password_enc[0] == 0);

    CHECK(profile_delete(cfg2, 0));
    CHECK(cfg2->profile_count == 0);
    free(q.id[0] ? NULL : NULL);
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
    sb_free(&sb);
    term_frame_free(&f);
    term_destroy(t);
}

int main(void) {
    init_tmp();
    test_util();
    test_config_secret();
    test_known_hosts();
    test_logger();
    test_term();
    printf("plex_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}

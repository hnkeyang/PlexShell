#include "ui/app.h"
#include "core/style.h"
#include "term/term.h"

#include <initguid.h>
#include <d2d1.h>
#include <dwrite.h>
#include <string.h>
#include <wchar.h>

struct Renderer {
    HWND hwnd;
    ID2D1HwndRenderTarget *rt;
    ID2D1SolidColorBrush *brush;
    IDWriteTextFormat *fmt[4]; /* normal, bold, italic, bold-italic */
    IDWriteTextFormat *fmt_cjk;
    IDWriteTextFormat *fmt_ui;
    float font_px;
    float cjk_px;
    float cell_w;
    float cell_h;
    int dpi;
    int font_pt;
    char family[64];
    UINT32 last_w, last_h;
};

static ID2D1Factory *g_d2d;
static IDWriteFactory *g_dw;
static INIT_ONCE g_render_once = INIT_ONCE_STATIC_INIT;
static HRESULT g_render_init_hr = E_FAIL;

static BOOL CALLBACK render_init(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once;
    (void)param;
    (void)ctx;
    HRESULT hr1 = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &IID_ID2D1Factory, NULL, (void **)&g_d2d);
    HRESULT hr2 = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, &IID_IDWriteFactory, (IUnknown **)&g_dw);
    g_render_init_hr = SUCCEEDED(hr1) && SUCCEEDED(hr2) && g_d2d && g_dw ? S_OK : E_FAIL;
    return TRUE;
}

static bool ensure_render_init(void) {
    InitOnceExecuteOnce(&g_render_once, render_init, NULL, NULL);
    return SUCCEEDED(g_render_init_hr);
}

static D2D1_COLOR_F color_rgb(uint32_t rgb, float a) {
    D2D1_COLOR_F c;
    c.r = (FLOAT)((rgb >> 16) & 0xFF) / 255.0f;
    c.g = (FLOAT)((rgb >> 8) & 0xFF) / 255.0f;
    c.b = (FLOAT)(rgb & 0xFF) / 255.0f;
    c.a = a;
    return c;
}

static IDWriteTextFormat *make_format(const wchar_t *family, float px, DWRITE_FONT_WEIGHT weight, DWRITE_FONT_STYLE style,
                                      DWRITE_TEXT_ALIGNMENT align, DWRITE_PARAGRAPH_ALIGNMENT palign) {
    IDWriteTextFormat *f = NULL;
    HRESULT hr = g_dw->lpVtbl->CreateTextFormat(g_dw, family, NULL, weight, style, DWRITE_FONT_STRETCH_NORMAL, px, L"zh-CN", &f);
    if (FAILED(hr) || !f) return NULL;
    f->lpVtbl->SetWordWrapping(f, DWRITE_WORD_WRAPPING_NO_WRAP);
    f->lpVtbl->SetTextAlignment(f, align);
    f->lpVtbl->SetParagraphAlignment(f, palign);
    return f;
}

static void release_formats(Renderer *r) {
    for (int i = 0; i < 4; i++) {
        if (r->fmt[i]) {
            r->fmt[i]->lpVtbl->Release(r->fmt[i]);
            r->fmt[i] = NULL;
        }
    }
    if (r->fmt_cjk) {
        r->fmt_cjk->lpVtbl->Release(r->fmt_cjk);
        r->fmt_cjk = NULL;
    }
    if (r->fmt_ui) {
        r->fmt_ui->lpVtbl->Release(r->fmt_ui);
        r->fmt_ui = NULL;
    }
}

static void release_target(Renderer *r) {
    if (r->brush) {
        ID2D1Brush *b = (ID2D1Brush *)r->brush;
        b->lpVtbl->Base.Base.Release((IUnknown *)b);
        r->brush = NULL;
    }
    if (r->rt) {
        ID2D1RenderTarget *rt = (ID2D1RenderTarget *)r->rt;
        rt->lpVtbl->Base.Base.Release((IUnknown *)rt);
        r->rt = NULL;
    }
    r->last_w = r->last_h = 0;
}

static void create_formats(Renderer *r) {
    release_formats(r);
    r->font_px = (float)(int)((float)r->font_pt * (float)r->dpi / 72.0f + 0.5f);
    if (r->font_px < 6.0f) r->font_px = 6.0f;
    r->cjk_px = (float)(int)(r->font_px * 0.94f + 0.5f);
    if (r->cjk_px < 6.0f) r->cjk_px = 6.0f;
    wchar_t family_w[64];
    utf8_to_wide_buf(r->family[0] ? r->family : "Consolas", family_w, 64);
    if (!family_w[0]) wcscpy(family_w, L"Consolas");
    r->fmt[0] = make_format(family_w, r->font_px, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                            DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    r->fmt[1] = make_format(family_w, r->font_px, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL,
                            DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    r->fmt[2] = make_format(family_w, r->font_px, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_ITALIC,
                            DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    r->fmt[3] = make_format(family_w, r->font_px, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_ITALIC,
                            DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    if (!r->fmt[0]) {
        static const wchar_t *fallbacks[] = {L"Consolas", L"Cascadia Mono", L"Courier New"};
        for (int i = 0; i < 3 && !r->fmt[0]; i++) {
            r->fmt[0] = make_format(fallbacks[i], r->font_px, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                    DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        }
    }
    IDWriteTextFormat *base = r->fmt[0];
    for (int i = 1; i < 4; i++) {
        if (!r->fmt[i]) {
            r->fmt[i] = base;
            if (base) base->lpVtbl->AddRef(base);
        }
    }
    r->fmt_cjk = make_format(L"Microsoft YaHei UI", r->cjk_px, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                             DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    r->fmt_ui = make_format(L"Microsoft YaHei UI", r->font_px * 1.25f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                            DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    float cell_w = (float)(int)(r->font_px * 0.6f + 0.5f);
    float cell_h = (float)(int)(r->font_px * 1.35f + 2.0f + 0.5f);
    if (g_dw && r->fmt[0]) {
        IDWriteTextLayout *layout = NULL;
        HRESULT hr = g_dw->lpVtbl->CreateTextLayout(g_dw, L"M", 1, r->fmt[0], 1000.0f, 100.0f, &layout);
        if (SUCCEEDED(hr) && layout) {
            DWRITE_TEXT_METRICS m;
            memset(&m, 0, sizeof m);
            layout->lpVtbl->GetMetrics(layout, &m);
            /* Snap cell metrics to whole pixels so ClearType glyphs stay pixel aligned. */
            if (m.width > 1.0f) cell_w = (float)(int)(m.width + 0.5f);
            if (m.height > 1.0f) cell_h = (float)(int)(m.height + 0.5f) + 2.0f;
            layout->lpVtbl->Release(layout);
        }
    }
    if (cell_w < 1.0f) cell_w = 1.0f;
    if (cell_h < 1.0f) cell_h = 1.0f;
    r->cell_w = cell_w;
    r->cell_h = cell_h;
}

static bool create_target(Renderer *r) {
    if (r->rt) return true;
    if (!ensure_render_init()) return false;
    RECT rc;
    GetClientRect(r->hwnd, &rc);
    UINT32 w = (UINT32)(rc.right - rc.left);
    UINT32 h = (UINT32)(rc.bottom - rc.top);
    if (w == 0 || h == 0) {
        w = 1;
        h = 1;
    }
    D2D1_PIXEL_FORMAT pf;
    pf.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    pf.alphaMode = D2D1_ALPHA_MODE_IGNORE;
    D2D1_RENDER_TARGET_PROPERTIES props;
    props.type = D2D1_RENDER_TARGET_TYPE_DEFAULT;
    props.pixelFormat = pf;
    props.dpiX = 96.0f;
    props.dpiY = 96.0f;
    props.usage = D2D1_RENDER_TARGET_USAGE_NONE;
    props.minLevel = D2D1_FEATURE_LEVEL_DEFAULT;
    D2D1_SIZE_U size;
    size.width = w;
    size.height = h;
    D2D1_HWND_RENDER_TARGET_PROPERTIES hp;
    hp.hwnd = r->hwnd;
    hp.pixelSize = size;
    hp.presentOptions = D2D1_PRESENT_OPTIONS_NONE;
    HRESULT hr = g_d2d->lpVtbl->CreateHwndRenderTarget(g_d2d, &props, &hp, &r->rt);
    if (FAILED(hr) || !r->rt) {
        r->rt = NULL;
        return false;
    }
    ID2D1RenderTarget *rt = (ID2D1RenderTarget *)r->rt;
    rt->lpVtbl->SetDpi(rt, 96.0f, 96.0f);
    rt->lpVtbl->SetTextAntialiasMode(rt, D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
    D2D1_COLOR_F c = color_rgb(0xFFFFFF, 1.0f);
    hr = rt->lpVtbl->CreateSolidColorBrush(rt, &c, NULL, &r->brush);
    if (FAILED(hr) || !r->brush) {
        release_target(r);
        return false;
    }
    r->last_w = w;
    r->last_h = h;
    return true;
}

Renderer *renderer_create(HWND hwnd, const char *family, int font_pt, int dpi) {
    if (!ensure_render_init()) return NULL;
    Renderer *r = xcalloc(1, sizeof *r);
    r->hwnd = hwnd;
    r->font_pt = font_pt;
    r->dpi = dpi;
    str_copy(r->family, sizeof r->family, family && family[0] ? family : "Consolas");
    create_formats(r);
    return r;
}

void renderer_destroy(Renderer *r) {
    if (!r) return;
    release_target(r);
    release_formats(r);
    free(r);
}

void renderer_get_cell(Renderer *r, float *cell_w, float *cell_h) {
    if (!r) {
        if (cell_w) *cell_w = 8.0f;
        if (cell_h) *cell_h = 16.0f;
        return;
    }
    if (cell_w) *cell_w = r->cell_w;
    if (cell_h) *cell_h = r->cell_h;
}

void renderer_set_font(Renderer *r, const char *family, int font_pt, int dpi) {
    if (!r) return;
    const char *fam = family && family[0] ? family : "Consolas";
    if (r->font_pt == font_pt && r->dpi == dpi && strcmp(r->family, fam) == 0) return;
    r->font_pt = font_pt;
    r->dpi = dpi;
    str_copy(r->family, sizeof r->family, fam);
    create_formats(r);
}

/* ---------------- drawing helpers ---------------- */

static void set_brush(Renderer *r, uint32_t rgb, float a) {
    D2D1_COLOR_F c = color_rgb(rgb, a);
    r->brush->lpVtbl->SetColor(r->brush, &c);
}

static void fill_rect(ID2D1RenderTarget *rt, Renderer *r, float x0, float y0, float x1, float y1) {
    if (x1 <= x0 || y1 <= y0) return;
    D2D1_RECT_F rc;
    rc.left = x0;
    rc.top = y0;
    rc.right = x1;
    rc.bottom = y1;
    rt->lpVtbl->FillRectangle(rt, &rc, (ID2D1Brush *)r->brush);
    (void)r;
}

static void draw_text(ID2D1RenderTarget *rt, Renderer *r, IDWriteTextFormat *fmt, const wchar_t *text, UINT len,
                      float x, float y, float w, float h) {
    if (!fmt || len == 0) return;
    D2D1_RECT_F rc;
    rc.left = x;
    rc.top = y;
    rc.right = x + w;
    rc.bottom = y + h;
    rt->lpVtbl->DrawText(rt, text, len, fmt, &rc, (ID2D1Brush *)r->brush, D2D1_DRAW_TEXT_OPTIONS_CLIP,
                         DWRITE_MEASURING_MODE_GDI_CLASSIC);
}

typedef struct {
    uint32_t fg;
    uint32_t bg;
    uint16_t flags;
    bool selected;
    int find; /* 0 = none, 1 = hit, 2 = current hit */
} CellStyle;

static CellStyle resolve_style(const PlexTheme *th, const PlexCell *c, bool selected, bool has_focus, int find) {
    CellStyle st;
    st.fg = c->fg;
    st.bg = c->bg;
    st.flags = c->flags;
    st.selected = selected;
    st.find = find;
    if (st.flags & PLEX_ATTR_REVERSE) {
        uint32_t t = st.fg;
        st.fg = st.bg;
        st.bg = t;
    }
    st.fg = plex_resolve_fg_in(th, st.fg);
    st.bg = plex_resolve_bg_in(th, st.bg);
    if (selected) {
        st.bg = th->selection_bg;
        st.fg = th->selection_fg;
    }
    if (find == 2) {
        st.bg = 0xF3A03A;
        st.fg = 0x1A1A1A;
    } else if (find == 1) {
        st.bg = 0xFFE27A;
        st.fg = 0x1A1A1A;
    }
    if (!has_focus && !selected) {
        /* Slightly dim content of unfocused panes? Keep colors normal for readability. */
    }
    return st;
}

static bool style_same(const CellStyle *a, const CellStyle *b) {
    return a->fg == b->fg && a->bg == b->bg && a->flags == b->flags && a->selected == b->selected &&
           a->find == b->find;
}

static bool cell_selected(Pane *p, int abs_line, int col) {
    if (!p->sel_active) return false;
    if (abs_line < p->sel_line0 || abs_line > p->sel_line1) return false;
    if (abs_line == p->sel_line0 && col < p->sel_col0) return false;
    if (abs_line == p->sel_line1 && col > p->sel_col1) return false;
    return true;
}

static int cell_find(Pane *p, int abs_line, int col) {
    if (!p->find_hits || p->find_hit_count <= 0) return 0;
    for (int i = 0; i < p->find_hit_count; i++) {
        const FindHit *h = &p->find_hits[i];
        if (h->line0 > abs_line) break;
        if (abs_line < h->line0 || abs_line > h->line1) continue;
        if (abs_line == h->line0 && col < h->col0) continue;
        if (abs_line == h->line1 && col > h->col1) continue;
        return i == p->find_hit_cur ? 2 : 1;
    }
    return 0;
}

static bool theme_is_light(const PlexTheme *th) {
    uint32_t bg = th->bg;
    uint32_t r = (bg >> 16) & 0xFF, g = (bg >> 8) & 0xFF, b = bg & 0xFF;
    return (r * 299 + g * 587 + b * 114) / 1000 >= 140;
}

static void draw_placeholder(ID2D1RenderTarget *rt, Renderer *r, App *app, const PlexTheme *th, float w, float h) {
    set_brush(r, th->bg, 1.0f);
    fill_rect(rt, r, 0, 0, w, h);
    const wchar_t *line1 = L"未连接";
    const wchar_t *line2 = L"双击左侧会话开始连接，或使用“快速连接”（工具栏或 文件 菜单）";
    const wchar_t *line3 = L"也可以在此窗格按 Ctrl+T 新建标签页";
    float lh = r->font_px * 1.6f;
    float total = lh * 3 + lh * 0.5f;
    float y = (h - total) * 0.5f;
    bool light = theme_is_light(th);
    set_brush(r, light ? 0x4A5568 : 0x8A94A6, 1.0f);
    draw_text(rt, r, r->fmt_ui, line1, (UINT)wcslen(line1), 0, y, w, lh * 1.3f);
    set_brush(r, light ? 0x6A7383 : 0x6A7383, 1.0f);
    draw_text(rt, r, r->fmt_ui, line2, (UINT)wcslen(line2), 0, y + lh * 1.6f, w, lh);
    draw_text(rt, r, r->fmt_ui, line3, (UINT)wcslen(line3), 0, y + lh * 2.6f, w, lh);
}

void renderer_paint(Pane *p) {
    Renderer *r = p ? p->renderer : NULL;
    if (!r) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(p->hwnd, &ps);
        if (dc) {
            RECT rc;
            GetClientRect(p->hwnd, &rc);
            FillRect(dc, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
        }
        EndPaint(p->hwnd, &ps);
        return;
    }
    if (!create_target(r)) return;
    const PlexTheme *th = pane_theme(p);

    RECT crc;
    GetClientRect(p->hwnd, &crc);
    UINT32 cw = (UINT32)(crc.right - crc.left);
    UINT32 chh = (UINT32)(crc.bottom - crc.top);
    if (cw == 0 || chh == 0) return;
    if (cw != r->last_w || chh != r->last_h) {
        D2D1_SIZE_U size;
        size.width = cw;
        size.height = chh;
        if (FAILED(r->rt->lpVtbl->Resize(r->rt, &size))) {
            release_target(r);
            return;
        }
        r->last_w = cw;
        r->last_h = chh;
    }

    ID2D1RenderTarget *rt = (ID2D1RenderTarget *)r->rt;
    rt->lpVtbl->BeginDraw(rt);
    rt->lpVtbl->SetTextAntialiasMode(rt, D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
    D2D1_MATRIX_3X2_F ident;
    ident._11 = 1.0f;
    ident._12 = 0.0f;
    ident._21 = 0.0f;
    ident._22 = 1.0f;
    ident._31 = 0.0f;
    ident._32 = 0.0f;
    rt->lpVtbl->SetTransform(rt, &ident);
    set_brush(r, th->bg, 1.0f);
    D2D1_RECT_F full = {0, 0, (FLOAT)cw, (FLOAT)chh};
    rt->lpVtbl->FillRectangle(rt, &full, (ID2D1Brush *)r->brush);

    Term *t = pane_display_term(p);
    if (!t) {
        draw_placeholder(rt, r, &g_app, th, (float)cw, (float)chh);
    } else {
        term_snapshot(t, p->scroll_offset, &p->frame);
        p->scroll_offset = p->frame.scroll_offset;
        PlexFrame *f = &p->frame;
        if (f->rows > 0 && f->cols > 0 && f->cells) {
            float cw_f = r->cell_w, ch_f = r->cell_h;
            float ox = (float)p->margin_x;
            float oy = (float)p->margin_y;
            float glyph_h = ch_f;

            /* Background pass. */
            for (int row = 0; row < f->rows; row++) {
                int abs_line = f->view_top + row;
                int col = 0;
                while (col < f->cols) {
                    PlexCell *c = &f->cells[row * f->cols + col];
                    bool sel = cell_selected(p, abs_line, col);
                    int fnd = cell_find(p, abs_line, col);
                    if (c->width == 0) {
                        col++;
                        continue;
                    }
                    CellStyle st = resolve_style(th, c, sel, p->is_active, fnd);
                    int span = c->width == 2 ? 2 : 1;
                    int run = span;
                    while (col + run < f->cols) {
                        PlexCell *nc = &f->cells[row * f->cols + col + run];
                        if (nc->width == 0) break;
                        bool nsel = cell_selected(p, abs_line, col + run);
                        int nfnd = cell_find(p, abs_line, col + run);
                        CellStyle ns = resolve_style(th, nc, nsel, p->is_active, nfnd);
                        if (ns.bg != st.bg) break;
                        run += (nc->width == 2 ? 2 : 1);
                    }
                    if (st.bg != th->bg || st.selected || st.find) {
                        set_brush(r, st.bg, 1.0f);
                        fill_rect(rt, r, ox + col * cw_f, oy + row * ch_f, ox + (col + run) * cw_f, oy + row * ch_f + ch_f);
                    }
                    col += run;
                }
            }

            /* Text pass. */
            for (int row = 0; row < f->rows; row++) {
                int abs_line = f->view_top + row;
                float y = oy + row * ch_f;
                int col = 0;
                while (col < f->cols) {
                    PlexCell *c = &f->cells[row * f->cols + col];
                    if (c->width == 0) {
                        col++;
                        continue;
                    }
                    bool sel = cell_selected(p, abs_line, col);
                    int fnd = cell_find(p, abs_line, col);
                    CellStyle st = resolve_style(th, c, sel, p->is_active, fnd);
                    if (c->ch >= 0x20 && c->ch < 0x7F && c->width == 1) {
                        wchar_t buf[512];
                        int n = 0;
                        int start = col;
                        int cc = col;
                        while (cc < f->cols && n < 500) {
                            PlexCell *tc = &f->cells[row * f->cols + cc];
                            if (tc->width != 1 || tc->ch < 0x20 || tc->ch >= 0x7F) break;
                            bool tsel = cell_selected(p, abs_line, cc);
                            int tfnd = cell_find(p, abs_line, cc);
                            CellStyle ts = resolve_style(th, tc, tsel, p->is_active, tfnd);
                            if (!style_same(&ts, &st)) break;
                            buf[n++] = (wchar_t)tc->ch;
                            cc++;
                        }
                        if (!(st.flags & PLEX_ATTR_CONCEAL)) {
                            int fi = ((st.flags & PLEX_ATTR_BOLD) ? 1 : 0) | ((st.flags & PLEX_ATTR_ITALIC) ? 2 : 0);
                            set_brush(r, st.fg, 1.0f);
                            draw_text(rt, r, r->fmt[fi], buf, (UINT)n, ox + start * cw_f, y, n * cw_f + 2.0f, glyph_h);
                            if (st.flags & (PLEX_ATTR_UNDERLINE | PLEX_ATTR_STRIKE)) {
                                if (st.flags & PLEX_ATTR_UNDERLINE) {
                                    float ly = y + (float)(int)(glyph_h * 0.86f + 0.5f);
                                    fill_rect(rt, r, ox + start * cw_f, ly, ox + (start + n) * cw_f, ly + 1.0f);
                                }
                                if (st.flags & PLEX_ATTR_STRIKE) {
                                    float ly = y + (float)(int)(glyph_h * 0.55f + 0.5f);
                                    fill_rect(rt, r, ox + start * cw_f, ly, ox + (start + n) * cw_f, ly + 1.0f);
                                }
                            }
                        }
                        col = cc;
                        continue;
                    }
                    if (!(st.flags & PLEX_ATTR_CONCEAL)) {
                        wchar_t wbuf[4];
                        int wn = 0;
                        uint32_t cp = c->ch;
                        if (cp <= 0xFFFF) {
                            wbuf[wn++] = (wchar_t)cp;
                        } else {
                            cp -= 0x10000;
                            wbuf[wn++] = (wchar_t)(0xD800 + (cp >> 10));
                            wbuf[wn++] = (wchar_t)(0xDC00 + (cp & 0x3FF));
                        }
                        float span_w = cw_f * (c->width == 2 ? 2 : 1);
                        set_brush(r, st.fg, 1.0f);
                        IDWriteTextFormat *wfmt = (cp < 0xFFFF) && (cp >= 0x2500 && cp <= 0x257F) ? r->fmt[0] : r->fmt_cjk;
                        if (!wfmt) wfmt = r->fmt[0];
                        float dx = 0.0f;
                        if (c->width == 2) dx = (float)(int)((span_w - r->cjk_px) * 0.5f + 0.5f);
                        if (dx < 0) dx = 0;
                        draw_text(rt, r, wfmt, wbuf, (UINT)wn, ox + col * cw_f + dx, y, span_w, glyph_h);
                        if (st.flags & PLEX_ATTR_UNDERLINE) {
                            float ly = y + (float)(int)(glyph_h * 0.86f + 0.5f);
                            fill_rect(rt, r, ox + col * cw_f, ly, ox + col * cw_f + span_w, ly + 1.0f);
                        }
                        if (st.flags & PLEX_ATTR_STRIKE) {
                            float ly = y + (float)(int)(glyph_h * 0.55f + 0.5f);
                            fill_rect(rt, r, ox + col * cw_f, ly, ox + col * cw_f + span_w, ly + 1.0f);
                        }
                    }
                    col += c->width == 2 ? 2 : 1;
                }
            }

            /* Cursor. */
            if (f->cursor_visible && f->cursor_row >= 0 && f->cursor_row < f->rows && f->cursor_col >= 0 &&
                f->cursor_col < f->cols) {
                PlexCell *cc = &f->cells[f->cursor_row * f->cols + f->cursor_col];
                int wcells = cc->width == 2 ? 2 : 1;
                float x = ox + f->cursor_col * cw_f;
                float y = oy + f->cursor_row * ch_f;
                int cstyle = pane_cursor_style(p);
                if (p->is_active) {
                    set_brush(r, th->cursor, 0.65f);
                    if (cstyle == 1) {
                        float t = 2.0f;
                        fill_rect(rt, r, x, y + ch_f - t, x + wcells * cw_f, y + ch_f);
                    } else if (cstyle == 2) {
                        float t = 2.0f;
                        fill_rect(rt, r, x, y, x + t, y + ch_f);
                    } else {
                        fill_rect(rt, r, x, y, x + wcells * cw_f, y + ch_f);
                    }
                } else {
                    set_brush(r, th->cursor, 0.85f);
                    float t = 1.5f;
                    if (cstyle == 1) {
                        fill_rect(rt, r, x, y + ch_f - t, x + wcells * cw_f, y + ch_f);
                    } else if (cstyle == 2) {
                        fill_rect(rt, r, x, y, x + t, y + ch_f);
                    } else {
                        fill_rect(rt, r, x, y, x + wcells * cw_f, y + t);
                        fill_rect(rt, r, x, y + ch_f - t, x + wcells * cw_f, y + ch_f);
                        fill_rect(rt, r, x, y, x + t, y + ch_f);
                        fill_rect(rt, r, x + wcells * cw_f - t, y, x + wcells * cw_f, y + ch_f);
                    }
                }
            }

            /* Inline IME composition preview. */
            if (p->composing && p->comp[0]) {
                float x = ox + (float)f->cursor_col * cw_f;
                float y = oy + (float)f->cursor_row * ch_f;
                size_t clen = wcslen(p->comp);
                float wpx = (float)clen * cw_f + 8.0f;
                set_brush(r, 0x1E3A5F, 0.95f);
                fill_rect(rt, r, x, y - 1, x + wpx, y + ch_f);
                set_brush(r, 0xFFFFFF, 1.0f);
                draw_text(rt, r, r->fmt_cjk, p->comp, (UINT)clen, x + 3.0f, y, wpx, ch_f);
                fill_rect(rt, r, x + 3.0f, y + ch_f - 2.0f, x + 3.0f + (float)clen * cw_f, y + ch_f - 1.0f);
            }

            /* Scrollbar. */
            if (!f->alt_screen && f->sb_count > 0) {
                bool light = theme_is_light(th);
                float sx1 = (float)cw - 2.0f;
                float sx0 = sx1 - 11.0f;
                set_brush(r, light ? 0xE6E6E6 : 0x141414, 1.0f);
                fill_rect(rt, r, sx0, 0, sx1, (float)chh);
                int total = f->sb_count + f->rows;
                float track_h = (float)chh;
                float thumb_h = track_h * (float)f->rows / (float)total;
                if (thumb_h < 28.0f) thumb_h = 28.0f;
                if (thumb_h > track_h) thumb_h = track_h;
                thumb_h = (float)(int)(thumb_h + 0.5f);
                float travel = track_h - thumb_h;
                float pos = f->sb_count > 0 ? (float)f->scroll_offset / (float)f->sb_count : 0.0f;
                float ty = (float)(int)(travel * (1.0f - pos) + 0.5f);
                set_brush(r, light ? 0xB0B0B0 : 0x6E6E6E, 0.95f);
                fill_rect(rt, r, sx0 + 2.0f, ty, sx1 - 2.0f, ty + thumb_h);
            }
        }
    }

    /* Active pane focus border. */
    if (p->is_active) {
        set_brush(r, th->selection_bg, 1.0f);
        float t = 2.0f;
        fill_rect(rt, r, 0, 0, (float)cw, t);
        fill_rect(rt, r, 0, (float)chh - t, (float)cw, (float)chh);
        fill_rect(rt, r, 0, 0, t, (float)chh);
        fill_rect(rt, r, (float)cw - t, 0, (float)cw, (float)chh);
    }

    HRESULT hr = rt->lpVtbl->EndDraw(rt, NULL, NULL);
    if (hr == D2DERR_RECREATE_TARGET) {
        release_target(r);
    }
}

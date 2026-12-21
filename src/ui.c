/*
 * Окно AntiZoom: счётчик, настройки, обновление. Рисуется само (GDI+ для фигур,
 * GDI для текста), без библиотек. Значения оформления - в DESIGN.md.
 */
#define C_CANVAS   0xFF000000u
#define C_TILE     0xFF1C1C1Eu
#define C_HOVER    0xFF2C2C2Eu
#define C_TEXT     0xFFF5F5F7u
#define C_MUTED    0xFF98989Du
#define C_LINE     0xFF38383Au
#define C_OFF      0xFF636366u
#define C_ACCENT   0xFF0071E3u
#define C_LINK     0xFF4DA3FFu

#define C_RED      0xFFFF453Au

#define UI_W       720          /* две колонки: слева статистика, справа настройки */
#define COL_W      330
#define UI_PAD      20
#define UI_ROW      52
#define UI_RADIUS   16
#define JOIN_H     158
#define CHART_H    210
#define CHART_WEEKS 26
#define LEFT_DP    (140 + JOIN_H + 16 + CHART_H + 16 + 36)
#define VOL_H       76
#define RIGHT_DP   (20 + (UI_ROW * 2 + 92) + 16 + 96 + 16 + VOL_H + 16 + UI_ROW * 2 + 16 + UI_ROW)

/* порядок - порядок обхода клавишей Tab */
enum { H_NONE = -1, H_MIC, H_CAM, H_ADMIN, H_ALWAYS, H_TAB0, H_TAB1, H_TAB2, H_RESET_NUM, H_RESET_ALL,
       H_INSTALL, H_PROTECT, H_CLOSE, H_DELAY0, H_DELAY1, H_DELAY2, H_DELAY3,
       H_MON0, H_MON1, H_MON2, H_MON3, H_MON4, H_MON5, H_VOL,
       H_AUTOSTART, H_UPDATES, H_SCHED, H_CHECK, H_LOG, H_COUNT };
enum { TIMER_ANIM = 2, TIMER_DISARM };

static const int DELAYS[4] = { 3, 6, 15, 30 };

static ULONG_PTR g_gdip;
static int       g_dpi = 96, g_hot = H_NONE, g_down = H_NONE, g_focus = H_NONE;
static int       g_armed = H_NONE;          /* кнопка сброса ждёт второго нажатия */
static RECT      g_hit[H_COUNT];
static float     g_anim[H_COUNT];   /* положение переключателей 0..1 */
static HFONT     g_fBig, g_fBody, g_fSmall;
static int       g_chartMode, g_chartHover = -1;
static struct { int x, y, pitch, cols, first; } g_chart;

static void set_protection(BOOL on);
static int  g_nSched;
static void sched_show(void);
static BOOL autostart_get(void);
static void autostart_set(BOOL on);
static void open_log(void);
static void vol_set(int v, BOOL save);
static struct { int x0, x1, drag; } g_volTrack;   /* дорожка ползунка громкости и курсор при перетаскивании, px */

static int px(int dp) { return MulDiv(dp, g_dpi, 96); }
static float pxf(float dp) { return dp * g_dpi / 96.f; }

static BOOL switch_value(int id)
{
    switch (id) {
    case H_PROTECT:   return !g_paused;
    case H_CLOSE:     return g_cfg.closeAfter;
    case H_AUTOSTART: return autostart_get();
    case H_UPDATES:   return g_cfg.checkUpdates;
    }
    return FALSE;
}

static BOOL banner_visible(void)
{
    return g_upd == UPD_AVAILABLE || g_upd == UPD_DOWNLOADING ||
           g_upd == UPD_INSTALL_FAILED || g_upd == UPD_READY;
}

static int ui_content_dp(void)
{
    int right = RIGHT_DP + (banner_visible() ? 76 : 0);
    return LEFT_DP > right ? LEFT_DP : right;
}

static int ui_height_dp(void) { return ui_content_dp() + 56; }

static void ui_refresh(void)
{
    if (!g_ui) return;
    RECT r = { 0, 0, px(UI_W), px(ui_height_dp()) }, cur;
    GetClientRect(g_ui, &cur);
    if (cur.bottom != r.bottom || cur.right != r.right) {
        AdjustWindowRectExForDpi(&r, (DWORD)GetWindowLongPtrW(g_ui, GWL_STYLE), FALSE, 0, g_dpi);
        SetWindowPos(g_ui, NULL, 0, 0, r.right - r.left, r.bottom - r.top,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    InvalidateRect(g_ui, NULL, FALSE);
}

static void fonts_make(void)
{
    if (g_fBig) { DeleteObject(g_fBig); DeleteObject(g_fBody); DeleteObject(g_fSmall); }
    const WCHAR *face = L"Segoe UI Variable Text";
    g_fBig   = CreateFontW(-px(64), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                           CLEARTYPE_QUALITY, 0, L"Segoe UI Variable Display");
    g_fBody  = CreateFontW(-px(14), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                           CLEARTYPE_QUALITY, 0, face);
    g_fSmall = CreateFontW(-px(12), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                           CLEARTYPE_QUALITY, 0, face);
}

static GpPath *rr_path(float x, float y, float w, float h, float r)
{
    GpPath *p;
    float d = r * 2;
    GdipCreatePath(FillModeAlternate, &p);
    GdipAddPathArc(p, x, y, d, d, 180, 90);
    GdipAddPathArc(p, x + w - d, y, d, d, 270, 90);
    GdipAddPathArc(p, x + w - d, y + h - d, d, d, 0, 90);
    GdipAddPathArc(p, x, y + h - d, d, d, 90, 90);
    GdipClosePathFigure(p);
    return p;
}

static void round_rect(GpGraphics *g, ARGB color, float x, float y, float w, float h, float r)
{
    GpPath *p = rr_path(x, y, w, h, r);
    GpSolidFill *b;
    GdipCreateSolidFill(color, &b);
    GdipFillPath(g, (GpBrush *)b, p);
    GdipDeleteBrush((GpBrush *)b);
    GdipDeletePath(p);
}

static void focus_ring(GpGraphics *g, RECT r, int radius)
{
    GpPen *pen;
    GpPath *p = rr_path(r.left + 1.f, r.top + 1.f, r.right - r.left - 2.f, r.bottom - r.top - 2.f, (float)px(radius));
    GdipCreatePen1(C_LINK, (float)px(2), UnitPixel, &pen);
    GdipDrawPath(g, pen, p);
    GdipDeletePen(pen);
    GdipDeletePath(p);
}

static ARGB mix(ARGB a, ARGB b, float t)
{
    ARGB out = 0xFF000000u;
    for (int s = 0; s < 24; s += 8) {
        int ca = (a >> s) & 255, cb = (b >> s) & 255;
        out |= (ARGB)(ca + (int)((cb - ca) * t)) << s;
    }
    return out;
}

static void text(HDC dc, HFONT f, ARGB color, const WCHAR *s, RECT r, UINT fmt)
{
    SelectObject(dc, f);
    SetTextColor(dc, RGB((color >> 16) & 255, (color >> 8) & 255, color & 255));
    DrawTextW(dc, s, -1, &r, fmt | DT_SINGLELINE | DT_NOPREFIX);
}

static int text_width(HDC dc, HFONT f, const WCHAR *s)
{
    SIZE z;
    SelectObject(dc, f);
    GetTextExtentPoint32W(dc, s, (int)wcslen(s), &z);
    return z.cx;
}

static const WCHAR *times_word(int n)
{
    int d = n % 10, h = n % 100;
    return d >= 2 && d <= 4 && (h < 12 || h > 14) ? L"раза" : L"раз";
}

/* Капсула-кнопка или сегмент: подложка по состоянию наведения и нажатия. */
static ARGB press_color(int id, ARGB base)
{
    return g_down == id ? C_LINE : g_hot == id ? C_HOVER : base;
}

/* ---------- микрофон и камера ---------- */

static GpPen *icon_pen(ARGB color, float width)
{
    GpPen *pen;
    GdipCreatePen1(color, width, UnitPixel, &pen);
    GdipSetPenStartCap(pen, LineCapRound);
    GdipSetPenEndCap(pen, LineCapRound);
    GdipSetPenLineJoin(pen, LineJoinRound);
    return pen;
}

/* Значки 24x24 dp в духе панели Zoom: контур, выключенное перечёркнуто красным. */
static void draw_icon(GpGraphics *g, BOOL camera, BOOL on, BOOL enabled, ARGB bg, float cx, float ty)
{
    float u = pxf(1);
    GpPen *pen = icon_pen(enabled ? C_TEXT : C_OFF, 1.7f * u);
    if (!camera) {
        GpPath *p = rr_path(cx - 4.5f * u, ty + 1 * u, 9 * u, 13 * u, 4.5f * u);
        GdipDrawPath(g, pen, p);
        GdipDeletePath(p);
        GdipDrawArc(g, pen, cx - 8 * u, ty - 1 * u, 16 * u, 20 * u, 0, 180);
        GdipDrawLine(g, pen, cx, ty + 19 * u, cx, ty + 23 * u);
        GdipDrawLine(g, pen, cx - 4 * u, ty + 23 * u, cx + 4 * u, ty + 23 * u);
    } else {
        GpPath *p = rr_path(cx - 11 * u, ty + 6 * u, 15 * u, 12 * u, 3 * u);
        GdipDrawPath(g, pen, p);
        GdipDeletePath(p);
        GpPointF lens[4] = { { cx + 4 * u, ty + 10.5f * u }, { cx + 11 * u, ty + 7 * u },
                             { cx + 11 * u, ty + 17 * u }, { cx + 4 * u, ty + 13.5f * u } };
        GdipDrawPolygon(g, pen, lens, 4);
    }
    GdipDeletePen(pen);
    if (!on) {
        GpPen *gap = icon_pen(bg, 4.6f * u), *red = icon_pen(enabled ? C_RED : mix(C_RED, bg, .45f), 1.9f * u);
        GdipDrawLine(g, gap, cx - 10 * u, ty + 1 * u, cx + 10 * u, ty + 23 * u);
        GdipDrawLine(g, red, cx - 10 * u, ty + 1 * u, cx + 10 * u, ty + 23 * u);
        GdipDeletePen(gap);
        GdipDeletePen(red);
    }
}

/* Галочка 18 dp с подписью; вся строка нажимается. */
static void draw_check(GpGraphics *g, HDC dc, int id, BOOL on, const WCHAR *label, int x, int y, int r)
{
    RECT row = { x, y, r, y + px(32) };
    g_hit[id] = row;
    float bx = (float)x + px(6), by = (float)y + px(7), sz = pxf(18);
    if (g) {
        if (g_hot == id || g_down == id)
            round_rect(g, C_HOVER, (float)x, (float)y, (float)(r - x), (float)px(32), (float)px(10));
        if (on) {
            round_rect(g, C_ACCENT, bx, by, sz, sz, pxf(5));
            GpPen *pen = icon_pen(C_TEXT, pxf(2));
            GpPointF tick[3] = { { bx + pxf(4.5f), by + pxf(9.5f) }, { bx + pxf(7.8f), by + pxf(12.8f) },
                                 { bx + pxf(13.5f), by + pxf(5.5f) } };
            GdipDrawLines(g, pen, tick, 3);
            GdipDeletePen(pen);
        } else {
            GpPen *pen = icon_pen(C_OFF, pxf(1.6f));
            GpPath *p = rr_path(bx, by, sz, sz, pxf(5));
            GdipDrawPath(g, pen, p);
            GdipDeletePath(p);
            GdipDeletePen(pen);
        }
        if (g_focus == id) focus_ring(g, row, 10);
    } else {
        text(dc, g_fSmall, C_TEXT, label, (RECT){ x + px(32), y, r - px(6), y + px(32) }, DT_VCENTER | DT_END_ELLIPSIS);
    }
}

static int draw_join(GpGraphics *g, HDC dc, int L, int R, int y)
{
    if (g) round_rect(g, C_TILE, (float)L, (float)y, (float)(R - L), (float)px(JOIN_H), (float)px(UI_RADIUS));
    else text(dc, g_fBody, C_TEXT, L"При входе в конференцию", (RECT){ L + px(16), y + px(8), R - px(16), y + px(40) }, DT_VCENTER);
    int bw = (R - L - px(32 + 8)) / 2;
    for (int k = 0; k < 2; k++) {
        int id = H_MIC + k;
        BOOL on = k ? g_joinCam : g_joinMic;
        int bx = L + px(16) + k * (bw + px(8));
        RECT b = { bx, y + px(44), bx + bw, y + px(108) };
        /* без прав администратора Zoom эти настройки не примет - кнопки неактивны */
        if (g_elevated) g_hit[id] = b;
        ARGB bg = g_elevated ? press_color(id, C_CANVAS) : C_CANVAS;
        if (g) {
            round_rect(g, bg, (float)b.left, (float)b.top, (float)bw, (float)(b.bottom - b.top), (float)px(12));
            draw_icon(g, k, on, g_elevated, bg, (b.left + b.right) / 2.f, b.top + pxf(9));
            if (g_focus == id) focus_ring(g, b, 12);
        } else {
            const WCHAR *label = k ? (on ? L"Камера включена" : L"Камера выключена")
                                   : (on ? L"Микрофон включён" : L"Микрофон выключен");
            text(dc, g_fSmall, on && g_elevated ? C_TEXT : C_MUTED, label, (RECT){ b.left, b.top + px(38), b.right, b.top + px(58) }, DT_CENTER | DT_VCENTER);
        }
    }

    int ry = y + px(116);
    if (!g_elevated) {
        /* кнопка перезапуска от администратора и галочка "Всегда" */
        int bw2 = (R - L - px(32)) * 3 / 5;
        RECT b = { L + px(16), ry, L + px(16) + bw2, ry + px(32) };
        g_hit[H_ADMIN] = b;
        if (g) {
            ARGB c = g_elevating ? C_HOVER : g_down == H_ADMIN ? mix(C_ACCENT, C_CANVAS, .25f)
                   : g_hot == H_ADMIN ? mix(C_ACCENT, C_TEXT, .12f) : C_ACCENT;
            round_rect(g, c, (float)b.left, (float)b.top, (float)bw2, (float)px(32), (float)px(16));
            if (g_focus == H_ADMIN) focus_ring(g, b, 15);
        } else {
            text(dc, g_fSmall, C_TEXT, g_elevating ? L"Жду разрешения…" : L"Запустить от администратора", b, DT_CENTER | DT_VCENTER);
        }
        draw_check(g, dc, H_ALWAYS, g_adminTick, L"Всегда", b.right + px(8), ry, R - px(10));
    } else if (!g_alwaysAdmin) {
        draw_check(g, dc, H_ALWAYS, FALSE, L"Всегда запускать от администратора", L + px(10), ry, R - px(10));
    } else if (dc) {
        const WCHAR *note = g_joinMsg[0] ? g_joinMsg : L"Так их сразу покажет окно перед входом";
        text(dc, g_fSmall, C_MUTED, note, (RECT){ L + px(16), ry, R - px(16), ry + px(32) }, DT_VCENTER | DT_END_ELLIPSIS);
    }
    /* ошибки и ожидание - справа от заголовка, пока строка внизу занята */
    if (dc && g_joinMsg[0] && !(g_elevated && g_alwaysAdmin))
        text(dc, g_fSmall, C_MUTED, g_joinMsg, (RECT){ L + px(180), y + px(8), R - px(16), y + px(40) }, DT_RIGHT | DT_VCENTER | DT_END_ELLIPSIS);
    return y + px(JOIN_H);
}

/* ---------- график ---------- */

static const WCHAR *const MONTHS[12] = { L"янв.", L"февр.", L"март", L"апр.", L"май", L"июнь",
                                         L"июль", L"авг.", L"сент.", L"окт.", L"нояб.", L"дек." };
static const WCHAR *const MONTHS_OF[12] = { L"янв.", L"февр.", L"мар.", L"апр.", L"мая", L"июня",
                                            L"июля", L"авг.", L"сент.", L"окт.", L"нояб.", L"дек." };

static int hist_base(void) { return g_histDay - (HIST_DAYS - 1); }

static int day_blocked(int day)
{
    int i = day - hist_base();
    return day > g_histDay || i < 0 ? 0 : g_hist[i].blocked;
}

static int day_closed(int day)
{
    int i = day - hist_base();
    return day > g_histDay || i < 0 ? 0 : g_hist[i].closed;
}

static int week_sum(int c)
{
    int s = 0;
    for (int r = 0; r < 7; r++) s += day_blocked(g_chart.first + c * 7 + r);
    return s;
}

/* сколько всего отбили к концу недели c */
static long week_total(int c)
{
    long s = g_histBefore;
    int last = g_chart.first + c * 7 + 6;
    for (int d = hist_base(); d <= last && d <= g_histDay; d++) s += day_blocked(d);
    return s;
}

static long column_value(int c) { return g_chartMode == 1 ? week_sum(c) : week_total(c); }

static void date_text(WCHAR *buf, int n, int day)
{
    SYSTEMTIME t;
    day_date(day, &t);
    swprintf(buf, n, L"%d %ls", t.wDay, MONTHS_OF[t.wMonth - 1]);
}

static ARGB heat(int v, int max)
{
    static const ARGB LEVELS[5] = { C_HOVER, 0xFF0A3D6Bu, 0xFF0F5CA8u, 0xFF2F86E6u, 0xFF7DBEFFu };
    if (v <= 0 || max <= 0) return LEVELS[0];
    int lv = (v * 4 + max - 1) / max;
    return LEVELS[lv < 1 ? 1 : lv > 4 ? 4 : lv];
}

static int draw_chart(GpGraphics *g, HDC dc, int L, int R, int y)
{
    WCHAR buf[96], d1[24];
    hist_roll();
    if (g) {
        round_rect(g, C_TILE, (float)L, (float)y, (float)(R - L), (float)px(CHART_H), (float)px(UI_RADIUS));
        round_rect(g, C_CANVAS, (float)L + px(16), (float)y + px(44), (float)(R - L - px(32)), (float)px(36), (float)px(18));
    }
    /* вкладки */
    static const WCHAR *const TABS[3] = { L"По дням", L"По неделям", L"Всего" };
    int x0 = L + px(16 + 3), sw = (R - L - px(38)) / 3;
    for (int k = 0; k < 3; k++) {
        RECT seg = { x0 + k * sw, y + px(47), x0 + (k + 1) * sw, y + px(77) };
        g_hit[H_TAB0 + k] = seg;
        if (g) {
            if (k == g_chartMode || g_hot == H_TAB0 + k)
                round_rect(g, k == g_chartMode ? C_ACCENT : C_TILE, (float)seg.left, (float)seg.top, (float)sw, (float)px(30), (float)px(15));
            if (g_focus == H_TAB0 + k) focus_ring(g, seg, 14);
        } else {
            text(dc, g_fSmall, C_TEXT, TABS[k], seg, DT_CENTER | DT_VCENTER);
        }
    }

    /* сетка: колонка - неделя (пн..вс), последняя - текущая */
    int cols = CHART_WEEKS, aL = L + px(16), aR = R - px(16);
    int pitch = (aR - aL) / cols;
    SYSTEMTIME today;
    day_date(g_histDay, &today);
    g_chart.pitch = pitch;
    g_chart.cols = cols;
    g_chart.x = aL + ((aR - aL) - pitch * cols) / 2;
    g_chart.y = y + px(94);
    g_chart.first = g_histDay - (today.wDayOfWeek + 6) % 7 - (cols - 1) * 7;
    int gh = pitch * 7, cell = pitch - (pitch / 5 > 2 ? pitch / 5 : 2);
    int off = (pitch - cell) / 2;

    if (g) {
        if (g_chartMode == 0) {
            int max = 0;
            for (int d = g_chart.first; d <= g_histDay; d++) if (day_blocked(d) > max) max = day_blocked(d);
            for (int c = 0; c < cols; c++)
                for (int r = 0; r < 7; r++) {
                    int day = g_chart.first + c * 7 + r;
                    if (day > g_histDay) continue;
                    float cx = (float)(g_chart.x + c * pitch + off), cy = (float)(g_chart.y + r * pitch + off);
                    round_rect(g, heat(day_blocked(day), max), cx, cy, (float)cell, (float)cell, cell / 2.f);
                    if (g_chartHover == c * 7 + r) {
                        GpPen *pen = icon_pen(C_TEXT, pxf(1.5f));
                        GdipDrawEllipse(g, pen, cx - pxf(1.5f), cy - pxf(1.5f), cell + pxf(3), cell + pxf(3));
                        GdipDeletePen(pen);
                    }
                }
        } else {
            long max = 0;
            for (int c = 0; c < cols; c++) if (column_value(c) > max) max = column_value(c);
            for (int c = 0; c < cols; c++) {
                long v = column_value(c);
                float bh = max > 0 ? (float)v / max * (gh - px(2)) : 0;
                if (bh < pxf(3)) bh = pxf(3);
                ARGB col = v == 0 ? C_HOVER : g_chartHover == c ? 0xFF7DBEFFu : 0xFF2F86E6u;
                float bx = (float)(g_chart.x + c * pitch + off);
                round_rect(g, col, bx, g_chart.y + gh - bh, (float)cell, bh, (cell < bh ? cell : bh) / 2.f);
            }
        }
    } else {
        /* подписи месяцев под неделями, где месяц сменился */
        int lastX = -10000, ly = g_chart.y + gh + px(4);
        for (int c = 0; c < cols; c++) {
            SYSTEMTIME a, b;
            day_date(g_chart.first + c * 7, &a);
            BOOL change;
            if (c == 0) {
                /* первая колонка подписана, только если до смены месяца далеко */
                day_date(g_chart.first + 3 * 7, &b);
                change = a.wMonth == b.wMonth;
            } else {
                day_date(g_chart.first + (c - 1) * 7, &b);
                change = a.wMonth != b.wMonth;
            }
            int x = g_chart.x + c * pitch + off;
            if (!change || x - lastX < px(34)) continue;
            text(dc, g_fSmall, C_MUTED, MONTHS[a.wMonth - 1], (RECT){ x, ly, x + px(48), ly + px(18) }, DT_LEFT | DT_VCENTER);
            lastX = x;
        }

        /* заголовок и подсказка справа: наведённый день/неделя или итог */
        text(dc, g_fBody, C_TEXT, L"Отбили Zoom", (RECT){ L + px(16), y + px(8), R, y + px(40) }, DT_VCENTER);
        int h = g_chartHover;
        if (h >= 0 && g_chartMode == 0) {
            int day = g_chart.first + h, bl = day_blocked(day), cl = day_closed(day);
            date_text(d1, 24, day);
            if (cl) swprintf(buf, 96, L"%ls: %d, закрыт %d", d1, bl, cl);
            else swprintf(buf, 96, L"%ls: %d %ls", d1, bl, times_word(bl));
        } else if (h >= 0 && g_chartMode == 1) {
            date_text(d1, 24, g_chart.first + h * 7);
            swprintf(buf, 96, L"Неделя с %ls: %ld", d1, column_value(h));
        } else if (h >= 0) {
            int end = g_chart.first + h * 7 + 6;
            date_text(d1, 24, end < g_histDay ? end : g_histDay);
            swprintf(buf, 96, L"К %ls: %ld", d1, column_value(h));
        } else if (g_chartMode == 2) {
            swprintf(buf, 96, L"Всего: %ld", week_total(cols - 1));
        } else {
            long sum = 0;
            for (int c = 0; c < cols; c++) sum += week_sum(c);
            swprintf(buf, 96, L"За полгода: %ld", sum);
        }
        text(dc, g_fSmall, C_MUTED, buf, (RECT){ L + px(120), y + px(8), R - px(16), y + px(40) }, DT_RIGHT | DT_VCENTER);
    }
    return y + px(CHART_H);
}

static int chart_hit(int x, int y)
{
    if (!g_chart.pitch) return -1;
    int dx = x - g_chart.x, dy = y - g_chart.y;
    if (dx < 0 || dy < 0) return -1;
    int c = dx / g_chart.pitch, r = dy / g_chart.pitch;
    if (c >= g_chart.cols || r >= 7) return -1;
    if (g_chartMode) return c;
    return g_chart.first + c * 7 + r > g_histDay ? -1 : c * 7 + r;
}

/* ---------- сброс ---------- */

static int draw_reset(GpGraphics *g, HDC dc, int L, int R, int y)
{
    int bw = (R - L - px(8)) / 2;
    static const WCHAR *const LABELS[2] = { L"Сбросить числа", L"Сбросить всё" };
    for (int k = 0; k < 2; k++) {
        int id = H_RESET_NUM + k, bx = L + k * (bw + px(8));
        RECT b = { bx, y, bx + bw, y + px(36) };
        g_hit[id] = b;
        BOOL armed = g_armed == id;
        if (g) {
            round_rect(g, armed ? 0xFF3A1C1Bu : press_color(id, C_TILE), (float)b.left, (float)b.top, (float)bw, (float)px(36), (float)px(18));
            if (g_focus == id) focus_ring(g, b, 17);
        } else {
            text(dc, g_fSmall, armed ? C_RED : C_TEXT, armed ? L"Точно? Нажмите ещё раз" : LABELS[k], b, DT_CENTER | DT_VCENTER);
        }
    }
    return y + px(36);
}

static void reset_numbers(void)
{
    g_cfg.blocked = g_cfg.closed = 0;
    store_save_int(L"Blocked", 0);
    store_save_int(L"Closed", 0);
    logf_(L"счётчики сброшены");
}

static void reset_all(void)
{
    reset_numbers();
    hist_clear();
    g_cfg.closeAfter = TRUE;    store_save_int(L"CloseAfter", 1);
    g_cfg.delaySec = 6;         store_save_int(L"DelaySec", 6);
    g_cfg.checkUpdates = TRUE;  store_save_int(L"CheckUpdates", 1);
    g_cfg.monitor = 0;          store_save_int(L"Monitor", 0);
    if (g_cfg.volume >= 0) vol_set(100, TRUE);
    g_chartMode = 0;            store_save_int(L"ChartMode", 0);
    set_protection(TRUE);
    logf_(L"всё сброшено: счётчики, история и настройки");
}

/* ---------- правая колонка: настройки ---------- */

static int vol_shown(void) { return g_cfg.volume < 0 ? 100 : g_cfg.volume; }

/* Громкость Zoom: заголовок со значением и ползунок; меняется сразу, во время конференции тоже. */
static int draw_volume(GpGraphics *g, HDC dc, int L, int R, int y)
{
    int v = vol_shown();
    int x0 = L + px(16 + 10), x1 = R - px(16 + 10), cy = y + px(56);
    g_volTrack.x0 = x0;
    g_volTrack.x1 = x1;
    RECT row = { L + px(6), y + px(40), R - px(6), y + px(72) };
    g_hit[H_VOL] = row;
    if (g) {
        round_rect(g, C_TILE, (float)L, (float)y, (float)(R - L), (float)px(VOL_H), (float)px(UI_RADIUS));
        /* при перетаскивании ручка идёт точно за курсором, а не шагами по 1 % */
        float kx = g_down == H_VOL ? (float)max(x0, min(x1, g_volTrack.drag)) : x0 + (x1 - x0) * v / 100.f;
        float th = pxf(4);
        round_rect(g, C_OFF, (float)x0, cy - th / 2, (float)(x1 - x0), th, th / 2);
        if (kx > x0) round_rect(g, C_ACCENT, (float)x0, cy - th / 2, kx - x0, th, th / 2);
        float knob = pxf(g_down == H_VOL ? 22 : g_hot == H_VOL ? 21 : 20);
        round_rect(g, C_TEXT, kx - knob / 2, cy - knob / 2, knob, knob, knob / 2);
        if (g_focus == H_VOL) focus_ring(g, row, 14);
    } else {
        WCHAR buf[32];
        text(dc, g_fBody, C_TEXT, L"Громкость Zoom", (RECT){ L + px(16), y + px(8), R - px(80), y + px(40) }, DT_VCENTER);
        swprintf(buf, 32, L"%d %%", v);
        text(dc, g_fBody, g_cfg.volume < 0 ? C_MUTED : C_TEXT, buf, (RECT){ R - px(96), y + px(8), R - px(16), y + px(40) }, DT_RIGHT | DT_VCENTER);
    }
    return y + px(VOL_H + 16);
}

static void vol_from_x(int x, BOOL save)
{
    int w = g_volTrack.x1 - g_volTrack.x0;
    if (w <= 0) return;
    g_volTrack.drag = x;
    int v = MulDiv(max(0, min(w, x - g_volTrack.x0)), 100, w);
    vol_set(v, save);
    InvalidateRect(g_ui, NULL, FALSE);
}

static int draw_settings(GpGraphics *g, HDC dc, int L, int R, int y)
{
    WCHAR buf[128];
    if (banner_visible()) {
        RECT card = { L, y, R, y + px(60) };
        const WCHAR *title, *action = NULL;
        switch (g_upd) {
        case UPD_DOWNLOADING:    title = L"Скачиваю обновление…"; break;
        case UPD_READY:          title = L"Перезапускаюсь…"; break;
        case UPD_INSTALL_FAILED: title = L"Не удалось обновить"; action = L"Повторить"; break;
        default:
            swprintf(buf, 128, L"Доступна версия %ls", g_newVersion);
            title = buf; action = L"Обновить";
        }
        RECT btn = { R - px(12 + 104), y + px(12), R - px(12), y + px(48) };
        if (action) g_hit[H_INSTALL] = btn;
        if (g) {
            round_rect(g, C_TILE, (float)card.left, (float)y, (float)(R - L), (float)px(60), (float)px(UI_RADIUS));
            if (action) {
                ARGB c = g_down == H_INSTALL ? mix(C_ACCENT, C_CANVAS, .25f)
                       : g_hot == H_INSTALL ? mix(C_ACCENT, C_TEXT, .12f) : C_ACCENT;
                round_rect(g, c, (float)btn.left, (float)btn.top, (float)px(104), (float)px(36), (float)px(18));
                if (g_focus == H_INSTALL) focus_ring(g, btn, 17);
            }
        } else {
            if (g_upd == UPD_INSTALL_FAILED && *g_updError) {
                text(dc, g_fBody, C_TEXT, title, (RECT){ L + px(16), y + px(10), btn.left, y + px(30) }, DT_VCENTER);
                text(dc, g_fSmall, C_MUTED, g_updError, (RECT){ L + px(16), y + px(30), btn.left - px(4), y + px(50) }, DT_VCENTER | DT_END_ELLIPSIS);
            } else {
                text(dc, g_fBody, C_TEXT, title, (RECT){ L + px(16), y, btn.left, y + px(60) }, DT_VCENTER);
            }
            if (action) text(dc, g_fBody, C_TEXT, action, btn, DT_CENTER | DT_VCENTER);
        }
        y += px(76);
    }

    static const struct { int id; const WCHAR *label; } rows[] = {
        { H_PROTECT,   L"Защита от Zoom" },
        { H_CLOSE,     L"Закрывать Zoom после конференции" },
        { H_AUTOSTART, L"Запускать вместе с Windows" },
        { H_UPDATES,   L"Проверять обновления при запуске" },
    };
    for (int i = 0; i < 4; i++) {
        if (i == 2) {
            struct mon_list ml = monitors_get();
            int n = ml.n + 1, sel = g_cfg.monitor <= ml.n ? g_cfg.monitor : 0;
            int x0 = L + px(16 + 3), sw = (R - L - px(38)) / n;
            if (g) {
                round_rect(g, C_TILE, (float)L, (float)y, (float)(R - L), (float)px(96), (float)px(UI_RADIUS));
                round_rect(g, C_CANVAS, (float)L + px(16), (float)y + px(44), (float)(R - L - px(32)), (float)px(36), (float)px(18));
            } else {
                text(dc, g_fBody, C_TEXT, L"Монитор для конференции", (RECT){ L + px(16), y + px(8), R, y + px(40) }, DT_VCENTER);
            }
            for (int k = 0; k < n; k++) {
                RECT seg = { x0 + k * sw, y + px(47), x0 + (k + 1) * sw, y + px(77) };
                g_hit[H_MON0 + k] = seg;
                if (g) {
                    if (k == sel || g_hot == H_MON0 + k)
                        round_rect(g, k == sel ? C_ACCENT : C_TILE, (float)seg.left, (float)seg.top, (float)sw, (float)px(30), (float)px(15));
                    if (g_focus == H_MON0 + k) focus_ring(g, seg, 14);
                } else {
                    if (k == 0) wcscpy(buf, L"Авто");
                    else if (k == 1 && n <= 4) wcscpy(buf, L"Основной");
                    else swprintf(buf, 128, L"%d", k);
                    text(dc, g_fSmall, C_TEXT, buf, seg, DT_CENTER | DT_VCENTER);
                }
            }
            y += px(96 + 16);
            y = draw_volume(g, dc, L, R, y);
        }
        int first = i == 0 || i == 2;
        if (first && g) {
            int h = px(i == 0 ? UI_ROW * 2 + 92 : UI_ROW * 2);
            round_rect(g, C_TILE, (float)L, (float)y, (float)(R - L), (float)h, (float)px(UI_RADIUS));
        }
        int id = rows[i].id;
        RECT row = { L, y, R, y + px(UI_ROW) };
        g_hit[id] = row;
        if (g) {
            if (g_hot == id || g_down == id)
                round_rect(g, C_HOVER, (float)L + px(4), (float)y + px(4), (float)(R - L - px(8)), (float)px(UI_ROW - 8), (float)px(12));
            float t = g_anim[id];
            float sx = (float)(R - px(16 + 40)), sy = (float)(y + px(14));
            float inset = (float)px(2), knob = (float)px(20);
            float grow = g_down == id ? (float)px(3) : 0;
            round_rect(g, mix(C_OFF, C_ACCENT, t), sx, sy, (float)px(40), (float)px(24), (float)px(12));
            round_rect(g, C_TEXT, sx + inset + t * (px(16) - grow), sy + inset, knob + grow, knob, knob / 2);
            if (g_focus == id) focus_ring(g, row, 14);
        } else {
            text(dc, g_fBody, C_TEXT, rows[i].label, (RECT){ L + px(16), y, R - px(64), y + px(UI_ROW) }, DT_VCENTER);
        }
        y += px(UI_ROW);

        if (id == H_CLOSE) {
            ARGB ink = g_cfg.closeAfter ? C_TEXT : C_MUTED;
            if (g) {
                round_rect(g, C_LINE, (float)L + px(16), (float)y, (float)(R - L - px(32)), (float)px(1), px(1) / 2.f);
                round_rect(g, C_CANVAS, (float)L + px(16), (float)y + px(40), (float)(R - L - px(32)), (float)px(36), (float)px(18));
            } else {
                text(dc, g_fSmall, C_MUTED, L"Сразу, если вы вышли сами; иначе через", (RECT){ L + px(16), y + px(10), R, y + px(34) }, DT_VCENTER);
            }
            int x0 = L + px(16 + 3), sw = (R - L - px(38)) / 4;
            for (int k = 0; k < 4; k++) {
                RECT seg = { x0 + k * sw, y + px(43), x0 + (k + 1) * sw, y + px(73) };
                if (g_cfg.closeAfter) g_hit[H_DELAY0 + k] = seg;
                if (g) {
                    BOOL sel = DELAYS[k] == g_cfg.delaySec;
                    if (sel || g_hot == H_DELAY0 + k)
                        round_rect(g, sel ? (g_cfg.closeAfter ? C_ACCENT : C_HOVER) : C_TILE,
                                   (float)seg.left, (float)seg.top, (float)sw, (float)px(30), (float)px(15));
                    if (g_focus == H_DELAY0 + k) focus_ring(g, seg, 14);
                } else {
                    swprintf(buf, 128, L"%d с", DELAYS[k]);
                    text(dc, g_fSmall, ink, buf, seg, DT_CENTER | DT_VCENTER);
                }
            }
            y += px(92) + px(16);
        }
    }

    /* пароли по расписанию: открывает отдельное окно */
    y += px(16);
    RECT row = { L, y, R, y + px(UI_ROW) };
    g_hit[H_SCHED] = row;
    if (g) {
        round_rect(g, C_TILE, (float)L, (float)y, (float)(R - L), (float)px(UI_ROW), (float)px(UI_RADIUS));
        if (g_hot == H_SCHED || g_down == H_SCHED)
            round_rect(g, C_HOVER, (float)L + px(4), (float)y + px(4), (float)(R - L - px(8)), (float)px(UI_ROW - 8), (float)px(12));
        if (g_focus == H_SCHED) focus_ring(g, row, 14);
    } else {
        text(dc, g_fBody, C_TEXT, L"Пароли по расписанию", (RECT){ L + px(16), y, R - px(64), y + px(UI_ROW) }, DT_VCENTER);
        if (g_nSched) swprintf(buf, 128, L"%d  ›", g_nSched); else wcscpy(buf, L"нет  ›");
        text(dc, g_fBody, C_MUTED, buf, (RECT){ R - px(100), y, R - px(16), y + px(UI_ROW) }, DT_RIGHT | DT_VCENTER);
    }
    return y + px(UI_ROW);
}

/* Один проход: фигуры (dc == NULL) или текст (g == NULL) - GDI и GDI+ не смешиваем. */
static void draw(GpGraphics *g, HDC dc)
{
    memset(g_hit, 0, sizeof g_hit);
    const int L1 = px(UI_PAD), R1 = L1 + px(COL_W), L2 = R1 + px(UI_PAD), R2 = px(UI_W - UI_PAD);
    WCHAR buf[128];

    /* левая колонка: счётчик, вход в конференцию, график, сброс */
    if (dc) {
        swprintf(buf, 128, L"%d", g_cfg.blocked);
        text(dc, g_fBig, C_TEXT, buf, (RECT){ L1, px(10), R1, px(94) }, DT_CENTER | DT_VCENTER);
        swprintf(buf, 128, L"%ls отбили Zoom", times_word(g_cfg.blocked));
        text(dc, g_fBody, C_TEXT, buf, (RECT){ L1, px(92), R1, px(112) }, DT_CENTER | DT_VCENTER);
        swprintf(buf, 128, L"Закрыт после конференций: %d", g_cfg.closed);
        text(dc, g_fSmall, C_MUTED, buf, (RECT){ L1, px(112), R1, px(130) }, DT_CENTER | DT_VCENTER);
    }
    int y = draw_join(g, dc, L1, R1, px(140));
    y = draw_chart(g, dc, L1, R1, y + px(16));
    draw_reset(g, dc, L1, R1, y + px(16));

    /* правая колонка */
    draw_settings(g, dc, L2, R2, px(20));

    /* подвал: слева версия или результат проверки, справа две ссылки */
    const WCHAR *status;
    switch (g_upd) {
    case UPD_CHECKING:     status = L"Проверяю…"; break;
    case UPD_NONE:         status = L"Версия " WIDEN(APP_VERSION) L", последняя"; break;
    case UPD_CHECK_FAILED: status = L"Нет связи с GitHub"; break;
    default:               status = L"Версия " WIDEN(APP_VERSION);
    }
    HDC m = dc ? dc : GetDC(g_ui);
    int wLog = text_width(m, g_fSmall, L"Журнал"), wCheck = text_width(m, g_fSmall, L"Обновления");
    if (!dc) ReleaseDC(g_ui, m);
    int fy = px(ui_content_dp()) + px(12);
    g_hit[H_LOG]   = (RECT){ R2 - wLog - px(16), fy, R2, fy + px(32) };
    g_hit[H_CHECK] = (RECT){ g_hit[H_LOG].left - wCheck - px(16), fy, g_hit[H_LOG].left, fy + px(32) };
    if (g) {
        for (int id = H_CHECK; id <= H_LOG; id++) {
            RECT r = g_hit[id];
            if (g_hot == id || g_down == id)
                round_rect(g, g_down == id ? C_HOVER : C_TILE, (float)r.left, (float)r.top,
                           (float)(r.right - r.left), (float)(r.bottom - r.top), (float)px(16));
            if (g_focus == id) focus_ring(g, r, 15);
        }
    } else {
        text(dc, g_fSmall, C_MUTED, status, (RECT){ L1 + px(4), fy, g_hit[H_CHECK].left, fy + px(32) }, DT_VCENTER);
        text(dc, g_fSmall, C_LINK, L"Обновления", g_hit[H_CHECK], DT_CENTER | DT_VCENTER);
        text(dc, g_fSmall, C_LINK, L"Журнал", g_hit[H_LOG], DT_CENTER | DT_VCENTER);
    }
}

static void paint(HWND h)
{
    PAINTSTRUCT ps;
    HDC wdc = BeginPaint(h, &ps);
    RECT rc;
    GetClientRect(h, &rc);
    HDC dc = CreateCompatibleDC(wdc);
    HBITMAP bmp = CreateCompatibleBitmap(wdc, rc.right, rc.bottom), oldb = SelectObject(dc, bmp);
    FillRect(dc, &rc, GetStockObject(BLACK_BRUSH));
    GpGraphics *g;
    GdipCreateFromHDC(dc, &g);
    GdipSetSmoothingMode(g, SmoothingModeAntiAlias);
    GdipSetPixelOffsetMode(g, PixelOffsetModeHalf);
    draw(g, NULL);
    GdipDeleteGraphics(g);
    SetBkMode(dc, TRANSPARENT);
    draw(NULL, dc);
    BitBlt(wdc, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldb);
    DeleteObject(bmp);
    DeleteDC(dc);
    EndPaint(h, &ps);
}

static int hit_test(int x, int y)
{
    POINT p = { x, y };
    for (int i = 0; i < H_COUNT; i++)
        if (PtInRect(&g_hit[i], p)) return i;
    return H_NONE;
}

static void activate_item(int id)
{
    if (id == H_RESET_NUM || id == H_RESET_ALL) {
        /* сброс - со второго нажатия, первое только спрашивает */
        if (g_armed != id) {
            g_armed = id;
            SetTimer(g_ui, TIMER_DISARM, 4000, NULL);
            ui_refresh();
            return;
        }
        KillTimer(g_ui, TIMER_DISARM);
        g_armed = H_NONE;
        if (id == H_RESET_NUM) reset_numbers(); else reset_all();
    } else if (g_armed != H_NONE) {
        KillTimer(g_ui, TIMER_DISARM);
        g_armed = H_NONE;
    }
    switch (id) {
    case H_MIC: join_toggle(FALSE); break;
    case H_CAM: join_toggle(TRUE); break;
    case H_ADMIN: admin_restart(); break;
    case H_SCHED: sched_show(); break;
    case H_ALWAYS:
        if (g_elevated) admin_always_on();   /* права уже есть - задачу заводим сразу */
        else g_adminTick = !g_adminTick;
        break;
    case H_TAB0: case H_TAB1: case H_TAB2:
        g_chartMode = id - H_TAB0;
        g_chartHover = -1;
        store_save_int(L"ChartMode", g_chartMode);
        break;
    case H_PROTECT:   set_protection(g_paused); break;
    case H_CLOSE:
        g_cfg.closeAfter = !g_cfg.closeAfter;
        store_save_int(L"CloseAfter", g_cfg.closeAfter);
        break;
    case H_AUTOSTART: autostart_set(!autostart_get()); break;
    case H_UPDATES:
        g_cfg.checkUpdates = !g_cfg.checkUpdates;
        store_save_int(L"CheckUpdates", g_cfg.checkUpdates);
        break;
    case H_DELAY0: case H_DELAY1: case H_DELAY2: case H_DELAY3:
        g_cfg.delaySec = DELAYS[id - H_DELAY0];
        store_save_int(L"DelaySec", g_cfg.delaySec);
        break;
    case H_MON0: case H_MON1: case H_MON2: case H_MON3: case H_MON4: case H_MON5:
        g_cfg.monitor = id - H_MON0;
        store_save_int(L"Monitor", g_cfg.monitor);
        break;
    case H_INSTALL: update_install(); break;
    case H_CHECK:   update_check(FALSE); break;
    case H_LOG:     open_log(); break;
    }
    SetTimer(g_ui, TIMER_ANIM, 15, NULL);
    ui_refresh();
}

static LRESULT CALLBACK ui_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: paint(h); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_DISPLAYCHANGE: InvalidateRect(h, NULL, FALSE); return 0;
    case WM_TIMER: {
        if (wp == TIMER_DISARM) {
            KillTimer(h, TIMER_DISARM);
            g_armed = H_NONE;
            InvalidateRect(h, NULL, FALSE);
            return 0;
        }
        static const int sw[] = { H_PROTECT, H_CLOSE, H_AUTOSTART, H_UPDATES };
        BOOL moving = FALSE;
        for (int i = 0; i < 4; i++) {
            float target = switch_value(sw[i]) ? 1.f : 0.f, d = target - g_anim[sw[i]];
            if (d > .005f || d < -.005f) { g_anim[sw[i]] += d * .35f; moving = TRUE; }
            else g_anim[sw[i]] = target;
        }
        if (!moving) KillTimer(h, TIMER_ANIM);
        InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (g_down == H_VOL) { vol_from_x((short)LOWORD(lp), FALSE); return 0; }
        int id = hit_test((short)LOWORD(lp), (short)HIWORD(lp));
        int ch = chart_hit((short)LOWORD(lp), (short)HIWORD(lp));
        if (id != g_hot || ch != g_chartHover) { g_hot = id; g_chartHover = ch; InvalidateRect(h, NULL, FALSE); }
        TRACKMOUSEEVENT t = { sizeof t, TME_LEAVE, h, 0 };
        TrackMouseEvent(&t);
        return 0;
    }
    case WM_MOUSELEAVE:
        g_hot = H_NONE;
        g_chartHover = -1;
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_LBUTTONDOWN:
        g_down = hit_test((short)LOWORD(lp), (short)HIWORD(lp));
        g_focus = H_NONE;
        SetCapture(h);
        if (g_down == H_VOL) vol_from_x((short)LOWORD(lp), FALSE);
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_LBUTTONUP: {
        int was = g_down;
        g_down = H_NONE;
        ReleaseCapture();
        if (was == H_VOL) { vol_from_x((short)LOWORD(lp), TRUE); return 0; }
        if (was != H_NONE && was == hit_test((short)LOWORD(lp), (short)HIWORD(lp))) activate_item(was);
        else InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && g_hot != H_NONE) {
            SetCursor(LoadCursorW(NULL, (LPCWSTR)IDC_HAND));
            return TRUE;
        }
        break;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) { DestroyWindow(h); return 0; }
        if (wp == VK_TAB) {
            int dir = GetKeyState(VK_SHIFT) < 0 ? H_COUNT - 1 : 1;
            int id = g_focus == H_NONE ? (dir == 1 ? H_COUNT - 1 : 0) : g_focus;
            do id = (id + dir) % H_COUNT; while (IsRectEmpty(&g_hit[id]));
            g_focus = id;
            InvalidateRect(h, NULL, FALSE);
            return 0;
        }
        if (g_focus == H_VOL && (wp == VK_LEFT || wp == VK_RIGHT || wp == VK_DOWN || wp == VK_UP ||
                                 wp == VK_HOME || wp == VK_END)) {
            int v = vol_shown();
            v = wp == VK_HOME ? 0 : wp == VK_END ? 100 : v + (wp == VK_RIGHT || wp == VK_UP ? 5 : -5);
            vol_set(v, TRUE);
            InvalidateRect(h, NULL, FALSE);
            return 0;
        }
        if ((wp == VK_SPACE || wp == VK_RETURN) && g_focus != H_NONE && !IsRectEmpty(&g_hit[g_focus])) {
            activate_item(g_focus);
            return 0;
        }
        break;
    case WM_MOUSEWHEEL:
        if (g_hot == H_VOL) {
            vol_set(vol_shown() + (GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 5 : -5), TRUE);
            InvalidateRect(h, NULL, FALSE);
            return 0;
        }
        break;
    case WM_DPICHANGED: {
        g_dpi = HIWORD(wp);
        fonts_make();
        const RECT *r = (const RECT *)lp;
        SetWindowPos(h, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        ui_refresh();
        return 0;
    }
    case WM_DESTROY:
        g_ui = NULL;
        g_hot = g_down = g_focus = g_armed = H_NONE;
        g_chartHover = -1;
        if (g_gdip) { GdiplusShutdown(g_gdip); g_gdip = 0; }
        SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

/* activate = FALSE: показать поверх, не забирая фокус (предложение обновиться). */
static void ui_show(BOOL activate)
{
    if (!g_ui) {
        struct GdiplusStartupInput in = { 1, NULL, FALSE, FALSE };
        if (GdiplusStartup(&g_gdip, &in, NULL) != Ok) return;
        static BOOL registered;
        if (!registered) {
            WNDCLASSW wc = { .lpfnWndProc = ui_proc, .hInstance = GetModuleHandleW(NULL),
                             .lpszClassName = L"AntiZoomUI", .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW),
                             .hIcon = LoadIconW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1)) };
            RegisterClassW(&wc);
            registered = TRUE;
        }
        POINT cur;
        GetCursorPos(&cur);
        MONITORINFO mi = { .cbSize = sizeof mi };
        GetMonitorInfoW(MonitorFromPoint(cur, MONITOR_DEFAULTTOPRIMARY), &mi);
        DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
        g_ui = CreateWindowExW(0, L"AntiZoomUI", L"AntiZoom", style, mi.rcWork.left, mi.rcWork.top,
                               100, 100, NULL, NULL, GetModuleHandleW(NULL), NULL);
        if (!g_ui) return;
        BOOL dark = TRUE;
        DwmSetWindowAttribute(g_ui, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
        g_dpi = (int)GetDpiForWindow(g_ui);
        fonts_make();
        g_chartMode = store_get_int(L"ChartMode", 0) % 3;
        join_read();
        g_joinMsg[0] = 0;
        for (int i = 0; i < H_COUNT; i++) g_anim[i] = switch_value(i) ? 1.f : 0.f;
        RECT r = { 0, 0, px(UI_W), px(ui_height_dp()) };
        AdjustWindowRectExForDpi(&r, style, FALSE, 0, g_dpi);
        int w = r.right - r.left, ht = r.bottom - r.top;
        SetWindowPos(g_ui, NULL, (mi.rcWork.left + mi.rcWork.right - w) / 2,
                     (mi.rcWork.top + mi.rcWork.bottom - ht) / 2, w, ht, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    if (activate) {
        ShowWindow(g_ui, IsIconic(g_ui) ? SW_RESTORE : SW_SHOW);
        SetForegroundWindow(g_ui);
    } else {
        ShowWindow(g_ui, SW_SHOWNOACTIVATE);
        const UINT f = SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE;
        SetWindowPos(g_ui, HWND_TOPMOST, 0, 0, 0, 0, f);
        SetWindowPos(g_ui, HWND_NOTOPMOST, 0, 0, 0, 0, f);
    }
    ui_refresh();
}

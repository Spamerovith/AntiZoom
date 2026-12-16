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

#define UI_W       360
#define UI_PAD      20
#define UI_ROW      52
#define UI_RADIUS   16

enum { H_NONE = -1, H_PROTECT, H_CLOSE, H_DELAY0, H_DELAY1, H_DELAY2, H_DELAY3,
       H_MON0, H_MON1, H_MON2, H_MON3, H_MON4, H_MON5,
       H_AUTOSTART, H_UPDATES, H_INSTALL, H_CHECK, H_LOG, H_COUNT };
enum { TIMER_ANIM = 2 };

static const int DELAYS[4] = { 3, 6, 15, 30 };

static HWND      g_ui;
static ULONG_PTR g_gdip;
static int       g_dpi = 96, g_hot = H_NONE, g_down = H_NONE, g_focus = H_NONE;
static RECT      g_hit[H_COUNT];
static float     g_anim[H_COUNT];   /* положение переключателей 0..1 */
static HFONT     g_fBig, g_fBody, g_fSmall;

static void set_protection(BOOL on);
static BOOL autostart_get(void);
static void autostart_set(BOOL on);
static void open_log(void);

static int px(int dp) { return MulDiv(dp, g_dpi, 96); }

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

static int ui_height_dp(void)
{
    return 140 + (banner_visible() ? 76 : 0) + (UI_ROW * 2 + 92) + 16 + 96 + 16 + UI_ROW * 2 + 56;
}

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

static void round_rect(GpGraphics *g, ARGB color, float x, float y, float w, float h, float r)
{
    GpPath *p;
    GpSolidFill *b;
    float d = r * 2;
    GdipCreatePath(FillModeAlternate, &p);
    GdipAddPathArc(p, x, y, d, d, 180, 90);
    GdipAddPathArc(p, x + w - d, y, d, d, 270, 90);
    GdipAddPathArc(p, x + w - d, y + h - d, d, d, 0, 90);
    GdipAddPathArc(p, x, y + h - d, d, d, 90, 90);
    GdipClosePathFigure(p);
    GdipCreateSolidFill(color, &b);
    GdipFillPath(g, (GpBrush *)b, p);
    GdipDeleteBrush((GpBrush *)b);
    GdipDeletePath(p);
}

static void focus_ring(GpGraphics *g, RECT r, int radius)
{
    GpPath *p;
    GpPen *pen;
    float x = r.left + 1.f, y = r.top + 1.f, w = r.right - r.left - 2.f, h = r.bottom - r.top - 2.f;
    float d = px(radius) * 2.f;
    GdipCreatePath(FillModeAlternate, &p);
    GdipAddPathArc(p, x, y, d, d, 180, 90);
    GdipAddPathArc(p, x + w - d, y, d, d, 270, 90);
    GdipAddPathArc(p, x + w - d, y + h - d, d, d, 0, 90);
    GdipAddPathArc(p, x, y + h - d, d, d, 90, 90);
    GdipClosePathFigure(p);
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

/* Один проход: фигуры (dc == NULL) или текст (g == NULL) - GDI и GDI+ не смешиваем. */
static void draw(GpGraphics *g, HDC dc)
{
    memset(g_hit, 0, sizeof g_hit);
    const int L = px(UI_PAD), R = px(UI_W - UI_PAD);
    int y = 0;
    WCHAR buf[128];

    if (dc) {
        swprintf(buf, 128, L"%d", g_cfg.blocked);
        text(dc, g_fBig, C_TEXT, buf, (RECT){ L, px(10), R, px(94) }, DT_CENTER | DT_VCENTER);
        swprintf(buf, 128, L"%ls отбили Zoom", times_word(g_cfg.blocked));
        text(dc, g_fBody, C_TEXT, buf, (RECT){ L, px(92), R, px(112) }, DT_CENTER | DT_VCENTER);
        swprintf(buf, 128, L"Закрыт после конференций: %d", g_cfg.closed);
        text(dc, g_fSmall, C_MUTED, buf, (RECT){ L, px(112), R, px(130) }, DT_CENTER | DT_VCENTER);
    }
    y = px(140);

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
                text(dc, g_fSmall, C_MUTED, L"Закрывать через", (RECT){ L + px(16), y + px(10), R, y + px(34) }, DT_VCENTER);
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
    int fy = y + px(12);
    g_hit[H_LOG]   = (RECT){ R - wLog - px(16), fy, R, fy + px(32) };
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
        text(dc, g_fSmall, C_MUTED, status, (RECT){ L + px(4), fy, g_hit[H_CHECK].left, fy + px(32) }, DT_VCENTER);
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
    switch (id) {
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
        int id = hit_test((short)LOWORD(lp), (short)HIWORD(lp));
        if (id != g_hot) { g_hot = id; InvalidateRect(h, NULL, FALSE); }
        TRACKMOUSEEVENT t = { sizeof t, TME_LEAVE, h, 0 };
        TrackMouseEvent(&t);
        return 0;
    }
    case WM_MOUSELEAVE:
        g_hot = H_NONE;
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_LBUTTONDOWN:
        g_down = hit_test((short)LOWORD(lp), (short)HIWORD(lp));
        g_focus = H_NONE;
        SetCapture(h);
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_LBUTTONUP: {
        int was = g_down;
        g_down = H_NONE;
        ReleaseCapture();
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
        if ((wp == VK_SPACE || wp == VK_RETURN) && g_focus != H_NONE && !IsRectEmpty(&g_hit[g_focus])) {
            activate_item(g_focus);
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
        g_hot = g_down = g_focus = H_NONE;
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

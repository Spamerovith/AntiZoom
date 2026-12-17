/*
 * Окно "Пароли по расписанию": список правил и форма нового правила.
 * Рисуется так же, как главное окно; поля ввода - обычные EDIT Windows в тёмных "колодцах".
 */
#define SW_W 400

enum { S_NONE = -1, S_CHIP0, S_CHIP6 = S_CHIP0 + 6, S_ADD, S_DEL0, S_COUNT = S_DEL0 + SCHED_MAX };
enum { E_FROM, E_TO, E_PASS, E_COUNT };

static HWND  g_sw, g_edit[E_COUNT];
static HBRUSH g_editBrush;
static RECT  g_shit[S_COUNT], g_well[E_COUNT];
static int   g_shot = S_NONE, g_sdown = S_NONE, g_sarmed = S_NONE;
static BYTE  g_newDays = 31;
static WCHAR g_schedMsg[96];
static WNDPROC g_editProc;

static int sched_height_dp(void)
{
    int rows = g_nSched ? g_nSched : 1;
    return 20 + 52 + rows * 52 + 8 + 16 + 282 + 20;
}

static void sched_layout(void)
{
    if (!g_sw) return;
    RECT r = { 0, 0, px(SW_W), px(sched_height_dp()) }, cur;
    GetClientRect(g_sw, &cur);
    if (cur.bottom != r.bottom || cur.right != r.right) {
        AdjustWindowRectExForDpi(&r, (DWORD)GetWindowLongPtrW(g_sw, GWL_STYLE), FALSE, 0, g_dpi);
        SetWindowPos(g_sw, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    InvalidateRect(g_sw, NULL, FALSE);
}

static int parse_time(const WCHAR *s)
{
    int h = -1, m = 0;
    WCHAR c;
    if (swscanf(s, L" %d %lc %d", &h, &c, &m) == 3 && (c == L':' || c == L'.' || c == L'-')) {}
    else if (swscanf(s, L" %d", &h) == 1) {
        if (h >= 100) { m = h % 100; h /= 100; }   /* 0930 */
        else m = 0;
    } else return -1;
    return h >= 0 && h < 24 && m >= 0 && m < 60 ? h * 60 + m : -1;
}

static void sched_add(void)
{
    WCHAR a[16], b[16], pass[PASS_MAX + 2];
    GetWindowTextW(g_edit[E_FROM], a, 16);
    GetWindowTextW(g_edit[E_TO], b, 16);
    int n = GetWindowTextW(g_edit[E_PASS], pass, ARRAYSIZE(pass));
    int from = parse_time(a), to = parse_time(b);
    if (g_nSched >= SCHED_MAX) swprintf(g_schedMsg, 96, L"Не больше %d правил", SCHED_MAX);
    else if (!g_newDays) wcscpy(g_schedMsg, L"Выберите хотя бы один день");
    else if (from < 0 || to < 0) wcscpy(g_schedMsg, L"Время в виде 09:00");
    else if (n <= 0) wcscpy(g_schedMsg, L"Введите пароль конференции");
    else if (n > PASS_MAX) swprintf(g_schedMsg, 96, L"Пароль длиннее %d символов", PASS_MAX);
    else {
        Sched *e = &g_sched[g_nSched++];
        e->days = g_newDays; e->from = (WORD)from; e->to = (WORD)to;
        wcscpy(e->pass, pass);
        sched_save();
        WCHAR t[32];
        sched_time_text(e, t, 32);
        logf_(L"добавлено правило расписания: %ls", t);   /* без пароля */
        SetWindowTextW(g_edit[E_PASS], L"");
        g_schedMsg[0] = 0;
    }
    SecureZeroMemory(pass, sizeof pass);
    sched_layout();
    ui_refresh();
}

static void sched_delete(int i)
{
    if (i < 0 || i >= g_nSched) return;
    SecureZeroMemory(g_sched[i].pass, sizeof g_sched[i].pass);
    memmove(&g_sched[i], &g_sched[i + 1], sizeof(Sched) * (size_t)(g_nSched - i - 1));
    g_nSched--;
    SecureZeroMemory(&g_sched[g_nSched], sizeof(Sched));
    sched_save();
    logf_(L"правило расписания удалено");
    sched_layout();
    ui_refresh();
}

static void sched_draw(GpGraphics *g, HDC dc)
{
    memset(g_shit, 0, sizeof g_shit);
    const int L = px(20), R = px(SW_W - 20);
    WCHAR buf[96], d[48];
    int y = px(20);
    if (dc) {
        text(dc, g_fBody, C_TEXT, L"Пароли по расписанию", (RECT){ L + px(4), y, R, y + px(24) }, DT_VCENTER);
        text(dc, g_fSmall, C_MUTED, L"Если Zoom спросит пароль, AntiZoom введёт его сам",
             (RECT){ L + px(4), y + px(24), R, y + px(44) }, DT_VCENTER | DT_END_ELLIPSIS);
    }
    y += px(52);

    /* список правил */
    int rows = g_nSched ? g_nSched : 1, now = sched_active();
    if (g) round_rect(g, C_TILE, (float)L, (float)y, (float)(R - L), (float)px(rows * 52 + 8), (float)px(UI_RADIUS));
    if (!g_nSched && dc)
        text(dc, g_fBody, C_MUTED, L"Пока нет правил", (RECT){ L + px(16), y + px(4), R, y + px(56) }, DT_VCENTER);
    for (int i = 0; i < g_nSched; i++) {
        int ry = y + px(4 + i * 52);
        int id = S_DEL0 + i;
        BOOL armed = g_sarmed == id;
        int bw = px(armed ? 92 : 84);
        RECT del = { R - px(12) - bw, ry + px(12), R - px(12), ry + px(40) };
        g_shit[id] = del;
        if (g) {
            if (i) round_rect(g, C_LINE, (float)L + px(16), (float)ry, (float)(R - L - px(32)), (float)px(1), px(1) / 2.f);
            round_rect(g, armed ? 0xFF3A1C1Bu : g_sdown == id ? C_LINE : g_shot == id ? C_HOVER : C_TILE,
                       (float)del.left, (float)del.top, (float)bw, (float)px(28), (float)px(14));
            if (i == now) round_rect(g, 0xFF30D158u, (float)L + px(16), (float)ry + px(14), (float)px(8), (float)px(8), (float)px(4));
        } else {
            sched_days_text(g_sched[i].days, d, 48);
            WCHAR t[32];
            sched_time_text(&g_sched[i], t, 32);
            swprintf(buf, 96, L"%ls · %ls", d, t);
            int tx = L + px(i == now ? 32 : 16);
            text(dc, g_fBody, C_TEXT, buf, (RECT){ tx, ry + px(6), del.left - px(8), ry + px(28) }, DT_VCENTER | DT_END_ELLIPSIS);
            size_t len = wcslen(g_sched[i].pass);
            WCHAR dots[24] = L"";
            for (size_t k = 0; k < len && k < 12; k++) wcscat(dots, L"•");
            swprintf(buf, 96, L"Пароль %ls%ls", dots, i == now ? L" · действует сейчас" : L"");
            text(dc, g_fSmall, C_MUTED, buf, (RECT){ tx, ry + px(28), del.left - px(8), ry + px(46) }, DT_VCENTER | DT_END_ELLIPSIS);
            text(dc, g_fSmall, armed ? C_RED : C_TEXT, armed ? L"Точно?" : L"Удалить", del, DT_CENTER | DT_VCENTER);
        }
    }
    y += px(rows * 52 + 8) + px(16);

    /* новое правило */
    if (g) round_rect(g, C_TILE, (float)L, (float)y, (float)(R - L), (float)px(282), (float)px(UI_RADIUS));
    if (dc) text(dc, g_fBody, C_TEXT, L"Новое правило", (RECT){ L + px(16), y + px(8), R, y + px(40) }, DT_VCENTER);
    int cy = y + px(44);
    if (g) round_rect(g, C_CANVAS, (float)L + px(16), (float)cy, (float)(R - L - px(32)), (float)px(36), (float)px(18));
    int x0 = L + px(16 + 3), sw = (R - L - px(38)) / 7;
    for (int k = 0; k < 7; k++) {
        RECT seg = { x0 + k * sw, cy + px(3), x0 + (k + 1) * sw, cy + px(33) };
        g_shit[S_CHIP0 + k] = seg;
        BOOL on = (g_newDays >> k) & 1;
        if (g) {
            if (on || g_shot == S_CHIP0 + k)
                round_rect(g, on ? C_ACCENT : C_TILE, (float)seg.left, (float)seg.top, (float)sw, (float)px(30), (float)px(15));
        } else {
            text(dc, g_fSmall, C_TEXT, DAY_SHORT[k], seg, DT_CENTER | DT_VCENTER);
        }
    }
    /* время: "С [09:00]  до [10:30]" и пароль */
    int ty = cy + px(52), half = (R - L - px(32)) / 2;
    g_well[E_FROM] = (RECT){ L + px(16 + 28), ty, L + px(16) + half - px(8), ty + px(36) };
    g_well[E_TO]   = (RECT){ L + px(16) + half + px(32), ty, R - px(16), ty + px(36) };
    g_well[E_PASS] = (RECT){ L + px(16 + 72), ty + px(52), R - px(16), ty + px(88) };
    if (dc) {
        text(dc, g_fSmall, C_MUTED, L"С", (RECT){ L + px(16), ty, g_well[E_FROM].left, ty + px(36) }, DT_VCENTER);
        text(dc, g_fSmall, C_MUTED, L"до", (RECT){ L + px(16) + half + px(4), ty, g_well[E_TO].left, ty + px(36) }, DT_VCENTER);
        text(dc, g_fSmall, C_MUTED, L"Пароль", (RECT){ L + px(16), ty + px(52), g_well[E_PASS].left, ty + px(88) }, DT_VCENTER);
    } else {
        for (int k = 0; k < E_COUNT; k++) {
            RECT w = g_well[k];
            ARGB c = GetFocus() == g_edit[k] ? 0xFF0A0A0Cu : C_CANVAS;
            round_rect(g, c, (float)w.left, (float)w.top, (float)(w.right - w.left), (float)(w.bottom - w.top), (float)px(12));
            if (GetFocus() == g_edit[k]) focus_ring(g, w, 12);
        }
    }
    /* подсказка или ошибка, кнопка */
    int hy = ty + px(96);
    if (dc) text(dc, g_fSmall, g_schedMsg[0] ? C_RED : C_MUTED,
                 g_schedMsg[0] ? g_schedMsg : L"Если до меньше, чем с, правило идёт через полночь",
                 (RECT){ L + px(16), hy, R - px(16), hy + px(20) }, DT_VCENTER | DT_END_ELLIPSIS);
    RECT add = { L + px(16), hy + px(28), R - px(16), hy + px(64) };
    g_shit[S_ADD] = add;
    if (g) {
        ARGB c = g_sdown == S_ADD ? mix(C_ACCENT, C_CANVAS, .25f) : g_shot == S_ADD ? mix(C_ACCENT, C_TEXT, .12f) : C_ACCENT;
        round_rect(g, c, (float)add.left, (float)add.top, (float)(add.right - add.left), (float)px(36), (float)px(18));
    } else {
        text(dc, g_fBody, C_TEXT, L"Добавить", add, DT_CENTER | DT_VCENTER);
    }
}

static void sched_place_edits(void)
{
    int fh = px(22);
    for (int k = 0; k < E_COUNT; k++) {
        RECT w = g_well[k];
        int pad = px(12), top = w.top + (w.bottom - w.top - fh) / 2;
        SetWindowPos(g_edit[k], NULL, w.left + pad, top, w.right - w.left - pad * 2, fh, SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

static void sched_paint(HWND h)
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
    sched_draw(g, NULL);
    GdipDeleteGraphics(g);
    SetBkMode(dc, TRANSPARENT);
    sched_draw(NULL, dc);
    BitBlt(wdc, 0, 0, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldb);
    DeleteObject(bmp);
    DeleteDC(dc);
    EndPaint(h, &ps);
    sched_place_edits();
}

static int sched_hit(int x, int y)
{
    POINT p = { x, y };
    for (int i = 0; i < S_COUNT; i++) if (PtInRect(&g_shit[i], p)) return i;
    return S_NONE;
}

static void sched_activate(int id)
{
    if (id >= S_DEL0 && id < S_DEL0 + SCHED_MAX) {
        if (g_sarmed == id) { g_sarmed = S_NONE; sched_delete(id - S_DEL0); return; }
        g_sarmed = id;
        SetTimer(g_sw, 1, 4000, NULL);
    } else {
        g_sarmed = S_NONE;
        if (id >= S_CHIP0 && id <= S_CHIP6) g_newDays ^= (BYTE)(1 << (id - S_CHIP0));
        else if (id == S_ADD) sched_add();
    }
    InvalidateRect(g_sw, NULL, FALSE);
}

/* Tab - следующее поле, Enter - добавить, Esc - закрыть окно. */
static LRESULT CALLBACK edit_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_KEYDOWN || msg == WM_CHAR) {
        if (wp == VK_TAB || wp == VK_RETURN || wp == VK_ESCAPE) {
            if (msg == WM_KEYDOWN) {
                if (wp == VK_ESCAPE) DestroyWindow(g_sw);
                else if (wp == VK_RETURN) sched_add();
                else {
                    int k = 0;
                    while (k < E_COUNT && g_edit[k] != h) k++;
                    k = (k + (GetKeyState(VK_SHIFT) < 0 ? E_COUNT - 1 : 1)) % E_COUNT;
                    SetFocus(g_edit[k]);
                    SendMessageW(g_edit[k], EM_SETSEL, 0, -1);
                }
            }
            return 0;
        }
    }
    if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS) InvalidateRect(g_sw, NULL, FALSE);
    return CallWindowProcW(g_editProc, h, msg, wp, lp);
}

static LRESULT CALLBACK sched_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_PAINT: sched_paint(h); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)wp;
        BOOL focus = GetFocus() == (HWND)lp;
        SetTextColor(dc, RGB(0xF5, 0xF5, 0xF7));
        SetBkColor(dc, focus ? RGB(0x0A, 0x0A, 0x0C) : RGB(0, 0, 0));
        static HBRUSH fb;
        if (!fb) fb = CreateSolidBrush(RGB(0x0A, 0x0A, 0x0C));
        return (LRESULT)(focus ? fb : g_editBrush);
    }
    case WM_TIMER:
        KillTimer(h, wp);
        g_sarmed = S_NONE;
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_MOUSEMOVE: {
        int id = sched_hit((short)LOWORD(lp), (short)HIWORD(lp));
        if (id != g_shot) { g_shot = id; InvalidateRect(h, NULL, FALSE); }
        TRACKMOUSEEVENT t = { sizeof t, TME_LEAVE, h, 0 };
        TrackMouseEvent(&t);
        return 0;
    }
    case WM_MOUSELEAVE: g_shot = S_NONE; InvalidateRect(h, NULL, FALSE); return 0;
    case WM_LBUTTONDOWN: {
        g_sdown = sched_hit((short)LOWORD(lp), (short)HIWORD(lp));
        POINT p = { (short)LOWORD(lp), (short)HIWORD(lp) };
        for (int k = 0; k < E_COUNT; k++)
            if (PtInRect(&g_well[k], p)) { SetFocus(g_edit[k]); SendMessageW(g_edit[k], EM_SETSEL, 0, -1); }
        SetCapture(h);
        InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    case WM_LBUTTONUP: {
        int was = g_sdown;
        g_sdown = S_NONE;
        ReleaseCapture();
        if (was != S_NONE && was == sched_hit((short)LOWORD(lp), (short)HIWORD(lp))) sched_activate(was);
        else InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && g_shot != S_NONE) { SetCursor(LoadCursorW(NULL, (LPCWSTR)IDC_HAND)); return TRUE; }
        break;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) { DestroyWindow(h); return 0; }
        break;
    case WM_DESTROY: {
        /* набранный, но не добавленный пароль не держим в окне */
        for (int k = 0; k < E_COUNT; k++) SetWindowTextW(g_edit[k], L"");
        g_sw = NULL;
        g_shot = g_sdown = g_sarmed = S_NONE;
        g_schedMsg[0] = 0;
        return 0;
    }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void sched_show(void)
{
    if (g_sw) { SetForegroundWindow(g_sw); return; }
    static BOOL registered;
    if (!registered) {
        WNDCLASSW wc = { .lpfnWndProc = sched_proc, .hInstance = GetModuleHandleW(NULL),
                         .lpszClassName = L"AntiZoomSchedule", .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW),
                         .hIcon = LoadIconW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1)) };
        RegisterClassW(&wc);
        g_editBrush = CreateSolidBrush(RGB(0, 0, 0));
        registered = TRUE;
    }
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    RECT pr;
    GetWindowRect(g_ui, &pr);
    g_sw = CreateWindowExW(0, L"AntiZoomSchedule", L"Пароли по расписанию", style, pr.left + px(40), pr.top + px(40),
                           100, 100, g_ui, NULL, GetModuleHandleW(NULL), NULL);
    if (!g_sw) return;
    BOOL dark = TRUE;
    DwmSetWindowAttribute(g_sw, 20, &dark, sizeof dark);
    static const DWORD es[E_COUNT] = { ES_CENTER, ES_CENTER, ES_PASSWORD | ES_AUTOHSCROLL };
    static const int lim[E_COUNT] = { 5, 5, PASS_MAX };
    for (int k = 0; k < E_COUNT; k++) {
        g_edit[k] = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | es[k],
                                    0, 0, 10, 10, g_sw, (HMENU)(INT_PTR)(100 + k), GetModuleHandleW(NULL), NULL);
        SendMessageW(g_edit[k], WM_SETFONT, (WPARAM)g_fBody, FALSE);
        SendMessageW(g_edit[k], EM_LIMITTEXT, lim[k], 0);
        g_editProc = (WNDPROC)SetWindowLongPtrW(g_edit[k], GWLP_WNDPROC, (LONG_PTR)edit_proc);
    }
    SendMessageW(g_edit[E_PASS], EM_SETPASSWORDCHAR, 0x2022, 0);
    SetWindowTextW(g_edit[E_FROM], L"09:00");
    SetWindowTextW(g_edit[E_TO], L"10:30");
    sched_layout();
    ShowWindow(g_sw, SW_SHOW);
    SetFocus(g_edit[E_PASS]);
}

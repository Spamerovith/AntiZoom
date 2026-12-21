/*
 * AntiZoom - фоновая утилита: не даёт Zoom перехватывать фокус
 * и полностью закрывает его после окончания конференции.
 *
 * Принцип:
 *  - WinEvent-хуки (out-of-context, без внедрения в Zoom) сообщают о новых окнах
 *    и смене активного окна.
 *  - Если окно Zoom появляется/активируется, пока пользователь работает в другой
 *    программе и сам Zoom не вызывал, окно уводится на задний план, фокус
 *    возвращается. Новые окна на время обработки делаются прозрачными.
 *  - Raw Input (пассивный) отличает ручное открытие Zoom от автоматического.
 *  - Когда окна конференции исчезли и не вернулись за время из настроек,
 *    процессы Zoom завершаются.
 */
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define _WIN32_WINNT 0x0A00
#define COBJMACROS
#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <dwmapi.h>
#include <shlobj.h>
#include <sddl.h>
#include <oleacc.h>
#include <wincrypt.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <gdiplus.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdio.h>
#include <wchar.h>

#define SETTLE_MS          300   /* сколько держать новое окно прозрачным */
#define GUARD_MAX_MS      5000   /* страховка: снять защиту с непоказанного окна */
#define INTENT_CLICK_MS   1500   /* окно доверия после клика по Zoom / панели задач */
#define INTENT_LAUNCH_MS 15000   /* окно доверия после запуска из Пуска/рабочего стола */

#define WM_TRAY    (WM_APP + 1)
#define WM_SHOW_UI (WM_APP + 3)
enum { TIMER_TICK = 1 };
enum { CMD_OPEN = 100, CMD_PAUSE, CMD_EXIT };

typedef struct {
    HWND  hwnd;
    BOOL  sticky;       /* заранее созданное скрытое окно конференции: ждёт показа без срока */
    ULONGLONG created, shown;
} Guard;

static HWND  g_main, g_userWnd;
static Guard g_guards[64];
static int   g_nGuards;
static HWND  g_meet[32];
static int   g_nMeet;
static DWORD  g_workerId;
static HANDLE g_worker;
static BOOL  g_inMeeting, g_paused, g_engaged, g_shellFg, g_timerOn;
static BOOL      g_switcherIntent, g_meetSeen;   /* seen: пользователь уже заходил в эту конференцию */
static ULONGLONG g_placeUntil;
static BOOL      g_startup;   /* идёт первичный осмотр окон при запуске */
static BOOL      g_realMeet;  /* было окно самой конференции, а не только предпросмотр */
/* Явные признаки конца: пользователь подтвердил выход (окно "Покинуть конференцию")
   или закрыл предпросмотр и процесс конференции завершился. Тогда Zoom закрывается сразу. */
static HWND      g_leaveWnd;
static ULONGLONG g_leaveAt, g_leaveGoneAt;
static DWORD     g_previewPids[4];
static HWND      g_raiseWnd;      /* предпросмотр: поднять поверх ещё раз, когда Zoom его дорисует */
static ULONGLONG g_raiseAt;
static int       g_nPreviewPids;
static ULONGLONG g_watchUntil;
static int       g_stuck;
static ULONGLONG g_endSince, g_intentZoom, g_intentLaunch;
static WCHAR g_zoomDir[MAX_PATH];
static UINT  g_taskbarMsg;
static NOTIFYICONDATAW g_nid;

#include "store.c"

static void logf_(const WCHAR *fmt, ...)
{
    WCHAR line[640];
    SYSTEMTIME t;
    GetLocalTime(&t);
    int n = swprintf(line, 64, L"%02d.%02d %02d:%02d:%02d.%03d  ",
                     t.wDay, t.wMonth, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list a;
    va_start(a, fmt);
    int m = _vsnwprintf(line + n, 630 - n, fmt, a);
    va_end(a);
    n = m < 0 ? 630 : n + m;
    line[n] = 0;
    /* путь к профилю содержит имя учётной записи - в журнал (его могут переслать) не пишем */
    static WCHAR prof[MAX_PATH];
    static size_t plen;
    if (!plen) {
        DWORD k = GetEnvironmentVariableW(L"USERPROFILE", prof, MAX_PATH);
        plen = k && k < MAX_PATH ? k : (size_t)-1;
    }
    if (plen != (size_t)-1 && plen > 3) {
        static const WCHAR rep[] = L"%USERPROFILE%";
        WCHAR out[640];
        size_t o = 0;
        for (const WCHAR *p = line; *p && o < 600; ) {
            if (!_wcsnicmp(p, prof, plen)) { wcscpy(out + o, rep); o += ARRAYSIZE(rep) - 1; p += plen; }
            else out[o++] = *p++;
        }
        out[o] = 0;
        wcscpy(line, out);
        n = (int)o;
    }
    line[n++] = L'\r'; line[n++] = L'\n';

    char utf8[2000];
    int len = WideCharToMultiByte(CP_UTF8, 0, line, n, utf8, sizeof utf8, NULL, NULL);
    HANDLE f = CreateFileW(g_logPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER sz;
    if (GetFileSizeEx(f, &sz) && sz.QuadPart > 512 * 1024) {
        CloseHandle(f);
        WCHAR old[MAX_PATH + 8];
        swprintf(old, MAX_PATH + 8, L"%ls.old", g_logPath);
        MoveFileExW(g_logPath, old, MOVEFILE_REPLACE_EXISTING);
        f = CreateFileW(g_logPath, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, 0, NULL);
        if (f == INVALID_HANDLE_VALUE) return;
    }
    DWORD wr;
    WriteFile(f, utf8, len, &wr, NULL);
    CloseHandle(f);
}

#include "update.c"
static HWND g_ui;
#include "joinprefs.c"
#include "ui.c"

static BOOL pid_path(DWORD pid, WCHAR *out)
{
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return FALSE;
    DWORD n = MAX_PATH;
    BOOL ok = QueryFullProcessImageNameW(p, 0, out, &n);
    CloseHandle(p);
    return ok;
}

/* Тестовая сборка (-DAZ_TEST) видит только поддельный Zoom из папки ...\FakeZoom\bin
   и не трогает настоящий, даже если тот запущен. */
#ifdef AZ_TEST
#define AZ_ZOOM_DIR L"\\fakezoom\\bin"
#define AZ_NAME     L"AntiZoomTest"
#else
#define AZ_ZOOM_DIR L"\\zoom\\bin"
#define AZ_NAME     L"AntiZoom"
#endif

static BOOL path_is_zoom(const WCHAR *path)
{
    WCHAR low[MAX_PATH];
    wcscpy(low, path);
    CharLowerW(low);
    return wcsstr(low, AZ_ZOOM_DIR) != NULL;
}

static BOOL is_zoom_window(HWND h)
{
    DWORD pid = 0;
    WCHAR path[MAX_PATH];
    if (!GetWindowThreadProcessId(h, &pid) || !pid_path(pid, path) || !path_is_zoom(path))
        return FALSE;
    WCHAR *s = wcsrchr(path, L'\\');
    if (s && !_wcsicmp(s + 1, L"Zoom.exe")) {
        *s = 0;
        wcscpy(g_zoomDir, path);
    }
    return TRUE;
}

#include "volume.c"

static BOOL class_in(const WCHAR *cls, const WCHAR *const *list)
{
    for (; *list; list++)
        if (!_wcsicmp(cls, *list)) return TRUE;
    return FALSE;
}

/* Основные окна конференции: их появление означает, что конференция идёт. */
static const WCHAR *const MEETING_CLASSES[] = {
    L"ConfMultiTabContentWndClass", L"ZPContentViewWndClass",
    L"zWaitingRoomWndClass", L"ZPMeetingOnHoldWndClass",
    /* окно предпросмотра "камера и микрофон" перед входом: подчиняется тем же правилам */
    L"VideoPreviewWndClass", NULL };
#define PREVIEW_CLASS L"VideoPreviewWndClass"
/* Предпросмотр и его панели не прячем назад: пользователь сам открыл ссылку на конференцию
   и ждёт это окно - его только переносим на выбранный монитор и показываем поверх. */
static const WCHAR *const PREVIEW_CLASSES[] = {
    PREVIEW_CLASS, L"VideoPreviewFitPanelClass", L"VideoPreviewAudioWnd", NULL };
#define PREVIEW_GRACE_MS 10000   /* после "Войти" в предпросмотре окно конференции появляется не сразу */
/* Вспомогательные: пока видно хоть одно, конференция не считается оконченной. */
static const WCHAR *const MEETING_AUX_CLASSES[] = {
    L"ZPFloatVideoWndClass", L"ConfMultiTabFloatWndClass", L"ZPToolBarParentWnd", L"ZPToolBarParentWndClass", L"VideoFrameWndClass",
    L"ZPFloatToolbarClass", L"VideoFrameWnd", L"zWaitingMeetingIDWndClass",
    L"zBOLeaveWndClass", L"zLeaveWndClass", L"ZPSFloatbarWndClass",
    /* подключение после зала ожидания: Zoom перезапускает процесс конференции */
    L"zCommonConnectingWndClass", L"zConnectingWndClass", L"ZPConnectingWnd",
    /* демонстрация экрана: окно конференции скрыто, видны только эти */
    L"CZBCShareToolbarWindow", L"CZBCShareAudiobarWindow", L"ZBCShareSelectWindowClass",
    L"ZShareFactorToolBarClass", L"ZPShareEntranceClass", L"AnnotationToolBar", NULL };
/* Служебные окна без содержимого: по ним нельзя судить, идёт ли конференция. */
static const WCHAR *const NOISE_CLASSES[] = {
    L"tooltips_class32", L"SysShadow", L"#32768", L"zoom_acc_notify_wnd",
    L"zoom_pt_notification_app_bar_wnd", L"GrabFocusWindow", NULL };
static const WCHAR *const HOME_CLASSES[] = {
    L"ZPPTMainFrmWndClassEx", L"ZPPTEnhanceLoginMainWindowClassEx", NULL };
static const WCHAR *const TASKBAR_CLASSES[] = {
    L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd", L"NotifyIconOverflowWindow",
    L"TopLevelWindowForOverflowXamlIsland", L"TaskListThumbnailWnd", L"Progman", L"WorkerW", NULL };
static const WCHAR *const SWITCHER_CLASSES[] = {
    L"MultitaskingViewFrame", L"XamlExplorerHostIslandWindow", L"TaskSwitcherWnd",
    L"ForegroundStaging", NULL };

/* Окно "Connecting..." после зала ожидания: Zoom ставит его посреди основного монитора.
   Переносим на монитор для конференции, пока оно ещё прозрачное. */
static const WCHAR *const CONNECTING_CLASSES[] = {
    L"zCommonConnectingWndClass", L"zConnectingWndClass", L"ZPConnectingWnd", NULL };
#define CONN_PLACE_MS 5000   /* сколько следить, чтобы Zoom не вернул окно на основной монитор */
static HWND      g_connWnd;
static ULONGLONG g_connUntil;

static BOOL is_preview(const WCHAR *cls) { return class_in(cls, PREVIEW_CLASSES); }

static BOOL hwnd_is_preview(HWND h)
{
    WCHAR cls[128];
    return GetClassNameW(h, cls, 128) && is_preview(cls);
}

static BOOL is_shell_window(HWND h, const WCHAR *cls)
{
    if (class_in(cls, TASKBAR_CLASSES) || class_in(cls, SWITCHER_CLASSES)) return TRUE;
    DWORD pid = 0;
    WCHAR path[MAX_PATH];
    GetWindowThreadProcessId(h, &pid);
    if (!pid_path(pid, path)) return FALSE;
    WCHAR *s = wcsrchr(path, L'\\');
    s = s ? s + 1 : path;
    return !_wcsicmp(s, L"StartMenuExperienceHost.exe") || !_wcsicmp(s, L"SearchHost.exe") ||
           !_wcsicmp(s, L"ShellExperienceHost.exe") || !_wcsicmp(s, L"ShellHost.exe");
}

static void ensure_timer(void);

static void ensure_timer(void)
{
    int active = 0;
    for (int i = 0; i < g_nGuards; i++)
        if (!g_guards[i].sticky || g_guards[i].shown) active++;
    if (GetTickCount64() < g_watchUntil) active++;
    BOOL conn = GetTickCount64() < g_connUntil;
    BOOL need = active > 0 || g_inMeeting || conn;
    if (!need) {
        if (g_timerOn) { KillTimer(g_main, TIMER_TICK); g_timerOn = FALSE; }
        return;
    }
    SetTimer(g_main, TIMER_TICK, active ? 15 : g_endSince ? 50 :
             conn || (g_inMeeting && (!g_meetSeen || GetTickCount64() < g_placeUntil)) ? 250 : 1000, NULL);
    g_timerOn = TRUE;
}

static BOOL should_suppress(BOOL meetingWindow)
{
    if (g_paused || g_engaged) return FALSE;
    ULONGLONG now = GetTickCount64();
    if (now < g_intentZoom) return FALSE;
    if (!meetingWindow && now < g_intentLaunch) return FALSE;
    return TRUE;
}

static void ensure_timer(void);

static void give_focus_back(void)
{
    HWND t = g_userWnd;
    if (!t || !IsWindow(t) || !IsWindowVisible(t) || IsIconic(t)) t = FindWindowW(L"Progman", NULL);
    if (!t) return;
    HWND fg = GetForegroundWindow();
    if (fg == t) return;
    g_watchUntil = GetTickCount64() + 2000;
    DWORD me = GetCurrentThreadId(), ft = 0;
    /* если быстрый способ не сработал несколько раз подряд - присоединяемся к потоку Zoom */
    if (g_stuck >= 3 && fg && !IsHungAppWindow(fg)) ft = GetWindowThreadProcessId(fg, NULL);
    BOOL att = ft && ft != me && AttachThreadInput(me, ft, TRUE);
    /* Без AttachThreadInput: иначе пришлось бы ждать, пока занятый поток Zoom ответит.
       Пустое событие мыши делает нас последним источником ввода -> переключение разрешено. */
    INPUT in = { .type = INPUT_MOUSE };
    SendInput(1, &in, sizeof in);
    SetForegroundWindow(t);
    if (att) AttachThreadInput(me, ft, FALSE);
    ensure_timer();
}

static void push_back(HWND h);

/* Перенести окно конференции на выбранный монитор, если оно не там. */
static void place_on_monitor(HWND h)
{
    HMONITOR want = monitor_at(g_cfg.monitor);
    if (!want || !IsWindowVisible(h) || IsIconic(h) ||
        MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST) == want) return;
    MONITORINFO mi = { .cbSize = sizeof mi };
    if (!GetMonitorInfoW(want, &mi)) return;
    BOOL zoomed = IsZoomed(h);
    if (zoomed) ShowWindowAsync(h, SW_SHOWNOACTIVATE);
    int ww = mi.rcWork.right - mi.rcWork.left, wh = mi.rcWork.bottom - mi.rcWork.top;
    int w = ww * 3 / 4, hh = wh * 3 / 4;
    WCHAR cls[128] = L"";
    GetClassNameW(h, cls, 128);
    if (!_wcsicmp(cls, PREVIEW_CLASS) || !(GetWindowLongPtrW(h, GWL_STYLE) & WS_THICKFRAME)) {
        /* окно постоянного размера (предпросмотр): только переносим */
        RECT r;
        GetWindowRect(h, &r);
        w = min(r.right - r.left, ww);
        hh = min(r.bottom - r.top, wh);
    }
    SetWindowPos(h, NULL, mi.rcWork.left + (ww - w) / 2, mi.rcWork.top + (wh - hh) / 2, w, hh,
                 SWP_NOACTIVATE | SWP_NOZORDER | SWP_ASYNCWINDOWPOS);
    /* пользователь сам вошёл в конференцию и ждёт её развёрнутой */
    if (zoomed && g_engaged) ShowWindowAsync(h, SW_MAXIMIZE);
}

/*
 * Zoom показывает окно конференции, а разворачивается и встаёт поверх всех позже,
 * когда подключился (или когда впустили из зала ожидания), часто без смены фокуса.
 * Поэтому следим за окном, пока пользователь сам в конференцию не зашёл.
 */
static void watch_meeting_windows(ULONGLONG now)
{
    if (!g_inMeeting) return;
    for (int i = 0; i < g_nMeet; i++) {
        HWND h = g_meet[i];
        if (!IsWindowVisible(h) || IsIconic(h)) continue;
        if (!g_meetSeen || now < g_placeUntil) place_on_monitor(h);
        if (g_meetSeen || !should_suppress(TRUE) || hwnd_is_preview(h)) continue;
        BOOL bad = IsZoomed(h) || (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOPMOST);
        if (!bad) {
            RECT r;
            MONITORINFO mi = { .cbSize = sizeof mi };
            GetWindowRect(h, &r);
            bad = GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi) &&
                  r.left <= mi.rcMonitor.left && r.top <= mi.rcMonitor.top &&
                  r.right >= mi.rcMonitor.right && r.bottom >= mi.rcMonitor.bottom;
        }
        if (bad) {
            logf_(L"окно конференции развернулось или встало поверх -> убираю назад");
            count_block();
            push_back(h);
        }
    }
}

/* Убрать окно назад, не активируя; развёрнутое - свернуть до обычного размера. */
static void push_back(HWND h)
{
    const UINT f = SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_ASYNCWINDOWPOS | SWP_NOOWNERZORDER;
    if (IsZoomed(h)) {
        ShowWindowAsync(h, SW_SHOWNOACTIVATE);
    } else if (!IsIconic(h) && !GetWindow(h, GW_OWNER)) {
        RECT r;
        MONITORINFO mi = { .cbSize = sizeof mi };
        GetWindowRect(h, &r);
        if (GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi) &&
            r.left <= mi.rcMonitor.left && r.top <= mi.rcMonitor.top &&
            r.right >= mi.rcMonitor.right && r.bottom >= mi.rcMonitor.bottom) {
            int w = mi.rcWork.right - mi.rcWork.left, hh = mi.rcWork.bottom - mi.rcWork.top;
            SetWindowPos(h, NULL, mi.rcWork.left + w / 8, mi.rcWork.top + hh / 8, w * 3 / 4, hh * 3 / 4,
                         SWP_NOACTIVATE | SWP_NOZORDER | SWP_ASYNCWINDOWPOS);
        }
    }
    if (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOPMOST)
        SetWindowPos(h, HWND_NOTOPMOST, 0, 0, 0, 0, f);
    SetWindowPos(h, HWND_BOTTOM, 0, 0, 0, 0, f);
}

/*
 * Смена стилей чужого окна блокируется, пока поток-владелец не ответит, а поток Zoom
 * при запуске бывает занят сотни миллисекунд. Поэтому стили меняет отдельный поток,
 * а основной всегда свободен, чтобы мгновенно вернуть фокус.
 */
enum { W_APPLY = WM_APP + 20, W_RELEASE, W_TASKBAR };

/*
 * Окно, показанное с WS_EX_NOACTIVATE, Windows не добавляет на панель задач, а после
 * снятия стиля сама не добавляет: окно конференции оставалось без кнопки на панели задач
 * и в "Приложениях" диспетчера задач. Возвращаем кнопку явно. Только окнам, которым она
 * положена (видимое, без владельца или с WS_EX_APPWINDOW, не служебное); повторный
 * AddTab для окна с кнопкой ничего не меняет.
 */
static void taskbar_tab(ITaskbarList **tl, HWND h)
{
    if (!IsWindow(h) || !IsWindowVisible(h)) return;
    LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    if (!(ex & WS_EX_APPWINDOW) && (GetWindow(h, GW_OWNER) || (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE))))
        return;
    if (!*tl) {
        if (FAILED(CoCreateInstance(&CLSID_TaskbarList, NULL, CLSCTX_INPROC_SERVER, &IID_ITaskbarList,
                                    (void **)tl))) { *tl = NULL; return; }
        if (FAILED(ITaskbarList_HrInit(*tl))) { ITaskbarList_Release(*tl); *tl = NULL; return; }
    }
    ITaskbarList_AddTab(*tl, h);
}

static DWORD WINAPI style_worker(LPVOID ready)
{
    struct { HWND h; LONG_PTR added; } map[128];
    int n = 0;
    ITaskbarList *tl = NULL;
    MSG m;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    PeekMessageW(&m, NULL, 0, 0, PM_NOREMOVE);
    SetEvent((HANDLE)ready);
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        HWND h = (HWND)m.wParam;
        if (m.message == W_TASKBAR) { taskbar_tab(&tl, h); continue; }
        int i = 0;
        while (i < n && map[i].h != h) i++;
        if (m.message == W_APPLY) {
            if (i < n || n == 128 || !IsWindow(h)) continue;
            LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE), add = 0;
            if (!(ex & WS_EX_NOACTIVATE)) add |= WS_EX_NOACTIVATE;
            /* чужие layered-окна не трогаем: у них своя альфа */
            if (!(ex & WS_EX_LAYERED)) add |= WS_EX_LAYERED;
            if (!add) continue;
            SetWindowLongPtrW(h, GWL_EXSTYLE, ex | add);
            if (add & WS_EX_LAYERED) SetLayeredWindowAttributes(h, 0, 0, LWA_ALPHA);
            map[n].h = h;
            map[n++].added = add;
        } else if (m.message == W_RELEASE) {
            if (i == n) continue;
            LONG_PTR add = map[i].added;
            map[i] = map[--n];
            if (!IsWindow(h)) continue;
            if (add & WS_EX_LAYERED) SetLayeredWindowAttributes(h, 0, 255, LWA_ALPHA);
            SetWindowLongPtrW(h, GWL_EXSTYLE, GetWindowLongPtrW(h, GWL_EXSTYLE) & ~add);
            if (add & WS_EX_LAYERED)
                RedrawWindow(h, NULL, NULL, RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN);
            if (add & WS_EX_NOACTIVATE) taskbar_tab(&tl, h);
        }
    }
    if (tl) ITaskbarList_Release(tl);
    CoUninitialize();
    return 0;
}

static int find_guard(HWND h)
{
    for (int i = 0; i < g_nGuards; i++)
        if (g_guards[i].hwnd == h) return i;
    return -1;
}

static void guard_add(HWND h, BOOL sticky)
{
    if (find_guard(h) >= 0 || g_nGuards == ARRAYSIZE(g_guards)) return;
    g_guards[g_nGuards++] = (Guard){ h, sticky, GetTickCount64(), 0 };
    PostThreadMessageW(g_workerId, W_APPLY, (WPARAM)h, 0);
    ensure_timer();
}

static void guard_release(int i)
{
    HWND h = g_guards[i].hwnd;
    g_guards[i] = g_guards[--g_nGuards];
    PostThreadMessageW(g_workerId, W_RELEASE, (WPARAM)h, 0);
}

static void guard_release_all(void)
{
    while (g_nGuards) guard_release(0);
    ensure_timer();
}

/* Zoom заранее создаёт окно конференции скрытым - делаем его прозрачным ещё до показа. */
static BOOL CALLBACK arm_hidden(HWND h, LPARAM lp)
{
    (void)lp;
    WCHAR cls[128];
    if (!IsWindowVisible(h) && GetClassNameW(h, cls, 128) && class_in(cls, MEETING_CLASSES) && !is_preview(cls) &&
        is_zoom_window(h))
        guard_add(h, TRUE);
    return TRUE;
}

static void meeting_over(void);

static void kill_zoom(void)
{
    if (!g_zoomDir[0]) return;
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (s == INVALID_HANDLE_VALUE) return;
    DWORD pids[128];
    int n = 0;
    size_t dl = wcslen(g_zoomDir);
    PROCESSENTRY32W e = { .dwSize = sizeof e };
    for (BOOL ok = Process32FirstW(s, &e); ok; ok = Process32NextW(s, &e)) {
        WCHAR path[MAX_PATH];
        if (!pid_path(e.th32ProcessID, path)) continue;
        if (_wcsnicmp(path, g_zoomDir, dl) || path[dl] != L'\\') continue;
        if (!_wcsicmp(e.szExeFile, L"zTscoder.exe")) {   /* идёт сохранение локальной записи */
            CloseHandle(s);
            return;
        }
        if (!_wcsicmp(e.szExeFile, L"Installer.exe") || !_wcsicmp(e.szExeFile, L"zUpdater.exe") ||
            !_wcsicmp(e.szExeFile, L"CptService.exe")) continue;
        if (n < 128) pids[n++] = e.th32ProcessID;
    }
    CloseHandle(s);
    for (int i = 0; i < n; i++) {
        HANDLE p = OpenProcess(PROCESS_TERMINATE, FALSE, pids[i]);
        if (p) { TerminateProcess(p, 0); CloseHandle(p); }
    }
    logf_(L"конференция окончена -> Zoom закрыт (процессов: %d)", n);
    if (n) { store_save_int(L"Closed", ++g_cfg.closed); hist_add(TRUE); ui_refresh(); }
    meeting_over();
    g_engaged = FALSE;
    give_focus_back();
    ensure_timer();
}

static void note_meeting_window(HWND h);

/*
 * Идёт ли конференция, хотя основные окна скрыты. Новый Zoom ведёт конференцию
 * в отдельном процессе (Zoom.exe --action=...), демонстрацию экрана - в CptHost.exe,
 * а главное окно живёт в первом процессе. Поэтому кроме известных классов считаем
 * живой конференцией любое заметное окно Zoom из процесса без главного окна:
 * окно подключения после зала ожидания, панель демонстрации экрана и всё,
 * что появится в новых версиях Zoom.
 */
typedef struct {
    DWORD home[16];
    int   nHome;
    BOOL  alive;
    WCHAR why[128];
} MeetScan;

static BOOL CALLBACK find_home_pids(HWND h, LPARAM lp)
{
    MeetScan *s = (MeetScan *)lp;
    WCHAR cls[128];
    DWORD pid = 0;
    if (s->nHome < (int)ARRAYSIZE(s->home) && GetClassNameW(h, cls, 128) && class_in(cls, HOME_CLASSES) &&
        GetWindowThreadProcessId(h, &pid) && is_zoom_window(h))
        s->home[s->nHome++] = pid;
    return TRUE;
}

static BOOL CALLBACK find_aux(HWND h, LPARAM lp)
{
    MeetScan *s = (MeetScan *)lp;
    WCHAR cls[128];
    if (!IsWindowVisible(h) || !GetClassNameW(h, cls, 128)) return TRUE;
    BOOL meeting = class_in(cls, MEETING_CLASSES);
    if (meeting || class_in(cls, MEETING_AUX_CLASSES)) {
        if (!is_zoom_window(h)) return TRUE;
        /* окно конференции показалось без события (или в новом процессе) - запоминаем */
        if (meeting) note_meeting_window(h);
        s->alive = TRUE;
        wcscpy(s->why, cls);
        return FALSE;
    }
    if (class_in(cls, HOME_CLASSES) || class_in(cls, NOISE_CLASSES) || IsIconic(h)) return TRUE;
    RECT r;
    if (!GetWindowRect(h, &r) || r.right - r.left < 40 || r.bottom - r.top < 40) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    for (int i = 0; i < s->nHome; i++)
        if (s->home[i] == pid) return TRUE;
    if (!is_zoom_window(h)) return TRUE;
    s->alive = TRUE;
    wcscpy(s->why, cls);
    return FALSE;
}

#include "schedule.c"
#include "schedui.c"

/* Главные окна, которые мы спрятали в конце конференции: вернуть, если она продолжилась.
   Возвращаем только те, что были открыты ещё до конференции: окно, которое Zoom сам
   показал в её конце, не возвращаем - иначе при быстром перезаходе оно вылезает. */
static HWND g_hidHome[8], g_homeOpen[8];
static int  g_nHidHome, g_nHomeOpen;

static BOOL CALLBACK note_home_open(HWND h, LPARAM lp)
{
    (void)lp;
    WCHAR cls[128];
    if (g_nHomeOpen < (int)ARRAYSIZE(g_homeOpen) && IsWindowVisible(h) && !IsIconic(h) &&
        GetClassNameW(h, cls, 128) && class_in(cls, HOME_CLASSES) && is_zoom_window(h))
        g_homeOpen[g_nHomeOpen++] = h;
    return TRUE;
}

static void hide_home_window(HWND h)
{
    for (int i = 0; i < g_nHidHome; i++)
        if (g_hidHome[i] == h) { ShowWindowAsync(h, SW_HIDE); return; }
    if (g_nHidHome < (int)ARRAYSIZE(g_hidHome)) g_hidHome[g_nHidHome++] = h;
    ShowWindowAsync(h, SW_HIDE);
}

static BOOL CALLBACK hide_home(HWND h, LPARAM lp)
{
    (void)lp;
    WCHAR cls[128];
    if (IsWindowVisible(h) && GetClassNameW(h, cls, 128) && class_in(cls, HOME_CLASSES) && is_zoom_window(h))
        hide_home_window(h);
    return TRUE;
}

static void restore_home(void)
{
    for (int i = 0; i < g_nHidHome; i++) {
        HWND h = g_hidHome[i];
        BOOL wasOpen = FALSE;
        for (int k = 0; k < g_nHomeOpen; k++) wasOpen |= g_homeOpen[k] == h;
        if (!wasOpen || !IsWindow(h) || IsWindowVisible(h)) continue;
        ShowWindowAsync(h, SW_SHOWNA);
        push_back(h);
    }
    g_nHidHome = 0;
}

static void meeting_over(void)
{
    g_inMeeting = FALSE;
    g_endSince = 0;
    g_nMeet = 0;
    g_nHidHome = 0;
    g_nHomeOpen = 0;
    g_realMeet = FALSE;
    g_leaveWnd = NULL;
    g_leaveAt = g_leaveGoneAt = 0;
    g_nPreviewPids = 0;
}

static BOOL pid_alive(DWORD pid)
{
    HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!p) return FALSE;
    BOOL alive = WaitForSingleObject(p, 0) == WAIT_TIMEOUT;
    CloseHandle(p);
    return alive;
}

/* Конец конференции точно наступил: можно закрывать Zoom без задержки. */
static BOOL end_is_certain(ULONGLONG now)
{
    /* пользователь нажал "Покинуть" (окно подтверждения закрылось только что) */
    if (g_leaveAt && (!g_leaveGoneAt || now - g_leaveGoneAt < 3000)) return TRUE;
    /* был только предпросмотр, и его процесс завершился: вход отменён */
    if (!g_realMeet && g_nPreviewPids) {
        for (int i = 0; i < g_nPreviewPids; i++)
            if (pid_alive(g_previewPids[i])) return FALSE;
        return TRUE;
    }
    return FALSE;
}

static void check_meeting(void)
{
    if (!g_inMeeting) return;
    MeetScan s = { .alive = FALSE };
    for (int i = 0; i < g_nMeet; ) {
        if (!IsWindow(g_meet[i])) { g_meet[i] = g_meet[--g_nMeet]; continue; }
        if (IsWindowVisible(g_meet[i])) s.alive = TRUE;
        i++;
    }
    if (!s.alive) {
        EnumWindows(find_home_pids, (LPARAM)&s);
        EnumWindows(find_aux, (LPARAM)&s);
    }
    static WCHAR lastWhy[128];
    ULONGLONG now = GetTickCount64();
    if (g_leaveAt) {
        /* окно "Покинуть" закрыли, а конференция осталась - выход отменили */
        BOOL shown = g_leaveWnd && IsWindow(g_leaveWnd) && IsWindowVisible(g_leaveWnd);
        if (shown) g_leaveGoneAt = 0;
        else if (!g_leaveGoneAt) g_leaveGoneAt = now;
        else if (s.alive && now - g_leaveGoneAt > 3000) g_leaveAt = 0;
    }
    if (s.alive) {
        if (g_endSince) logf_(L"окна конференции вернулись [%ls], закрытие отменено", s.why);
        else if (s.why[0] && wcscmp(s.why, lastWhy))
            logf_(L"окно конференции скрыто, конференция идёт [%ls]", s.why);
        wcscpy(lastWhy, s.why);
        if (g_endSince) restore_home();
        g_endSince = 0;
        return;
    }
    lastWhy[0] = 0;
    if (!g_endSince) {
        g_endSince = now;
        logf_(L"окна конференции исчезли");
        if (!g_paused && g_cfg.closeAfter) EnumWindows(hide_home, 0);
        ensure_timer();
    }
    if (g_paused) return;
    if (end_is_certain(now)) {
        logf_(g_leaveAt ? L"вы вышли из конференции" : L"вход в конференцию отменён");
        if (g_cfg.closeAfter) kill_zoom();
        else meeting_over();
    } else if (now - g_endSince >= max((ULONGLONG)g_cfg.delaySec * 1000, g_realMeet ? 0 : PREVIEW_GRACE_MS)) {
        if (g_cfg.closeAfter) kill_zoom();
        else meeting_over();
    }
}

static void note_meeting_window(HWND h)
{
    for (int i = 0; i < g_nMeet; i++)
        if (g_meet[i] == h) return;
    if (g_nMeet < (int)ARRAYSIZE(g_meet)) g_meet[g_nMeet++] = h;
    WCHAR cls[128] = L"";
    GetClassNameW(h, cls, 128);
    if (!g_inMeeting) {
        g_nHomeOpen = 0;
        EnumWindows(note_home_open, 0);
    }
    BOOL wasReal = g_realMeet;
    if (_wcsicmp(cls, PREVIEW_CLASS)) g_realMeet = TRUE;
    else {
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        BOOL known = FALSE;
        for (int i = 0; i < g_nPreviewPids; i++) known |= g_previewPids[i] == pid;
        if (pid && !known && g_nPreviewPids < (int)ARRAYSIZE(g_previewPids)) g_previewPids[g_nPreviewPids++] = pid;
    }
    if (g_startup) {
        /* конференция шла до запуска AntiZoom (перезапуск, обновление): пользователь
           в ней уже был - не трогаем ни размер окна, ни монитор */
        g_meetSeen = TRUE;
        g_placeUntil = 0;
        /* прежняя версия могла оставить окно конференции без кнопки на панели задач */
        PostThreadMessageW(g_workerId, W_TASKBAR, (WPARAM)h, 0);
        if (!g_inMeeting) logf_(L"идёт конференция, начатая до запуска");
    } else {
        g_meetSeen = g_engaged;
        g_placeUntil = GetTickCount64() + 5000;
        place_on_monitor(h);
        if (is_preview(cls) && !g_paused) {
            SetWindowPos(h, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
            g_raiseWnd = h;
            g_raiseAt = GetTickCount64() + 300;
        }
        if (!g_inMeeting || (g_realMeet && !wasReal))
            logf_(g_realMeet ? L"конференция началась" : L"предпросмотр перед входом в конференцию");
    }
    g_inMeeting = TRUE;
    if (g_endSince) restore_home();
    g_endSince = 0;
    ensure_timer();
}

static void CALLBACK on_event(HWINEVENTHOOK hook, DWORD ev, HWND h, LONG obj, LONG child,
                              DWORD tid, DWORD time)
{
    (void)hook; (void)tid; (void)time;
    if (!h || obj != OBJID_WINDOW || child != CHILDID_SELF) return;

    if (ev == EVENT_OBJECT_DESTROY || ev == EVENT_OBJECT_HIDE) {
        BOOL ours = h == g_leaveWnd;
        for (int i = 0; i < g_nMeet && !ours; i++) ours = g_meet[i] == h;
        /* во время конференции любое скрытое окно может быть последним окном Zoom -
           проверяем сразу, а не на следующем тике (не чаще раза в 30 мс) */
        static ULONGLONG last;
        ULONGLONG now = GetTickCount64();
        if (ours || (g_inMeeting && now - last >= 30)) { last = now; check_meeting(); }
        return;
    }

    if (GetAncestor(h, GA_ROOT) != h || (GetWindowLongPtrW(h, GWL_STYLE) & WS_CHILD)) return;
    WCHAR cls[128] = L"";
    GetClassNameW(h, cls, 128);

    if (ev == EVENT_SYSTEM_FOREGROUND) {
        if (is_zoom_window(h)) {
            BOOL meeting = class_in(cls, MEETING_CLASSES);
            if (is_preview(cls)) {
                /* пользователь смотрит на предпросмотр - дальше Zoom ему не мешает */
                if (!g_paused) g_engaged = TRUE;
            } else if (should_suppress(meeting)) {
                logf_(L"Zoom пытался забрать фокус [%ls] -> возвращаю", cls);
                count_block();
                guard_add(h, FALSE);
                int i = find_guard(h);
                if (i >= 0 && !g_guards[i].shown) g_guards[i].shown = GetTickCount64();
                give_focus_back();
                push_back(h);
            } else if (!g_paused) {
                g_engaged = TRUE;
                guard_release_all();
            }
            /* окно конференции бывает показано без события EVENT_OBJECT_SHOW */
            if (meeting && IsWindowVisible(h)) note_meeting_window(h);
            if (meeting && g_engaged) g_meetSeen = TRUE;
        } else if (is_shell_window(h, cls)) {
            g_shellFg = TRUE;
            if (class_in(cls, SWITCHER_CLASSES)) {
                g_intentZoom = GetTickCount64() + 10000;
                g_switcherIntent = TRUE;
            }
        } else {
            g_shellFg = FALSE;
            g_engaged = FALSE;
            g_intentLaunch = 0;
            /* переключились не в Zoom - разрешение больше не действует */
            if (g_switcherIntent || h != g_userWnd) g_intentZoom = 0;
            g_switcherIntent = FALSE;
            if (IsWindowVisible(h)) g_userWnd = h;
            if (!g_paused) EnumWindows(arm_hidden, 0);
        }
        return;
    }

    if (ev != EVENT_OBJECT_CREATE && ev != EVENT_OBJECT_SHOW) return;
    if (!is_zoom_window(h)) return;
    BOOL meeting = class_in(cls, MEETING_CLASSES);
    LONG_PTR style = GetWindowLongPtrW(h, GWL_STYLE);
    BOOL framed = meeting || class_in(cls, HOME_CLASSES) || (style & WS_CAPTION) == WS_CAPTION ||
                  (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_APPWINDOW);

    if (ev == EVENT_OBJECT_CREATE) {
        if (is_preview(cls)) return;
        if (class_in(cls, CONNECTING_CLASSES)) {
            if (!g_paused && monitor_at(g_cfg.monitor)) guard_add(h, TRUE);
            return;
        }
        if (meeting && !g_paused && !g_engaged) guard_add(h, TRUE);
        else if (class_in(cls, HOME_CLASSES) && should_suppress(FALSE)) guard_add(h, FALSE);
        return;
    }

    if (!IsWindowVisible(h)) return;
    logf_(L"окно Zoom показано [%ls]", cls);
    passcode_watch(h, cls);
    if (g_inMeeting && !_wcsicmp(cls, L"zLeaveWndClass")) {
        g_leaveWnd = h;
        g_leaveAt = GetTickCount64();
        g_leaveGoneAt = 0;
    }
    if (meeting) note_meeting_window(h);
    if (is_preview(cls)) return;
    if (class_in(cls, CONNECTING_CLASSES) && !g_paused) {
        place_on_monitor(h);
        g_connWnd = h;
        g_connUntil = GetTickCount64() + CONN_PLACE_MS;
        ensure_timer();
    }
    if (g_endSince && !g_paused && g_cfg.closeAfter && class_in(cls, HOME_CLASSES)) {
        hide_home_window(h);
        return;
    }
    if (!should_suppress(meeting)) return;

    RECT r;
    GetWindowRect(h, &r);
    if (r.right - r.left < 8 || r.bottom - r.top < 8) return;
    guard_add(h, FALSE);
    int i = find_guard(h);
    if (i >= 0) g_guards[i].shown = GetTickCount64();
    push_back(h);
    if (GetForegroundWindow() == h) give_focus_back();
    if (framed && !GetWindow(h, GW_OWNER)) {
        count_block();
        FLASHWINFO fw = { sizeof fw, h, FLASHW_TRAY, 3, 0 };
        FlashWindowEx(&fw);
    }
}

static void on_tick(void)
{
    ULONGLONG now = GetTickCount64();
    /* Zoom может стать активным раньше, чем придёт событие (его поток занят) - проверяем сами */
    HWND fg = GetForegroundWindow();
    if ((g_nGuards || now < g_watchUntil) && fg && should_suppress(FALSE) && !hwnd_is_preview(fg) &&
        is_zoom_window(fg)) {
        g_stuck++;
        count_block();
        give_focus_back();
        push_back(fg);
    } else g_stuck = 0;
    for (int i = 0; i < g_nGuards; ) {
        Guard *g = &g_guards[i];
        if (g->sticky && !g->shown && IsWindowVisible(g->hwnd)) g->shown = now;
        if (!IsWindow(g->hwnd) || (g->shown && now - g->shown >= SETTLE_MS) ||
            (!g->shown && !g->sticky && now - g->created >= GUARD_MAX_MS)) {
            if (IsWindow(g->hwnd) && g->shown && should_suppress(FALSE)) {
                push_back(g->hwnd);
                if (GetForegroundWindow() == g->hwnd) give_focus_back();
            }
            guard_release(i);
        } else i++;
    }
    if (g_raiseAt && now >= g_raiseAt) {
        g_raiseAt = 0;
        if (IsWindow(g_raiseWnd) && IsWindowVisible(g_raiseWnd) && !g_paused)
            SetWindowPos(g_raiseWnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    }
    if (g_connWnd && now < g_connUntil && IsWindow(g_connWnd) && !g_paused) place_on_monitor(g_connWnd);
    else g_connWnd = NULL;
    watch_meeting_windows(now);
    if (g_inMeeting) vol_tick(now);
    check_meeting();
    ensure_timer();
}

static void on_raw_input(HRAWINPUT hri)
{
    RAWINPUT ri;
    UINT sz = sizeof ri;
    if (GetRawInputData(hri, RID_INPUT, &ri, &sz, sizeof(RAWINPUTHEADER)) == (UINT)-1) return;
    ULONGLONG now = GetTickCount64();
    if (ri.header.dwType == RIM_TYPEMOUSE) {
        if (!(ri.data.mouse.usButtonFlags & (RI_MOUSE_LEFT_BUTTON_DOWN | RI_MOUSE_RIGHT_BUTTON_DOWN |
                                             RI_MOUSE_MIDDLE_BUTTON_DOWN))) return;
        POINT p;
        GetCursorPos(&p);
        HWND h = GetAncestor(WindowFromPoint(p), GA_ROOT);
        if (!h) return;
        WCHAR cls[128] = L"";
        GetClassNameW(h, cls, 128);
        if (is_zoom_window(h)) {
            if (find_guard(h) >= 0) return;   /* окно только что выскочило под курсор */
            g_intentZoom = now + INTENT_CLICK_MS;
            guard_release_all();
            g_placeUntil = 0;
            g_connUntil = 0;   /* пользователь сам двигает окна Zoom - не мешаем */
            if (class_in(cls, MEETING_CLASSES)) g_meetSeen = TRUE;
            if (GetAncestor(GetForegroundWindow(), GA_ROOT) == h) g_engaged = TRUE;
        } else if (is_shell_window(h, cls)) {
            g_intentZoom = now + INTENT_CLICK_MS;
            g_intentLaunch = now + INTENT_LAUNCH_MS;
            guard_release_all();
        } else {
            /* клик в обычной программе (например, по ссылке на конференцию) */
            g_intentZoom = g_intentLaunch = 0;
            /* клик по панели задач мог снять защиту с заранее созданного окна конференции */
            if (!g_paused && !g_engaged) EnumWindows(arm_hidden, 0);
        }
    } else if (ri.header.dwType == RIM_TYPEKEYBOARD) {
        if (ri.data.keyboard.Flags & RI_KEY_BREAK) return;
        USHORT vk = ri.data.keyboard.VKey;
        if (vk == VK_LWIN || vk == VK_RWIN || (vk == VK_RETURN && g_shellFg)) {
            g_intentZoom = now + INTENT_CLICK_MS;
            g_intentLaunch = now + INTENT_LAUNCH_MS;
        } else if ((vk == VK_TAB || vk == VK_ESCAPE) && (GetAsyncKeyState(VK_MENU) & 0x8000)) {
            g_intentZoom = now + INTENT_CLICK_MS;
        }
    }
}

/* ---------- автозапуск и значок в трее ---------- */

static const WCHAR RUN_KEY[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

static BOOL autostart_get(void)
{
    return RegGetValueW(HKEY_CURRENT_USER, RUN_KEY, L"AntiZoom", RRF_RT_REG_SZ, NULL, NULL, NULL) == ERROR_SUCCESS;
}

static void autostart_set(BOOL on)
{
    if (on) {
        WCHAR exe[MAX_PATH], val[MAX_PATH + 16];
        GetModuleFileNameW(NULL, exe, MAX_PATH);
        swprintf(val, MAX_PATH + 16, L"\"%ls\" --tray", exe);
        RegSetKeyValueW(HKEY_CURRENT_USER, RUN_KEY, L"AntiZoom", REG_SZ, val, (DWORD)(wcslen(val) + 1) * 2);
    } else {
        RegDeleteKeyValueW(HKEY_CURRENT_USER, RUN_KEY, L"AntiZoom");
    }
}

static void open_log(void)
{
    ShellExecuteW(NULL, L"open", L"notepad.exe", g_logPath, NULL, SW_SHOWNORMAL);
}

static void tray_add(void)
{
    g_nid = (NOTIFYICONDATAW){ .cbSize = sizeof g_nid, .hWnd = g_main, .uID = 1,
        .uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP, .uCallbackMessage = WM_TRAY,
        .hIcon = (HICON)LoadImageW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1), IMAGE_ICON,
            GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED) };
    wcscpy(g_nid.szTip, g_paused ? L"AntiZoom (защита выключена)" : L"AntiZoom");
    Shell_NotifyIconW(NIM_ADD, &g_nid);
}

static void set_protection(BOOL on)
{
    g_paused = !on;
    store_save_int(L"Protect", on);
    if (g_paused) guard_release_all();
    g_endSince = 0;
    wcscpy(g_nid.szTip, g_paused ? L"AntiZoom (защита выключена)" : L"AntiZoom");
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
    if (g_ui) SetTimer(g_ui, TIMER_ANIM, 15, NULL);
    ui_refresh();
}

static void tray_menu(void)
{
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, CMD_OPEN, L"Открыть AntiZoom");
    AppendMenuW(m, MF_STRING | (g_paused ? 0 : MF_CHECKED), CMD_PAUSE, L"Защита от Zoom");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, CMD_EXIT, L"Выход");
    SetMenuDefaultItem(m, CMD_OPEN, FALSE);
    POINT p;
    GetCursorPos(&p);
    SetForegroundWindow(g_main);
    int c = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, g_main, NULL);
    DestroyMenu(m);
    switch (c) {
    case CMD_OPEN:  ui_show(TRUE); break;
    case CMD_PAUSE: set_protection(g_paused); break;
    case CMD_EXIT:  DestroyWindow(g_main); break;
    }
}

static void on_update_state(int state, BOOL atStartup)
{
    g_upd = state;
    if (state == UPD_AVAILABLE) {
        logf_(L"доступна версия %ls", g_newVersion);
        QUERY_USER_NOTIFICATION_STATE q;
        /* поверх игры, презентации или полноэкранного видео не лезем */
        if (!atStartup || (SHQueryUserNotificationState(&q) == S_OK && q == QUNS_ACCEPTS_NOTIFICATIONS))
            ui_show(FALSE);
    } else if (state == UPD_READY) {
        if (update_relaunch()) { DestroyWindow(g_main); return; }
        g_upd = UPD_INSTALL_FAILED;
    }
    ui_refresh();
}

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_INPUT:
        on_raw_input((HRAWINPUT)lp);
        break;
    case WM_TIMER:
        on_tick();
        return 0;
    case WM_TRAY:
        if (LOWORD(lp) == WM_LBUTTONUP) ui_show(TRUE);
        else if (LOWORD(lp) == WM_RBUTTONUP) tray_menu();
        return 0;
    case WM_UPDATE:
        on_update_state((int)wp, (BOOL)lp);
        return 0;
    case WM_SHOW_UI:
        ui_show(TRUE);
        return 0;
    case WM_ELEVATE_DONE:
        if (admin_restart_done((DWORD)wp)) { DestroyWindow(h); return 0; }
        ui_refresh();
        return 0;
    case WM_CLOSE:
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        guard_release_all();
        PostThreadMessageW(g_workerId, WM_QUIT, 0, 0);
        WaitForSingleObject(g_worker, 2000);
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        PostQuitMessage(0);
        return 0;
    default:
        if (msg == g_taskbarMsg && g_taskbarMsg) { tray_add(); return 0; }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static BOOL CALLBACK initial_scan(HWND h, LPARAM lp)
{
    (void)lp;
    WCHAR cls[128];
    if (IsWindowVisible(h) && GetClassNameW(h, cls, 128) && class_in(cls, MEETING_CLASSES) && is_zoom_window(h))
        note_meeting_window(h);
    return TRUE;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show)
{
    (void)prev; (void)show;
    if (wcsstr(cmd, L"--install"))   { autostart_set(TRUE);  return 0; }
    if (wcsstr(cmd, L"--uninstall")) {
        autostart_set(FALSE);
        store_init();
        store_save_int(L"AlwaysAdmin", 0);
        task_remove();   /* удалится, если хватит прав */
        HWND w = FindWindowW(AZ_NAME L"Wnd", NULL);
        if (w) PostMessageW(w, WM_CLOSE, 0, 0);
        return 0;
    }
    if (wcsstr(cmd, L"--quit")) {
        HWND w = FindWindowW(AZ_NAME L"Wnd", NULL);
        if (w) PostMessageW(w, WM_CLOSE, 0, 0);
        return 0;
    }
    BOOL updated = wcsstr(cmd, L"--updated") != NULL, elevate = wcsstr(cmd, L"--elevate") != NULL;
    g_elevated = process_elevated();
    store_init();
    g_alwaysAdmin = store_get_int(L"AlwaysAdmin", 0) != 0;
    if (!g_elevated && g_alwaysAdmin && !updated) {
        /* "всегда от администратора": работу делает копия из задачи Планировщика */
        HWND w = FindWindowW(AZ_NAME L"Wnd", NULL);
        if (!w && task_run())
            for (int i = 0; i < 100 && !w; i++) { Sleep(100); w = FindWindowW(AZ_NAME L"Wnd", NULL); }
        if (w) {
            if (!wcsstr(cmd, L"--tray")) {
                DWORD pid = 0;
                GetWindowThreadProcessId(w, &pid);
                AllowSetForegroundWindow(pid);
                PostMessageW(w, WM_SHOW_UI, 0, 0);
            }
            return 0;
        }
        /* задача не запустилась - работаем без прав, как раньше */
    }
    HANDLE mutex = CreateMutexW(NULL, FALSE, L"Local\\" AZ_NAME L".SingleInstance");
    /* после обновления или перезапуска от администратора ждём, пока выйдет прежняя копия */
    DWORD got = mutex ? WaitForSingleObject(mutex, updated || elevate ? 15000 : 0) : WAIT_FAILED;
    if (got != WAIT_OBJECT_0 && got != WAIT_ABANDONED) {
        HWND w = FindWindowW(AZ_NAME L"Wnd", NULL);
        if (w && !wcsstr(cmd, L"--tray")) {
            DWORD pid = 0;
            GetWindowThreadProcessId(w, &pid);
            AllowSetForegroundWindow(pid);
            PostMessageW(w, WM_SHOW_UI, 0, 0);
        }
        return 0;
    }

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);   /* громкость Zoom */
    g_paused = !store_get_int(L"Protect", 1);
    sched_load();
    {
        WCHAR old[MAX_PATH + 8];
        GetModuleFileNameW(NULL, old, MAX_PATH);
        wcscat(old, L".old");
        DeleteFileW(old);
    }

    WNDCLASSW wc = { .lpfnWndProc = wndproc, .hInstance = inst, .lpszClassName = AZ_NAME L"Wnd" };
    RegisterClassW(&wc);
    g_main = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"AntiZoom", WS_POPUP,
                             0, 0, 0, 0, NULL, NULL, inst, NULL);
    if (!g_main) return 1;
    g_taskbarMsg = RegisterWindowMessageW(L"TaskbarCreated");
    if (g_elevated) {
        /* от администратора: пропускаем сообщения от обычных процессов - трей, Проводник,
           второй запуск AntiZoom (показать окно, --quit) */
        const UINT allow[] = { WM_TRAY, WM_SHOW_UI, WM_CLOSE, g_taskbarMsg };
        for (int i = 0; i < (int)ARRAYSIZE(allow); i++) ChangeWindowMessageFilterEx(g_main, allow[i], MSGFLT_ALLOW, NULL);
        if (wcsstr(cmd, L"--always-admin")) admin_always_on();
        else if (g_alwaysAdmin) {
            /* путь к exe мог поменяться (обновление, перенос) - обновляем задачу */
            HANDLE t = CreateThread(NULL, 0, task_refresh_thread, NULL, 0, NULL);
            if (t) CloseHandle(t);
        }
    }

    HANDLE ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    g_worker = CreateThread(NULL, 0, style_worker, ready, 0, &g_workerId);
    if (!g_worker) return 3;
    WaitForSingleObject(ready, INFINITE);
    CloseHandle(ready);

    RAWINPUTDEVICE rid[2] = {
        { 1, 2, RIDEV_INPUTSINK, g_main },   /* мышь */
        { 1, 6, RIDEV_INPUTSINK, g_main },   /* клавиатура */
    };
    RegisterRawInputDevices(rid, 2, sizeof rid[0]);

    HWND fg = GetForegroundWindow();
    if (fg) {
        if (is_zoom_window(fg)) g_engaged = TRUE; else g_userWnd = fg;
    }
    g_startup = TRUE;
    EnumWindows(initial_scan, 0);
    g_startup = FALSE;
    if (!g_engaged) EnumWindows(arm_hidden, 0);

    const DWORD f = WINEVENT_OUTOFCONTEXT;
    HWINEVENTHOOK h1 = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, NULL, on_event, 0, 0, f);
    HWINEVENTHOOK h2 = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_HIDE, NULL, on_event, 0, 0, f);
    if (!h1 || !h2) return 2;

    if (updated && autostart_get()) autostart_set(TRUE);

    tray_add();
    logf_(L"AntiZoom " WIDEN(APP_VERSION) L" запущен%ls", g_elevated ? L" от администратора" : L"");
    if (!wcsstr(cmd, L"--tray")) ui_show(TRUE);
    if (g_cfg.checkUpdates) update_check(TRUE);
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    UnhookWinEvent(h1);
    UnhookWinEvent(h2);
    logf_(L"AntiZoom остановлен");
    return 0;
}

/*
 * Сквозная проверка AntiZoom на имитации Zoom.
 * Один и тот же exe работает в двух ролях:
 *   - из папки ...\Zoom\bin\Zoom.exe - "Zoom": создаёт окна с классами настоящего Zoom,
 *     разворачивается и отбирает фокус, выполняет команды от стенда;
 *   - как e2e.exe - стенд: окно "рабочей программы" + проверки.
 * Запуск: e2e.exe <полный путь к поддельному Zoom.exe>
 */
#include <windows.h>
#include <stdio.h>
#include <wchar.h>

enum { C_HOME = WM_APP + 10, C_MEETING, C_SHOW, C_SHARE, C_UNSHARE, C_END };

static HWND home, meet, share;

static void steal(HWND h)
{
    HWND fg = GetForegroundWindow();
    DWORD me = GetCurrentThreadId(), ft = GetWindowThreadProcessId(fg, NULL);
    AttachThreadInput(me, ft, TRUE);
    SetForegroundWindow(h);
    AttachThreadInput(me, ft, FALSE);
    if (GetForegroundWindow() != h) {
        INPUT in = { .type = INPUT_MOUSE };
        SendInput(1, &in, sizeof in);
        SetForegroundWindow(h);
    }
}

static HWND mk(const WCHAR *cls, DWORD style, DWORD ex)
{
    return CreateWindowExW(ex, cls, cls, style, 200, 200, 700, 500, NULL, NULL, GetModuleHandleW(NULL), NULL);
}

static LRESULT CALLBACK zoomproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case C_HOME:
        if (!home) home = mk(L"ZPPTMainFrmWndClassEx", WS_OVERLAPPEDWINDOW, 0);
        Sleep(120);
        ShowWindow(home, SW_SHOW);
        steal(home);
        return 0;
    case C_MEETING:
        meet = mk(L"ConfMultiTabContentWndClass", WS_OVERLAPPEDWINDOW, 0);
        return 0;
    case C_SHOW:
        ShowWindow(meet, SW_SHOWMAXIMIZED);
        steal(meet);
        return 0;
    case C_SHARE:
        share = mk(L"ZPToolBarParentWnd", WS_POPUP, WS_EX_TOOLWINDOW);
        ShowWindow(share, SW_SHOWNOACTIVATE);
        ShowWindow(meet, SW_HIDE);
        return 0;
    case C_UNSHARE:
        ShowWindow(meet, SW_SHOWNA);
        DestroyWindow(share);
        return 0;
    case C_END:
        DestroyWindow(meet);
        ShowWindow(home, SW_SHOW);
        steal(home);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static int run_zoom(void)
{
    const WCHAR *cls[] = { L"ZPPTMainFrmWndClassEx", L"ConfMultiTabContentWndClass",
                           L"ZPToolBarParentWnd", L"FakeZoomCtl" };
    for (int i = 0; i < 4; i++) {
        WNDCLASSW wc = { .lpfnWndProc = i == 3 ? zoomproc : DefWindowProcW, .lpszClassName = cls[i],
                         .hInstance = GetModuleHandleW(NULL), .hbrBackground = GetStockObject(GRAY_BRUSH) };
        RegisterClassW(&wc);
    }
    CreateWindowW(L"FakeZoomCtl", L"", WS_POPUP, 0, 0, 0, 0, NULL, NULL, GetModuleHandleW(NULL), NULL);
    MSG m;
    ULONGLONG t0 = GetTickCount64();
    SetTimer(NULL, 0, 1000, NULL);
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        if (GetTickCount64() - t0 > 180000) break;   /* не висеть вечно */
        DispatchMessageW(&m);
    }
    return 0;
}

static HWND work;
static int failures;
static DWORD zpid;

/* активное окно принадлежит Zoom? (пользователь во время теста может сам переключать окна) */
static int zoom_fg(void)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return zpid && pid == zpid;
}

/* прокачать сообщения ms миллисекунд; вернуть, сколько мс фокус был не у нас */
static int pump(int ms, int *longest)
{
    ULONGLONG t0 = GetTickCount64(), last = t0;
    int lost = 0, run = 0;
    if (longest) *longest = 0;
    for (;;) {
        MSG m;
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
        ULONGLONG now = GetTickCount64();
        if (zoom_fg()) {
            lost += (int)(now - last); run += (int)(now - last);
            if (longest && run > *longest) *longest = run;
        } else run = 0;
        last = now;
        if (now - t0 >= (ULONGLONG)ms) return lost;
        MsgWaitForMultipleObjects(0, NULL, FALSE, 5, QS_ALLINPUT);
    }
}

static void check(int ok, const char *what)
{
    printf("  [%s] %s\n", ok ? "OK" : "FAIL", what);
    fflush(stdout);
    if (!ok) failures++;
}

static int above(HWND a, HWND b)
{
    for (HWND h = GetWindow(a, GW_HWNDNEXT); h; h = GetWindow(h, GW_HWNDNEXT))
        if (h == b) return 1;
    return 0;
}

int main(void)
{
    int argc;
    WCHAR **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    WCHAR self[MAX_PATH];
    GetModuleFileNameW(NULL, self, MAX_PATH);
    if (!_wcsicmp(wcsrchr(self, L'\\') + 1, L"Zoom.exe")) return run_zoom();
    if (argc < 2) return 2;

    WNDCLASSW wc = { .lpfnWndProc = DefWindowProcW, .lpszClassName = L"FakeWorkApp",
                     .hInstance = GetModuleHandleW(NULL), .hbrBackground = GetStockObject(WHITE_BRUSH) };
    RegisterClassW(&wc);
    work = CreateWindowW(L"FakeWorkApp", L"AntiZoom test: work app", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                         60, 60, 420, 260, NULL, NULL, wc.hInstance, NULL);
    pump(300, NULL);
    steal(work);
    pump(1500, NULL);
    check(GetForegroundWindow() == work, "рабочее окно активно перед началом");

    STARTUPINFOW si = { .cb = sizeof si };
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(argv[1], NULL, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) { puts("no fake zoom"); return 3; }
    zpid = pi.dwProcessId;
    HWND ctl = NULL;
    for (int i = 0; i < 50 && !ctl; i++) { pump(100, NULL); ctl = FindWindowW(L"FakeZoomCtl", NULL); }
    int lost, longest;

    puts("1. Zoom сам показывает главное окно");
    PostMessageW(ctl, C_HOME, 0, 0);
    lost = pump(2000, &longest);
    printf("     фокус был у Zoom %d мс (макс. подряд %d)\n", lost, longest);
    HWND h = FindWindowW(L"ZPPTMainFrmWndClassEx", NULL);
    check(!zoom_fg(), "фокус не у Zoom");
    check(h && above(work, h), "окно Zoom позади рабочего");

    puts("2. Начало конференции: развёрнутое окно + захват фокуса");
    PostMessageW(ctl, C_MEETING, 0, 0);
    pump(6500, NULL);   /* настоящий Zoom создаёт окно конференции заранее и показывает позже */
    h = FindWindowW(L"ConfMultiTabContentWndClass", NULL);
    check(h && !IsWindowVisible(h) && (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_LAYERED), "скрытое окно конференции заранее сделано прозрачным");
    PostMessageW(ctl, C_SHOW, 0, 0);
    lost = pump(2500, &longest);
    printf("     фокус был у Zoom %d мс (макс. подряд %d)\n", lost, longest);
    check(!zoom_fg(), "фокус не у Zoom");
    check(h && IsWindowVisible(h), "окно конференции существует");
    check(h && !IsZoomed(h), "окно конференции не развёрнуто");
    check(h && above(work, h), "окно конференции позади рабочего");
    check(h && !(GetWindowLongPtrW(h, GWL_EXSTYLE) & (WS_EX_LAYERED | WS_EX_NOACTIVATE)), "временные стили сняты");

    puts("3. Демонстрация экрана: окно конференции скрыто дольше порога");
    PostMessageW(ctl, C_SHARE, 0, 0);
    pump(10000, NULL);
    check(WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT, "Zoom не закрыт во время демонстрации");
    PostMessageW(ctl, C_UNSHARE, 0, 0);
    pump(2000, NULL);

    puts("4. Ручное открытие: клик мышью по окну конференции");
    h = FindWindowW(L"ConfMultiTabContentWndClass", NULL);
    SetWindowPos(h, NULL, 560, 120, 500, 400, SWP_NOACTIVATE | SWP_NOZORDER);
    SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
    pump(500, NULL);
    POINT old, p = { 800, 330 };
    GetCursorPos(&old);
    RECT r; GetWindowRect(h, &r);
    p.x = (r.left + r.right) / 2; p.y = (r.top + r.bottom) / 2;
    SetCursorPos(p.x, p.y);
    pump(200, NULL);
    DWORD upid = 0;
    GetWindowThreadProcessId(GetAncestor(WindowFromPoint(p), GA_ROOT), &upid);
    if (upid == zpid) {
        INPUT in[2] = { { .type = INPUT_MOUSE, .mi.dwFlags = MOUSEEVENTF_LEFTDOWN },
                        { .type = INPUT_MOUSE, .mi.dwFlags = MOUSEEVENTF_LEFTUP } };
        SendInput(2, in, sizeof in[0]);
        pump(2500, NULL);
        check(GetForegroundWindow() == h, "после клика Zoom активен и остаётся активным");
        steal(h);
        pump(1500, NULL);
        check(GetForegroundWindow() == h, "пока пользователь в Zoom, утилита не вмешивается");
    } else check(0, "под курсором оказалось не окно Zoom");
    SetCursorPos(old.x, old.y);
    SetWindowPos(h, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);

    puts("5. Возврат к работе, затем Zoom снова лезет вперёд посреди конференции");
    steal(work);
    pump(2500, NULL);
    check(!zoom_fg(), "пользователь вернулся из Zoom к работе");
    PostMessageW(ctl, C_HOME, 0, 0);
    lost = pump(2500, &longest);
    printf("     фокус был у Zoom %d мс (макс. подряд %d)\n", lost, longest);
    check(!zoom_fg(), "фокус не у Zoom");

    puts("6. Организатор завершил конференцию");
    PostMessageW(ctl, C_END, 0, 0);
    lost = pump(2500, &longest);
    printf("     фокус был у Zoom %d мс (макс. подряд %d)\n", lost, longest);
    check(!zoom_fg(), "фокус не у Zoom");
    h = FindWindowW(L"ZPPTMainFrmWndClassEx", NULL);
    check(!h || !IsWindowVisible(h), "главное окно Zoom после конференции скрыто");
    int closed = 0;
    for (int i = 0; i < 15 && !closed; i++) {
        pump(1000, NULL);
        closed = WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0;
    }
    check(closed, "процесс Zoom полностью завершён");

    if (!closed) TerminateProcess(pi.hProcess, 0);
    DestroyWindow(work);
    printf("\nпровалов: %d\n", failures);
    return failures != 0;
}

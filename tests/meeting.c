/*
 * Жизненный цикл конференции на имитации устройства настоящего Zoom (Zoom Workplace 6.x):
 *   Zoom.exe                          - главный процесс, главное окно "Zoom Workplace";
 *   Zoom.exe --action=join            - процесс конференции: окно предпросмотра
 *                                       "камера и микрофон" (VideoPreviewWndClass), зал ожидания;
 *   Zoom.exe --action=reconnect ...   - после впуска Zoom закрывает процесс с залом ожидания
 *                                       и запускает новый: сначала окно "Подключение",
 *                                       потом окно конференции (бывает, без события показа);
 *   CptHost.exe                       - демонстрация экрана: рамка вокруг экрана, а в процессе
 *                                       конференции окно конференции скрыто, видна только панель.
 * Проверяется, что окно предпросмотра подчиняется правилам (переносится на выбранный монитор
 * без смены размера и оказывается поверх окон, а не прячется за ними; после отмены Zoom
 * закрывается, а после "Войти" не закрывается, пока появляется зал ожидания), что главное
 * окно Zoom не вылезает, если закрыть предпросмотр и сразу открыть конференцию снова, что AntiZoom не закрывает Zoom, пока конференция идёт (подключение дольше
 * задержки закрытия, демонстрация экрана), возвращает спрятанное главное окно и закрывает
 * Zoom, когда конференция действительно окончена.
 *
 * Тест ничего не кликает и не забирает фокус, окна Zoom создаются за пределами экрана.
 * AntiZoom собирается с -DAZ_TEST: такая сборка видит только поддельный Zoom из ...\FakeZoom\bin
 * и не трогает настоящий Zoom, даже если идёт конференция; рабочий AntiZoom можно не закрывать.
 *
 * Сборка и запуск (из папки Исходники):
 *   windres src/app.rc -O coff -o dist/app.res
 *   gcc -O2 -municode -mwindows -static -DAZ_TEST src/antizoom.c dist/app.res -o dist/AntiZoomTest.exe -ldwmapi -lshell32 -ladvapi32 -luser32 -lgdi32 -lgdiplus -lwinhttp -lbcrypt -lole32 -loleaut32 -loleacc -lcrypt32 -luuid
 *   gcc -O2 -municode tests/meeting.c -o dist/meeting.exe -lgdi32 -lcrypt32
 *   dist\meeting.exe dist\AntiZoomTest.exe
 */
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <tlhelp32.h>
#include <wincrypt.h>
#include <stdio.h>
#include <wchar.h>

#define DELAY_SEC 2          /* задержка закрытия в настройках AntiZoom на время теста */
#define OFF       (-7000)    /* окна Zoom за пределами экрана */

enum { C_JOIN = WM_APP + 10, C_HOME_SHOW, C_WAITING, C_ADMIT, C_CONNECTED, C_SHARE, C_UNSHARE, C_LEAVE, C_TOPMOST,
       C_PREVIEW, C_PREVIEW_CANCEL, C_PREVIEW_JOIN, C_PREVIEW_HIDE, C_LEAVE_DIALOG, C_PASSCODE, C_CONNWND };
#define PREVIEW_W 640
#define PREVIEW_H 480

/* ---------------- поддельный Zoom ---------------- */

static HWND home, conf, toolbar, waiting, connecting, shareBar, frame, preview, leaveDlg, pwWnd, pwEdit;
static WNDPROC pwEditProc;
static WCHAR passFile[MAX_PATH];

/* Окно "Введите пароль конференции": поле пароля, Enter - отправить. Отправленное
   записывается в файл, чтобы стенд проверил, что ввёл AntiZoom. Как DuiLib в Zoom,
   окно передаёт набранные символы полю пароля. */
static void pw_submit(void)
{
    WCHAR t[128];
    GetWindowTextW(pwEdit, t, 128);
    FILE *f = _wfopen(passFile, L"wb");
    if (f) { fwrite(t, sizeof(WCHAR), wcslen(t), f); fclose(f); }
}
static LRESULT CALLBACK pw_edit_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_KEYDOWN && w == VK_RETURN) { pw_submit(); return 0; }
    return CallWindowProcW(pwEditProc, h, m, w, l);
}
static LRESULT CALLBACK pw_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_CHAR || (m == WM_KEYDOWN && w == VK_RETURN)) return SendMessageW(pwEdit, m, w, l);
    return DefWindowProcW(h, m, w, l);
}
static PROCESS_INFORMATION cpt;
static WCHAR selfPath[MAX_PATH];

static HWND mk(const WCHAR *cls, const WCHAR *title, DWORD style, DWORD ex, int w, int h)
{
    WNDCLASSW wc = { .lpfnWndProc = DefWindowProcW, .lpszClassName = cls,
                     .hInstance = GetModuleHandleW(NULL), .hbrBackground = GetStockObject(GRAY_BRUSH) };
    RegisterClassW(&wc);
    /* WS_EX_TOOLWINDOW: без кнопок на панели задач, чтобы тест не мигал ими.
       FAKEZOOM_INVISIBLE: окна прозрачные и пропускают мышь - AntiZoom может перенести их
       на монитор пользователя, и они там не будут видны и не помешают */
    BOOL invisible = GetEnvironmentVariableW(L"FAKEZOOM_INVISIBLE", NULL, 0) > 0 && w > 0;
    if (invisible) ex |= WS_EX_LAYERED | WS_EX_TRANSPARENT;
    HWND h0 = CreateWindowExW(ex | WS_EX_TOOLWINDOW, cls, title, style, OFF, OFF, w, h, NULL, NULL, wc.hInstance, NULL);
    if (invisible) SetLayeredWindowAttributes(h0, 0, 0, LWA_ALPHA);
    return h0;
}

static void spawn(const WCHAR *exe, const WCHAR *args, PROCESS_INFORMATION *out)
{
    WCHAR cmd[MAX_PATH * 2];
    swprintf(cmd, MAX_PATH * 2, L"\"%ls\" %ls", exe, args);
    STARTUPINFOW si = { .cb = sizeof si };
    PROCESS_INFORMATION pi;
    if (CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        if (out) *out = pi;
        else { CloseHandle(pi.hProcess); CloseHandle(pi.hThread); }
    }
}

static LRESULT CALLBACK ctlproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case C_JOIN:
        spawn(selfPath, L"--action=join", NULL);
        return 0;
    case C_HOME_SHOW:
        ShowWindow(home, SW_SHOWNOACTIVATE);
        return 0;
    case C_WAITING:
        ShowWindow(waiting, SW_SHOWNOACTIVATE);
        return 0;
    case C_PREVIEW:
        /* предпросмотр перед входом: показан без активации, в глубине окон (создан давно) */
        ShowWindow(preview, SW_SHOWNOACTIVATE);
        return 0;
    case C_PREVIEW_CANCEL:
        /* закрыли предпросмотр, не войдя: процесс конференции завершается */
        DestroyWindow(preview);
        PostQuitMessage(0);
        return 0;
    case C_PREVIEW_HIDE:
        /* предпросмотр скрыт, а процесс конференции жив - неясно, конец ли это */
        ShowWindow(preview, SW_HIDE);
        return 0;
    case C_LEAVE_DIALOG:
        /* "Покинуть конференцию?" - подтвердили через 0,3 с */
        leaveDlg = mk(L"zLeaveWndClass", L"Zoom", WS_POPUP | WS_CAPTION, 0, 320, 160);
        ShowWindow(leaveDlg, SW_SHOWNOACTIVATE);
        SetTimer(h, 2, 300, NULL);
        return 0;
    case C_PASSCODE: {
        WNDCLASSW pc = { .lpfnWndProc = pw_proc, .lpszClassName = L"zWaitingMeetingIDWndClass",
                         .hInstance = GetModuleHandleW(NULL), .hbrBackground = GetStockObject(GRAY_BRUSH) };
        RegisterClassW(&pc);
        pwWnd = CreateWindowExW(WS_EX_TOOLWINDOW, pc.lpszClassName, L"Zoom", WS_POPUP | WS_CAPTION,
                                OFF, OFF, 360, 240, NULL, NULL, pc.hInstance, NULL);
        pwEdit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_PASSWORD | ES_AUTOHSCROLL,
                                 20, 80, 300, 28, pwWnd, NULL, pc.hInstance, NULL);
        pwEditProc = (WNDPROC)SetWindowLongPtrW(pwEdit, GWLP_WNDPROC, (LONG_PTR)pw_edit_proc);
        ShowWindow(pwWnd, SW_SHOWNOACTIVATE);
        return 0;
    }
    case C_PREVIEW_JOIN:
        /* "Войти": предпросмотр скрыт, зал ожидания появится только через 4 с (дольше задержки) */
        ShowWindow(preview, SW_HIDE);
        SetTimer(h, 1, 4000, NULL);
        return 0;
    case WM_TIMER:
        KillTimer(h, w);
        if (w == 2) {
            /* выход подтверждён: окна конференции закрываются, процесс завершается */
            DestroyWindow(leaveDlg);
            DestroyWindow(conf);
            DestroyWindow(toolbar);
            PostQuitMessage(0);
        } else {
            ShowWindow(waiting, SW_SHOWNOACTIVATE);
        }
        return 0;
    case C_ADMIT:
        /* впустили: процесс с залом ожидания закрывается, новый поднимается чуть позже */
        ShowWindow(waiting, SW_HIDE);
        DestroyWindow(waiting);
        PostQuitMessage(0);
        Sleep(300);
        spawn(selfPath, L"--action=reconnect --runaszvideo=TRUE", NULL);
        return 0;
    case C_CONNWND: {
        /* окно "Connecting..." после впуска: Zoom ставит его на основной монитор; wp = 1 - закрыть */
        static HWND c;
        if (w) { if (c) DestroyWindow(c); c = NULL; return 0; }
        c = mk(L"zCommonConnectingWndClass", L"Connecting...", WS_POPUP | WS_CAPTION | WS_SYSMENU, 0, 360, 260);
        ShowWindow(c, SW_SHOWNOACTIVATE);
        return 0;
    }
    case C_CONNECTED:
        /* окно конференции становится видимым без ShowWindow - события показа нет */
        DestroyWindow(connecting);
        SetWindowLongPtrW(conf, GWL_STYLE, GetWindowLongPtrW(conf, GWL_STYLE) | WS_VISIBLE);
        ShowWindow(toolbar, SW_SHOWNOACTIVATE);
        return 0;
    case C_SHARE: {
        /* демонстрация экрана: рамка в CptHost.exe, окно конференции и панель скрыты,
           видна только панель демонстрации неизвестного утилите класса */
        WCHAR cp[MAX_PATH];
        wcscpy(cp, selfPath);
        wcscpy(wcsrchr(cp, L'\\') + 1, L"CptHost.exe");
        spawn(cp, L"", &cpt);
        ShowWindow(conf, SW_HIDE);
        ShowWindow(toolbar, SW_HIDE);
        shareBar = mk(L"ZFutureShareToolbarWnd", L"", WS_POPUP, WS_EX_TOOLWINDOW, 500, 60);
        ShowWindow(shareBar, SW_SHOWNOACTIVATE);
        return 0;
    }
    case C_UNSHARE:
        TerminateProcess(cpt.hProcess, 0);
        CloseHandle(cpt.hProcess); CloseHandle(cpt.hThread);
        DestroyWindow(shareBar);
        ShowWindow(conf, SW_SHOWNOACTIVATE);
        ShowWindow(toolbar, SW_SHOWNOACTIVATE);
        return 0;
    case C_TOPMOST:
        /* пользователь развернул окно конференции / закрепил поверх всех
           (за пределами экрана и без фокуса, чтобы не мешать) */
        SetWindowPos(conf, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        return 0;
    case C_LEAVE:
        DestroyWindow(conf);
        DestroyWindow(toolbar);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static int run_fake(const WCHAR *exeName, const WCHAR *cmd)
{
    const WCHAR *role = !_wcsicmp(exeName, L"CptHost.exe") ? L"cpt" :
                        wcsstr(cmd, L"--action=join") ? L"join" :
                        wcsstr(cmd, L"--action=reconnect") ? L"conf" : L"main";
    GetEnvironmentVariableW(L"FAKEZOOM_PASSFILE", passFile, MAX_PATH);
    WNDCLASSW wc = { .lpfnWndProc = ctlproc, .lpszClassName = L"FakeZoomCtl", .hInstance = GetModuleHandleW(NULL) };
    RegisterClassW(&wc);
    CreateWindowW(L"FakeZoomCtl", role, WS_POPUP, 0, 0, 0, 0, NULL, NULL, wc.hInstance, NULL);
    /* служебные окна без содержимого, как у настоящего Zoom */
    HWND acc = mk(L"zoom_acc_notify_wnd", L"", WS_POPUP, WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, 0, 0);
    ShowWindow(acc, SW_SHOWNOACTIVATE);

    if (!wcscmp(role, L"main")) {
        home = mk(L"ZPPTEnhanceLoginMainWindowClassEx", L"Zoom Workplace", WS_OVERLAPPEDWINDOW, 0, 900, 600);
        /* запущенный по ссылке Zoom главное окно не показывает */
        if (!wcsstr(cmd, L"--nohome")) ShowWindow(home, SW_SHOWNOACTIVATE);
    } else if (!wcscmp(role, L"join")) {
        conf = mk(L"ConfMultiTabContentWndClass", L"Zoom Meeting", WS_OVERLAPPEDWINDOW, 0, 1280, 720);
        waiting = mk(L"zWaitingRoomWndClass", L"Zoom Meeting", WS_OVERLAPPEDWINDOW, 0, 700, 500);
        preview = mk(L"VideoPreviewWndClass", L"Zoom", WS_POPUP | WS_CAPTION | WS_SYSMENU, 0, PREVIEW_W, PREVIEW_H);
    } else if (!wcscmp(role, L"conf")) {
        conf = mk(L"ConfMultiTabContentWndClass", L"Zoom Meeting", WS_OVERLAPPEDWINDOW, 0, 1280, 720);
        toolbar = mk(L"ZPToolBarParentWndClass", L"ZPToolBarParentWnd", WS_POPUP, WS_EX_TOOLWINDOW, 0, 0);
        connecting = mk(L"zCommonConnectingWndClass", L"Zoom", WS_POPUP | WS_CAPTION, 0, 360, 200);
        ShowWindow(connecting, SW_SHOWNOACTIVATE);
    } else {
        /* рамка демонстрации экрана: размером с экран, прозрачная, не мешает мыши
           (и, как все окна теста, за пределами экрана) */
        frame = mk(L"sharing frame", L"", WS_POPUP, WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                   GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
        SetLayeredWindowAttributes(frame, 0, 0, LWA_ALPHA);
        SetWindowPos(frame, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }

    ULONGLONG t0 = GetTickCount64();
    SetTimer(NULL, 0, 1000, NULL);
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        if (GetTickCount64() - t0 > 180000) break;   /* не висеть вечно */
        DispatchMessageW(&m);
    }
    return 0;
}

/* ---------------- стенд ---------------- */

static int failures;
static WCHAR fakeDir[MAX_PATH];

static void check(int ok, const char *what)
{
    printf("  [%s] %s\n", ok ? "OK" : "FAIL", what);
    fflush(stdout);
    if (!ok) failures++;
}

static HWND ctl(const WCHAR *role)
{
    HWND h = NULL;
    for (int i = 0; i < 50 && !h; i++) {
        h = FindWindowW(L"FakeZoomCtl", role);
        if (!h) Sleep(100);
    }
    return h;
}

/* процессы из папки поддельного Zoom (или настоящего, если dir = NULL) */
static int count_procs(const WCHAR *dir, const WCHAR *exe)
{
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W e = { .dwSize = sizeof e };
    int n = 0;
    for (BOOL ok = Process32FirstW(s, &e); ok; ok = Process32NextW(s, &e)) {
        if (exe && _wcsicmp(e.szExeFile, exe)) continue;
        HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.th32ProcessID);
        if (!p) continue;
        WCHAR path[MAX_PATH];
        DWORD len = MAX_PATH;
        if (QueryFullProcessImageNameW(p, 0, path, &len)) {
            int mine = !_wcsnicmp(path, fakeDir, wcslen(fakeDir));
            if (dir ? mine : !mine) n++;
        }
        CloseHandle(p);
    }
    CloseHandle(s);
    return n;
}

static void kill_fakes(void)
{
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W e = { .dwSize = sizeof e };
    for (BOOL ok = Process32FirstW(s, &e); ok; ok = Process32NextW(s, &e)) {
        HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE, FALSE, e.th32ProcessID);
        if (!p) continue;
        WCHAR path[MAX_PATH];
        DWORD len = MAX_PATH;
        if (QueryFullProcessImageNameW(p, 0, path, &len) && !_wcsnicmp(path, fakeDir, wcslen(fakeDir)))
            TerminateProcess(p, 0);
        CloseHandle(p);
    }
    CloseHandle(s);
}

static int fake_alive(void) { return count_procs(fakeDir, L"Zoom.exe"); }

/* окно поддельного Zoom с этим классом; FindWindow нашёл бы и окно настоящего Zoom */
static HWND find_fake(const WCHAR *cls)
{
    for (HWND h = NULL; (h = FindWindowExW(NULL, h, cls, NULL)) != NULL; ) {
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!p) continue;
        WCHAR path[MAX_PATH];
        DWORD len = MAX_PATH;
        int mine = QueryFullProcessImageNameW(p, 0, path, &len) && !_wcsnicmp(path, fakeDir, wcslen(fakeDir));
        CloseHandle(p);
        if (mine) return h;
    }
    return NULL;
}

/* Мониторы в порядке AntiZoom: основной, затем слева направо. */
typedef struct { HMONITOR h[8]; int n; } Mons;
static BOOL CALLBACK mon_add(HMONITOR m, HDC dc, LPRECT r, LPARAM lp)
{
    (void)dc; (void)r;
    Mons *l = (Mons *)lp;
    if (l->n < 5) l->h[l->n++] = m;
    return TRUE;
}
static Mons monitors(void)
{
    Mons l = { .n = 0 };
    EnumDisplayMonitors(NULL, NULL, mon_add, (LPARAM)&l);
    for (int i = 1; i < l.n; i++)
        for (int j = i; j > 0; j--) {
            MONITORINFO a = { .cbSize = sizeof a }, b = { .cbSize = sizeof b };
            GetMonitorInfoW(l.h[j - 1], &a);
            GetMonitorInfoW(l.h[j], &b);
            BOOL before = (b.dwFlags & MONITORINFOF_PRIMARY) ||
                          (!(a.dwFlags & MONITORINFOF_PRIMARY) && b.rcMonitor.left < a.rcMonitor.left);
            if (!before) break;
            HMONITOR t = l.h[j]; l.h[j] = l.h[j - 1]; l.h[j - 1] = t;
        }
    return l;
}

/* a выше b в порядке окон */
static int above(HWND a, HWND b)
{
    for (HWND h = GetWindow(a, GW_HWNDNEXT); h; h = GetWindow(h, GW_HWNDNEXT))
        if (h == b) return 1;
    return 0;
}

static void print_log(const WCHAR *path)
{
    FILE *f = _wfopen(path, L"rb");
    if (!f) return;
    char line[1024];
    puts("\n--- журнал AntiZoom ---");
    while (fgets(line, sizeof line, f)) fputs(line, stdout);
    fclose(f);
}

int wmain(int argc, WCHAR **argv)
{
    GetModuleFileNameW(NULL, selfPath, MAX_PATH);
    const WCHAR *exeName = wcsrchr(selfPath, L'\\') + 1;
    if (!_wcsicmp(exeName, L"Zoom.exe") || !_wcsicmp(exeName, L"CptHost.exe"))
        return run_fake(exeName, GetCommandLineW());
    if (argc < 2) { puts("usage: meeting.exe <AntiZoomTest.exe>"); return 2; }
    SetConsoleOutputCP(CP_UTF8);

    /* окружение: %TEMP%\azmeet\FakeZoom\bin\{Zoom,CptHost}.exe и отдельная папка данных */
    WCHAR root[MAX_PATH], data[MAX_PATH], ini[MAX_PATH], logp[MAX_PATH], p[MAX_PATH];
    GetTempPathW(MAX_PATH, root);
    wcscat(root, L"azmeet");
    swprintf(fakeDir, MAX_PATH, L"%ls\\FakeZoom\\bin\\", root);
    swprintf(data, MAX_PATH, L"%ls\\data", root);
    CreateDirectoryW(root, NULL);
    swprintf(p, MAX_PATH, L"%ls\\FakeZoom", root); CreateDirectoryW(p, NULL);
    CreateDirectoryW(fakeDir, NULL);
    CreateDirectoryW(data, NULL);
    kill_fakes();
    swprintf(p, MAX_PATH, L"%lsZoom.exe", fakeDir);
    if (!CopyFileW(selfPath, p, FALSE)) { puts("не удалось подготовить поддельный Zoom"); return 3; }
    WCHAR zoomExe[MAX_PATH];
    wcscpy(zoomExe, p);
    swprintf(p, MAX_PATH, L"%lsCptHost.exe", fakeDir);
    CopyFileW(selfPath, p, FALSE);
    swprintf(ini, MAX_PATH, L"%ls\\settings.ini", data);
    swprintf(logp, MAX_PATH, L"%ls\\AntiZoom.log", data);
    DeleteFileW(ini);
    DeleteFileW(logp);
    WCHAR d[8];
    swprintf(d, 8, L"%d", DELAY_SEC);
    WritePrivateProfileStringW(L"AntiZoom", L"DelaySec", d, ini);
    WritePrivateProfileStringW(L"AntiZoom", L"CloseAfter", L"1", ini);
    WritePrivateProfileStringW(L"AntiZoom", L"CheckUpdates", L"0", ini);
    WritePrivateProfileStringW(L"AntiZoom", L"Protect", L"1", ini);
    SetEnvironmentVariableW(L"ANTIZOOM_DATA", data);

    int realBefore = count_procs(NULL, L"Zoom.exe");

    WCHAR az[MAX_PATH];
    GetFullPathNameW(argv[1], MAX_PATH, az, NULL);
    PROCESS_INFORMATION azp, zp;
    const WCHAR *url = L"\"--url=zoommtg://example.invalid/join?action=join&confno=1\"";

    /* Монитор для конференции - не тот, рядом с которым окна теста (за пределами экрана),
       чтобы AntiZoom пришлось переносить окно предпросмотра. Окна на это время невидимые. */
    Mons ms = monitors();
    POINT offp = { OFF + PREVIEW_W / 2, OFF + PREVIEW_H / 2 };
    HMONITOR nearest = MonitorFromPoint(offp, MONITOR_DEFAULTTONEAREST), target = NULL;
    int targetIdx = 0;
    for (int i = 0; i < ms.n && !target; i++)
        if (ms.h[i] != nearest) { target = ms.h[i]; targetIdx = i + 1; }
    WCHAR mon[8];
    swprintf(mon, 8, L"%d", targetIdx);
    WritePrivateProfileStringW(L"AntiZoom", L"Monitor", mon, ini);
    SetEnvironmentVariableW(L"FAKEZOOM_INVISIBLE", L"1");

    WCHAR urlNoHome[256];
    swprintf(urlNoHome, 256, L"%ls --nohome", url);
    spawn(az, L"--tray", &azp);
    Sleep(1500);
    if (WaitForSingleObject(azp.hProcess, 0) == WAIT_OBJECT_0) { puts("AntiZoomTest не запустился"); return 3; }
    spawn(zoomExe, urlNoHome, &zp);
    HWND main = ctl(L"main");
    if (!main) { puts("поддельный Zoom не запустился"); kill_fakes(); TerminateProcess(azp.hProcess, 0); return 3; }
    Sleep(1000);

    puts("0. Окно предпросмотра (камера и микрофон) перед входом");
    PostMessageW(main, C_JOIN, 0, 0);
    HWND join = ctl(L"join");
    /* окно пользователя (невидимое, за пределами экрана) поверх всех обычных окон */
    WNDCLASSW rc = { .lpfnWndProc = DefWindowProcW, .lpszClassName = L"AzTestUserWnd", .hInstance = GetModuleHandleW(NULL) };
    RegisterClassW(&rc);
    HWND userWnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"AzTestUserWnd",
                                   L"", WS_POPUP, OFF, OFF, 300, 200, NULL, NULL, rc.hInstance, NULL);
    SetLayeredWindowAttributes(userWnd, 0, 0, LWA_ALPHA);
    ShowWindow(userWnd, SW_SHOWNOACTIVATE);
    SetWindowPos(userWnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    PostMessageW(join, C_PREVIEW, 0, 0);
    Sleep(1500);
    HWND pv = find_fake(L"VideoPreviewWndClass");
    RECT pr = { 0 };
    if (pv) GetWindowRect(pv, &pr);
    if (target) check(pv && MonitorFromWindow(pv, MONITOR_DEFAULTTONULL) == target, "предпросмотр перенесён на выбранный монитор");
    else puts("  [SKIP] один монитор: перенос на другой монитор не проверить");
    PostMessageW(join, C_CONNWND, 0, 0);
    Sleep(1500);
    HWND cn = find_fake(L"zCommonConnectingWndClass");
    if (target) check(cn && MonitorFromWindow(cn, MONITOR_DEFAULTTONULL) == target, "окно подключения перенесено на выбранный монитор");
    PostMessageW(join, C_CONNWND, 1, 0);
    Sleep(500);
    check(pv && pr.right - pr.left == PREVIEW_W && pr.bottom - pr.top == PREVIEW_H, "размер предпросмотра не изменён");
    check(pv && above(pv, userWnd), "предпросмотр поверх окон, а не спрятан за ними");
    check(pv && !(GetWindowLongPtrW(pv, GWL_EXSTYLE) & WS_EX_NOACTIVATE), "предпросмотр можно активировать");
    check(fake_alive() == 2, "Zoom работает, пока открыт предпросмотр");
    DestroyWindow(userWnd);

    puts("0a. Предпросмотр скрылся, Zoom показал главное окно, и тут же предпросмотр открыли снова");
    PostMessageW(join, C_PREVIEW_HIDE, 0, 0);
    PostMessageW(main, C_HOME_SHOW, 0, 0);   /* Zoom показывает главное окно, когда конференция закрыта */
    Sleep(2500);
    HWND hm = find_fake(L"ZPPTEnhanceLoginMainWindowClassEx");
    check(hm && !IsWindowVisible(hm), "главное окно Zoom спрятано");
    check(fake_alive() == 2, "Zoom не закрыт: процесс конференции жив, конец неясен");
    PostMessageW(join, C_PREVIEW, 0, 0);
    Sleep(1500);
    check(hm && !IsWindowVisible(hm), "главное окно Zoom не вылезло при повторном входе");

    puts("0a2. Предпросмотр закрыли, не войдя: Zoom закрывается сразу");
    ULONGLONG t0 = GetTickCount64();
    PostMessageW(join, C_PREVIEW_CANCEL, 0, 0);
    WaitForSingleObject(zp.hProcess, 15000);
    ULONGLONG took = GetTickCount64() - t0;
    printf("  закрыт через %llu мс\n", took);
    check(fake_alive() == 0 && took < 1500, "Zoom закрыт сразу после отмены предпросмотра (меньше 1,5 с)");
    CloseHandle(zp.hProcess); CloseHandle(zp.hThread);

    puts("0b. В предпросмотре нажали \"Войти\": зал ожидания появляется дольше задержки");
    spawn(zoomExe, urlNoHome, &zp);
    main = ctl(L"main");
    Sleep(1000);
    PostMessageW(main, C_JOIN, 0, 0);
    join = ctl(L"join");
    PostMessageW(join, C_PREVIEW, 0, 0);
    Sleep(1500);
    PostMessageW(join, C_PREVIEW_JOIN, 0, 0);
    Sleep((DELAY_SEC + 4) * 1000);
    check(fake_alive() == 2, "Zoom не закрыт между предпросмотром и залом ожидания");
    HWND wr = find_fake(L"zWaitingRoomWndClass");
    check(wr && IsWindowVisible(wr), "зал ожидания открылся");

    /* дальше окна снова за пределами экрана, монитор не меняется */
    kill_fakes();
    CloseHandle(zp.hProcess); CloseHandle(zp.hThread);
    spawn(az, L"--quit", NULL);
    WaitForSingleObject(azp.hProcess, 5000);
    CloseHandle(azp.hProcess); CloseHandle(azp.hThread);
    SetEnvironmentVariableW(L"FAKEZOOM_INVISIBLE", NULL);
    WritePrivateProfileStringW(L"AntiZoom", L"Monitor", L"0", ini);
    WritePrivateProfileStringW(L"AntiZoom", L"Closed", L"0", ini);
    spawn(az, L"--tray", &azp);
    Sleep(1500);
    spawn(zoomExe, url, &zp);
    main = ctl(L"main");
    Sleep(1000);

    puts("1. Зал ожидания");
    PostMessageW(main, C_JOIN, 0, 0);
    join = ctl(L"join");
    PostMessageW(join, C_WAITING, 0, 0);
    Sleep(3000);
    check(fake_alive() == 2, "Zoom работает, пока ждём в зале ожидания");

    puts("2. Впустили: процесс конференции перезапускается, подключение дольше задержки закрытия");
    PostMessageW(join, C_ADMIT, 0, 0);
    HWND conf = ctl(L"conf");
    check(conf != NULL, "новый процесс конференции поднялся");
    Sleep((DELAY_SEC + 4) * 1000);
    check(fake_alive() >= 2, "Zoom не закрыт, пока идёт подключение");
    HWND home = find_fake(L"ZPPTEnhanceLoginMainWindowClassEx");
    check(home && IsWindowVisible(home), "главное окно Zoom не осталось спрятанным");

    puts("3. Подключился: окно конференции появилось без события показа");
    PostMessageW(conf, C_CONNECTED, 0, 0);
    Sleep((DELAY_SEC + 2) * 1000);
    check(fake_alive() >= 2, "Zoom не закрыт во время конференции");

    puts("4. Демонстрация экрана (кнопка со стрелкой вверх): окно конференции скрыто");
    PostMessageW(conf, C_SHARE, 0, 0);
    Sleep((DELAY_SEC + 6) * 1000);
    check(fake_alive() >= 2, "Zoom не закрыт во время демонстрации экрана");
    check(count_procs(fakeDir, L"CptHost.exe") == 1, "процесс демонстрации экрана жив");
    PostMessageW(conf, C_UNSHARE, 0, 0);
    Sleep((DELAY_SEC + 2) * 1000);
    check(fake_alive() >= 2, "Zoom не закрыт после окончания демонстрации");

    puts("5. AntiZoom перезапущен посреди конференции (обновление, перезапуск)");
    spawn(az, L"--quit", NULL);
    WaitForSingleObject(azp.hProcess, 5000);
    CloseHandle(azp.hProcess); CloseHandle(azp.hThread);
    PostMessageW(conf, C_TOPMOST, 0, 0);
    Sleep(500);
    spawn(az, L"--tray", &azp);
    Sleep(3000);
    HWND cw = find_fake(L"ConfMultiTabContentWndClass");
    check(cw && (GetWindowLongPtrW(cw, GWL_EXSTYLE) & WS_EX_TOPMOST), "окно идущей конференции не тронуто");
    check(fake_alive() >= 2, "Zoom не закрыт после перезапуска AntiZoom");

    puts("6. Вышли из конференции кнопкой \"Покинуть\"");
    t0 = GetTickCount64();
    PostMessageW(conf, C_LEAVE_DIALOG, 0, 0);
    int closed = WaitForSingleObject(zp.hProcess, (DELAY_SEC + 8) * 1000) == WAIT_OBJECT_0;
    took = GetTickCount64() - t0 - 300;   /* 0,3 с окно подтверждения на экране */
    printf("  закрыт через %llu мс после подтверждения\n", took);
    check(closed && fake_alive() == 0, "Zoom закрыт после конференции");
    check(took < 1000, "Zoom закрыт сразу, без задержки (меньше 1 с)");
    check(GetPrivateProfileIntW(L"AntiZoom", L"Closed", 0, ini) == 1, "счётчик закрытий = 1");
    CloseHandle(zp.hProcess); CloseHandle(zp.hThread);

    puts("7. Пароль по расписанию");
    {
        static const WCHAR PASS[] = L"Тест 12-345";
        SYSTEMTIME st;
        GetLocalTime(&st);
        int nowm = st.wHour * 60 + st.wMinute;
        WCHAR enc[2048], val[2200];
        DATA_BLOB in = { (DWORD)(wcslen(PASS) * sizeof(WCHAR)), (BYTE *)PASS }, out = { 0 };
        DWORD el = ARRAYSIZE(enc);
        CryptProtectData(&in, L"AntiZoom", NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &out);
        CryptBinaryToStringW(out.pbData, out.cbData, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, enc, &el);
        LocalFree(out.pbData);
        swprintf(passFile, MAX_PATH, L"%ls\\passcode.txt", data);
        SetEnvironmentVariableW(L"FAKEZOOM_PASSFILE", passFile);
        for (int round = 0; round < 2; round++) {
            BOOL active = round == 1;
            /* неактивное правило: через 2-3 часа; активное: идёт сейчас */
            int from = active ? (nowm + 1440 - 60) % 1440 : (nowm + 120) % 1440;
            int to = active ? (nowm + 60) % 1440 : (nowm + 180) % 1440;
            swprintf(val, ARRAYSIZE(val), L"127,%d,%d,%ls", from, to, enc);
            WritePrivateProfileStringW(L"Schedule", L"s1", val, ini);
            DeleteFileW(passFile);
            spawn(az, L"--quit", NULL);
            WaitForSingleObject(azp.hProcess, 5000);
            CloseHandle(azp.hProcess); CloseHandle(azp.hThread);
            spawn(az, L"--tray", &azp);
            Sleep(1500);
            spawn(zoomExe, urlNoHome, &zp);
            main = ctl(L"main");
            Sleep(800);
            PostMessageW(main, C_JOIN, 0, 0);
            join = ctl(L"join");
            Sleep(300);
            PostMessageW(join, C_PASSCODE, 0, 0);
            WCHAR got[128] = L"";
            for (int i = 0; i < 30; i++) {
                Sleep(200);
                FILE *f = _wfopen(passFile, L"rb");
                if (!f) continue;
                size_t n = fread(got, sizeof(WCHAR), 127, f);
                got[n] = 0;
                fclose(f);
                break;
            }
            if (active) check(!wcscmp(got, PASS), "пароль введён в окно Zoom и отправлен (Enter)");
            else check(GetFileAttributesW(passFile) == INVALID_FILE_ATTRIBUTES, "вне расписания пароль не вводится");
            kill_fakes();
            CloseHandle(zp.hProcess); CloseHandle(zp.hThread);
            Sleep(500);
        }
        /* пароль не лежит открытым текстом ни в журнале, ни в настройках */
        int leaked = 0;
        const WCHAR *files[2] = { logp, ini };
        for (int k = 0; k < 2; k++) {
            FILE *f = _wfopen(files[k], L"rb");
            if (!f) continue;
            static char raw[1 << 20];
            size_t n = fread(raw, 1, sizeof raw - 4, f);
            fclose(f);
            raw[n] = raw[n + 1] = raw[n + 2] = 0;
            char u8[64];
            int ul = WideCharToMultiByte(CP_UTF8, 0, PASS, -1, u8, sizeof u8, NULL, NULL) - 1;
            for (size_t i = 0; i + ul <= n && !leaked; i++) if (!memcmp(raw + i, u8, ul)) leaked = 1;
            for (size_t i = 0; i + wcslen(PASS) * 2 <= n && !leaked; i++)
                if (!memcmp(raw + i, PASS, wcslen(PASS) * 2)) leaked = 1;
        }
        check(!leaked, "пароль не записан открытым текстом в журнал и настройки");
    }

    check(count_procs(NULL, L"Zoom.exe") >= realBefore, "настоящий Zoom не тронут");

    kill_fakes();
    spawn(az, L"--quit", NULL);
    if (WaitForSingleObject(azp.hProcess, 5000) != WAIT_OBJECT_0) TerminateProcess(azp.hProcess, 0);
    print_log(logp);
    printf("\nпровалов: %d\n", failures);
    return failures != 0;
}

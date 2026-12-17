/*
 * Микрофон и камера при входе в конференцию и запуск от администратора.
 *
 * Zoom берёт эти настройки из политик Windows (HKLM\SOFTWARE\Policies\Zoom\Zoom Meetings),
 * писать туда может только процесс с правами администратора. Поэтому в окне есть кнопка
 * "Запустить от администратора" (Windows один раз спрашивает разрешение) и галочка
 * "Всегда": тогда AntiZoom заводит задачу Планировщика с наивысшими правами, и любой
 * обычный запуск (в том числе автозапуск) передаёт работу этой задаче без вопросов Windows.
 */
#define WM_ELEVATE_DONE (WM_APP + 4)   /* wParam: код ShellExecuteEx (0 - запущено) */

#ifdef AZ_TEST
/* тестовая сборка не трогает настоящие политики Zoom */
#define JOIN_ROOT   HKEY_CURRENT_USER
#define JOIN_BASE   L"Software\\AntiZoomTest\\Zoom Meetings"
#define TASK_NAME   L"AntiZoomTest"
#else
#define JOIN_ROOT   HKEY_LOCAL_MACHINE
#define JOIN_BASE   L"SOFTWARE\\Policies\\Zoom\\Zoom Meetings"
#define TASK_NAME   L"AntiZoom"
#endif
#define JOIN_MUTE   L"MuteVoIPWhenJoinMeeting"
#define JOIN_NOCAM  L"TurnOffVideoCameraOnJoin"

/* В документации Zoom эти значения то в разделе Meetings, то в General - пишем в оба. */
static const WCHAR *const JOIN_KEYS[] = { JOIN_BASE L"\\Meetings", JOIN_BASE L"\\General" };

static BOOL  g_joinMic = TRUE, g_joinCam = TRUE;   /* включены ли при входе */
static BOOL  g_elevated;                           /* AntiZoom запущен от администратора */
static BOOL  g_alwaysAdmin;                        /* всегда запускается от администратора */
static BOOL  g_adminTick;                          /* галочка "Всегда" до перезапуска */
static BOOL  g_elevating;                          /* ждём разрешения Windows */
static WCHAR g_joinMsg[96];

static BOOL process_elevated(void)
{
    HANDLE t;
    TOKEN_ELEVATION e = { 0 };
    DWORD n;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) return FALSE;
    BOOL ok = GetTokenInformation(t, TokenElevation, &e, sizeof e, &n);
    CloseHandle(t);
    return ok && e.TokenIsElevated;
}

static int join_policy_get(const WCHAR *name)
{
    for (int i = 0; i < (int)ARRAYSIZE(JOIN_KEYS); i++) {
        DWORD v, sz = sizeof v;
        if (RegGetValueW(JOIN_ROOT, JOIN_KEYS[i], name, RRF_RT_REG_DWORD, NULL, &v, &sz) == ERROR_SUCCESS)
            return v != 0;
    }
    return -1;
}

static void join_read(void)
{
    g_joinMic = join_policy_get(JOIN_MUTE) != 1;
    g_joinCam = join_policy_get(JOIN_NOCAM) != 1;
}

static int join_policy_write(BOOL mic, BOOL cam)
{
    for (int i = 0; i < (int)ARRAYSIZE(JOIN_KEYS); i++) {
        HKEY k;
        LSTATUS e = RegCreateKeyExW(JOIN_ROOT, JOIN_KEYS[i], 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL);
        if (e != ERROR_SUCCESS) return (int)e;
        DWORD mute = !mic, nocam = !cam;
        e = RegSetValueExW(k, JOIN_MUTE, 0, REG_DWORD, (const BYTE *)&mute, sizeof mute);
        if (e == ERROR_SUCCESS)
            e = RegSetValueExW(k, JOIN_NOCAM, 0, REG_DWORD, (const BYTE *)&nocam, sizeof nocam);
        RegCloseKey(k);
        if (e != ERROR_SUCCESS) return (int)e;
    }
    return 0;
}

/* Микрофон или камера: пишем сразу, если есть права; без прав кнопки неактивны. */
static void join_toggle(BOOL camera)
{
    if (!g_elevated) return;
    BOOL mic = g_joinMic, cam = g_joinCam;
    if (camera) cam = !cam; else mic = !mic;
    int code = join_policy_write(mic, cam);
    join_read();
    if (code == 0) {
        wcscpy(g_joinMsg, L"Zoom возьмёт это при следующем входе");
        logf_(L"при входе в конференцию: микрофон %ls, камера %ls",
              g_joinMic ? L"включён" : L"выключен", g_joinCam ? L"включена" : L"выключена");
    } else {
        swprintf(g_joinMsg, ARRAYSIZE(g_joinMsg), L"Не удалось сохранить (код %d)", code);
        logf_(L"не удалось записать настройки входа: код %d", code);
    }
}

/* ---------- задача Планировщика "всегда от администратора" ---------- */

static DWORD run_hidden(WCHAR *cmdline)
{
    STARTUPINFOW si = { .cb = sizeof si, .dwFlags = STARTF_USESHOWWINDOW, .wShowWindow = SW_HIDE };
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(NULL, cmdline, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi))
        return GetLastError();
    DWORD code = ERROR_TIMEOUT;
    if (WaitForSingleObject(pi.hProcess, 15000) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return code;
}

static void xml_escape(const WCHAR *s, WCHAR *out, size_t n)
{
    size_t o = 0;
    for (; *s && o + 7 < n; s++) {
        const WCHAR *r = *s == L'&' ? L"&amp;" : *s == L'<' ? L"&lt;" : *s == L'>' ? L"&gt;" : NULL;
        if (r) { wcscpy(out + o, r); o += wcslen(r); }
        else out[o++] = *s;
    }
    out[o] = 0;
}

/* Создать или обновить задачу: без триггеров, только запуск по требованию, наивысшие права. */
static DWORD task_install(void)
{
    WCHAR exe[MAX_PATH], esc[MAX_PATH * 2], sid[192] = L"";
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    xml_escape(exe, esc, ARRAYSIZE(esc));
    HANDLE t;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) {
        BYTE buf[256];
        DWORD n;
        WCHAR *s;
        if (GetTokenInformation(t, TokenUser, buf, sizeof buf, &n) &&
            ConvertSidToStringSidW(((TOKEN_USER *)buf)->User.Sid, &s)) {
            wcsncpy(sid, s, ARRAYSIZE(sid) - 1);
            LocalFree(s);
        }
        CloseHandle(t);
    }
    if (!sid[0]) return ERROR_INVALID_SID;

    static WCHAR xml[4096];
    swprintf(xml, ARRAYSIZE(xml),
        L"\xFEFF<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n"
        L"<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\r\n"
        L"  <RegistrationInfo><Description>AntiZoom с правами администратора: запускается самим AntiZoom</Description></RegistrationInfo>\r\n"
        L"  <Principals><Principal id=\"Author\"><UserId>%ls</UserId><LogonType>InteractiveToken</LogonType>"
        L"<RunLevel>HighestAvailable</RunLevel></Principal></Principals>\r\n"
        L"  <Settings><MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>"
        L"<DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>"
        L"<StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>"
        L"<ExecutionTimeLimit>PT0S</ExecutionTimeLimit><Priority>5</Priority></Settings>\r\n"
        L"  <Actions Context=\"Author\"><Exec><Command>\"%ls\"</Command><Arguments>--tray</Arguments></Exec></Actions>\r\n"
        L"</Task>\r\n", sid, esc);
    WCHAR path[MAX_PATH], cmd[MAX_PATH * 2];
    GetTempPathW(MAX_PATH - 32, path);
    wcscat(path, TASK_NAME L"-task.xml");
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return GetLastError();
    DWORD wr;
    WriteFile(f, xml, (DWORD)(wcslen(xml) * sizeof(WCHAR)), &wr, NULL);
    CloseHandle(f);
    swprintf(cmd, ARRAYSIZE(cmd), L"schtasks.exe /Create /TN \"" TASK_NAME L"\" /XML \"%ls\" /F", path);
    DWORD code = run_hidden(cmd);
    DeleteFileW(path);
    return code;
}

static BOOL task_run(void)
{
    WCHAR cmd[] = L"schtasks.exe /Run /TN \"" TASK_NAME L"\"";
    return run_hidden(cmd) == 0;
}

static void task_remove(void)
{
    WCHAR cmd[] = L"schtasks.exe /Delete /TN \"" TASK_NAME L"\" /F";
    run_hidden(cmd);
}

/* Включить "всегда от администратора" (процесс уже с правами). */
static void admin_always_on(void)
{
    DWORD code = task_install();
    if (code == 0) {
        g_alwaysAdmin = TRUE;
        store_save_int(L"AlwaysAdmin", 1);
        logf_(L"AntiZoom теперь всегда запускается от администратора");
    } else {
        swprintf(g_joinMsg, ARRAYSIZE(g_joinMsg), L"Не удалось создать задачу (код %lu)", code);
        logf_(L"не удалось создать задачу Планировщика: код %lu", code);
    }
}

static DWORD WINAPI task_refresh_thread(LPVOID p)
{
    (void)p;
    DWORD code = task_install();
    if (code) logf_(L"не удалось обновить задачу Планировщика: код %lu", code);
    return 0;
}

/* ---------- перезапуск от администратора ---------- */

static DWORD WINAPI elevate_thread(LPVOID arg)
{
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    WCHAR exe[MAX_PATH];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    SHELLEXECUTEINFOW sei = { .cbSize = sizeof sei, .fMask = SEE_MASK_NOASYNC, .hwnd = g_ui,
                              .lpVerb = L"runas", .lpFile = exe,
                              .lpParameters = arg ? L"--elevate --always-admin" : L"--elevate",
                              .nShow = SW_SHOWNORMAL };
    DWORD code = ShellExecuteExW(&sei) ? 0 : GetLastError();
    CoUninitialize();
    PostMessageW(g_main, WM_ELEVATE_DONE, code, 0);
    return 0;
}

static void admin_restart(void)
{
    if (g_elevating) return;
    HANDLE t = CreateThread(NULL, 0, elevate_thread, (LPVOID)(INT_PTR)g_adminTick, 0, NULL);
    if (!t) return;
    CloseHandle(t);
    g_elevating = TRUE;
    g_joinMsg[0] = 0;
}

/* Возвращает TRUE, если копия с правами запущена и этой пора выйти. */
static BOOL admin_restart_done(DWORD code)
{
    g_elevating = FALSE;
    if (code == 0) {
        logf_(L"перезапуск от администратора");
        return TRUE;
    }
    wcscpy(g_joinMsg, code == ERROR_CANCELLED ? L"Windows не дала разрешения" : L"Не удалось запустить");
    return FALSE;
}

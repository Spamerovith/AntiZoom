/*
 * Микрофон и камера при входе в конференцию. Zoom берёт эти настройки
 * из политик Windows (HKLM\SOFTWARE\Policies\Zoom\Zoom Meetings), поэтому
 * запись идёт через копию AntiZoom с правами администратора: Windows один раз
 * спрашивает разрешение. Окно предпросмотра перед входом показывает микрофон
 * и камеру уже в том состоянии, что выбрано здесь.
 */
#define WM_JOIN_DONE (WM_APP + 4)   /* wParam: код завершения записи */

#ifdef AZ_TEST
/* тестовая сборка не трогает настоящие политики Zoom */
#define JOIN_ROOT   HKEY_CURRENT_USER
#define JOIN_BASE   L"Software\\AntiZoomTest\\Zoom Meetings"
#else
#define JOIN_ROOT   HKEY_LOCAL_MACHINE
#define JOIN_BASE   L"SOFTWARE\\Policies\\Zoom\\Zoom Meetings"
#endif
#define JOIN_MUTE   L"MuteVoIPWhenJoinMeeting"
#define JOIN_NOCAM  L"TurnOffVideoCameraOnJoin"

/* В документации Zoom эти значения то в разделе Meetings, то в General - пишем в оба. */
static const WCHAR *const JOIN_KEYS[] = { JOIN_BASE L"\\Meetings", JOIN_BASE L"\\General" };

static BOOL  g_joinMic = TRUE, g_joinCam = TRUE;   /* включены ли при входе */
static BOOL  g_joinBusy;                           /* ждём разрешения Windows */
static WCHAR g_joinMsg[96];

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

/* Выполняется в копии с правами администратора: AntiZoom.exe --join-policy <мик> <камера>. */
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

static DWORD WINAPI join_thread(LPVOID arg)
{
    int a = (int)(INT_PTR)arg;
    BOOL mic = a & 1, cam = (a >> 1) & 1;
#ifdef AZ_TEST
    DWORD code = (DWORD)join_policy_write(mic, cam);
#else
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    WCHAR exe[MAX_PATH], params[64];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    swprintf(params, 64, L"--join-policy %d %d", mic, cam);
    SHELLEXECUTEINFOW sei = { .cbSize = sizeof sei, .fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC,
                              .hwnd = g_ui, .lpVerb = L"runas", .lpFile = exe, .lpParameters = params,
                              .nShow = SW_HIDE };
    DWORD code;
    if (ShellExecuteExW(&sei) && sei.hProcess) {
        WaitForSingleObject(sei.hProcess, 30000);
        if (!GetExitCodeProcess(sei.hProcess, &code)) code = ERROR_GEN_FAILURE;
        CloseHandle(sei.hProcess);
    } else {
        code = GetLastError();
    }
    CoUninitialize();
#endif
    PostMessageW(g_main, WM_JOIN_DONE, code, 0);
    return 0;
}

static void join_toggle(BOOL camera)
{
    if (g_joinBusy) return;
    BOOL mic = g_joinMic, cam = g_joinCam;
    if (camera) cam = !cam; else mic = !mic;
    HANDLE t = CreateThread(NULL, 0, join_thread, (LPVOID)(INT_PTR)(mic | cam << 1), 0, NULL);
    if (!t) return;
    CloseHandle(t);
    g_joinBusy = TRUE;
    wcscpy(g_joinMsg, L"Жду разрешения Windows…");
}

static void join_done(DWORD code)
{
    g_joinBusy = FALSE;
    join_read();
    if (code == 0) {
        wcscpy(g_joinMsg, L"Zoom возьмёт это при следующем входе");
        logf_(L"при входе в конференцию: микрофон %ls, камера %ls",
              g_joinMic ? L"включён" : L"выключен", g_joinCam ? L"включена" : L"выключена");
    } else if (code == ERROR_CANCELLED) {
        wcscpy(g_joinMsg, L"Windows не дала разрешения");
    } else {
        swprintf(g_joinMsg, ARRAYSIZE(g_joinMsg), L"Не удалось сохранить (код %lu)", code);
        logf_(L"не удалось записать настройки входа: код %lu", code);
    }
}

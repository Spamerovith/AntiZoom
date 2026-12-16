/*
 * Настройки и счётчики. Лежат в %APPDATA%\AntiZoom\settings.ini - отдельно от exe,
 * поэтому обновление или перенос программы их не затрагивает.
 */
static struct {
    BOOL closeAfter;     /* закрывать Zoom после конференции */
    int  delaySec;       /* сколько ждать перед закрытием */
    BOOL checkUpdates;   /* проверять обновления при запуске */
    int  blocked;        /* сколько раз отбили Zoom */
    int  closed;         /* сколько раз закрыли Zoom после конференции */
} g_cfg;

static WCHAR g_dataDir[MAX_PATH], g_iniPath[MAX_PATH], g_logPath[MAX_PATH];

static void ui_refresh(void);

static void store_save_int(const WCHAR *key, int value)
{
    WCHAR s[16];
    swprintf(s, 16, L"%d", value);
    WritePrivateProfileStringW(L"AntiZoom", key, s, g_iniPath);
}

static int store_get_int(const WCHAR *key, int def)
{
    int v = (int)GetPrivateProfileIntW(L"AntiZoom", key, def, g_iniPath);
    return v < 0 ? def : v;
}

static void store_init(void)
{
    /* ANTIZOOM_DATA - только для тестов, чтобы не трогать настоящие данные */
    DWORD n = GetEnvironmentVariableW(L"ANTIZOOM_DATA", g_dataDir, MAX_PATH - 32);
    if (!n || n >= MAX_PATH - 32) {
        if (SHGetFolderPathW(NULL, CSIDL_APPDATA, NULL, 0, g_dataDir) != S_OK)
            GetTempPathW(MAX_PATH - 32, g_dataDir);
        wcscat(g_dataDir, L"\\AntiZoom");
    }
    CreateDirectoryW(g_dataDir, NULL);
    swprintf(g_iniPath, MAX_PATH, L"%ls\\settings.ini", g_dataDir);
    swprintf(g_logPath, MAX_PATH, L"%ls\\AntiZoom.log", g_dataDir);
    g_cfg.closeAfter   = store_get_int(L"CloseAfter", 1) != 0;
    g_cfg.delaySec     = store_get_int(L"DelaySec", 6);
    if (g_cfg.delaySec < 1 || g_cfg.delaySec > 600) g_cfg.delaySec = 6;
    g_cfg.checkUpdates = store_get_int(L"CheckUpdates", 1) != 0;
    g_cfg.blocked      = store_get_int(L"Blocked", 0);
    g_cfg.closed       = store_get_int(L"Closed", 0);
}

/* Одна попытка Zoom вылезти порождает несколько событий подряд - считаем её один раз. */
static void count_block(void)
{
    static ULONGLONG last;
    ULONGLONG now = GetTickCount64();
    BOOL fresh = !last || now - last > 2500;
    last = now;
    if (!fresh) return;
    store_save_int(L"Blocked", ++g_cfg.blocked);
    ui_refresh();
}

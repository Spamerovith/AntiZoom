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
    int  monitor;        /* монитор для конференции: 0 - не менять, 1 - основной, 2.. - слева направо */
    int  volume;         /* громкость Zoom 0..100; -1 - не трогать (ползунок ещё не двигали) */
} g_cfg;

static WCHAR g_dataDir[MAX_PATH], g_iniPath[MAX_PATH], g_logPath[MAX_PATH];

static void ui_refresh(void);

/*
 * История по дням для графика: раздел [History] в settings.ini, строки вида
 * 2026-12-17=3,1 (сколько раз отбили Zoom и сколько раз закрыли в этот день).
 * В памяти - последние HIST_DAYS дней, g_hist[HIST_DAYS - 1] - сегодня.
 */
#define HIST_DAYS 371           /* 53 недели */
#define HIST_KEEP 800           /* сколько дней хранить в файле */

static struct { int blocked, closed; } g_hist[HIST_DAYS];
static int  g_histDay;          /* номер сегодняшнего дня, к которому привязан g_hist */
static long g_histBefore;       /* сколько раз отбили Zoom до начала g_hist: для графика "итого" */

static int day_number(const SYSTEMTIME *t)
{
    FILETIME ft;
    SYSTEMTIME d = { .wYear = t->wYear, .wMonth = t->wMonth, .wDay = t->wDay };
    SystemTimeToFileTime(&d, &ft);
    return (int)((((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime) / 864000000000ULL);
}

static void day_date(int day, SYSTEMTIME *out)
{
    ULONGLONG v = (ULONGLONG)day * 864000000000ULL;
    FILETIME ft = { (DWORD)v, (DWORD)(v >> 32) };
    FileTimeToSystemTime(&ft, out);
}

static int today_number(void)
{
    SYSTEMTIME t;
    GetLocalTime(&t);
    return day_number(&t);
}

static void hist_load(void)
{
    static WCHAR buf[32768];
    memset(g_hist, 0, sizeof g_hist);
    g_histBefore = 0;
    g_histDay = today_number();
    DWORD n = GetPrivateProfileSectionW(L"History", buf, ARRAYSIZE(buf), g_iniPath);
    int lines = 0, old = 0;
    for (WCHAR *l = buf; n && *l; l += wcslen(l) + 1) {
        SYSTEMTIME t = { 0 };
        int y, m, d, b = 0, c = 0;
        if (swscanf(l, L"%d-%d-%d=%d,%d", &y, &m, &d, &b, &c) < 4) continue;
        t.wYear = (WORD)y; t.wMonth = (WORD)m; t.wDay = (WORD)d;
        int i = day_number(&t) - (g_histDay - (HIST_DAYS - 1));
        lines++;
        if (g_histDay - day_number(&t) > HIST_KEEP) old++;
        if (i >= HIST_DAYS) continue;
        if (i < 0) { g_histBefore += b; continue; }
        g_hist[i].blocked += b;
        g_hist[i].closed += c;
    }
    /* подчищаем записи старше HIST_KEEP дней, чтобы файл не рос годами */
    if (old > 0 && lines > old) {
        static WCHAR keep[32768];
        WCHAR *o = keep;
        for (WCHAR *l = buf; *l; l += wcslen(l) + 1) {
            SYSTEMTIME t = { 0 };
            int y, m, d, b = 0, c = 0;
            if (swscanf(l, L"%d-%d-%d=%d,%d", &y, &m, &d, &b, &c) < 4) continue;
            t.wYear = (WORD)y; t.wMonth = (WORD)m; t.wDay = (WORD)d;
            if (g_histDay - day_number(&t) > HIST_KEEP) continue;
            size_t len = wcslen(l) + 1;
            if (o + len + 1 >= keep + ARRAYSIZE(keep)) break;
            memcpy(o, l, len * sizeof(WCHAR));
            o += len;
        }
        *o = 0;
        WritePrivateProfileSectionW(L"History", keep, g_iniPath);
    }
}

/* Сдвинуть историю, если наступил новый день. */
static void hist_roll(void)
{
    int today = today_number(), shift = today - g_histDay;
    if (shift == 0) return;
    if (shift < 0 || shift >= HIST_DAYS) { hist_load(); return; }
    for (int i = 0; i < shift; i++) g_histBefore += g_hist[i].blocked;
    memmove(g_hist, g_hist + shift, sizeof g_hist[0] * (HIST_DAYS - shift));
    memset(g_hist + HIST_DAYS - shift, 0, sizeof g_hist[0] * shift);
    g_histDay = today;
}

static void hist_add(BOOL closed)
{
    hist_roll();
    int i = HIST_DAYS - 1;
    if (closed) g_hist[i].closed++; else g_hist[i].blocked++;
    SYSTEMTIME t;
    GetLocalTime(&t);
    WCHAR key[16], val[32];
    swprintf(key, 16, L"%04d-%02d-%02d", t.wYear, t.wMonth, t.wDay);
    swprintf(val, 32, L"%d,%d", g_hist[i].blocked, g_hist[i].closed);
    WritePrivateProfileStringW(L"History", key, val, g_iniPath);
}

static void hist_clear(void)
{
    WritePrivateProfileStringW(L"History", NULL, NULL, g_iniPath);
    memset(g_hist, 0, sizeof g_hist);
    g_histBefore = 0;
    g_histDay = today_number();
}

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
#ifdef AZ_TEST
        wcscat(g_dataDir, L"\\AntiZoomTest");   /* тестовая сборка не трогает настоящие данные */
#else
        wcscat(g_dataDir, L"\\AntiZoom");
#endif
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
    g_cfg.monitor      = store_get_int(L"Monitor", 0);
    g_cfg.volume       = store_get_int(L"ZoomVolume", -1);
    if (g_cfg.volume > 100) g_cfg.volume = 100;
    hist_load();
}

#define AZ_MAX_MONITORS 5

struct mon_list { HMONITOR h[AZ_MAX_MONITORS]; int n; };

static BOOL CALLBACK mon_add(HMONITOR m, HDC dc, LPRECT r, LPARAM lp)
{
    (void)dc; (void)r;
    struct mon_list *l = (struct mon_list *)lp;
    if (l->n < AZ_MAX_MONITORS) l->h[l->n++] = m;
    return TRUE;
}

/* Подключённые мониторы: первым основной, остальные слева направо. */
static struct mon_list monitors_get(void)
{
    struct mon_list l = { .n = 0 };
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

/* NULL, если выбрано "не менять" или такой монитор сейчас не подключён. */
static HMONITOR monitor_at(int choice)
{
    if (choice < 1) return NULL;
    struct mon_list l = monitors_get();
    return choice <= l.n ? l.h[choice - 1] : NULL;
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
    hist_add(FALSE);
    ui_refresh();
}

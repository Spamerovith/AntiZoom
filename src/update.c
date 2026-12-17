/*
 * Обновление через GitHub Releases. Проверка и загрузка идут в фоновом потоке;
 * скачанный exe принимается только если его SHA-256 совпал с тем, что отдаёт GitHub.
 */
#ifndef APP_VERSION
#define APP_VERSION "1.4.0"
#endif
#define REPO_PATH  "Spamerovith/AntiZoom"
#define WIDEN2(x)  L##x
#define WIDEN(x)   WIDEN2(x)

enum { UPD_IDLE, UPD_CHECKING, UPD_NONE, UPD_AVAILABLE, UPD_DOWNLOADING,
       UPD_CHECK_FAILED, UPD_INSTALL_FAILED, UPD_READY };

#define WM_UPDATE (WM_APP + 2)   /* wParam: новое состояние */

static volatile LONG g_upd = UPD_IDLE;
static WCHAR g_newVersion[32];
static char  g_newTag[32], g_newSha[65];
static WCHAR g_installedPath[MAX_PATH];
static const WCHAR *g_updError = L"";   /* причина для окна, подробности - в журнале */

/* GET по https. Возвращает буфер (освободить free) или NULL. */
static char *http_get(const WCHAR *host, const WCHAR *path, DWORD maxLen, DWORD *outLen)
{
    char *buf = NULL;
    DWORD len = 0;
    HINTERNET s = WinHttpOpen(L"AntiZoom", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, NULL, NULL, 0);
    HINTERNET c = s ? WinHttpConnect(s, host, INTERNET_DEFAULT_HTTPS_PORT, 0) : NULL;
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", path, NULL, NULL, NULL, WINHTTP_FLAG_SECURE) : NULL;
    if (r) {
        WinHttpSetTimeouts(r, 10000, 10000, 15000, 30000);
        DWORD status = 0, sz = sizeof status;
        if (WinHttpSendRequest(r, NULL, 0, NULL, 0, 0, 0) && WinHttpReceiveResponse(r, NULL) &&
            WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL,
                                &status, &sz, NULL) && status == 200) {
            DWORD cap = 64 * 1024;
            buf = malloc(cap + 1);
            while (buf) {
                if (len == cap) {
                    if (cap >= maxLen) { free(buf); buf = NULL; break; }
                    cap *= 2;
                    char *nb = realloc(buf, cap + 1);
                    if (!nb) { free(buf); buf = NULL; break; }
                    buf = nb;
                }
                DWORD got = 0;
                if (!WinHttpReadData(r, buf + len, cap - len, &got)) { free(buf); buf = NULL; break; }
                if (!got) break;
                len += got;
            }
        } else {
            logf_(L"сеть: %ls, код ответа %lu, ошибка %lu", host, status, status ? 0 : GetLastError());
        }
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    if (s) WinHttpCloseHandle(s);
    if (buf) { buf[len] = 0; if (outLen) *outLen = len; }
    return buf;
}

/* Значение строкового поля "key":"..." начиная с позиции from. */
static BOOL json_str(const char *from, const char *key, char *out, size_t cap)
{
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *p = from ? strstr(from, pat) : NULL;
    if (!p) return FALSE;
    p += strlen(pat);
    while (*p == ' ' || *p == ':') p++;
    if (*p++ != '"') return FALSE;
    size_t n = 0;
    while (*p && *p != '"' && n + 1 < cap) out[n++] = *p++;
    out[n] = 0;
    return *p == '"';
}

static void version_parse(const char *s, int v[3])
{
    v[0] = v[1] = v[2] = 0;
    if (*s == 'v' || *s == 'V') s++;
    sscanf(s, "%d.%d.%d", &v[0], &v[1], &v[2]);
}

static int check_once(void)
{
    char *json = (char *)http_get(L"api.github.com", WIDEN("/repos/" REPO_PATH "/releases/latest"),
                                  2 * 1024 * 1024, NULL);
    if (!json) return UPD_CHECK_FAILED;
    int result = UPD_CHECK_FAILED;
    char tag[32], digest[80];
    if (json_str(json, "tag_name", tag, sizeof tag) &&
        strspn(tag, "vV0123456789.") == strlen(tag)) {
        int a[3], b[3];
        version_parse(tag, a);
        version_parse(APP_VERSION, b);
        int cmp = 0;
        for (int i = 0; i < 3 && !cmp; i++) cmp = a[i] - b[i];
        if (cmp <= 0) {
            result = UPD_NONE;
        } else {
            logf_(L"найден релиз %hs", tag);
            const char *asset = strstr(json, "\"AntiZoom.exe\"");
            if (asset && json_str(asset, "digest", digest, sizeof digest) &&
                !strncmp(digest, "sha256:", 7) && strlen(digest) == 71) {
                strcpy(g_newSha, digest + 7);
                strcpy(g_newTag, tag);
                const char *t = tag + (*tag == 'v' || *tag == 'V');
                MultiByteToWideChar(CP_UTF8, 0, t, -1, g_newVersion, 32);
                result = UPD_AVAILABLE;
            }
        }
    }
    free(json);
    return result;
}

static DWORD WINAPI check_thread(LPVOID atStartup)
{
    int result = check_once();
    /* сразу после входа в Windows сети может ещё не быть */
    for (int i = 0; atStartup && result == UPD_CHECK_FAILED && i < 3; i++) {
        Sleep(30000);
        result = check_once();
    }
    PostMessageW(g_main, WM_UPDATE, result, (LPARAM)(atStartup != NULL));
    return 0;
}

static void update_check(BOOL atStartup)
{
    if (g_upd == UPD_CHECKING || g_upd == UPD_DOWNLOADING || g_upd == UPD_READY) return;
    g_upd = UPD_CHECKING;
    HANDLE t = CreateThread(NULL, 0, check_thread, atStartup ? (LPVOID)1 : NULL, 0, NULL);
    if (t) CloseHandle(t); else g_upd = UPD_CHECK_FAILED;
    ui_refresh();
}

static BOOL sha256_matches(const void *data, DWORD len, const char *hex)
{
    BCRYPT_ALG_HANDLE alg;
    UCHAR h[32];
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0)) return FALSE;
    NTSTATUS st = BCryptHash(alg, NULL, 0, (PUCHAR)data, len, h, 32);
    BCryptCloseAlgorithmProvider(alg, 0);
    if (st) return FALSE;
    char got[65];
    for (int i = 0; i < 32; i++) sprintf(got + i * 2, "%02x", h[i]);
    return !_stricmp(got, hex);
}

/* Положить скачанный файл на место exe. Работающий exe нельзя перезаписать, но можно переименовать. */
static BOOL place_exe(const WCHAR *exe, const void *data, DWORD len)
{
    WCHAR fresh[MAX_PATH + 8], old[MAX_PATH + 8];
    swprintf(fresh, MAX_PATH + 8, L"%ls.new", exe);
    swprintf(old, MAX_PATH + 8, L"%ls.old", exe);
    HANDLE f = CreateFileW(fresh, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        logf_(L"обновление: нельзя создать %ls (ошибка %lu)", fresh, GetLastError());
        return FALSE;
    }
    DWORD wr = 0;
    BOOL ok = WriteFile(f, data, len, &wr, NULL) && wr == len;
    CloseHandle(f);
    if (!ok) {
        logf_(L"обновление: не удалось записать %ls (ошибка %lu)", fresh, GetLastError());
        DeleteFileW(fresh);
        return FALSE;
    }
    BOOL existed = GetFileAttributesW(exe) != INVALID_FILE_ATTRIBUTES;
    if (existed && !MoveFileExW(exe, old, MOVEFILE_REPLACE_EXISTING)) {
        logf_(L"обновление: не удалось переименовать %ls (ошибка %lu)", exe, GetLastError());
        DeleteFileW(fresh);
        return FALSE;
    }
    if (!MoveFileExW(fresh, exe, 0)) {
        logf_(L"обновление: не удалось подставить новый exe (ошибка %lu)", GetLastError());
        if (existed) MoveFileExW(old, exe, 0);
        DeleteFileW(fresh);
        return FALSE;
    }
    wcscpy(g_installedPath, exe);
    return TRUE;
}

/* Запасное место, если рядом с exe писать нельзя (Program Files, защищённые папки). */
static BOOL fallback_path(WCHAR *out)
{
    WCHAR dir[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"ANTIZOOM_INSTALL_DIR", dir, MAX_PATH - 16); /* для тестов */
    if (!n || n >= MAX_PATH - 16) {
        if (SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, dir) != S_OK || wcslen(dir) > MAX_PATH - 40)
            return FALSE;
        wcscat(dir, L"\\Programs\\AntiZoom");
    }
    SHCreateDirectoryExW(NULL, dir, NULL);
    swprintf(out, MAX_PATH, L"%ls\\AntiZoom.exe", dir);
    return TRUE;
}

static BOOL install_once(void)
{
    char path8[160];
    WCHAR path[160], exe[MAX_PATH], other[MAX_PATH];
    snprintf(path8, sizeof path8, "/" REPO_PATH "/releases/download/%s/AntiZoom.exe", g_newTag);
    MultiByteToWideChar(CP_UTF8, 0, path8, -1, path, 160);

    DWORD len = 0;
    char *data = NULL;
    for (int i = 0; i < 3 && !data; i++) {
        if (i) Sleep(2000);
        data = http_get(L"github.com", path, 64 * 1024 * 1024, &len);
    }
    if (!data) {
        g_updError = L"файл не скачивается";
        return FALSE;
    }
    if (len < 1024 || data[0] != 'M' || data[1] != 'Z' || !sha256_matches(data, len, g_newSha)) {
        logf_(L"обновление: контрольная сумма не совпала (получено %lu байт)", len);
        g_updError = L"файл скачался повреждённым";
        free(data);
        return FALSE;
    }

    GetModuleFileNameW(NULL, exe, MAX_PATH);
    BOOL ok = place_exe(exe, data, len);
    if (!ok && fallback_path(other) && _wcsicmp(other, exe)) {
        ok = place_exe(other, data, len);
        if (ok) logf_(L"обновление: новая версия установлена в %ls", other);
    }
    free(data);
    if (!ok) g_updError = L"нет доступа к файлам";
    return ok;
}

static DWORD WINAPI install_thread(LPVOID unused)
{
    (void)unused;
    PostMessageW(g_main, WM_UPDATE, install_once() ? UPD_READY : UPD_INSTALL_FAILED, 0);
    return 0;
}

static void update_install(void)
{
    if (g_upd != UPD_AVAILABLE && g_upd != UPD_INSTALL_FAILED) return;
    g_upd = UPD_DOWNLOADING;
    HANDLE t = CreateThread(NULL, 0, install_thread, NULL, 0, NULL);
    if (t) CloseHandle(t); else g_upd = UPD_INSTALL_FAILED;
    ui_refresh();
}

/* Запустить уже подменённый exe; он дождётся, пока мы выйдем. */
static BOOL update_relaunch(void)
{
    const WCHAR *exe = g_installedPath;
    WCHAR cmd[MAX_PATH + 32];
    swprintf(cmd, MAX_PATH + 32, L"\"%ls\" --updated", exe);
    STARTUPINFOW si = { .cb = sizeof si };
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        logf_(L"обновление: новая версия не запустилась (ошибка %lu)", GetLastError());
        g_updError = L"новая версия не запустилась";
        return FALSE;
    }
    AllowSetForegroundWindow(pi.dwProcessId);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return TRUE;
}

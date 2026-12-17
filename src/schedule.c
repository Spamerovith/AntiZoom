/*
 * Пароли по расписанию: "с 09:00 до 10:30 по будням при входе вводить такой-то пароль".
 *
 * Поле пароля в Zoom рисуется самим Zoom (DuiLib), отдельного окна у него нет. Но Zoom
 * поддерживает специальные возможности (MSAA) для экранных дикторов, и там поле пароля
 * видно как защищённое текстовое поле. Пока действует правило, AntiZoom ищет такое поле
 * в окнах входа в конференцию, ставит в него фокус и вписывает пароль сообщениями WM_CHAR
 * прямо в окно Zoom: клавиатура не нажимается, в другую программу пароль попасть не может.
 * Главное окно Zoom (там вход в аккаунт со своим паролем) не трогаем.
 *
 * Пароли хранятся в settings.ini зашифрованными DPAPI (расшифровать может только эта
 * учётная запись Windows на этом компьютере) и никогда не пишутся в журнал.
 */
#define SCHED_MAX  8
#define PASS_MAX   64

typedef struct {
    BYTE  days;              /* бит 0 - понедельник ... бит 6 - воскресенье */
    WORD  from, to;          /* минуты от полуночи; from > to - через полночь, from == to - весь день */
    WCHAR pass[PASS_MAX + 1];
} Sched;

static Sched g_sched[SCHED_MAX];
static int   g_nSched;

static const WCHAR *const DAY_SHORT[7] = { L"Пн", L"Вт", L"Ср", L"Чт", L"Пт", L"Сб", L"Вс" };

/* ---------- хранение ---------- */

static BOOL pass_encrypt(const WCHAR *p, WCHAR *out, DWORD n)
{
    DATA_BLOB in = { (DWORD)(wcslen(p) * sizeof(WCHAR)), (BYTE *)p }, enc = { 0 };
    if (!CryptProtectData(&in, L"AntiZoom", NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &enc)) return FALSE;
    BOOL ok = CryptBinaryToStringW(enc.pbData, enc.cbData, CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, out, &n);
    LocalFree(enc.pbData);
    return ok;
}

static BOOL pass_decrypt(const WCHAR *b64, WCHAR *out, size_t n)
{
    BYTE raw[1024];
    DWORD len = sizeof raw;
    if (!CryptStringToBinaryW(b64, 0, CRYPT_STRING_BASE64, raw, &len, NULL, NULL)) return FALSE;
    DATA_BLOB in = { len, raw }, dec = { 0 };
    if (!CryptUnprotectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &dec)) return FALSE;
    size_t chars = dec.cbData / sizeof(WCHAR);
    BOOL ok = chars < n;
    if (ok) { memcpy(out, dec.pbData, chars * sizeof(WCHAR)); out[chars] = 0; }
    SecureZeroMemory(dec.pbData, dec.cbData);
    LocalFree(dec.pbData);
    return ok;
}

static void sched_load(void)
{
    g_nSched = 0;
    for (int i = 0; i < SCHED_MAX; i++) {
        WCHAR key[8], val[1400];
        swprintf(key, 8, L"s%d", i + 1);
        if (!GetPrivateProfileStringW(L"Schedule", key, L"", val, ARRAYSIZE(val), g_iniPath)) continue;
        int days, from, to, used = 0;
        if (swscanf(val, L"%d,%d,%d,%n", &days, &from, &to, &used) < 3 || !used) continue;
        Sched *e = &g_sched[g_nSched];
        if (days < 1 || days > 127 || from < 0 || from >= 1440 || to < 0 || to >= 1440) continue;
        if (!pass_decrypt(val + used, e->pass, ARRAYSIZE(e->pass))) {
            logf_(L"правило расписания %d не расшифровано (другая учётная запись или компьютер)", i + 1);
            continue;
        }
        e->days = (BYTE)days; e->from = (WORD)from; e->to = (WORD)to;
        g_nSched++;
    }
}

static void sched_save(void)
{
    WritePrivateProfileStringW(L"Schedule", NULL, NULL, g_iniPath);
    for (int i = 0; i < g_nSched; i++) {
        WCHAR key[8], enc[1200], val[1300];
        if (!pass_encrypt(g_sched[i].pass, enc, ARRAYSIZE(enc))) continue;
        swprintf(key, 8, L"s%d", i + 1);
        swprintf(val, ARRAYSIZE(val), L"%d,%d,%d,%ls", g_sched[i].days, g_sched[i].from, g_sched[i].to, enc);
        WritePrivateProfileStringW(L"Schedule", key, val, g_iniPath);
    }
}

/* Правило, действующее сейчас, или -1. */
static int sched_active(void)
{
    SYSTEMTIME t;
    GetLocalTime(&t);
    int dow = (t.wDayOfWeek + 6) % 7, prev = (dow + 6) % 7, m = t.wHour * 60 + t.wMinute;
    for (int i = 0; i < g_nSched; i++) {
        const Sched *e = &g_sched[i];
        BOOL today = (e->days >> dow) & 1, yest = (e->days >> prev) & 1;
        if (e->from < e->to ? today && m >= e->from && m < e->to
          : e->from > e->to ? (today && m >= e->from) || (yest && m < e->to)
          : today)
            return i;
    }
    return -1;
}

static void sched_days_text(BYTE d, WCHAR *out, size_t n)
{
    if (d == 127) { wcscpy(out, L"Каждый день"); return; }
    if (d == 31)  { wcscpy(out, L"Пн–Пт"); return; }
    if (d == 96)  { wcscpy(out, L"Сб, Вс"); return; }
    out[0] = 0;
    for (int i = 0; i < 7; i++)
        if ((d >> i) & 1) {
            if (out[0]) wcsncat(out, L", ", n - wcslen(out) - 1);
            wcsncat(out, DAY_SHORT[i], n - wcslen(out) - 1);
        }
}

static void sched_time_text(const Sched *e, WCHAR *out, size_t n)
{
    if (e->from == e->to) swprintf(out, n, L"весь день");
    else swprintf(out, n, L"%02d:%02d–%02d:%02d", e->from / 60, e->from % 60, e->to / 60, e->to % 60);
}

/* ---------- ввод пароля в Zoom ---------- */

typedef struct {
    HWND  h;
    WCHAR pass[PASS_MAX + 1];
    WCHAR label[32];
    WCHAR cls[64];
} Probe;

static volatile HWND g_probing[8];   /* окна, которые сейчас осматривает поток */
static volatile HWND g_entered[16];  /* окна, куда пароль уже введён: второй раз не вводим */
static volatile LONG g_enteredPos;

static BOOL hwnd_in(volatile HWND *list, int n, HWND h)
{
    for (int i = 0; i < n; i++) if (list[i] == h) return TRUE;
    return FALSE;
}

/* Видимое защищённое (парольное) текстовое поле, доступное для ввода. */
static BOOL acc_is_password(IAccessible *a, VARIANT v)
{
    VARIANT role, state;
    VariantInit(&role);
    VariantInit(&state);
    BOOL ok = SUCCEEDED(IAccessible_get_accRole(a, v, &role)) && role.vt == VT_I4 && role.lVal == ROLE_SYSTEM_TEXT &&
              SUCCEEDED(IAccessible_get_accState(a, v, &state)) && state.vt == VT_I4 &&
              (state.lVal & STATE_SYSTEM_PROTECTED) &&
              !(state.lVal & (STATE_SYSTEM_INVISIBLE | STATE_SYSTEM_UNAVAILABLE | STATE_SYSTEM_READONLY));
    VariantClear(&role);
    VariantClear(&state);
    if (!ok) return FALSE;
    long x, y, w = 0, h = 0;
    return SUCCEEDED(IAccessible_accLocation(a, &x, &y, &w, &h, v)) && w > 0 && h > 0;
}

static BOOL acc_find_password(IAccessible *a, IAccessible **out, VARIANT *child, int depth, int *budget)
{
    VARIANT self;
    self.vt = VT_I4;
    self.lVal = CHILDID_SELF;
    if (acc_is_password(a, self)) { IAccessible_AddRef(a); *out = a; *child = self; return TRUE; }
    long n = 0;
    if (depth > 12 || FAILED(IAccessible_get_accChildCount(a, &n)) || n <= 0) return FALSE;
    if (n > 256) n = 256;
    VARIANT *kids = calloc((size_t)n, sizeof(VARIANT));
    if (!kids) return FALSE;
    long got = 0;
    BOOL found = FALSE;
    if (SUCCEEDED(AccessibleChildren(a, 0, n, kids, &got))) {
        for (long i = 0; i < got && !found && --*budget > 0; i++) {
            if (kids[i].vt == VT_DISPATCH && kids[i].pdispVal) {
                IAccessible *c = NULL;
                if (SUCCEEDED(IDispatch_QueryInterface(kids[i].pdispVal, &IID_IAccessible, (void **)&c)) && c) {
                    found = acc_find_password(c, out, child, depth + 1, budget);
                    IAccessible_Release(c);
                }
            } else if (kids[i].vt == VT_I4 && acc_is_password(a, kids[i])) {
                IAccessible_AddRef(a);
                *out = a;
                *child = kids[i];
                found = TRUE;
            }
        }
        for (long i = 0; i < got; i++) VariantClear(&kids[i]);
    }
    free(kids);
    return found;
}

static void remember(volatile HWND *list, int n, HWND h, BOOL add)
{
    for (int i = 0; i < n; i++)
        if (add ? !list[i] : list[i] == h) {
            InterlockedExchangePointer((PVOID volatile *)&list[i], add ? h : NULL);
            return;
        }
}

static DWORD WINAPI probe_thread(LPVOID arg)
{
    Probe *p = arg;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    /* панель пароля появляется в окне входа не сразу, а когда Zoom спросит сервер */
    for (int t = 0; t < 120 && IsWindow(p->h) && IsWindowVisible(p->h); t++) {
        IAccessible *acc = NULL, *field = NULL;
        VARIANT child;
        int budget = 600;
        BOOL found = FALSE;
        if (SUCCEEDED(AccessibleObjectFromWindow(p->h, (DWORD)OBJID_CLIENT, &IID_IAccessible, (void **)&acc)) && acc) {
            found = acc_find_password(acc, &field, &child, 0, &budget);
            IAccessible_Release(acc);
        }
        if (found) {
            HWND target = NULL;
            IAccessible_accSelect(field, SELFLAG_TAKEFOCUS, child);
            if (FAILED(WindowFromAccessibleObject(field, &target)) || !target) target = p->h;
            IAccessible_Release(field);
            /* только сообщения окну Zoom: SendInput мог бы попасть в другую программу */
            for (const WCHAR *c = p->pass; *c; c++) PostMessageW(target, WM_CHAR, *c, 1);
            Sleep(120);
            PostMessageW(target, WM_KEYDOWN, VK_RETURN, 0x001C0001);
            PostMessageW(target, WM_KEYUP, VK_RETURN, 0xC01C0001);
            int slot = (int)(InterlockedIncrement(&g_enteredPos) % ARRAYSIZE(g_entered));
            InterlockedExchangePointer((PVOID volatile *)&g_entered[slot], p->h);
            logf_(L"пароль по расписанию (%ls) введён в окно Zoom [%ls]", p->label, p->cls);
            break;
        }
        Sleep(500);
    }
    remember(g_probing, ARRAYSIZE(g_probing), p->h, FALSE);
    SecureZeroMemory(p->pass, sizeof p->pass);
    free(p);
    CoUninitialize();
    return 0;
}

/* Окна, где Zoom спрашивает пароль конференции. */
static const WCHAR *const JOIN_CLASSES[] = {
    L"zWaitingMeetingIDWndClass", L"VideoPreviewWndClass", L"zWaitingRoomWndClass",
    L"zCommonConnectingWndClass", L"zConnectingWndClass", L"ZPConnectingWnd", NULL };

/* Показано окно Zoom: если сейчас действует правило, ищем в нём поле пароля. */
static void passcode_watch(HWND h, const WCHAR *cls)
{
    if (!g_nSched || class_in(cls, HOME_CLASSES) || class_in(cls, NOISE_CLASSES)) return;
    int i = sched_active();
    if (i < 0) return;
    if (hwnd_in(g_probing, ARRAYSIZE(g_probing), h) || hwnd_in(g_entered, ARRAYSIZE(g_entered), h)) return;
    if (!class_in(cls, JOIN_CLASSES)) {
        /* неизвестное окно - только из процесса конференции, не из главного процесса Zoom
           (там вход в аккаунт со своим паролем) */
        MeetScan s = { .alive = FALSE };
        EnumWindows(find_home_pids, (LPARAM)&s);
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        for (int k = 0; k < s.nHome; k++) if (s.home[k] == pid) return;
        RECT r;
        if (!GetWindowRect(h, &r) || r.right - r.left < 120 || r.bottom - r.top < 80) return;
    }
    Probe *p = calloc(1, sizeof *p);
    if (!p) return;
    p->h = h;
    wcscpy(p->pass, g_sched[i].pass);
    sched_time_text(&g_sched[i], p->label, ARRAYSIZE(p->label));
    wcsncpy(p->cls, cls, ARRAYSIZE(p->cls) - 1);
    remember(g_probing, ARRAYSIZE(g_probing), h, TRUE);
    HANDLE t = CreateThread(NULL, 0, probe_thread, p, 0, NULL);
    if (t) CloseHandle(t);
    else {
        remember(g_probing, ARRAYSIZE(g_probing), h, FALSE);
        SecureZeroMemory(p, sizeof *p);
        free(p);
    }
}

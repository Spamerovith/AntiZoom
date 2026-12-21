/*
 * Громкость Zoom: та же громкость приложения, что в микшере громкости Windows
 * (сеансы звука процессов из папки Zoom на всех устройствах вывода).
 * Ползунок меняет её сразу; во время конференции новые сеансы Zoom (вход, перезапуск
 * процесса конференции) получают выбранную громкость в течение полсекунды.
 * Пока ползунок не трогали (ZoomVolume нет в настройках), громкость Zoom не меняется.
 */
#include <mmdeviceapi.h>
#include <audiopolicy.h>

static const GUID AZ_CLSID_MMDeviceEnumerator = { 0xBCDE0395, 0xE52F, 0x467C, { 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E } };
static const GUID AZ_IID_IMMDeviceEnumerator  = { 0xA95664D2, 0x9614, 0x4F35, { 0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6 } };
static const GUID AZ_IID_IAudioSessionManager2 = { 0x77AA99A0, 0x1BD6, 0x484F, { 0x8B, 0xC7, 0x2C, 0x65, 0x4C, 0x9A, 0x9B, 0x6F } };
static const GUID AZ_IID_IAudioSessionControl2 = { 0xBFB7FF88, 0x7239, 0x4FC9, { 0x8F, 0xA2, 0x07, 0xC9, 0x50, 0xBE, 0x9C, 0x6D } };
static const GUID AZ_IID_ISimpleAudioVolume    = { 0x87CE5498, 0x68D6, 0x44E5, { 0x92, 0x15, 0x6D, 0xA4, 0x7E, 0xF8, 0x83, 0xD8 } };

static DWORD     g_volSeen[64];   /* сеансы, которым громкость уже выставлена (хэш идентификатора) */
static int       g_nVolSeen;

static DWORD vol_hash(const WCHAR *s)
{
    DWORD h = 2166136261u;
    for (; *s; s++) h = (h ^ *s) * 16777619u;
    return h ? h : 1;
}

static BOOL vol_seen(DWORD h)
{
    for (int i = 0; i < g_nVolSeen; i++)
        if (g_volSeen[i] == h) return TRUE;
    return FALSE;
}

static void vol_remember(DWORD h)
{
    if (vol_seen(h)) return;
    if (g_nVolSeen == (int)ARRAYSIZE(g_volSeen)) {
        memmove(g_volSeen, g_volSeen + 1, sizeof g_volSeen - sizeof g_volSeen[0]);
        g_nVolSeen--;
    }
    g_volSeen[g_nVolSeen++] = h;
}

/* all = TRUE: всем сеансам Zoom (ползунок сдвинули); FALSE: только новым. Возвращает число сеансов Zoom. */
static int vol_apply(BOOL all)
{
    if (g_cfg.volume < 0) return 0;
    IMMDeviceEnumerator *en = NULL;
    if (FAILED(CoCreateInstance(&AZ_CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &AZ_IID_IMMDeviceEnumerator, (void **)&en)))
        return 0;
    int found = 0, set = 0;
    IMMDeviceCollection *devs = NULL;
    UINT nd = 0;
    if (SUCCEEDED(IMMDeviceEnumerator_EnumAudioEndpoints(en, eRender, DEVICE_STATE_ACTIVE, &devs)))
        IMMDeviceCollection_GetCount(devs, &nd);
    for (UINT d = 0; d < nd; d++) {
        IMMDevice *dev = NULL;
        IAudioSessionManager2 *mgr = NULL;
        IAudioSessionEnumerator *se = NULL;
        int ns = 0;
        if (FAILED(IMMDeviceCollection_Item(devs, d, &dev))) continue;
        if (SUCCEEDED(IMMDevice_Activate(dev, &AZ_IID_IAudioSessionManager2, CLSCTX_ALL, NULL, (void **)&mgr)) &&
            SUCCEEDED(IAudioSessionManager2_GetSessionEnumerator(mgr, &se)))
            IAudioSessionEnumerator_GetCount(se, &ns);
        for (int i = 0; i < ns; i++) {
            IAudioSessionControl *c = NULL;
            IAudioSessionControl2 *c2 = NULL;
            if (FAILED(IAudioSessionEnumerator_GetSession(se, i, &c))) continue;
            DWORD pid = 0;
            WCHAR path[MAX_PATH];
            /* S_OK, а не AUDCLNT_S_NO_SINGLE_PROCESS: сеанс одного процесса */
            if (SUCCEEDED(IAudioSessionControl_QueryInterface(c, &AZ_IID_IAudioSessionControl2, (void **)&c2)) &&
                IAudioSessionControl2_GetProcessId(c2, &pid) == S_OK && pid && pid_path(pid, path) && path_is_zoom(path)) {
                found++;
                WCHAR *id = NULL;
                DWORD key = 0;
                if (SUCCEEDED(IAudioSessionControl2_GetSessionInstanceIdentifier(c2, &id)) && id) {
                    key = vol_hash(id);
                    CoTaskMemFree(id);
                }
                if (all || !key || !vol_seen(key)) {
                    ISimpleAudioVolume *v = NULL;
                    if (SUCCEEDED(IAudioSessionControl_QueryInterface(c, &AZ_IID_ISimpleAudioVolume, (void **)&v))) {
                        if (SUCCEEDED(ISimpleAudioVolume_SetMasterVolume(v, g_cfg.volume / 100.f, NULL))) set++;
                        ISimpleAudioVolume_Release(v);
                    }
                    if (key) vol_remember(key);
                }
            }
            if (c2) IAudioSessionControl2_Release(c2);
            IAudioSessionControl_Release(c);
        }
        if (se) IAudioSessionEnumerator_Release(se);
        if (mgr) IAudioSessionManager2_Release(mgr);
        IMMDevice_Release(dev);
    }
    if (devs) IMMDeviceCollection_Release(devs);
    IMMDeviceEnumerator_Release(en);
    if (set && !all) logf_(L"громкость Zoom %d%% выставлена новому звуку Zoom (%d)", g_cfg.volume, set);
    return found;
}

/*
 * Перебор звуковых устройств и сеансов занимает десятки миллисекунд (вызовы в службу звука),
 * поэтому громкость выставляет отдельный поток, а окно со ползунком остаётся плавным.
 * Ползунок только запоминает последнее значение и будит поток; промежуточные значения,
 * которые поток не успел применить, пропускаются.
 */
static HANDLE        g_volEvent;
static volatile LONG g_volAll, g_volPoll;

static DWORD WINAPI vol_thread(LPVOID p)
{
    (void)p;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    for (;;) {
        WaitForSingleObject(g_volEvent, g_volPoll ? 500 : INFINITE);
        if (InterlockedExchange(&g_volAll, 0)) vol_apply(TRUE);
        else if (g_volPoll) vol_apply(FALSE);   /* конференция: подхватить новые сеансы Zoom */
    }
    return 0;
}

static void vol_start(void)
{
    g_volEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
    HANDLE t = g_volEvent ? CreateThread(NULL, 0, vol_thread, NULL, 0, NULL) : NULL;
    if (t) CloseHandle(t);
    else if (g_volEvent) { CloseHandle(g_volEvent); g_volEvent = NULL; }
}

/* Идёт конференция: раз в полсекунды выставлять громкость новым сеансам Zoom. */
static void vol_poll(BOOL on)
{
    if (!g_volEvent || (LONG)on == g_volPoll) return;
    InterlockedExchange(&g_volPoll, on && g_cfg.volume >= 0);
    if (g_volPoll) SetEvent(g_volEvent);
}

/* Ползунок: новая громкость сразу всем сеансам Zoom; save - записать в настройки. */
static void vol_set(int v, BOOL save)
{
    v = v < 0 ? 0 : v > 100 ? 100 : v;
    BOOL changed = v != g_cfg.volume;
    g_cfg.volume = v;
    if (changed && g_volEvent) { InterlockedExchange(&g_volAll, 1); SetEvent(g_volEvent); }
    if (save) {
        store_save_int(L"ZoomVolume", v);
        logf_(L"громкость Zoom: %d%%", v);
    }
}

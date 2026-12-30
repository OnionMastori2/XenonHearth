/* XenonHearth: profile, saved game, achievements, presence, system notifications.
 *
 * One saved game holds two files: backup.ram, the Saturn's 32 KB internal backup memory (the
 * game's own save slots), and settings.bin. All storage work happens on a thread of its own, so
 * the picture never stops while the hard disk or a memory unit is busy. */
#include "xh_host.h"
#include <string.h>
#include <stdio.h>

#define SAVE_FILE "XENONHEARTH"
#define SAVE_BYTES (0x8000 + sizeof(settings_t))

settings_t g_set;

void settings_default()
{
    memset(&g_set, 0, sizeof g_set);
    g_set.magic = 0x58485331;
    g_set.aspect = ASPECT_43;
    g_set.filter = FILTER_SHARP;
    g_set.border = 1;
    g_set.volume = 100;
    g_set.pad = PAD_SATURN;
}

static HANDLE s_notify, s_kick;
static int s_user = -1;
static XUID s_xuid;
static bool s_guide, s_show_selector, s_force_selector;
static XCONTENTDEVICEID s_device = XCONTENTDEVICE_ANY;
static XOVERLAPPED s_sel_ov, s_ach_ov;
static bool s_sel_busy, s_ach_busy;
static XUSER_ACHIEVEMENT s_ach[12];
static uint32_t s_awarded, s_ach_mask, s_ach_asked;     /* written, being written, asked for */
static DWORD s_ach_error, s_ach_retry;
static uint32_t s_profile;                  /* counts changes of profile */

static CRITICAL_SECTION s_cs;               /* s_bram and the flags below */
static uint8_t s_bram[0x8000];
static bool s_bram_ok;
static volatile LONG s_loading, s_save_bram, s_save_set;
enum { STORE_NONE, STORE_OK, STORE_FAILED };
static volatile LONG s_store = STORE_NONE;

/* ---------------------------------------------------------------- storage thread */

static DWORD open_save(DWORD flags)
{
    XCONTENT_DATA d;
    memset(&d, 0, sizeof d);
    d.DeviceID = s_device;
    d.dwContentType = XCONTENTTYPE_SAVEDGAME;
    wcscpy_s(d.szDisplayName, XCONTENT_MAX_DISPLAYNAME_LENGTH, L"Magic Knight Rayearth");
    memcpy(d.szFileName, SAVE_FILE, sizeof SAVE_FILE);
    return XContentCreate((DWORD)s_user, "save", &d, flags, NULL, NULL, NULL);
}

static bool read_file(const char *name, void *p, DWORD n)
{
    DWORD got = 0;
    HANDLE h = CreateFile(name, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    const BOOL ok = ReadFile(h, p, n, &got, NULL);
    CloseHandle(h);
    return ok && got == n;
}

static bool write_file(const char *name, const void *p, DWORD n)
{
    DWORD put = 0;
    HANDLE h = CreateFile(name, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    const BOOL ok = WriteFile(h, p, n, &put, NULL);
    CloseHandle(h);
    return ok && put == n;
}

static DWORD WINAPI store_thread(void *)
{
    static uint8_t ram[0x8000];
    for (;;) {
        WaitForSingleObject(s_kick, INFINITE);
        if (s_loading) {
            settings_t st;
            bool have = false;
            if (open_save(XCONTENTFLAG_OPENEXISTING) == ERROR_SUCCESS) {
                have = read_file("save:\\backup.ram", ram, sizeof ram);
                if (read_file("save:\\settings.bin", &st, sizeof st) && st.magic == 0x58485331
                    && (uint32_t)st.aspect < ASPECT_COUNT && (uint32_t)st.filter < FILTER_COUNT && (uint32_t)st.pad < PAD_COUNT
                    && st.volume >= 0 && st.volume <= 100) g_set = st;
                XContentClose("save", NULL);
            }
            EnterCriticalSection(&s_cs);
            s_bram_ok = have;
            if (have) memcpy(s_bram, ram, sizeof ram);
            LeaveCriticalSection(&s_cs);
            s_store = STORE_OK;
            s_loading = 0;
        }
        const LONG b = InterlockedExchange(&s_save_bram, 0), c = InterlockedExchange(&s_save_set, 0);
        if ((b || c) && s_user >= 0 && s_store != STORE_NONE) {
            bool ok = open_save(XCONTENTFLAG_OPENALWAYS) == ERROR_SUCCESS;
            if (ok) {
                if (b) {
                    EnterCriticalSection(&s_cs);
                    memcpy(ram, s_bram, sizeof ram);
                    LeaveCriticalSection(&s_cs);
                    ok = write_file("save:\\backup.ram", ram, sizeof ram);
                }
                if (c) ok = write_file("save:\\settings.bin", &g_set, sizeof g_set) && ok;
                XContentFlush("save", NULL);
                XContentClose("save", NULL);
            }
            if (!ok) xh_log("save failed: %u\n", (unsigned)GetLastError());
            s_store = ok ? STORE_OK : STORE_FAILED;
        }
    }
}

/* The core's backup memory, from the machine thread (bios.c). */
extern "C" size_t xh_bram_read(const char *, uint8_t *ram, size_t n)
{
    EnterCriticalSection(&s_cs);
    const bool ok = s_bram_ok && n <= sizeof s_bram;
    if (ok) memcpy(ram, s_bram, n);
    LeaveCriticalSection(&s_cs);
    return ok ? n : 0;
}

extern "C" void xh_bram_write(const char *, const uint8_t *ram, size_t n)
{
    EnterCriticalSection(&s_cs);
    memcpy(s_bram, ram, n < sizeof s_bram ? n : sizeof s_bram);
    s_bram_ok = true;
    LeaveCriticalSection(&s_cs);
    InterlockedExchange(&s_save_bram, 1);
    SetEvent(s_kick);
}

void live_save_settings()
{
    InterlockedExchange(&s_save_set, 1);
    SetEvent(s_kick);
}

const char *live_storage_text()
{
    if (!live_signed_in()) return "Not signed in: progress will not be saved.";
    if (s_store == STORE_NONE) return "No storage device chosen: progress will not be saved.";
    if (s_store == STORE_FAILED) return "Saving failed. Choose a storage device in Help & Options.";
    return "";
}

/* ---------------------------------------------------------------- profile */

void live_init()
{
    InitializeCriticalSection(&s_cs);
    s_kick = CreateEvent(NULL, FALSE, FALSE, NULL);
    s_notify = XNotifyCreateListener(XNOTIFY_SYSTEM);
    XNotifyPositionUI(XNOTIFYUI_POS_BOTTOMCENTER);
    HANDLE t = CreateThread(NULL, 64 * 1024, store_thread, NULL, CREATE_SUSPENDED, NULL);
    XSetThreadProcessor(t, 3);
    ResumeThread(t);
}

int live_user() { return s_user; }
uint32_t live_profile() { return s_profile; }
bool live_signed_in() { return s_user >= 0 && XUserGetSigninState((DWORD)s_user) != eXUserSigninState_NotSignedIn; }
bool live_guide_open() { return s_guide; }
bool live_busy() { return s_loading || s_sel_busy || s_show_selector; }

void live_set_user(int pad)
{
    s_user = pad;
    s_xuid = 0;
    s_store = STORE_NONE;
    s_device = XCONTENTDEVICE_ANY;
    s_awarded = 0;
    s_profile++;
    EnterCriticalSection(&s_cs);
    s_bram_ok = false;
    LeaveCriticalSection(&s_cs);
    if (pad >= 0 && live_signed_in()) {
        XUserGetXUID((DWORD)pad, &s_xuid);
        live_choose_device(false);
    }
}

void live_signin_ui() { XShowSigninUI(1, 0); }

void live_choose_device(bool force)
{
    if (!live_signed_in()) return;
    s_show_selector = true;
    s_force_selector = force;
}

void live_show_achievements() { if (live_signed_in()) XShowAchievementsUI((DWORD)s_user); }

/* A write that failed is tried again a few seconds later. */
static void award_done(DWORD rc)
{
    s_ach_error = rc;
    if (rc == ERROR_SUCCESS) { s_awarded |= s_ach_mask; s_ach_retry = 0; }
    else {
        s_ach_retry = (GetTickCount() + 5000) | 1;
        xh_log("achievements %03x: error %x\n", (unsigned)s_ach_mask, (unsigned)rc);
    }
}

void live_award(uint32_t mask)
{
    s_ach_asked = mask;
    mask &= ~s_awarded;
    if (!mask || s_ach_busy || !live_signed_in()) return;
    if (s_ach_retry && (LONG)(GetTickCount() - s_ach_retry) < 0) return;
    DWORD n = 0;
    for (int i = 0; i < 12; i++)
        if (mask >> i & 1) { s_ach[n].dwUserIndex = (DWORD)s_user; s_ach[n].dwAchievementId = (DWORD)(i + 1); n++; }
    memset(&s_ach_ov, 0, sizeof s_ach_ov);
    const DWORD rc = XUserWriteAchievements(n, s_ach, &s_ach_ov);
    s_ach_mask = mask;
    s_ach_busy = rc == ERROR_IO_PENDING;
    if (!s_ach_busy) award_done(rc);
}

const char *live_award_text()
{
    static char t[64];
    snprintf(t, sizeof t, "awards %03x written %03x error %x", (unsigned)s_ach_asked, (unsigned)s_awarded, (unsigned)s_ach_error);
    return t;
}

void live_exit() { XLaunchNewImage(XLAUNCH_KEYWORD_DASH_ARCADE, 0); }

void live_update()
{
    DWORD id;
    ULONG_PTR p;
    while (XNotifyGetNext(s_notify, 0, &id, &p)) {
        if (id == XN_SYS_UI) s_guide = p != 0;
        else if (id == XN_SYS_SIGNINCHANGED && s_user >= 0) {
            XUID x = 0;
            if (live_signed_in()) XUserGetXUID((DWORD)s_user, &x);
            if (x != s_xuid) live_set_user(s_user);     /* another profile, or signed out */
        } else if (id == XN_SYS_STORAGEDEVICESCHANGED && s_store == STORE_OK) {
            XDEVICE_DATA d;
            if (XContentGetDeviceState(s_device, NULL) != ERROR_SUCCESS) { (void)d; s_store = STORE_FAILED; }
        }
    }
    if (s_show_selector && !s_guide && !s_sel_busy) {
        ULARGE_INTEGER need;
        need.QuadPart = XContentCalculateSize(SAVE_BYTES, 1);
        memset(&s_sel_ov, 0, sizeof s_sel_ov);
        s_show_selector = false;
        s_sel_busy = XShowDeviceSelectorUI((DWORD)s_user, XCONTENTTYPE_SAVEDGAME, s_force_selector ? XCONTENTFLAG_FORCE_SHOW_UI : XCONTENTFLAG_NONE,
                                           need, &s_device, &s_sel_ov) == ERROR_IO_PENDING;
    }
    if (s_sel_busy && XHasOverlappedIoCompleted(&s_sel_ov)) {
        DWORD r = 0;
        s_sel_busy = false;
        if (XGetOverlappedResult(&s_sel_ov, &r, FALSE) == ERROR_SUCCESS && s_device != XCONTENTDEVICE_ANY) {
            if (s_store == STORE_NONE) s_loading = 1;           /* first choice: load what is there */
            else { s_save_bram = s_bram_ok; s_save_set = 1; }   /* changed later: write what we have */
            SetEvent(s_kick);
        }
    }
    if (s_ach_busy && XHasOverlappedIoCompleted(&s_ach_ov)) {
        DWORD r = 0;
        DWORD rc = XGetOverlappedResult(&s_ach_ov, &r, FALSE);
        if (rc != ERROR_SUCCESS && XGetOverlappedExtendedError(&s_ach_ov)) rc = XGetOverlappedExtendedError(&s_ach_ov);
        s_ach_busy = false;
        award_done(rc);
    }
}

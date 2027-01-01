#include <android_native_app_glue.h>
#include <android/log.h>
#include <jni.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include "rt32.h"

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO,  "DMC4Recomp", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "DMC4Recomp", __VA_ARGS__)

void rt_init(const char *image_path);
void rt_run(void);
void rt_audio_hold_inc(void);
void rt_audio_hold_dec(void);
void rt_audio_set_volume(float vol);
void rt_set_thermal_mode(int mode);
void android_pad_set_btn(uint16_t mask, int down);
void android_pad_set_axes(uint8_t lt, uint8_t rt, int16_t lx, int16_t ly, int16_t rx, int16_t ry);
void dmc4_set_android_window(ANativeWindow *win);
void dmc4_on_android_window_resized(ANativeWindow *win);
float dmc4_get_live_fps(void);
int64_t dmc4_get_present_count(void);
int dmc4_handle_dirty_page_fault(void *fault_addr);
void dmc4_get_shader_progress(int *completed, int *total, int *compiled, int *is_startup);
void dmc4_get_perf_snapshot(float out[12]);
void dmc4_set_display_options(int fpsCap, int maxAniso, int mipBiasTenths, int asyncShaders);
void dmc4_set_thermal_mode(int mode);
void dmc4_set_aspect_mode(int mode);
void dmc4_set_resolution_preset(int w, int h);
void dmc4_apply_config_ini(const char *game_dir, int w, int h, int mali_boost);
void dmc4_apply_pending_config_ini(const char *game_dir);
void dmc4_get_gpu_info(char *out, size_t cap);
void dmc4_save_shader_cache_now(void);
void dmc4_save_shader_cache_sync(void);
void dmc4_clear_shader_cache(void);
void dmc4_mods_init(const char *game_dir);
void dmc4_mods_rescan(void);
void dmc4_mods_list_str(char *out, size_t cap);
void dmc4_mods_set_enabled(const char *name, int enabled);
void dmc4_hook_set_ready(int ready);
void dmc4_hook_set_options(int sprint_mode, int speed_pct,
                           int god_mode, int inf_dt, int super_char,
                           int max_exceed, int max_rg_pandora,
                           int inf_air_hike, int enemy_no_death);
void dmc4_hook_set_nero_abilities(int payline, int tracking_payline, int remap_hs);
void dmc4_hook_trigger_action(int action);
void dmc4_hook_get_status(char *out, size_t cap);
extern int (*rt_segv_hook)(void *addr);
extern char rt_cmdline[1024];

static float g_pad_cam_sens = 1.0f;
static int   g_pad_invert_y = 0;
static float g_pad_deadzone = 0.08f;

static pthread_mutex_t g_boot_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_started = 0;
static int g_window_ready = 0;
static int g_bg_audio_held = 0;
static int g_phys_gamepad_seen = 0;
static char g_chosen_dir[1024];
static char g_orig_path[1200];
static char g_prep_error[512];

static char *crash_append_str(char *p, char *end, const char *s) {
    while (*s && p < end) *p++ = *s++;
    return p;
}
static char *crash_append_hex(char *p, char *end, uint64_t v) {
    static const char hx[] = "0123456789abcdef";
    p = crash_append_str(p, end, "0x");
    int started = 0;
    for (int sh = 60; sh >= 0; sh -= 4) {
        uint8_t d = (uint8_t)((v >> sh) & 0xfu);
        if (d || started || sh == 0) { started = 1; if (p < end) *p++ = hx[d]; }
    }
    return p;
}
static char *crash_append_dec(char *p, char *end, int64_t v) {
    if (v < 0) { if (p < end) *p++ = '-'; v = -v; }
    char tmp[24]; int n = 0;
    do { tmp[n++] = (char)('0' + (v % 10)); v /= 10; } while (v > 0 && n < 24);
    while (n > 0 && p < end) *p++ = tmp[--n];
    return p;
}

static void crash_sig_handler(int sig, siginfo_t *si, void *uctx) {
    if (sig == SIGSEGV && si && dmc4_handle_dirty_page_fault(si->si_addr))
        return;
    char buf[256];
    char *p = buf, *end = buf + sizeof(buf) - 2;
    p = crash_append_str(p, end, "\n[CRASH] sig=");
    p = crash_append_dec(p, end, sig);
    p = crash_append_str(p, end, " code=");
    p = crash_append_dec(p, end, si ? si->si_code : 0);
    p = crash_append_str(p, end, " addr=");
    p = crash_append_hex(p, end, si ? (uint64_t)(uintptr_t)si->si_addr : 0);
#if defined(__aarch64__)
    if (uctx) {
        const ucontext_t *uc = (const ucontext_t *)uctx;
        p = crash_append_str(p, end, " pc=");
        p = crash_append_hex(p, end, (uint64_t)uc->uc_mcontext.pc);
        p = crash_append_str(p, end, " lr=");
        p = crash_append_hex(p, end, (uint64_t)uc->uc_mcontext.regs[30]);
    }
#else
    (void)uctx;
#endif
    p = crash_append_str(p, end, " frames=");
    p = crash_append_dec(p, end, dmc4_get_present_count());
    *p++ = '\n'; *p = '\0';
    ssize_t wr = write(STDERR_FILENO, buf, (size_t)(p - buf)); (void)wr;
    __android_log_write(ANDROID_LOG_FATAL, "DMC4Recomp", buf);
    signal(sig, SIG_DFL);
    raise(sig);
}

static void install_crash_handlers(void) {
    static const int sigs[] = { SIGSEGV, SIGABRT, SIGBUS, SIGFPE, SIGILL };
    struct sigaction sa;
    for (size_t i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++) {
        memset(&sa, 0, sizeof sa);
        sa.sa_sigaction = crash_sig_handler;
        sa.sa_flags = (sigs[i] == SIGSEGV) ? SA_SIGINFO : (SA_SIGINFO | SA_RESETHAND);
        sigaction(sigs[i], &sa, NULL);
    }
}

static void *dmc4_boot_thread(void *arg) {
    (void)arg;
    struct stat st;
    if (stat(g_orig_path, &st) != 0) {
        snprintf(g_prep_error, sizeof g_prep_error, "Missing DevilMayCry4_DX9.exe in %s", rt_game_dir);
        LOGE("%s", g_prep_error);
        pthread_mutex_lock(&g_boot_mu);
        g_started = 0;
        pthread_mutex_unlock(&g_boot_mu);
        return NULL;
    }
    LOGI("Booting DMC4 Vanilla DX9 from %s (image %s)", rt_game_dir, g_orig_path);
    rt_cpu_init_topology();
    rt_cpu_pin_big();
    setpriority(PRIO_PROCESS, 0, -4);
    rt_segv_hook = dmc4_handle_dirty_page_fault;
    rt_init(g_orig_path);
    dmc4_hook_set_ready(1);
    rt_run();
    LOGI("rt_run returned");
    return NULL;
}

static void try_boot_game(void) {
    pthread_mutex_lock(&g_boot_mu);
    if (g_started || !g_window_ready || !g_chosen_dir[0]) {
        pthread_mutex_unlock(&g_boot_mu);
        return;
    }
    snprintf(rt_game_dir, sizeof rt_game_dir, "%s", g_chosen_dir);
    snprintf(rt_data_dir, sizeof rt_data_dir, "%s", g_chosen_dir);
    snprintf(rt_exe_dir,  sizeof rt_exe_dir,  "%s", g_chosen_dir);

    struct stat st;
    snprintf(g_orig_path, sizeof g_orig_path, "%s/DevilMayCry4_DX9.exe", g_chosen_dir);
    if (stat(g_orig_path, &st) != 0)
        snprintf(g_orig_path, sizeof g_orig_path, "%s/orig.exe", g_chosen_dir);

    setenv("RT_LOG_STDERR", "1", 1);
    rt_verbose = 0;   // keep FUSE stderr logging off during gameplay (huge perf win!)
    char logp[1200];
    snprintf(logp, sizeof logp, "%s/dmc4_vanilla.log", g_chosen_dir);
    if (freopen(logp, "w", stderr)) setvbuf(stderr, NULL, _IOLBF, 0);
    install_crash_handlers();

    rt_game = (RtGame32){
        "Devil May Cry 4",
        "DevilMayCry4_DX9.exe",
        "C:\\Games\\DMC4",
        "C:\\Users\\Player\\Documents",
        "DevilMayCry4_DX9.exe",
        45700
    };
    snprintf(rt_cmdline, sizeof rt_cmdline, "\"%s\\%s\"", rt_game.win_dir, rt_game.exe);
    chdir(rt_game_dir);
    dmc4_mods_init(rt_game_dir);
    dmc4_apply_pending_config_ini(rt_game_dir);

    g_started = 1;
    pthread_t th;
    pthread_create(&th, NULL, dmc4_boot_thread, NULL);
    pthread_detach(th);
    pthread_mutex_unlock(&g_boot_mu);
}

// ---- JNI bridge matching MainActivity ----
JNIEXPORT void JNICALL Java_com_dmc4vanilla_android_MainActivity_nativeSetGameDir(JNIEnv *env, jclass cls, jstring jpath) {
    (void)cls;
    if (!jpath) return;
    const char *s = (*env)->GetStringUTFChars(env, jpath, NULL);
    if (s) {
        pthread_mutex_lock(&g_boot_mu);
        snprintf(g_chosen_dir, sizeof g_chosen_dir, "%s", s);
        g_prep_error[0] = 0;
        pthread_mutex_unlock(&g_boot_mu);
        (*env)->ReleaseStringUTFChars(env, jpath, s);
        LOGI("Selected game folder: %s", g_chosen_dir);
        dmc4_mods_init(g_chosen_dir);
        try_boot_game();
    }
}

JNIEXPORT void JNICALL Java_com_dmc4vanilla_android_MainActivity_nativeSetHookOptions(
    JNIEnv *env, jclass cls, jint sprintMode, jint gameSpeedPct,
    jboolean godMode, jboolean infDt, jboolean superChar,
    jboolean maxExceed, jboolean maxRgPandora,
    jboolean infAirHike, jboolean enemyNoDeath) {
    (void)env; (void)cls;
    dmc4_hook_set_options((int)sprintMode, (int)gameSpeedPct,
                          godMode ? 1 : 0, infDt ? 1 : 0, superChar ? 1 : 0,
                          maxExceed ? 1 : 0, maxRgPandora ? 1 : 0,
                          infAirHike ? 1 : 0, enemyNoDeath ? 1 : 0);
}

JNIEXPORT void JNICALL Java_com_dmc4vanilla_android_MainActivity_nativeSetNeroAbilities(
    JNIEnv *env, jclass cls, jboolean payline, jboolean trackingPayline, jboolean remapHelmSplitter) {
    (void)env; (void)cls;
    dmc4_hook_set_nero_abilities(payline ? 1 : 0, trackingPayline ? 1 : 0, remapHelmSplitter ? 1 : 0);
}

JNIEXPORT void JNICALL Java_com_dmc4vanilla_android_MainActivity_nativeHookAction(
    JNIEnv *env, jclass cls, jint action) {
    (void)env; (void)cls;
    dmc4_hook_trigger_action((int)action);
}

JNIEXPORT jstring JNICALL Java_com_dmc4vanilla_android_MainActivity_nativeGetHookStatus(
    JNIEnv *env, jclass cls) {
    (void)cls;
    char buf[256] = { 0 };
    dmc4_hook_get_status(buf, sizeof buf);
    return (*env)->NewStringUTF(env, buf);
}

JNIEXPORT jstring JNICALL Java_com_dmc4vanilla_android_MainActivity_nativeGetModsList(
    JNIEnv *env, jclass cls) {
    (void)cls;
    char *buf = (char *)malloc(32768);
    if (!buf) return (*env)->NewStringUTF(env, "");
    buf[0] = 0;
    dmc4_mods_list_str(buf, 32768);
    jstring res = (*env)->NewStringUTF(env, buf);
    free(buf);
    return res;
}

JNIEXPORT void JNICALL Java_com_dmc4vanilla_android_MainActivity_nativeSetModEnabled(
    JNIEnv *env, jclass cls, jstring jname, jboolean enabled) {
    (void)cls;
    if (!jname) return;
    const char *s = (*env)->GetStringUTFChars(env, jname, NULL);
    if (s) {
        dmc4_mods_set_enabled(s, enabled ? 1 : 0);
        (*env)->ReleaseStringUTFChars(env, jname, s);
    }
}

JNIEXPORT void JNICALL Java_com_dmc4vanilla_android_MainActivity_nativeRescanMods(
    JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    dmc4_mods_rescan();
}

JNIEXPORT jfloat JNICALL Java_com_dmc4vanilla_android_MainActivity_nativeGetFps(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    return (jfloat)dmc4_get_live_fps();
}

JNIEXPORT jfloatArray JNICALL Java_com_dmc4vanilla_android_MainActivity_nativeGetPerfSnapshot(JNIEnv *env, jclass cls) {
    (void)cls;
    float snap[12] = { 0 };
    dmc4_get_perf_snapshot(snap);
    jfloatArray arr = (*env)->NewFloatArray(env, 12);
    if (arr) (*env)->SetFloatArrayRegion(env, arr, 0, 12, snap);
    return arr;
}

JNIEXPORT void JNICALL Java_com_dmc4vanilla_android_MainActivity_nativeSetDisplayOptions(
    JNIEnv *env, jclass cls, jint fpsCap, jint maxAniso, jint mipBiasTenths, jboolean asyncShaders) {
    (void)env; (void)cls;
    dmc4_set_display_options((int)fpsCap, (int)maxAniso, (int)mipBiasTenths, asyncShaders ? 1 : 0);
}

JNIEXPORT void JNICALL Java_com_dmc4vanilla_android_MainActivity_nativeSetAudioVolume(
    JNIEnv *env, jclass cls, jfloat gain) {
    (void)env; (void)cls;
    rt_audio_set_volume((float)gain);
}

JNIEXPORT void JNICALL Java_com_dmc4vanilla_android_MainActivity_nativeSetThermalMode(
    JNIEnv *env, jclass cls, jint mode) {
    (void)env; (void)cls;
    rt_set_thermal_mode((int)mode);
    dmc4_set_thermal_mode((int)mode);
}

JNIEXPORT void JNICALL Java_com_dmc4vanilla_android_MainActivity_nativeSetAspectMode(
    JNIEnv *env, jclass cls, jint mode) {
    (void)env; (void)cls;
    dmc4_set_aspect_mode((int)mode);
}

JNIEXPORT void JNICALL Java_com_dmc4vanilla_android_MainActivity_nativeSetResolutionPreset(
    JNIEnv *env, jclass cls, jint w, jint h, jboolean maliBoost) {
    (void)env; (void)cls;
    dmc4_set_resolution_preset((int)w, (int)h);
    pthread_mutex_lock(&g_boot_mu);
    char dir[1024];
    snprintf(dir, sizeof dir, "%s", g_chosen_dir);
    pthread_mutex_unlock(&g_boot_mu);
    if (dir[0] && (w > 0 || maliBoost))
        dmc4_apply_config_ini(dir, (int)w, (int)h, maliBoost ? 1 : 0);
}

JNIEXPORT jstring JNICALL Java_com_dmc4vanilla_android_MainActivity_nativeGetGpuInfo(
    JNIEnv *env, jclass cls) {
    (void)cls;
    char buf[256] = { 0 };
    dmc4_get_gpu_info(buf, sizeof buf);
    return (*env)->NewStringUTF(env, buf[0] ? buf : "Initializing Vulkan GPU...");
}

JNIEXPORT void JNICALL Java_com_dmc4vanilla_android_MainActivity_nativeSaveShaderCache(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    dmc4_save_shader_cache_now();
}

JNIEXPORT void JNICALL Java_com_dmc4vanilla_android_MainActivity_nativeClearShaderCache(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    dmc4_clear_shader_cache();
}

JNIEXPORT jintArray JNICALL Java_com_dmc4vanilla_android_MainActivity_nativeGetShaderProgress(JNIEnv *env, jclass cls) {
    (void)cls;
    int done = 0, total = 0, compiled = 0, startup = 0;
    dmc4_get_shader_progress(&done, &total, &compiled, &startup);
    jint vals[4] = { done, total, compiled, startup };
    jintArray arr = (*env)->NewIntArray(env, 4);
    if (arr) (*env)->SetIntArrayRegion(env, arr, 0, 4, vals);
    return arr;
}

JNIEXPORT void JNICALL Java_com_dmc4vanilla_android_MainActivity_nativeSetGamepadTuning(
    JNIEnv *env, jclass cls, jfloat camSens, jboolean invertCamY, jfloat deadzone) {
    (void)env; (void)cls;
    if (camSens < 0.25f) camSens = 0.25f;
    if (camSens > 4.00f) camSens = 4.00f;
    if (deadzone < 0.0f) deadzone = 0.0f;
    if (deadzone > 0.35f) deadzone = 0.35f;
    g_pad_cam_sens = (float)camSens;
    g_pad_invert_y = invertCamY ? 1 : 0;
    g_pad_deadzone = (float)deadzone;
}

JNIEXPORT jstring JNICALL Java_com_dmc4vanilla_android_MainActivity_nativeGetPrepError(JNIEnv *env, jclass cls) {
    (void)cls;
    return (*env)->NewStringUTF(env, g_prep_error);
}
JNIEXPORT jboolean JNICALL Java_com_dmc4vanilla_android_MainActivity_nativePollPhysicalGamepad(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    return __atomic_exchange_n(&g_phys_gamepad_seen, 0, __ATOMIC_ACQ_REL) ? JNI_TRUE : JNI_FALSE;
}

static float apply_dz(float v, float dz) {
    float a = v < 0.0f ? -v : v;
    if (a <= dz) return 0.0f;
    float s = (a - dz) / (1.0f - dz);
    return v < 0.0f ? -s : s;
}
static int16_t f2s16(float v) { return (int16_t)((v > 1.0f ? 1.0f : (v < -1.0f ? -1.0f : v)) * 32767.0f); }

static int32_t on_input_event(struct android_app *app, AInputEvent *ev) {
    (void)app;
    int32_t type = AInputEvent_getType(ev);
    if (type == AINPUT_EVENT_TYPE_KEY) {
        int32_t act = AKeyEvent_getAction(ev);
        if (act != AKEY_EVENT_ACTION_DOWN && act != AKEY_EVENT_ACTION_UP) return 0;
        int down = (act == AKEY_EVENT_ACTION_DOWN);
        uint16_t m = 0;
        switch (AKeyEvent_getKeyCode(ev)) {
        case AKEYCODE_DPAD_UP:      m = 0x0001; break;
        case AKEYCODE_DPAD_DOWN:    m = 0x0002; break;
        case AKEYCODE_DPAD_LEFT:    m = 0x0004; break;
        case AKEYCODE_DPAD_RIGHT:   m = 0x0008; break;
        case AKEYCODE_BUTTON_START: m = 0x0010; break;
        case AKEYCODE_BUTTON_SELECT:m = 0x0020; break;
        case AKEYCODE_BUTTON_THUMBL:m = 0x0040; break;
        case AKEYCODE_BUTTON_THUMBR:m = 0x0080; break;
        case AKEYCODE_BUTTON_L1:    m = 0x0100; break;
        case AKEYCODE_BUTTON_R1:    m = 0x0200; break;
        case AKEYCODE_BUTTON_A:     m = 0x1000; break;
        case AKEYCODE_BUTTON_B:     m = 0x2000; break;
        case AKEYCODE_BUTTON_X:     m = 0x4000; break;
        case AKEYCODE_BUTTON_Y:     m = 0x8000; break;
        default: return 0;
        }
        __atomic_store_n(&g_phys_gamepad_seen, 1, __ATOMIC_RELEASE);
        android_pad_set_btn(m, down);
        return 1;
    }
    if (type == AINPUT_EVENT_TYPE_MOTION && (AInputEvent_getSource(ev) & AINPUT_SOURCE_JOYSTICK)) {
        __atomic_store_n(&g_phys_gamepad_seen, 1, __ATOMIC_RELEASE);
        float dz = g_pad_deadzone;
        float sens = g_pad_cam_sens;
        float lx = apply_dz(AMotionEvent_getAxisValue(ev, AMOTION_EVENT_AXIS_X, 0), dz);
        float ly = apply_dz(-AMotionEvent_getAxisValue(ev, AMOTION_EVENT_AXIS_Y, 0), dz);
        float rx = apply_dz(AMotionEvent_getAxisValue(ev, AMOTION_EVENT_AXIS_Z, 0), dz) * sens;
        float ry = apply_dz(-AMotionEvent_getAxisValue(ev, AMOTION_EVENT_AXIS_RZ, 0), dz) * sens;
        if (g_pad_invert_y) ry = -ry;
        float lt = AMotionEvent_getAxisValue(ev, AMOTION_EVENT_AXIS_LTRIGGER, 0);
        if (lt == 0.0f) lt = AMotionEvent_getAxisValue(ev, AMOTION_EVENT_AXIS_BRAKE, 0);
        float rt = AMotionEvent_getAxisValue(ev, AMOTION_EVENT_AXIS_RTRIGGER, 0);
        if (rt == 0.0f) rt = AMotionEvent_getAxisValue(ev, AMOTION_EVENT_AXIS_GAS, 0);
        android_pad_set_axes((uint8_t)(lt * 255.0f), (uint8_t)(rt * 255.0f),
                             f2s16(lx), f2s16(ly), f2s16(rx), f2s16(ry));
        float hx = AMotionEvent_getAxisValue(ev, AMOTION_EVENT_AXIS_HAT_X, 0);
        float hy = AMotionEvent_getAxisValue(ev, AMOTION_EVENT_AXIS_HAT_Y, 0);
        android_pad_set_btn(0x0004, hx < -0.5f); android_pad_set_btn(0x0008, hx > 0.5f);
        android_pad_set_btn(0x0001, hy < -0.5f); android_pad_set_btn(0x0002, hy > 0.5f);
        return 1;
    }
    return 0;
}

static void on_app_cmd(struct android_app *app, int32_t cmd) {
    switch (cmd) {
    case APP_CMD_INIT_WINDOW:
        if (app->window) {
            dmc4_set_android_window(app->window);
            if (g_bg_audio_held) { rt_audio_hold_dec(); g_bg_audio_held = 0; }
            pthread_mutex_lock(&g_boot_mu);
            g_window_ready = 1;
            pthread_mutex_unlock(&g_boot_mu);
            try_boot_game();
        }
        break;
    case APP_CMD_WINDOW_RESIZED:
        if (app->window) dmc4_on_android_window_resized(app->window);
        break;
    case APP_CMD_PAUSE:
    case APP_CMD_STOP:
        if (g_started) dmc4_save_shader_cache_sync();
        break;
    case APP_CMD_TERM_WINDOW:
        if (g_started) {
            dmc4_save_shader_cache_sync();
            if (!g_bg_audio_held) { rt_audio_hold_inc(); g_bg_audio_held = 1; }
        }
        dmc4_set_android_window(NULL);
        break;
    default:
        break;
    }
}

void android_main(struct android_app *app) {
    app->onAppCmd = on_app_cmd;
    app->onInputEvent = on_input_event;
    LOGI("DMC4 Vanilla android_main started (waiting for folder setup)");
    for (;;) {
        int events;
        struct android_poll_source *source;
        // Block indefinitely until an Android lifecycle or input event arrives (zero idle wakeups!)
        while (ALooper_pollOnce(-1, NULL, &events, (void **)&source) >= 0) {
            if (source) source->process(app, source);
            if (app->destroyRequested) return;
        }
    }
}

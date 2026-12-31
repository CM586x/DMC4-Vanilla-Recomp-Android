// Android platform shim replacing cocoa32.m, gamepad.m, and wmvcore.c (initial boot)
#include "rt32.h"
#include <jni.h>
#include <pthread.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>
#include <android/log.h>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "DMC4Recomp", __VA_ARGS__)

uint8_t rt_keys[256];
int rt_mouse_x, rt_mouse_y;
int rt_mouse_dx, rt_mouse_dy, rt_mouse_dz;

static int win_w = 1280, win_h = 720, is_fs = 1;
static int scr_w = 1920, scr_h = 1080;

void android_set_screen_size(int w, int h) {
    if (w > 0 && h > 0) {
        scr_w = w > 1920 ? w : 1920;
        scr_h = h > 1080 ? h : 1080;
    }
}

void *rt_cocoa_create_window(uint32_t hwnd, const char *title, int w, int h) {
    (void)hwnd; (void)title;
    if (w > 0 && h > 0) { win_w = w; win_h = h; }
    LOGI("create_window %dx%d (screen %dx%d)", win_w, win_h, scr_w, scr_h);
    return (void *)(uintptr_t)1;
}
void rt_cocoa_set_size(uint32_t hwnd, int w, int h) { (void)hwnd; if (w > 0 && h > 0) { win_w = w; win_h = h; } }
int  rt_cocoa_set_fullscreen(uint32_t hwnd, int on) { (void)hwnd; is_fs = on; return 1; }
int  rt_cocoa_is_fullscreen(uint32_t hwnd) { (void)hwnd; return is_fs; }
void rt_cocoa_set_title(uint32_t hwnd, const char *title) { (void)hwnd; (void)title; }
int  rt_cocoa_refresh_hz(void) { return 60; }
int  rt_cocoa_show_cursor(int show) { (void)show; return 1; }
void rt_cocoa_set_cursor_fullscreen(int on) { (void)on; }
void rt_cocoa_set_cursor_null(int null) { (void)null; }
void rt_cocoa_screen_size(int *w, int *h) { if (w) *w = scr_w; if (h) *h = scr_h; }
void rt_cocoa_screen_pixels(int *w, int *h) { if (w) *w = scr_w; if (h) *h = scr_h; }
void rt_auto_event(const char *what) { (void)what; }

int rt_cocoa_display_modes(int *w, int *h, int max) {
    static const int mw[] = {640, 640, 800, 854, 960, 1024, 1024, 1066, 1152, 1280, 1366, 1600, 1920};
    static const int mh[] = {360, 480, 600, 480, 540,  576,  768,  600,  648,  720,  768,  900, 1080};
    int n = max < 13 ? max : 13;
    for (int i = 0; i < n; i++) { w[i] = mw[i]; h[i] = mh[i]; }
    return n;
}

static void *game_thread_trampoline(void *arg) { void (*fn)(void) = (void (*)(void))arg; fn(); return NULL; }
void rt_cocoa_run(void (*fn)(void)) {
    pthread_t th; pthread_create(&th, NULL, game_thread_trampoline, (void *)fn); pthread_join(th, NULL);
}

// ---- Merged Physical + Touch XInput Controller ----
typedef struct { uint16_t btn; uint8_t lt, rt; int16_t lx, ly, rx, ry; } PadSnap;
static PadSnap phys_pad, touch_pad;
static uint32_t pad_pkt = 1;
static pthread_mutex_t pad_mu = PTHREAD_MUTEX_INITIALIZER;

static int16_t pick_axis(int16_t a, int16_t b) { return abs(a) >= abs(b) ? a : b; }

void gamepad_start(void) {}
int  gamepad_connected(int user) { return user == 0 ? 1 : 0; }
int  gamepad_rumble(int user, uint16_t left, uint16_t right) { (void)left; (void)right; return user == 0 ? 1 : 0; }
void gamepad_battery(int user, uint8_t *type, uint8_t *level) { (void)user; if (type) *type = 1; if (level) *level = 3; }

int gamepad_state(int user, uint8_t out[16], int guide) {
    (void)guide;
    if (user != 0) return 0;
    static int gs_logged = 0;
    static int btn_poll_logs = 0;
    if (!gs_logged) { gs_logged = 1; fprintf(stderr, "[pad] gamepad_state polled by game\n"); }
    pthread_mutex_lock(&pad_mu);
    uint16_t btn = (uint16_t)(phys_pad.btn | touch_pad.btn);
    if (btn && btn_poll_logs < 10) { btn_poll_logs++; fprintf(stderr, "[pad] XInput delivered btn=0x%04x to game\n", btn); }
    uint8_t  lt  = phys_pad.lt > touch_pad.lt ? phys_pad.lt : touch_pad.lt;
    uint8_t  rt  = phys_pad.rt > touch_pad.rt ? phys_pad.rt : touch_pad.rt;
    int16_t  lx  = pick_axis(phys_pad.lx, touch_pad.lx);
    int16_t  ly  = pick_axis(phys_pad.ly, touch_pad.ly);
    int16_t  rx  = pick_axis(phys_pad.rx, touch_pad.rx);
    int16_t  ry  = pick_axis(phys_pad.ry, touch_pad.ry);
    memcpy(out + 0,  &pad_pkt, 4);
    memcpy(out + 4,  &btn,     2);
    out[6] = lt; out[7] = rt;
    memcpy(out + 8,  &lx,      2);
    memcpy(out + 10, &ly,      2);
    memcpy(out + 12, &rx,      2);
    memcpy(out + 14, &ry,      2);
    pthread_mutex_unlock(&pad_mu);
    return 1;
}

void android_pad_set_btn(uint16_t mask, int down) {
    pthread_mutex_lock(&pad_mu);
    uint16_t nb = down ? (uint16_t)(phys_pad.btn | mask) : (uint16_t)(phys_pad.btn & ~mask);
    if (nb != phys_pad.btn) { phys_pad.btn = nb; pad_pkt++; }
    pthread_mutex_unlock(&pad_mu);
}

void android_pad_set_axes(uint8_t lt, uint8_t rt, int16_t lx, int16_t ly, int16_t rx, int16_t ry) {
    pthread_mutex_lock(&pad_mu);
    phys_pad.lt = lt; phys_pad.rt = rt; phys_pad.lx = lx; phys_pad.ly = ly; phys_pad.rx = rx; phys_pad.ry = ry;
    pad_pkt++;
    pthread_mutex_unlock(&pad_mu);
}

JNIEXPORT void JNICALL Java_com_dmc4vanilla_android_MainActivity_nativeSetTouchState(
    JNIEnv *env, jclass cls, jint buttons, jint lt, jint rt, jint lx, jint ly, jint rx, jint ry) {
    (void)env; (void)cls;
    pthread_mutex_lock(&pad_mu);
    static uint16_t prev_btn = 0;
    static int btn_logs = 0;
    touch_pad.btn = (uint16_t)buttons;
    touch_pad.lt  = (uint8_t)lt;  touch_pad.rt = (uint8_t)rt;
    touch_pad.lx  = (int16_t)lx;  touch_pad.ly = (int16_t)ly;
    touch_pad.rx  = (int16_t)rx;  touch_pad.ry = (int16_t)ry;
    // Pure XInput only — do NOT mirror B->ESC / A->SPACE (in DMC4, ESC opens Pause/Start!)
    pad_pkt++;
    pthread_mutex_unlock(&pad_mu);
}

// wmvcore_WMCreateSyncReader provided by framework/win32/runtime/wmvcore.c
// d3d9_Direct3DCreate9 provided by src/android/d3d9_bridge_android.cpp

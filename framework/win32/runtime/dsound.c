// DirectSound 8 (dsound.dll) software mixer for 32-bit guests on Android AAudio.
//
// Secondary buffers allocate their circular PCM storage directly in guest memory so Lock/Unlock
// are zero-copy. A 48 kHz stereo low-latency AAudio mixer thread advances play cursors in real
// time, resamples each playing buffer with linear interpolation, applies DirectSound dB volume
// and pan, triggers IDirectSoundNotify events when cursors cross registered offsets, and downmixes
// multichannel buffers to stereo.
#include "com32.h"
#include <math.h>
#include <time.h>
#include <unistd.h>
#include <string.h>
#ifdef __ANDROID__
#include <aaudio/AAudio.h>
#include <android/log.h>
#define DSLOGI(...) __android_log_print(ANDROID_LOG_INFO, "DMC4DSound", __VA_ARGS__)
#else
#define DSLOGI(...) rt_log(__VA_ARGS__)
#endif

extern void rt_signal_event(uint32_t h);

#define DS_OK                    0u
#define E_INVALIDARG             0x80070057u
#define E_NOINTERFACE            0x80004002u
#define DSERR_UNSUPPORTED        0x80004001u
#define DSERR_OUTOFMEMORY        0x8007000Eu

#define DSBCAPS_PRIMARYBUFFER    0x00000001u
#define DSBPLAY_LOOPING          0x00000001u
#define DSBSTATUS_PLAYING        0x00000001u
#define DSBSTATUS_LOOPING        0x00000004u
#define DSBLOCK_FROMWRITECURSOR  0x00000001u
#define DSBLOCK_ENTIREBUFFER     0x00000002u
#define DSBPN_OFFSETSTOP         0xFFFFFFFFu

#define DS_OUT_RATE              48000
#define DS_PASS                  480      // 10 ms per mixing pass
#define DS_RING                  (DS_OUT_RATE / 2)
#define DS_MAX_BUFS              256
#define DS_MAX_NOTIFYS           32

// Shared audio hold & volume controls (matched by dmc4_entry.c)
volatile int rt_audio_hold = 0;
static volatile int rt_audio_gain_milli = 1000;
void rt_audio_hold_inc(void) { __atomic_add_fetch(&rt_audio_hold, 1, __ATOMIC_ACQ_REL); }
void rt_audio_hold_dec(void) { __atomic_sub_fetch(&rt_audio_hold, 1, __ATOMIC_ACQ_REL); }
void rt_audio_set_volume(float vol) {
    if (vol < 0.0f) vol = 0.0f;
    if (vol > 1.5f) vol = 1.5f;
    __atomic_store_n(&rt_audio_gain_milli, (int)(vol * 1000.0f + 0.5f), __ATOMIC_RELEASE);
}

typedef struct {
    uint32_t data_guest;
    uint32_t bytes;
    int      refs;
} SharedPcm;

typedef struct {
    uint32_t offset;
    uint32_t event_handle;
} DsNotifyPos;

typedef struct DsBuf {
    ComObj     base;
    int        is_primary;
    uint32_t   caps_flags;
    SharedPcm *pcm;
    uint32_t   bytes;
    uint16_t   tag;
    uint16_t   channels;
    uint32_t   orig_rate;
    uint32_t   freq;
    uint16_t   block_align;
    uint16_t   bits;
    int        is_float;
    uint8_t    wfx_raw[64];
    uint32_t   wfx_size;

    int        playing;
    int        looping;
    double     frame_pos;
    uint32_t   total_frames;

    int32_t    vol_db;       // -10000 .. 0 (hundredths of dB)
    int32_t    pan_db;       // -10000 .. +10000
    float      gain_l;
    float      gain_r;

    DsNotifyPos notifies[DS_MAX_NOTIFYS];
    int         nnotifies;

    // 3D buffer parameters (stored for Get/Set roundtrip)
    float pos3d[3], vel3d[3], cone_ori[3];
    uint32_t cone_in, cone_out, mode3d;
    int32_t cone_out_vol;
    float min_dist, max_dist;
} DsBuf;

typedef struct { ComObj base; DsBuf *parent; } DsSubObj;
typedef struct { ComObj base; } DsEngine;

static pthread_mutex_t ds_mu = PTHREAD_MUTEX_INITIALIZER;
static DsBuf *ds_bufs[DS_MAX_BUFS];
static int ds_nbufs = 0;
static int ds_mixer_started = 0;

static float db_to_gain(int32_t db100) {
    if (db100 <= -10000) return 0.0f;
    if (db100 >= 0) return 1.0f;
    return powf(10.0f, (float)db100 / 2000.0f);
}
static void update_gains(DsBuf *b) {
    float v = db_to_gain(b->vol_db);
    float l = v, r = v;
    if (b->pan_db > 0) l *= db_to_gain(-b->pan_db);
    else if (b->pan_db < 0) r *= db_to_gain(b->pan_db);
    b->gain_l = l;
    b->gain_r = r;
}

static void parse_wfx(DsBuf *b, uint32_t wfx_g) {
    if (!wfx_g) {
        b->tag = 1; b->channels = 2; b->orig_rate = DS_OUT_RATE; b->freq = DS_OUT_RATE;
        b->bits = 16; b->block_align = 4; b->is_float = 0;
        memset(b->wfx_raw, 0, sizeof b->wfx_raw);
        uint16_t tag = 1, ch = 2, align = 4, bits = 16;
        uint32_t rate = DS_OUT_RATE, avg = DS_OUT_RATE * 4;
        memcpy(b->wfx_raw + 0, &tag, 2); memcpy(b->wfx_raw + 2, &ch, 2);
        memcpy(b->wfx_raw + 4, &rate, 4); memcpy(b->wfx_raw + 8, &avg, 4);
        memcpy(b->wfx_raw + 12, &align, 2); memcpy(b->wfx_raw + 14, &bits, 2);
        b->wfx_size = 18;
        return;
    }
    uint16_t cb = rd16(wfx_g + 16);
    uint32_t sz = 18u + cb;
    if (sz > sizeof b->wfx_raw) sz = sizeof b->wfx_raw;
    memcpy(b->wfx_raw, G2H(wfx_g), sz);
    b->wfx_size = sz;
    b->tag = rd16(wfx_g + 0);
    b->channels = rd16(wfx_g + 2);
    b->orig_rate = rd32(wfx_g + 4);
    b->block_align = rd16(wfx_g + 12);
    b->bits = rd16(wfx_g + 14);
    b->is_float = (b->tag == 3);
    if (b->tag == 0xFFFEu && cb >= 22) {
        uint32_t sub = rd32(wfx_g + 24);
        b->is_float = (sub == 3);
        b->tag = (sub == 3) ? 3 : 1;
    }
    if (!b->channels) b->channels = 2;
    if (!b->orig_rate) b->orig_rate = DS_OUT_RATE;
    if (!b->bits) b->bits = 16;
    if (!b->block_align) b->block_align = (uint16_t)(b->channels * (b->bits / 8));
    b->freq = b->orig_rate;
}

static inline float read_sample(const DsBuf *b, const uint8_t *base, uint32_t frame, uint32_t ch) {
    const uint8_t *p = base + (size_t)frame * b->block_align + (size_t)ch * (b->bits / 8);
    if (b->is_float) { float f; memcpy(&f, p, 4); return f; }
    switch (b->bits) {
    case 8:  return ((int)p[0] - 128) * (1.0f / 128.0f);
    case 16: { int16_t s; memcpy(&s, p, 2); return s * (1.0f / 32768.0f); }
    case 24: { int32_t s = (int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24); return s * (1.0f / 2147483648.0f); }
    case 32: { int32_t s; memcpy(&s, p, 4); return s * (1.0f / 2147483648.0f); }
    default: return 0.0f;
    }
}

static void check_notifies(DsBuf *b, uint32_t old_byte, uint32_t new_byte, int wrapped, uint32_t *ev_out, int *nev, int max_ev) {
    for (int i = 0; i < b->nnotifies && *nev < max_ev; i++) {
        uint32_t off = b->notifies[i].offset;
        if (off == DSBPN_OFFSETSTOP) continue;
        int crossed = wrapped ? (off >= old_byte || off < new_byte) : (off >= old_byte && off < new_byte);
        if (crossed && b->notifies[i].event_handle)
            ev_out[(*nev)++] = b->notifies[i].event_handle;
    }
}

// ---------------- AAudio output & mixing thread ----------------
static float ds_ring[DS_RING * 2];
static uint64_t ds_ring_w = 0, ds_ring_r = 0;

#ifdef __ANDROID__
static AAudioStream *ds_stream = NULL;
static aaudio_data_callback_result_t ds_aa_cb(AAudioStream *s, void *user, void *audioData, int32_t numFrames) {
    (void)s; (void)user;
    float *o = (float *)audioData;
    uint64_t r = __atomic_load_n(&ds_ring_r, __ATOMIC_RELAXED);
    uint64_t w = __atomic_load_n(&ds_ring_w, __ATOMIC_ACQUIRE);
    for (int32_t i = 0; i < numFrames; i++) {
        if (r < w) {
            o[2 * i]     = ds_ring[(r % DS_RING) * 2];
            o[2 * i + 1] = ds_ring[(r % DS_RING) * 2 + 1];
            r++;
        } else {
            o[2 * i] = o[2 * i + 1] = 0.0f;
        }
    }
    __atomic_store_n(&ds_ring_r, r, __ATOMIC_RELEASE);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

static int ds_out_open(void) {
    AAudioStreamBuilder *b = NULL;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) return 0;
    AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setSampleRate(b, DS_OUT_RATE);
    AAudioStreamBuilder_setChannelCount(b, 2);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setDataCallback(b, ds_aa_cb, NULL);
    aaudio_result_t r = AAudioStreamBuilder_openStream(b, &ds_stream);
    AAudioStreamBuilder_delete(b);
    if (r != AAUDIO_OK) return 0;
    DSLOGI("AAudio opened: %d Hz ch=%d burst=%d perf=%d",
           AAudioStream_getSampleRate(ds_stream),
           AAudioStream_getChannelCount(ds_stream),
           AAudioStream_getFramesPerBurst(ds_stream),
           AAudioStream_getPerformanceMode(ds_stream));
    return AAudioStream_requestStart(ds_stream) == AAUDIO_OK;
}
#else
static int ds_out_open(void) { return 0; }
#endif

static void *ds_mixer_thread(void *arg) {
    (void)arg;
    int have_out = ds_out_open();
    if (!have_out) DSLOGI("AAudio unavailable: mixing silently");
    float mix[DS_PASS * 2];
    uint32_t events[128];

    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t t0 = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
    uint64_t passes = 0;

    for (;;) {
        if (have_out) {
            while (__atomic_load_n(&ds_ring_w, __ATOMIC_RELAXED) - __atomic_load_n(&ds_ring_r, __ATOMIC_ACQUIRE) > 4 * DS_PASS)
                usleep(8000);
        } else {
            clock_gettime(CLOCK_MONOTONIC, &ts);
            uint64_t now = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
            uint64_t due = t0 + passes * 10000000ull;
            if (due > now) usleep((useconds_t)((due - now) / 1000));
        }
        passes++;

        int held = __atomic_load_n(&rt_audio_hold, __ATOMIC_ACQUIRE) > 0;
        memset(mix, 0, sizeof mix);
        int nev = 0;

        if (!held && ds_nbufs > 0) {
            pthread_mutex_lock(&ds_mu);
            for (int bi = 0; bi < ds_nbufs; bi++) {
                DsBuf *b = ds_bufs[bi];
                if (!b || b->is_primary || !b->playing || !b->pcm || !b->pcm->data_guest || !b->total_frames)
                    continue;
                const uint8_t *src = (const uint8_t *)G2H(b->pcm->data_guest);
                double step = (double)(b->freq ? b->freq : b->orig_rate) / (double)DS_OUT_RATE;
                uint32_t tf = b->total_frames;
                uint32_t ch = b->channels;
                float gl = b->gain_l, gr = b->gain_r;
                uint32_t old_byte = ((uint32_t)b->frame_pos % tf) * b->block_align;
                int wrapped = 0;
                int stopped = 0;

                for (int i = 0; i < DS_PASS; i++) {
                    uint32_t f0 = (uint32_t)b->frame_pos;
                    if (f0 >= tf) {
                        if (b->looping) { f0 %= tf; b->frame_pos -= (double)tf; wrapped = 1; }
                        else { b->playing = 0; b->frame_pos = 0.0; stopped = 1; break; }
                    }
                    uint32_t f1 = (f0 + 1 < tf) ? (f0 + 1) : (b->looping ? 0 : f0);
                    float frac = (float)(b->frame_pos - (double)f0);
                    float sl = 0.0f, sr = 0.0f;
                    if (ch == 1) {
                        float s = read_sample(b, src, f0, 0);
                        float s2 = read_sample(b, src, f1, 0);
                        sl = sr = s + (s2 - s) * frac;
                    } else {
                        float l0 = read_sample(b, src, f0, 0), l1 = read_sample(b, src, f1, 0);
                        float r0 = read_sample(b, src, f0, 1), r1 = read_sample(b, src, f1, 1);
                        sl = l0 + (l1 - l0) * frac;
                        sr = r0 + (r1 - r0) * frac;
                        if (ch >= 3) {
                            float c0 = read_sample(b, src, f0, 2), c1 = read_sample(b, src, f1, 2);
                            float cm = (c0 + (c1 - c0) * frac) * 0.7071f;
                            sl += cm; sr += cm;
                        }
                        if (ch >= 6) {
                            float bl0 = read_sample(b, src, f0, 4), bl1 = read_sample(b, src, f1, 4);
                            float br0 = read_sample(b, src, f0, 5), br1 = read_sample(b, src, f1, 5);
                            sl += (bl0 + (bl1 - bl0) * frac) * 0.7071f;
                            sr += (br0 + (br1 - br0) * frac) * 0.7071f;
                        }
                    }
                    mix[2 * i]     += sl * gl;
                    mix[2 * i + 1] += sr * gr;
                    b->frame_pos += step;
                    if (b->frame_pos >= (double)tf) {
                        if (b->looping) {
                            while (b->frame_pos >= (double)tf) b->frame_pos -= (double)tf;
                            wrapped = 1;
                        } else {
                            b->playing = 0; b->frame_pos = 0.0; stopped = 1; break;
                        }
                    }
                }
                uint32_t new_byte = ((uint32_t)b->frame_pos % tf) * b->block_align;
                if (b->nnotifies > 0) {
                    check_notifies(b, old_byte, new_byte, wrapped, events, &nev, 128);
                    if (stopped) {
                        for (int ni = 0; ni < b->nnotifies && nev < 128; ni++)
                            if (b->notifies[ni].offset == DSBPN_OFFSETSTOP && b->notifies[ni].event_handle)
                                events[nev++] = b->notifies[ni].event_handle;
                    }
                }
            }
            pthread_mutex_unlock(&ds_mu);
        }

        for (int i = 0; i < nev; i++) rt_signal_event(events[i]);

        if (have_out) {
            float ug = (float)__atomic_load_n(&rt_audio_gain_milli, __ATOMIC_ACQUIRE) * 0.001f;
            uint64_t w = __atomic_load_n(&ds_ring_w, __ATOMIC_RELAXED);
            for (int i = 0; i < DS_PASS; i++) {
                float l = mix[2 * i] * ug;
                float r = mix[2 * i + 1] * ug;
                if (l > 1.0f) l = 1.0f; else if (l < -1.0f) l = -1.0f;
                if (r > 1.0f) r = 1.0f; else if (r < -1.0f) r = -1.0f;
                ds_ring[(w % DS_RING) * 2]     = l;
                ds_ring[(w % DS_RING) * 2 + 1] = r;
                w++;
            }
            __atomic_store_n(&ds_ring_w, w, __ATOMIC_RELEASE);
        }
    }
    return NULL;
}

static void start_ds_mixer(void) {
    pthread_mutex_lock(&ds_mu);
    if (!ds_mixer_started) {
        ds_mixer_started = 1;
        pthread_t th;
        pthread_create(&th, NULL, ds_mixer_thread, NULL);
        pthread_detach(th);
    }
    pthread_mutex_unlock(&ds_mu);
}

// ---------------- Sub-interfaces (Notify, 3DBuffer, 3DListener) ----------------
static uint32_t sub_ok(CPU *c, ComObj *s, const ComMethod *m) { (void)c; (void)s; (void)m; return DS_OK; }
static uint32_t sub_Release(CPU *c, ComObj *s, const ComMethod *m) {
    (void)c; (void)m;
    if (__atomic_sub_fetch(&s->refs, 1, __ATOMIC_ACQ_REL) == 0) {
        com_unwrap_free(s);
        free(s);
        return 0;
    }
    return s->refs;
}

static uint32_t notify_SetNotificationPositions(CPU *c, ComObj *s, const ComMethod *m) {
    (void)m;
    DsBuf *b = ((DsSubObj *)s)->parent;
    uint32_t count = M(1), arr = M(2);
    if (count > DS_MAX_NOTIFYS) count = DS_MAX_NOTIFYS;
    pthread_mutex_lock(&ds_mu);
    b->nnotifies = (int)count;
    for (uint32_t i = 0; i < count; i++) {
        b->notifies[i].offset = rd32(arr + i * 8);
        b->notifies[i].event_handle = rd32(arr + i * 8 + 4);
    }
    pthread_mutex_unlock(&ds_mu);
    return DS_OK;
}
static const ComMethod dsnotify_m[] = {
    {"QueryInterface", 3, com_QueryInterface, 0, 0, 0},
    {"AddRef", 1, com_AddRef, 0, 0, 0},
    {"Release", 1, sub_Release, 0, 0, 0},
    {"SetNotificationPositions", 3, notify_SetNotificationPositions, 0, 0, 0},
};
static ComClass dsnotify_cls = {"IDirectSoundNotify", 4, dsnotify_m, 0, NULL};

static const ComMethod ds3dbuf_m[] = {
    {"QueryInterface", 3, com_QueryInterface, 0, 0, 0}, {"AddRef", 1, com_AddRef, 0, 0, 0}, {"Release", 1, sub_Release, 0, 0, 0},
    {"GetAllParameters", 2, sub_ok, 0, 0, 0}, {"GetConeAngles", 3, sub_ok, 0, 0, 0}, {"GetConeOrientation", 2, sub_ok, 0, 0, 0},
    {"GetConeOutsideVolume", 2, sub_ok, 0, 0, 0}, {"GetMaxDistance", 2, sub_ok, 0, 0, 0}, {"GetMinDistance", 2, sub_ok, 0, 0, 0},
    {"GetMode", 2, sub_ok, 0, 0, 0}, {"GetPosition", 2, sub_ok, 0, 0, 0}, {"GetVelocity", 2, sub_ok, 0, 0, 0},
    {"SetAllParameters", 3, sub_ok, 0, 0, 0}, {"SetConeAngles", 4, sub_ok, 0, 0, 0}, {"SetConeOrientation", 5, sub_ok, 0, 0, 0},
    {"SetConeOutsideVolume", 3, sub_ok, 0, 0, 0}, {"SetMaxDistance", 3, sub_ok, 0, 0, 0}, {"SetMinDistance", 3, sub_ok, 0, 0, 0},
    {"SetMode", 3, sub_ok, 0, 0, 0}, {"SetPosition", 5, sub_ok, 0, 0, 0}, {"SetVelocity", 5, sub_ok, 0, 0, 0},
};
static ComClass ds3dbuf_cls = {"IDirectSound3DBuffer", sizeof ds3dbuf_m / sizeof *ds3dbuf_m, ds3dbuf_m, 0, NULL};

static const ComMethod ds3dlst_m[] = {
    {"QueryInterface", 3, com_QueryInterface, 0, 0, 0}, {"AddRef", 1, com_AddRef, 0, 0, 0}, {"Release", 1, sub_Release, 0, 0, 0},
    {"GetAllParameters", 2, sub_ok, 0, 0, 0}, {"GetDistanceFactor", 2, sub_ok, 0, 0, 0}, {"GetDopplerFactor", 2, sub_ok, 0, 0, 0},
    {"GetOrientation", 3, sub_ok, 0, 0, 0}, {"GetPosition", 2, sub_ok, 0, 0, 0}, {"GetRolloffFactor", 2, sub_ok, 0, 0, 0},
    {"GetVelocity", 2, sub_ok, 0, 0, 0}, {"SetAllParameters", 3, sub_ok, 0, 0, 0}, {"SetDistanceFactor", 3, sub_ok, 0, 0, 0},
    {"SetDopplerFactor", 3, sub_ok, 0, 0, 0}, {"SetOrientation", 8, sub_ok, 0, 0, 0}, {"SetPosition", 5, sub_ok, 0, 0, 0},
    {"SetRolloffFactor", 3, sub_ok, 0, 0, 0}, {"SetVelocity", 5, sub_ok, 0, 0, 0}, {"CommitDeferredSettings", 1, sub_ok, 0, 0, 0},
};
static ComClass ds3dlst_cls = {"IDirectSound3DListener", sizeof ds3dlst_m / sizeof *ds3dlst_m, ds3dlst_m, 0, NULL};

// ---------------- IDirectSoundBuffer / IDirectSoundBuffer8 ----------------
static uint32_t dsb_QueryInterface(CPU *c, ComObj *s, const ComMethod *m) {
    (void)m;
    uint32_t riid = M(1), ppv = M(2);
    if (!riid || !ppv) return E_INVALIDARG;
    const uint8_t *g = (const uint8_t *)G2H(riid);
    // IID_IDirectSoundNotify {b0210783-89cd-11d0-af08-00a0c925cd16}
    static const uint8_t iid_notify[16] = {0x83,0x07,0x21,0xb0, 0xcd,0x89, 0xd0,0x11, 0xaf,0x08, 0x00,0xa0,0xc9,0x25,0xcd,0x16};
    // IID_IDirectSound3DBuffer {279afa86-4981-11ce-a521-0020af0be560}
    static const uint8_t iid_3dbuf[16]  = {0x86,0xfa,0x9a,0x27, 0x81,0x49, 0xce,0x11, 0xa5,0x21, 0x00,0x20,0xaf,0x0b,0xe5,0x60};
    // IID_IDirectSound3DListener {279afa84-4981-11ce-a521-0020af0be560}
    static const uint8_t iid_3dlst[16]  = {0x84,0xfa,0x9a,0x27, 0x81,0x49, 0xce,0x11, 0xa5,0x21, 0x00,0x20,0xaf,0x0b,0xe5,0x60};
    if (!memcmp(g, iid_notify, 16)) {
        DsSubObj *o = calloc(1, sizeof *o); o->parent = (DsBuf *)s;
        wr32(ppv, com_wrap(&o->base, &dsnotify_cls));
        return DS_OK;
    }
    if (!memcmp(g, iid_3dbuf, 16)) {
        DsSubObj *o = calloc(1, sizeof *o); o->parent = (DsBuf *)s;
        wr32(ppv, com_wrap(&o->base, &ds3dbuf_cls));
        return DS_OK;
    }
    if (!memcmp(g, iid_3dlst, 16)) {
        DsSubObj *o = calloc(1, sizeof *o); o->parent = (DsBuf *)s;
        wr32(ppv, com_wrap(&o->base, &ds3dlst_cls));
        return DS_OK;
    }
    // IDirectSoundBuffer, IDirectSoundBuffer8, IUnknown -> self
    com_addref(s);
    wr32(ppv, s->guest);
    return DS_OK;
}

static uint32_t dsb_Release(CPU *c, ComObj *s, const ComMethod *m) {
    (void)c; (void)m;
    if (__atomic_sub_fetch(&s->refs, 1, __ATOMIC_ACQ_REL) == 0) {
        DsBuf *b = (DsBuf *)s;
        pthread_mutex_lock(&ds_mu);
        for (int i = 0; i < ds_nbufs; i++) {
            if (ds_bufs[i] == b) { ds_bufs[i] = ds_bufs[--ds_nbufs]; break; }
        }
        pthread_mutex_unlock(&ds_mu);
        if (b->pcm) {
            if (__atomic_sub_fetch(&b->pcm->refs, 1, __ATOMIC_ACQ_REL) == 0) {
                if (b->pcm->data_guest) gfree(b->pcm->data_guest);
                free(b->pcm);
            }
        }
        com_unwrap_free(s);
        free(b);
        return 0;
    }
    return s->refs;
}

static uint32_t dsb_GetCaps(CPU *c, ComObj *s, const ComMethod *m) {
    (void)m;
    DsBuf *b = (DsBuf *)s;
    uint32_t p = M(1);
    if (!p) return E_INVALIDARG;
    wr32(p + 0, 20);
    wr32(p + 4, b->caps_flags);
    wr32(p + 8, b->bytes);
    wr32(p + 12, 0);
    wr32(p + 16, 0);
    return DS_OK;
}

static uint32_t dsb_GetCurrentPosition(CPU *c, ComObj *s, const ComMethod *m) {
    (void)m;
    DsBuf *b = (DsBuf *)s;
    pthread_mutex_lock(&ds_mu);
    uint32_t play_b = 0, write_b = 0;
    if (b->bytes && b->total_frames) {
        uint32_t f = (uint32_t)b->frame_pos % b->total_frames;
        play_b = f * b->block_align;
        uint32_t lead = ((b->freq ? b->freq : DS_OUT_RATE) / 100) * b->block_align; // ~10ms ahead
        if (lead < b->block_align * 4u) lead = b->block_align * 4u;
        write_b = b->playing ? ((play_b + lead) % b->bytes) : play_b;
    }
    pthread_mutex_unlock(&ds_mu);
    if (M(1)) wr32(M(1), play_b);
    if (M(2)) wr32(M(2), write_b);
    return DS_OK;
}

static uint32_t dsb_GetFormat(CPU *c, ComObj *s, const ComMethod *m) {
    (void)m;
    DsBuf *b = (DsBuf *)s;
    uint32_t dst = M(1), alloc = M(2), written = M(3);
    if (written) wr32(written, b->wfx_size);
    if (dst && alloc) {
        uint32_t n = alloc < b->wfx_size ? alloc : b->wfx_size;
        memcpy(G2H(dst), b->wfx_raw, n);
    }
    return DS_OK;
}

static uint32_t dsb_GetVolume(CPU *c, ComObj *s, const ComMethod *m) { (void)m; if (M(1)) wr32(M(1), (uint32_t)((DsBuf *)s)->vol_db); return DS_OK; }
static uint32_t dsb_GetPan(CPU *c, ComObj *s, const ComMethod *m) { (void)m; if (M(1)) wr32(M(1), (uint32_t)((DsBuf *)s)->pan_db); return DS_OK; }
static uint32_t dsb_GetFrequency(CPU *c, ComObj *s, const ComMethod *m) { (void)m; if (M(1)) wr32(M(1), ((DsBuf *)s)->freq); return DS_OK; }
static uint32_t dsb_GetStatus(CPU *c, ComObj *s, const ComMethod *m) {
    (void)m;
    DsBuf *b = (DsBuf *)s;
    uint32_t st = 0;
    if (b->playing) { st |= DSBSTATUS_PLAYING; if (b->looping) st |= DSBSTATUS_LOOPING; }
    if (M(1)) wr32(M(1), st);
    return DS_OK;
}
static uint32_t dsb_Lock(CPU *c, ComObj *s, const ComMethod *m) {
    (void)m;
    DsBuf *b = (DsBuf *)s;
    uint32_t off = M(1), req = M(2), p1 = M(3), b1 = M(4), p2 = M(5), b2 = M(6), flags = M(7);
    if (!b->pcm || !b->pcm->data_guest || !b->bytes) return E_INVALIDARG;
    pthread_mutex_lock(&ds_mu);
    if (flags & DSBLOCK_FROMWRITECURSOR) {
        uint32_t f = b->total_frames ? ((uint32_t)b->frame_pos % b->total_frames) : 0;
        uint32_t play_b = f * b->block_align;
        uint32_t lead = ((b->freq ? b->freq : DS_OUT_RATE) / 100) * b->block_align;
        off = b->playing ? ((play_b + lead) % b->bytes) : play_b;
    }
    if (flags & DSBLOCK_ENTIREBUFFER) req = b->bytes;
    if (off >= b->bytes) off %= b->bytes;
    if (req > b->bytes) req = b->bytes;
    uint32_t first = b->bytes - off;
    if (first > req) first = req;
    uint32_t second = req - first;
    uint32_t base = b->pcm->data_guest;
    pthread_mutex_unlock(&ds_mu);
    if (p1) wr32(p1, base + off);
    if (b1) wr32(b1, first);
    if (p2) wr32(p2, second ? base : 0);
    if (b2) wr32(b2, second);
    return DS_OK;
}
static uint32_t dsb_Play(CPU *c, ComObj *s, const ComMethod *m) {
    (void)m;
    DsBuf *b = (DsBuf *)s;
    pthread_mutex_lock(&ds_mu);
    b->playing = 1;
    b->looping = (M(3) & DSBPLAY_LOOPING) != 0;
    pthread_mutex_unlock(&ds_mu);
    return DS_OK;
}
static uint32_t dsb_SetCurrentPosition(CPU *c, ComObj *s, const ComMethod *m) {
    (void)m;
    DsBuf *b = (DsBuf *)s;
    uint32_t pos = M(1);
    pthread_mutex_lock(&ds_mu);
    if (b->block_align && b->bytes) b->frame_pos = (double)((pos % b->bytes) / b->block_align);
    pthread_mutex_unlock(&ds_mu);
    return DS_OK;
}
static uint32_t dsb_SetFormat(CPU *c, ComObj *s, const ComMethod *m) {
    (void)m;
    DsBuf *b = (DsBuf *)s;
    pthread_mutex_lock(&ds_mu);
    parse_wfx(b, M(1));
    pthread_mutex_unlock(&ds_mu);
    return DS_OK;
}
static uint32_t dsb_SetVolume(CPU *c, ComObj *s, const ComMethod *m) {
    (void)m;
    DsBuf *b = (DsBuf *)s;
    int32_t v = (int32_t)M(1);
    if (v < -10000) v = -10000;
    if (v > 0) v = 0;
    b->vol_db = v;
    update_gains(b);
    return DS_OK;
}
static uint32_t dsb_SetPan(CPU *c, ComObj *s, const ComMethod *m) {
    (void)m;
    DsBuf *b = (DsBuf *)s;
    int32_t p = (int32_t)M(1);
    if (p < -10000) p = -10000;
    if (p > 10000) p = 10000;
    b->pan_db = p;
    update_gains(b);
    return DS_OK;
}
static uint32_t dsb_SetFrequency(CPU *c, ComObj *s, const ComMethod *m) {
    (void)m;
    DsBuf *b = (DsBuf *)s;
    uint32_t f = M(1);
    b->freq = f ? f : b->orig_rate;
    return DS_OK;
}
static uint32_t dsb_Stop(CPU *c, ComObj *s, const ComMethod *m) {
    (void)c; (void)m;
    DsBuf *b = (DsBuf *)s;
    uint32_t evs[DS_MAX_NOTIFYS]; int nev = 0;
    pthread_mutex_lock(&ds_mu);
    int was = b->playing;
    b->playing = 0;
    if (was) {
        for (int i = 0; i < b->nnotifies; i++)
            if (b->notifies[i].offset == DSBPN_OFFSETSTOP && b->notifies[i].event_handle)
                evs[nev++] = b->notifies[i].event_handle;
    }
    pthread_mutex_unlock(&ds_mu);
    for (int i = 0; i < nev; i++) rt_signal_event(evs[i]);
    return DS_OK;
}
static uint32_t dsb_SetFX(CPU *c, ComObj *s, const ComMethod *m) {
    (void)s; (void)m;
    uint32_t cnt = M(1), res = M(3);
    if (res) for (uint32_t i = 0; i < cnt; i++) wr32(res + i * 4, 1); // DSFXR_LOCSOFTWARE
    return DS_OK;
}
static uint32_t dsb_GetObjectInPath(CPU *c, ComObj *s, const ComMethod *m) {
    (void)s; (void)m;
    if (M(4)) wr32(M(4), 0);
    return E_NOINTERFACE;
}

static const ComMethod dsbuf_m[] = {
    {"QueryInterface", 3, dsb_QueryInterface, 0, 0, 0},
    {"AddRef", 1, com_AddRef, 0, 0, 0},
    {"Release", 1, dsb_Release, 0, 0, 0},
    {"GetCaps", 2, dsb_GetCaps, 0, 0, 0},
    {"GetCurrentPosition", 3, dsb_GetCurrentPosition, 0, 0, 0},
    {"GetFormat", 4, dsb_GetFormat, 0, 0, 0},
    {"GetVolume", 2, dsb_GetVolume, 0, 0, 0},
    {"GetPan", 2, dsb_GetPan, 0, 0, 0},
    {"GetFrequency", 2, dsb_GetFrequency, 0, 0, 0},
    {"GetStatus", 2, dsb_GetStatus, 0, 0, 0},
    {"Initialize", 3, sub_ok, 0, 0, 0},
    {"Lock", 8, dsb_Lock, 0, 0, 0},
    {"Play", 4, dsb_Play, 0, 0, 0},
    {"SetCurrentPosition", 2, dsb_SetCurrentPosition, 0, 0, 0},
    {"SetFormat", 2, dsb_SetFormat, 0, 0, 0},
    {"SetVolume", 2, dsb_SetVolume, 0, 0, 0},
    {"SetPan", 2, dsb_SetPan, 0, 0, 0},
    {"SetFrequency", 2, dsb_SetFrequency, 0, 0, 0},
    {"Stop", 1, dsb_Stop, 0, 0, 0},
    {"Unlock", 5, sub_ok, 0, 0, 0},
    {"Restore", 1, sub_ok, 0, 0, 0},
    {"SetFX", 4, dsb_SetFX, 0, 0, 0},
    {"AcquireResources", 4, sub_ok, 0, 0, 0},
    {"GetObjectInPath", 5, dsb_GetObjectInPath, 0, 0, 0},
};
static ComClass dsbuf_cls = {"IDirectSoundBuffer8", sizeof dsbuf_m / sizeof *dsbuf_m, dsbuf_m, 0, NULL};

// ---------------- IDirectSound8 ----------------
static uint32_t ds_QueryInterface(CPU *c, ComObj *s, const ComMethod *m) {
    (void)m;
    com_addref(s);
    if (M(2)) wr32(M(2), s->guest);
    return DS_OK;
}
static uint32_t ds_CreateSoundBuffer(CPU *c, ComObj *s, const ComMethod *m) {
    (void)s; (void)m;
    uint32_t desc = M(1), out = M(2);
    if (!desc || !out) return E_INVALIDARG;
    uint32_t flags = rd32(desc + 4);
    uint32_t bytes = rd32(desc + 8);
    uint32_t wfx_g = rd32(desc + 16);

    DsBuf *b = calloc(1, sizeof *b);
    b->caps_flags = flags;
    b->is_primary = (flags & DSBCAPS_PRIMARYBUFFER) != 0;
    parse_wfx(b, wfx_g);
    b->vol_db = 0;
    b->pan_db = 0;
    update_gains(b);

    if (!b->is_primary) {
        if (bytes < 64) bytes = 64;
        b->bytes = bytes;
        b->total_frames = b->block_align ? (bytes / b->block_align) : 0;
        b->pcm = calloc(1, sizeof(SharedPcm));
        b->pcm->data_guest = gcalloc(1, bytes);
        b->pcm->bytes = bytes;
        b->pcm->refs = 1;
        pthread_mutex_lock(&ds_mu);
        if (ds_nbufs < DS_MAX_BUFS) ds_bufs[ds_nbufs++] = b;
        pthread_mutex_unlock(&ds_mu);
        start_ds_mixer();
    }
    wr32(out, com_wrap(&b->base, &dsbuf_cls));
    DSLOGI("CreateSoundBuffer(%s, %u bytes, %u Hz, %u ch, %u bit) -> 0x%x",
           b->is_primary ? "primary" : "secondary", b->bytes, b->orig_rate, b->channels, b->bits, rd32(out));
    return DS_OK;
}
static uint32_t ds_GetCaps(CPU *c, ComObj *s, const ComMethod *m) {
    (void)s; (void)m;
    uint32_t p = M(1);
    if (!p) return E_INVALIDARG;
    uint32_t sz = rd32(p);
    if (sz < 96) sz = 96;
    memset(G2H(p + 4), 0, sz - 4);
    wr32(p + 4, 0x00000F1Fu);  // PRIMARY/SECONDARY MONO/STEREO 8/16BIT + CONTINUOUSRATE
    wr32(p + 8, 100);          // dwMinSecondarySampleRate
    wr32(p + 12, 200000);      // dwMaxSecondarySampleRate
    wr32(p + 16, 1);           // dwPrimaryBuffers
    wr32(p + 20, 64);          // dwMaxHwMixingAllBuffers
    wr32(p + 24, 64);          // dwMaxHwMixingStaticBuffers
    wr32(p + 28, 64);          // dwMaxHwMixingStreamingBuffers
    wr32(p + 32, 64);          // dwFreeHwMixingAllBuffers
    wr32(p + 36, 64);
    wr32(p + 40, 64);
    wr32(p + 44, 64);          // 3D buffers
    wr32(p + 48, 64);
    wr32(p + 52, 64);
    wr32(p + 56, 64);
    wr32(p + 60, 64);
    wr32(p + 64, 64);
    wr32(p + 68, 32 * 1024 * 1024); // dwTotalHwMemBytes
    wr32(p + 72, 32 * 1024 * 1024); // dwFreeHwMemBytes
    wr32(p + 76, 32 * 1024 * 1024); // dwMaxContigFreeHwMemBytes
    return DS_OK;
}
static uint32_t ds_DuplicateSoundBuffer(CPU *c, ComObj *s, const ComMethod *m) {
    (void)s; (void)m;
    uint32_t orig_g = M(1), out = M(2);
    if (!orig_g || !out) return E_INVALIDARG;
    DsBuf *orig = (DsBuf *)com_host(orig_g);
    if (!orig) return E_INVALIDARG;
    DsBuf *dup = calloc(1, sizeof *dup);
    memcpy(dup, orig, sizeof *dup);
    memset(&dup->base, 0, sizeof dup->base);
    dup->playing = 0;
    dup->frame_pos = 0.0;
    dup->nnotifies = 0;
    if (dup->pcm) __atomic_add_fetch(&dup->pcm->refs, 1, __ATOMIC_ACQ_REL);
    pthread_mutex_lock(&ds_mu);
    if (!dup->is_primary && ds_nbufs < DS_MAX_BUFS) ds_bufs[ds_nbufs++] = dup;
    pthread_mutex_unlock(&ds_mu);
    wr32(out, com_wrap(&dup->base, &dsbuf_cls));
    return DS_OK;
}
static uint32_t ds_GetSpeakerConfig(CPU *c, ComObj *s, const ComMethod *m) { (void)s; (void)m; if (M(1)) wr32(M(1), 2); return DS_OK; }
static uint32_t ds_VerifyCertification(CPU *c, ComObj *s, const ComMethod *m) { (void)s; (void)m; if (M(1)) wr32(M(1), 0); return DS_OK; }

static const ComMethod ds8_m[] = {
    {"QueryInterface", 3, ds_QueryInterface, 0, 0, 0},
    {"AddRef", 1, com_AddRef, 0, 0, 0},
    {"Release", 1, com_Release, 0, 0, 0},
    {"CreateSoundBuffer", 4, ds_CreateSoundBuffer, 0, 0, 0},
    {"GetCaps", 2, ds_GetCaps, 0, 0, 0},
    {"DuplicateSoundBuffer", 3, ds_DuplicateSoundBuffer, 0, 0, 0},
    {"SetCooperativeLevel", 3, sub_ok, 0, 0, 0},
    {"Compact", 1, sub_ok, 0, 0, 0},
    {"GetSpeakerConfig", 2, ds_GetSpeakerConfig, 0, 0, 0},
    {"SetSpeakerConfig", 2, sub_ok, 0, 0, 0},
    {"Initialize", 2, sub_ok, 0, 0, 0},
    {"VerifyCertification", 2, ds_VerifyCertification, 0, 0, 0},
};
static ComClass ds8_cls = {"IDirectSound8", sizeof ds8_m / sizeof *ds8_m, ds8_m, 0, NULL};

// DirectSoundCreate8 (dsound.dll ordinal 11) and DirectSoundCreate (ordinal 1)
SHIM(dsound_ord11, 3) {
    uint32_t ppds = ARG(1);
    if (!ppds) return E_INVALIDARG;
    DsEngine *e = calloc(1, sizeof *e);
    wr32(ppds, com_wrap(&e->base, &ds8_cls));
    DSLOGI("DirectSoundCreate8 -> 0x%x", rd32(ppds));
    return DS_OK;
}
void I_dsound_DirectSoundCreate8(CPU *c) { I_dsound_ord11(c); }
void I_dsound_ord1(CPU *c) { I_dsound_ord11(c); }
void I_dsound_DirectSoundCreate(CPU *c) { I_dsound_ord11(c); }

// Satisfies misc.c ole32_CoCreateInstance hook (and supports CLSID_DirectSound8 / CLSID_DirectSound via COM)
int xaudio2_cocreate(const uint8_t *clsid, uint32_t ppv) {
    if (!clsid || !ppv) return 0;
    // CLSID_DirectSound8 {3901cc3f-84b5-4fa4-ba35-aa8172b8a09b}
    static const uint8_t clsid_ds8[16] = {0x3f,0xcc,0x01,0x39, 0xb5,0x84, 0xa4,0x4f, 0xba,0x35, 0xaa,0x81,0x72,0xb8,0xa0,0x9b};
    // CLSID_DirectSound  {47d4d946-62e8-11cf-93bc-444553540000}
    static const uint8_t clsid_ds[16]  = {0x46,0xd9,0xd4,0x47, 0xe8,0x62, 0xcf,0x11, 0x93,0xbc, 0x44,0x45,0x53,0x54,0x00,0x00};
    if (!memcmp(clsid, clsid_ds8, 16) || !memcmp(clsid, clsid_ds, 16)) {
        DsEngine *e = calloc(1, sizeof *e);
        wr32(ppv, com_wrap(&e->base, &ds8_cls));
        DSLOGI("CoCreateInstance(CLSID_DirectSound8) -> 0x%x", rd32(ppv));
        return 1;
    }
    return 0;
}

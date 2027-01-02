// Direct3D 9 bridge for Devil May Cry 4 (Vanilla DX9) on Android (arm64-v8a / Vulkan):
// Bridges 32-bit guest D3D9 COM calls to 64-bit host DXVK (libdxvk_d3d9.so) using DXVK's
// Host WSI backed by Android's ANativeWindow (VK_KHR_android_surface).
//
// Snapdragon (Adreno) & Dimensity (Mali-G57/G615) Optimizations:
//  - DXVK D3D9 TBDR tuning: tilerMode, cachedWriteOnlyBuffers, floatEmulation=False,
//    useFP16=True, lenientClear, countLosableResources=False, deviceLocalConstantBuffers=False.
//  - Hardware BC1-5 -> ASTC 4x4 (DXT1-5) & EAC R11/RG11 (ATI1/2) transcoder for Mali GPUs
//    without HW textureCompressionBC (4x less VRAM & texture bandwidth than RGBA8; zero cost on Adreno).
//  - Mobile cool resolutions (360p / 480p / 540p / 576p / 648p .. 1080p) exposed to PC Settings.
//  - Full D3D9 state-binding & VS/PS float/bool/int constant deduplication cache + direct fast-paths.
//  - 64 KiB mprotect + SIGSEGV dirty-chunk tracker for large D3DLOCK_DISCARD vertex/index buffers.
//  - Startup Shader & PSO Pre-Compiler (dxvk/dmc4_shader_bank.bin -> vk_pipeline_cache.bin) with
//    live startup progress reporting and automatic cache saving (post-prewarm, post-burst, onPause).
//  - Zero-spin clock_nanosleep(TIMER_ABSTIME) FPS limiter + work-only ADPF hints.

#include <vulkan/vulkan.h>
#include <windows.h>
#include <d3d9.h>
#include <dlfcn.h>
#include <errno.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <dirent.h>
#include <time.h>
#include <android/log.h>
#include <android/native_window.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "native/wsi/native_host.h"
#include "bc_transcode.h"

extern "C" {
#include "com32.h"
}

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO,  "DMC4D3D9", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "DMC4D3D9", __VA_ARGS__)

#ifndef D3DFMT_ATI1
#define D3DFMT_ATI1 ((D3DFORMAT)MAKEFOURCC('A', 'T', 'I', '1'))
#endif
#ifndef D3DFMT_ATI2
#define D3DFMT_ATI2 ((D3DFORMAT)MAKEFOURCC('A', 'T', 'I', '2'))
#endif

// ---- Android ANativeWindow, FPS & Telemetry state ----
static std::mutex g_win_mu;
static ANativeWindow *g_android_window = nullptr;
static uint32_t g_panel_w = 1920, g_panel_h = 1080;    // Physical landscape panel size
static uint32_t g_surf_geom_w = 0, g_surf_geom_h = 0;  // Active ANativeWindow_setBuffersGeometry size (panel-aspect-matched)
static std::atomic<uint32_t> g_surf_w_atom { 0 };
static std::atomic<uint32_t> g_surf_h_atom { 0 };
static volatile float g_live_fps = 0.0f;
static volatile int64_t g_present_count = 0;
static uint32_t g_bb_w = 1280, g_bb_h = 720;
static bool g_bb_ready = false;
static uint32_t g_perf_draws = 0;
static uint64_t g_tk_d3d = 0, g_tk_pres = 0;

static std::atomic<int> g_opt_fps_cap         { 0 };
static std::atomic<int> g_opt_aniso           { 0 };
static std::atomic<int> g_opt_async_shaders   { 1 };
static std::atomic<int> g_opt_mip_bias_tenths { 0 };
static std::atomic<int> g_opt_thermal_mode    { 1 };
static std::atomic<int> g_opt_res_w           { 0 };
static std::atomic<int> g_opt_res_h           { 0 };
static std::atomic<int> g_opt_aspect_mode     { 0 };   // 0=Fit (Original Aspect), 1=Stretch (Full Screen)

static bool g_hw_bc_support   = true;
static bool g_hw_astc_support = false;
static bool g_hw_eac_support  = false;
static bool g_gpu_is_mali     = false;
static bool g_gpu_is_turnip   = false;
static bool g_recording_stateblock = false;
static char g_gpu_info_str[256] = "Probing Vulkan GPU...";
static std::mutex g_gpu_info_mu;

static std::mutex g_snap_mu;
static float g_snap[12] = {}; // fps, fms, guest_ms, d3d_ms, pres_ms, bb_w, bb_h, draws, sh_done, sh_tot, sh_cached, cache_kb

// Startup pre-compilation live progress (polled by MainActivity shader HUD)
static std::atomic<int> g_prewarm_active   { 0 };
static std::atomic<int> g_prewarm_done     { 0 };
static std::atomic<int> g_prewarm_total    { 0 };
static std::atomic<int> g_prewarm_compiled { 0 };

// ---- 64 KiB mprotect + SIGSEGV dirty-chunk tracker for large D3DLOCK_DISCARD buffers ----
static constexpr uint32_t DIRTY_CHUNK_SHIFT = 16;             // 64 KiB (multiple of 4KB & 16KB pages)
static constexpr uint32_t DIRTY_CHUNK_SIZE  = 1u << DIRTY_CHUNK_SHIFT;
static constexpr uint32_t DIRTY_MIN_BYTES   = 512u * 1024u;   // Track large dynamic ring buffers >= 512 KB (avoids TLB shootdown on medium VBs)
static constexpr uint32_t DIRTY_MAX_CHUNKS  = 512u;           // Up to 32 MB per buffer
static constexpr uint32_t DIRTY_MAX_SLOTS   = 32u;

struct TrackedRegion {
    std::atomic<int> active { 0 };
    uintptr_t base = 0;
    uintptr_t end  = 0;
    uint32_t  nchunks = 0;
    uint64_t  dirty_bits[DIRTY_MAX_CHUNKS / 64] = {};
};
static TrackedRegion g_tracked[DIRTY_MAX_SLOTS];
static std::mutex    g_tracked_mu;

static inline uint64_t now_ns() {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
static inline __attribute__((always_inline)) uint64_t fast_ticks() {
#if defined(__aarch64__)
    uint64_t v;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v));
    return v;
#else
    return now_ns();
#endif
}
static double tick_to_ms_factor() {
#if defined(__aarch64__)
    static double factor = 0.0;
    if (__builtin_expect(factor == 0.0, 0)) {
        uint64_t f = 0;
        __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f));
        factor = f ? (1000.0 / (double)f) : 1e-6;
    }
    return factor;
#else
    return 1e-6;
#endif
}

static uint64_t fnv1a_64(const void *data, size_t n) {
    const uint8_t *p = (const uint8_t *)data;
    uint64_t h = 14695981039346656037ull;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ull; }
    return h ? h : 1ull;
}

extern "C" int dmc4_handle_dirty_page_fault(void *fault_addr) {
    uintptr_t a = (uintptr_t)fault_addr;
    for (uint32_t i = 0; i < DIRTY_MAX_SLOTS; i++) {
        if (g_tracked[i].active.load(std::memory_order_acquire) != 1) continue;
        uintptr_t base = g_tracked[i].base;
        uintptr_t end  = g_tracked[i].end;
        if (a >= base && a < end) {
            uint32_t chunk = (uint32_t)((a - base) >> DIRTY_CHUNK_SHIFT);
            if (chunk < g_tracked[i].nchunks) {
                void *page = (void *)(base + ((uintptr_t)chunk << DIRTY_CHUNK_SHIFT));
                mprotect(page, DIRTY_CHUNK_SIZE, PROT_READ | PROT_WRITE);
                __atomic_fetch_or(&g_tracked[i].dirty_bits[chunk >> 6],
                                  1ULL << (chunk & 63), __ATOMIC_RELEASE);
                return 1;
            }
        }
    }
    return 0;
}

// ---- Redundant D3D9 state-binding & shader-constant cache ----
static std::atomic<uint32_t> g_scache_gen { 1 };

static inline int map_sampler_idx(uint32_t s) {
    if (s < 16u) return (int)s;
    if (s >= 256u && s <= 260u) return 16 + (int)(s - 256u);
    return -1;
}

struct D3D9StateCache {
    static constexpr uint32_t INV = 0xFFFFFFFFu;
    uint32_t seen_gen = 0;
    uint32_t vs = INV, ps = INV, decl = INV, ib = INV, fvf = INV;
    uint64_t vs_hash = 0, ps_hash = 0, decl_hash = 0;
    uint32_t rs[256];
    uint8_t  rs_valid[256];
    uint32_t samp[21][16];
    uint8_t  samp_valid[21][16];
    uint32_t tss[8][33];
    uint8_t  tss_valid[8][33];
    uint32_t tex[21];
    uint32_t vb[16], vb_off[16], vb_stride[16], vb_freq[16];
    uint8_t  vb_freq_valid[16];
    float    vs_c[256 * 4];
    uint64_t vs_c_mask[4];
    float    ps_c[224 * 4];
    uint64_t ps_c_mask[4];
    int32_t  vs_b[16], ps_b[16];
    uint8_t  vs_b_valid[16], ps_b_valid[16];
    int32_t  vs_i[16 * 4], ps_i[16 * 4];
    uint8_t  vs_i_valid[16], ps_i_valid[16];
    D3DVIEWPORT9 vp = {};
    bool     vp_valid = false;
    RECT     sc = {};
    bool     sc_valid = false;
    bool     pso_dirty = true;
    uint32_t last_prim_type = INV;

    static inline bool mask_all_set(const uint64_t m[4], uint32_t start, uint32_t cnt) {
        uint32_t end = start + cnt;
        uint32_t w0 = start >> 6, w1 = (end - 1u) >> 6;
        if (__builtin_expect(w0 == w1, 1)) {
            uint64_t bits = (cnt == 64u) ? ~0ULL : (((1ULL << cnt) - 1ULL) << (start & 63u));
            return (m[w0] & bits) == bits;
        }
        uint64_t head = ~0ULL << (start & 63u);
        if ((m[w0] & head) != head) return false;
        for (uint32_t w = w0 + 1u; w < w1; w++) if (m[w] != ~0ULL) return false;
        uint32_t rem = end & 63u;
        uint64_t tail = rem ? ((1ULL << rem) - 1ULL) : ~0ULL;
        return (m[w1] & tail) == tail;
    }
    static inline void mask_set_range(uint64_t m[4], uint32_t start, uint32_t cnt) {
        uint32_t end = start + cnt;
        uint32_t w0 = start >> 6, w1 = (end - 1u) >> 6;
        if (__builtin_expect(w0 == w1, 1)) {
            uint64_t bits = (cnt == 64u) ? ~0ULL : (((1ULL << cnt) - 1ULL) << (start & 63u));
            m[w0] |= bits;
            return;
        }
        m[w0] |= (~0ULL << (start & 63u));
        for (uint32_t w = w0 + 1u; w < w1; w++) m[w] = ~0ULL;
        uint32_t rem = end & 63u;
        m[w1] |= rem ? ((1ULL << rem) - 1ULL) : ~0ULL;
    }

    void invalidate() {
        vs = ps = decl = ib = fvf = INV;
        vs_hash = ps_hash = decl_hash = 0;
        memset(rs_valid, 0, sizeof rs_valid);
        memset(samp_valid, 0, sizeof samp_valid);
        memset(tss_valid, 0, sizeof tss_valid);
        memset(tex, 0xFF, sizeof tex);
        memset(vb, 0xFF, sizeof vb);
        memset(vb_off, 0, sizeof vb_off);
        memset(vb_stride, 0, sizeof vb_stride);
        memset(vb_freq_valid, 0, sizeof vb_freq_valid);
        memset(vs_c_mask, 0, sizeof vs_c_mask);
        memset(ps_c_mask, 0, sizeof ps_c_mask);
        memset(vs_b_valid, 0, sizeof vs_b_valid);
        memset(ps_b_valid, 0, sizeof ps_b_valid);
        memset(vs_i_valid, 0, sizeof vs_i_valid);
        memset(ps_i_valid, 0, sizeof ps_i_valid);
        vp_valid = false;
        sc_valid = false;
        pso_dirty = true;
        last_prim_type = INV;
    }
    inline void sync() {
        uint32_t gen = g_scache_gen.load(std::memory_order_acquire);
        if (__builtin_expect(gen != seen_gen, 0)) {
            invalidate();
            seen_gen = gen;
        }
    }
    inline uint32_t get_rs(uint32_t st, uint32_t def) const {
        return (st < 256u && rs_valid[st]) ? rs[st] : def;
    }
};
static D3D9StateCache g_scache;

// ---- Persistent Shader & PSO Bank for Startup Pre-Compilation ----
struct PsoKey {
    uint64_t vs_hash;
    uint64_t ps_hash;
    uint64_t decl_hash;
    uint32_t prim_type;
    uint32_t cull_mode;
    uint32_t z_enable;
    uint32_t z_write;
    uint32_t z_func;
    uint32_t alpha_blend;
    uint32_t src_blend;
    uint32_t dst_blend;
    uint32_t blend_op;
    uint32_t alpha_test;
    uint32_t alpha_func;
    uint32_t color_write;
    uint32_t stencil_enable;
    uint32_t fvf;

    bool operator==(const PsoKey &o) const { return memcmp(this, &o, sizeof(PsoKey)) == 0; }
};
struct PsoKeyHash {
    size_t operator()(const PsoKey &k) const { return (size_t)fnv1a_64(&k, sizeof(PsoKey)); }
};

struct ShaderEntry {
    uint8_t kind; // 0 = VS, 1 = PS
    std::vector<uint8_t> code;
};

static std::mutex g_bank_mu;
static std::unordered_map<uint64_t, ShaderEntry> g_shader_bank;
static std::unordered_map<uint64_t, std::vector<D3DVERTEXELEMENT9>> g_decl_bank;
static std::unordered_set<PsoKey, PsoKeyHash> g_pso_bank;
static std::atomic<bool> g_bank_dirty { false };

static uint32_t measure_sm3_bytes(const uint32_t *t) {
    if (!t) return 0;
    uint32_t ver = t[0] >> 16;
    if (ver != 0xFFFEu && ver != 0xFFFFu) return 0;
    uint32_t n = 1;
    while (n < (1u << 16) && t[n] != 0x0000FFFFu) {
        uint32_t op = t[n] & 0xFFFFu;
        if (op == 0xFFFEu) n += 1u + (t[n] >> 16);
        else               n += 1u + ((t[n] >> 24) & 0xFu);
    }
    if (n >= (1u << 16)) return 0;
    return (n + 1u) * 4u;
}

static void save_shader_bank_sync() {
    if (!g_bank_dirty.exchange(false, std::memory_order_acq_rel)) return;
    if (!rt_data_dir[0]) return;
    std::string dir = std::string(rt_data_dir) + "/dxvk";
    mkdir(dir.c_str(), 0755);
    std::string tmp = dir + "/dmc4_shader_bank.bin.tmp";
    std::string dst = dir + "/dmc4_shader_bank.bin";

    std::vector<std::pair<uint64_t, std::vector<D3DVERTEXELEMENT9>>> decls;
    std::vector<std::pair<uint64_t, ShaderEntry>> shaders;
    std::vector<PsoKey> psos;
    {
        std::lock_guard<std::mutex> l(g_bank_mu);
        decls.reserve(g_decl_bank.size());
        for (const auto &kv : g_decl_bank) decls.push_back(kv);
        shaders.reserve(g_shader_bank.size());
        for (const auto &kv : g_shader_bank) shaders.push_back(kv);
        psos.reserve(g_pso_bank.size());
        for (const auto &k : g_pso_bank) psos.push_back(k);
    }
    if (shaders.empty()) return;

    FILE *f = fopen(tmp.c_str(), "wb");
    if (!f) { g_bank_dirty.store(true, std::memory_order_relaxed); return; }
    const uint32_t magic = 0x42533444u; // "D4SB"
    const uint32_t ver   = 1u;
    uint32_t nd = (uint32_t)decls.size();
    uint32_t ns = (uint32_t)shaders.size();
    uint32_t np = (uint32_t)psos.size();
    fwrite(&magic, 4, 1, f);
    fwrite(&ver,   4, 1, f);
    fwrite(&nd,    4, 1, f);
    fwrite(&ns,    4, 1, f);
    fwrite(&np,    4, 1, f);
    for (const auto &d : decls) {
        uint32_t cnt = (uint32_t)d.second.size();
        fwrite(&d.first, 8, 1, f);
        fwrite(&cnt, 4, 1, f);
        if (cnt) fwrite(d.second.data(), sizeof(D3DVERTEXELEMENT9), cnt, f);
    }
    for (const auto &s : shaders) {
        uint32_t sz = (uint32_t)s.second.code.size();
        fwrite(&s.second.kind, 1, 1, f);
        fwrite(&s.first, 8, 1, f);
        fwrite(&sz, 4, 1, f);
        if (sz) fwrite(s.second.code.data(), 1, sz, f);
    }
    if (np) fwrite(psos.data(), sizeof(PsoKey), np, f);
    bool ok = (ferror(f) == 0);
    fclose(f);
    if (ok) {
        rename(tmp.c_str(), dst.c_str());
        LOGI("Auto-saved shader bank: %u shaders, %u decls, %u PSOs", ns, nd, np);
    } else {
        unlink(tmp.c_str());
    }
}

static void load_shader_bank() {
    if (!rt_data_dir[0]) return;
    std::string path = std::string(rt_data_dir) + "/dxvk/dmc4_shader_bank.bin";
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return;
    uint32_t magic = 0, ver = 0, nd = 0, ns = 0, np = 0;
    if (fread(&magic, 4, 1, f) != 1 || magic != 0x42533444u ||
        fread(&ver,   4, 1, f) != 1 || ver != 1u ||
        fread(&nd,    4, 1, f) != 1 || fread(&ns, 4, 1, f) != 1 || fread(&np, 4, 1, f) != 1 ||
        nd > 4096u || ns > 8192u || np > 32768u) {
        fclose(f);
        return;
    }
    std::lock_guard<std::mutex> l(g_bank_mu);
    for (uint32_t i = 0; i < nd; i++) {
        uint64_t h = 0; uint32_t cnt = 0;
        if (fread(&h, 8, 1, f) != 1 || fread(&cnt, 4, 1, f) != 1 || cnt == 0 || cnt > 64u) { fclose(f); return; }
        std::vector<D3DVERTEXELEMENT9> el(cnt);
        if (fread(el.data(), sizeof(D3DVERTEXELEMENT9), cnt, f) != cnt) { fclose(f); return; }
        g_decl_bank[h] = std::move(el);
    }
    for (uint32_t i = 0; i < ns; i++) {
        uint8_t kind = 0; uint64_t h = 0; uint32_t sz = 0;
        if (fread(&kind, 1, 1, f) != 1 || fread(&h, 8, 1, f) != 1 || fread(&sz, 4, 1, f) != 1 || sz == 0 || sz > (1u << 18)) { fclose(f); return; }
        ShaderEntry se; se.kind = kind; se.code.resize(sz);
        if (fread(se.code.data(), 1, sz, f) != sz) { fclose(f); return; }
        g_shader_bank[h] = std::move(se);
    }
    for (uint32_t i = 0; i < np; i++) {
        PsoKey k;
        if (fread(&k, sizeof(PsoKey), 1, f) != 1) break;
        g_pso_bank.insert(k);
    }
    fclose(f);
    LOGI("Loaded shader bank: %zu shaders, %zu decls, %zu PSOs",
         g_shader_bank.size(), g_decl_bank.size(), g_pso_bank.size());
}

extern "C" void android_set_screen_size(int w, int h);

// Android 11+/12+ frame rate hint (prevents LTPO 120Hz -> 60Hz drops)
typedef int32_t (*PFN_ANW_setFrameRate)(ANativeWindow *, float, int8_t);
typedef int32_t (*PFN_ANW_setFrameRateStrategy)(ANativeWindow *, float, int8_t, int8_t);
static void apply_android_window_frame_rate(ANativeWindow *win, int cap) {
    if (!win) return;
    static bool resolved = false;
    static PFN_ANW_setFrameRateStrategy fn_strat = nullptr;
    static PFN_ANW_setFrameRate fn_basic = nullptr;
    if (!resolved) {
        resolved = true;
        void *h = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
        if (!h) h = RTLD_DEFAULT;
        fn_strat = reinterpret_cast<PFN_ANW_setFrameRateStrategy>(dlsym(h, "ANativeWindow_setFrameRateWithChangeStrategy"));
        fn_basic = reinterpret_cast<PFN_ANW_setFrameRate>(dlsym(h, "ANativeWindow_setFrameRate"));
    }
    float hz = (cap == 30 || cap == 60) ? 60.0f : 120.0f;
    if (fn_strat)      fn_strat(win, hz, 1, 1);
    else if (fn_basic) fn_basic(win, hz, 1);
}

// Aspect-preserving swapchain geometry scaling: shrinks oversized high-DPI surfaces
// (e.g. 2400x1080 20:9 phone or 3000x2120 tablet) to the EXACT panel aspect ratio that
// fits bb_w x bb_h 1:1 pixel-sharp (e.g. 1200x540 on 2400x1080 at 540p -> 4x less GPU
// blit bandwidth while Android's HW DPU upscales uniformly with ZERO aspect distortion!).
static void sync_swapchain_surface_size_locked(uint32_t bb_w, uint32_t bb_h) {
    if (!g_android_window || bb_w < 320 || bb_h < 240 || !g_panel_w || !g_panel_h) return;
    if (g_panel_w < g_panel_h || bb_w < bb_h) return;

    uint32_t target_w = g_panel_w;
    uint32_t target_h = g_panel_h;
    if ((uint64_t)g_panel_w * bb_h >= (uint64_t)g_panel_h * bb_w) {
        // Panel is wider than game (e.g. 20:9 phone): match game height 1:1, keep exact panel aspect
        if (g_panel_h > bb_h) {
            target_h = bb_h;
            target_w = (uint32_t)(((uint64_t)bb_h * g_panel_w + g_panel_h / 2) / g_panel_h);
            target_w = (target_w + 1u) & ~1u;
        }
    } else {
        // Panel is taller/squarer than game (e.g. tablet): match game width 1:1, keep exact panel aspect
        if (g_panel_w > bb_w) {
            target_w = bb_w;
            target_h = (uint32_t)(((uint64_t)bb_w * g_panel_h + g_panel_w / 2) / g_panel_w);
            target_h = (target_h + 1u) & ~1u;
        }
    }
    if (target_w > g_panel_w) target_w = g_panel_w;
    if (target_h > g_panel_h) target_h = g_panel_h;
    if (target_w < bb_w) target_w = std::min(bb_w, g_panel_w);
    if (target_h < bb_h) target_h = std::min(bb_h, g_panel_h);

    if (target_w != g_surf_geom_w || target_h != g_surf_geom_h) {
        if (ANativeWindow_setBuffersGeometry(g_android_window, (int32_t)target_w, (int32_t)target_h, 0) == 0) {
            g_surf_geom_w = target_w;
            g_surf_geom_h = target_h;
            g_surf_w_atom.store(target_w, std::memory_order_release);
            g_surf_h_atom.store(target_h, std::memory_order_release);
            LOGI("ANativeWindow buffer geometry -> %ux%u (bb=%ux%u panel=%ux%u)",
                 target_w, target_h, bb_w, bb_h, g_panel_w, g_panel_h);
            fprintf(stderr, "[vk-surf] setBuffersGeometry %ux%u (bb=%ux%u panel=%ux%u)\n",
                    target_w, target_h, bb_w, bb_h, g_panel_w, g_panel_h);
            fflush(stderr);
        }
    }
}

static void sync_swapchain_surface_size(uint32_t bb_w, uint32_t bb_h) {
    std::lock_guard<std::mutex> l(g_win_mu);
    sync_swapchain_surface_size_locked(bb_w, bb_h);
}

extern "C" void dmc4_set_android_window(ANativeWindow *win) {
    std::lock_guard<std::mutex> l(g_win_mu);
    g_android_window = win;
    if (win) {
        int32_t w = ANativeWindow_getWidth(win);
        int32_t h = ANativeWindow_getHeight(win);
        if (w > 0 && h > 0) {
            // Activity is sensorLandscape; normalize if Android sent a transient portrait size
            uint32_t pw = (w >= h) ? (uint32_t)w : (uint32_t)h;
            uint32_t ph = (w >= h) ? (uint32_t)h : (uint32_t)w;
            g_panel_w = pw;
            g_panel_h = ph;
            g_surf_geom_w = pw;
            g_surf_geom_h = ph;
            g_surf_w_atom.store(pw, std::memory_order_release);
            g_surf_h_atom.store(ph, std::memory_order_release);
            android_set_screen_size((int)pw, (int)ph);
        }
        if (g_bb_ready && g_bb_w > 0 && g_bb_h > 0)
            sync_swapchain_surface_size_locked(g_bb_w, g_bb_h);
        apply_android_window_frame_rate(win, g_opt_fps_cap.load(std::memory_order_relaxed));
        LOGI("ANativeWindow bound: %p (panel=%ux%u surf=%ux%u)", (void *)win, g_panel_w, g_panel_h, g_surf_geom_w, g_surf_geom_h);
    } else {
        LOGI("ANativeWindow cleared");
    }
}

extern "C" void dmc4_on_android_window_resized(ANativeWindow *win) {
    if (!win) return;
    std::lock_guard<std::mutex> l(g_win_mu);
    if (win != g_android_window) return;
    int32_t w = ANativeWindow_getWidth(win);
    int32_t h = ANativeWindow_getHeight(win);
    if (w <= 0 || h <= 0) return;
    // Ignore echoes of our own setBuffersGeometry size; only react to real View/panel resizes
    if ((uint32_t)w == g_surf_geom_w && (uint32_t)h == g_surf_geom_h) return;
    if (w > h && ((uint32_t)w != g_panel_w || (uint32_t)h != g_panel_h)) {
        g_panel_w = (uint32_t)w;
        g_panel_h = (uint32_t)h;
        android_set_screen_size(w, h);
        if (g_bb_ready && g_bb_w > 0 && g_bb_h > 0) {
            sync_swapchain_surface_size_locked(g_bb_w, g_bb_h);
        } else {
            g_surf_geom_w = g_panel_w;
            g_surf_geom_h = g_panel_h;
            g_surf_w_atom.store(g_panel_w, std::memory_order_release);
            g_surf_h_atom.store(g_panel_h, std::memory_order_release);
        }
    }
}
extern "C" float dmc4_get_live_fps(void) { return g_live_fps; }
extern "C" int64_t dmc4_get_present_count(void) { return g_present_count; }

namespace {

// ---- Host WSI callbacks for DXVK ----
static void wsi_get_window_size(void *hwnd, uint32_t *w, uint32_t *h) {
    (void)hwnd;
    std::lock_guard<std::mutex> l(g_win_mu);
    if (g_surf_geom_w && g_surf_geom_h) {
        if (w) *w = g_surf_geom_w;
        if (h) *h = g_surf_geom_h;
        return;
    }
    if (w) *w = g_panel_w;
    if (h) *h = g_panel_h;
}
static void *wsi_get_native_window(void *hwnd) {
    (void)hwnd;
    std::lock_guard<std::mutex> l(g_win_mu);
    return (void *)g_android_window;
}
static int wsi_is_window(void *hwnd) {
    (void)hwnd;
    std::lock_guard<std::mutex> l(g_win_mu);
    return g_android_window != nullptr ? 1 : 0;
}
static int wsi_is_minimized(void *hwnd) {
    (void)hwnd;
    std::lock_guard<std::mutex> l(g_win_mu);
    return g_android_window == nullptr ? 1 : 0;
}
static void wsi_get_display(uint32_t *w, uint32_t *h, uint32_t *mhz) {
    uint32_t ww = 1920, hh = 1080;
    {
        std::lock_guard<std::mutex> l(g_win_mu);
        if (g_panel_w > 0 && g_panel_h > 0) { ww = g_panel_w; hh = g_panel_h; }
    }
    if (ww < 1920) ww = 1920;
    if (hh < 1080) hh = 1080;
    if (w) *w = ww;
    if (h) *h = hh;
    if (mhz) *mhz = 60000;
}
static int wsi_set_fullscreen(void *hwnd, int fs) { (void)hwnd; (void)fs; return 1; }
static void wsi_resize_window(void *hwnd, uint32_t w, uint32_t h) { (void)hwnd; (void)w; (void)h; }

// ---- DXVK dynamic loader ----
typedef IDirect3D9 *(WINAPI *PFN_Create9)(UINT);
typedef void (*PFN_SetWsiCallbacks)(const DxvkHostWsiCallbacks *);
typedef void (*PFN_DxvkGetShaderStats)(uint32_t *completed, uint32_t *total, uint32_t *compiled);
typedef void (*PFN_DxvkSavePipelineCache)(void);
typedef void (*PFN_DxvkSetAsyncEnabled)(int enabled);
typedef int32_t (*PFN_DxvkGetTid)(void);

struct DxvkFns {
    bool loaded = false;
    PFN_Create9 create9 = nullptr;
    PFN_DxvkGetShaderStats get_shader_stats = nullptr;
    PFN_DxvkSavePipelineCache save_pipeline_cache = nullptr;
    PFN_DxvkSetAsyncEnabled set_async_enabled = nullptr;
    PFN_DxvkGetTid get_cs_tid = nullptr;
    PFN_DxvkGetTid get_submit_tid = nullptr;
};
static DxvkFns g_dxvk;
static std::mutex g_dxvk_mu;

// ---- Android ADPF (APerformanceHintManager) ----
struct APerformanceHintManager;
struct APerformanceHintSession;
typedef APerformanceHintManager *(*PFN_APerfHint_getManager)(void);
typedef APerformanceHintSession *(*PFN_APerfHint_createSession)(APerformanceHintManager *, const int32_t *, size_t, int64_t);
typedef int (*PFN_APerfHint_updateTarget)(APerformanceHintSession *, int64_t);
typedef int (*PFN_APerfHint_reportActual)(APerformanceHintSession *, int64_t);
typedef int (*PFN_APerfHint_setThreads)(APerformanceHintSession *, const pid_t *, size_t);
typedef int (*PFN_APerfHint_setPreferPowerEfficiency)(APerformanceHintSession *, bool);

struct AdpfState {
    bool init_tried = false, available = false;
    APerformanceHintManager *mgr = nullptr;
    APerformanceHintSession *session = nullptr;
    PFN_APerfHint_createSession create_session = nullptr;
    PFN_APerfHint_updateTarget  update_target  = nullptr;
    PFN_APerfHint_reportActual  report_actual  = nullptr;
    PFN_APerfHint_setThreads    set_threads    = nullptr;
    PFN_APerfHint_setPreferPowerEfficiency set_power_eff = nullptr;
    int64_t last_target_ns = 0;
    int     last_pe_mode   = -1;
    size_t  thread_count   = 0;
};
static AdpfState g_adpf;

static int64_t adpf_calc_target_ns(int cap, int tmode) {
    if (cap > 0) return ((1000000000LL / (int64_t)cap) * 9LL) / 10LL;
    if (tmode == 0) return 15500000LL;
    if (tmode == 2) return  7800000LL;
    return 10500000LL;
}
static size_t adpf_collect_tids(int32_t out[8]) {
    size_t n = 0;
    auto push_u = [&](int32_t tid) {
        if (tid <= 0 || n >= 8) return;
        for (size_t i = 0; i < n; i++) if (out[i] == tid) return;
        out[n++] = tid;
    };
    push_u((int32_t)syscall(SYS_gettid));
    if (g_dxvk.get_cs_tid)     push_u(g_dxvk.get_cs_tid());
    if (g_dxvk.get_submit_tid) push_u(g_dxvk.get_submit_tid());
    int32_t workers[8] = {};
    int nw = rt_get_job_worker_tids(workers, 4);
    for (int i = 0; i < nw; i++) push_u(workers[i]);
    return n;
}
static void adpf_on_frame_presented(int64_t work_ns, int cap, int tmode, int64_t frame_num) {
    if (frame_num < 5) return;
    int64_t target_ns = adpf_calc_target_ns(cap, tmode);
    if (!g_adpf.init_tried) {
        g_adpf.init_tried = true;
        void *h = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
        if (!h) h = RTLD_DEFAULT;
        auto fn_mgr = reinterpret_cast<PFN_APerfHint_getManager>(dlsym(h, "APerformanceHint_getManager"));
        g_adpf.create_session = reinterpret_cast<PFN_APerfHint_createSession>(dlsym(h, "APerformanceHint_createSession"));
        g_adpf.update_target  = reinterpret_cast<PFN_APerfHint_updateTarget>(dlsym(h, "APerformanceHint_updateTargetWorkDuration"));
        g_adpf.report_actual  = reinterpret_cast<PFN_APerfHint_reportActual>(dlsym(h, "APerformanceHint_reportActualWorkDuration"));
        g_adpf.set_threads    = reinterpret_cast<PFN_APerfHint_setThreads>(dlsym(h, "APerformanceHint_setThreads"));
        g_adpf.set_power_eff  = reinterpret_cast<PFN_APerfHint_setPreferPowerEfficiency>(dlsym(h, "APerformanceHint_setPreferPowerEfficiency"));
        if (fn_mgr && g_adpf.create_session && g_adpf.update_target && g_adpf.report_actual) {
            g_adpf.mgr = fn_mgr();
            if (g_adpf.mgr) {
                int32_t tids[8] = {};
                size_t nt = adpf_collect_tids(tids);
                if (nt > 0) {
                    g_adpf.session = g_adpf.create_session(g_adpf.mgr, tids, nt, target_ns);
                    if (g_adpf.session) {
                        g_adpf.available = true;
                        g_adpf.last_target_ns = target_ns;
                        g_adpf.thread_count = nt;
                        LOGI("ADPF session active (threads=%zu target=%.1fms)", nt, (double)target_ns * 1e-6);
                    }
                }
            }
        }
    }
    if (!g_adpf.available || !g_adpf.session) return;
    if (g_adpf.set_threads && (frame_num == 30 || frame_num == 90)) {
        int32_t tids[8] = {};
        size_t nt = adpf_collect_tids(tids);
        if (nt > g_adpf.thread_count) {
            pid_t pids[8] = {};
            for (size_t i = 0; i < nt; i++) pids[i] = (pid_t)tids[i];
            if (g_adpf.set_threads(g_adpf.session, pids, nt) == 0) g_adpf.thread_count = nt;
        }
    }
    if (target_ns != g_adpf.last_target_ns && g_adpf.update_target(g_adpf.session, target_ns) == 0)
        g_adpf.last_target_ns = target_ns;
    if (g_adpf.set_power_eff && tmode != g_adpf.last_pe_mode) {
        g_adpf.set_power_eff(g_adpf.session, tmode == 0);
        g_adpf.last_pe_mode = tmode;
    }
    if (work_ns > 0 && work_ns < 250000000LL)
        g_adpf.report_actual(g_adpf.session, std::clamp<int64_t>(work_ns, 500000, 100000000));
}

static void probe_vulkan_gpu() {
    VkApplicationInfo app = {};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "DMC4VanillaRecomp";
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo ci = {};
    ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ci.pApplicationInfo = &app;
    VkInstance inst = VK_NULL_HANDLE;
    if (vkCreateInstance(&ci, nullptr, &inst) != VK_SUCCESS || !inst) return;
    uint32_t cnt = 0;
    if (vkEnumeratePhysicalDevices(inst, &cnt, nullptr) == VK_SUCCESS && cnt > 0) {
        std::vector<VkPhysicalDevice> devs(cnt);
        if (vkEnumeratePhysicalDevices(inst, &cnt, devs.data()) == VK_SUCCESS && cnt > 0) {
            VkPhysicalDeviceProperties props = {};
            VkPhysicalDeviceFeatures feats = {};
            vkGetPhysicalDeviceProperties(devs[0], &props);
            vkGetPhysicalDeviceFeatures(devs[0], &feats);
            auto fmtSampled = [&](VkFormat f) -> bool {
                VkFormatProperties fp = {};
                vkGetPhysicalDeviceFormatProperties(devs[0], f, &fp);
                return (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0;
            };
            g_hw_bc_support = (feats.textureCompressionBC == VK_TRUE) &&
                              fmtSampled(VK_FORMAT_BC1_RGBA_UNORM_BLOCK);
            g_hw_astc_support = false;
            g_hw_eac_support  = false;
            if (!g_hw_bc_support) {
                g_hw_astc_support = (feats.textureCompressionASTC_LDR == VK_TRUE) &&
                                    fmtSampled(VK_FORMAT_ASTC_4x4_UNORM_BLOCK) &&
                                    fmtSampled(VK_FORMAT_ASTC_4x4_SRGB_BLOCK);
                g_hw_eac_support  = (feats.textureCompressionETC2 == VK_TRUE) &&
                                    fmtSampled(VK_FORMAT_EAC_R11_UNORM_BLOCK) &&
                                    fmtSampled(VK_FORMAT_EAC_R11G11_UNORM_BLOCK);
            }
            g_gpu_is_mali = (props.vendorID == 0x13B5u) ||
                            (strstr(props.deviceName, "Mali") != nullptr) ||
                            (strstr(props.deviceName, "Immortalis") != nullptr);
            g_gpu_is_turnip = (strstr(props.deviceName, "Turnip") != nullptr) ||
                              (strstr(props.deviceName, "turnip") != nullptr);
            uint32_t maj = VK_API_VERSION_MAJOR(props.apiVersion);
            uint32_t min = VK_API_VERSION_MINOR(props.apiVersion);
            const char *bc_tag = g_hw_bc_support ? "HW BC"
                : ((g_hw_astc_support && g_hw_eac_support) ? "ASTC+EAC"
                : (g_hw_astc_support ? "ASTC 4x4" : "SW BC1-5"));
            {
                std::lock_guard<std::mutex> gl(g_gpu_info_mu);
                snprintf(g_gpu_info_str, sizeof g_gpu_info_str, "%s (VK %u.%u, %s)",
                         props.deviceName, maj, min, bc_tag);
            }
            LOGI("Vulkan GPU: %s (vendor=0x%04x, VK %u.%u, hwBC=%d, astc=%d, eac=%d, mali=%d)",
                 props.deviceName, props.vendorID, maj, min,
                 g_hw_bc_support ? 1 : 0, g_hw_astc_support ? 1 : 0, g_hw_eac_support ? 1 : 0, g_gpu_is_mali ? 1 : 0);
            fprintf(stderr, "[vk] GPU: %s (vendor=0x%04x VK=%u.%u hwBC=%d astc=%d eac=%d mali=%d)\n",
                    props.deviceName, props.vendorID, maj, min,
                    g_hw_bc_support ? 1 : 0, g_hw_astc_support ? 1 : 0, g_hw_eac_support ? 1 : 0, g_gpu_is_mali ? 1 : 0);
            fflush(stderr);
        }
    }
    vkDestroyInstance(inst, nullptr);
}

static PFN_Create9 load_dxvk_d3d9() {
    std::lock_guard<std::mutex> l(g_dxvk_mu);
    if (g_dxvk.loaded) return g_dxvk.create9;
    g_dxvk.loaded = true;

    probe_vulkan_gpu();
    load_shader_bank();

    std::string cache_dir = std::string(rt_data_dir) + "/dxvk";
    mkdir(cache_dir.c_str(), 0755);
    // One-time migration: wipe stale VkPipelineCache AND DXVK on-disk IR/state caches
    // (*.dxvk.lut, *.dxvk.bin, *.dxvk-cache) so pre-fix SM3 IR is never reused on either
    // Adreno or Mali; keep dmc4_shader_bank.bin so startup prewarm rebuilds clean PSOs.
    std::string ver_marker = cache_dir + "/.vk_cache_v4_hdr_fp16";
    struct stat vmst = {};
    if (stat(ver_marker.c_str(), &vmst) != 0) {
        if (DIR *dp = opendir(cache_dir.c_str())) {
            while (struct dirent *de = readdir(dp)) {
                if (de->d_name[0] == '.') continue;
                if (strcmp(de->d_name, "dmc4_shader_bank.bin") == 0) continue;
                std::string full = cache_dir + "/" + de->d_name;
                unlink(full.c_str());
            }
            closedir(dp);
        }
        if (FILE *mf = fopen(ver_marker.c_str(), "wb")) {
            fputs("v4\n", mf);
            fclose(mf);
        }
        LOGI("Migrated DXVK pipeline + IR shader caches -> v4 (HDR FP16 output clamp + cancellation-free SM3)");
    }
    setenv("DXVK_WSI_DRIVER", "Host", 1);
    setenv("DXVK_LOG_PATH", cache_dir.c_str(), 1);
    setenv("DXVK_LOG_LEVEL", "error", 1);
    setenv("DXVK_SHADER_CACHE_PATH", cache_dir.c_str(), 1);
    setenv("DXVK_STATE_CACHE_PATH", cache_dir.c_str(), 1);

    struct stat cst = {};
    bool warm_cache = (stat((cache_dir + "/vk_pipeline_cache.bin").c_str(), &cst) == 0 && cst.st_size > 65536);
    int tmode = g_opt_thermal_mode.load(std::memory_order_relaxed);
    bool hybrid_cpu = (rt_cpu_is_hybrid() != 0);
    int comp_threads = (tmode == 0 || warm_cache) ? 2 : ((g_gpu_is_mali && hybrid_cpu) ? 3 : (tmode == 2 ? 4 : 3));
    int max_latency  = (tmode == 0) ? 1 : (g_gpu_is_mali ? 3 : 2);

    // Proprietary ARM Mali (and older Qualcomm) drivers have descriptor-aliasing bugs with
    // vkUpdateDescriptorSetWithTemplate (flickering/ghosting/corrupted textures across draws);
    // keep False on proprietary drivers just like DXVK's own default and our DMC4 SE bridge.
    const char *upd_tpl = g_gpu_is_turnip ? "True" : "False";

    char dxvk_cfg[768];
    snprintf(dxvk_cfg, sizeof dxvk_cfg,
             "dxvk.tilerMode = True; "
             "dxvk.numCompilerThreads = %d; "
             "dxvk.tearFree = False; "
             "dxvk.latencySleep = False; "
             "dxvk.enableDescriptorBuffer = False; "
             "dxvk.enableDescriptorHeap = False; "
             "dxvk.enableUnifiedImageLayouts = False; "
             "dxvk.enableDescriptorUpdateTemplates = %s; "
             "d3d9.cachedWriteOnlyBuffers = True; "
             "d3d9.deviceLocalConstantBuffers = False; "
             "d3d9.floatEmulation = True; "
             "d3d9.useFP16 = False; "
             "d3d9.lenientClear = False; "
             "d3d9.countLosableResources = False; "
             "d3d9.deferSurfaceCreation = True; "
             "d3d9.presentInterval = 0; "
             "d3d9.maxFrameLatency = %d",
             comp_threads, upd_tpl, max_latency);
    setenv("DXVK_CONFIG", dxvk_cfg, 1);
    LOGI("DXVK_CONFIG (tmode=%d warm=%d mali=%d hybrid=%d): %s",
         tmode, warm_cache ? 1 : 0, g_gpu_is_mali ? 1 : 0, hybrid_cpu ? 1 : 0, dxvk_cfg);

    void *lib = dlopen("libdxvk_d3d9.so", RTLD_NOW | RTLD_GLOBAL);
    if (!lib) { LOGE("dlopen(libdxvk_d3d9.so) failed: %s", dlerror()); return nullptr; }

    static DxvkHostWsiCallbacks cb = {};
    cb.version = 1;
    cb.get_window_size = wsi_get_window_size;
    cb.resize_window   = wsi_resize_window;
    cb.get_metal_layer = wsi_get_native_window;
    cb.is_window       = wsi_is_window;
    cb.is_minimized    = wsi_is_minimized;
    cb.get_display     = wsi_get_display;
    cb.set_fullscreen  = wsi_set_fullscreen;

    if (auto fn = reinterpret_cast<PFN_SetWsiCallbacks>(dlsym(lib, "dxvk_host_wsi_set_callbacks")))
        fn(&cb);

    g_dxvk.create9             = reinterpret_cast<PFN_Create9>(dlsym(lib, "Direct3DCreate9"));
    g_dxvk.get_shader_stats    = reinterpret_cast<PFN_DxvkGetShaderStats>(dlsym(lib, "dxvk_get_shader_stats"));
    g_dxvk.save_pipeline_cache = reinterpret_cast<PFN_DxvkSavePipelineCache>(dlsym(lib, "dxvk_save_pipeline_cache"));
    g_dxvk.set_async_enabled   = reinterpret_cast<PFN_DxvkSetAsyncEnabled>(dlsym(lib, "dxvk_set_async_enabled"));
    g_dxvk.get_cs_tid          = reinterpret_cast<PFN_DxvkGetTid>(dlsym(lib, "dxvk_get_cs_tid"));
    g_dxvk.get_submit_tid      = reinterpret_cast<PFN_DxvkGetTid>(dlsym(lib, "dxvk_get_submit_tid"));
    if (g_dxvk.set_async_enabled)
        g_dxvk.set_async_enabled(g_opt_async_shaders.load(std::memory_order_relaxed));

    LOGI("libdxvk_d3d9.so loaded: Direct3DCreate9=%p async=%p",
         (void *)g_dxvk.create9, (void *)g_dxvk.set_async_enabled);
    return g_dxvk.create9;
}

// ---- Startup Shader & PSO Pre-Compiler (runs right after CreateDevice before frame 1) ----
static void run_startup_prewarm(IDirect3DDevice9 *dev) {
    if (!dev) return;
    std::vector<std::pair<uint64_t, std::vector<D3DVERTEXELEMENT9>>> decls;
    std::vector<std::pair<uint64_t, ShaderEntry>> shaders;
    std::vector<PsoKey> psos;
    {
        std::lock_guard<std::mutex> l(g_bank_mu);
        if (g_shader_bank.empty()) return;
        for (const auto &kv : g_decl_bank)   decls.push_back(kv);
        for (const auto &kv : g_shader_bank) shaders.push_back(kv);
        for (const auto &k  : g_pso_bank)    psos.push_back(k);
    }

    int total = (int)(shaders.size() + psos.size());
    if (total <= 0) return;

    uint64_t t_start = now_ns();
    g_prewarm_done.store(0, std::memory_order_relaxed);
    g_prewarm_total.store(total, std::memory_order_relaxed);
    g_prewarm_compiled.store(0, std::memory_order_relaxed);
    g_prewarm_active.store(1, std::memory_order_release);

    // Temporarily force sync pipeline compilation so every PSO warms vk_pipeline_cache.bin right now
    if (g_dxvk.set_async_enabled) g_dxvk.set_async_enabled(0);
    LOGI("Startup shader pre-compilation started: %zu shaders, %zu PSOs", shaders.size(), psos.size());

    std::unordered_map<uint64_t, IDirect3DVertexDeclaration9 *> decl_objs;
    std::unordered_map<uint64_t, IDirect3DVertexShader9 *> vs_objs;
    std::unordered_map<uint64_t, IDirect3DPixelShader9 *>  ps_objs;

    for (const auto &d : decls) {
        IDirect3DVertexDeclaration9 *vd = nullptr;
        if (SUCCEEDED(dev->CreateVertexDeclaration(d.second.data(), &vd)) && vd)
            decl_objs[d.first] = vd;
    }

    int done = 0;
    for (const auto &s : shaders) {
        if (s.second.kind == 0) {
            IDirect3DVertexShader9 *vs = nullptr;
            if (SUCCEEDED(dev->CreateVertexShader(reinterpret_cast<const DWORD *>(s.second.code.data()), &vs)) && vs)
                vs_objs[s.first] = vs;
        } else {
            IDirect3DPixelShader9 *ps = nullptr;
            if (SUCCEEDED(dev->CreatePixelShader(reinterpret_cast<const DWORD *>(s.second.code.data()), &ps)) && ps)
                ps_objs[s.first] = ps;
        }
        g_prewarm_done.store(++done, std::memory_order_relaxed);
    }

    // Phase 2: Pre-warm Vulkan graphics pipelines on a tiny 64x64 offscreen surface
    if (!psos.empty()) {
        IDirect3DSurface9 *orig_rt = nullptr, *orig_ds = nullptr;
        dev->GetRenderTarget(0, &orig_rt);
        dev->GetDepthStencilSurface(&orig_ds);

        IDirect3DSurface9 *dummy_rt = nullptr, *dummy_ds = nullptr;
        IDirect3DVertexBuffer9 *dummy_vb = nullptr;
        if (SUCCEEDED(dev->CreateRenderTarget(64, 64, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &dummy_rt, nullptr)) &&
            SUCCEEDED(dev->CreateDepthStencilSurface(64, 64, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0, TRUE, &dummy_ds, nullptr)) &&
            SUCCEEDED(dev->CreateVertexBuffer(4096, D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &dummy_vb, nullptr))) {

            void *vptr = nullptr;
            if (SUCCEEDED(dummy_vb->Lock(0, 4096, &vptr, 0)) && vptr) {
                memset(vptr, 0, 4096);
                dummy_vb->Unlock();
            }

            dev->SetRenderTarget(0, dummy_rt);
            dev->SetDepthStencilSurface(dummy_ds);
            D3DVIEWPORT9 vp = { 0, 0, 64, 64, 0.0f, 1.0f };
            dev->SetViewport(&vp);
            for (UINT st = 0; st < 4; st++) dev->SetStreamSource(st, dummy_vb, 0, 64);

            if (SUCCEEDED(dev->BeginScene())) {
                int compiled = 0;
                for (const auto &k : psos) {
                    auto vit = vs_objs.find(k.vs_hash);
                    auto pit = ps_objs.find(k.ps_hash);
                    if (vit != vs_objs.end() && pit != ps_objs.end()) {
                        dev->SetVertexShader(vit->second);
                        dev->SetPixelShader(pit->second);
                        auto dit = decl_objs.find(k.decl_hash);
                        if (dit != decl_objs.end()) dev->SetVertexDeclaration(dit->second);
                        else if (k.fvf)              dev->SetFVF(k.fvf);
                        dev->SetRenderState(D3DRS_CULLMODE,            k.cull_mode);
                        dev->SetRenderState(D3DRS_ZENABLE,             k.z_enable);
                        dev->SetRenderState(D3DRS_ZWRITEENABLE,        k.z_write);
                        dev->SetRenderState(D3DRS_ZFUNC,               k.z_func);
                        dev->SetRenderState(D3DRS_ALPHABLENDENABLE,    k.alpha_blend);
                        dev->SetRenderState(D3DRS_SRCBLEND,            k.src_blend);
                        dev->SetRenderState(D3DRS_DESTBLEND,           k.dst_blend);
                        dev->SetRenderState(D3DRS_BLENDOP,             k.blend_op);
                        dev->SetRenderState(D3DRS_ALPHATESTENABLE,     k.alpha_test);
                        dev->SetRenderState(D3DRS_ALPHAFUNC,           k.alpha_func);
                        dev->SetRenderState(D3DRS_COLORWRITEENABLE,    k.color_write);
                        dev->SetRenderState(D3DRS_STENCILENABLE,       k.stencil_enable);
                        D3DPRIMITIVETYPE pt = (k.prim_type >= 1 && k.prim_type <= 6) ? (D3DPRIMITIVETYPE)k.prim_type : D3DPT_TRIANGLELIST;
                        dev->DrawPrimitive(pt, 0, 1);
                        compiled++;
                        g_prewarm_compiled.store(compiled, std::memory_order_relaxed);
                    }
                    g_prewarm_done.store(++done, std::memory_order_relaxed);
                }
                dev->EndScene();
            }

            // Restore clean default device state for the game
            for (UINT st = 0; st < 4; st++) dev->SetStreamSource(st, nullptr, 0, 0);
            dev->SetVertexShader(nullptr);
            dev->SetPixelShader(nullptr);
            dev->SetVertexDeclaration(nullptr);
            dev->SetRenderState(D3DRS_CULLMODE,         D3DCULL_CCW);
            dev->SetRenderState(D3DRS_ZENABLE,          D3DZB_TRUE);
            dev->SetRenderState(D3DRS_ZWRITEENABLE,     TRUE);
            dev->SetRenderState(D3DRS_ZFUNC,            D3DCMP_LESSEQUAL);
            dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
            dev->SetRenderState(D3DRS_SRCBLEND,         D3DBLEND_ONE);
            dev->SetRenderState(D3DRS_DESTBLEND,        D3DBLEND_ZERO);
            dev->SetRenderState(D3DRS_BLENDOP,          D3DBLENDOP_ADD);
            dev->SetRenderState(D3DRS_ALPHATESTENABLE,  FALSE);
            dev->SetRenderState(D3DRS_ALPHAFUNC,        D3DCMP_ALWAYS);
            dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0x0Fu);
            dev->SetRenderState(D3DRS_STENCILENABLE,    FALSE);
            dev->SetRenderTarget(0, orig_rt);
            dev->SetDepthStencilSurface(orig_ds);
        }
        if (dummy_vb) dummy_vb->Release();
        if (dummy_ds) dummy_ds->Release();
        if (dummy_rt) dummy_rt->Release();
        if (orig_ds)  orig_ds->Release();
        if (orig_rt)  orig_rt->Release();
    }

    for (auto &kv : vs_objs)   kv.second->Release();
    for (auto &kv : ps_objs)   kv.second->Release();
    for (auto &kv : decl_objs) kv.second->Release();

    // Flush CS thread & immediately save warmed VkPipelineCache to disk!
    IDirect3DQuery9 *q = nullptr;
    if (SUCCEEDED(dev->CreateQuery(D3DQUERYTYPE_EVENT, &q)) && q) {
        q->Issue(D3DISSUE_END);
        while (q->GetData(nullptr, 0, D3DGETDATA_FLUSH) == S_FALSE) usleep(1000);
        q->Release();
    }
    if (g_dxvk.save_pipeline_cache) g_dxvk.save_pipeline_cache();
    if (g_dxvk.set_async_enabled)
        g_dxvk.set_async_enabled(g_opt_async_shaders.load(std::memory_order_relaxed));

    double ms = (double)(now_ns() - t_start) * 1e-6;
    LOGI("Startup shader pre-compilation finished in %.1f ms (%d/%d warmed & auto-saved)", ms, done, total);
    g_scache_gen.fetch_add(1u, std::memory_order_release);
    g_prewarm_active.store(0, std::memory_order_release);
}

// ---- Mobile-friendly & Standard PC Display Modes (all w>=640, h>=480, w%8==0 for DMC4) ----
struct ModeXY { uint32_t w, h; };
static const ModeXY kStdModes[] = {
    {640, 480},   // 480p 4:3
    {800, 600},   // 600p 4:3
    {856, 480},   // 480p 16:9 (w%8==0, Dimensity 6020 ultra-fast)
    {960, 540},   // 540p 16:9 (44% less GPU work than 720p)
    {1024, 576},  // 576p 16:9
    {1024, 768},  // 768p 4:3
    {1064, 600},  // 600p 16:9 (w%8==0)
    {1152, 648},  // 648p 16:9
    {1280, 720},  // 720p 16:9
    {1280, 800},
    {1360, 768},
    {1600, 900},
    {1920, 1080}
};
static constexpr uint32_t kNumStdModes = sizeof(kStdModes) / sizeof(kStdModes[0]);

// ---- Zero-Spin Present FPS Limiter + Accurate ADPF + Smart Auto-Save ----
static std::atomic<int> g_save_in_flight { 0 };
static void trigger_async_autosave() {
    if (g_save_in_flight.exchange(1, std::memory_order_acq_rel) != 0) return;
    std::thread([]() {
        if (g_dxvk.save_pipeline_cache) g_dxvk.save_pipeline_cache();
        save_shader_bank_sync();
        g_save_in_flight.store(0, std::memory_order_release);
    }).detach();
}

extern "C" void dmc4_hook_tick(void);

static void on_frame_presented(uint64_t pres_ticks) {
    g_scache_gen.fetch_add(1u, std::memory_order_release);
    dmc4_hook_tick();
    g_tk_pres += pres_ticks;
    int64_t frame_num = ++g_present_count;

    static uint64_t prev_post_sleep_ns = 0;
    static uint64_t fps_win_start = 0;
    static int64_t  fps_win_frames = 0;
    static int      last_cap = 0;
    static uint64_t next_frame_ns = 0;
    static uint32_t last_seen_comp = 0;
    static uint32_t last_saved_comp = 0;
    static uint64_t comp_idle_since_ns = 0;

    uint64_t t_work_end = now_ns();
    if (!fps_win_start) fps_win_start = t_work_end;

    int cap   = g_opt_fps_cap.load(std::memory_order_relaxed);
    int tmode = g_opt_thermal_mode.load(std::memory_order_relaxed);

    if (prev_post_sleep_ns != 0 && t_work_end > prev_post_sleep_ns) {
        adpf_on_frame_presented((int64_t)(t_work_end - prev_post_sleep_ns), cap, tmode, frame_num);
    }

    if (cap != last_cap) {
        last_cap = cap;
        next_frame_ns = 0;
    }
    uint64_t now = t_work_end;
    if (cap > 0) {
        uint64_t period_ns = 1000000000ull / (uint64_t)cap;
        if (next_frame_ns == 0 || now > next_frame_ns + period_ns * 2) {
            next_frame_ns = now + period_ns;
        } else {
            if (now < next_frame_ns) {
                struct timespec ts;
                ts.tv_sec  = (time_t)(next_frame_ns / 1000000000ull);
                ts.tv_nsec = (long)(next_frame_ns % 1000000000ull);
                while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {}
                now = now_ns();
            }
            next_frame_ns += period_ns;
        }
    }
    prev_post_sleep_ns = now;
    fps_win_frames++;

    uint64_t dt = now - fps_win_start;
    if (dt >= 500000000ull) {
        float fps = (float)((double)fps_win_frames * 1e9 / (double)dt);
        g_live_fps = fps;
        double ms_per_tick = tick_to_ms_factor();
        float fms = fps > 0.01f ? (1000.0f / fps) : 0.0f;
        float d3d_ms  = (float)((double)g_tk_d3d  * ms_per_tick / (double)fps_win_frames);
        float pres_ms = (float)((double)g_tk_pres * ms_per_tick / (double)fps_win_frames);
        float guest_ms = fms - d3d_ms - pres_ms;
        if (guest_ms < 0.0f) guest_ms = 0.0f;
        float draws = (float)g_perf_draws / (float)fps_win_frames;
        uint32_t sh_done = 0, sh_tot = 0, sh_comp = 0;
        if (g_dxvk.get_shader_stats) g_dxvk.get_shader_stats(&sh_done, &sh_tot, &sh_comp);
        struct stat cst = {};
        float cache_kb = 0.0f;
        std::string cp = std::string(rt_data_dir) + "/dxvk/vk_pipeline_cache.bin";
        if (stat(cp.c_str(), &cst) == 0) cache_kb = (float)cst.st_size / 1024.0f;
        {
            std::lock_guard<std::mutex> sl(g_snap_mu);
            g_snap[0] = fps; g_snap[1] = fms; g_snap[2] = guest_ms; g_snap[3] = d3d_ms; g_snap[4] = pres_ms;
            g_snap[5] = (float)g_bb_w; g_snap[6] = (float)g_bb_h; g_snap[7] = draws;
            g_snap[8] = (float)sh_done; g_snap[9] = (float)sh_tot; g_snap[10] = (float)sh_comp; g_snap[11] = cache_kb;
        }
        g_perf_draws = 0; g_tk_d3d = 0; g_tk_pres = 0;
        fps_win_start = now;
        fps_win_frames = 0;

        static uint64_t last_perf_log_ns = 0;
        if (now - last_perf_log_ns >= 5000000000ull && fps > 0.5f) {
            last_perf_log_ns = now;
            fprintf(stderr, "[perf] %ux%u fps=%.1f fms=%.1f guest=%.1f d3d=%.1f pres=%.1f draws=%.0f sh=%u/%u\n",
                    g_bb_w, g_bb_h, fps, fms, guest_ms, d3d_ms, pres_ms, draws, sh_done, sh_tot);
            fflush(stderr);
        }

        // Smart auto-save: whenever a shader compilation burst finishes and settles for >= 1.5s
        if (sh_comp != last_seen_comp) {
            last_seen_comp = sh_comp;
            comp_idle_since_ns = now;
        } else if ((sh_comp > last_saved_comp || g_bank_dirty.load(std::memory_order_relaxed)) &&
                   sh_done >= sh_tot && comp_idle_since_ns != 0 && (now - comp_idle_since_ns) >= 1500000000ull) {
            last_saved_comp = sh_comp;
            comp_idle_since_ns = 0;
            trigger_async_autosave();
        }
    }

    if ((frame_num % 300) == 150 && g_bank_dirty.load(std::memory_order_relaxed)) {
        trigger_async_autosave();
    }
}

// ---- Mali BC1-BC5 -> ASTC 4x4 / EAC & SW RGBA8/R8/RG8 Fallback Transcoder ----
static inline bool is_d3d9_bc123(D3DFORMAT f) {
    return f == D3DFMT_DXT1 || f == D3DFMT_DXT2 || f == D3DFMT_DXT3 || f == D3DFMT_DXT4 || f == D3DFMT_DXT5;
}
static inline bool is_d3d9_ati12(D3DFORMAT f) {
    return f == D3DFMT_ATI1 || f == D3DFMT_ATI2;
}
static inline bool is_d3d9_bc(D3DFORMAT f) { return is_d3d9_bc123(f) || is_d3d9_ati12(f); }

static void decode_bc1_sw_rgba8(const uint8_t *blk, uint8_t *dst, uint32_t pitch, uint32_t max_w, uint32_t max_h) {
    uint16_t c0 = (uint16_t)(blk[0] | (blk[1] << 8));
    uint16_t c1 = (uint16_t)(blk[2] | (blk[3] << 8));
    uint8_t pal[4][4];
    bc_transcode::rgb565_to_rgb8(c0, pal[0][0], pal[0][1], pal[0][2]); pal[0][3] = 255;
    bc_transcode::rgb565_to_rgb8(c1, pal[1][0], pal[1][1], pal[1][2]); pal[1][3] = 255;
    if (c0 > c1) {
        for (int i = 0; i < 3; i++) {
            pal[2][i] = (uint8_t)((2 * pal[0][i] + pal[1][i] + 1) / 3);
            pal[3][i] = (uint8_t)((pal[0][i] + 2 * pal[1][i] + 1) / 3);
        }
        pal[2][3] = pal[3][3] = 255;
    } else {
        for (int i = 0; i < 3; i++) { pal[2][i] = (uint8_t)((pal[0][i] + pal[1][i]) >> 1); pal[3][i] = 0; }
        pal[2][3] = 255; pal[3][3] = 0;
    }
    uint32_t idx = (uint32_t)blk[4] | ((uint32_t)blk[5] << 8) | ((uint32_t)blk[6] << 16) | ((uint32_t)blk[7] << 24);
    for (uint32_t y = 0; y < 4 && y < max_h; y++) {
        uint8_t *row = dst + (size_t)y * pitch;
        for (uint32_t x = 0; x < 4 && x < max_w; x++) {
            uint32_t pi = (idx >> ((y * 4 + x) * 2)) & 3u;
            memcpy(row + x * 4, pal[pi], 4);
        }
    }
}
static void decode_bc23_sw_rgba8(const uint8_t *blk, bool is_bc2, uint8_t *dst, uint32_t pitch, uint32_t max_w, uint32_t max_h) {
    uint8_t alpha[16];
    if (is_bc2) {
        for (int i = 0; i < 8; i++) {
            uint8_t b = blk[i];
            alpha[2 * i]     = (uint8_t)((b & 0x0Fu) * 17u);
            alpha[2 * i + 1] = (uint8_t)((b >> 4) * 17u);
        }
    } else {
        bc_transcode::decode_bc4_block_u(blk, alpha);
    }
    const uint8_t *cb = blk + 8;
    uint16_t c0 = (uint16_t)(cb[0] | (cb[1] << 8));
    uint16_t c1 = (uint16_t)(cb[2] | (cb[3] << 8));
    uint8_t pal[4][3];
    bc_transcode::rgb565_to_rgb8(c0, pal[0][0], pal[0][1], pal[0][2]);
    bc_transcode::rgb565_to_rgb8(c1, pal[1][0], pal[1][1], pal[1][2]);
    for (int i = 0; i < 3; i++) {
        pal[2][i] = (uint8_t)((2 * pal[0][i] + pal[1][i] + 1) / 3);
        pal[3][i] = (uint8_t)((pal[0][i] + 2 * pal[1][i] + 1) / 3);
    }
    uint32_t idx = (uint32_t)cb[4] | ((uint32_t)cb[5] << 8) | ((uint32_t)cb[6] << 16) | ((uint32_t)cb[7] << 24);
    for (uint32_t y = 0; y < 4 && y < max_h; y++) {
        uint8_t *row = dst + (size_t)y * pitch;
        for (uint32_t x = 0; x < 4 && x < max_w; x++) {
            uint32_t k = y * 4 + x;
            uint32_t pi = (idx >> (k * 2)) & 3u;
            row[x * 4 + 0] = pal[pi][0];
            row[x * 4 + 1] = pal[pi][1];
            row[x * 4 + 2] = pal[pi][2];
            row[x * 4 + 3] = alpha[k];
        }
    }
}

static void transcode_d3d9_bc_surface(D3DFORMAT fmt, uint32_t w, uint32_t h,
                                      const uint8_t *src, uint32_t src_pitch,
                                      uint8_t *dst, uint32_t dst_pitch) {
    if (!src || !dst || !w || !h) return;
    uint32_t bx_cnt = std::max(1u, (w + 3u) >> 2);
    uint32_t by_cnt = std::max(1u, (h + 3u) >> 2);

    if (is_d3d9_bc123(fmt)) {
        bool is_bc1 = (fmt == D3DFMT_DXT1);
        bool is_bc2 = (fmt == D3DFMT_DXT2 || fmt == D3DFMT_DXT3);
        if (g_hw_astc_support) {
            for (uint32_t by = 0; by < by_cnt; by++) {
                const uint8_t *srow = src + (size_t)by * src_pitch;
                uint8_t *drow = dst + (size_t)by * dst_pitch;
                if (is_bc1) {
                    for (uint32_t bx = 0; bx < bx_cnt; bx++)
                        bc_transcode::transcode_bc1_block_to_astc(srow + (size_t)bx * 8u, drow + (size_t)bx * 16u);
                } else {
                    for (uint32_t bx = 0; bx < bx_cnt; bx++)
                        bc_transcode::transcode_bc23_block_to_astc(srow + (size_t)bx * 16u, is_bc2, drow + (size_t)bx * 16u);
                }
            }
        } else {
            for (uint32_t by = 0; by < by_cnt; by++) {
                const uint8_t *srow = src + (size_t)by * src_pitch;
                uint32_t mh = std::min(4u, h - by * 4u);
                for (uint32_t bx = 0; bx < bx_cnt; bx++) {
                    uint32_t mw = std::min(4u, w - bx * 4u);
                    uint8_t *dp = dst + (size_t)(by * 4u) * dst_pitch + (size_t)(bx * 4u) * 4u;
                    if (is_bc1) decode_bc1_sw_rgba8(srow + (size_t)bx * 8u, dp, dst_pitch, mw, mh);
                    else        decode_bc23_sw_rgba8(srow + (size_t)bx * 16u, is_bc2, dp, dst_pitch, mw, mh);
                }
            }
        }
    } else if (fmt == D3DFMT_ATI1) {
        if (g_hw_eac_support) {
            for (uint32_t by = 0; by < by_cnt; by++) {
                const uint8_t *srow = src + (size_t)by * src_pitch;
                uint8_t *drow = dst + (size_t)by * dst_pitch;
                for (uint32_t bx = 0; bx < bx_cnt; bx++)
                    bc_transcode::transcode_bc4_block_to_eac(srow + (size_t)bx * 8u, false, drow + (size_t)bx * 8u);
            }
        } else {
            uint8_t px[16];
            for (uint32_t by = 0; by < by_cnt; by++) {
                const uint8_t *srow = src + (size_t)by * src_pitch;
                uint32_t mh = std::min(4u, h - by * 4u);
                for (uint32_t bx = 0; bx < bx_cnt; bx++) {
                    bc_transcode::decode_bc4_block_u(srow + (size_t)bx * 8u, px);
                    uint32_t mw = std::min(4u, w - bx * 4u);
                    for (uint32_t y = 0; y < mh; y++)
                        memcpy(dst + (size_t)(by * 4u + y) * dst_pitch + (bx * 4u), px + y * 4u, mw);
                }
            }
        }
    } else if (fmt == D3DFMT_ATI2) {
        if (g_hw_eac_support) {
            for (uint32_t by = 0; by < by_cnt; by++) {
                const uint8_t *srow = src + (size_t)by * src_pitch;
                uint8_t *drow = dst + (size_t)by * dst_pitch;
                for (uint32_t bx = 0; bx < bx_cnt; bx++)
                    bc_transcode::transcode_bc5_block_to_eac(srow + (size_t)bx * 16u, false, drow + (size_t)bx * 16u);
            }
        } else {
            uint8_t rx[16], gx[16];
            for (uint32_t by = 0; by < by_cnt; by++) {
                const uint8_t *srow = src + (size_t)by * src_pitch;
                uint32_t mh = std::min(4u, h - by * 4u);
                for (uint32_t bx = 0; bx < bx_cnt; bx++) {
                    bc_transcode::decode_bc4_block_u(srow + (size_t)bx * 16u, rx);
                    bc_transcode::decode_bc4_block_u(srow + (size_t)bx * 16u + 8u, gx);
                    uint32_t mw = std::min(4u, w - bx * 4u);
                    for (uint32_t y = 0; y < mh; y++) {
                        uint8_t *dp = dst + (size_t)(by * 4u + y) * dst_pitch + (size_t)(bx * 4u) * 2u;
                        for (uint32_t x = 0; x < mw; x++) { dp[x * 2] = rx[y * 4 + x]; dp[x * 2 + 1] = gx[y * 4 + x]; }
                    }
                }
            }
        }
    }
}

// ---------------- COM Wrappers ----------------
struct LockRec {
    uint32_t staging;
    void    *host;
    uint32_t off, size, pitch, rows, rowbytes, slice, slices;
    bool     readonly;
    bool     dirty_tracked;
    uint32_t level;
    // Non-zero when transcoding DXT1-5 / ATI1-2 on Mali GPUs without HW BC
    D3DFORMAT bc_fmt = (D3DFORMAT)0;
    uint32_t  bc_w = 0, bc_h = 0, dst_pitch = 0, dst_slice = 0;
};

struct Wrap {
    ComObj    base;
    IUnknown *host;
    char      cls;
    uint32_t  size = 0, usage = 0;
    uint32_t  staging = 0;
    uint32_t  aligned_size = 0;
    int       tracked_slot = -1;
    bool      buf_protected = false;
    uint64_t  shader_hash = 0; // VS/PS/VertexDecl hash for startup PSO pre-compilation
    std::vector<LockRec> locks;
};

std::mutex g_mu;
std::unordered_map<void *, Wrap *> g_wraps;
const ComClass *class_for(char k);

Wrap *unwrap_w(uint32_t g) { return g ? reinterpret_cast<Wrap *>(com_host(g)) : nullptr; }
void *unwrap(uint32_t g) {
    if (!g) return nullptr;
    Wrap *w = unwrap_w(g);
    if (!w) { rt_log("[d3d9] guest passed unknown object: 0x%x", g); return nullptr; }
    return w->host;
}
uint32_t buffer_info(Wrap *w);

static void release_tracked_slot(Wrap *w) {
    if (w->tracked_slot >= 0) {
        int s = w->tracked_slot;
        if (w->buf_protected && w->staging && w->aligned_size) {
            mprotect(G2H(w->staging), w->aligned_size, PROT_READ | PROT_WRITE);
            w->buf_protected = false;
        }
        std::lock_guard<std::mutex> tl(g_tracked_mu);
        g_tracked[s].active.store(0, std::memory_order_release);
        g_tracked[s].base = 0;
        g_tracked[s].end  = 0;
        g_tracked[s].nchunks = 0;
        w->tracked_slot = -1;
    }
}

uint32_t wrap(void *host, char k) {
    if (!host) return 0;
    std::lock_guard<std::mutex> l(g_mu);
    if (k == 'b' || k == 'r') {
        auto *r = static_cast<IDirect3DResource9 *>(host);
        switch (r->GetType()) {
        case D3DRTYPE_TEXTURE:       k = 'T'; break;
        case D3DRTYPE_CUBETEXTURE:   k = 'C'; break;
        case D3DRTYPE_VOLUMETEXTURE: k = 'V'; break;
        case D3DRTYPE_SURFACE:       k = 'S'; break;
        case D3DRTYPE_VERTEXBUFFER:  k = 'B'; break;
        case D3DRTYPE_INDEXBUFFER:   k = 'X'; break;
        case D3DRTYPE_VOLUME:        k = 'v'; break;
        default:                     k = 'T'; break;
        }
    }
    auto it = g_wraps.find(host);
    if (it != g_wraps.end()) {
        if (it->second->cls == k) return it->second->base.guest;
        g_wraps.erase(it);
    }
    Wrap *w = new Wrap();
    w->host = static_cast<IUnknown *>(host);
    w->cls = k;
    uint32_t g = com_wrap(&w->base, class_for(k));
    g_wraps[host] = w;
    if (k == 'B' || k == 'X') buffer_info(w);
    return g;
}

void forget(Wrap *w) {
    {
        std::lock_guard<std::mutex> l(g_mu);
        g_wraps.erase(w->host);
    }
    if (w->cls == 'T' || w->cls == 'C' || w->cls == 'V' || w->cls == 'B' ||
        w->cls == 'X' || w->cls == 'D' || w->cls == 'K' || w->cls == 'P') {
        g_scache_gen.fetch_add(1u, std::memory_order_release);
    }
    release_tracked_slot(w);
    if (w->staging) {
        if (w->aligned_size) gvm_free(w->staging);
        else gfree(w->staging);
    }
    com_unwrap_free(&w->base);
    delete w;
}

typedef uintptr_t U;
typedef uint32_t (*Fn12)(void *, U, U, U, U, U, U, U, U, U, U, U, U);
void *vfn(IUnknown *o, int idx) { return (*reinterpret_cast<void ***>(o))[idx]; }

void pp_in(uint32_t g, D3DPRESENT_PARAMETERS *h) {
    h->BackBufferWidth            = rd32(g + 0);
    h->BackBufferHeight           = rd32(g + 4);
    h->BackBufferFormat           = (D3DFORMAT)rd32(g + 8);
    h->BackBufferCount            = rd32(g + 12);
    h->MultiSampleType            = (D3DMULTISAMPLE_TYPE)rd32(g + 16);
    h->MultiSampleQuality         = rd32(g + 20);
    h->SwapEffect                 = (D3DSWAPEFFECT)rd32(g + 24);
    h->hDeviceWindow              = (HWND)(uintptr_t)rd32(g + 28);
    h->Windowed                   = TRUE;
    h->EnableAutoDepthStencil     = (BOOL)rd32(g + 36);
    h->AutoDepthStencilFormat     = (D3DFORMAT)rd32(g + 40);
    h->Flags                      = rd32(g + 44);
    h->FullScreen_RefreshRateInHz = 0;
    h->PresentationInterval       = D3DPRESENT_INTERVAL_IMMEDIATE;
}
void pp_out(const D3DPRESENT_PARAMETERS *h, uint32_t g, BOOL orig_windowed) {
    wr32(g + 0, h->BackBufferWidth);
    wr32(g + 4, h->BackBufferHeight);
    wr32(g + 8, (uint32_t)h->BackBufferFormat);
    wr32(g + 12, h->BackBufferCount);
    wr32(g + 16, (uint32_t)h->MultiSampleType);
    wr32(g + 20, h->MultiSampleQuality);
    wr32(g + 24, (uint32_t)h->SwapEffect);
    wr32(g + 28, (uint32_t)(uintptr_t)h->hDeviceWindow);
    wr32(g + 32, (uint32_t)orig_windowed);
    wr32(g + 36, (uint32_t)h->EnableAutoDepthStencil);
    wr32(g + 40, (uint32_t)h->AutoDepthStencilFormat);
    wr32(g + 44, h->Flags);
    wr32(g + 48, h->FullScreen_RefreshRateInHz);
    wr32(g + 52, h->PresentationInterval);
}

static inline void record_current_pso(uint32_t prim_type) {
    if (__builtin_expect(!g_scache.pso_dirty && g_scache.last_prim_type == prim_type, 1)) return;
    g_scache.pso_dirty = false;
    g_scache.last_prim_type = prim_type;
    if (__builtin_expect(!g_scache.vs_hash || !g_scache.ps_hash, 0)) return;
    PsoKey k;
    k.vs_hash        = g_scache.vs_hash;
    k.ps_hash        = g_scache.ps_hash;
    k.decl_hash      = g_scache.decl_hash;
    k.prim_type      = prim_type;
    k.cull_mode      = g_scache.get_rs(D3DRS_CULLMODE, D3DCULL_CCW);
    k.z_enable       = g_scache.get_rs(D3DRS_ZENABLE, D3DZB_TRUE);
    k.z_write        = g_scache.get_rs(D3DRS_ZWRITEENABLE, TRUE);
    k.z_func         = g_scache.get_rs(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
    k.alpha_blend    = g_scache.get_rs(D3DRS_ALPHABLENDENABLE, FALSE);
    k.src_blend      = g_scache.get_rs(D3DRS_SRCBLEND, D3DBLEND_ONE);
    k.dst_blend      = g_scache.get_rs(D3DRS_DESTBLEND, D3DBLEND_ZERO);
    k.blend_op       = g_scache.get_rs(D3DRS_BLENDOP, D3DBLENDOP_ADD);
    k.alpha_test     = g_scache.get_rs(D3DRS_ALPHATESTENABLE, FALSE);
    k.alpha_func     = g_scache.get_rs(D3DRS_ALPHAFUNC, D3DCMP_ALWAYS);
    k.color_write    = g_scache.get_rs(D3DRS_COLORWRITEENABLE, 0x0Fu);
    k.stencil_enable = g_scache.get_rs(D3DRS_STENCILENABLE, FALSE);
    k.fvf            = (g_scache.fvf == D3D9StateCache::INV) ? 0u : g_scache.fvf;

    static PsoKey s_last_pso = {};
    static bool   s_has_last = false;
    if (__builtin_expect(s_has_last && k == s_last_pso, 1)) return;
    s_last_pso = k;
    s_has_last = true;

    std::lock_guard<std::mutex> l(g_bank_mu);
    if (g_pso_bank.size() < 4096u && g_pso_bank.insert(k).second)
        g_bank_dirty.store(true, std::memory_order_relaxed);
}

uint32_t forward(CPU *c, ComObj *self, const ComMethod *m) {
    Wrap *w = reinterpret_cast<Wrap *>(self);
    U a[12] = {0};
    void *outs[4] = {0}; uint32_t out_guest[4]; char out_cls[4]; int nout = 0;
    D3DPRESENT_PARAMETERS pps[2]; uint32_t pp_guest[2]; BOOL pp_orig_win[2]; int npp = 0;
    int ai = 0, slot = 1;
    for (const char *s = m->sig; *s; s++, slot++) {
        uint32_t v = M(slot);
        switch (*s) {
        case 'u': a[ai++] = v; break;
        case 'i': a[ai++] = (U)(intptr_t)(int32_t)v; break;
        case 'p': a[ai++] = (U)gp(v); break;
        case 'I': a[ai++] = (U)unwrap(v); break;
        case 'W': a[ai++] = (U)v; break;
        case 'n': a[ai++] = 0; break;
        case 'P':
            if (v) {
                pp_orig_win[npp] = (BOOL)rd32(v + 32);
                pp_in(v, &pps[npp]);
                if (pps[npp].BackBufferWidth && pps[npp].BackBufferHeight) {
                    g_bb_w = pps[npp].BackBufferWidth;
                    g_bb_h = pps[npp].BackBufferHeight;
                    g_bb_ready = true;
                    if (w->cls == 'd' && m->vidx == 16)
                        sync_swapchain_surface_size(g_bb_w, g_bb_h);
                }
                pp_guest[npp] = v;
                a[ai++] = (U)&pps[npp];
                npp++;
            } else a[ai++] = 0;
            break;
        case 'O':
            s++;
            if (v) { out_guest[nout] = v; out_cls[nout] = *s; a[ai++] = (U)&outs[nout]; nout++; }
            else a[ai++] = 0;
            break;
        default: rt_fatal("d3d9 bridge: bad signature %s", m->sig);
        }
    }
    uint32_t r = reinterpret_cast<Fn12>(vfn(w->host, m->vidx))(
        w->host, a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11]);
    if (w->cls == 'd' && m->vidx == 16) { // Reset
        g_recording_stateblock = false;
        g_scache_gen.fetch_add(1u, std::memory_order_release);
    }
    if (w->cls == 'd' && m->vidx == 60 && SUCCEEDED((HRESULT)r)) // BeginStateBlock
        g_recording_stateblock = true;
    if (w->cls == 'd' && m->vidx == 61) { // EndStateBlock
        g_recording_stateblock = false;
        g_scache_gen.fetch_add(1u, std::memory_order_release);
    }
    if (w->cls == 'L' && m->vidx == 5)  // IDirect3DStateBlock9::Apply
        g_scache_gen.fetch_add(1u, std::memory_order_release);
    if (w->cls == 'd' && (m->vidx == 83 || m->vidx == 84)) {
        g_perf_draws++;
        g_scache.sync();
        g_scache.vb[0] = D3D9StateCache::INV;
        g_scache.vb_off[0] = 0;
        g_scache.vb_stride[0] = 0;
        if (m->vidx == 84) g_scache.ib = D3D9StateCache::INV;
    }
    for (int k = 0; k < nout; k++) wr32(out_guest[k], wrap(outs[k], out_cls[k]));
    if ((int32_t)r < 0 && r != 0x8876086Au && strcmp(m->name, "GetData") && strcmp(m->name, "TestCooperativeLevel")) {
        LOGE("[d3d9] %s failed: 0x%08x", m->name, r);
    }
    for (int k = 0; k < npp; k++) pp_out(&pps[k], pp_guest[k], pp_orig_win[k]);
    return r;
}

// ---- IUnknown ----
uint32_t m_AddRef(CPU *c, ComObj *self, const ComMethod *m) { (void)c; (void)m; return reinterpret_cast<Wrap *>(self)->host->AddRef(); }
uint32_t m_Release(CPU *c, ComObj *self, const ComMethod *m) {
    (void)c; (void)m;
    Wrap *w = reinterpret_cast<Wrap *>(self);
    ULONG r = w->host->Release();
    if (r == 0) forget(w);
    return r;
}
char class_for_iid(REFIID iid) {
    if (iid == __uuidof(IDirect3DTexture9))       return 'T';
    if (iid == __uuidof(IDirect3DCubeTexture9))   return 'C';
    if (iid == __uuidof(IDirect3DVolumeTexture9)) return 'V';
    if (iid == __uuidof(IDirect3DBaseTexture9) || iid == __uuidof(IDirect3DResource9)) return 'b';
    if (iid == __uuidof(IDirect3DSurface9))       return 'S';
    if (iid == __uuidof(IDirect3DDevice9))        return 'd';
    if (iid == __uuidof(IDirect3D9))              return '3';
    if (iid == __uuidof(IDirect3DSwapChain9))     return 'W';
    return 0;
}
uint32_t m_QueryInterface(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    Wrap *w = reinterpret_cast<Wrap *>(self);
    if (!M(1) || !M(2)) return E_POINTER;
    IID iid; memcpy(&iid, G2H(M(1)), sizeof iid);
    void *out = nullptr;
    HRESULT hr = w->host->QueryInterface(iid, &out);
    if (FAILED(hr)) { wr32(M(2), 0); return (uint32_t)hr; }
    char k = class_for_iid(iid);
    if (!k) {
        if (iid == __uuidof(IUnknown)) k = w->cls;
        else { static_cast<IUnknown *>(out)->Release(); wr32(M(2), 0); return (uint32_t)E_NOINTERFACE; }
    }
    wr32(M(2), wrap(out, k));
    return 0;
}

// ---- Shader & VertexDecl Creation Hooks (feeds Startup Pre-Compile Bank) ----
uint32_t m_CreateVertexDeclaration(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    const D3DVERTEXELEMENT9 *el = (const D3DVERTEXELEMENT9 *)gp(M(1));
    uint32_t out = M(2);
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    IDirect3DVertexDeclaration9 *vd = nullptr;
    HRESULT hr = d->CreateVertexDeclaration(el, &vd);
    if (SUCCEEDED(hr) && vd) {
        uint32_t g = wrap(vd, 'D');
        if (el) {
            uint32_t n = 0;
            while (n < 63u && el[n].Stream != 0xFFu) n++;
            n++; // include D3DDECL_END()
            uint64_t h = fnv1a_64(el, n * sizeof(D3DVERTEXELEMENT9));
            if (Wrap *w = unwrap_w(g)) w->shader_hash = h;
            std::lock_guard<std::mutex> l(g_bank_mu);
            if (g_decl_bank.find(h) == g_decl_bank.end()) {
                g_decl_bank[h].assign(el, el + n);
                g_bank_dirty.store(true, std::memory_order_relaxed);
            }
        }
        if (out) wr32(out, g);
    } else if (out) {
        wr32(out, 0);
    }
    return (uint32_t)hr;
}

uint32_t m_CreateVertexShader(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    const DWORD *func = (const DWORD *)gp(M(1));
    uint32_t out = M(2);
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    IDirect3DVertexShader9 *vs = nullptr;
    HRESULT hr = d->CreateVertexShader(func, &vs);
    if (SUCCEEDED(hr) && vs) {
        uint32_t g = wrap(vs, 'K');
        uint32_t sz = measure_sm3_bytes(reinterpret_cast<const uint32_t *>(func));
        if (sz > 0) {
            uint64_t h = fnv1a_64(func, sz);
            if (Wrap *w = unwrap_w(g)) w->shader_hash = h;
            std::lock_guard<std::mutex> l(g_bank_mu);
            if (g_shader_bank.find(h) == g_shader_bank.end()) {
                ShaderEntry se; se.kind = 0;
                se.code.assign(reinterpret_cast<const uint8_t *>(func), reinterpret_cast<const uint8_t *>(func) + sz);
                g_shader_bank[h] = std::move(se);
                g_bank_dirty.store(true, std::memory_order_relaxed);
            }
        }
        if (out) wr32(out, g);
    } else if (out) {
        wr32(out, 0);
    }
    return (uint32_t)hr;
}

uint32_t m_CreatePixelShader(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    const DWORD *func = (const DWORD *)gp(M(1));
    uint32_t out = M(2);
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    IDirect3DPixelShader9 *ps = nullptr;
    HRESULT hr = d->CreatePixelShader(func, &ps);
    if (SUCCEEDED(hr) && ps) {
        uint32_t g = wrap(ps, 'P');
        uint32_t sz = measure_sm3_bytes(reinterpret_cast<const uint32_t *>(func));
        if (sz > 0) {
            uint64_t h = fnv1a_64(func, sz);
            if (Wrap *w = unwrap_w(g)) w->shader_hash = h;
            std::lock_guard<std::mutex> l(g_bank_mu);
            if (g_shader_bank.find(h) == g_shader_bank.end()) {
                ShaderEntry se; se.kind = 1;
                se.code.assign(reinterpret_cast<const uint8_t *>(func), reinterpret_cast<const uint8_t *>(func) + sz);
                g_shader_bank[h] = std::move(se);
                g_bank_dirty.store(true, std::memory_order_relaxed);
            }
        }
        if (out) wr32(out, g);
    } else if (out) {
        wr32(out, 0);
    }
    return (uint32_t)hr;
}

// ---- Specialized Hot-Path State & Draw Methods (Zero Sig-Parsing + Redundant Skip) ----
uint32_t m_BeginScene(CPU *c, ComObj *self, const ComMethod *m) {
    (void)c; (void)m;
    return (uint32_t)reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host)->BeginScene();
}
uint32_t m_EndScene(CPU *c, ComObj *self, const ComMethod *m) {
    (void)c; (void)m;
    return (uint32_t)reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host)->EndScene();
}
uint32_t m_SetRenderTarget(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    HRESULT hr = d->SetRenderTarget(M(1), static_cast<IDirect3DSurface9 *>(unwrap(M(2))));
    g_scache_gen.fetch_add(1u, std::memory_order_release);
    return (uint32_t)hr;
}
uint32_t m_SetDepthStencilSurface(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    HRESULT hr = d->SetDepthStencilSurface(static_cast<IDirect3DSurface9 *>(unwrap(M(1))));
    g_scache_gen.fetch_add(1u, std::memory_order_release);
    return (uint32_t)hr;
}

static inline bool is_pso_rs(uint32_t st) {
    switch (st) {
    case D3DRS_CULLMODE: case D3DRS_ZENABLE: case D3DRS_ZWRITEENABLE: case D3DRS_ZFUNC:
    case D3DRS_ALPHABLENDENABLE: case D3DRS_SRCBLEND: case D3DRS_DESTBLEND: case D3DRS_BLENDOP:
    case D3DRS_ALPHATESTENABLE: case D3DRS_ALPHAFUNC: case D3DRS_COLORWRITEENABLE: case D3DRS_STENCILENABLE:
        return true;
    default: return false;
    }
}

uint32_t m_SetRenderState(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    uint32_t st = M(1), val = M(2);
    if (__builtin_expect(!g_recording_stateblock, 1)) {
        g_scache.sync();
        if (__builtin_expect(st < 256u, 1)) {
            if (g_scache.rs_valid[st] && g_scache.rs[st] == val) return D3D_OK;
            g_scache.rs[st] = val;
            g_scache.rs_valid[st] = 1;
            if (is_pso_rs(st)) g_scache.pso_dirty = true;
        }
    }
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    return (uint32_t)d->SetRenderState((D3DRENDERSTATETYPE)st, val);
}

uint32_t m_SetSamplerState(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    uint32_t smp = M(1), type = M(2), val = M(3);
    int aniso = g_opt_aniso.load(std::memory_order_relaxed);
    if (aniso > 0) {
        if (type == D3DSAMP_MAXANISOTROPY) val = (uint32_t)aniso;
        else if (type == D3DSAMP_MINFILTER && aniso > 1 && val == D3DTEXF_LINEAR) val = D3DTEXF_ANISOTROPIC;
    }
    if (g_gpu_is_mali && !g_hw_bc_support && aniso == 1) {
        // Only apply aggressive bilinear point-mip fast path when user explicitly selects
        // Aniso = Off (1); Default (0) respects in-game PC Settings (Trilinear/AF/Bilinear).
        if (type == D3DSAMP_MAXANISOTROPY && val > 1u) val = 1u;
        else if (type == D3DSAMP_MINFILTER && val == D3DTEXF_ANISOTROPIC) val = D3DTEXF_LINEAR;
        else if (type == D3DSAMP_MIPFILTER && val == D3DTEXF_LINEAR) val = D3DTEXF_POINT;
    }
    if (type == D3DSAMP_MIPMAPLODBIAS) {
        int bias_t = g_opt_mip_bias_tenths.load(std::memory_order_relaxed);
        if (bias_t != 0) {
            float f = 0.0f; memcpy(&f, &val, 4);
            f += (float)bias_t * 0.1f;
            memcpy(&val, &f, 4);
        }
    }
    if (__builtin_expect(!g_recording_stateblock, 1)) {
        g_scache.sync();
        int si = map_sampler_idx(smp);
        if (__builtin_expect(si >= 0 && type < 16u, 1)) {
            if (g_scache.samp_valid[si][type] && g_scache.samp[si][type] == val) return D3D_OK;
            g_scache.samp[si][type] = val;
            g_scache.samp_valid[si][type] = 1;
        }
    }
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    return (uint32_t)d->SetSamplerState(smp, (D3DSAMPLERSTATETYPE)type, val);
}

uint32_t m_SetTextureStageState(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    uint32_t stage = M(1), type = M(2), val = M(3);
    if (__builtin_expect(!g_recording_stateblock, 1)) {
        g_scache.sync();
        if (__builtin_expect(stage < 8u && type < 33u, 1)) {
            if (g_scache.tss_valid[stage][type] && g_scache.tss[stage][type] == val) return D3D_OK;
            g_scache.tss[stage][type] = val;
            g_scache.tss_valid[stage][type] = 1;
        }
    }
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    return (uint32_t)d->SetTextureStageState(stage, (D3DTEXTURESTAGESTATETYPE)type, val);
}

uint32_t m_SetTexture(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    uint32_t stage = M(1), gtex = M(2);
    if (__builtin_expect(!g_recording_stateblock, 1)) {
        g_scache.sync();
        int si = map_sampler_idx(stage);
        if (__builtin_expect(si >= 0, 1)) {
            if (g_scache.tex[si] == gtex) return D3D_OK;
            g_scache.tex[si] = gtex;
        }
    }
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    return (uint32_t)d->SetTexture(stage, static_cast<IDirect3DBaseTexture9 *>(unwrap(gtex)));
}

uint32_t m_SetVertexDeclaration(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    uint32_t g = M(1);
    Wrap *w = unwrap_w(g);
    if (__builtin_expect(!g_recording_stateblock, 1)) {
        g_scache.sync();
        if (g_scache.decl == g) return D3D_OK;
        g_scache.decl = g;
        g_scache.fvf = D3D9StateCache::INV;
        g_scache.pso_dirty = true;
        g_scache.decl_hash = w ? w->shader_hash : 0;
    }
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    return (uint32_t)d->SetVertexDeclaration(w ? static_cast<IDirect3DVertexDeclaration9 *>(w->host) : nullptr);
}

uint32_t m_SetFVF(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    uint32_t fvf = M(1);
    if (__builtin_expect(!g_recording_stateblock, 1)) {
        g_scache.sync();
        if (g_scache.fvf == fvf && g_scache.decl == 0) return D3D_OK;
        g_scache.fvf = fvf;
        g_scache.decl = 0;
        g_scache.decl_hash = 0;
        g_scache.pso_dirty = true;
    }
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    return (uint32_t)d->SetFVF(fvf);
}

uint32_t m_SetVertexShader(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    uint32_t g = M(1);
    Wrap *w = unwrap_w(g);
    if (__builtin_expect(!g_recording_stateblock, 1)) {
        g_scache.sync();
        if (g_scache.vs == g) return D3D_OK;
        g_scache.vs = g;
        g_scache.pso_dirty = true;
        g_scache.vs_hash = w ? w->shader_hash : 0;
    }
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    return (uint32_t)d->SetVertexShader(w ? static_cast<IDirect3DVertexShader9 *>(w->host) : nullptr);
}

uint32_t m_SetPixelShader(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    uint32_t g = M(1);
    Wrap *w = unwrap_w(g);
    if (__builtin_expect(!g_recording_stateblock, 1)) {
        g_scache.sync();
        if (g_scache.ps == g) return D3D_OK;
        g_scache.ps = g;
        g_scache.pso_dirty = true;
        g_scache.ps_hash = w ? w->shader_hash : 0;
    }
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    return (uint32_t)d->SetPixelShader(w ? static_cast<IDirect3DPixelShader9 *>(w->host) : nullptr);
}

uint32_t m_SetIndices(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    uint32_t g = M(1);
    if (__builtin_expect(!g_recording_stateblock, 1)) {
        g_scache.sync();
        if (g_scache.ib == g) return D3D_OK;
        g_scache.ib = g;
    }
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    return (uint32_t)d->SetIndices(static_cast<IDirect3DIndexBuffer9 *>(unwrap(g)));
}

uint32_t m_SetStreamSource(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    uint32_t st = M(1), gvb = M(2), off = M(3), stride = M(4);
    if (__builtin_expect(!g_recording_stateblock, 1)) {
        g_scache.sync();
        if (__builtin_expect(st < 16u, 1)) {
            if (g_scache.vb[st] == gvb && g_scache.vb_off[st] == off && g_scache.vb_stride[st] == stride)
                return D3D_OK;
            g_scache.vb[st] = gvb;
            g_scache.vb_off[st] = off;
            g_scache.vb_stride[st] = stride;
        }
    }
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    return (uint32_t)d->SetStreamSource(st, static_cast<IDirect3DVertexBuffer9 *>(unwrap(gvb)), off, stride);
}

uint32_t m_SetStreamSourceFreq(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    uint32_t st = M(1), freq = M(2);
    if (__builtin_expect(!g_recording_stateblock, 1)) {
        g_scache.sync();
        if (__builtin_expect(st < 16u, 1)) {
            if (g_scache.vb_freq_valid[st] && g_scache.vb_freq[st] == freq) return D3D_OK;
            g_scache.vb_freq[st] = freq;
            g_scache.vb_freq_valid[st] = 1;
        }
    }
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    return (uint32_t)d->SetStreamSourceFreq(st, freq);
}

uint32_t m_SetVSConstF(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    uint32_t start = M(1), gdata = M(2), cnt = M(3);
    const float *src = (const float *)gp(gdata);
    if (!src || !cnt) return D3D_OK;
    if (__builtin_expect(!g_recording_stateblock, 1)) {
        g_scache.sync();
        if (__builtin_expect(start + cnt <= 256u, 1)) {
            if (D3D9StateCache::mask_all_set(g_scache.vs_c_mask, start, cnt) &&
                memcmp(&g_scache.vs_c[start * 4u], src, (size_t)cnt * 16u) == 0)
                return D3D_OK;
            memcpy(&g_scache.vs_c[start * 4u], src, (size_t)cnt * 16u);
            D3D9StateCache::mask_set_range(g_scache.vs_c_mask, start, cnt);
        }
    }
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    return (uint32_t)d->SetVertexShaderConstantF(start, src, cnt);
}

uint32_t m_SetPSConstF(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    uint32_t start = M(1), gdata = M(2), cnt = M(3);
    const float *src = (const float *)gp(gdata);
    if (!src || !cnt) return D3D_OK;
    if (__builtin_expect(!g_recording_stateblock, 1)) {
        g_scache.sync();
        if (__builtin_expect(start + cnt <= 224u, 1)) {
            if (D3D9StateCache::mask_all_set(g_scache.ps_c_mask, start, cnt) &&
                memcmp(&g_scache.ps_c[start * 4u], src, (size_t)cnt * 16u) == 0)
                return D3D_OK;
            memcpy(&g_scache.ps_c[start * 4u], src, (size_t)cnt * 16u);
            D3D9StateCache::mask_set_range(g_scache.ps_c_mask, start, cnt);
        }
    }
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    return (uint32_t)d->SetPixelShaderConstantF(start, src, cnt);
}

uint32_t m_SetVSConstB(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    uint32_t start = M(1), gdata = M(2), cnt = M(3);
    const BOOL *src = (const BOOL *)gp(gdata);
    if (!src || !cnt) return D3D_OK;
    if (__builtin_expect(!g_recording_stateblock, 1)) {
        g_scache.sync();
        if (__builtin_expect(start + cnt <= 16u, 1)) {
            bool match = true;
            for (uint32_t i = 0; i < cnt; i++) {
                int32_t v = src[i] ? 1 : 0;
                if (!g_scache.vs_b_valid[start + i] || g_scache.vs_b[start + i] != v) { match = false; break; }
            }
            if (match) return D3D_OK;
            for (uint32_t i = 0; i < cnt; i++) { g_scache.vs_b[start + i] = src[i] ? 1 : 0; g_scache.vs_b_valid[start + i] = 1; }
        }
    }
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    return (uint32_t)d->SetVertexShaderConstantB(start, src, cnt);
}

uint32_t m_SetPSConstB(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    uint32_t start = M(1), gdata = M(2), cnt = M(3);
    const BOOL *src = (const BOOL *)gp(gdata);
    if (!src || !cnt) return D3D_OK;
    if (__builtin_expect(!g_recording_stateblock, 1)) {
        g_scache.sync();
        if (__builtin_expect(start + cnt <= 16u, 1)) {
            bool match = true;
            for (uint32_t i = 0; i < cnt; i++) {
                int32_t v = src[i] ? 1 : 0;
                if (!g_scache.ps_b_valid[start + i] || g_scache.ps_b[start + i] != v) { match = false; break; }
            }
            if (match) return D3D_OK;
            for (uint32_t i = 0; i < cnt; i++) { g_scache.ps_b[start + i] = src[i] ? 1 : 0; g_scache.ps_b_valid[start + i] = 1; }
        }
    }
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    return (uint32_t)d->SetPixelShaderConstantB(start, src, cnt);
}

uint32_t m_SetVSConstI(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    uint32_t start = M(1), gdata = M(2), cnt = M(3);
    const int *src = (const int *)gp(gdata);
    if (!src || !cnt) return D3D_OK;
    if (__builtin_expect(!g_recording_stateblock, 1)) {
        g_scache.sync();
        if (__builtin_expect(start + cnt <= 16u, 1)) {
            bool all_valid = true;
            for (uint32_t i = 0; i < cnt; i++) if (!g_scache.vs_i_valid[start + i]) { all_valid = false; break; }
            if (all_valid && memcmp(&g_scache.vs_i[start * 4u], src, (size_t)cnt * 16u) == 0) return D3D_OK;
            memcpy(&g_scache.vs_i[start * 4u], src, (size_t)cnt * 16u);
            memset(&g_scache.vs_i_valid[start], 1, cnt);
        }
    }
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    return (uint32_t)d->SetVertexShaderConstantI(start, src, cnt);
}

uint32_t m_SetPSConstI(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    uint32_t start = M(1), gdata = M(2), cnt = M(3);
    const int *src = (const int *)gp(gdata);
    if (!src || !cnt) return D3D_OK;
    if (__builtin_expect(!g_recording_stateblock, 1)) {
        g_scache.sync();
        if (__builtin_expect(start + cnt <= 16u, 1)) {
            bool all_valid = true;
            for (uint32_t i = 0; i < cnt; i++) if (!g_scache.ps_i_valid[start + i]) { all_valid = false; break; }
            if (all_valid && memcmp(&g_scache.ps_i[start * 4u], src, (size_t)cnt * 16u) == 0) return D3D_OK;
            memcpy(&g_scache.ps_i[start * 4u], src, (size_t)cnt * 16u);
            memset(&g_scache.ps_i_valid[start], 1, cnt);
        }
    }
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    return (uint32_t)d->SetPixelShaderConstantI(start, src, cnt);
}

uint32_t m_SetViewport(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    const D3DVIEWPORT9 *vp = (const D3DVIEWPORT9 *)gp(M(1));
    if (!vp) return (uint32_t)D3DERR_INVALIDCALL;
    if (__builtin_expect(!g_recording_stateblock, 1)) {
        g_scache.sync();
        if (g_scache.vp_valid && memcmp(&g_scache.vp, vp, sizeof *vp) == 0) return D3D_OK;
        g_scache.vp = *vp;
        g_scache.vp_valid = true;
    }
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    return (uint32_t)d->SetViewport(vp);
}

uint32_t m_SetScissorRect(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    const RECT *rc = (const RECT *)gp(M(1));
    if (!rc) return (uint32_t)D3DERR_INVALIDCALL;
    if (__builtin_expect(!g_recording_stateblock, 1)) {
        g_scache.sync();
        if (g_scache.sc_valid && memcmp(&g_scache.sc, rc, sizeof *rc) == 0) return D3D_OK;
        g_scache.sc = *rc;
        g_scache.sc_valid = true;
    }
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    return (uint32_t)d->SetScissorRect(rc);
}

uint32_t m_DrawPrimitive(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    uint32_t pt = M(1);
    record_current_pso(pt);
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    g_perf_draws++;
    uint64_t t0 = fast_ticks();
    HRESULT hr = d->DrawPrimitive((D3DPRIMITIVETYPE)pt, M(2), M(3));
    g_tk_d3d += fast_ticks() - t0;
    return (uint32_t)hr;
}

uint32_t m_DrawIndexedPrimitive(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    uint32_t pt = M(1);
    record_current_pso(pt);
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    g_perf_draws++;
    uint64_t t0 = fast_ticks();
    HRESULT hr = d->DrawIndexedPrimitive((D3DPRIMITIVETYPE)pt, (INT)M(2), M(3), M(4), M(5), M(6));
    g_tk_d3d += fast_ticks() - t0;
    return (uint32_t)hr;
}

// ---- Adapter & Device Specials ----
uint32_t m_GetAdapterIdentifier(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    auto *d = reinterpret_cast<IDirect3D9 *>(reinterpret_cast<Wrap *>(self)->host);
    D3DADAPTER_IDENTIFIER9 id = {};
    HRESULT hr = d->GetAdapterIdentifier(M(1), M(2), &id);
    if (SUCCEEDED(hr) && M(3)) memcpy(G2H(M(3)), &id, 1100);
    return (uint32_t)hr;
}
uint32_t m_GetAdapterModeCount(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    D3DFORMAT fmt = (D3DFORMAT)M(2);
    if (fmt == D3DFMT_X8R8G8B8 || fmt == D3DFMT_A8R8G8B8) return kNumStdModes;
    auto *d = reinterpret_cast<IDirect3D9 *>(reinterpret_cast<Wrap *>(self)->host);
    return d->GetAdapterModeCount(M(1), fmt);
}
uint32_t m_EnumAdapterModes(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    D3DFORMAT fmt = (D3DFORMAT)M(2);
    uint32_t mode_idx = M(3), out = M(4);
    if (fmt == D3DFMT_X8R8G8B8 || fmt == D3DFMT_A8R8G8B8) {
        if (mode_idx >= kNumStdModes || !out) return (uint32_t)D3DERR_INVALIDCALL;
        wr32(out + 0, kStdModes[mode_idx].w);
        wr32(out + 4, kStdModes[mode_idx].h);
        wr32(out + 8, 60);
        wr32(out + 12, (uint32_t)fmt);
        return D3D_OK;
    }
    auto *d = reinterpret_cast<IDirect3D9 *>(reinterpret_cast<Wrap *>(self)->host);
    D3DDISPLAYMODE dm = {};
    HRESULT hr = d->EnumAdapterModes(M(1), fmt, mode_idx, &dm);
    if (SUCCEEDED(hr) && out) memcpy(G2H(out), &dm, sizeof dm);
    return (uint32_t)hr;
}
uint32_t m_GetAdapterDisplayMode(CPU *c, ComObj *self, const ComMethod *m) {
    (void)self; (void)m;
    uint32_t out = M(2);
    if (!out) return (uint32_t)D3DERR_INVALIDCALL;
    wr32(out + 0, 1920u);
    wr32(out + 4, 1080u);
    wr32(out + 8, 60u);
    wr32(out + 12, (uint32_t)D3DFMT_X8R8G8B8);
    return D3D_OK;
}
uint32_t m_GetAdapterMonitor(CPU *c, ComObj *self, const ComMethod *m) { (void)c; (void)self; (void)m; return 1; }

uint32_t m_CreateDevice(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    auto *d = reinterpret_cast<IDirect3D9 *>(reinterpret_cast<Wrap *>(self)->host);
    uint32_t adapter = M(1), devtype = M(2), hwnd = M(3), flags = M(4), gpp = M(5), out = M(6);
    D3DPRESENT_PARAMETERS pp = {};
    BOOL orig_win = TRUE;
    if (gpp) {
        orig_win = (BOOL)rd32(gpp + 32);
        pp_in(gpp, &pp);
        if (!pp.hDeviceWindow) pp.hDeviceWindow = (HWND)(uintptr_t)(hwnd ? hwnd : 1u);
        if (pp.BackBufferWidth && pp.BackBufferHeight) {
            g_bb_w = pp.BackBufferWidth; g_bb_h = pp.BackBufferHeight;
            g_bb_ready = true;
            sync_swapchain_surface_size(g_bb_w, g_bb_h);
        }
        LOGI("CreateDevice %ux%u fmt=%u msaa=%u depth=%d/%u flags=0x%x",
             pp.BackBufferWidth, pp.BackBufferHeight, (uint32_t)pp.BackBufferFormat,
             (uint32_t)pp.MultiSampleType, pp.EnableAutoDepthStencil, (uint32_t)pp.AutoDepthStencilFormat, flags);
        fprintf(stderr, "[d3d9] CreateDevice %ux%u fmt=%u msaa=%u depth=%d/%u flags=0x%x\n",
                pp.BackBufferWidth, pp.BackBufferHeight, (uint32_t)pp.BackBufferFormat,
                (uint32_t)pp.MultiSampleType, pp.EnableAutoDepthStencil, (uint32_t)pp.AutoDepthStencilFormat, flags);
        fflush(stderr);
    }
    IDirect3DDevice9 *dev = nullptr;
    HRESULT hr = d->CreateDevice(adapter, (D3DDEVTYPE)devtype, (HWND)(uintptr_t)(hwnd ? hwnd : 1u), flags, &pp, &dev);
    if (SUCCEEDED(hr)) {
        // Double-check DXVK's actual BC / remapped ASTC & EAC support so bridge and DXVK agree
        // (D3D9 CheckDeviceFormat requires an adapter display format like D3DFMT_X8R8G8B8, not A8R8G8B8!)
        if (!g_hw_bc_support) {
            if (g_hw_astc_support && FAILED(d->CheckDeviceFormat(adapter, (D3DDEVTYPE)devtype, D3DFMT_X8R8G8B8, 0, D3DRTYPE_TEXTURE, D3DFMT_DXT1))) {
                g_hw_astc_support = false;
                fprintf(stderr, "[d3d9] DXVK CheckDeviceFormat(DXT1) failed -> SW RGBA8 fallback\n");
            }
            if (g_hw_eac_support && FAILED(d->CheckDeviceFormat(adapter, (D3DDEVTYPE)devtype, D3DFMT_X8R8G8B8, 0, D3DRTYPE_TEXTURE, D3DFMT_ATI1))) {
                g_hw_eac_support = false;
                fprintf(stderr, "[d3d9] DXVK CheckDeviceFormat(ATI1) failed -> SW R8/RG8 fallback\n");
            }
            fprintf(stderr, "[d3d9] Mali BC transcode active: DXT1-5=%s ATI1/2=%s\n",
                    g_hw_astc_support ? "HW ASTC 4x4" : "SW RGBA8",
                    g_hw_eac_support  ? "HW EAC"      : "SW R8/RG8");
            fflush(stderr);
        }
        // Pre-compile all recorded shaders & PSOs on startup and auto-save VkPipelineCache!
        run_startup_prewarm(dev);
        g_scache_gen.fetch_add(1u, std::memory_order_release);
        if (gpp) pp_out(&pp, gpp, orig_win);
        if (out) wr32(out, wrap(dev, 'd'));
        LOGI("CreateDevice OK: dev=%p (%ux%u)", (void *)dev, pp.BackBufferWidth, pp.BackBufferHeight);
    } else {
        LOGE("CreateDevice FAILED: 0x%08x", (uint32_t)hr);
        fprintf(stderr, "[d3d9] CreateDevice FAILED: 0x%08x\n", (uint32_t)hr);
        fflush(stderr);
    }
    return (uint32_t)hr;
}

static inline bool compute_aspect_present_rect(RECT *out) {
    if (g_opt_aspect_mode.load(std::memory_order_relaxed) != 0)
        return false; // 1 = Stretch (Full Screen)
    uint32_t sw = g_surf_w_atom.load(std::memory_order_acquire);
    uint32_t sh = g_surf_h_atom.load(std::memory_order_acquire);
    uint32_t bw = g_bb_w, bh = g_bb_h;
    if (!sw || !sh || !bw || !bh) return false;
    uint64_t lhs = (uint64_t)sw * bh;
    uint64_t rhs = (uint64_t)bw * sh;
    if (lhs == rhs) return false; // Exact aspect match -> full swapchain
    uint32_t dw, dh, ox = 0, oy = 0;
    if (lhs > rhs) {
        // Panel/surface is wider than game (e.g. 20:9 phone with 16:9 game) -> centered pillarbox
        dh = sh;
        dw = (uint32_t)(((uint64_t)bw * sh + bh / 2) / bh);
        if (dw > sw) dw = sw;
        ox = (sw - dw) / 2u;
    } else {
        // Panel/surface is taller than game (e.g. tablet with 16:9 game) -> centered letterbox
        dw = sw;
        dh = (uint32_t)(((uint64_t)bh * sw + bw / 2) / bw);
        if (dh > sh) dh = sh;
        oy = (sh - dh) / 2u;
    }
    out->left   = (LONG)ox;
    out->top    = (LONG)oy;
    out->right  = (LONG)(ox + dw);
    out->bottom = (LONG)(oy + dh);
    return true;
}

uint32_t m_Present(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    const RECT *src = (const RECT *)gp(M(1));
    const RECT *dst = (const RECT *)gp(M(2));
    RECT fit_dst;
    if (!dst && compute_aspect_present_rect(&fit_dst)) dst = &fit_dst;
    uint64_t t0 = fast_ticks();
    HRESULT hr = d->Present(src, dst, (HWND)(uintptr_t)M(3), nullptr);
    on_frame_presented(fast_ticks() - t0);
    return (uint32_t)hr;
}
uint32_t m_SwapPresent(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    auto *s = reinterpret_cast<IDirect3DSwapChain9 *>(reinterpret_cast<Wrap *>(self)->host);
    const RECT *src = (const RECT *)gp(M(1));
    const RECT *dst = (const RECT *)gp(M(2));
    RECT fit_dst;
    if (!dst && compute_aspect_present_rect(&fit_dst)) dst = &fit_dst;
    uint64_t t0 = fast_ticks();
    HRESULT hr = s->Present(src, dst, (HWND)(uintptr_t)M(3), nullptr, M(5));
    on_frame_presented(fast_ticks() - t0);
    return (uint32_t)hr;
}

uint32_t m_GetCreationParameters(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    D3DDEVICE_CREATION_PARAMETERS p = {};
    HRESULT hr = d->GetCreationParameters(&p);
    if (SUCCEEDED(hr) && M(1)) {
        wr32(M(1), p.AdapterOrdinal); wr32(M(1) + 4, (uint32_t)p.DeviceType);
        wr32(M(1) + 8, (uint32_t)(uintptr_t)p.hFocusWindow); wr32(M(1) + 12, p.BehaviorFlags);
    }
    return (uint32_t)hr;
}
uint32_t m_GetPresentParameters(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    auto *s = reinterpret_cast<IDirect3DSwapChain9 *>(reinterpret_cast<Wrap *>(self)->host);
    D3DPRESENT_PARAMETERS p = {};
    HRESULT hr = s->GetPresentParameters(&p);
    if (SUCCEEDED(hr) && M(1)) pp_out(&p, M(1), p.Windowed);
    return (uint32_t)hr;
}
uint32_t m_Clear(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    auto *d = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host);
    uint64_t t0 = fast_ticks();
    HRESULT hr = d->Clear(M(1), (const D3DRECT *)gp(M(2)), M(3), M(4), MF(5), M(6));
    g_tk_d3d += fast_ticks() - t0;
    return (uint32_t)hr;
}
uint32_t m_SetNPatchMode(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    return (uint32_t)reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host)->SetNPatchMode(MF(1));
}
uint32_t m_GetNPatchMode(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    FPUSH(c, reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host)->GetNPatchMode());
    return 0;
}
uint32_t m_GetDC(CPU *c, ComObj *self, const ComMethod *m) { (void)c; (void)self; (void)m; return (uint32_t)D3DERR_INVALIDCALL; }
uint32_t m_GetAvailableTextureMem(CPU *c, ComObj *self, const ComMethod *m) {
    (void)c; (void)m;
    UINT v = reinterpret_cast<IDirect3DDevice9 *>(reinterpret_cast<Wrap *>(self)->host)->GetAvailableTextureMem();
    return v > 0x7FC00000u ? 0x7FC00000u : v;
}

// ---- Locks: Guest Staging Memory + 64 KiB Dirty-Chunk Tracking ----
uint32_t buffer_info(Wrap *w) {
    if (w->cls == 'B') {
        D3DVERTEXBUFFER_DESC d = {};
        static_cast<IDirect3DVertexBuffer9 *>((void *)w->host)->GetDesc(&d);
        w->size = d.Size; w->usage = d.Usage;
    } else {
        D3DINDEXBUFFER_DESC d = {};
        static_cast<IDirect3DIndexBuffer9 *>((void *)w->host)->GetDesc(&d);
        w->size = d.Size; w->usage = d.Usage;
    }
    return w->size;
}

static bool ensure_dirty_tracking_slot(Wrap *w) {
    if (w->tracked_slot >= 0) return true;
    uint32_t aligned = (w->size + DIRTY_CHUNK_SIZE - 1u) & ~(DIRTY_CHUNK_SIZE - 1u);
    uint32_t nchunks = aligned >> DIRTY_CHUNK_SHIFT;
    if (nchunks == 0 || nchunks > DIRTY_MAX_CHUNKS) return false;

    uint32_t g = gvm_alloc(0, aligned, 1, 4);
    if (!g) return false;
    uintptr_t base = (uintptr_t)G2H(g);
    if (base & (DIRTY_CHUNK_SIZE - 1u)) { gvm_free(g); return false; }

    int slot = -1;
    {
        std::lock_guard<std::mutex> tl(g_tracked_mu);
        for (uint32_t i = 0; i < DIRTY_MAX_SLOTS; i++) {
            if (g_tracked[i].active.load(std::memory_order_relaxed) == 0) {
                g_tracked[i].base = base;
                g_tracked[i].end  = base + aligned;
                g_tracked[i].nchunks = nchunks;
                memset(g_tracked[i].dirty_bits, 0, sizeof g_tracked[i].dirty_bits);
                g_tracked[i].active.store(1, std::memory_order_release);
                slot = (int)i;
                break;
            }
        }
    }
    if (slot < 0) { gvm_free(g); return false; }

    if (w->staging) {
        if (w->aligned_size) gvm_free(w->staging);
        else gfree(w->staging);
    }
    w->staging = g;
    w->aligned_size = aligned;
    w->tracked_slot = slot;
    return true;
}

uint32_t m_BufLock(CPU *c, ComObj *self, const ComMethod *m) {
    (void)m;
    Wrap *w = reinterpret_cast<Wrap *>(self);
    uint32_t off = M(1), size = M(2), pp = M(3), flags = M(4);
    void *hp = nullptr;
    uint64_t t0 = fast_ticks();
    HRESULT hr = w->cls == 'B'
        ? static_cast<IDirect3DVertexBuffer9 *>((void *)w->host)->Lock(off, size, &hp, flags)
        : static_cast<IDirect3DIndexBuffer9 *>((void *)w->host)->Lock(off, size, &hp, flags);
    g_tk_d3d += fast_ticks() - t0;
    if (FAILED(hr)) return (uint32_t)hr;

    if (off > w->size) off = w->size;
    uint32_t n = size ? size : (w->size - off);
    if (off + n > w->size) n = w->size - off;
    bool readonly = (flags & D3DLOCK_READONLY) != 0;
    bool want_dirty = (!readonly && (flags & D3DLOCK_DISCARD) && off == 0 && n >= DIRTY_MIN_BYTES && w->locks.empty());

    bool use_dirty = false;
    if (want_dirty && ensure_dirty_tracking_slot(w)) {
        TrackedRegion &tr = g_tracked[w->tracked_slot];
        memset(tr.dirty_bits, 0, sizeof tr.dirty_bits);
        if (mprotect((void *)tr.base, w->aligned_size, PROT_READ) == 0) {
            w->buf_protected = true;
            use_dirty = true;
        }
    }
    if (!use_dirty) {
        if (w->buf_protected && w->staging && w->aligned_size) {
            mprotect(G2H(w->staging), w->aligned_size, PROT_READ | PROT_WRITE);
            w->buf_protected = false;
        }
        if (!w->staging) w->staging = gmalloc(w->size ? w->size : 16);
        if (!(flags & D3DLOCK_DISCARD) && !(w->usage & D3DUSAGE_WRITEONLY) && n)
            memcpy(G2H(w->staging + off), hp, n);
    }

    w->locks.push_back(LockRec{w->staging + off, hp, off, n, 0, 0, 0, 0, 0, readonly, use_dirty, 0});
    wr32(pp, w->staging + off);
    return 0;
}

uint32_t m_BufUnlock(CPU *c, ComObj *self, const ComMethod *m) {
    (void)c; (void)m;
    Wrap *w = reinterpret_cast<Wrap *>(self);
    uint64_t t0 = fast_ticks();
    for (auto &l : w->locks) {
        if (l.readonly || !l.size) continue;
        if (l.dirty_tracked && w->tracked_slot >= 0) {
            TrackedRegion &tr = g_tracked[w->tracked_slot];
            const uint8_t *src = (const uint8_t *)G2H(w->staging);
            uint8_t *dst = (uint8_t *)l.host;
            uint32_t nwords = (tr.nchunks + 63u) >> 6;
            for (uint32_t wi = 0; wi < nwords; wi++) {
                uint64_t bits = __atomic_exchange_n(&tr.dirty_bits[wi], 0ULL, __ATOMIC_ACQ_REL);
                while (bits) {
                    uint32_t b = (uint32_t)__builtin_ctzll(bits);
                    bits &= bits - 1ULL;
                    uint32_t ci = (wi << 6) + b;
                    uint32_t co = ci << DIRTY_CHUNK_SHIFT;
                    if (co < l.size) {
                        uint32_t len = std::min<uint32_t>(DIRTY_CHUNK_SIZE, l.size - co);
                        memcpy(dst + co, src + co, len);
                    }
                }
            }
            if (w->buf_protected) {
                mprotect(G2H(w->staging), w->aligned_size, PROT_READ | PROT_WRITE);
                w->buf_protected = false;
            }
        } else {
            memcpy(l.host, G2H(l.staging), l.size);
        }
    }
    w->locks.clear();
    HRESULT hr = w->cls == 'B'
        ? static_cast<IDirect3DVertexBuffer9 *>((void *)w->host)->Unlock()
        : static_cast<IDirect3DIndexBuffer9 *>((void *)w->host)->Unlock();
    g_tk_d3d += fast_ticks() - t0;
    return (uint32_t)hr;
}

void fmt_rows(D3DFORMAT f, uint32_t w, uint32_t h, uint32_t *rowbytes, uint32_t *rows) {
    uint32_t bpp;
    switch ((uint32_t)f) {
    case D3DFMT_DXT1: case MAKEFOURCC('A', 'T', 'I', '1'):
        *rowbytes = ((w + 3) / 4) * 8; *rows = (h + 3) / 4; return;
    case D3DFMT_DXT2: case D3DFMT_DXT3: case D3DFMT_DXT4: case D3DFMT_DXT5: case MAKEFOURCC('A', 'T', 'I', '2'):
        *rowbytes = ((w + 3) / 4) * 16; *rows = (h + 3) / 4; return;
    case D3DFMT_A8: case D3DFMT_L8: case D3DFMT_P8: case D3DFMT_A4L4: bpp = 1; break;
    case D3DFMT_R5G6B5: case D3DFMT_X1R5G5B5: case D3DFMT_A1R5G5B5: case D3DFMT_A4R4G4B4:
    case D3DFMT_A8L8: case D3DFMT_V8U8: case D3DFMT_L16: case D3DFMT_R16F:
    case D3DFMT_D16: case D3DFMT_D16_LOCKABLE: case D3DFMT_A8R3G3B2: case D3DFMT_X4R4G4B4: bpp = 2; break;
    case D3DFMT_A16B16G16R16: case D3DFMT_A16B16G16R16F: case D3DFMT_G32R32F: case D3DFMT_Q16W16V16U16: bpp = 8; break;
    case D3DFMT_A32B32G32R32F: bpp = 16; break;
    case D3DFMT_R8G8B8: bpp = 3; break;
    default: bpp = 4; break;
    }
    *rowbytes = w * bpp; *rows = h;
}

uint32_t lock2d(Wrap *w, uint32_t level, uint32_t face, uint32_t lr, uint32_t rectp, uint32_t flags) {
    D3DSURFACE_DESC desc = {};
    D3DLOCKED_RECT hl = {};
    RECT *rect = (RECT *)gp(rectp);
    HRESULT hr;
    switch (w->cls) {
    case 'T': { auto *t = static_cast<IDirect3DTexture9 *>((void *)w->host); t->GetLevelDesc(level, &desc); hr = t->LockRect(level, &hl, rect, flags); break; }
    case 'C': { auto *t = static_cast<IDirect3DCubeTexture9 *>((void *)w->host); t->GetLevelDesc(level, &desc); hr = t->LockRect((D3DCUBEMAP_FACES)face, level, &hl, rect, flags); break; }
    default:  { auto *s = static_cast<IDirect3DSurface9 *>((void *)w->host); s->GetDesc(&desc); hr = s->LockRect(&hl, rect, flags); break; }
    }
    if (FAILED(hr)) return (uint32_t)hr;
    uint32_t rw = desc.Width, rh = desc.Height;
    if (rect) { rw = (uint32_t)(rect->right - rect->left); rh = (uint32_t)(rect->bottom - rect->top); }
    uint32_t rowbytes, rows;
    fmt_rows(desc.Format, rw, rh, &rowbytes, &rows);

    bool need_bc_transcode = (!g_hw_bc_support && is_d3d9_bc(desc.Format));
    if (need_bc_transcode) {
        uint32_t guest_pitch = rowbytes;
        uint32_t guest_bytes = rows ? guest_pitch * rows : 0;
        uint32_t st = gmalloc(guest_bytes ? guest_bytes : 16);
        // DXVK's LockImage applies atiHack (hl.Pitch = align(w, 4)) for ATI1/ATI2 instead of
        // the real EAC/R8/RG8 backing stride; compute the true backing stride here.
        uint32_t true_dst_pitch = (uint32_t)hl.Pitch;
        if (desc.Format == D3DFMT_ATI1) {
            uint32_t bx = std::max(1u, (desc.Width + 3u) >> 2);
            true_dst_pitch = g_hw_eac_support ? ((bx * 8u + 3u) & ~3u) : ((desc.Width + 3u) & ~3u);
        } else if (desc.Format == D3DFMT_ATI2) {
            uint32_t bx = std::max(1u, (desc.Width + 3u) >> 2);
            true_dst_pitch = g_hw_eac_support ? ((bx * 16u + 3u) & ~3u) : ((desc.Width * 2u + 3u) & ~3u);
        }
        LockRec rec{st, hl.pBits, 0, guest_bytes, guest_pitch, rows, rowbytes, 0, 0, (flags & D3DLOCK_READONLY) != 0, false, level | (face << 16)};
        rec.bc_fmt    = desc.Format;
        rec.bc_w      = rw;
        rec.bc_h      = rh;
        rec.dst_pitch = true_dst_pitch;
        w->locks.push_back(rec);
        wr32(lr, guest_pitch);
        wr32(lr + 4, st);
        return 0;
    }

    uint32_t pitch = (uint32_t)hl.Pitch;
    uint32_t bytes = rows ? pitch * (rows - 1) + rowbytes : 0;
    uint32_t st = gmalloc(bytes ? bytes : 16);
    if (!(flags & D3DLOCK_DISCARD) && bytes) memcpy(G2H(st), hl.pBits, bytes);
    w->locks.push_back(LockRec{st, hl.pBits, 0, bytes, pitch, rows, rowbytes, 0, 0, (flags & D3DLOCK_READONLY) != 0, false, level | (face << 16)});
    wr32(lr, pitch); wr32(lr + 4, st);
    return 0;
}

uint32_t unlock2d(Wrap *w, uint32_t level, uint32_t face) {
    uint32_t key = level | (face << 16);
    for (size_t k = 0; k < w->locks.size(); k++) {
        LockRec &l = w->locks[k];
        if (l.level != key) continue;
        if (!l.readonly && l.size) {
            if (l.bc_fmt != (D3DFORMAT)0) {
                transcode_d3d9_bc_surface(l.bc_fmt, l.bc_w, l.bc_h,
                                          (const uint8_t *)G2H(l.staging), l.pitch,
                                          (uint8_t *)l.host, l.dst_pitch);
            } else {
                memcpy(l.host, G2H(l.staging), l.size);
            }
        }
        gfree(l.staging);
        w->locks.erase(w->locks.begin() + (long)k);
        break;
    }
    switch (w->cls) {
    case 'T': return (uint32_t)static_cast<IDirect3DTexture9 *>((void *)w->host)->UnlockRect(level);
    case 'C': return (uint32_t)static_cast<IDirect3DCubeTexture9 *>((void *)w->host)->UnlockRect((D3DCUBEMAP_FACES)face, level);
    default:  return (uint32_t)static_cast<IDirect3DSurface9 *>((void *)w->host)->UnlockRect();
    }
}
uint32_t m_TexLockRect(CPU *c, ComObj *self, const ComMethod *m)    { (void)m; return lock2d(reinterpret_cast<Wrap *>(self), M(1), 0, M(2), M(3), M(4)); }
uint32_t m_TexUnlockRect(CPU *c, ComObj *self, const ComMethod *m)  { (void)m; return unlock2d(reinterpret_cast<Wrap *>(self), M(1), 0); }
uint32_t m_CubeLockRect(CPU *c, ComObj *self, const ComMethod *m)   { (void)m; return lock2d(reinterpret_cast<Wrap *>(self), M(2), M(1), M(3), M(4), M(5)); }
uint32_t m_CubeUnlockRect(CPU *c, ComObj *self, const ComMethod *m) { (void)m; return unlock2d(reinterpret_cast<Wrap *>(self), M(2), M(1)); }
uint32_t m_SurfLockRect(CPU *c, ComObj *self, const ComMethod *m)   { (void)m; return lock2d(reinterpret_cast<Wrap *>(self), 0, 0, M(1), M(2), M(3)); }
uint32_t m_SurfUnlockRect(CPU *c, ComObj *self, const ComMethod *m) { (void)c; (void)m; return unlock2d(reinterpret_cast<Wrap *>(self), 0, 0); }

// 3D Volume texture / volume LockBox & UnlockBox
uint32_t lock3d(Wrap *w, uint32_t level, uint32_t lb, uint32_t boxp, uint32_t flags) {
    D3DVOLUME_DESC desc = {};
    D3DLOCKED_BOX hl = {};
    D3DBOX *box = (D3DBOX *)gp(boxp);
    HRESULT hr;
    if (w->cls == 'V') {
        auto *vt = static_cast<IDirect3DVolumeTexture9 *>((void *)w->host);
        vt->GetLevelDesc(level, &desc);
        hr = vt->LockBox(level, &hl, box, flags);
    } else {
        auto *v = static_cast<IDirect3DVolume9 *>((void *)w->host);
        v->GetDesc(&desc);
        hr = v->LockBox(&hl, box, flags);
    }
    if (FAILED(hr)) return (uint32_t)hr;
    uint32_t bw = desc.Width, bh = desc.Height, bd = desc.Depth;
    if (box) { bw = box->Right - box->Left; bh = box->Bottom - box->Top; bd = box->Back - box->Front; }
    uint32_t rowbytes, rows;
    fmt_rows(desc.Format, bw, bh, &rowbytes, &rows);
    bool need_bc_transcode = (!g_hw_bc_support && is_d3d9_bc(desc.Format));
    if (need_bc_transcode) {
        uint32_t guest_rp = rowbytes;
        uint32_t guest_sp = guest_rp * rows;
        uint32_t guest_bytes = bd ? guest_sp * bd : 0;
        uint32_t st = gmalloc(guest_bytes ? guest_bytes : 16);
        LockRec rec{st, hl.pBits, 0, guest_bytes, guest_rp, rows, rowbytes, guest_sp, bd, (flags & D3DLOCK_READONLY) != 0, false, level};
        rec.bc_fmt    = desc.Format;
        rec.bc_w      = bw;
        rec.bc_h      = bh;
        rec.dst_pitch = (uint32_t)hl.RowPitch;
        rec.dst_slice = (uint32_t)hl.SlicePitch;
        w->locks.push_back(rec);
        wr32(lb + 0, guest_rp);
        wr32(lb + 4, guest_sp);
        wr32(lb + 8, st);
        return 0;
    }
    uint32_t rpitch = (uint32_t)hl.RowPitch;
    uint32_t spitch = (uint32_t)hl.SlicePitch;
    uint32_t bytes = (bd && rows) ? spitch * (bd - 1) + rpitch * (rows - 1) + rowbytes : 0;
    uint32_t st = gmalloc(bytes ? bytes : 16);
    if (!(flags & D3DLOCK_DISCARD) && bytes) memcpy(G2H(st), hl.pBits, bytes);
    w->locks.push_back(LockRec{st, hl.pBits, 0, bytes, rpitch, rows, rowbytes, spitch, bd, (flags & D3DLOCK_READONLY) != 0, false, level});
    wr32(lb + 0, rpitch);
    wr32(lb + 4, spitch);
    wr32(lb + 8, st);
    return 0;
}
uint32_t unlock3d(Wrap *w, uint32_t level) {
    for (size_t k = 0; k < w->locks.size(); k++) {
        LockRec &l = w->locks[k];
        if (l.level != level) continue;
        if (!l.readonly && l.size) {
            if (l.bc_fmt != (D3DFORMAT)0) {
                const uint8_t *src_base = (const uint8_t *)G2H(l.staging);
                uint8_t *dst_base = (uint8_t *)l.host;
                for (uint32_t z = 0; z < l.slices; z++) {
                    transcode_d3d9_bc_surface(l.bc_fmt, l.bc_w, l.bc_h,
                                              src_base + (size_t)z * l.slice, l.pitch,
                                              dst_base + (size_t)z * l.dst_slice, l.dst_pitch);
                }
            } else {
                memcpy(l.host, G2H(l.staging), l.size);
            }
        }
        gfree(l.staging);
        w->locks.erase(w->locks.begin() + (long)k);
        break;
    }
    if (w->cls == 'V') return (uint32_t)static_cast<IDirect3DVolumeTexture9 *>((void *)w->host)->UnlockBox(level);
    return (uint32_t)static_cast<IDirect3DVolume9 *>((void *)w->host)->UnlockBox();
}
uint32_t m_VolTexLockBox(CPU *c, ComObj *self, const ComMethod *m)   { (void)m; return lock3d(reinterpret_cast<Wrap *>(self), M(1), M(2), M(3), M(4)); }
uint32_t m_VolTexUnlockBox(CPU *c, ComObj *self, const ComMethod *m) { (void)m; return unlock3d(reinterpret_cast<Wrap *>(self), M(1)); }
uint32_t m_VolLockBox(CPU *c, ComObj *self, const ComMethod *m)      { (void)m; return lock3d(reinterpret_cast<Wrap *>(self), 0, M(1), M(2), M(3)); }
uint32_t m_VolUnlockBox(CPU *c, ComObj *self, const ComMethod *m)    { (void)c; (void)m; return unlock3d(reinterpret_cast<Wrap *>(self), 0); }

// ---------------- Method tables ----------------
constexpr int count_O(const char *s) { return *s ? (*s == 'O' ? 1 : 0) + count_O(s + 1) : 0; }
#define FWD(name, sig, idx) {name, (uint8_t)(1 + sizeof(sig) - 1 - count_O(sig)), forward, 0, sig, idx}
#define SPC(name, nargs, fn) {name, (uint8_t)(nargs), fn, 0, "", 0}
#define UNK SPC("QueryInterface", 3, m_QueryInterface), SPC("AddRef", 1, m_AddRef), SPC("Release", 1, m_Release)

const ComMethod d3d9_m[] = {
    UNK,
    FWD("RegisterSoftwareDevice", "p", 3), FWD("GetAdapterCount", "", 4), SPC("GetAdapterIdentifier", 4, m_GetAdapterIdentifier),
    SPC("GetAdapterModeCount", 3, m_GetAdapterModeCount), SPC("EnumAdapterModes", 5, m_EnumAdapterModes),
    SPC("GetAdapterDisplayMode", 3, m_GetAdapterDisplayMode), FWD("CheckDeviceType", "uuuuu", 9), FWD("CheckDeviceFormat", "uuuuuu", 10),
    FWD("CheckDeviceMultiSampleType", "uuuuup", 11), FWD("CheckDepthStencilMatch", "uuuuu", 12),
    FWD("CheckDeviceFormatConversion", "uuuu", 13), FWD("GetDeviceCaps", "uup", 14),
    SPC("GetAdapterMonitor", 2, m_GetAdapterMonitor), SPC("CreateDevice", 7, m_CreateDevice),
};
const ComMethod device_m[] = {
    UNK,
    FWD("TestCooperativeLevel", "", 3), SPC("GetAvailableTextureMem", 1, m_GetAvailableTextureMem), FWD("EvictManagedResources", "", 5),
    FWD("GetDirect3D", "O3", 6), FWD("GetDeviceCaps", "p", 7), FWD("GetDisplayMode", "up", 8),
    SPC("GetCreationParameters", 2, m_GetCreationParameters), FWD("SetCursorProperties", "uuI", 10),
    FWD("SetCursorPosition", "iiu", 11), FWD("ShowCursor", "u", 12), FWD("CreateAdditionalSwapChain", "POW", 13),
    FWD("GetSwapChain", "uOW", 14), FWD("GetNumberOfSwapChains", "", 15), FWD("Reset", "P", 16),
    SPC("Present", 5, m_Present), FWD("GetBackBuffer", "uuuOS", 18), FWD("GetRasterStatus", "up", 19),
    FWD("SetDialogBoxMode", "u", 20), FWD("SetGammaRamp", "uup", 21), FWD("GetGammaRamp", "up", 22),
    FWD("CreateTexture", "uuuuuuOTn", 23), FWD("CreateVolumeTexture", "uuuuuuuOVn", 24), FWD("CreateCubeTexture", "uuuuuOCn", 25),
    FWD("CreateVertexBuffer", "uuuuOBn", 26), FWD("CreateIndexBuffer", "uuuuOXn", 27), FWD("CreateRenderTarget", "uuuuuuOSn", 28),
    FWD("CreateDepthStencilSurface", "uuuuuuOSn", 29), FWD("UpdateSurface", "IpIp", 30), FWD("UpdateTexture", "II", 31),
    FWD("GetRenderTargetData", "II", 32), FWD("GetFrontBufferData", "uI", 33), FWD("StretchRect", "IpIpu", 34),
    FWD("ColorFill", "Ipu", 35), FWD("CreateOffscreenPlainSurface", "uuuuOSn", 36), SPC("SetRenderTarget", 3, m_SetRenderTarget),
    FWD("GetRenderTarget", "uOS", 38), SPC("SetDepthStencilSurface", 2, m_SetDepthStencilSurface), FWD("GetDepthStencilSurface", "OS", 40),
    SPC("BeginScene", 1, m_BeginScene), SPC("EndScene", 1, m_EndScene), SPC("Clear", 7, m_Clear), FWD("SetTransform", "up", 44),
    FWD("GetTransform", "up", 45), FWD("MultiplyTransform", "up", 46), SPC("SetViewport", 2, m_SetViewport), FWD("GetViewport", "p", 48),
    FWD("SetMaterial", "p", 49), FWD("GetMaterial", "p", 50), FWD("SetLight", "up", 51), FWD("GetLight", "up", 52),
    FWD("LightEnable", "uu", 53), FWD("GetLightEnable", "up", 54), FWD("SetClipPlane", "up", 55), FWD("GetClipPlane", "up", 56),
    SPC("SetRenderState", 3, m_SetRenderState), FWD("GetRenderState", "up", 58), FWD("CreateStateBlock", "uOL", 59),
    FWD("BeginStateBlock", "", 60), FWD("EndStateBlock", "OL", 61), FWD("SetClipStatus", "p", 62), FWD("GetClipStatus", "p", 63),
    FWD("GetTexture", "uOb", 64), SPC("SetTexture", 3, m_SetTexture), FWD("GetTextureStageState", "uup", 66),
    SPC("SetTextureStageState", 4, m_SetTextureStageState), FWD("GetSamplerState", "uup", 68), SPC("SetSamplerState", 4, m_SetSamplerState),
    FWD("ValidateDevice", "p", 70), FWD("SetPaletteEntries", "up", 71), FWD("GetPaletteEntries", "up", 72),
    FWD("SetCurrentTexturePalette", "u", 73), FWD("GetCurrentTexturePalette", "p", 74), SPC("SetScissorRect", 2, m_SetScissorRect),
    FWD("GetScissorRect", "p", 76), FWD("SetSoftwareVertexProcessing", "u", 77), FWD("GetSoftwareVertexProcessing", "", 78),
    SPC("SetNPatchMode", 2, m_SetNPatchMode), SPC("GetNPatchMode", 1, m_GetNPatchMode),
    SPC("DrawPrimitive", 4, m_DrawPrimitive), SPC("DrawIndexedPrimitive", 7, m_DrawIndexedPrimitive), FWD("DrawPrimitiveUP", "uupu", 83),
    FWD("DrawIndexedPrimitiveUP", "uuuupupu", 84), FWD("ProcessVertices", "uuuIIu", 85), SPC("CreateVertexDeclaration", 3, m_CreateVertexDeclaration),
    SPC("SetVertexDeclaration", 2, m_SetVertexDeclaration), FWD("GetVertexDeclaration", "OD", 88), SPC("SetFVF", 2, m_SetFVF), FWD("GetFVF", "p", 90),
    SPC("CreateVertexShader", 3, m_CreateVertexShader), SPC("SetVertexShader", 2, m_SetVertexShader), FWD("GetVertexShader", "OK", 93),
    SPC("SetVertexShaderConstantF", 4, m_SetVSConstF), FWD("GetVertexShaderConstantF", "upu", 95),
    SPC("SetVertexShaderConstantI", 4, m_SetVSConstI), FWD("GetVertexShaderConstantI", "upu", 97),
    SPC("SetVertexShaderConstantB", 4, m_SetVSConstB), FWD("GetVertexShaderConstantB", "upu", 99),
    SPC("SetStreamSource", 5, m_SetStreamSource), FWD("GetStreamSource", "uOBpp", 101), SPC("SetStreamSourceFreq", 3, m_SetStreamSourceFreq),
    FWD("GetStreamSourceFreq", "up", 103), SPC("SetIndices", 2, m_SetIndices), FWD("GetIndices", "OX", 105),
    SPC("CreatePixelShader", 3, m_CreatePixelShader), SPC("SetPixelShader", 2, m_SetPixelShader), FWD("GetPixelShader", "OP", 108),
    SPC("SetPixelShaderConstantF", 4, m_SetPSConstF), FWD("GetPixelShaderConstantF", "upu", 110),
    SPC("SetPixelShaderConstantI", 4, m_SetPSConstI), FWD("GetPixelShaderConstantI", "upu", 112),
    SPC("SetPixelShaderConstantB", 4, m_SetPSConstB), FWD("GetPixelShaderConstantB", "upu", 114),
    FWD("DrawRectPatch", "upp", 115), FWD("DrawTriPatch", "upp", 116), FWD("DeletePatch", "u", 117), FWD("CreateQuery", "uOQ", 118),
};
#define RESOURCE \
    FWD("GetDevice", "Od", 3), FWD("SetPrivateData", "ppuu", 4), FWD("GetPrivateData", "ppp", 5), FWD("FreePrivateData", "p", 6), \
    FWD("SetPriority", "u", 7), FWD("GetPriority", "", 8), FWD("PreLoad", "", 9), FWD("GetType", "", 10)
#define BASETEX \
    FWD("SetLOD", "u", 11), FWD("GetLOD", "", 12), FWD("GetLevelCount", "", 13), FWD("SetAutoGenFilterType", "u", 14), \
    FWD("GetAutoGenFilterType", "", 15), FWD("GenerateMipSubLevels", "", 16)
const ComMethod texture_m[] = { UNK, RESOURCE, BASETEX,
    FWD("GetLevelDesc", "up", 17), FWD("GetSurfaceLevel", "uOS", 18), SPC("LockRect", 5, m_TexLockRect),
    SPC("UnlockRect", 2, m_TexUnlockRect), FWD("AddDirtyRect", "p", 21) };
const ComMethod cube_m[] = { UNK, RESOURCE, BASETEX,
    FWD("GetLevelDesc", "up", 17), FWD("GetCubeMapSurface", "uuOS", 18), SPC("LockRect", 6, m_CubeLockRect),
    SPC("UnlockRect", 3, m_CubeUnlockRect), FWD("AddDirtyRect", "up", 21) };
const ComMethod volume_tex_m[] = { UNK, RESOURCE, BASETEX,
    FWD("GetLevelDesc", "up", 17), FWD("GetVolumeLevel", "uOv", 18), SPC("LockBox", 5, m_VolTexLockBox),
    SPC("UnlockBox", 2, m_VolTexUnlockBox), FWD("AddDirtyBox", "p", 21) };
const ComMethod volume_m[] = { UNK, FWD("GetDevice", "Od", 3), FWD("SetPrivateData", "ppuu", 4), FWD("GetPrivateData", "ppp", 5),
    FWD("FreePrivateData", "p", 6), FWD("GetContainer", "pOr", 7), FWD("GetDesc", "p", 8), SPC("LockBox", 4, m_VolLockBox),
    SPC("UnlockBox", 1, m_VolUnlockBox) };
const ComMethod surface_m[] = { UNK, RESOURCE,
    FWD("GetContainer", "pOr", 11), FWD("GetDesc", "p", 12), SPC("LockRect", 4, m_SurfLockRect), SPC("UnlockRect", 1, m_SurfUnlockRect),
    SPC("GetDC", 2, m_GetDC), FWD("ReleaseDC", "u", 16) };
const ComMethod vbuffer_m[] = { UNK, RESOURCE, SPC("Lock", 5, m_BufLock), SPC("Unlock", 1, m_BufUnlock), FWD("GetDesc", "p", 13) };
const ComMethod ibuffer_m[] = { UNK, RESOURCE, SPC("Lock", 5, m_BufLock), SPC("Unlock", 1, m_BufUnlock), FWD("GetDesc", "p", 13) };
const ComMethod decl_m[]    = { UNK, FWD("GetDevice", "Od", 3), FWD("GetDeclaration", "pp", 4) };
const ComMethod shader_m[]  = { UNK, FWD("GetDevice", "Od", 3), FWD("GetFunction", "pp", 4) };
const ComMethod query_m[]   = { UNK, FWD("GetDevice", "Od", 3), FWD("GetType", "", 4), FWD("GetDataSize", "", 5),
    FWD("Issue", "u", 6), FWD("GetData", "puu", 7) };
const ComMethod stateblock_m[] = { UNK, FWD("GetDevice", "Od", 3), FWD("Capture", "", 4), FWD("Apply", "", 5) };
const ComMethod swapchain_m[]  = { UNK, SPC("Present", 6, m_SwapPresent), FWD("GetFrontBufferData", "I", 4),
    FWD("GetBackBuffer", "uuOS", 5), FWD("GetRasterStatus", "p", 6), FWD("GetDisplayMode", "p", 7),
    FWD("GetDevice", "Od", 8), SPC("GetPresentParameters", 2, m_GetPresentParameters) };

#define CLS(var, name, tbl) ComClass var = {name, (int)(sizeof tbl / sizeof tbl[0]), tbl, 0, nullptr}
CLS(c_d3d9,    "IDirect3D9", d3d9_m);
CLS(c_device,  "IDirect3DDevice9", device_m);
CLS(c_texture, "IDirect3DTexture9", texture_m);
CLS(c_cube,    "IDirect3DCubeTexture9", cube_m);
CLS(c_voltex,  "IDirect3DVolumeTexture9", volume_tex_m);
CLS(c_volume,  "IDirect3DVolume9", volume_m);
CLS(c_surface, "IDirect3DSurface9", surface_m);
CLS(c_vb,      "IDirect3DVertexBuffer9", vbuffer_m);
CLS(c_ib,      "IDirect3DIndexBuffer9", ibuffer_m);
CLS(c_decl,    "IDirect3DVertexDeclaration9", decl_m);
CLS(c_vs,      "IDirect3DVertexShader9", shader_m);
CLS(c_ps,      "IDirect3DPixelShader9", shader_m);
CLS(c_query,   "IDirect3DQuery9", query_m);
CLS(c_sb,      "IDirect3DStateBlock9", stateblock_m);
CLS(c_swap,    "IDirect3DSwapChain9", swapchain_m);

const ComClass *class_for(char k) {
    switch (k) {
    case '3': return &c_d3d9;    case 'd': return &c_device;  case 'T': return &c_texture; case 'C': return &c_cube;
    case 'V': return &c_voltex;  case 'v': return &c_volume;  case 'S': return &c_surface; case 'B': return &c_vb;
    case 'X': return &c_ib;      case 'D': return &c_decl;    case 'K': return &c_vs;      case 'P': return &c_ps;
    case 'Q': return &c_query;   case 'L': return &c_sb;      case 'W': return &c_swap;
    default:  rt_fatal("d3d9 bridge: no class '%c'", k);
    }
}

} // namespace

extern "C" {

SHIM(d3d9_Direct3DCreate9, 1) {
    PFN_Create9 create = load_dxvk_d3d9();
    if (!create) return 0;
    IDirect3D9 *d = create(ARG(0));
    LOGI("Direct3DCreate9(%u) -> %p", ARG(0), (void *)d);
    return wrap(d, '3');
}
SHIM(d3d9_D3DPERF_GetStatus, 0) { return 0; }
SHIM(d3d9_D3DPERF_SetOptions, 1) { return 0; }

// ---- Live Shader Stats, Startup Pre-Warm Progress & Auto-Save bridge for Android UI ----
void dmc4_get_shader_progress(int *completed, int *total, int *compiled, int *is_startup) {
    if (g_prewarm_active.load(std::memory_order_acquire)) {
        if (completed)  *completed  = g_prewarm_done.load(std::memory_order_relaxed);
        if (total)      *total      = g_prewarm_total.load(std::memory_order_relaxed);
        if (compiled)   *compiled   = g_prewarm_compiled.load(std::memory_order_relaxed);
        if (is_startup) *is_startup = 1;
        return;
    }
    uint32_t d = 0, t = 0, c = 0;
    if (g_dxvk.get_shader_stats) g_dxvk.get_shader_stats(&d, &t, &c);
    if (completed)  *completed  = (int)d;
    if (total)      *total      = (int)t;
    if (compiled)   *compiled   = (int)c;
    if (is_startup) *is_startup = 0;
}
void dmc4_get_perf_snapshot(float out[12]) {
    if (!out) return;
    std::lock_guard<std::mutex> sl(g_snap_mu);
    memcpy(out, g_snap, sizeof g_snap);
}
void dmc4_set_display_options(int fpsCap, int maxAniso, int mipBiasTenths, int asyncShaders) {
    int prev_aniso = g_opt_aniso.exchange(maxAniso, std::memory_order_relaxed);
    int prev_bias  = g_opt_mip_bias_tenths.exchange(mipBiasTenths, std::memory_order_relaxed);
    if (prev_aniso != maxAniso || prev_bias != mipBiasTenths)
        g_scache_gen.fetch_add(1u, std::memory_order_release);
    g_opt_fps_cap.store(fpsCap, std::memory_order_relaxed);
    g_opt_async_shaders.store(asyncShaders ? 1 : 0, std::memory_order_relaxed);
    if (g_dxvk.set_async_enabled && !g_prewarm_active.load(std::memory_order_relaxed))
        g_dxvk.set_async_enabled(asyncShaders ? 1 : 0);
    {
        std::lock_guard<std::mutex> l(g_win_mu);
        if (g_android_window) apply_android_window_frame_rate(g_android_window, fpsCap);
    }
}
void dmc4_set_thermal_mode(int mode) {
    if (mode < 0) mode = 0;
    if (mode > 2) mode = 2;
    g_opt_thermal_mode.store(mode, std::memory_order_relaxed);
}

static bool write_dmc4_config_ini(const char *game_dir, int res_w, int res_h, bool apply_mali_low_gfx) {
    if (!game_dir || !game_dir[0]) return false;
    std::string cap = std::string(game_dir) + "/CAPCOM";
    std::string sub = cap + "/DEVILMAYCRY4";
    mkdir(cap.c_str(), 0755);
    mkdir(sub.c_str(), 0755);
    std::string path = sub + "/config.ini";

    // Read existing config.ini lines (if any) so we preserve all other user settings
    std::vector<std::string> lines;
    if (FILE *f = fopen(path.c_str(), "rb")) {
        char buf[512];
        while (fgets(buf, sizeof buf, f)) {
            std::string s(buf);
            while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
            lines.push_back(std::move(s));
        }
        fclose(f);
    }

    auto set_key = [&](const char *section, const char *key, const std::string &val) {
        std::string sec_hdr = std::string("[") + section + "]";
        std::string key_eq  = std::string(key) + "=";
        int sec_idx = -1, next_sec = (int)lines.size();
        for (int i = 0; i < (int)lines.size(); i++) {
            if (lines[i] == sec_hdr) { sec_idx = i; continue; }
            if (sec_idx >= 0 && !lines[i].empty() && lines[i][0] == '[') { next_sec = i; break; }
        }
        if (sec_idx < 0) {
            if (!lines.empty() && !lines.back().empty()) lines.push_back("");
            lines.push_back(sec_hdr);
            lines.push_back(key_eq + val);
            return;
        }
        for (int i = sec_idx + 1; i < next_sec; i++) {
            if (lines[i].rfind(key_eq, 0) == 0) {
                lines[i] = key_eq + val;
                return;
            }
        }
        lines.insert(lines.begin() + next_sec, key_eq + val);
    };

    if (res_w >= 320 && res_h >= 240) {
        char rbuf[32];
        snprintf(rbuf, sizeof rbuf, "%dx%d", res_w, res_h);
        set_key("DISPLAY", "Resolution", rbuf);
        set_key("DISPLAY", "VSYNC", "OFF");
        set_key("DISPLAY", "FullScreen", "ON");
    }
    if (apply_mali_low_gfx) {
        // Exact DMC4 Vanilla config.ini keys & enum strings verified from DevilMayCry4_DX9.exe
        set_key("GRAPHICS", "MSAA",              "NONE");
        set_key("GRAPHICS", "ShadowQuality",     "NONE");     // NONE | DEFAULT | HIGH
        set_key("GRAPHICS", "MotionBlurQuality", "NONE");     // NONE | LOW | MEDIUM | HIGH
        set_key("GRAPHICS", "TextureFilter",     "BILINEAR"); // BILINEAR | TRILINEAR | ANISOTROPIC4X..16X
        set_key("GRAPHICS", "TextureDetail",     "MEDIUM");   // LOW | MEDIUM | HIGH
        set_key("GRAPHICS", "HDR",               "LOW");      // LOW (8-bit ARGB8, half bandwidth) | MEDIUM | HIGH
        set_key("GRAPHICS", "Lighting",          "LOW");      // LOW | MEDIUM | HIGH
        set_key("GRAPHICS", "FilterQuality",     "LOW");      // LOW | HIGH
        set_key("GRAPHICS", "EffectDetail",      "LOW");      // LOW | HIGH
        set_key("GRAPHICS", "EffectQuality",     "LOW");      // LOW | HIGH
        set_key("GRAPHICS", "EffectVolume",      "LOW");      // LOW | HIGH
        set_key("GRAPHICS", "Quality",           "0");        // int 0..3 (0=Low)
        set_key("GRAPHICS", "FrameRate",         "2");        // int 0..2 (2=Variable)
        set_key("DISPLAY",  "VSYNC",             "OFF");
        set_key("DISPLAY",  "FullScreen",        "ON");
    }
    if (lines.empty()) return false;

    std::string tmp = path + ".tmp";
    FILE *wf = fopen(tmp.c_str(), "wb");
    if (!wf) return false;
    for (const auto &l : lines) {
        fwrite(l.data(), 1, l.size(), wf);
        fwrite("\r\n", 1, 2, wf);
    }
    bool ok = (ferror(wf) == 0);
    fclose(wf);
    if (ok) {
        rename(tmp.c_str(), path.c_str());
        LOGI("Updated %s (res=%dx%d maliBoost=%d)", path.c_str(), res_w, res_h, apply_mali_low_gfx ? 1 : 0);
        return true;
    }
    unlink(tmp.c_str());
    return false;
}

void dmc4_set_aspect_mode(int mode) {
    g_opt_aspect_mode.store((mode == 1) ? 1 : 0, std::memory_order_relaxed);
}
void dmc4_set_resolution_preset(int w, int h) {
    g_opt_res_w.store(w > 0 ? w : 0, std::memory_order_relaxed);
    g_opt_res_h.store(h > 0 ? h : 0, std::memory_order_relaxed);
}
void dmc4_apply_config_ini(const char *game_dir, int w, int h, int mali_boost) {
    if (w > 0 && h > 0) {
        g_opt_res_w.store(w, std::memory_order_relaxed);
        g_opt_res_h.store(h, std::memory_order_relaxed);
    }
    write_dmc4_config_ini(game_dir, w, h, mali_boost != 0);
}
void dmc4_apply_pending_config_ini(const char *game_dir) {
    int w = g_opt_res_w.load(std::memory_order_relaxed);
    int h = g_opt_res_h.load(std::memory_order_relaxed);
    if (w >= 320 && h >= 240)
        write_dmc4_config_ini(game_dir, w, h, false);
}
void dmc4_get_gpu_info(char *out, size_t cap) {
    if (!out || cap == 0) return;
    std::lock_guard<std::mutex> gl(g_gpu_info_mu);
    snprintf(out, cap, "%s", g_gpu_info_str);
}
void dmc4_save_shader_cache_now(void) {
    trigger_async_autosave();
}
void dmc4_save_shader_cache_sync(void) {
    if (g_dxvk.save_pipeline_cache) g_dxvk.save_pipeline_cache();
    save_shader_bank_sync();
}
void dmc4_clear_shader_cache(void) {
    {
        std::lock_guard<std::mutex> l(g_bank_mu);
        g_shader_bank.clear();
        g_decl_bank.clear();
        g_pso_bank.clear();
        g_bank_dirty.store(false, std::memory_order_relaxed);
    }
    std::string dir = std::string(rt_data_dir) + "/dxvk";
    DIR *dp = opendir(dir.c_str());
    if (!dp) return;
    struct dirent *de;
    while ((de = readdir(dp)) != nullptr) {
        if (de->d_name[0] == '.') continue;
        unlink((dir + "/" + de->d_name).c_str());
    }
    closedir(dp);
    LOGI("Cleared DXVK shader, PSO bank & pipeline cache at %s", dir.c_str());
}

} // extern "C"

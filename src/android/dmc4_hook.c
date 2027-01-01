// Native built-in DMC4Hook / Trainer for Devil May Cry 4 Vanilla (DX9, 2008) on Android.
// All memory addresses and struct offsets are verified directly from DevilMayCry4_DX9.exe
// and its MT Framework reflection tables / lifted functions.
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <sys/stat.h>
#include <android/log.h>
#include "rt32.h"

extern int (*rt_mod_resolve_hook)(const char *host_path, char *out, size_t n);

#define HLOGI(...) __android_log_print(ANDROID_LOG_INFO, "DMC4Hook", __VA_ARGS__)

// Verified static singleton globals in DevilMayCry4_DX9.exe
#define ADDR_SMEDIATOR  0x00e558b8u
#define ADDR_SWORKRATE  0x00e558d0u

// Verified uPlayer subclass vtables
#define VT_NERO          0x00be4fa0u
#define VT_NERO_BENCH    0x00be52d8u
#define VT_NERO_TUTORIAL 0x00be6260u
#define VT_DANTE         0x00be3c50u
#define VT_DANTE_BENCH   0x00be3fe8u

// sMediator offsets
#define MED_MP_PLAYER       0x0024u  // uPlayer*
#define MED_MISSION_NO      0x00e0u  // int32
#define MED_ROOM_NO         0x00e4u  // int32
#define MED_ORB_COUNT       0x0114u  // int32 (Red Orbs)
#define MED_HAVE_DASH       0x036bu  // uint8 (sMediator+0x368 + 0x03: Speed skill unlocked)
#define MED_DANTE_PAND_LVL  0x03b4u  // uint32 (Pandora upgrade level 0..3)
#define MED_PROUD_SOULS     0x0474u  // uint32 (mDevilHunterPoint)
#define MED_TURBO_MODE      0x0494u  // uint8 (mTurboMode)
#define MED_ENEMY_NO_DEATH  0x04acu  // uint8 (mEnemyNoDeathMode: Training Dummy)

// sWorkRate offsets
#define WR_GLOBAL_SPEED     0x0028u  // float (default 1.0f)
#define WR_TURBO_MULT       0x0038u  // float (default 1.2f)

// uPlayer common offsets
#define PL_IS_INVINCIBLE    0x150bu  // uint8
#define PL_HP_NOW           0x15ccu  // float
#define PL_HP_MAX           0x15d0u  // float
#define PL_JUMP_ATK_CNT     0x1e7du  // uint8
#define PL_AIR_HIKE_USED    0x1e7eu  // uint8
#define PL_AIR_HIKE_REM     0x1e7fu  // uint8
#define PL_AIR_ACT_REM      0x1e80u  // uint8
#define PL_PARAM_TBL        0x1e9cu  // uPlayer::cParamTblCtrl*
#define PL_DANTE_PARAM_TBL  0x1ea8u  // uPlayerDante::cParamTblCtrl*
#define PL_DT_NOW           0x1f24u  // float
#define PL_DT_MAX           0x1f28u  // float
#define PL_IS_SUPER_CHAR    0x216cu  // uint8
#define PL_DASH_TIMER       0x2834u  // float
#define PL_DASH_ACTIVE      0x2838u  // uint8
#define PL_DASH_HIST_CNT    0x288cu  // uint32

// uPlayer::cParamTblCtrl offsets (verified from uPlayer::updateDash @ 0x804350)
#define PARAM_DASH_FIELD_DELAY   0x00c8u // float (out-of-combat sprint delay)
#define PARAM_DASH_HIST_FRAMES   0x00ccu // float (steering history window frames)
#define PARAM_DASH_BATTLE_DELAY  0x01b4u // float (in-combat sprint delay)

// uPlayerNero offsets
#define NERO_EXCEED_STOCK   0xcce8u  // int32 (0..3)
#define NERO_EXCEED_MAX     0xcd34u  // int32 (1..3)

// uPlayer movement / animation / Payline offsets (verified against gen/ & ReClass_Internal.hpp)
#define PL_ANIM_FRAME       0x0348u  // float (current motion frame)
#define PL_VEL_Y            0x0ec4u  // float (vertical velocity)
#define PL_CONTROLLER_ID    0x1494u  // uint32 (0=Dante, 1=Nero)
#define PL_MOVE_PART        0x1504u  // uint32 (move state machine phase)
#define PL_MOVE_FLAGS       0x1554u  // uint32 (bit 0=grounded, bit 1=airborne)
#define PL_MOVE_ID2         0x1564u  // uint32 (current active move ID; 28=0x1C=Streak 1 / Payline)
#define PL_LOCKON_ACTIVE    0x16d0u  // uint8  (1=locked on)
#define PL_CAN_EXCEED       0x1d7fu  // uint8  (1=EX/MAX-Act window, 2=post window)
#define PL_GROUNDED2        0x2008u  // uint8  (1=grounded)
#define PL_ANIM_ID_CUR      0x2998u  // uint32 (active animation ID)
#define PL_CANCEL_MELEE     0x30c4u  // uint8  (1=buffer, 2=cancel)
#define PL_CANCEL_MELEE2    0x30f0u  // uint8
#define PL_CANCEL_DIR_MELEE 0x3148u  // uint8
#define PL_CANCEL_MOVE      0x3174u  // uint8  (jump / roll / snatch)
#define PL_CANCEL_GUN       0x31ccu  // uint8
#define PL_CANCEL_WALK      0x31f8u  // uint8

// NativeNeroKADTbl (.data @ 0x00C3EE40, entry size = 56 bytes)
#define ADDR_NERO_STREAK1_ATCKAS   0x00c3efb0u // Entry 6  (moveId 0x1C): 1=ground, 2=air, 3=both
#define ADDR_NERO_DD_CMD           0x00c3f2e8u // Entry 21 (moveId 0x28 Double Down): 9=Fwd2, 4=Back
#define ADDR_NERO_HS_CMD           0x00c3f320u // Entry 22 (moveId 0x1B Helm Splitter): 9=Fwd2, 4=Back
#define CMD_LOCKON_BACK_MELEE      4u
#define CMD_LOCKON_FWD_MELEE2      9u

// uPlayerDante offsets
#define DANTE_RG_GAUGE      0x14dacu // float (max 30000.0f)
#define DANTE_PANDORA_GAUGE 0x151f4u // float (max from dparam + 0x340..0x34c)
#define DANTE_PARAM_PAND0   0x0340u  // float[4] for levels 0..3

// One-shot actions
#define HOOK_ACT_ADD_ORBS   1
#define HOOK_ACT_ADD_SOULS  2
#define HOOK_ACT_HEAL_DT    3

// ---- Atomic config state (written from UI/JNI thread, read on game thread) ----
static int g_hook_ready       = 0;
static int g_opt_sprint_mode  = 0;   // 0=Vanilla, 1=Fast (SE 25%), 2=Ultra Fast (10%), 3=Instant
static int g_opt_speed_pct    = 100; // 100=Default, 120=Turbo, 135, 150, 175, 200
static int g_opt_god_mode     = 0;
static int g_opt_inf_dt       = 0;
static int g_opt_super_char   = 0;
static int g_opt_max_exceed   = 0;
static int g_opt_max_rg_pand  = 0;
static int g_opt_inf_air_hike = 0;
static int g_opt_enemy_nodie  = 0;

// Nero Abilities (DMC4Hook Payline)
static int g_opt_payline       = 0;
static int g_opt_payline_track = 1;
static int g_opt_remap_hs      = 0;

// Payline runtime state (game thread)
static uint32_t g_payline_active_player = 0;
static int      g_payline_custom_lmt    = -1; // -1=unchecked, 0=built-in Vanilla (0x32C+0x351), 1=custom pl000_04.lmt (0x352+0x351)
static int      g_payline_tbl_applied   = 0;
static int      g_remap_hs_applied      = 0;

static int g_pend_add_orbs    = 0;
static int g_pend_add_souls   = 0;
static int g_pend_heal_dt     = 0;

// ---- Live status snapshot (written on game thread, read by UI) ----
static int g_live_char_type   = 0;   // 0=None/Menu, 1=Nero, 2=Dante, 3=Other
static int g_live_mission     = 0;
static int g_live_room        = 0;
static int g_live_orbs        = 0;
static int g_live_souls       = 0;
static int g_live_sprinting   = 0;

// ---- Restore state (game thread only) ----
static uint32_t g_last_param_ptr = 0;
static float    g_orig_field_delay = 0.0f;
static float    g_orig_battle_delay = 0.0f;
static float    g_orig_hist_frames = 0.0f;
static int      g_param_orig_valid = 0;
static int      g_sprint_applied = 0;

static uint32_t g_last_med_ptr = 0;
static int      g_have_dash_forced = 0;
static uint8_t  g_orig_have_dash = 0;

static int      g_turbo_forced = 0;
static uint8_t  g_orig_turbo_mode = 0;
static float    g_orig_turbo_mult = 1.2f;

static int      g_god_applied = 0;
static int      g_super_applied = 0;
static int      g_enemy_nodie_applied = 0;

static uint32_t g_last_nero_ptr = 0;
static int      g_exceed_max_forced = 0;
static int32_t  g_orig_exceed_max = 1;

static inline int is_valid_guest_ptr(uint32_t p, uint32_t size) {
    if (p < 0x00400000u || p >= 0x7fff0000u || (p & 3u) != 0) return 0;
    if ((uint64_t)p + size >= 0x7fff0000ull) return 0;
    // Static PE image data / bss
    if (p >= 0x00400000u && (uint64_t)p + size <= 0x01200000ull) return 1;
    uint32_t base = 0, sz = 0, state = 0, prot = 0;
    if (!gvm_query(p, &base, &sz, &state, &prot)) return 0;
    if (state != 0x1000u) return 0; // must be MEM_COMMIT
    return ((uint64_t)p + size <= (uint64_t)base + sz);
}

static inline int is_nero_vt(uint32_t vt) {
    return vt == VT_NERO || vt == VT_NERO_BENCH || vt == VT_NERO_TUTORIAL;
}

static inline int is_dante_vt(uint32_t vt) {
    return vt == VT_DANTE || vt == VT_DANTE_BENCH;
}

void dmc4_hook_set_ready(int ready) {
    __atomic_store_n(&g_hook_ready, ready ? 1 : 0, __ATOMIC_RELEASE);
}

void dmc4_hook_set_options(int sprint_mode, int speed_pct,
                           int god_mode, int inf_dt, int super_char,
                           int max_exceed, int max_rg_pandora,
                           int inf_air_hike, int enemy_no_death) {
    if (sprint_mode < 0) sprint_mode = 0;
    if (sprint_mode > 3) sprint_mode = 3;
    if (speed_pct < 100) speed_pct = 100;
    if (speed_pct > 250) speed_pct = 250;
    __atomic_store_n(&g_opt_sprint_mode,  sprint_mode,             __ATOMIC_RELAXED);
    __atomic_store_n(&g_opt_speed_pct,    speed_pct,               __ATOMIC_RELAXED);
    __atomic_store_n(&g_opt_god_mode,     god_mode ? 1 : 0,        __ATOMIC_RELAXED);
    __atomic_store_n(&g_opt_inf_dt,       inf_dt ? 1 : 0,          __ATOMIC_RELAXED);
    __atomic_store_n(&g_opt_super_char,   super_char ? 1 : 0,      __ATOMIC_RELAXED);
    __atomic_store_n(&g_opt_max_exceed,   max_exceed ? 1 : 0,      __ATOMIC_RELAXED);
    __atomic_store_n(&g_opt_max_rg_pand,  max_rg_pandora ? 1 : 0,  __ATOMIC_RELAXED);
    __atomic_store_n(&g_opt_inf_air_hike, inf_air_hike ? 1 : 0,    __ATOMIC_RELAXED);
    __atomic_store_n(&g_opt_enemy_nodie,  enemy_no_death ? 1 : 0,  __ATOMIC_RELAXED);
}

void dmc4_hook_set_nero_abilities(int payline, int tracking_payline, int remap_hs) {
    __atomic_store_n(&g_opt_payline,       payline ? 1 : 0,          __ATOMIC_RELAXED);
    __atomic_store_n(&g_opt_payline_track, tracking_payline ? 1 : 0, __ATOMIC_RELAXED);
    __atomic_store_n(&g_opt_remap_hs,      remap_hs ? 1 : 0,         __ATOMIC_RELAXED);
}

static void payline_detect_custom_lmt(void) {
    if (g_payline_custom_lmt >= 0) return;
    int found = 0;
    struct stat st;
    const char *rel = "nativePC/motion/pl000/pl000_04.lmt";
    if (stat(rel, &st) == 0 && S_ISREG(st.st_mode)) {
        found = 1;
    } else if (rt_mod_resolve_hook) {
        char resolved[1280];
        if (rt_mod_resolve_hook(rel, resolved, sizeof resolved) &&
            stat(resolved, &st) == 0 && S_ISREG(st.st_mode)) {
            found = 1;
        }
    }
    g_payline_custom_lmt = found;
    HLOGI("Payline animation mode: %s",
          found ? "Custom pl000_04.lmt (0x352/0x351)" : "Built-in Vanilla (0x32C/0x351, asset-free)");
    fprintf(stderr, "[hook] Payline mode: %s\n",
            found ? "custom pl000_04.lmt (0x352/0x351)" : "built-in Vanilla (0x32C/0x351)");
}

// ---- Payline lifted-code hook callbacks (called directly from patches.txt in gen/) ----

int dmc4_payline_is_nero(uint32_t player) {
    if (!__atomic_load_n(&g_opt_payline, __ATOMIC_RELAXED) || !player) return 0;
    return rd32(player + PL_CONTROLLER_ID) == 1u;
}

int dmc4_payline_should_run(uint32_t player) {
    if (!__atomic_load_n(&g_opt_payline, __ATOMIC_RELAXED) || !player) {
        g_payline_active_player = 0;
        return 0;
    }
    if (rd32(player + PL_CONTROLLER_ID) != 1u) return 0;
    uint32_t part = rd32(player + PL_MOVE_PART);
    if (part == 0u) {
        uint32_t flags = rd32(player + PL_MOVE_FLAGS);
        uint8_t  gnd   = rd8(player + PL_GROUNDED2);
        if ((flags & 2u) != 0u || gnd == 0u) {
            g_payline_active_player = player;
            return 1;
        }
        // Initiated on the ground -> keep normal Ground Streak 1!
        g_payline_active_player = 0;
        return 0;
    }
    return (g_payline_active_player == player) ? 1 : 0;
}

int dmc4_payline_allow_move(uint32_t player, uint32_t entry) {
    if (!__atomic_load_n(&g_opt_payline, __ATOMIC_RELAXED) || !player || !entry) return 0;
    if (rd32(player + PL_CONTROLLER_ID) != 1u) return 0;
    if (rd32(entry + 4u) != 0x1cu) return 0;
    return (rd32(player + PL_MOVE_FLAGS) & 2u) != 0u;
}

uint32_t dmc4_payline_start_anim(uint32_t player) {
    if (!dmc4_payline_is_nero(player)) return 0x30cu; // Dante Full House
    int custom = (g_payline_custom_lmt == 1);
    wrf(player + PL_VEL_Y, custom ? 12.0f : 10.0f);   // DMC5-style upward Payline hop before dive
    return custom ? 0x352u : 0x32cu;                  // Custom Payline dive or built-in Vanilla 0x32C
}

int dmc4_payline_dive_vfx(uint32_t player, uint32_t *out_fx) {
    if (!dmc4_payline_is_nero(player)) return 0;
    uint32_t exceed = rd32(player + NERO_EXCEED_STOCK);
    *out_fx = (exceed >= 1u) ? 0x4du : 0x12u; // Fiery EX trail vs normal blue streak trail
    return 1;
}

float dmc4_payline_launch_frame(uint32_t player) {
    if (!dmc4_payline_is_nero(player)) return 20.0f;  // Dante Full House stock wait
    return (g_payline_custom_lmt == 1) ? 12.0f : 20.0f;
}

int dmc4_payline_should_track(uint32_t player) {
    if (!dmc4_payline_is_nero(player)) return 0;
    if (!__atomic_load_n(&g_opt_payline_track, __ATOMIC_RELAXED)) return 0;
    return rd8(player + PL_LOCKON_ACTIVE) == 1u;
}

uint32_t dmc4_payline_land_anim(uint32_t player) {
    if (!dmc4_payline_is_nero(player)) return 0x30du; // Dante Full House landing
    wr8(player + PL_CAN_EXCEED, 1u);                  // Enable EX-Act / MAX-Act on landing
    return 0x351u;                                    // Built-in cut Payline landing animation
}

int dmc4_payline_land_vfx(uint32_t player, uint32_t *out_fx) {
    if (!dmc4_payline_is_nero(player)) return 0;
    uint32_t exceed = rd32(player + NERO_EXCEED_STOCK);
    *out_fx = (exceed >= 1u) ? 0x31u : 0x25u; // Fiery EX landing burst vs normal shockwave
    return 1;
}

void dmc4_payline_landing_tick(uint32_t player) {
    if (!dmc4_payline_is_nero(player)) return;
    float frame = rdf(player + PL_ANIM_FRAME);
    float loop_f = (g_payline_custom_lmt == 1) ? 12.0f : 10.0f;
    // EX-Act / MAX-Act window on landing slash (anim 0x351)
    if (rd32(player + PL_ANIM_ID_CUR) == 0x351u) {
        if (frame > loop_f + 1.0f && frame < loop_f + 4.0f) {
            wr8(player + PL_CAN_EXCEED, 1u);
        } else if (frame > 24.0f) {
            wr8(player + PL_CAN_EXCEED, 2u);
        }
    }
    // Input buffer window (frame >= 25), action cancel window (frame >= 35), walk cancel (frame >= 55)
    if (frame >= 25.0f) {
        uint8_t lvl = (frame >= 35.0f) ? 2u : 1u;
        wr8(player + PL_CANCEL_MOVE,      lvl);
        wr8(player + PL_CANCEL_MELEE,     lvl);
        wr8(player + PL_CANCEL_GUN,       lvl);
        wr8(player + PL_CANCEL_DIR_MELEE, lvl);
        wr8(player + PL_CANCEL_MELEE2,    lvl);
        if (frame >= 55.0f) {
            wr8(player + PL_CANCEL_WALK, 2u);
        }
    }
}

float dmc4_payline_anim_frame(uint32_t actor, float frame) {
    if (!__atomic_load_n(&g_opt_payline, __ATOMIC_RELAXED)) return frame;
    if (!actor || actor != g_payline_active_player) return frame;
    if (rd32(actor + PL_MOVE_ID2) != 28u) return frame;

    uint32_t anim = rd32(actor + PL_ANIM_ID_CUR);
    int custom = (g_payline_custom_lmt == 1);
    if (!custom) {
        // Built-in Vanilla mode: loop 0x32C frames 24..25 while airborne; start 0x351 landing at frame 10
        if (anim == 0x32cu && rd8(actor + PL_GROUNDED2) == 0u) {
            if (frame >= 25.0f) return 24.0f;
        } else if (anim == 0x351u) {
            if (frame < 10.0f) return 10.0f;
        }
    } else {
        // Custom pl000_04.lmt mode: hold 0x352 at frame 12 while airborne; start 0x351 landing at frame 12
        if (anim == 0x352u && rd8(actor + PL_GROUNDED2) == 0u) {
            if (frame >= 12.0f) return 12.0f;
        } else if (anim == 0x351u) {
            if (frame < 12.0f) return 12.0f;
        }
    }
    return frame;
}

int dmc4_payline_skip_cancel_tbl(uint32_t tbl_ptr, uint32_t anim_id) {
    if (anim_id != 0x351u || !__atomic_load_n(&g_opt_payline, __ATOMIC_RELAXED)) return 0;
    uint32_t pl = g_payline_active_player;
    if (!pl) return 0;
    return (tbl_ptr == pl + 0x1df8u || tbl_ptr == pl + 0x1dd4u);
}

int dmc4_payline_lmt_slot_fix(void) {
    return (__atomic_load_n(&g_opt_payline, __ATOMIC_RELAXED) != 0 && g_payline_custom_lmt == 1);
}

void dmc4_hook_trigger_action(int action) {
    if (action == HOOK_ACT_ADD_ORBS)  __atomic_store_n(&g_pend_add_orbs,  1, __ATOMIC_RELEASE);
    if (action == HOOK_ACT_ADD_SOULS) __atomic_store_n(&g_pend_add_souls, 1, __ATOMIC_RELEASE);
    if (action == HOOK_ACT_HEAL_DT)   __atomic_store_n(&g_pend_heal_dt,   1, __ATOMIC_RELEASE);
}

void dmc4_hook_get_status(char *out, size_t cap) {
    if (!out || cap == 0) return;
    int ct = __atomic_load_n(&g_live_char_type, __ATOMIC_RELAXED);
    int mi = __atomic_load_n(&g_live_mission,   __ATOMIC_RELAXED);
    int rm = __atomic_load_n(&g_live_room,      __ATOMIC_RELAXED);
    int ob = __atomic_load_n(&g_live_orbs,      __ATOMIC_RELAXED);
    int sp = __atomic_load_n(&g_live_sprinting, __ATOMIC_RELAXED);
    if (!__atomic_load_n(&g_hook_ready, __ATOMIC_ACQUIRE)) {
        snprintf(out, cap, "DMC4Hook: Waiting for game boot...");
        return;
    }
    if (ct == 0) {
        snprintf(out, cap, "DMC4Hook Live · Menu / Loading (Orbs: %d)", ob);
        return;
    }
    const char *who = (ct == 1) ? "Nero" : (ct == 2 ? "Dante" : "Player");
    int pl_on = __atomic_load_n(&g_opt_payline, __ATOMIC_RELAXED);
    const char *pl_tag = (ct == 1 && pl_on)
        ? (g_payline_custom_lmt == 1 ? " · PAYLINE(LMT)" : " · PAYLINE")
        : "";
    snprintf(out, cap, "DMC4Hook Live · %s · M%d R%d%s%s",
             who, mi, rm, pl_tag, sp ? " · SPRINTING" : "");
}

// Called once per frame on the game main thread inside on_frame_presented().
void dmc4_hook_tick(void) {
    if (!__atomic_load_n(&g_hook_ready, __ATOMIC_ACQUIRE)) return;

    // ---- Payline & Helm Splitter Remap (live NativeNeroKADTbl patches in .data) ----
    payline_detect_custom_lmt();
    int want_payline  = __atomic_load_n(&g_opt_payline,  __ATOMIC_RELAXED);
    int want_remap_hs = want_payline || __atomic_load_n(&g_opt_remap_hs, __ATOMIC_RELAXED);
    if (want_payline) {
        if (rd32(ADDR_NERO_STREAK1_ATCKAS) != 3u)
            wr32(ADDR_NERO_STREAK1_ATCKAS, 3u); // Ground + Air (preserves Ground Streak 1!)
        g_payline_tbl_applied = 1;
    } else if (g_payline_tbl_applied) {
        wr32(ADDR_NERO_STREAK1_ATCKAS, 1u);     // Restore stock Ground-only
        g_payline_active_player = 0;
        g_payline_tbl_applied = 0;
    }
    if (want_remap_hs) {
        if (rd32(ADDR_NERO_DD_CMD) != CMD_LOCKON_BACK_MELEE)
            wr32(ADDR_NERO_DD_CMD, CMD_LOCKON_BACK_MELEE);
        if (rd32(ADDR_NERO_HS_CMD) != CMD_LOCKON_BACK_MELEE)
            wr32(ADDR_NERO_HS_CMD, CMD_LOCKON_BACK_MELEE);
        g_remap_hs_applied = 1;
    } else if (g_remap_hs_applied) {
        wr32(ADDR_NERO_DD_CMD, CMD_LOCKON_FWD_MELEE2);
        wr32(ADDR_NERO_HS_CMD, CMD_LOCKON_FWD_MELEE2);
        g_remap_hs_applied = 0;
    }

    uint32_t med = rd32(ADDR_SMEDIATOR);
    if (!is_valid_guest_ptr(med, 0x500u)) {
        __atomic_store_n(&g_live_char_type, 0, __ATOMIC_RELAXED);
        return;
    }

    if (med != g_last_med_ptr) {
        g_last_med_ptr = med;
        g_have_dash_forced = 0;
        g_turbo_forced = 0;
        g_enemy_nodie_applied = 0;
    }

    // Snapshot mission/room/orbs/souls for status chip
    int32_t mission = (int32_t)rd32(med + MED_MISSION_NO);
    int32_t room    = (int32_t)rd32(med + MED_ROOM_NO);
    int32_t orbs    = (int32_t)rd32(med + MED_ORB_COUNT);
    uint32_t souls  = rd32(med + MED_PROUD_SOULS);
    __atomic_store_n(&g_live_mission, mission, __ATOMIC_RELAXED);
    __atomic_store_n(&g_live_room,    room,    __ATOMIC_RELAXED);
    __atomic_store_n(&g_live_orbs,    orbs,    __ATOMIC_RELAXED);
    __atomic_store_n(&g_live_souls,   (int)souls, __ATOMIC_RELAXED);

    // ---- One-shot currency actions (work in menus, Divinity Statue, and gameplay!) ----
    if (__atomic_exchange_n(&g_pend_add_orbs, 0, __ATOMIC_ACQ_REL)) {
        int32_t next_orbs = orbs + 100000;
        if (next_orbs > 9999999 || next_orbs < orbs) next_orbs = 9999999;
        wr32(med + MED_ORB_COUNT, (uint32_t)next_orbs);
        HLOGI("Added +100,000 Red Orbs -> %d", next_orbs);
    }
    if (__atomic_exchange_n(&g_pend_add_souls, 0, __ATOMIC_ACQ_REL)) {
        uint32_t next_souls = souls + 100000u;
        if (next_souls > 9999999u || next_souls < souls) next_souls = 9999999u;
        wr32(med + MED_PROUD_SOULS, next_souls);
        HLOGI("Added +100,000 Proud Souls -> %u", next_souls);
    }

    // ---- Custom Game Speed / Turbo (uses DMC4's native sWorkRate->turboMult so cutscenes stay normal!) ----
    int speed_pct = __atomic_load_n(&g_opt_speed_pct, __ATOMIC_RELAXED);
    uint32_t wr = rd32(ADDR_SWORKRATE);
    if (is_valid_guest_ptr(wr, 0x60u)) {
        if (speed_pct > 100) {
            if (!g_turbo_forced) {
                g_orig_turbo_mode = rd8(med + MED_TURBO_MODE);
                float cur_tm = rdf(wr + WR_TURBO_MULT);
                g_orig_turbo_mult = (cur_tm >= 0.5f && cur_tm <= 3.0f) ? cur_tm : 1.2f;
                g_turbo_forced = 1;
            }
            float want = (float)speed_pct / 100.0f;
            wr8(med + MED_TURBO_MODE, 1u);
            if (fabsf(rdf(wr + WR_TURBO_MULT) - want) > 0.001f) {
                wrf(wr + WR_TURBO_MULT, want);
            }
        } else if (g_turbo_forced) {
            wrf(wr + WR_TURBO_MULT, g_orig_turbo_mult);
            wr8(med + MED_TURBO_MODE, g_orig_turbo_mode);
            g_turbo_forced = 0;
        }
    }

    // ---- Training Dummy (Enemies Never Die) ----
    int enemy_nodie = __atomic_load_n(&g_opt_enemy_nodie, __ATOMIC_RELAXED);
    if (enemy_nodie) {
        wr8(med + MED_ENEMY_NO_DEATH, 1u);
        g_enemy_nodie_applied = 1;
    } else if (g_enemy_nodie_applied) {
        wr8(med + MED_ENEMY_NO_DEATH, 0u);
        g_enemy_nodie_applied = 0;
    }

    // ---- Active Player (uPlayer*) ----
    uint32_t pl = rd32(med + MED_MP_PLAYER);
    if (!is_valid_guest_ptr(pl, 0x2900u)) {
        __atomic_store_n(&g_live_char_type, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&g_live_sprinting, 0, __ATOMIC_RELAXED);
        return;
    }

    uint32_t vt = rd32(pl);
    int is_nero  = is_nero_vt(vt);
    int is_dante = is_dante_vt(vt);
    __atomic_store_n(&g_live_char_type, is_nero ? 1 : (is_dante ? 2 : 3), __ATOMIC_RELAXED);
    __atomic_store_n(&g_live_sprinting, rd8(pl + PL_DASH_ACTIVE) ? 1 : 0, __ATOMIC_RELAXED);

    // ---- Fast / Instant Sprint ("Speed" ability delay reduction for Nero & Dante) ----
    int sprint_mode = __atomic_load_n(&g_opt_sprint_mode, __ATOMIC_RELAXED);
    if (sprint_mode > 0) {
        // Ensure "Speed" skill is unlocked even on fresh saves / Mission 1
        if (!g_have_dash_forced) {
            g_orig_have_dash = rd8(med + MED_HAVE_DASH);
            g_have_dash_forced = 1;
        }
        if (rd8(med + MED_HAVE_DASH) == 0) {
            wr8(med + MED_HAVE_DASH, 1u);
        }
    } else if (g_have_dash_forced) {
        wr8(med + MED_HAVE_DASH, g_orig_have_dash);
        g_have_dash_forced = 0;
    }

    uint32_t param = rd32(pl + PL_PARAM_TBL);
    if (is_valid_guest_ptr(param, 0x200u)) {
        if (param != g_last_param_ptr) {
            g_last_param_ptr = param;
            float fd = rdf(param + PARAM_DASH_FIELD_DELAY);
            float bd = rdf(param + PARAM_DASH_BATTLE_DELAY);
            float hf = rdf(param + PARAM_DASH_HIST_FRAMES);
            if (fd > 0.05f && fd < 5000.0f && bd > 0.05f && bd < 5000.0f && hf >= 1.0f && hf <= 32.0f) {
                g_orig_field_delay  = fd;
                g_orig_battle_delay = bd;
                g_orig_hist_frames  = hf;
                g_param_orig_valid  = 1;
                g_sprint_applied    = 0;
                HLOGI("Captured sprint params @ 0x%08x: field=%.2f battle=%.2f hist=%.1f",
                      param, fd, bd, hf);
                fprintf(stderr, "[hook] Sprint params captured: field=%.2f battle=%.2f hist=%.1f\n",
                        fd, bd, hf);
            } else {
                g_param_orig_valid = 0;
            }
        }
        if (g_param_orig_valid) {
            if (sprint_mode > 0) {
                float want_field, want_battle, want_hist;
                if (sprint_mode == 1) {
                    // Fast (DMC4 SE feel — ~25% of vanilla delay)
                    want_field  = g_orig_field_delay * 0.25f;
                    want_battle = g_orig_battle_delay * 0.25f;
                    want_hist   = g_orig_hist_frames > 6.0f ? 6.0f : g_orig_hist_frames;
                } else if (sprint_mode == 2) {
                    // Ultra Fast (~10% of vanilla delay)
                    want_field  = g_orig_field_delay * 0.10f;
                    want_battle = g_orig_battle_delay * 0.10f;
                    want_hist   = g_orig_hist_frames > 3.0f ? 3.0f : g_orig_hist_frames;
                } else {
                    // Instant (~2 frames — immediate sprint)
                    want_field  = 0.01f;
                    want_battle = 0.01f;
                    want_hist   = 2.0f;
                }
                if (fabsf(rdf(param + PARAM_DASH_FIELD_DELAY) - want_field) > 0.005f)
                    wrf(param + PARAM_DASH_FIELD_DELAY, want_field);
                if (fabsf(rdf(param + PARAM_DASH_BATTLE_DELAY) - want_battle) > 0.005f)
                    wrf(param + PARAM_DASH_BATTLE_DELAY, want_battle);
                if (fabsf(rdf(param + PARAM_DASH_HIST_FRAMES) - want_hist) > 0.05f) {
                    wrf(param + PARAM_DASH_HIST_FRAMES, want_hist);
                    uint32_t max_h = (uint32_t)(int)want_hist;
                    if (rd32(pl + PL_DASH_HIST_CNT) > max_h)
                        wr32(pl + PL_DASH_HIST_CNT, max_h);
                }
                g_sprint_applied = 1;
            } else if (g_sprint_applied) {
                wrf(param + PARAM_DASH_FIELD_DELAY,  g_orig_field_delay);
                wrf(param + PARAM_DASH_BATTLE_DELAY, g_orig_battle_delay);
                wrf(param + PARAM_DASH_HIST_FRAMES,  g_orig_hist_frames);
                g_sprint_applied = 0;
            }
        }
    }

    // ---- One-shot Instant Full Heal + Full DT ----
    if (__atomic_exchange_n(&g_pend_heal_dt, 0, __ATOMIC_ACQ_REL)) {
        float hp_max = rdf(pl + PL_HP_MAX);
        float dt_max = rdf(pl + PL_DT_MAX);
        if (hp_max > 0.0f && hp_max < 1000000.0f) wrf(pl + PL_HP_NOW, hp_max);
        if (dt_max > 0.0f && dt_max < 1000000.0f) wrf(pl + PL_DT_NOW, dt_max);
        HLOGI("Refilled HP (%.0f) & DT (%.0f)", hp_max, dt_max);
    }

    // ---- God Mode (Invincible + Full HP) ----
    int god_mode = __atomic_load_n(&g_opt_god_mode, __ATOMIC_RELAXED);
    if (god_mode) {
        wr8(pl + PL_IS_INVINCIBLE, 1u);
        float hp_max = rdf(pl + PL_HP_MAX);
        if (hp_max > 0.0f && hp_max < 1000000.0f) {
            if (rdf(pl + PL_HP_NOW) < hp_max) wrf(pl + PL_HP_NOW, hp_max);
        }
        g_god_applied = 1;
    } else if (g_god_applied) {
        wr8(pl + PL_IS_INVINCIBLE, 0u);
        g_god_applied = 0;
    }

    // ---- Infinite Devil Trigger ----
    if (__atomic_load_n(&g_opt_inf_dt, __ATOMIC_RELAXED)) {
        float dt_max = rdf(pl + PL_DT_MAX);
        if (dt_max > 0.0f && dt_max < 1000000.0f) {
            if (rdf(pl + PL_DT_NOW) < dt_max) wrf(pl + PL_DT_NOW, dt_max);
        }
    }

    // ---- Super Character (Super Nero / Super Dante) ----
    int super_char = __atomic_load_n(&g_opt_super_char, __ATOMIC_RELAXED);
    if (super_char) {
        wr8(pl + PL_IS_SUPER_CHAR, 1u);
        g_super_applied = 1;
    } else if (g_super_applied) {
        wr8(pl + PL_IS_SUPER_CHAR, 0u);
        g_super_applied = 0;
    }

    // ---- Infinite Air Hike / Air Tricks ----
    if (__atomic_load_n(&g_opt_inf_air_hike, __ATOMIC_RELAXED)) {
        wr8(pl + PL_JUMP_ATK_CNT, 0u);
        wr8(pl + PL_AIR_HIKE_USED, 0u);
        if (rd8(pl + PL_AIR_HIKE_REM) == 0u) wr8(pl + PL_AIR_HIKE_REM, 1u);
        if (rd8(pl + PL_AIR_ACT_REM)  == 0u) wr8(pl + PL_AIR_ACT_REM,  1u);
    }

    // ---- Nero-specific: Max Exceed (Lv.3 MAX-Act) + Payline state cleanup ----
    if (is_nero && is_valid_guest_ptr(pl, 0xce00u)) {
        if (g_payline_active_player && (g_payline_active_player != pl || rd32(pl + PL_MOVE_ID2) != 28u)) {
            g_payline_active_player = 0;
        }
        if (pl != g_last_nero_ptr) {
            g_last_nero_ptr = pl;
            g_exceed_max_forced = 0;
        }
        int max_exceed = __atomic_load_n(&g_opt_max_exceed, __ATOMIC_RELAXED);
        if (max_exceed) {
            if (!g_exceed_max_forced) {
                int32_t cur_max = (int32_t)rd32(pl + NERO_EXCEED_MAX);
                g_orig_exceed_max = (cur_max >= 1 && cur_max <= 3) ? cur_max : 1;
                g_exceed_max_forced = 1;
            }
            if ((int32_t)rd32(pl + NERO_EXCEED_MAX) < 3) wr32(pl + NERO_EXCEED_MAX, 3u);
            if ((int32_t)rd32(pl + NERO_EXCEED_STOCK) < 3) wr32(pl + NERO_EXCEED_STOCK, 3u);
        } else if (g_exceed_max_forced) {
            wr32(pl + NERO_EXCEED_MAX, (uint32_t)g_orig_exceed_max);
            if ((int32_t)rd32(pl + NERO_EXCEED_STOCK) > g_orig_exceed_max)
                wr32(pl + NERO_EXCEED_STOCK, (uint32_t)g_orig_exceed_max);
            g_exceed_max_forced = 0;
        }
    }

    // ---- Dante-specific: Max Royal Guard & Max Pandora (Disaster) ----
    if (is_dante && is_valid_guest_ptr(pl, 0x15300u)) {
        if (__atomic_load_n(&g_opt_max_rg_pand, __ATOMIC_RELAXED)) {
            wrf(pl + DANTE_RG_GAUGE, 30000.0f);
            uint32_t dparam = rd32(pl + PL_DANTE_PARAM_TBL);
            float max_pand = 1000.0f;
            if (is_valid_guest_ptr(dparam, 0x360u)) {
                uint32_t lvl = rd32(med + MED_DANTE_PAND_LVL);
                if (lvl > 3u) lvl = 3u;
                float p = rdf(dparam + DANTE_PARAM_PAND0 + lvl * 4u);
                if (p > 10.0f && p < 1000000.0f) max_pand = p;
            }
            wrf(pl + DANTE_PANDORA_GAUGE, max_pand);
        }
    }
}

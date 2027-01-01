package com.dmc4vanilla.android;

import android.app.NativeActivity;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.BatteryManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.provider.DocumentsContract;
import android.provider.Settings;
import android.util.Log;
import android.util.TypedValue;
import android.view.Display;
import android.view.Gravity;
import android.view.HapticFeedbackConstants;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.PopupWindow;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.TextView;
import android.widget.Toast;
import java.io.File;
import java.util.Locale;

public class MainActivity extends NativeActivity {
    static {
        System.loadLibrary("dmc4vanilla");
    }

    public static native void nativeSetTouchState(int buttons, int lt, int rt, int lx, int ly, int rx, int ry);
    public static native void nativeSetGameDir(String path);
    public static native float nativeGetFps();
    public static native float[] nativeGetPerfSnapshot();
    public static native void nativeSetDisplayOptions(int fpsCap, int maxAniso, int mipBiasTenths, boolean asyncShaders);
    public static native void nativeSetAudioVolume(float gain);
    public static native void nativeSetThermalMode(int mode);
    public static native void nativeSetAspectMode(int mode);
    public static native void nativeSetResolutionPreset(int w, int h, boolean maliBoost);
    public static native String nativeGetGpuInfo();
    public static native void nativeSaveShaderCache();
    public static native void nativeClearShaderCache();
    public static native int[] nativeGetShaderProgress();
    public static native String nativeGetPrepError();
    public static native boolean nativePollPhysicalGamepad();
    public static native void nativeSetGamepadTuning(float camSens, boolean invertCamY, float deadzone);
    public static native void nativeSetHookOptions(int sprintMode, int gameSpeedPct,
        boolean godMode, boolean infDt, boolean superChar,
        boolean maxExceed, boolean maxRgPandora, boolean infAirHike, boolean enemyNoDeath);
    public static native void nativeSetNeroAbilities(boolean payline, boolean trackingPayline, boolean remapHelmSplitter);
    public static native void nativeHookAction(int action);
    public static native String nativeGetHookStatus();
    public static native String nativeGetModsList();
    public static native void nativeSetModEnabled(String name, boolean enabled);
    public static native void nativeRescanMods();

    private static final String TAG = "DMC4Recomp";
    private static final int REQ_TREE = 1001;
    private static final int REQ_STORAGE = 1002;
    private static final String PREFS = "dmc4_recomp_prefs";

    // Preferences keys (preserved existing keys for seamless upgrades!)
    private static final String KEY_DIR = "game_dir";
    private static final String KEY_HUD_MODE = "hud_mode";            // 0=Off, 1=FPS, 2=Compact, 3=Full
    private static final String KEY_HUD_POS = "hud_pos";              // 0=Top-Left, 1=Top-Center, 2=Top-Right
    private static final String KEY_SHOW_FPS_LEGACY = "show_fps";
    private static final String KEY_FPS_CAP = "fps_cap";              // 30, 40, 45, 50, 60, 120, 0(Max)
    private static final String KEY_THERMAL_MODE = "thermal_mode";    // 0=Cool, 1=Balanced, 2=Max Perf
    private static final String KEY_RES_PRESET = "gfx_res_preset";    // 0=Auto, 1=480p, 2=540p, 3=576p, 4=648p, 5=720p, 6=1080p
    private static final String KEY_ASPECT_MODE = "gfx_aspect_mode";  // 0=Fit (Original Aspect), 1=Stretch (Full Screen)
    private static final String KEY_ASYNC_SHADERS = "gfx_async_shaders";
    private static final String KEY_SHADER_HUD = "gfx_shader_hud";
    private static final String KEY_ANISO = "gfx_aniso";              // 0=Default, 1=Off, 4, 8, 16
    private static final String KEY_MIP_BIAS = "gfx_mip_bias";        // -5, 0, 5, 10 (tenths)
    private static final String KEY_AUDIO_VOL = "audio_vol_pct";      // 0..150
    private static final String KEY_BRIGHTNESS = "screen_bright_pct"; // -1=Auto, 15..100
    private static final String KEY_KEEP_AWAKE = "keep_awake";

    private static final String KEY_OPACITY = "ctrl_opacity";
    private static final String KEY_SCALE = "ctrl_scale";
    private static final String KEY_AUTO_HIDE_PAD = "ctrl_auto_hide_pad";
    private static final String KEY_HAPTICS = "ctrl_haptics";
    private static final String KEY_DYNAMIC_LS = "ctrl_dynamic_ls";
    private static final String KEY_CTRL_STYLE = "ctrl_style";        // 0=Classic, 1=Modern Action Icons
    private static final String KEY_AIM_MODE = "ctrl_aim_mode";       // 0=Hold, 1=Toggle, 2=Slide
    private static final String KEY_QUICK_FIRE = "ctrl_quick_fire";   // Show Quick-Combo button
    private static final String KEY_COMBO_ACTION = "ctrl_combo_act";  // 0=Lock+ATK(Y), 1=Lock+GUN(X), 2=Lock+STYLE(B)
    private static final String KEY_TOUCH_DRAG_CAM = "ctrl_drag_cam";
    private static final String KEY_CAM_MODE = "ctrl_cam_mode";       // 0=Right Stick, 1=Screen Drag (Hide RS), 2=Both
    private static final String KEY_CAM_SENS = "ctrl_cam_sens_pct";   // 50..400
    private static final String KEY_CAM_DRAG_SPEED = "ctrl_cam_drag_pct"; // 50..500 (Screen Drag speed)
    private static final String KEY_INVERT_CAM_Y = "ctrl_invert_y";
    private static final String KEY_DEADZONE = "ctrl_deadzone_pct";   // 0..25

    // DMC4Hook / Trainer prefs
    private static final String KEY_HOOK_SPRINT = "hook_sprint_mode";      // 0=Vanilla, 1=Fast(SE), 2=Ultra, 3=Instant
    private static final String KEY_HOOK_SPEED = "hook_speed_pct";         // 100, 120, 135, 150, 175, 200
    private static final String KEY_HOOK_GOD = "hook_god_mode";
    private static final String KEY_HOOK_INF_DT = "hook_inf_dt";
    private static final String KEY_HOOK_SUPER = "hook_super_char";
    private static final String KEY_HOOK_EXCEED = "hook_max_exceed";
    private static final String KEY_HOOK_RGPAND = "hook_max_rg_pandora";
    private static final String KEY_HOOK_AIRHIKE = "hook_inf_air_hike";
    private static final String KEY_HOOK_DUMMY = "hook_enemy_no_death";
    private static final String KEY_HOOK_PAYLINE = "hook_nero_payline";
    private static final String KEY_HOOK_PAYLINE_TRACK = "hook_nero_payline_track";
    private static final String KEY_HOOK_REMAP_HS = "hook_nero_remap_hs";

    private static final String[] SPRINT_LABELS = new String[] { "Vanilla", "Fast (SE)", "Ultra Fast", "Instant" };
    private static final int[] SPEED_VALUES = new int[] { 100, 120, 135, 150, 175, 200 };
    private static final String[] SPEED_LABELS = new String[] { "1.0x", "1.2x", "1.35x", "1.5x", "1.75x", "2.0x" };

    private static final int[] FPS_VALUES = new int[] { 30, 40, 45, 50, 60, 120, 0 };
    private static final String[] FPS_LABELS = new String[] { "30", "40", "45", "50", "60", "120", "Max" };
    private static final String[] RES_LABELS = new String[] { "Auto", "480p", "540p", "576p", "648p", "720p", "1080p" };
    private static final int[] RES_W = new int[] { 0, 856, 960, 1024, 1152, 1280, 1920 };
    private static final int[] RES_H = new int[] { 0, 480, 540,  576,  648,  720, 1080 };
    private static final String[] ASPECT_LABELS = new String[] { "Fit (Original 16:9)", "Stretch (Full Screen)" };
    private static final String[] THERMAL_LABELS = new String[] { "Cool (Low Heat)", "Balanced", "Max Perf" };
    private static final String[] CAM_MODE_LABELS = new String[] { "Right Stick", "Screen Drag (No RS)", "Stick + Drag" };
    private static final String[] HUD_LABELS = new String[] { "Off", "FPS", "Compact", "Full" };
    private static final String[] HUD_POS_LABELS = new String[] { "Top-Left", "Top-Center", "Top-Right" };
    private static final int[] ANISO_VALUES = new int[] { 0, 1, 4, 8, 16 };
    private static final String[] ANISO_LABELS = new String[] { "Default", "Off", "4x", "8x", "16x" };
    private static final int[] MIP_VALUES = new int[] { -5, 0, 5, 10 };
    private static final String[] MIP_LABELS = new String[] { "Sharp", "Default", "Smooth", "Fast" };
    private static final String[] COMBO_LABELS = new String[] { "Lock + ATK", "Lock + GUN", "Lock + STYLE" };

    // Colors (DMC4 obsidian + crimson/cobalt theme)
    private static final int COL_CARD_BG     = 0xF010141D;
    private static final int COL_PANEL_BG    = 0xFF171D2B;
    private static final int COL_BTN_OFF     = 0xFF232B3D;
    private static final int COL_BTN_ON      = 0xFF0277BD;
    private static final int COL_BTN_ON_STRK = 0xCC81D4FA;
    private static final int COL_CRIMSON     = 0xFFB71C1C;
    private static final int COL_TAB_ON      = 0xFF1565C0;
    private static final int COL_TAB_OFF     = 0xFF1A2030;

    private PopupWindow overlayPopup;
    private TouchOverlayView touchView;
    private LinearLayout setupPanel;
    private TextView statusText;
    private Button permBtn;

    // Live HUD & Shader Compiler Pill
    private TextView hudText;
    private FrameLayout shaderHudPanel;
    private TextView shaderHudTitle;
    private TextView shaderHudSub;
    private ProgressBar shaderHudBar;
    private long shaderHudHideAtMs = 0L;

    // Unified 5-Tab Menu
    private FrameLayout menuBackdrop;
    private TextView menuStatusChip;
    private Button[] tabBtns = new Button[5];
    private LinearLayout[] tabPages = new LinearLayout[5];
    private int activeTab = 0;
    private LinearLayout editBar;

    // Tab 0: Performance controls
    private Button[] resBtns = new Button[RES_LABELS.length];
    private TextView resNoteText;
    private Button[] aspectBtns = new Button[ASPECT_LABELS.length];
    private TextView aspectNoteText;
    private Button[] fpsBtns = new Button[FPS_VALUES.length];
    private TextView fpsNoteText;
    private Button[] thermalBtns = new Button[THERMAL_LABELS.length];
    private TextView thermalNoteText;
    private Button[] hudModeBtns = new Button[HUD_LABELS.length];
    private Button[] hudPosBtns = new Button[HUD_POS_LABELS.length];
    private CheckBox asyncShadersCheckBox;
    private CheckBox shaderHudCheckBox;
    private TextView shaderCacheInfoText;

    // Tab 1: Visuals & Audio controls
    private Button[] anisoBtns = new Button[ANISO_VALUES.length];
    private Button[] mipBtns = new Button[MIP_VALUES.length];
    private TextView audioVolLabel;
    private SeekBar audioVolSeek;
    private TextView brightLabel;
    private SeekBar brightSeek;
    private Button brightAutoBtn;
    private CheckBox keepAwakeCheckBox;

    // Tab 2: Controls UI
    private Button styleClassicBtn, styleModernBtn;
    private TextView styleModeNote;
    private Button aimTradBtn, aimToggleBtn, aimSlideBtn;
    private TextView aimModeNote;
    private CheckBox quickComboCheckBox;
    private LinearLayout comboRow;
    private Button[] comboBtns = new Button[COMBO_LABELS.length];
    private Button lsFixedBtn, lsDynamicBtn;
    private Button[] camModeBtns = new Button[CAM_MODE_LABELS.length];
    private TextView camModeNote;
    private CheckBox invertCamYCheckBox;
    private TextView camSensLabel;
    private SeekBar camSensSeek;
    private TextView camDragLabel;
    private SeekBar camDragSeek;
    private TextView deadzoneLabel;
    private SeekBar deadzoneSeek;
    private CheckBox autoHidePadCheckBox;
    private CheckBox hapticsCheckBox;
    private TextView opacityLabel;
    private SeekBar opacitySeek;
    private TextView scaleLabel;
    private SeekBar scaleSeek;

    // Tab 3: Hook & Mods UI
    private TextView hookStatusText;
    private Button[] hookSprintBtns = new Button[SPRINT_LABELS.length];
    private TextView hookSprintNoteText;
    private Button[] hookSpeedBtns = new Button[SPEED_VALUES.length];
    private TextView hookSpeedNoteText;
    private CheckBox hookGodCb, hookInfDtCb, hookSuperCb, hookExceedCb, hookRgPandCb, hookAirHikeCb, hookDummyCb;
    private CheckBox hookPaylineCb, hookPaylineTrackCb, hookRemapHsCb;
    private TextView hookPaylineNoteText;
    private TextView modsPathText;
    private LinearLayout modsListContainer;

    // Tab 4: System UI
    private TextView sysInfoText;

    // State
    private int hudMode = 1;           // 0=Off, 1=FPS, 2=Compact, 3=Full
    private int hudPos = 0;            // 0=Top-Left, 1=Top-Center, 2=Top-Right
    private int fpsCap = 0;
    private int thermalMode = 1;       // 0=Cool, 1=Balanced, 2=Max Perf
    private int resPreset = 0;         // 0=Auto, 1=480p, 2=540p, 3=576p, 4=648p, 5=720p, 6=1080p
    private int aspectMode = 0;        // 0=Fit (Original Aspect), 1=Stretch (Full Screen)
    private boolean asyncShaders = true;
    private boolean showShaderHud = true;
    private int gfxAniso = 0;
    private int gfxMipBias = 0;
    private int audioVolPct = 100;
    private int brightPct = -1;        // -1 = Auto
    private boolean keepAwake = true;

    private float ctrlOpacity = 1.0f;
    private float ctrlScale = 1.0f;
    private boolean autoHidePad = true;
    private boolean touchHaptics = false;
    private boolean dynamicLs = true;
    private int controlStyle = 0;      // 0=Classic (Xbox), 1=Modern (DMC4 Action Icons)
    private int aimMode = 0;           // 0=Hold, 1=Toggle, 2=Slide
    private boolean showQuickCombo = false;
    private int comboAction = 0;       // 0=Lock+ATK(Y), 1=Lock+GUN(X), 2=Lock+STYLE(B)
    private int camMode = 1;           // 0=Right Stick, 1=Screen Drag (Hide RS), 2=Stick+Drag
    private int camSensPct = 100;
    private int camDragSpeedPct = 150;
    private boolean invertCamY = false;
    private int deadzonePct = 8;

    // DMC4Hook state
    private int hookSprintMode = 0;
    private int hookSpeedPct = 100;
    private boolean hookGodMode = false;
    private boolean hookInfDt = false;
    private boolean hookSuperChar = false;
    private boolean hookMaxExceed = false;
    private boolean hookMaxRgPand = false;
    private boolean hookInfAirHike = false;
    private boolean hookEnemyNoDeath = false;
    private boolean hookNeroPayline = false;
    private boolean hookNeroPaylineTrack = true;
    private boolean hookNeroRemapHs = false;

    private float lastBattTempC = 0f;
    private long lastTempPollMs = 0L;
    private String cachedGpuInfo = "";

    private boolean launched = false;
    private boolean resumed = false;
    private boolean changingFolder = false;
    private String prepErrorMsg = "";

    private final Handler uiHandler = new Handler(Looper.getMainLooper());
    private final Runnable statusPoller = new Runnable() {
        @Override
        public void run() {
            if (!resumed) return;
            if (launched) {
                float[] snap = null;
                try { snap = nativeGetPerfSnapshot(); } catch (Throwable ignored) {}
                float fps = 0f;
                if (snap != null && snap.length >= 12 && snap[0] > 0f) {
                    fps = snap[0];
                } else {
                    try { fps = nativeGetFps(); } catch (Throwable ignored) {}
                }

                // Update On-Screen Performance HUD
                if (hudMode > 0 && hudText != null) {
                    if (hudMode == 1) {
                        hudText.setText(String.format(Locale.US, "%.1f FPS", fps));
                    } else if (hudMode == 2) {
                        float fms = (snap != null && snap.length >= 2 && snap[1] > 0f) ? snap[1] : (fps > 0f ? 1000f / fps : 0f);
                        hudText.setText(String.format(Locale.US, "%.1f FPS · %.1fms", fps, fms));
                    } else if (snap != null && snap.length >= 12) {
                        int bbw = Math.round(snap[5]), bbh = Math.round(snap[6]);
                        int draws = Math.round(snap[7]);
                        int shComp = Math.round(snap[10]);
                        String resStr = (bbw > 0 && bbh > 0) ? (bbw + "x" + bbh) : "init";
                        float tC = getBatteryTempC();
                        String tStr = tC > 0f ? String.format(Locale.US, " · %.1f°C", tC) : "";
                        hudText.setText(String.format(Locale.US,
                            "%.1f FPS (%.1fms) · %s%s\nCPU %.1fms · D3D %.1fms · %d drw · %d sh",
                            fps, snap[1], resStr, tStr, snap[2], snap[3], draws, shComp));
                    } else {
                        hudText.setText(String.format(Locale.US, "%.1f FPS", fps));
                    }
                    float target = fpsCap > 0 ? (fpsCap * 0.92f) : 55f;
                    float mid = fpsCap > 0 ? (fpsCap * 0.72f) : 38f;
                    if (fps >= target) hudText.setTextColor(0xFF66EE77);
                    else if (fps >= mid) hudText.setTextColor(0xFFFFD54F);
                    else hudText.setTextColor(0xFFFF6E6E);
                }

                // Update menu live chips & System tab if menu is currently open
                boolean menuOpen = (menuBackdrop != null && menuBackdrop.getVisibility() == View.VISIBLE);
                if (menuOpen) {
                    if (menuStatusChip != null) {
                        int bbw = (snap != null && snap.length >= 7) ? Math.round(snap[5]) : 0;
                        int bbh = (snap != null && snap.length >= 7) ? Math.round(snap[6]) : 0;
                        String res = (bbw > 0 && bbh > 0) ? (bbw + "x" + bbh + " · ") : "";
                        float tC = getBatteryTempC();
                        String tStr = tC > 0f ? String.format(Locale.US, " · %.1f°C", tC) : "";
                        menuStatusChip.setText(String.format(Locale.US, "%s%.1f FPS%s", res, fps, tStr));
                    }
                    updateSystemInfo(snap);
                    updateHookStatusUi();
                }

                // Auto-hide touch overlay if physical gamepad is used
                if (autoHidePad && touchView != null) {
                    try {
                        if (nativePollPhysicalGamepad()) touchView.setHidden(true);
                    } catch (Throwable ignored) {}
                }

                // Live Vulkan shader compilation progress pill & cache status
                try {
                    int[] pw = nativeGetShaderProgress();
                    if (pw != null && pw.length >= 3) {
                        int done = pw[0], tot = pw[1], cached = pw[2];
                        float kb = (snap != null && snap.length >= 12) ? snap[11] : 0f;
                        if (shaderCacheInfoText != null) {
                            if (kb >= 1024f) {
                                shaderCacheInfoText.setText(String.format(Locale.US,
                                    "Cache: %d pipelines (%.1f MB on disk)", cached, kb / 1024f));
                            } else if (kb > 0f) {
                                shaderCacheInfoText.setText(String.format(Locale.US,
                                    "Cache: %d pipelines (%.0f KB on disk)", cached, kb));
                            } else {
                                shaderCacheInfoText.setText("Cache: " + cached + " pipelines (auto-saved)");
                            }
                        }
                        if (shaderHudPanel != null) {
                            int startup = (pw.length >= 4) ? pw[3] : 0;
                            long nowMs = android.os.SystemClock.uptimeMillis();
                            if ((showShaderHud || startup != 0) && tot > 0 && done < tot) {
                                shaderHudHideAtMs = nowMs + (startup != 0 ? 1400L : 900L);
                                shaderHudPanel.setVisibility(View.VISIBLE);
                                shaderHudBar.setIndeterminate(false);
                                shaderHudBar.setMax(tot);
                                shaderHudBar.setProgress(Math.min(done, tot));
                                if (startup != 0) {
                                    int pct = (tot > 0) ? (done * 100 / tot) : 0;
                                    shaderHudTitle.setText("Pre-compiling Shaders... " + done + " / " + tot + " (" + pct + "%)");
                                    shaderHudSub.setText("Startup Cache Warmup · Auto-saves when done");
                                } else {
                                    shaderHudTitle.setText("Compiling Shaders... " + done + " / " + tot);
                                    shaderHudSub.setText("Async Vulkan Cache (" + cached + " cached) · Auto-saves");
                                }
                                uiHandler.postDelayed(this, 120);
                                return;
                            } else if (shaderHudPanel.getVisibility() == View.VISIBLE) {
                                if (showShaderHud && nowMs < shaderHudHideAtMs) {
                                    shaderHudBar.setMax(Math.max(1, tot));
                                    shaderHudBar.setProgress(Math.max(1, tot));
                                    shaderHudTitle.setText("Shaders Cached & Auto-Saved (" + cached + " pipelines)");
                                    uiHandler.postDelayed(this, 250);
                                    return;
                                }
                                shaderHudPanel.setVisibility(View.GONE);
                            }
                        }
                    }
                } catch (Throwable ignored) {}
            }
            boolean needFastPoll = (hudMode > 0) ||
                (menuBackdrop != null && menuBackdrop.getVisibility() == View.VISIBLE);
            uiHandler.postDelayed(this, needFastPoll ? 500 : 1000);
        }
    };

    private float getBatteryTempC() {
        long now = android.os.SystemClock.uptimeMillis();
        if (lastTempPollMs == 0L || (now - lastTempPollMs) >= 3000L) {
            lastTempPollMs = now;
            try {
                Intent bi = registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
                if (bi != null) {
                    int tenths = bi.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, 0);
                    if (tenths > 0) lastBattTempC = tenths / 10f;
                }
            } catch (Throwable ignored) {}
        }
        return lastBattTempC;
    }

    private int dp(int v) {
        return Math.round(TypedValue.applyDimension(
            TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics()));
    }

    private GradientDrawable roundBg(int color, int radiusDp, int strokeColor, int strokeDp) {
        GradientDrawable gd = new GradientDrawable();
        gd.setColor(color);
        gd.setCornerRadius(dp(radiusDp));
        if (strokeDp > 0) gd.setStroke(dp(strokeDp), strokeColor);
        return gd;
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        if (Build.VERSION.SDK_INT >= 28) {
            WindowManager.LayoutParams wlp = getWindow().getAttributes();
            wlp.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            getWindow().setAttributes(wlp);
        }

        SharedPreferences sp = getSharedPreferences(PREFS, MODE_PRIVATE);
        if (sp.contains(KEY_HUD_MODE)) {
            hudMode = sp.getInt(KEY_HUD_MODE, 1);
        } else {
            hudMode = sp.getBoolean(KEY_SHOW_FPS_LEGACY, true) ? 1 : 0;
        }
        if (hudMode < 0 || hudMode >= HUD_LABELS.length) hudMode = 1;
        hudPos = sp.getInt(KEY_HUD_POS, 0);
        if (hudPos < 0 || hudPos >= HUD_POS_LABELS.length) hudPos = 0;

        fpsCap = sp.getInt(KEY_FPS_CAP, 0);
        if (!inArray(fpsCap, FPS_VALUES)) fpsCap = 0;
        thermalMode = sp.getInt(KEY_THERMAL_MODE, 1);
        if (thermalMode < 0 || thermalMode > 2) thermalMode = 1;
        resPreset = sp.getInt(KEY_RES_PRESET, 0);
        if (resPreset < 0 || resPreset >= RES_LABELS.length) resPreset = 0;
        aspectMode = sp.getInt(KEY_ASPECT_MODE, 0);
        if (aspectMode < 0 || aspectMode > 1) aspectMode = 0;
        asyncShaders = sp.getBoolean(KEY_ASYNC_SHADERS, true);
        showShaderHud = sp.getBoolean(KEY_SHADER_HUD, true);
        gfxAniso = sp.getInt(KEY_ANISO, 0);
        if (!inArray(gfxAniso, ANISO_VALUES)) gfxAniso = 0;
        gfxMipBias = sp.getInt(KEY_MIP_BIAS, 0);
        if (!inArray(gfxMipBias, MIP_VALUES)) gfxMipBias = 0;
        audioVolPct = Math.max(0, Math.min(150, sp.getInt(KEY_AUDIO_VOL, 100)));
        brightPct = sp.getInt(KEY_BRIGHTNESS, -1);
        if (brightPct != -1) brightPct = Math.max(15, Math.min(100, brightPct));
        keepAwake = sp.getBoolean(KEY_KEEP_AWAKE, true);

        ctrlOpacity = clamp(sp.getFloat(KEY_OPACITY, 1.0f), 0.15f, 1.0f);
        ctrlScale = clamp(sp.getFloat(KEY_SCALE, 1.0f), 0.60f, 1.50f);
        autoHidePad = sp.getBoolean(KEY_AUTO_HIDE_PAD, true);
        touchHaptics = sp.getBoolean(KEY_HAPTICS, false);
        dynamicLs = sp.getBoolean(KEY_DYNAMIC_LS, true);
        controlStyle = sp.getInt(KEY_CTRL_STYLE, 0);
        if (controlStyle < 0 || controlStyle > 1) controlStyle = 0;
        aimMode = sp.getInt(KEY_AIM_MODE, 0);
        if (aimMode < 0 || aimMode > 2) aimMode = 0;
        showQuickCombo = sp.getBoolean(KEY_QUICK_FIRE, false);
        comboAction = sp.getInt(KEY_COMBO_ACTION, 0);
        if (comboAction < 0 || comboAction >= COMBO_LABELS.length) comboAction = 0;
        if (sp.contains(KEY_CAM_MODE)) {
            camMode = sp.getInt(KEY_CAM_MODE, 1);
        } else {
            camMode = sp.getBoolean(KEY_TOUCH_DRAG_CAM, true) ? 1 : 0;
        }
        if (camMode < 0 || camMode > 2) camMode = 1;
        camSensPct = Math.max(50, Math.min(400, sp.getInt(KEY_CAM_SENS, 100)));
        camDragSpeedPct = Math.max(50, Math.min(500, sp.getInt(KEY_CAM_DRAG_SPEED, 150)));
        invertCamY = sp.getBoolean(KEY_INVERT_CAM_Y, false);
        deadzonePct = Math.max(0, Math.min(25, sp.getInt(KEY_DEADZONE, 8)));

        hookSprintMode = Math.max(0, Math.min(SPRINT_LABELS.length - 1, sp.getInt(KEY_HOOK_SPRINT, 0)));
        hookSpeedPct = sp.getInt(KEY_HOOK_SPEED, 100);
        if (!inArray(hookSpeedPct, SPEED_VALUES)) hookSpeedPct = 100;
        hookGodMode = sp.getBoolean(KEY_HOOK_GOD, false);
        hookInfDt = sp.getBoolean(KEY_HOOK_INF_DT, false);
        hookSuperChar = sp.getBoolean(KEY_HOOK_SUPER, false);
        hookMaxExceed = sp.getBoolean(KEY_HOOK_EXCEED, false);
        hookMaxRgPand = sp.getBoolean(KEY_HOOK_RGPAND, false);
        hookInfAirHike = sp.getBoolean(KEY_HOOK_AIRHIKE, false);
        hookEnemyNoDeath = sp.getBoolean(KEY_HOOK_DUMMY, false);
        hookNeroPayline = sp.getBoolean(KEY_HOOK_PAYLINE, false);
        hookNeroPaylineTrack = sp.getBoolean(KEY_HOOK_PAYLINE_TRACK, true);
        hookNeroRemapHs = sp.getBoolean(KEY_HOOK_REMAP_HS, hookNeroPayline);

        applyWindowFlags();
        pushAllNativeOptions();

        FrameLayout root = new FrameLayout(this);

        touchView = new TouchOverlayView(this, sp, this::openMenu);
        touchView.setControlOpacity(ctrlOpacity);
        touchView.setControlScale(ctrlScale);
        touchView.setHapticsEnabled(touchHaptics);
        touchView.setDynamicLeftStick(dynamicLs);
        touchView.setControlStyle(controlStyle);
        touchView.setCombatOptions(aimMode, showQuickCombo, comboAction);
        touchView.setCameraTuning(camMode, camSensPct / 100f, camDragSpeedPct / 100f, invertCamY, deadzonePct / 100f);
        root.addView(touchView, new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        buildPerfHud(root);
        buildShaderHud(root);
        buildEditBar(root);
        buildUnifiedMenu(root);

        buildSetupUi();
        root.addView(setupPanel, new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        overlayPopup = new PopupWindow(root,
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT, false);
        overlayPopup.setBackgroundDrawable(new ColorDrawable(Color.TRANSPARENT));
        overlayPopup.setClippingEnabled(false);
        overlayPopup.setTouchable(true);

        refreshSetupState();
        updateHudLayoutAndVisibility();
        showOverlayWhenReady();
    }

    private void applyWindowFlags() {
        if (keepAwake) getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        else getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        WindowManager.LayoutParams lp = getWindow().getAttributes();
        lp.screenBrightness = (brightPct < 0)
            ? WindowManager.LayoutParams.BRIGHTNESS_OVERRIDE_NONE
            : (brightPct / 100f);
        // Request native 120Hz (or matching 60Hz when capped at 30/60) so LTPO/adaptive displays
        // don't drop from 120Hz down to 60Hz mid-gameplay when holding buttons or using a gamepad!
        if (Build.VERSION.SDK_INT >= 23) {
            try {
                Display disp = (Build.VERSION.SDK_INT >= 30) ? getDisplay() : getWindowManager().getDefaultDisplay();
                if (disp != null) {
                    Display.Mode cur = disp.getMode();
                    Display.Mode[] modes = disp.getSupportedModes();
                    if (cur != null && modes != null && modes.length > 0) {
                        float wantHz = (fpsCap == 30 || fpsCap == 60) ? 60f : 120f;
                        Display.Mode best = null;
                        float bestScore = Float.MAX_VALUE;
                        for (Display.Mode m : modes) {
                            if (m.getPhysicalWidth() != cur.getPhysicalWidth() ||
                                m.getPhysicalHeight() != cur.getPhysicalHeight()) continue;
                            float hz = m.getRefreshRate();
                            float score = (wantHz >= 120f)
                                ? -hz // pick highest supported refresh rate (120/144Hz)
                                : Math.abs(hz - wantHz);
                            if (best == null || score < bestScore) {
                                best = m;
                                bestScore = score;
                            }
                        }
                        if (best != null) {
                            lp.preferredDisplayModeId = best.getModeId();
                        }
                    }
                }
            } catch (Throwable ignored) {}
        }
        getWindow().setAttributes(lp);
    }

    private void pushAllNativeOptions() {
        try {
            nativeSetThermalMode(thermalMode);
            nativeSetAspectMode(aspectMode);
            nativeSetResolutionPreset(RES_W[resPreset], RES_H[resPreset], false);
            nativeSetDisplayOptions(fpsCap, gfxAniso, gfxMipBias, asyncShaders);
            nativeSetAudioVolume(audioVolPct / 100f);
            nativeSetGamepadTuning(camSensPct / 100f, invertCamY, deadzonePct / 100f);
            nativeSetHookOptions(hookSprintMode, hookSpeedPct,
                hookGodMode, hookInfDt, hookSuperChar,
                hookMaxExceed, hookMaxRgPand, hookInfAirHike, hookEnemyNoDeath);
            nativeSetNeroAbilities(hookNeroPayline, hookNeroPaylineTrack, hookNeroRemapHs);
        } catch (Throwable ignored) {}
    }

    private void buildPerfHud(FrameLayout root) {
        hudText = new TextView(this);
        hudText.setText("0.0 FPS");
        hudText.setTextColor(0xFF66EE77);
        hudText.setTextSize(12f);
        hudText.setTypeface(Typeface.MONOSPACE, Typeface.BOLD);
        hudText.setPadding(dp(8), dp(4), dp(8), dp(4));
        hudText.setBackground(roundBg(0xB80E121A, 7, 0x5581D4FA, 1));
        hudText.setClickable(false);
        hudText.setFocusable(false);
        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            Gravity.TOP | Gravity.START);
        lp.leftMargin = dp(10);
        lp.rightMargin = dp(10);
        lp.topMargin = dp(8);
        root.addView(hudText, lp);
    }

    private void updateHudLayoutAndVisibility() {
        if (hudText == null) return;
        FrameLayout.LayoutParams lp = (FrameLayout.LayoutParams) hudText.getLayoutParams();
        if (hudPos == 0) lp.gravity = Gravity.TOP | Gravity.START;
        else if (hudPos == 1) lp.gravity = Gravity.TOP | Gravity.CENTER_HORIZONTAL;
        else lp.gravity = Gravity.TOP | Gravity.END;
        hudText.setLayoutParams(lp);
        hudText.setVisibility((hudMode > 0 && launched) ? View.VISIBLE : View.GONE);
        uiHandler.removeCallbacks(statusPoller);
        if (launched && resumed) uiHandler.post(statusPoller);
    }

    private void buildShaderHud(FrameLayout root) {
        shaderHudPanel = new FrameLayout(this);
        shaderHudPanel.setBackgroundColor(0x00000000);
        shaderHudPanel.setVisibility(View.GONE);
        shaderHudPanel.setClickable(false);
        shaderHudPanel.setFocusable(false);

        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setGravity(Gravity.CENTER_HORIZONTAL);
        box.setPadding(dp(14), dp(7), dp(14), dp(7));
        box.setBackground(roundBg(0xCC111722, 12, 0x884FC3F7, 1));

        shaderHudTitle = new TextView(this);
        shaderHudTitle.setText("Compiling Shaders...");
        shaderHudTitle.setTextColor(0xFFE1F5FE);
        shaderHudTitle.setTextSize(12f);
        shaderHudTitle.setTypeface(Typeface.DEFAULT_BOLD);
        shaderHudTitle.setPadding(0, 0, 0, dp(3));
        box.addView(shaderHudTitle);

        shaderHudBar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        shaderHudBar.setIndeterminate(false);
        shaderHudBar.setMax(100);
        shaderHudBar.setProgress(0);
        box.addView(shaderHudBar, new LinearLayout.LayoutParams(dp(210), dp(7)));

        shaderHudSub = new TextView(this);
        shaderHudSub.setText("Async Vulkan Cache — zero stutter");
        shaderHudSub.setTextColor(0xFFB0BEC5);
        shaderHudSub.setTextSize(10f);
        shaderHudSub.setPadding(0, dp(3), 0, 0);
        box.addView(shaderHudSub);

        FrameLayout.LayoutParams blp = new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            Gravity.TOP | Gravity.CENTER_HORIZONTAL);
        blp.topMargin = dp(38);
        shaderHudPanel.addView(box, blp);
        root.addView(shaderHudPanel, new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP));
    }

    private void buildEditBar(FrameLayout root) {
        editBar = new LinearLayout(this);
        editBar.setOrientation(LinearLayout.HORIZONTAL);
        editBar.setGravity(Gravity.CENTER_VERTICAL);
        editBar.setPadding(dp(12), dp(6), dp(12), dp(6));
        editBar.setBackground(roundBg(0xE8121722, 10, 0xCC4FC3F7, 1));
        editBar.setVisibility(View.GONE);

        TextView hint = new TextView(this);
        hint.setText("Move Mode: Drag any button or stick");
        hint.setTextColor(Color.WHITE);
        hint.setTextSize(12.5f);
        hint.setTypeface(Typeface.DEFAULT_BOLD);
        hint.setPadding(0, 0, dp(10), 0);
        editBar.addView(hint);

        Button menuBtn = makeSmallBtn("Menu", COL_TAB_ON);
        menuBtn.setOnClickListener(v -> {
            setEditMode(false);
            openMenuTab(2);
        });
        editBar.addView(menuBtn);

        Button resetBtn = makeSmallBtn("Reset", 0xFF455A64);
        LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        rlp.leftMargin = dp(6);
        resetBtn.setOnClickListener(v -> resetCurrentControlLayout());
        editBar.addView(resetBtn, rlp);

        Button doneBtn = makeSmallBtn("Done", 0xFF2E7D32);
        LinearLayout.LayoutParams dlp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        dlp.leftMargin = dp(6);
        doneBtn.setOnClickListener(v -> setEditMode(false));
        editBar.addView(doneBtn, dlp);

        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT,
            Gravity.TOP | Gravity.CENTER_HORIZONTAL);
        lp.topMargin = dp(6);
        root.addView(editBar, lp);
    }

    private Button makeSmallBtn(String label, int bgColor) {
        Button b = new Button(this);
        b.setText(label);
        b.setAllCaps(false);
        b.setTextColor(Color.WHITE);
        b.setTextSize(12f);
        b.setMinHeight(0);
        b.setMinimumHeight(0);
        b.setMinWidth(0);
        b.setMinimumWidth(0);
        b.setPadding(dp(10), dp(6), dp(10), dp(6));
        b.setBackground(roundBg(bgColor, 7, 0x44FFFFFF, 1));
        return b;
    }

    private TextView makeSectionLabel(String text) {
        TextView tv = new TextView(this);
        tv.setText(text);
        tv.setTextColor(0xFF90CAF9);
        tv.setTextSize(12f);
        tv.setTypeface(Typeface.DEFAULT_BOLD);
        tv.setPadding(0, dp(10), 0, dp(5));
        return tv;
    }

    private TextView makeSubNote(String text) {
        TextView tv = new TextView(this);
        tv.setText(text);
        tv.setTextColor(0xFF9EAAB8);
        tv.setTextSize(11f);
        tv.setPadding(0, dp(3), 0, dp(2));
        return tv;
    }

    private CheckBox makeCheckBox(String label, boolean checked) {
        CheckBox cb = new CheckBox(this);
        cb.setText("  " + label);
        cb.setTextColor(0xFFF0F4F8);
        cb.setTextSize(13f);
        cb.setChecked(checked);
        return cb;
    }

    private void buildUnifiedMenu(FrameLayout root) {
        menuBackdrop = new FrameLayout(this);
        menuBackdrop.setBackgroundColor(0x77000000);
        menuBackdrop.setVisibility(View.GONE);
        menuBackdrop.setClickable(true);
        menuBackdrop.setOnClickListener(v -> closeMenu());

        LinearLayout outerCard = new LinearLayout(this);
        outerCard.setOrientation(LinearLayout.VERTICAL);
        outerCard.setPadding(dp(16), dp(12), dp(16), dp(12));
        outerCard.setBackground(roundBg(COL_CARD_BG, 14, 0x884FC3F7, 1));
        outerCard.setClickable(true);

        // ---- Header Row ----
        LinearLayout header = new LinearLayout(this);
        header.setOrientation(LinearLayout.HORIZONTAL);
        header.setGravity(Gravity.CENTER_VERTICAL);
        header.setPadding(0, 0, 0, dp(8));

        TextView brand = new TextView(this);
        brand.setText("DEVIL MAY CRY 4");
        brand.setTextColor(Color.WHITE);
        brand.setTextSize(15.5f);
        brand.setTypeface(Typeface.DEFAULT_BOLD);
        header.addView(brand, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        menuStatusChip = new TextView(this);
        menuStatusChip.setText("Vulkan · Ready");
        menuStatusChip.setTextColor(0xFF81D4FA);
        menuStatusChip.setTextSize(11.5f);
        menuStatusChip.setTypeface(Typeface.MONOSPACE, Typeface.BOLD);
        menuStatusChip.setPadding(dp(8), dp(4), dp(8), dp(4));
        menuStatusChip.setBackground(roundBg(COL_PANEL_BG, 6, 0x4481D4FA, 1));
        header.addView(menuStatusChip);

        Button closeX = makeSmallBtn("Close", 0xFF2E7D32);
        LinearLayout.LayoutParams xlp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        xlp.leftMargin = dp(8);
        closeX.setOnClickListener(v -> closeMenu());
        header.addView(closeX, xlp);
        outerCard.addView(header);

        // ---- 5-Tab Bar ----
        LinearLayout tabBar = new LinearLayout(this);
        tabBar.setOrientation(LinearLayout.HORIZONTAL);
        tabBar.setPadding(0, 0, 0, dp(8));
        String[] tabNames = new String[] { "Perf", "Visual", "Controls", "Hook/Mods", "System" };
        for (int i = 0; i < 5; i++) {
            final int idx = i;
            Button tb = makeSmallBtn(tabNames[i], COL_TAB_OFF);
            tb.setTextSize(11f);
            tb.setTypeface(Typeface.DEFAULT_BOLD);
            tb.setOnClickListener(v -> selectTab(idx));
            LinearLayout.LayoutParams tlp = new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, i == 3 ? 1.25f : 1f);
            if (i > 0) tlp.leftMargin = dp(4);
            tabBtns[i] = tb;
            tabBar.addView(tb, tlp);
        }
        outerCard.addView(tabBar);

        // Subtle divider
        View div = new View(this);
        div.setBackgroundColor(0x33FFFFFF);
        outerCard.addView(div, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(1)));

        // ---- Scrollable Tab Content Area ----
        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(false);
        FrameLayout tabContainer = new FrameLayout(this);

        tabPages[0] = buildPerformanceTab();
        tabPages[1] = buildVisualsAudioTab();
        tabPages[2] = buildControlsTab();
        tabPages[3] = buildHookModsTab();
        tabPages[4] = buildSystemTab();
        for (int i = 0; i < 5; i++) {
            tabContainer.addView(tabPages[i], new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        }
        scroll.addView(tabContainer);

        LinearLayout.LayoutParams scrollLp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f);
        scrollLp.topMargin = dp(4);
        outerCard.addView(scroll, scrollLp);

        FrameLayout.LayoutParams cardLp = new FrameLayout.LayoutParams(
            dp(492), ViewGroup.LayoutParams.MATCH_PARENT, Gravity.CENTER);
        cardLp.topMargin = dp(12);
        cardLp.bottomMargin = dp(12);
        menuBackdrop.addView(outerCard, cardLp);
        root.addView(menuBackdrop, new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        selectTab(0);
        refreshAllMenuUi();
    }

    private LinearLayout buildPerformanceTab() {
        LinearLayout page = new LinearLayout(this);
        page.setOrientation(LinearLayout.VERTICAL);
        page.setPadding(0, dp(2), 0, dp(8));

        // Render Resolution Preset (360p / 480p / 540p / 600p / 720p / 1080p)
        page.addView(makeSectionLabel("Render Resolution (Writes config.ini · Restart to Apply)"));
        LinearLayout resRow1 = new LinearLayout(this);
        resRow1.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout resRow2 = new LinearLayout(this);
        resRow2.setOrientation(LinearLayout.HORIZONTAL);
        for (int i = 0; i < RES_LABELS.length; i++) {
            final int idx = i;
            Button b = makeSmallBtn(RES_LABELS[i], COL_BTN_OFF);
            b.setTypeface(Typeface.DEFAULT_BOLD);
            b.setOnClickListener(v -> {
                resPreset = idx;
                getSharedPreferences(PREFS, MODE_PRIVATE).edit().putInt(KEY_RES_PRESET, resPreset).apply();
                try { nativeSetResolutionPreset(RES_W[resPreset], RES_H[resPreset], false); } catch (Throwable ignored) {}
                refreshAllMenuUi();
                String msg = (resPreset == 0)
                    ? "Resolution: Auto (uses in-game PC Settings)"
                    : ("Resolution set to " + RES_W[resPreset] + "x" + RES_H[resPreset] + " (" + RES_LABELS[resPreset] + ") — tap Restart to apply");
                Toast.makeText(this, msg, Toast.LENGTH_SHORT).show();
            });
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            if ((i < 4 && i > 0) || (i >= 4 && i > 4)) lp.leftMargin = dp(5);
            resBtns[i] = b;
            (i < 4 ? resRow1 : resRow2).addView(b, lp);
        }
        page.addView(resRow1);
        LinearLayout.LayoutParams rr2lp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        rr2lp.topMargin = dp(5);
        page.addView(resRow2, rr2lp);

        LinearLayout boostRow = new LinearLayout(this);
        boostRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams brlp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        brlp.topMargin = dp(6);
        Button maliBoostBtn = makeSmallBtn("540p + Mali Boost (Max FPS)", 0xFF00695C);
        maliBoostBtn.setTypeface(Typeface.DEFAULT_BOLD);
        maliBoostBtn.setOnClickListener(v -> {
            resPreset = 2; // 540p (960x540)
            getSharedPreferences(PREFS, MODE_PRIVATE).edit().putInt(KEY_RES_PRESET, resPreset).apply();
            try { nativeSetResolutionPreset(960, 540, true); } catch (Throwable ignored) {}
            try { nativeSaveShaderCache(); } catch (Throwable ignored) {}
            Toast.makeText(this, "Applied 540p + Mali Boost (HDR/Shadows/Blur/Effects)! Restarting...", Toast.LENGTH_SHORT).show();
            uiHandler.postDelayed(this::restartApp, 400);
        });
        boostRow.addView(maliBoostBtn, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.5f));
        Button applyRestartBtn = makeSmallBtn("Restart App", 0xFF455A64);
        LinearLayout.LayoutParams arlp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 0.8f);
        arlp.leftMargin = dp(6);
        applyRestartBtn.setOnClickListener(v -> {
            try { nativeSaveShaderCache(); } catch (Throwable ignored) {}
            uiHandler.postDelayed(this::restartApp, 250);
        });
        boostRow.addView(applyRestartBtn, arlp);
        page.addView(boostRow, brlp);

        resNoteText = makeSubNote("");
        page.addView(resNoteText);

        // Display Aspect Ratio (Live: Fit Original vs Stretch Full Screen)
        page.addView(makeSectionLabel("Display Aspect Ratio (Live)"));
        LinearLayout aspectRow = new LinearLayout(this);
        aspectRow.setOrientation(LinearLayout.HORIZONTAL);
        for (int i = 0; i < ASPECT_LABELS.length; i++) {
            final int am = i;
            Button b = makeSmallBtn(ASPECT_LABELS[i], COL_BTN_OFF);
            b.setTypeface(Typeface.DEFAULT_BOLD);
            b.setOnClickListener(v -> {
                aspectMode = am;
                getSharedPreferences(PREFS, MODE_PRIVATE).edit().putInt(KEY_ASPECT_MODE, aspectMode).apply();
                try { nativeSetAspectMode(aspectMode); } catch (Throwable ignored) {}
                refreshAllMenuUi();
            });
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) lp.leftMargin = dp(6);
            aspectBtns[i] = b;
            aspectRow.addView(b, lp);
        }
        page.addView(aspectRow);
        aspectNoteText = makeSubNote("");
        page.addView(aspectNoteText);

        // FPS Limiter (30 / 40 / 45 / 50 / 60 / 120 / Max)
        page.addView(makeSectionLabel("FPS Limiter (Live · Precision Pacing)"));
        LinearLayout fpsRow1 = new LinearLayout(this);
        fpsRow1.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout fpsRow2 = new LinearLayout(this);
        fpsRow2.setOrientation(LinearLayout.HORIZONTAL);
        for (int i = 0; i < FPS_VALUES.length; i++) {
            final int val = FPS_VALUES[i];
            Button b = makeSmallBtn(FPS_LABELS[i], COL_BTN_OFF);
            b.setTypeface(Typeface.DEFAULT_BOLD);
            b.setOnClickListener(v -> {
                fpsCap = val;
                getSharedPreferences(PREFS, MODE_PRIVATE).edit().putInt(KEY_FPS_CAP, fpsCap).apply();
                applyWindowFlags();
                pushAllNativeOptions();
                refreshAllMenuUi();
            });
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            if ((i < 4 && i > 0) || (i >= 4 && i > 4)) lp.leftMargin = dp(5);
            fpsBtns[i] = b;
            (i < 4 ? fpsRow1 : fpsRow2).addView(b, lp);
        }
        page.addView(fpsRow1);
        LinearLayout.LayoutParams r2lp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        r2lp.topMargin = dp(5);
        page.addView(fpsRow2, r2lp);

        fpsNoteText = makeSubNote("");
        page.addView(fpsNoteText);

        // Thermal & Battery Profile
        page.addView(makeSectionLabel("Thermal & Power Profile (Live + Worker Threads on Restart)"));
        LinearLayout thermRow = new LinearLayout(this);
        thermRow.setOrientation(LinearLayout.HORIZONTAL);
        for (int i = 0; i < THERMAL_LABELS.length; i++) {
            final int tm = i;
            Button b = makeSmallBtn(THERMAL_LABELS[i], COL_BTN_OFF);
            b.setOnClickListener(v -> {
                thermalMode = tm;
                getSharedPreferences(PREFS, MODE_PRIVATE).edit().putInt(KEY_THERMAL_MODE, thermalMode).apply();
                pushAllNativeOptions();
                refreshAllMenuUi();
            });
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) lp.leftMargin = dp(5);
            thermalBtns[i] = b;
            thermRow.addView(b, lp);
        }
        page.addView(thermRow);
        thermalNoteText = makeSubNote("");
        page.addView(thermalNoteText);

        // Performance HUD Overlay
        page.addView(makeSectionLabel("Performance Overlay HUD (Live)"));
        LinearLayout hudRow = new LinearLayout(this);
        hudRow.setOrientation(LinearLayout.HORIZONTAL);
        for (int i = 0; i < HUD_LABELS.length; i++) {
            final int m = i;
            Button b = makeSmallBtn(HUD_LABELS[i], COL_BTN_OFF);
            b.setOnClickListener(v -> {
                hudMode = m;
                getSharedPreferences(PREFS, MODE_PRIVATE).edit()
                    .putInt(KEY_HUD_MODE, hudMode)
                    .putBoolean(KEY_SHOW_FPS_LEGACY, hudMode > 0)
                    .apply();
                updateHudLayoutAndVisibility();
                refreshAllMenuUi();
            });
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) lp.leftMargin = dp(5);
            hudModeBtns[i] = b;
            hudRow.addView(b, lp);
        }
        page.addView(hudRow);

        LinearLayout posRow = new LinearLayout(this);
        posRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams prlp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        prlp.topMargin = dp(5);
        for (int i = 0; i < HUD_POS_LABELS.length; i++) {
            final int p = i;
            Button b = makeSmallBtn(HUD_POS_LABELS[i], COL_BTN_OFF);
            b.setOnClickListener(v -> {
                hudPos = p;
                getSharedPreferences(PREFS, MODE_PRIVATE).edit().putInt(KEY_HUD_POS, hudPos).apply();
                updateHudLayoutAndVisibility();
                refreshAllMenuUi();
            });
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) lp.leftMargin = dp(5);
            hudPosBtns[i] = b;
            posRow.addView(b, lp);
        }
        page.addView(posRow, prlp);

        // Vulkan Shader Cache & Async Compiler
        page.addView(makeSectionLabel("Vulkan Shader Pipeline Cache (Live)"));
        asyncShadersCheckBox = makeCheckBox("Async Shader Compilation (Zero combat stutters)", asyncShaders);
        asyncShadersCheckBox.setOnCheckedChangeListener((btn, checked) -> {
            asyncShaders = checked;
            getSharedPreferences(PREFS, MODE_PRIVATE).edit().putBoolean(KEY_ASYNC_SHADERS, asyncShaders).apply();
            pushAllNativeOptions();
        });
        page.addView(asyncShadersCheckBox);

        shaderHudCheckBox = makeCheckBox("Show Shader Compiler Progress Pill", showShaderHud);
        shaderHudCheckBox.setOnCheckedChangeListener((btn, checked) -> {
            showShaderHud = checked;
            getSharedPreferences(PREFS, MODE_PRIVATE).edit().putBoolean(KEY_SHADER_HUD, showShaderHud).apply();
            if (!showShaderHud && shaderHudPanel != null) shaderHudPanel.setVisibility(View.GONE);
        });
        page.addView(shaderHudCheckBox);

        LinearLayout shBox = new LinearLayout(this);
        shBox.setOrientation(LinearLayout.HORIZONTAL);
        shBox.setGravity(Gravity.CENTER_VERTICAL);
        shBox.setPadding(dp(10), dp(8), dp(10), dp(8));
        shBox.setBackground(roundBg(COL_PANEL_BG, 8, 0x33FFFFFF, 1));
        LinearLayout.LayoutParams sblp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        sblp.topMargin = dp(4);

        shaderCacheInfoText = new TextView(this);
        shaderCacheInfoText.setText("Cache: Ready (auto-saved)");
        shaderCacheInfoText.setTextColor(0xFF81D4FA);
        shaderCacheInfoText.setTextSize(11.5f);
        shBox.addView(shaderCacheInfoText, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        Button saveShBtn = makeSmallBtn("Save Now", 0xFF00695C);
        saveShBtn.setOnClickListener(v -> {
            try { nativeSaveShaderCache(); } catch (Throwable ignored) {}
            Toast.makeText(this, "Saving Vulkan pipeline cache...", Toast.LENGTH_SHORT).show();
        });
        shBox.addView(saveShBtn);

        Button clearShBtn = makeSmallBtn("Clear", 0xFF6D4C41);
        LinearLayout.LayoutParams clp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        clp.leftMargin = dp(6);
        clearShBtn.setOnClickListener(v -> {
            try { nativeClearShaderCache(); } catch (Throwable ignored) {}
            shaderCacheInfoText.setText("Cache: Cleared (rebuilds on next run)");
            Toast.makeText(this, "Vulkan shader cache cleared", Toast.LENGTH_SHORT).show();
        });
        shBox.addView(clearShBtn, clp);
        page.addView(shBox, sblp);

        return page;
    }

    private LinearLayout buildVisualsAudioTab() {
        LinearLayout page = new LinearLayout(this);
        page.setOrientation(LinearLayout.VERTICAL);
        page.setPadding(0, dp(2), 0, dp(8));

        // Anisotropic Filtering
        page.addView(makeSectionLabel("Anisotropic Texture Filtering (New Samplers / Restart)"));
        LinearLayout anisoRow = new LinearLayout(this);
        anisoRow.setOrientation(LinearLayout.HORIZONTAL);
        for (int i = 0; i < ANISO_VALUES.length; i++) {
            final int val = ANISO_VALUES[i];
            Button b = makeSmallBtn(ANISO_LABELS[i], COL_BTN_OFF);
            b.setOnClickListener(v -> {
                gfxAniso = val;
                getSharedPreferences(PREFS, MODE_PRIVATE).edit().putInt(KEY_ANISO, gfxAniso).apply();
                pushAllNativeOptions();
                refreshAllMenuUi();
            });
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) lp.leftMargin = dp(5);
            anisoBtns[i] = b;
            anisoRow.addView(b, lp);
        }
        page.addView(anisoRow);

        // Mipmap LOD Bias
        page.addView(makeSectionLabel("Texture Sharpness / Mip LOD Bias (New Samplers / Restart)"));
        LinearLayout mipRow = new LinearLayout(this);
        mipRow.setOrientation(LinearLayout.HORIZONTAL);
        for (int i = 0; i < MIP_VALUES.length; i++) {
            final int val = MIP_VALUES[i];
            Button b = makeSmallBtn(MIP_LABELS[i], COL_BTN_OFF);
            b.setOnClickListener(v -> {
                gfxMipBias = val;
                getSharedPreferences(PREFS, MODE_PRIVATE).edit().putInt(KEY_MIP_BIAS, gfxMipBias).apply();
                pushAllNativeOptions();
                refreshAllMenuUi();
            });
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) lp.leftMargin = dp(5);
            mipBtns[i] = b;
            mipRow.addView(b, lp);
        }
        page.addView(mipRow);
        page.addView(makeSubNote("Sharp (-0.5) adds crisp detail; Fast (+1.0) reduces texture bandwidth."));

        // Master Audio Volume (Live)
        page.addView(makeSectionLabel("Master Audio Volume (Live · DirectSound8)"));
        LinearLayout volHeader = new LinearLayout(this);
        volHeader.setOrientation(LinearLayout.HORIZONTAL);
        volHeader.setGravity(Gravity.CENTER_VERTICAL);
        audioVolLabel = new TextView(this);
        audioVolLabel.setTextColor(0xFFDDDDDD);
        audioVolLabel.setTextSize(12.5f);
        volHeader.addView(audioVolLabel, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        Button muteBtn = makeSmallBtn("Mute", COL_BTN_OFF);
        muteBtn.setOnClickListener(v -> setAudioVolumePct(0));
        volHeader.addView(muteBtn);

        Button normBtn = makeSmallBtn("100%", COL_BTN_OFF);
        LinearLayout.LayoutParams nlp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        nlp.leftMargin = dp(5);
        normBtn.setOnClickListener(v -> setAudioVolumePct(100));
        volHeader.addView(normBtn, nlp);
        page.addView(volHeader);

        audioVolSeek = new SeekBar(this);
        audioVolSeek.setMax(150);
        audioVolSeek.setProgress(audioVolPct);
        audioVolSeek.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar sb, int p, boolean fromUser) {
                if (fromUser) setAudioVolumePct(p);
            }
            @Override public void onStartTrackingTouch(SeekBar sb) {}
            @Override public void onStopTrackingTouch(SeekBar sb) {}
        });
        page.addView(audioVolSeek);

        // Screen Brightness Override (Live)
        page.addView(makeSectionLabel("Screen Brightness Override (Live)"));
        LinearLayout brHeader = new LinearLayout(this);
        brHeader.setOrientation(LinearLayout.HORIZONTAL);
        brHeader.setGravity(Gravity.CENTER_VERTICAL);
        brightLabel = new TextView(this);
        brightLabel.setTextColor(0xFFDDDDDD);
        brightLabel.setTextSize(12.5f);
        brHeader.addView(brightLabel, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        brightAutoBtn = makeSmallBtn("Auto (System)", COL_BTN_OFF);
        brightAutoBtn.setOnClickListener(v -> {
            brightPct = -1;
            getSharedPreferences(PREFS, MODE_PRIVATE).edit().putInt(KEY_BRIGHTNESS, -1).apply();
            applyWindowFlags();
            refreshAllMenuUi();
        });
        brHeader.addView(brightAutoBtn);
        page.addView(brHeader);

        brightSeek = new SeekBar(this);
        brightSeek.setMax(85); // 15% .. 100%
        brightSeek.setProgress(brightPct < 0 ? 55 : Math.max(0, brightPct - 15));
        brightSeek.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar sb, int p, boolean fromUser) {
                if (fromUser) {
                    brightPct = 15 + p;
                    getSharedPreferences(PREFS, MODE_PRIVATE).edit().putInt(KEY_BRIGHTNESS, brightPct).apply();
                    applyWindowFlags();
                    refreshAllMenuUi();
                }
            }
            @Override public void onStartTrackingTouch(SeekBar sb) {}
            @Override public void onStopTrackingTouch(SeekBar sb) {}
        });
        page.addView(brightSeek);

        keepAwakeCheckBox = makeCheckBox("Keep Screen Awake While Playing", keepAwake);
        keepAwakeCheckBox.setOnCheckedChangeListener((btn, checked) -> {
            keepAwake = checked;
            getSharedPreferences(PREFS, MODE_PRIVATE).edit().putBoolean(KEY_KEEP_AWAKE, keepAwake).apply();
            applyWindowFlags();
        });
        page.addView(keepAwakeCheckBox);

        TextView tip = new TextView(this);
        tip.setText("Tip: Resolution (up to 1080p), MSAA, Shadow Quality, Texture Quality & Turbo Mode are configured directly in DMC4 SE's in-game PC Settings.");
        tip.setTextColor(0xFF81D4FA);
        tip.setTextSize(11f);
        tip.setPadding(dp(10), dp(8), dp(10), dp(8));
        tip.setBackground(roundBg(COL_PANEL_BG, 8, 0x3381D4FA, 1));
        LinearLayout.LayoutParams tlp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        tlp.topMargin = dp(8);
        page.addView(tip, tlp);

        return page;
    }

    private void setAudioVolumePct(int pct) {
        audioVolPct = Math.max(0, Math.min(150, pct));
        getSharedPreferences(PREFS, MODE_PRIVATE).edit().putInt(KEY_AUDIO_VOL, audioVolPct).apply();
        if (audioVolSeek != null && audioVolSeek.getProgress() != audioVolPct) audioVolSeek.setProgress(audioVolPct);
        pushAllNativeOptions();
        refreshAllMenuUi();
    }

    private LinearLayout buildControlsTab() {
        LinearLayout page = new LinearLayout(this);
        page.setOrientation(LinearLayout.VERTICAL);
        page.setPadding(0, dp(2), 0, dp(8));

        // Control Style
        page.addView(makeSectionLabel("Control Style (Separate Saved Layouts)"));
        LinearLayout styleRow = new LinearLayout(this);
        styleRow.setOrientation(LinearLayout.HORIZONTAL);
        styleClassicBtn = makeSmallBtn("Classic (Xbox)", COL_BTN_OFF);
        styleModernBtn  = makeSmallBtn("Modern (Action Icons)", COL_BTN_OFF);
        styleClassicBtn.setOnClickListener(v -> {
            controlStyle = 0;
            getSharedPreferences(PREFS, MODE_PRIVATE).edit().putInt(KEY_CTRL_STYLE, 0).apply();
            touchView.setControlStyle(0);
            refreshAllMenuUi();
        });
        styleModernBtn.setOnClickListener(v -> {
            controlStyle = 1;
            getSharedPreferences(PREFS, MODE_PRIVATE).edit().putInt(KEY_CTRL_STYLE, 1).apply();
            touchView.setControlStyle(1);
            refreshAllMenuUi();
        });
        LinearLayout.LayoutParams s1 = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        LinearLayout.LayoutParams s2 = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.15f);
        s2.leftMargin = dp(6);
        styleRow.addView(styleClassicBtn, s1);
        styleRow.addView(styleModernBtn, s2);
        page.addView(styleRow);
        styleModeNote = makeSubNote("");
        page.addView(styleModeNote);

        // Lock-On Method
        page.addView(makeSectionLabel("Lock-On / Target Method (2-Thumb Combat)"));
        LinearLayout aimRow = new LinearLayout(this);
        aimRow.setOrientation(LinearLayout.HORIZONTAL);
        aimTradBtn   = makeSmallBtn("Hold Lock", COL_BTN_OFF);
        aimToggleBtn = makeSmallBtn("Toggle Lock", COL_BTN_OFF);
        aimSlideBtn  = makeSmallBtn("Slide Lock->Atk", COL_BTN_OFF);
        aimTradBtn.setOnClickListener(v -> setAimMode(0));
        aimToggleBtn.setOnClickListener(v -> setAimMode(1));
        aimSlideBtn.setOnClickListener(v -> setAimMode(2));
        LinearLayout.LayoutParams a1 = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        LinearLayout.LayoutParams a2 = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        LinearLayout.LayoutParams a3 = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.15f);
        a2.leftMargin = dp(5);
        a3.leftMargin = dp(5);
        aimRow.addView(aimTradBtn, a1);
        aimRow.addView(aimToggleBtn, a2);
        aimRow.addView(aimSlideBtn, a3);
        page.addView(aimRow);
        aimModeNote = makeSubNote("");
        page.addView(aimModeNote);

        // DMC4 Quick-Combo Button
        quickComboCheckBox = makeCheckBox("Show DMC4 Quick-Combo Button", showQuickCombo);
        quickComboCheckBox.setOnCheckedChangeListener((btn, checked) -> {
            showQuickCombo = checked;
            getSharedPreferences(PREFS, MODE_PRIVATE).edit().putBoolean(KEY_QUICK_FIRE, showQuickCombo).apply();
            touchView.setCombatOptions(aimMode, showQuickCombo, comboAction);
            refreshAllMenuUi();
        });
        page.addView(quickComboCheckBox);

        comboRow = new LinearLayout(this);
        comboRow.setOrientation(LinearLayout.HORIZONTAL);
        comboRow.setPadding(0, dp(2), 0, dp(4));
        for (int i = 0; i < COMBO_LABELS.length; i++) {
            final int act = i;
            Button b = makeSmallBtn(COMBO_LABELS[i], COL_BTN_OFF);
            b.setOnClickListener(v -> {
                comboAction = act;
                getSharedPreferences(PREFS, MODE_PRIVATE).edit().putInt(KEY_COMBO_ACTION, comboAction).apply();
                touchView.setCombatOptions(aimMode, showQuickCombo, comboAction);
                refreshAllMenuUi();
            });
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) lp.leftMargin = dp(5);
            comboBtns[i] = b;
            comboRow.addView(b, lp);
        }
        page.addView(comboRow);

        // Stick & Camera Tuning
        page.addView(makeSectionLabel("Sticks & Camera (Touch + Physical Gamepad)"));
        LinearLayout lsRow = new LinearLayout(this);
        lsRow.setOrientation(LinearLayout.HORIZONTAL);
        lsFixedBtn = makeSmallBtn("Fixed Left Stick", COL_BTN_OFF);
        lsDynamicBtn = makeSmallBtn("Dynamic Left Stick", COL_BTN_OFF);
        lsFixedBtn.setOnClickListener(v -> {
            dynamicLs = false;
            touchView.setDynamicLeftStick(false);
            getSharedPreferences(PREFS, MODE_PRIVATE).edit().putBoolean(KEY_DYNAMIC_LS, false).apply();
            refreshAllMenuUi();
        });
        lsDynamicBtn.setOnClickListener(v -> {
            dynamicLs = true;
            touchView.setDynamicLeftStick(true);
            getSharedPreferences(PREFS, MODE_PRIVATE).edit().putBoolean(KEY_DYNAMIC_LS, true).apply();
            refreshAllMenuUi();
        });
        LinearLayout.LayoutParams l1 = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        LinearLayout.LayoutParams l2 = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        l2.leftMargin = dp(6);
        lsRow.addView(lsFixedBtn, l1);
        lsRow.addView(lsDynamicBtn, l2);
        page.addView(lsRow);

        // Right Camera Control Mode (Right Stick vs Screen Drag replacing RS vs Both)
        page.addView(makeSectionLabel("Right Camera Control (Touch)"));
        LinearLayout camModeRow = new LinearLayout(this);
        camModeRow.setOrientation(LinearLayout.HORIZONTAL);
        for (int i = 0; i < CAM_MODE_LABELS.length; i++) {
            final int cm = i;
            Button b = makeSmallBtn(CAM_MODE_LABELS[i], COL_BTN_OFF);
            b.setOnClickListener(v -> {
                camMode = cm;
                getSharedPreferences(PREFS, MODE_PRIVATE).edit()
                    .putInt(KEY_CAM_MODE, camMode)
                    .putBoolean(KEY_TOUCH_DRAG_CAM, camMode > 0)
                    .apply();
                touchView.setCameraTuning(camMode, camSensPct / 100f, camDragSpeedPct / 100f, invertCamY, deadzonePct / 100f);
                refreshAllMenuUi();
            });
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, i == 1 ? 1.25f : 1f);
            if (i > 0) lp.leftMargin = dp(5);
            camModeBtns[i] = b;
            camModeRow.addView(b, lp);
        }
        page.addView(camModeRow);
        camModeNote = makeSubNote("");
        page.addView(camModeNote);

        invertCamYCheckBox = makeCheckBox("Invert Camera Y-Axis", invertCamY);
        invertCamYCheckBox.setOnCheckedChangeListener((btn, checked) -> {
            invertCamY = checked;
            getSharedPreferences(PREFS, MODE_PRIVATE).edit().putBoolean(KEY_INVERT_CAM_Y, invertCamY).apply();
            touchView.setCameraTuning(camMode, camSensPct / 100f, camDragSpeedPct / 100f, invertCamY, deadzonePct / 100f);
            pushAllNativeOptions();
        });
        page.addView(invertCamYCheckBox);

        camSensLabel = new TextView(this);
        camSensLabel.setTextColor(0xFFDDDDDD);
        camSensLabel.setTextSize(12.5f);
        camSensLabel.setPadding(0, dp(4), 0, dp(2));
        page.addView(camSensLabel);

        camSensSeek = new SeekBar(this);
        camSensSeek.setMax(350); // 50% .. 400%
        camSensSeek.setProgress(camSensPct - 50);
        camSensSeek.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar sb, int p, boolean fromUser) {
                camSensPct = 50 + p;
                camSensLabel.setText("Camera Sensitivity: " + camSensPct + "%");
                touchView.setCameraTuning(camMode, camSensPct / 100f, camDragSpeedPct / 100f, invertCamY, deadzonePct / 100f);
                if (fromUser) {
                    getSharedPreferences(PREFS, MODE_PRIVATE).edit().putInt(KEY_CAM_SENS, camSensPct).apply();
                    pushAllNativeOptions();
                }
            }
            @Override public void onStartTrackingTouch(SeekBar sb) {}
            @Override public void onStopTrackingTouch(SeekBar sb) {}
        });
        page.addView(camSensSeek);

        camDragLabel = new TextView(this);
        camDragLabel.setTextColor(0xFFDDDDDD);
        camDragLabel.setTextSize(12.5f);
        camDragLabel.setPadding(0, dp(4), 0, dp(2));
        page.addView(camDragLabel);

        camDragSeek = new SeekBar(this);
        camDragSeek.setMax(450); // 50% .. 500%
        camDragSeek.setProgress(camDragSpeedPct - 50);
        camDragSeek.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar sb, int p, boolean fromUser) {
                camDragSpeedPct = 50 + p;
                camDragLabel.setText("Right-Screen Drag Speed: " + camDragSpeedPct + "%");
                touchView.setCameraTuning(camMode, camSensPct / 100f, camDragSpeedPct / 100f, invertCamY, deadzonePct / 100f);
                if (fromUser) {
                    getSharedPreferences(PREFS, MODE_PRIVATE).edit().putInt(KEY_CAM_DRAG_SPEED, camDragSpeedPct).apply();
                }
            }
            @Override public void onStartTrackingTouch(SeekBar sb) {}
            @Override public void onStopTrackingTouch(SeekBar sb) {}
        });
        page.addView(camDragSeek);

        deadzoneLabel = new TextView(this);
        deadzoneLabel.setTextColor(0xFFDDDDDD);
        deadzoneLabel.setTextSize(12.5f);
        deadzoneLabel.setPadding(0, dp(4), 0, dp(2));
        page.addView(deadzoneLabel);

        deadzoneSeek = new SeekBar(this);
        deadzoneSeek.setMax(25); // 0% .. 25%
        deadzoneSeek.setProgress(deadzonePct);
        deadzoneSeek.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar sb, int p, boolean fromUser) {
                deadzonePct = p;
                deadzoneLabel.setText("Stick Deadzone: " + deadzonePct + "%");
                touchView.setCameraTuning(camMode, camSensPct / 100f, camDragSpeedPct / 100f, invertCamY, deadzonePct / 100f);
                if (fromUser) {
                    getSharedPreferences(PREFS, MODE_PRIVATE).edit().putInt(KEY_DEADZONE, deadzonePct).apply();
                    pushAllNativeOptions();
                }
            }
            @Override public void onStartTrackingTouch(SeekBar sb) {}
            @Override public void onStopTrackingTouch(SeekBar sb) {}
        });
        page.addView(deadzoneSeek);

        // Touch Overlay Appearance
        page.addView(makeSectionLabel("Touch Overlay Appearance"));
        autoHidePadCheckBox = makeCheckBox("Auto-Hide Touch Overlay on Physical Gamepad", autoHidePad);
        autoHidePadCheckBox.setOnCheckedChangeListener((btn, checked) -> {
            autoHidePad = checked;
            getSharedPreferences(PREFS, MODE_PRIVATE).edit().putBoolean(KEY_AUTO_HIDE_PAD, autoHidePad).apply();
        });
        page.addView(autoHidePadCheckBox);

        hapticsCheckBox = makeCheckBox("Touch Button Vibration (Haptics)", touchHaptics);
        hapticsCheckBox.setOnCheckedChangeListener((btn, checked) -> {
            touchHaptics = checked;
            touchView.setHapticsEnabled(touchHaptics);
            getSharedPreferences(PREFS, MODE_PRIVATE).edit().putBoolean(KEY_HAPTICS, touchHaptics).apply();
        });
        page.addView(hapticsCheckBox);

        opacityLabel = new TextView(this);
        opacityLabel.setTextColor(0xFFDDDDDD);
        opacityLabel.setTextSize(12.5f);
        opacityLabel.setPadding(0, dp(4), 0, dp(2));
        page.addView(opacityLabel);

        opacitySeek = new SeekBar(this);
        opacitySeek.setMax(85); // 15% .. 100%
        opacitySeek.setProgress(Math.round((ctrlOpacity - 0.15f) * 100f));
        opacitySeek.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar sb, int p, boolean fromUser) {
                ctrlOpacity = (15 + p) / 100f;
                opacityLabel.setText("Touch Opacity: " + (15 + p) + "%");
                touchView.setControlOpacity(ctrlOpacity);
                if (fromUser) getSharedPreferences(PREFS, MODE_PRIVATE).edit().putFloat(KEY_OPACITY, ctrlOpacity).apply();
            }
            @Override public void onStartTrackingTouch(SeekBar sb) {}
            @Override public void onStopTrackingTouch(SeekBar sb) {}
        });
        page.addView(opacitySeek);

        scaleLabel = new TextView(this);
        scaleLabel.setTextColor(0xFFDDDDDD);
        scaleLabel.setTextSize(12.5f);
        scaleLabel.setPadding(0, dp(4), 0, dp(2));
        page.addView(scaleLabel);

        scaleSeek = new SeekBar(this);
        scaleSeek.setMax(90); // 60% .. 150%
        scaleSeek.setProgress(Math.round((ctrlScale - 0.60f) * 100f));
        scaleSeek.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar sb, int p, boolean fromUser) {
                ctrlScale = (60 + p) / 100f;
                scaleLabel.setText("Touch Button Size: " + (60 + p) + "%");
                touchView.setControlScale(ctrlScale);
                if (fromUser) getSharedPreferences(PREFS, MODE_PRIVATE).edit().putFloat(KEY_SCALE, ctrlScale).apply();
            }
            @Override public void onStartTrackingTouch(SeekBar sb) {}
            @Override public void onStopTrackingTouch(SeekBar sb) {}
        });
        page.addView(scaleSeek);

        // Move / Reset Row
        LinearLayout actRow = new LinearLayout(this);
        actRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams arlp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        arlp.topMargin = dp(10);

        Button moveBtn = makeSmallBtn("Move Controls (Drag)", COL_BTN_ON);
        moveBtn.setTypeface(Typeface.DEFAULT_BOLD);
        moveBtn.setOnClickListener(v -> {
            closeMenu();
            setEditMode(true);
        });
        actRow.addView(moveBtn, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.2f));

        Button resetBtn = makeSmallBtn("Reset Current Layout", 0xFF455A64);
        LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        rlp.leftMargin = dp(8);
        resetBtn.setOnClickListener(v -> resetCurrentControlLayout());
        actRow.addView(resetBtn, rlp);
        page.addView(actRow, arlp);

        return page;
    }

    private LinearLayout buildHookModsTab() {
        LinearLayout page = new LinearLayout(this);
        page.setOrientation(LinearLayout.VERTICAL);
        page.setPadding(0, dp(2), 0, dp(10));

        // Live DMC4Hook status banner
        hookStatusText = new TextView(this);
        hookStatusText.setText("DMC4Hook: Waiting for game boot...");
        hookStatusText.setTextColor(0xFF81D4FA);
        hookStatusText.setTextSize(11.5f);
        hookStatusText.setTypeface(Typeface.MONOSPACE, Typeface.BOLD);
        hookStatusText.setPadding(dp(10), dp(7), dp(10), dp(7));
        hookStatusText.setBackground(roundBg(COL_PANEL_BG, 8, 0x4481D4FA, 1));
        LinearLayout.LayoutParams stLp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        stLp.topMargin = dp(4);
        page.addView(hookStatusText, stLp);

        // ---- Fast Sprint / Speed Delay (Nero & Dante) ----
        page.addView(makeSectionLabel("Nero / Dante Sprint (Speed) Delay — Live"));
        LinearLayout sprintRow = new LinearLayout(this);
        sprintRow.setOrientation(LinearLayout.HORIZONTAL);
        for (int i = 0; i < SPRINT_LABELS.length; i++) {
            final int mode = i;
            Button b = makeSmallBtn(SPRINT_LABELS[i], COL_BTN_OFF);
            b.setOnClickListener(v -> {
                hookSprintMode = mode;
                saveAndPushHookOptions();
                refreshAllMenuUi();
            });
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) lp.leftMargin = dp(4);
            hookSprintBtns[i] = b;
            sprintRow.addView(b, lp);
        }
        page.addView(sprintRow);
        hookSprintNoteText = makeSubNote("");
        page.addView(hookSprintNoteText);

        // ---- Custom Game Speed / Turbo ----
        page.addView(makeSectionLabel("Game Speed / Custom Turbo — Live"));
        LinearLayout speedRow = new LinearLayout(this);
        speedRow.setOrientation(LinearLayout.HORIZONTAL);
        for (int i = 0; i < SPEED_VALUES.length; i++) {
            final int spd = SPEED_VALUES[i];
            Button b = makeSmallBtn(SPEED_LABELS[i], COL_BTN_OFF);
            b.setTextSize(11f);
            b.setOnClickListener(v -> {
                hookSpeedPct = spd;
                saveAndPushHookOptions();
                refreshAllMenuUi();
            });
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) lp.leftMargin = dp(4);
            hookSpeedBtns[i] = b;
            speedRow.addView(b, lp);
        }
        page.addView(speedRow);
        hookSpeedNoteText = makeSubNote("");
        page.addView(hookSpeedNoteText);

        // ---- Nero Abilities (DMC4Hook) ----
        page.addView(makeSectionLabel("Nero Abilities (DMC4Hook) — Live"));

        hookPaylineCb = makeCheckBox("Payline (Air Lock-On + Forward + Melee)", hookNeroPayline);
        hookPaylineCb.setOnCheckedChangeListener((btn, checked) -> {
            hookNeroPayline = checked;
            hookNeroRemapHs = checked;
            if (hookRemapHsCb != null && hookRemapHsCb.isChecked() != checked) {
                hookRemapHsCb.setChecked(checked);
            }
            saveAndPushHookOptions();
            refreshAllMenuUi();
        });
        page.addView(hookPaylineCb);

        hookPaylineTrackCb = makeCheckBox("Tracking Payline (Steep Lock-On Dive >65°)", hookNeroPaylineTrack);
        hookPaylineTrackCb.setOnCheckedChangeListener((btn, checked) -> {
            hookNeroPaylineTrack = checked;
            saveAndPushHookOptions();
        });
        page.addView(hookPaylineTrackCb);

        hookRemapHsCb = makeCheckBox("Remap Split / Double Down (Lock-On + Back + Melee)", hookNeroRemapHs);
        hookRemapHsCb.setOnCheckedChangeListener((btn, checked) -> {
            hookNeroRemapHs = checked;
            saveAndPushHookOptions();
        });
        page.addView(hookRemapHsCb);

        hookPaylineNoteText = makeSubNote("");
        page.addView(hookPaylineNoteText);

        // ---- DMC4Hook Combat / Trainer Toggles ----
        page.addView(makeSectionLabel("DMC4Hook Trainer Toggles — Live"));

        hookGodCb = makeCheckBox("God Mode (Invincible + Full HP)", hookGodMode);
        hookGodCb.setOnCheckedChangeListener((btn, checked) -> { hookGodMode = checked; saveAndPushHookOptions(); });
        page.addView(hookGodCb);

        hookInfDtCb = makeCheckBox("Infinite Devil Trigger", hookInfDt);
        hookInfDtCb.setOnCheckedChangeListener((btn, checked) -> { hookInfDt = checked; saveAndPushHookOptions(); });
        page.addView(hookInfDtCb);

        hookSuperCb = makeCheckBox("Super Character (Super Nero / Super Dante)", hookSuperChar);
        hookSuperCb.setOnCheckedChangeListener((btn, checked) -> { hookSuperChar = checked; saveAndPushHookOptions(); });
        page.addView(hookSuperCb);

        hookExceedCb = makeCheckBox("Nero: Max Exceed Lv.3 (Always MAX-Act)", hookMaxExceed);
        hookExceedCb.setOnCheckedChangeListener((btn, checked) -> { hookMaxExceed = checked; saveAndPushHookOptions(); });
        page.addView(hookExceedCb);

        hookRgPandCb = makeCheckBox("Dante: Max Royal Guard & Pandora Gauge", hookMaxRgPand);
        hookRgPandCb.setOnCheckedChangeListener((btn, checked) -> { hookMaxRgPand = checked; saveAndPushHookOptions(); });
        page.addView(hookRgPandCb);

        hookAirHikeCb = makeCheckBox("Infinite Air Hike / Air Tricks", hookInfAirHike);
        hookAirHikeCb.setOnCheckedChangeListener((btn, checked) -> { hookInfAirHike = checked; saveAndPushHookOptions(); });
        page.addView(hookAirHikeCb);

        hookDummyCb = makeCheckBox("Training Dummy (Enemies Never Die)", hookEnemyNoDeath);
        hookDummyCb.setOnCheckedChangeListener((btn, checked) -> { hookEnemyNoDeath = checked; saveAndPushHookOptions(); });
        page.addView(hookDummyCb);

        // ---- One-Shot Quick Actions ----
        page.addView(makeSectionLabel("Quick Actions"));
        LinearLayout actRow = new LinearLayout(this);
        actRow.setOrientation(LinearLayout.HORIZONTAL);

        Button orbsBtn = makeSmallBtn("+100K Orbs", 0xFF8E24AA);
        orbsBtn.setOnClickListener(v -> {
            try { nativeHookAction(1); } catch (Throwable ignored) {}
            Toast.makeText(this, "+100,000 Red Orbs added!", Toast.LENGTH_SHORT).show();
        });
        actRow.addView(orbsBtn, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        Button soulsBtn = makeSmallBtn("+100K Souls", 0xFF1565C0);
        LinearLayout.LayoutParams solp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        solp.leftMargin = dp(5);
        soulsBtn.setOnClickListener(v -> {
            try { nativeHookAction(2); } catch (Throwable ignored) {}
            Toast.makeText(this, "+100,000 Proud Souls added!", Toast.LENGTH_SHORT).show();
        });
        actRow.addView(soulsBtn, solp);

        Button healBtn = makeSmallBtn("Full HP + DT", 0xFF2E7D32);
        LinearLayout.LayoutParams hlp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        hlp.leftMargin = dp(5);
        healBtn.setOnClickListener(v -> {
            try { nativeHookAction(3); } catch (Throwable ignored) {}
            Toast.makeText(this, "HP & Devil Trigger refilled!", Toast.LENGTH_SHORT).show();
        });
        actRow.addView(healBtn, hlp);
        page.addView(actRow);

        Button resetHookBtn = makeSmallBtn("Disable All Cheats & Reset Speed", 0xFF455A64);
        LinearLayout.LayoutParams rhlp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        rhlp.topMargin = dp(6);
        resetHookBtn.setOnClickListener(v -> {
            hookSprintMode = 0;
            hookSpeedPct = 100;
            hookGodMode = false;
            hookInfDt = false;
            hookSuperChar = false;
            hookMaxExceed = false;
            hookMaxRgPand = false;
            hookInfAirHike = false;
            hookEnemyNoDeath = false;
            if (hookGodCb != null) hookGodCb.setChecked(false);
            if (hookInfDtCb != null) hookInfDtCb.setChecked(false);
            if (hookSuperCb != null) hookSuperCb.setChecked(false);
            if (hookExceedCb != null) hookExceedCb.setChecked(false);
            if (hookRgPandCb != null) hookRgPandCb.setChecked(false);
            if (hookAirHikeCb != null) hookAirHikeCb.setChecked(false);
            if (hookDummyCb != null) hookDummyCb.setChecked(false);
            saveAndPushHookOptions();
            refreshAllMenuUi();
            Toast.makeText(this, "All DMC4Hook tweaks reset to Vanilla", Toast.LENGTH_SHORT).show();
        });
        page.addView(resetHookBtn, rhlp);

        // ---- Non-Destructive PC Mod Manager ----
        View div = new View(this);
        div.setBackgroundColor(0x33FFFFFF);
        LinearLayout.LayoutParams dlp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(1));
        dlp.topMargin = dp(12);
        dlp.bottomMargin = dp(4);
        page.addView(div, dlp);

        page.addView(makeSectionLabel("PC Asset Mods (Non-Destructive Overlay)"));
        modsPathText = makeSubNote("Folder: <game_dir>/mods/<ModName>/nativePC/...");
        page.addView(modsPathText);

        LinearLayout modActRow = new LinearLayout(this);
        modActRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams malp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        malp.topMargin = dp(4);
        malp.bottomMargin = dp(6);

        Button rescanBtn = makeSmallBtn("Rescan mods/", 0xFF00695C);
        rescanBtn.setOnClickListener(v -> {
            try { nativeRescanMods(); } catch (Throwable ignored) {}
            rebuildModsListUi();
            Toast.makeText(this, "Mods folder rescanned", Toast.LENGTH_SHORT).show();
        });
        modActRow.addView(rescanBtn, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        Button restartModsBtn = makeSmallBtn("Restart to Apply Mods", 0xFFE65100);
        LinearLayout.LayoutParams rmlp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.2f);
        rmlp.leftMargin = dp(6);
        restartModsBtn.setOnClickListener(v -> {
            try { nativeSaveShaderCache(); } catch (Throwable ignored) {}
            restartApp();
        });
        modActRow.addView(restartModsBtn, rmlp);
        page.addView(modActRow, malp);

        modsListContainer = new LinearLayout(this);
        modsListContainer.setOrientation(LinearLayout.VERTICAL);
        page.addView(modsListContainer);

        return page;
    }

    private void saveAndPushHookOptions() {
        getSharedPreferences(PREFS, MODE_PRIVATE).edit()
            .putInt(KEY_HOOK_SPRINT, hookSprintMode)
            .putInt(KEY_HOOK_SPEED, hookSpeedPct)
            .putBoolean(KEY_HOOK_GOD, hookGodMode)
            .putBoolean(KEY_HOOK_INF_DT, hookInfDt)
            .putBoolean(KEY_HOOK_SUPER, hookSuperChar)
            .putBoolean(KEY_HOOK_EXCEED, hookMaxExceed)
            .putBoolean(KEY_HOOK_RGPAND, hookMaxRgPand)
            .putBoolean(KEY_HOOK_AIRHIKE, hookInfAirHike)
            .putBoolean(KEY_HOOK_DUMMY, hookEnemyNoDeath)
            .putBoolean(KEY_HOOK_PAYLINE, hookNeroPayline)
            .putBoolean(KEY_HOOK_PAYLINE_TRACK, hookNeroPaylineTrack)
            .putBoolean(KEY_HOOK_REMAP_HS, hookNeroRemapHs)
            .apply();
        try {
            nativeSetHookOptions(hookSprintMode, hookSpeedPct,
                hookGodMode, hookInfDt, hookSuperChar,
                hookMaxExceed, hookMaxRgPand, hookInfAirHike, hookEnemyNoDeath);
            nativeSetNeroAbilities(hookNeroPayline, hookNeroPaylineTrack, hookNeroRemapHs);
        } catch (Throwable ignored) {}
    }

    private void updateHookStatusUi() {
        if (hookStatusText == null) return;
        try {
            String st = nativeGetHookStatus();
            if (st != null && !st.isEmpty()) hookStatusText.setText(st);
        } catch (Throwable ignored) {}
    }

    private void rebuildModsListUi() {
        if (modsListContainer == null) return;
        modsListContainer.removeAllViews();
        String dir = getSavedDir();
        if (modsPathText != null) {
            modsPathText.setText("Folder: " + (dir.isEmpty() ? "<game_dir>" : dir) + "/mods/");
        }
        String raw = "";
        try {
            String s = nativeGetModsList();
            if (s != null) raw = s;
        } catch (Throwable ignored) {}

        String[] lines = raw.split("\n");
        int count = 0;
        for (String line : lines) {
            if (line == null || line.trim().isEmpty()) continue;
            String[] parts = line.split("\\|", 3);
            if (parts.length < 2) continue;
            boolean enabled = "1".equals(parts[0]);
            final String modName = parts[1];
            String filesStr = (parts.length >= 3) ? (parts[2] + " files") : "";

            LinearLayout row = new LinearLayout(this);
            row.setOrientation(LinearLayout.HORIZONTAL);
            row.setGravity(Gravity.CENTER_VERTICAL);
            row.setPadding(dp(8), dp(4), dp(10), dp(4));
            row.setBackground(roundBg(COL_PANEL_BG, 7, enabled ? 0x6681D4FA : 0x22FFFFFF, 1));
            LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            rlp.bottomMargin = dp(5);

            CheckBox cb = makeCheckBox(modName, enabled);
            cb.setTextSize(12.5f);
            cb.setOnCheckedChangeListener((btn, checked) -> {
                try { nativeSetModEnabled(modName, checked); } catch (Throwable ignored) {}
                row.setBackground(roundBg(COL_PANEL_BG, 7, checked ? 0x6681D4FA : 0x22FFFFFF, 1));
                Toast.makeText(this,
                    modName + (checked ? " enabled" : " disabled") + " — restart app to reload assets",
                    Toast.LENGTH_SHORT).show();
            });
            row.addView(cb, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

            TextView badge = new TextView(this);
            badge.setText(filesStr);
            badge.setTextColor(0xFF9EAAB8);
            badge.setTextSize(10.5f);
            row.addView(badge);

            modsListContainer.addView(row, rlp);
            count++;
        }

        if (count == 0) {
            TextView empty = new TextView(this);
            empty.setText("No mods found yet.\n\nTo install PC mods (Fluffy Mod Manager / Nexus):\n" +
                "1. Extract mod folder into:\n   " + (dir.isEmpty() ? "<game_folder>" : dir) + "/mods/<ModName>/nativePC/...\n" +
                "   (or mods/<ModName>/rom/...)\n" +
                "2. Tap 'Rescan mods/', check the mod, and tap Restart.\n" +
                "Original base files in nativePC/ are never touched!");
            empty.setTextColor(0xFFB0BEC5);
            empty.setTextSize(11f);
            empty.setPadding(dp(10), dp(8), dp(10), dp(8));
            empty.setBackground(roundBg(COL_PANEL_BG, 8, 0x33FFFFFF, 1));
            modsListContainer.addView(empty);
        }
    }

    private LinearLayout buildSystemTab() {
        LinearLayout page = new LinearLayout(this);
        page.setOrientation(LinearLayout.VERTICAL);
        page.setPadding(0, dp(2), 0, dp(8));

        page.addView(makeSectionLabel("Runtime & Diagnostics"));
        sysInfoText = new TextView(this);
        sysInfoText.setTextColor(0xFFDDE7F0);
        sysInfoText.setTextSize(11.5f);
        sysInfoText.setTypeface(Typeface.MONOSPACE);
        sysInfoText.setPadding(dp(10), dp(10), dp(10), dp(10));
        sysInfoText.setBackground(roundBg(COL_PANEL_BG, 8, 0x33FFFFFF, 1));
        page.addView(sysInfoText);

        page.addView(makeSectionLabel("Game Folder & Session"));
        LinearLayout row1 = new LinearLayout(this);
        row1.setOrientation(LinearLayout.HORIZONTAL);

        Button folderBtn = makeSmallBtn("Change Game Folder", 0xFF37474F);
        folderBtn.setOnClickListener(v -> {
            changingFolder = true;
            closeMenu();
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
            i.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
            startActivityForResult(i, REQ_TREE);
        });
        row1.addView(folderBtn, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        Button saveBtn = makeSmallBtn("Save Shader Cache", 0xFF00695C);
        LinearLayout.LayoutParams slp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        slp.leftMargin = dp(8);
        saveBtn.setOnClickListener(v -> {
            try { nativeSaveShaderCache(); } catch (Throwable ignored) {}
            Toast.makeText(this, "Shader cache saved to disk", Toast.LENGTH_SHORT).show();
        });
        row1.addView(saveBtn, slp);
        page.addView(row1);

        LinearLayout row2 = new LinearLayout(this);
        row2.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams r2lp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        r2lp.topMargin = dp(8);

        Button restartBtn = makeSmallBtn("Restart App", 0xFFE65100);
        restartBtn.setTypeface(Typeface.DEFAULT_BOLD);
        restartBtn.setOnClickListener(v -> {
            try { nativeSaveShaderCache(); } catch (Throwable ignored) {}
            restartApp();
        });
        row2.addView(restartBtn, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));

        Button exitBtn = makeSmallBtn("Exit Game", COL_CRIMSON);
        exitBtn.setTypeface(Typeface.DEFAULT_BOLD);
        LinearLayout.LayoutParams elp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        elp.leftMargin = dp(8);
        exitBtn.setOnClickListener(v -> {
            try { nativeSaveShaderCache(); } catch (Throwable ignored) {}
            finishAffinity();
            System.exit(0);
        });
        row2.addView(exitBtn, elp);
        page.addView(row2, r2lp);

        page.addView(makeSubNote("Perf logs are automatically saved to <game_folder>/dmc4.log."));
        return page;
    }

    private void updateSystemInfo(float[] snap) {
        if (sysInfoText == null) return;
        String dir = getSavedDir();
        if (dir.isEmpty()) dir = "(not set)";
        String resStr = "Initializing...";
        String perfStr = "--";
        String shStr = "--";
        if (snap != null && snap.length >= 12) {
            int bbw = Math.round(snap[5]), bbh = Math.round(snap[6]);
            if (bbw > 0 && bbh > 0) resStr = bbw + " x " + bbh;
            perfStr = String.format(Locale.US, "%.1f FPS (%.1fms · %d draws)", snap[0], snap[1], Math.round(snap[7]));
            float kb = snap[11];
            shStr = (kb >= 1024f)
                ? String.format(Locale.US, "%d pipelines (%.1f MB)", Math.round(snap[10]), kb / 1024f)
                : String.format(Locale.US, "%d pipelines (%.0f KB)", Math.round(snap[10]), kb);
        }
        if (cachedGpuInfo.isEmpty() || cachedGpuInfo.startsWith("Probing")) {
            try {
                String g = nativeGetGpuInfo();
                if (g != null && !g.isEmpty()) cachedGpuInfo = g;
            } catch (Throwable ignored) {}
        }
        float tC = getBatteryTempC();
        String tempStr = tC > 0f ? String.format(Locale.US, "%.1f°C", tC) : "--";
        sysInfoText.setText(
            "Backend : ARM64 Recomp · DXVK 3.1.1 (Vulkan)\n" +
            "GPU     : " + (cachedGpuInfo.isEmpty() ? "Initializing..." : cachedGpuInfo) + "\n" +
            "Thermal : " + THERMAL_LABELS[thermalMode] + " · Battery " + tempStr + "\n" +
            "Output  : " + resStr + "\n" +
            "Perf    : " + perfStr + "\n" +
            "Shaders : " + shStr + "\n" +
            "Folder  : " + dir
        );
    }

    private void selectTab(int idx) {
        activeTab = idx;
        for (int i = 0; i < 5; i++) {
            boolean sel = (i == idx);
            if (tabPages[i] != null) tabPages[i].setVisibility(sel ? View.VISIBLE : View.GONE);
            if (tabBtns[i] != null) {
                tabBtns[i].setBackground(roundBg(sel ? COL_TAB_ON : COL_TAB_OFF, 7,
                    sel ? COL_BTN_ON_STRK : 0x33FFFFFF, 1));
                tabBtns[i].setTextColor(sel ? Color.WHITE : 0xFFB0BEC5);
            }
        }
        if (idx == 3) {
            updateHookStatusUi();
            rebuildModsListUi();
        } else if (idx == 4) {
            float[] snap = null;
            try { snap = nativeGetPerfSnapshot(); } catch (Throwable ignored) {}
            updateSystemInfo(snap);
        }
    }

    private void setAimMode(int mode) {
        aimMode = mode;
        getSharedPreferences(PREFS, MODE_PRIVATE).edit().putInt(KEY_AIM_MODE, aimMode).apply();
        touchView.setCombatOptions(aimMode, showQuickCombo, comboAction);
        refreshAllMenuUi();
    }

    private void styleToggleBtn(Button b, boolean selected) {
        if (b == null) return;
        b.setBackground(roundBg(selected ? COL_BTN_ON : COL_BTN_OFF, 7,
            selected ? COL_BTN_ON_STRK : 0x33FFFFFF, 1));
    }

    private void refreshAllMenuUi() {
        for (int i = 0; i < RES_LABELS.length; i++) styleToggleBtn(resBtns[i], resPreset == i);
        if (resNoteText != null) {
            if (resPreset == 0) resNoteText.setText("Auto: Uses in-game PC Settings resolution. Pick 540p (960x540) for Dimensity 6020 / Mali-G57!");
            else resNoteText.setText("Active preset: " + RES_W[resPreset] + "x" + RES_H[resPreset] + " (" + RES_LABELS[resPreset] + ") with aspect-safe HW DPU scaling. Restart to apply.");
        }
        for (int i = 0; i < ASPECT_LABELS.length; i++) styleToggleBtn(aspectBtns[i], aspectMode == i);
        if (aspectNoteText != null) {
            if (aspectMode == 0) aspectNoteText.setText("Fit: Exact 16:9 (or game aspect) centered with crisp black bars — zero stretch or distortion.");
            else aspectNoteText.setText("Stretch: Fills the entire ultrawide screen edge-to-edge (slight horizontal stretch on 20:9 phones).");
        }
        for (int i = 0; i < FPS_VALUES.length; i++) styleToggleBtn(fpsBtns[i], fpsCap == FPS_VALUES[i]);
        if (fpsNoteText != null) {
            if (fpsCap == 0) fpsNoteText.setText("Max: Unlimited FPS (best responsiveness, higher battery use).");
            else if (fpsCap == 40) fpsNoteText.setText("40 FPS: Exact 3:1 frame pacing on 120Hz screens — super smooth & cool!");
            else if (fpsCap == 45 || fpsCap == 50) fpsNoteText.setText(fpsCap + " FPS: Great sweet spot for 1080p combat with cooler thermals.");
            else if (fpsCap == 30) fpsNoteText.setText("30 FPS: Maximum battery life & lowest heat.");
            else if (fpsCap == 60) fpsNoteText.setText("60 FPS: Classic DMC4 action target.");
            else fpsNoteText.setText("120 FPS: High-refresh smooth target.");
        }
        for (int i = 0; i < THERMAL_LABELS.length; i++) styleToggleBtn(thermalBtns[i], thermalMode == i);
        if (thermalNoteText != null) {
            if (thermalMode == 0) thermalNoteText.setText("Cool: 2 worker cores (restart), deep idle sleep & zero-spin pacing. Pair with 960x540 or 1152x648 in PC Settings for lowest heat!");
            else if (thermalMode == 1) thermalNoteText.setText("Balanced: 4 worker cores (ideal for Snapdragon & Dimensity 8350 4xA715), smart idle sleep & zero-spin pacing.");
            else thermalNoteText.setText("Max Perf: 6 worker cores (restart), fastest response & shader compile (warmer).");
        }
        for (int i = 0; i < HUD_LABELS.length; i++) styleToggleBtn(hudModeBtns[i], hudMode == i);
        for (int i = 0; i < HUD_POS_LABELS.length; i++) styleToggleBtn(hudPosBtns[i], hudPos == i);
        for (int i = 0; i < ANISO_VALUES.length; i++) styleToggleBtn(anisoBtns[i], gfxAniso == ANISO_VALUES[i]);
        for (int i = 0; i < MIP_VALUES.length; i++) styleToggleBtn(mipBtns[i], gfxMipBias == MIP_VALUES[i]);

        if (audioVolLabel != null) {
            audioVolLabel.setText(audioVolPct == 0 ? "Volume: Muted (0%)" : ("Volume: " + audioVolPct + "%"));
        }
        if (brightLabel != null) {
            brightLabel.setText(brightPct < 0 ? "Brightness: Auto (System)" : ("Brightness: " + brightPct + "%"));
        }
        styleToggleBtn(brightAutoBtn, brightPct < 0);

        styleToggleBtn(styleClassicBtn, controlStyle == 0);
        styleToggleBtn(styleModernBtn, controlStyle == 1);
        if (styleModeNote != null) {
            styleModeNote.setText(controlStyle == 0
                ? "Classic: standard Xbox A/B/X/Y + LB/RB/LT/RT layout."
                : "Modern: DMC4 action icons (ATK, STYLE, JUMP, GUN, LOCK, REV, DT) in a right-thumb arc.");
        }

        styleToggleBtn(aimTradBtn, aimMode == 0);
        styleToggleBtn(aimToggleBtn, aimMode == 1);
        styleToggleBtn(aimSlideBtn, aimMode == 2);
        if (aimModeNote != null) {
            if (aimMode == 0) aimModeNote.setText("Hold Lock: hold LOCK (RB) while attacking for Stinger / High Time / Dodge.");
            else if (aimMode == 1) aimModeNote.setText("Toggle Lock: tap LOCK (RB) once to stay locked during combos; tap LOCK again to drop.");
            else aimModeNote.setText("Slide Lock->Atk: hold LOCK (RB), slide thumb onto ATK/GUN/JUMP, lift to release.");
        }
        if (comboRow != null) comboRow.setVisibility(showQuickCombo ? View.VISIBLE : View.GONE);
        for (int i = 0; i < COMBO_LABELS.length; i++) styleToggleBtn(comboBtns[i], comboAction == i);

        styleToggleBtn(lsFixedBtn, !dynamicLs);
        styleToggleBtn(lsDynamicBtn, dynamicLs);
        for (int i = 0; i < CAM_MODE_LABELS.length; i++) styleToggleBtn(camModeBtns[i], camMode == i);
        if (camModeNote != null) {
            if (camMode == 0) camModeNote.setText("Right Stick: classic virtual RS thumbstick only.");
            else if (camMode == 1) camModeNote.setText("Screen Drag (No RS): hides the right analog stick completely — swipe anywhere on open right screen to rotate camera smoothly.");
            else camModeNote.setText("Stick + Drag: keeps the RS thumbstick visible and also allows swiping open right screen.");
        }

        if (camSensLabel != null) camSensLabel.setText("Camera Sensitivity: " + camSensPct + "%");
        if (camDragLabel != null) camDragLabel.setText("Right-Screen Drag Speed: " + camDragSpeedPct + "%");
        if (deadzoneLabel != null) deadzoneLabel.setText("Stick Deadzone: " + deadzonePct + "%");
        if (opacityLabel != null) opacityLabel.setText("Touch Opacity: " + Math.round(ctrlOpacity * 100f) + "%");
        if (scaleLabel != null) scaleLabel.setText("Touch Button Size: " + Math.round(ctrlScale * 100f) + "%");

        // Hook / Mods tab controls
        for (int i = 0; i < SPRINT_LABELS.length; i++) styleToggleBtn(hookSprintBtns[i], hookSprintMode == i);
        if (hookSprintNoteText != null) {
            if (hookSprintMode == 0) hookSprintNoteText.setText("Vanilla: Original ~2-3s running windup before Speed activates.");
            else if (hookSprintMode == 1) hookSprintNoteText.setText("Fast (SE): 25% of vanilla delay (~0.5s) — snappy DMC4 SE sprint + unlocks Speed skill.");
            else if (hookSprintMode == 2) hookSprintNoteText.setText("Ultra Fast: 10% of vanilla delay (~0.2s) — kicks into Speed almost right away + unlocks Speed skill.");
            else hookSprintNoteText.setText("Instant: Activates Speed sprint immediately (~2 frames) in & out of combat + unlocks Speed skill!");
        }
        for (int i = 0; i < SPEED_VALUES.length; i++) styleToggleBtn(hookSpeedBtns[i], hookSpeedPct == SPEED_VALUES[i]);
        if (hookSpeedNoteText != null) {
            if (hookSpeedPct == 100) hookSpeedNoteText.setText("1.0x: Default game speed (respects in-game Turbo Mode setting).");
            else hookSpeedNoteText.setText(String.format(Locale.US, "%.2fx Custom Turbo: Faster combat via native sWorkRate (cutscenes & menus stay normal speed).", hookSpeedPct / 100f));
        }
        if (hookPaylineTrackCb != null) {
            hookPaylineTrackCb.setEnabled(hookNeroPayline);
            hookPaylineTrackCb.setAlpha(hookNeroPayline ? 1.0f : 0.48f);
        }
        if (hookPaylineNoteText != null) {
            if (hookNeroPayline) {
                hookPaylineNoteText.setText("Payline ON: In mid-air press Lock-On + Forward + Melee for DMC5-style diving slash (with EX-Act & cancels). Split/Double Down moved to Lock-On + Back + Melee; Ground Streak still works!");
            } else {
                hookPaylineNoteText.setText("Gives Nero his DMC5 diving slash out-of-the-box (zero extra files needed; also auto-uses pl000_04.lmt if installed in mods/).");
            }
        }
    }

    private void openMenu() {
        openMenuTab(activeTab);
    }

    private void openMenuTab(int tab) {
        touchView.clearInputs();
        setEditMode(false);
        selectTab(tab);
        refreshAllMenuUi();
        if (menuBackdrop != null) menuBackdrop.setVisibility(View.VISIBLE);
    }

    private void closeMenu() {
        if (menuBackdrop != null) menuBackdrop.setVisibility(View.GONE);
    }

    private void setEditMode(boolean on) {
        touchView.setEditMode(on);
        editBar.setVisibility(on ? View.VISIBLE : View.GONE);
    }

    private void resetCurrentControlLayout() {
        ctrlOpacity = 1.0f;
        ctrlScale = 1.0f;
        getSharedPreferences(PREFS, MODE_PRIVATE).edit()
            .putFloat(KEY_OPACITY, ctrlOpacity)
            .putFloat(KEY_SCALE, ctrlScale)
            .apply();
        if (opacitySeek != null) opacitySeek.setProgress(85);
        if (scaleSeek != null) scaleSeek.setProgress(40);
        touchView.resetLayout(ctrlOpacity, ctrlScale);
        refreshAllMenuUi();
        Toast.makeText(this, (controlStyle == 1 ? "Modern" : "Classic") + " control layout reset", Toast.LENGTH_SHORT).show();
    }

    private void restartApp() {
        Intent i = getPackageManager().getLaunchIntentForPackage(getPackageName());
        if (i != null) {
            i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK);
            startActivity(i);
        }
        finishAffinity();
        System.exit(0);
    }

    private static boolean inArray(int v, int[] arr) {
        for (int x : arr) if (x == v) return true;
        return false;
    }

    private void showOverlayWhenReady() {
        View decor = getWindow().getDecorView();
        decor.post(() -> {
            if (!isFinishing() && !isDestroyed() && overlayPopup != null && !overlayPopup.isShowing()) {
                try {
                    overlayPopup.showAtLocation(decor, Gravity.NO_GRAVITY, 0, 0);
                } catch (Exception e) {
                    Log.e(TAG, "PopupWindow show failed", e);
                }
            }
        });
    }

    @Override
    protected void onResume() {
        super.onResume();
        resumed = true;
        showOverlayWhenReady();
        if (!launched) refreshSetupState();
        updateHudLayoutAndVisibility();
    }

    @Override
    protected void onPause() {
        resumed = false;
        uiHandler.removeCallbacks(statusPoller);
        if (launched) {
            try { nativeSaveShaderCache(); } catch (Throwable ignored) {}
        }
        super.onPause();
    }

    @Override
    protected void onDestroy() {
        uiHandler.removeCallbacks(statusPoller);
        if (overlayPopup != null && overlayPopup.isShowing()) {
            try { overlayPopup.dismiss(); } catch (Exception ignored) {}
        }
        super.onDestroy();
    }

    // =========================================================================
    // Game Folder Setup Screen (DMC4 Vanilla DX9)
    // =========================================================================
    private void buildSetupUi() {
        setupPanel = new LinearLayout(this);
        setupPanel.setOrientation(LinearLayout.VERTICAL);
        setupPanel.setGravity(Gravity.CENTER);
        setupPanel.setBackgroundColor(0xF50E1118);
        setupPanel.setPadding(dp(36), dp(24), dp(36), dp(24));
        setupPanel.setClickable(true);

        TextView title = new TextView(this);
        title.setText("DEVIL MAY CRY 4 (VANILLA DX9)");
        title.setTextColor(Color.WHITE);
        title.setTextSize(21f);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        title.setGravity(Gravity.CENTER);
        setupPanel.addView(title);

        TextView sub = new TextView(this);
        sub.setText("Native ARM64 Static Recompilation · Vulkan (DXVK)");
        sub.setTextColor(0xFF81D4FA);
        sub.setTextSize(12.5f);
        sub.setGravity(Gravity.CENTER);
        sub.setPadding(0, dp(4), 0, dp(16));
        setupPanel.addView(sub);

        statusText = new TextView(this);
        statusText.setTextColor(0xFFDDDDDD);
        statusText.setTextSize(13.5f);
        statusText.setGravity(Gravity.CENTER);
        statusText.setPadding(dp(16), dp(14), dp(16), dp(14));
        statusText.setBackground(roundBg(COL_PANEL_BG, 10, 0x4481D4FA, 1));
        setupPanel.addView(statusText);

        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER);
        LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        rlp.topMargin = dp(18);

        permBtn = makeSmallBtn("1. Grant Storage Access", COL_CRIMSON);
        permBtn.setTextSize(13.5f);
        permBtn.setPadding(dp(16), dp(10), dp(16), dp(10));
        permBtn.setOnClickListener(v -> requestStoragePermission());
        row.addView(permBtn);

        Button pickBtn = makeSmallBtn("Select DMC4 Game Folder", COL_BTN_ON);
        pickBtn.setTextSize(13.5f);
        pickBtn.setPadding(dp(16), dp(10), dp(16), dp(10));
        LinearLayout.LayoutParams plp = new LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        plp.leftMargin = dp(10);
        pickBtn.setOnClickListener(v -> {
            Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
            i.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
            startActivityForResult(i, REQ_TREE);
        });
        row.addView(pickBtn, plp);

        setupPanel.addView(row, rlp);
    }

    private boolean hasStorageAccess() {
        if (Build.VERSION.SDK_INT >= 30) return Environment.isExternalStorageManager();
        return true;
    }

    private void requestStoragePermission() {
        if (Build.VERSION.SDK_INT >= 30) {
            try {
                Intent i = new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION);
                i.setData(Uri.parse("package:" + getPackageName()));
                startActivityForResult(i, REQ_STORAGE);
            } catch (Exception e) {
                startActivityForResult(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION), REQ_STORAGE);
            }
        }
    }

    private String getSavedDir() {
        SharedPreferences sp = getSharedPreferences(PREFS, MODE_PRIVATE);
        String d = sp.getString(KEY_DIR, "");
        if (d.isEmpty()) {
            File ext = getExternalFilesDir(null);
            if (ext != null && isValidDir(ext.getAbsolutePath())) return ext.getAbsolutePath();
        }
        return d;
    }

    private boolean isValidDir(String dir) {
        if (dir == null || dir.isEmpty()) return false;
        File f = new File(dir);
        boolean hasExe = new File(f, "DevilMayCry4_DX9.exe").isFile() || new File(f, "orig.exe").isFile();
        boolean hasNpc = new File(f, "nativePC").isDirectory();
        return hasExe && hasNpc;
    }

    private void refreshSetupState() {
        boolean perm = hasStorageAccess();
        String dir = getSavedDir();
        boolean hasMain = !dir.isEmpty() && new File(dir, "DevilMayCry4_DX9.exe").isFile();
        boolean hasOrig = !dir.isEmpty() && new File(dir, "orig.exe").isFile();
        boolean hasExe  = hasMain || hasOrig;
        boolean hasNpc  = !dir.isEmpty() && new File(dir, "nativePC").isDirectory();

        permBtn.setVisibility(perm ? View.GONE : View.VISIBLE);

        if (perm && hasExe && hasNpc && prepErrorMsg.isEmpty()) {
            setupPanel.setVisibility(View.GONE);
            touchView.setVisibility(View.VISIBLE);
            if (!launched) {
                launched = true;
                pushAllNativeOptions();
                Log.i(TAG, "Calling nativeSetGameDir(" + dir + ")");
                nativeSetGameDir(dir);
                updateHudLayoutAndVisibility();
            }
            return;
        }

        touchView.setVisibility(View.GONE);
        setupPanel.setVisibility(View.VISIBLE);
        StringBuilder sb = new StringBuilder();
        sb.append("Point to your Devil May Cry 4 (2008) PC folder\n");
        sb.append("containing DevilMayCry4_DX9.exe and nativePC/.\n\n");
        sb.append(perm   ? "[OK] " : "[MISSING] ").append("All Files Access permission\n");
        sb.append("Folder: ").append(dir.isEmpty() ? "(none selected)" : dir).append("\n");
        sb.append(hasExe ? "[OK] " : "[MISSING] ").append(hasOrig && !hasMain ? "orig.exe\n" : "DevilMayCry4_DX9.exe\n");
        sb.append(hasNpc ? "[OK] " : "[MISSING] ").append("nativePC/");
        if (!prepErrorMsg.isEmpty()) {
            sb.append("\n\nERROR: ").append(prepErrorMsg);
            statusText.setTextColor(0xFFFF8A80);
        } else {
            statusText.setTextColor(0xFFDDDDDD);
        }
        statusText.setText(sb.toString());
    }

    private String treeUriToPath(Uri treeUri) {
        try {
            String docId = DocumentsContract.getTreeDocumentId(treeUri);
            String[] parts = docId.split(":", 2);
            String vol = parts[0];
            String rel = parts.length > 1 ? parts[1] : "";
            String base = "primary".equalsIgnoreCase(vol)
                ? Environment.getExternalStorageDirectory().getAbsolutePath()
                : "/storage/" + vol;
            return rel.isEmpty() ? base : (base + "/" + rel);
        } catch (Exception e) {
            return "";
        }
    }

    @Override
    protected void onActivityResult(int req, int res, Intent data) {
        super.onActivityResult(req, res, data);
        if (req == REQ_TREE && res == RESULT_OK && data != null && data.getData() != null) {
            String path = treeUriToPath(data.getData());
            if (!path.isEmpty()) {
                prepErrorMsg = "";
                getSharedPreferences(PREFS, MODE_PRIVATE).edit().putString(KEY_DIR, path).apply();
                if (changingFolder && launched) {
                    changingFolder = false;
                    restartApp();
                    return;
                }
            }
        }
        changingFolder = false;
        refreshSetupState();
    }

    @Override
    @SuppressWarnings("deprecation")
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) {
            getWindow().getDecorView().setSystemUiVisibility(
                View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_FULLSCREEN |
                View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_STABLE |
                View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
            showOverlayWhenReady();
        }
    }

    private static float clamp(float v, float lo, float hi) {
        return v < lo ? lo : (v > hi ? hi : v);
    }

    private static float applyDeadzone(float v, float dz) {
        float a = Math.abs(v);
        if (a <= dz) return 0f;
        float s = (a - dz) / (1f - dz);
        return v < 0f ? -s : s;
    }

    private static final class Btn {
        final String key;
        final String label;
        final int mask;
        final int special; // 0=normal, 1=LT, 2=RT, 3=HIDE, 4=MENU, 5=COMBO
        final int accent;
        final boolean pill;
        final float rxFactor, ryFactor;
        float nx, ny;
        float cx, cy, rx, ry;
        boolean pressed;

        Btn(String key, String label, int mask, int special, int accent, boolean pill,
            float rxFactor, float ryFactor) {
            this.key = key;
            this.label = label;
            this.mask = mask;
            this.special = special;
            this.accent = accent;
            this.pill = pill;
            this.rxFactor = rxFactor;
            this.ryFactor = ryFactor;
        }

        boolean hit(float x, float y) {
            if (pill) return Math.abs(x - cx) <= rx && Math.abs(y - cy) <= ry;
            float dx = x - cx, dy = y - cy;
            return dx * dx + dy * dy <= rx * rx * 1.25f;
        }
    }

    // =========================================================================
    // On-Screen Touch Overlay (Classic Xbox + Modern DMC4 Action Icons + Drag Camera)
    // =========================================================================
    private static final class TouchOverlayView extends View {
        private final SharedPreferences prefs;
        private final Runnable onMenuClick;
        private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint stroke = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint text = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint iconPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Path iconPath = new Path();
        private final RectF rf = new RectF();
        private int controlStyle = 0; // 0=Classic (Xbox), 1=Modern (DMC4 Action Icons)

        private final Btn[] btns = new Btn[] {
            new Btn("lt",    "LT",    0,      1, 0xFFCCCCCC, true,  0.052f,        0.048f),
            new Btn("lb",    "LB",    0x0100, 0, 0xFFCCCCCC, true,  0.052f,        0.048f),
            new Btn("rb",    "RB",    0x0200, 0, 0xFFCCCCCC, true,  0.052f,        0.048f),
            new Btn("rt",    "RT",    0,      2, 0xFFCCCCCC, true,  0.052f,        0.048f),
            new Btn("back",  "BACK",  0x0020, 0, 0xFFCCCCCC, true,  0.052f*0.85f,  0.048f*0.75f),
            new Btn("hide",  "HIDE",  0,      3, 0xFFAAAAAA, true,  0.052f*0.70f,  0.048f*0.70f),
            new Btn("menu",  "MENU",  0,      4, 0xFF80CBC4, true,  0.052f*0.72f,  0.048f*0.70f),
            new Btn("start", "START", 0x0010, 0, 0xFFCCCCCC, true,  0.052f*0.85f,  0.048f*0.75f),
            new Btn("l3",    "L3",    0x0040, 0, 0xFFCCCCCC, true,  0.052f*0.70f,  0.048f*0.75f),
            new Btn("r3",    "R3",    0x0080, 0, 0xFFCCCCCC, true,  0.052f*0.70f,  0.048f*0.75f),
            new Btn("a",     "A",     0x1000, 0, 0xFF4CAF50, false, 0.068f,        0.068f),
            new Btn("b",     "B",     0x2000, 0, 0xFFF44336, false, 0.068f,        0.068f),
            new Btn("x",     "X",     0x4000, 0, 0xFF2196F3, false, 0.068f,        0.068f),
            new Btn("y",     "Y",     0x8000, 0, 0xFFFFC107, false, 0.068f,        0.068f),
            new Btn("fire",  "COMBO", 0,      5, 0xFFFF5722, false, 0.064f,        0.064f),
        };

        private float viewW, viewH;
        private boolean layoutLoaded = false;
        private float lsNx, lsNy, rsNx, rsNy, dpNx, dpNy;
        private float lsX, lsY, lsR, rsX, rsY, rsR, dpX, dpY, dpR;
        private int lsPid = -1, rsPid = -1, dpadMask = 0;
        private float lsValX, lsValY, rsValX, rsValY;
        private boolean hidden = false;
        private boolean editMode = false;
        private boolean haptics = false;
        private boolean dynamicLs = true;

        // Combat helpers
        private int aimMode = 0;        // 0=Hold, 1=Toggle, 2=Slide
        private boolean showQuickCombo = false;
        private int comboAction = 0;    // 0=Lock+ATK(Y), 1=Lock+GUN(X), 2=Lock+STYLE(B)
        private int aimLockKind = 0;    // 0=off, 1=RB locked, 2=RT locked
        private int slideAimPid = -1;
        private int slideAimKind = 0;

        // Camera & stick tuning + Screen-Drag Camera (replaces RS when camMode == 1)
        private int camMode = 1; // 0=Right Stick, 1=Screen Drag (Hide RS), 2=Both
        private float camSens = 1.0f;
        private float camDragSpeed = 1.5f;
        private boolean invertCamY = false;
        private float deadzone = 0.08f;
        private int camDragPid = -1;
        private float camDragLastX, camDragLastY;
        private long camDragLastMs = 0L;
        private float camDragOutX, camDragOutY;
        private final Runnable camDragDecay = () -> {
            if (camDragOutX != 0f || camDragOutY != 0f) {
                camDragOutX = 0f;
                camDragOutY = 0f;
                pushState();
            }
        };

        private boolean showRsStick() { return camMode != 1; }
        private boolean allowScreenDrag() { return camMode != 0; }

        private float dynLsX, dynLsY;
        private float opacity = 1.0f;
        private float scale = 1.0f;

        // Edit drag state: -1=none, -2=LS, -3=RS, -4=DPAD, >=0=btns[i]
        private int dragTarget = -1;
        private int dragPid = -1;
        private float dragOffX, dragOffY;

        TouchOverlayView(Context ctx, SharedPreferences prefs, Runnable onMenuClick) {
            super(ctx);
            this.prefs = prefs;
            this.onMenuClick = onMenuClick;
            stroke.setStyle(Paint.Style.STROKE);
            text.setTextAlign(Paint.Align.CENTER);
            text.setFakeBoldText(true);
            iconPaint.setStyle(Paint.Style.STROKE);
            iconPaint.setStrokeCap(Paint.Cap.ROUND);
            iconPaint.setStrokeJoin(Paint.Join.ROUND);
        }

        void setControlStyle(int style) {
            if (controlStyle == style && layoutLoaded) return;
            controlStyle = style;
            if (viewW > 0 && viewH > 0) {
                loadSavedPositions(viewW, viewH);
                applyLayout();
            }
            invalidate();
        }

        private String posPrefix() {
            return controlStyle == 1 ? "pos_m_" : "pos_";
        }

        void setControlOpacity(float op) {
            opacity = clamp(op, 0.15f, 1.0f);
            invalidate();
        }

        void setControlScale(float sc) {
            scale = clamp(sc, 0.60f, 1.50f);
            applyLayout();
            invalidate();
        }

        void setHapticsEnabled(boolean on) {
            haptics = on;
        }

        void setDynamicLeftStick(boolean on) {
            if (dynamicLs == on) return;
            dynamicLs = on;
            if (lsPid != -1) {
                lsPid = -1;
                lsValX = lsValY = 0;
                pushState();
            }
            invalidate();
        }

        void setCombatOptions(int mode, boolean quickCombo, int comboAct) {
            aimMode = mode;
            showQuickCombo = quickCombo;
            comboAction = comboAct;
            if (aimMode != 1) aimLockKind = 0;
            if (aimMode != 2) { slideAimPid = -1; slideAimKind = 0; }
            pushState();
            invalidate();
        }

        void setCameraTuning(int mode, float sens, float dragSpeed, boolean invY, float dz) {
            camMode = Math.max(0, Math.min(2, mode));
            camSens = clamp(sens, 0.25f, 4.0f);
            camDragSpeed = clamp(dragSpeed, 0.5f, 5.0f);
            invertCamY = invY;
            deadzone = clamp(dz, 0f, 0.35f);
            if (!allowScreenDrag() && camDragPid != -1) {
                camDragPid = -1;
                camDragOutX = camDragOutY = 0f;
                removeCallbacks(camDragDecay);
                pushState();
            }
            if (!showRsStick() && rsPid != -1) {
                rsPid = -1;
                rsValX = rsValY = 0f;
                pushState();
            }
            invalidate();
        }

        void setHidden(boolean hide) {
            if (hidden == hide) return;
            hidden = hide;
            if (hidden) clearInputs();
            else invalidate();
        }

        void setEditMode(boolean on) {
            editMode = on;
            dragTarget = -1;
            dragPid = -1;
            if (on) {
                hidden = false;
                clearInputs();
            }
            invalidate();
        }

        void clearInputs() {
            lsPid = rsPid = camDragPid = -1;
            lsValX = lsValY = rsValX = rsValY = camDragOutX = camDragOutY = 0;
            removeCallbacks(camDragDecay);
            dpadMask = 0;
            aimLockKind = 0;
            slideAimPid = -1;
            slideAimKind = 0;
            for (Btn b : btns) b.pressed = false;
            pushState();
            invalidate();
        }

        void resetLayout(float newOpacity, float newScale) {
            opacity = clamp(newOpacity, 0.15f, 1.0f);
            scale = clamp(newScale, 0.60f, 1.50f);
            String pfx = posPrefix();
            SharedPreferences.Editor ed = prefs.edit();
            ed.remove(pfx + "ls_x").remove(pfx + "ls_y")
              .remove(pfx + "rs_x").remove(pfx + "rs_y")
              .remove(pfx + "dp_x").remove(pfx + "dp_y");
            for (Btn b : btns) {
                ed.remove(pfx + "b_" + b.key + "_x").remove(pfx + "b_" + b.key + "_y");
            }
            ed.apply();
            setDefaultNormalized(viewW > 0 ? viewW : 1920f, viewH > 0 ? viewH : 1080f);
            applyLayout();
            invalidate();
        }

        private void setDefaultNormalized(float fw, float fh) {
            if (controlStyle == 1) {
                // DMC4 Modern Action Icons: ergonomic right-thumb combat arc around big ATK (Y) button
                lsNx = 0.13f; lsNy = 0.62f;
                dpNx = 0.27f; dpNy = 0.80f;
                rsNx = 0.63f; rsNy = 0.68f;
                btns[0].nx = 0.085f; btns[0].ny = 0.24f; // LT -> REV (Exceed)
                btns[1].nx = 0.185f; btns[1].ny = 0.16f; // LB -> DT (Devil Trigger)
                btns[2].nx = 0.935f; btns[2].ny = 0.50f; // RB -> LOCK (Target)
                btns[3].nx = 0.935f; btns[3].ny = 0.28f; // RT -> SWAP (Switch)
                btns[4].nx = 0.36f;  btns[4].ny = 0.085f; // BACK -> TAUNT
                btns[5].nx = 0.455f; btns[5].ny = 0.085f; // HIDE
                btns[6].nx = 0.545f; btns[6].ny = 0.085f; // MENU
                btns[7].nx = 0.64f;  btns[7].ny = 0.085f; // START -> PAUSE
                btns[8].nx = 0.065f; btns[8].ny = 0.89f; // L3
                btns[9].nx = 0.63f;  btns[9].ny = 0.89f; // R3 -> CAM Reset
                btns[10].nx = 0.765f; btns[10].ny = 0.84f; // A -> JUMP
                btns[11].nx = 0.745f; btns[11].ny = 0.62f; // B -> STYLE / BUSTER
                btns[12].nx = 0.835f; btns[12].ny = 0.48f; // X -> GUN
                btns[13].nx = 0.875f; btns[13].ny = 0.73f; // Y -> ATK (Big Primary Sword)
                btns[14].nx = 0.745f; btns[14].ny = 0.42f; // COMBO (Lock+Action)
                return;
            }
            lsNx = 0.13f; lsNy = 0.56f;
            dpNx = 0.29f; dpNy = 0.77f;
            rsNx = 0.71f; rsNy = 0.77f;
            float abX = 0.87f, abY = 0.56f;
            float spX = (0.125f * fh) / (fw > 0 ? fw : 1920f);
            float spY = 0.125f;
            btns[0].nx = 0.08f;  btns[0].ny = 0.12f; // LT
            btns[1].nx = 0.20f;  btns[1].ny = 0.12f; // LB
            btns[2].nx = 0.80f;  btns[2].ny = 0.12f; // RB
            btns[3].nx = 0.92f;  btns[3].ny = 0.12f; // RT
            btns[4].nx = 0.36f;  btns[4].ny = 0.09f; // BACK
            btns[5].nx = 0.455f; btns[5].ny = 0.09f; // HIDE
            btns[6].nx = 0.545f; btns[6].ny = 0.09f; // MENU
            btns[7].nx = 0.64f;  btns[7].ny = 0.09f; // START
            btns[8].nx = 0.07f;  btns[8].ny = 0.89f; // L3
            btns[9].nx = 0.93f;  btns[9].ny = 0.89f; // R3
            btns[10].nx = abX;       btns[10].ny = abY + spY; // A
            btns[11].nx = abX + spX; btns[11].ny = abY;       // B
            btns[12].nx = abX - spX; btns[12].ny = abY;       // X
            btns[13].nx = abX;       btns[13].ny = abY - spY; // Y
            btns[14].nx = abX - spX * 1.15f; btns[14].ny = abY - spY * 1.15f; // COMBO
        }

        private void loadSavedPositions(float fw, float fh) {
            setDefaultNormalized(fw, fh);
            String pfx = posPrefix();
            lsNx = prefs.getFloat(pfx + "ls_x", lsNx);
            lsNy = prefs.getFloat(pfx + "ls_y", lsNy);
            rsNx = prefs.getFloat(pfx + "rs_x", rsNx);
            rsNy = prefs.getFloat(pfx + "rs_y", rsNy);
            dpNx = prefs.getFloat(pfx + "dp_x", dpNx);
            dpNy = prefs.getFloat(pfx + "dp_y", dpNy);
            for (Btn b : btns) {
                b.nx = prefs.getFloat(pfx + "b_" + b.key + "_x", b.nx);
                b.ny = prefs.getFloat(pfx + "b_" + b.key + "_y", b.ny);
            }
            layoutLoaded = true;
        }

        private void savePositions() {
            String pfx = posPrefix();
            SharedPreferences.Editor ed = prefs.edit();
            ed.putFloat(pfx + "ls_x", lsNx).putFloat(pfx + "ls_y", lsNy);
            ed.putFloat(pfx + "rs_x", rsNx).putFloat(pfx + "rs_y", rsNy);
            ed.putFloat(pfx + "dp_x", dpNx).putFloat(pfx + "dp_y", dpNy);
            for (Btn b : btns) {
                ed.putFloat(pfx + "b_" + b.key + "_x", b.nx);
                ed.putFloat(pfx + "b_" + b.key + "_y", b.ny);
            }
            ed.apply();
        }

        private boolean isModernCircle(int i) {
            return controlStyle == 1 && (i <= 3 || i == 9 || i >= 10);
        }

        private void applyLayout() {
            if (viewW <= 0 || viewH <= 0) return;
            lsR = 0.145f * viewH * scale;
            dpR = (controlStyle == 1 ? 0.105f : 0.120f) * viewH * scale;
            rsR = (controlStyle == 1 ? 0.105f : 0.115f) * viewH * scale;
            lsX = clamp(lsNx * viewW, lsR * 0.5f, viewW - lsR * 0.5f);
            lsY = clamp(lsNy * viewH, lsR * 0.5f, viewH - lsR * 0.5f);
            dpX = clamp(dpNx * viewW, dpR * 0.5f, viewW - dpR * 0.5f);
            dpY = clamp(dpNy * viewH, dpR * 0.5f, viewH - dpR * 0.5f);
            rsX = clamp(rsNx * viewW, rsR * 0.5f, viewW - rsR * 0.5f);
            rsY = clamp(rsNy * viewH, rsR * 0.5f, viewH - rsR * 0.5f);
            for (int i = 0; i < btns.length; i++) {
                Btn b = btns[i];
                if (isModernCircle(i)) {
                    float mult = 0.068f;
                    if (i == 13) mult = 0.094f;
                    else if (i == 10 || i == 11 || i == 12) mult = 0.070f;
                    else if (i == 2) mult = 0.068f;
                    else if (i == 0 || i == 1 || i == 3) mult = 0.060f;
                    else if (i == 9) mult = 0.050f;
                    else if (i == 14) mult = 0.062f;
                    float r = mult * viewH * scale;
                    b.rx = r;
                    b.ry = r;
                } else if (b.pill) {
                    b.rx = b.rxFactor * viewW * scale;
                    b.ry = b.ryFactor * viewH * scale;
                } else {
                    float r = b.rxFactor * viewH * scale;
                    b.rx = r;
                    b.ry = r;
                }
                b.cx = clamp(b.nx * viewW, b.rx * 0.5f, viewW - b.rx * 0.5f);
                b.cy = clamp(b.ny * viewH, b.ry * 0.5f, viewH - b.ry * 0.5f);
            }
        }

        @Override
        protected void onSizeChanged(int w, int h, int ow, int oh) {
            viewW = w;
            viewH = h;
            if (!layoutLoaded && w > 0 && h > 0) loadSavedPositions(viewW, viewH);
            applyLayout();
        }

        private void pushState() {
            int mask = dpadMask, lt = 0, rt = 0;
            for (Btn b : btns) {
                if (!b.pressed) continue;
                if (b.special == 1) lt = 255;
                else if (b.special == 2) rt = 255;
                else if (b.special == 5) {
                    if (showQuickCombo) {
                        mask |= 0x0200; // RB (Lock-On)
                        if (comboAction == 0) mask |= 0x8000;      // Y (ATK / Sword)
                        else if (comboAction == 1) mask |= 0x4000; // X (GUN)
                        else mask |= 0x2000;                       // B (STYLE / Buster)
                    }
                } else if (b.special == 0) mask |= b.mask;
            }
            if (aimMode == 1) {
                if (aimLockKind == 1) mask |= 0x0200;
                else if (aimLockKind == 2) rt = 255;
            } else if (aimMode == 2 && slideAimPid != -1) {
                if (slideAimKind == 1) mask |= 0x0200;
                else if (slideAimKind == 2) rt = 255;
            }

            float lx = applyDeadzone(lsValX, deadzone);
            float ly = applyDeadzone(-lsValY, deadzone);
            float rxRaw = (rsPid != -1) ? applyDeadzone(rsValX, deadzone) * camSens : camDragOutX;
            float ryRaw = (rsPid != -1) ? applyDeadzone(-rsValY, deadzone) * camSens : camDragOutY;
            if (invertCamY) ryRaw = -ryRaw;
            float rx = clamp(rxRaw, -1f, 1f);
            float ry = clamp(ryRaw, -1f, 1f);

            MainActivity.nativeSetTouchState(mask, lt, rt,
                (int)(lx * 32767f), (int)(ly * 32767f),
                (int)(rx * 32767f), (int)(ry * 32767f));
        }

        private boolean hitAnyControl(float x, float y) {
            if (Math.hypot(x - dpX, y - dpY) <= dpR * 1.25f) return true;
            if (showRsStick() && Math.hypot(x - rsX, y - rsY) <= rsR * 1.25f) return true;
            if (!dynamicLs && Math.hypot(x - lsX, y - lsY) <= lsR * 1.25f) return true;
            for (Btn b : btns) {
                if (b.special == 5 && !showQuickCombo) continue;
                if (b.hit(x, y)) return true;
            }
            return false;
        }

        private boolean handleEditTouch(MotionEvent e) {
            int act = e.getActionMasked(), idx = e.getActionIndex(), pid = e.getPointerId(idx);
            if (act == MotionEvent.ACTION_DOWN) {
                float x = e.getX(idx), y = e.getY(idx);
                dragTarget = -1;
                for (int i = btns.length - 1; i >= 0; i--) {
                    if (btns[i].special == 5 && !showQuickCombo) continue;
                    if (btns[i].hit(x, y)) {
                        dragTarget = i;
                        dragOffX = btns[i].cx - x;
                        dragOffY = btns[i].cy - y;
                        break;
                    }
                }
                if (dragTarget == -1) {
                    if (Math.hypot(x - lsX, y - lsY) <= lsR * 1.15f) {
                        dragTarget = -2; dragOffX = lsX - x; dragOffY = lsY - y;
                    } else if (showRsStick() && Math.hypot(x - rsX, y - rsY) <= rsR * 1.15f) {
                        dragTarget = -3; dragOffX = rsX - x; dragOffY = rsY - y;
                    } else if (Math.hypot(x - dpX, y - dpY) <= dpR * 1.15f) {
                        dragTarget = -4; dragOffX = dpX - x; dragOffY = dpY - y;
                    }
                }
                if (dragTarget != -1) dragPid = pid;
                invalidate();
                return true;
            } else if (act == MotionEvent.ACTION_MOVE && dragTarget != -1) {
                int pi = e.findPointerIndex(dragPid);
                if (pi >= 0 && viewW > 0 && viewH > 0) {
                    float nx = clamp((e.getX(pi) + dragOffX) / viewW, 0.03f, 0.97f);
                    float ny = clamp((e.getY(pi) + dragOffY) / viewH, 0.04f, 0.96f);
                    if (dragTarget >= 0) {
                        btns[dragTarget].nx = nx;
                        btns[dragTarget].ny = ny;
                    } else if (dragTarget == -2) {
                        lsNx = nx; lsNy = ny;
                    } else if (dragTarget == -3) {
                        rsNx = nx; rsNy = ny;
                    } else if (dragTarget == -4) {
                        dpNx = nx; dpNy = ny;
                    }
                    applyLayout();
                    invalidate();
                }
                return true;
            } else if (act == MotionEvent.ACTION_UP || act == MotionEvent.ACTION_CANCEL) {
                if (dragTarget != -1) {
                    savePositions();
                    dragTarget = -1;
                    dragPid = -1;
                    invalidate();
                }
                return true;
            }
            return true;
        }

        @Override
        public boolean onTouchEvent(MotionEvent e) {
            if (editMode) return handleEditTouch(e);
            int act = e.getActionMasked(), idx = e.getActionIndex(), pid = e.getPointerId(idx);
            if (act == MotionEvent.ACTION_DOWN || act == MotionEvent.ACTION_POINTER_DOWN) {
                float x = e.getX(idx), y = e.getY(idx);
                if (btns[5].hit(x, y)) {
                    hidden = !hidden;
                    if (hidden) clearInputs();
                    else invalidate();
                    return true;
                }
                if (btns[6].hit(x, y)) {
                    if (onMenuClick != null) onMenuClick.run();
                    return true;
                }
                if (hidden) return false;
                if (aimMode == 1) {
                    if (btns[2].hit(x, y)) {
                        aimLockKind = (aimLockKind == 1) ? 0 : 1;
                    } else if (btns[3].hit(x, y)) {
                        aimLockKind = (aimLockKind == 2) ? 0 : 2;
                    } else if (btns[7].hit(x, y)) {
                        aimLockKind = 0;
                    }
                } else if (aimMode == 2 && slideAimPid == -1) {
                    if (btns[2].hit(x, y)) {
                        slideAimPid = pid;
                        slideAimKind = 1;
                    } else if (btns[3].hit(x, y)) {
                        slideAimPid = pid;
                        slideAimKind = 2;
                    }
                }
                float dragSplitX = showRsStick() ? (viewW * 0.50f) : (viewW * 0.42f);
                if (dynamicLs) {
                    if (showRsStick() && rsPid == -1 && Math.hypot(x - rsX, y - rsY) <= rsR * 1.25f) {
                        rsPid = pid;
                    } else if (lsPid == -1 && x < dragSplitX && !hitAnyControl(x, y)) {
                        dynLsX = x;
                        dynLsY = y;
                        lsPid = pid;
                        lsValX = 0;
                        lsValY = 0;
                    } else if (allowScreenDrag() && camDragPid == -1 && x >= dragSplitX && !hitAnyControl(x, y)) {
                        camDragPid = pid;
                        camDragLastX = x;
                        camDragLastY = y;
                        camDragLastMs = e.getEventTime();
                        camDragOutX = camDragOutY = 0f;
                    }
                } else {
                    if (lsPid == -1 && Math.hypot(x - lsX, y - lsY) <= lsR * 1.25f) lsPid = pid;
                    else if (showRsStick() && rsPid == -1 && Math.hypot(x - rsX, y - rsY) <= rsR * 1.25f) rsPid = pid;
                    else if (allowScreenDrag() && camDragPid == -1 && x >= dragSplitX && !hitAnyControl(x, y)) {
                        camDragPid = pid;
                        camDragLastX = x;
                        camDragLastY = y;
                        camDragLastMs = e.getEventTime();
                        camDragOutX = camDragOutY = 0f;
                    }
                }
            } else if (act == MotionEvent.ACTION_UP || act == MotionEvent.ACTION_POINTER_UP || act == MotionEvent.ACTION_CANCEL) {
                if (act == MotionEvent.ACTION_CANCEL) {
                    lsPid = rsPid = camDragPid = -1;
                    camDragOutX = camDragOutY = 0f;
                    removeCallbacks(camDragDecay);
                    slideAimPid = -1;
                    slideAimKind = 0;
                } else {
                    if (pid == lsPid) { lsPid = -1; lsValX = lsValY = 0; }
                    if (pid == rsPid) { rsPid = -1; rsValX = rsValY = 0; }
                    if (pid == camDragPid) {
                        camDragPid = -1;
                        camDragOutX = camDragOutY = 0f;
                        removeCallbacks(camDragDecay);
                    }
                    if (pid == slideAimPid) { slideAimPid = -1; slideAimKind = 0; }
                }
            }
            if (hidden) return false;
            for (Btn b : btns) b.pressed = false;
            dpadMask = 0;
            int skipIdx = (act == MotionEvent.ACTION_UP || act == MotionEvent.ACTION_POINTER_UP) ? idx : -1;
            if (act == MotionEvent.ACTION_CANCEL) {
                lsValX = lsValY = rsValX = rsValY = camDragOutX = camDragOutY = 0;
            } else {
                for (int i = 0; i < e.getPointerCount(); i++) {
                    if (i == skipIdx) continue;
                    int p = e.getPointerId(i); float x = e.getX(i), y = e.getY(i);
                    if (p == lsPid) {
                        float cx = dynamicLs ? dynLsX : lsX;
                        float cy = dynamicLs ? dynLsY : lsY;
                        float dx = x - cx, dy = y - cy, d = (float)Math.hypot(dx, dy);
                        if (d > lsR) { dx = dx * lsR / d; dy = dy * lsR / d; }
                        lsValX = dx / lsR; lsValY = dy / lsR; continue;
                    }
                    if (p == rsPid) {
                        float dx = x - rsX, dy = y - rsY, d = (float)Math.hypot(dx, dy);
                        if (d > rsR) { dx = dx * rsR / d; dy = dy * rsR / d; }
                        rsValX = dx / rsR; rsValY = dy / rsR; continue;
                    }
                    if (p == camDragPid) {
                        float dx = x - camDragLastX;
                        float dy = y - camDragLastY;
                        long evMs = e.getEventTime();
                        float dtSec = clamp((evMs - camDragLastMs) * 0.001f, 0.005f, 0.045f);
                        camDragLastX = x;
                        camDragLastY = y;
                        camDragLastMs = evMs;
                        float normH = Math.max(360f, viewH);
                        // Refresh-rate & DPI independent velocity -> snappy mobile action camera drag
                        float gain = 0.85f * camSens * camDragSpeed;
                        float tx = clamp(((dx / normH) / dtSec) * gain, -1f, 1f);
                        float ty = clamp(((-dy / normH) / dtSec) * gain, -1f, 1f);
                        camDragOutX = camDragOutX * 0.20f + tx * 0.80f;
                        camDragOutY = camDragOutY * 0.20f + ty * 0.80f;
                        removeCallbacks(camDragDecay);
                        postDelayed(camDragDecay, 55);
                        continue;
                    }
                    float ddx = x - dpX, ddy = y - dpY;
                    double dd = Math.hypot(ddx, ddy);
                    if (dd <= dpR * 1.25f && dd >= dpR * 0.20f) {
                        if (ddy < -dpR * 0.28f) dpadMask |= 0x0001;
                        if (ddy >  dpR * 0.28f) dpadMask |= 0x0002;
                        if (ddx < -dpR * 0.28f) dpadMask |= 0x0004;
                        if (ddx >  dpR * 0.28f) dpadMask |= 0x0008;
                        continue;
                    }
                    for (Btn b : btns) {
                        if (b.special == 5 && !showQuickCombo) continue;
                        if (b.special != 3 && b.special != 4 && b.hit(x, y)) {
                            if (haptics && (act == MotionEvent.ACTION_DOWN || act == MotionEvent.ACTION_POINTER_DOWN) && i == idx) {
                                performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
                            }
                            if (aimMode == 1 && (b == btns[2] || b == btns[3])) continue;
                            b.pressed = true;
                        }
                    }
                }
            }
            pushState();
            invalidate();
            return true;
        }

        private int scaledAlpha(int baseAlpha) {
            return Math.max(8, Math.min(255, Math.round(baseAlpha * opacity)));
        }

        private void drawStick(Canvas c, float cx, float cy, float r, float vx, float vy, String lbl, boolean selected) {
            fill.setColor(Color.argb(scaledAlpha(55), 20, 20, 20));
            stroke.setColor(editMode ? (selected ? 0xFFFFD54F : 0xCC4FC3F7) : Color.argb(scaledAlpha(140), 220, 220, 220));
            stroke.setStrokeWidth(selected ? 5f : 3f);
            c.drawCircle(cx, cy, r, fill);
            c.drawCircle(cx, cy, r, stroke);
            float kx = cx + vx * r * 0.68f, ky = cy + vy * r * 0.68f, kr = r * 0.42f;
            fill.setColor(Color.argb(scaledAlpha((vx != 0 || vy != 0) ? 150 : 95), 220, 220, 220));
            c.drawCircle(kx, ky, kr, fill);
            text.setColor(Color.argb(scaledAlpha(180), 20, 20, 20));
            text.setTextSize(kr * 0.65f);
            c.drawText(lbl, kx, ky - (text.descent() + text.ascent()) * 0.5f, text);
        }

        private void drawDpad(Canvas c, boolean selected) {
            float arm = dpR * 0.34f;
            fill.setColor(Color.argb(scaledAlpha(65), 20, 20, 20));
            stroke.setColor(editMode ? (selected ? 0xFFFFD54F : 0xCC4FC3F7) : Color.argb(scaledAlpha(140), 220, 220, 220));
            stroke.setStrokeWidth(selected ? 5f : 3f);
            rf.set(dpX - arm, dpY - dpR, dpX + arm, dpY + dpR);
            c.drawRoundRect(rf, 10, 10, fill); c.drawRoundRect(rf, 10, 10, stroke);
            rf.set(dpX - dpR, dpY - arm, dpX + dpR, dpY + arm);
            c.drawRoundRect(rf, 10, 10, fill); c.drawRoundRect(rf, 10, 10, stroke);
            fill.setColor(Color.argb(scaledAlpha(145), 255, 255, 255));
            if ((dpadMask & 0x0001) != 0) c.drawRect(dpX - arm, dpY - dpR, dpX + arm, dpY - arm, fill);
            if ((dpadMask & 0x0002) != 0) c.drawRect(dpX - arm, dpY + arm, dpX + arm, dpY + dpR, fill);
            if ((dpadMask & 0x0004) != 0) c.drawRect(dpX - dpR, dpY - arm, dpX - arm, dpY + arm, fill);
            if ((dpadMask & 0x0008) != 0) c.drawRect(dpX + arm, dpY - arm, dpX + dpR, dpY + arm, fill);
        }

        private int modernAccent(int i) {
            switch (i) {
            case 0:  return 0xFFFF9100; // LT -> REV
            case 1:  return 0xFFAB47BC; // LB -> DT
            case 2:  return 0xFFFF7043; // RB -> LOCK
            case 3:  return 0xFF26C6DA; // RT -> SWAP
            case 4:  return 0xFFFFD54F; // BACK -> TAUNT
            case 7:  return 0xFFB0BEC5; // START -> PAUSE
            case 9:  return 0xFF90CAF9; // R3 -> CAM
            case 10: return 0xFF26A69A; // A -> JUMP
            case 11: return 0xFF29B6F6; // B -> STYLE
            case 12: return 0xFFFFB300; // X -> GUN
            case 13: return 0xFFE53935; // Y -> ATK
            case 14: return 0xFFFF5722; // COMBO
            default: return btns[i].accent;
            }
        }

        private String modernLabel(int i) {
            switch (i) {
            case 0:  return "REV";
            case 1:  return "DT";
            case 2:  return "LOCK";
            case 3:  return "SWAP";
            case 4:  return "TAUNT";
            case 7:  return "PAUSE";
            case 9:  return "CAM";
            case 10: return "JUMP";
            case 11: return "STYLE";
            case 12: return "GUN";
            case 13: return "ATK";
            case 14: return comboAction == 0 ? "STING" : (comboAction == 1 ? "L+GUN" : "SNATCH");
            default: return btns[i].label;
            }
        }

        private void drawModernIcon(Canvas c, int i, float cx, float cy, float s, int col) {
            iconPaint.setColor(col);
            iconPaint.setStyle(Paint.Style.STROKE);
            iconPaint.setStrokeWidth(Math.max(2.6f, s * 0.14f));
            iconPath.reset();
            switch (i) {
            case 13: { // Sword / ATK
                iconPath.moveTo(cx - s * 0.58f, cy + s * 0.55f);
                iconPath.lineTo(cx + s * 0.58f, cy - s * 0.58f);
                iconPath.lineTo(cx + s * 0.25f, cy - s * 0.58f);
                iconPath.moveTo(cx + s * 0.58f, cy - s * 0.58f);
                iconPath.lineTo(cx + s * 0.58f, cy - s * 0.22f);
                iconPath.moveTo(cx - s * 0.48f, cy + s * 0.12f);
                iconPath.lineTo(cx - s * 0.08f, cy + s * 0.52f);
                c.drawPath(iconPath, iconPaint);
                rf.set(cx - s * 0.68f, cy - s * 0.65f, cx + s * 0.65f, cy + s * 0.65f);
                iconPaint.setStrokeWidth(Math.max(2.0f, s * 0.09f));
                c.drawArc(rf, -55f, 95f, false, iconPaint);
                break;
            }
            case 10: { // Jump
                iconPath.moveTo(cx - s * 0.55f, cy + s * 0.10f);
                iconPath.lineTo(cx, cy - s * 0.45f);
                iconPath.lineTo(cx + s * 0.55f, cy + s * 0.10f);
                iconPath.moveTo(cx - s * 0.40f, cy + s * 0.48f);
                iconPath.lineTo(cx, cy + s * 0.08f);
                iconPath.lineTo(cx + s * 0.40f, cy + s * 0.48f);
                c.drawPath(iconPath, iconPaint);
                break;
            }
            case 11: { // Style / Devil Bringer
                iconPath.moveTo(cx - s * 0.50f, cy + s * 0.45f);
                iconPath.quadTo(cx - s * 0.35f, cy - s * 0.15f, cx - s * 0.12f, cy - s * 0.55f);
                iconPath.moveTo(cx - s * 0.18f, cy + s * 0.52f);
                iconPath.quadTo(cx + s * 0.02f, cy - s * 0.08f, cx + s * 0.22f, cy - s * 0.55f);
                iconPath.moveTo(cx + s * 0.16f, cy + s * 0.48f);
                iconPath.quadTo(cx + s * 0.35f, cy - s * 0.02f, cx + s * 0.55f, cy - s * 0.38f);
                c.drawPath(iconPath, iconPaint);
                break;
            }
            case 12: { // Gun
                iconPath.moveTo(cx - s * 0.55f, cy - s * 0.10f);
                iconPath.lineTo(cx + s * 0.45f, cy - s * 0.10f);
                iconPath.lineTo(cx + s * 0.45f, cy + s * 0.14f);
                iconPath.lineTo(cx - s * 0.10f, cy + s * 0.14f);
                iconPath.lineTo(cx - s * 0.25f, cy + s * 0.52f);
                iconPath.lineTo(cx - s * 0.52f, cy + s * 0.52f);
                iconPath.lineTo(cx - s * 0.40f, cy + s * 0.10f);
                iconPath.close();
                c.drawPath(iconPath, iconPaint);
                c.drawLine(cx + s * 0.58f, cy - s * 0.02f, cx + s * 0.72f, cy - s * 0.02f, iconPaint);
                c.drawLine(cx + s * 0.54f, cy - s * 0.24f, cx + s * 0.66f, cy - s * 0.34f, iconPaint);
                c.drawLine(cx + s * 0.54f, cy + s * 0.20f, cx + s * 0.66f, cy + s * 0.30f, iconPaint);
                break;
            }
            case 2: { // Lock-On
                c.drawCircle(cx, cy, s * 0.44f, iconPaint);
                c.drawLine(cx, cy - s * 0.68f, cx, cy - s * 0.28f, iconPaint);
                c.drawLine(cx, cy + s * 0.28f, cx, cy + s * 0.68f, iconPaint);
                c.drawLine(cx - s * 0.68f, cy, cx - s * 0.28f, cy, iconPaint);
                c.drawLine(cx + s * 0.28f, cy, cx + s * 0.68f, cy, iconPaint);
                iconPaint.setStyle(Paint.Style.FILL);
                c.drawCircle(cx, cy, Math.max(2.5f, s * 0.12f), iconPaint);
                break;
            }
            case 0: { // Exceed / Rev
                iconPath.moveTo(cx + s * 0.18f, cy - s * 0.62f);
                iconPath.lineTo(cx - s * 0.35f, cy + s * 0.05f);
                iconPath.lineTo(cx + s * 0.06f, cy + s * 0.05f);
                iconPath.lineTo(cx - s * 0.18f, cy + s * 0.62f);
                iconPath.lineTo(cx + s * 0.38f, cy - s * 0.08f);
                iconPath.lineTo(cx - s * 0.04f, cy - s * 0.08f);
                iconPath.close();
                c.drawPath(iconPath, iconPaint);
                break;
            }
            case 1: { // Devil Trigger
                iconPath.moveTo(cx - s * 0.58f, cy - s * 0.45f);
                iconPath.quadTo(cx - s * 0.48f, cy + s * 0.10f, cx, cy + s * 0.52f);
                iconPath.quadTo(cx + s * 0.48f, cy + s * 0.10f, cx + s * 0.58f, cy - s * 0.45f);
                iconPath.moveTo(cx - s * 0.30f, cy - s * 0.20f);
                iconPath.lineTo(cx, cy + s * 0.18f);
                iconPath.lineTo(cx + s * 0.30f, cy - s * 0.20f);
                c.drawPath(iconPath, iconPaint);
                break;
            }
            case 3: { // Swap
                iconPath.moveTo(cx - s * 0.48f, cy - s * 0.18f);
                iconPath.lineTo(cx + s * 0.48f, cy - s * 0.18f);
                iconPath.lineTo(cx + s * 0.22f, cy - s * 0.44f);
                iconPath.moveTo(cx + s * 0.48f, cy + s * 0.22f);
                iconPath.lineTo(cx - s * 0.48f, cy + s * 0.22f);
                iconPath.lineTo(cx - s * 0.22f, cy + s * 0.48f);
                c.drawPath(iconPath, iconPaint);
                break;
            }
            case 9: { // Cam Reset
                iconPath.moveTo(cx - s * 0.60f, cy);
                iconPath.quadTo(cx, cy - s * 0.52f, cx + s * 0.60f, cy);
                iconPath.quadTo(cx, cy + s * 0.52f, cx - s * 0.60f, cy);
                c.drawPath(iconPath, iconPaint);
                c.drawCircle(cx, cy, s * 0.20f, iconPaint);
                break;
            }
            case 14: { // Combo
                c.drawCircle(cx, cy, s * 0.42f, iconPaint);
                c.drawLine(cx - s * 0.55f, cy - s * 0.55f, cx + s * 0.55f, cy + s * 0.55f, iconPaint);
                c.drawLine(cx + s * 0.55f, cy - s * 0.55f, cx - s * 0.55f, cy + s * 0.55f, iconPaint);
                break;
            }
            default:
                break;
            }
        }

        @Override
        protected void onDraw(Canvas c) {
            for (int i = 0; i < btns.length; i++) {
                Btn b = btns[i];
                if (b.special == 5 && !showQuickCombo) continue;
                if (hidden && b.special != 3 && b.special != 4) continue;
                boolean sel = editMode && dragTarget == i;
                boolean aimHeld = (!editMode && !hidden) && (
                    (aimMode == 1 && ((i == 2 && aimLockKind == 1) || (i == 3 && aimLockKind == 2))) ||
                    (aimMode == 2 && slideAimPid != -1 && ((i == 2 && slideAimKind == 1) || (i == 3 && slideAimKind == 2)))
                );
                boolean active = b.pressed || aimHeld;
                boolean modernCircle = isModernCircle(i);
                int accent = aimHeld ? 0xFFFF7043 : (controlStyle == 1 ? modernAccent(i) : b.accent);
                int baseFill = active ? 175 : ((b.special == 3 || b.special == 4) && hidden ? 40 : (modernCircle ? 115 : 75));
                int baseStrk = active ? 245 : ((b.special == 3 || b.special == 4) && hidden ? 90 : (modernCircle ? 205 : 165));
                int aFill = (hidden && (b.special == 3 || b.special == 4)) ? 45 : scaledAlpha(baseFill);
                int aStrk = (hidden && (b.special == 3 || b.special == 4)) ? 110 : scaledAlpha(baseStrk);

                if (modernCircle) {
                    int coreR = active ? Color.red(accent) : 16;
                    int coreG = active ? Color.green(accent) : 20;
                    int coreB = active ? Color.blue(accent) : 32;
                    fill.setColor(Color.argb(aFill, coreR, coreG, coreB));
                    stroke.setColor(editMode ? (sel ? 0xFFFFD54F : 0xCC4FC3F7)
                        : Color.argb(aStrk, Color.red(accent), Color.green(accent), Color.blue(accent)));
                    stroke.setStrokeWidth((sel || aimHeld || i == 13) ? 4.8f : 3.2f);
                    c.drawCircle(b.cx, b.cy, b.rx, fill);
                    c.drawCircle(b.cx, b.cy, b.rx, stroke);

                    if (active || i == 13) {
                        stroke.setStrokeWidth(1.6f);
                        stroke.setColor(Color.argb(scaledAlpha(active ? 190 : 95), 255, 255, 255));
                        c.drawCircle(b.cx, b.cy, b.rx * 0.86f, stroke);
                    }

                    int icoCol = Color.argb(Math.min(255, aStrk + 35), 255, 255, 255);
                    drawModernIcon(c, i, b.cx, b.cy - b.rx * 0.14f, b.rx * 0.56f, icoCol);

                    String lbl = aimHeld ? "LOCKED" : modernLabel(i);
                    text.setColor(Color.argb(Math.min(255, aStrk + 30),
                        active ? 255 : Math.min(255, Color.red(accent) + 90),
                        active ? 255 : Math.min(255, Color.green(accent) + 90),
                        active ? 255 : Math.min(255, Color.blue(accent) + 90)));
                    text.setTextSize(b.rx * 0.30f);
                    c.drawText(lbl, b.cx, b.cy + b.rx * 0.64f, text);
                } else {
                    fill.setColor(Color.argb(aFill, Color.red(accent), Color.green(accent), Color.blue(accent)));
                    stroke.setColor(editMode ? (sel ? 0xFFFFD54F : 0xCC4FC3F7)
                        : Color.argb(aStrk, Color.red(accent), Color.green(accent), Color.blue(accent)));
                    stroke.setStrokeWidth((sel || aimHeld) ? 5f : 3f);
                    if (b.pill) {
                        rf.set(b.cx - b.rx, b.cy - b.ry, b.cx + b.rx, b.cy + b.ry);
                        c.drawRoundRect(rf, b.ry, b.ry, fill); c.drawRoundRect(rf, b.ry, b.ry, stroke);
                        text.setTextSize(b.ry * 0.86f);
                    } else {
                        c.drawCircle(b.cx, b.cy, b.rx, fill); c.drawCircle(b.cx, b.cy, b.rx, stroke);
                        text.setTextSize(b.special == 5 ? b.rx * 0.56f : b.rx * 0.95f);
                    }
                    text.setColor(Color.argb(Math.min(255, aStrk + 25), 255, 255, 255));
                    String lbl = (b.special == 3 && hidden) ? "PAD" : (aimHeld ? "LOCK" : (controlStyle == 1 ? modernLabel(i) : b.label));
                    c.drawText(lbl, b.cx, b.cy - (text.descent() + text.ascent()) * 0.5f, text);
                }
            }
            if (!hidden) {
                if (!dynamicLs || editMode) {
                    drawStick(c, lsX, lsY, lsR, lsValX, lsValY, controlStyle == 1 ? "MOVE" : "LS", editMode && dragTarget == -2);
                } else if (lsPid != -1) {
                    drawStick(c, dynLsX, dynLsY, lsR, lsValX, lsValY, controlStyle == 1 ? "MOVE" : "LS", false);
                }
                if (showRsStick()) {
                    drawStick(c, rsX, rsY, rsR, rsValX, rsValY, controlStyle == 1 ? "CAM" : "RS", editMode && dragTarget == -3);
                }
                drawDpad(c, editMode && dragTarget == -4);
            }
        }
    }
}

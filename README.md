# Devil May Cry 4 (Vanilla) Recomp — Android (ARM64 / Vulkan)

An unofficial **Android (`arm64-v8a` / Vulkan)** static recompilation port of ***Devil May Cry 4*** (2008 PC release, DirectX 9), built on top of the Win32 static recompilation toolchain from [NightSightProductions/RE1-Remake-Recomp](https://github.com/NightSightProductions/RE1-Remake-Recomp) / `Recomp-Framework`, `DMC4-SE-Recomp-Android`, and a mobile-tuned **DXVK 3.1.1** D3D9 backend.

Instead of emulating x86 at runtime, all 21,115 functions in the 32-bit Windows executable (`DevilMayCry4_DX9.exe`) are statically lifted to C, compiled natively for Android ARM64 (`libdmc4vanilla.so`), and bridged from Direct3D 9 to Vulkan via DXVK. Uses package ID `com.dmc4vanilla.android` so it installs side-by-side with the Special Edition port.

> **Disclaimer:** This is an unofficial community project and is not affiliated with or endorsed by Capcom. **You must supply your own legal copy of Devil May Cry 4 (2008, DX9):** no game executables, lifted game code (`gen/`), game assets (`nativePC/`), icons extracted from the exe (`local_res/`), or signing keys are included in this repository.

---

## Key Features

- **Native ARM64 Static Recompilation:**
  - 21,115 lifted x86 functions across 54 generated C units (`gen/*.c`).
  - `EFLAGS.ID` + CPUID leaf 4 support, Intel 3-byte `HINT_NOP` (`0F 18 [C0-FF]`) handling in `recomp_w32.py`.
  - 11 hot CRT/SSE2 libm hooks (`native.txt`, `framework/win32/runtime/crt.c`).
  - DirectSound8 → AAudio 48 kHz stereo software mixer (`framework/win32/runtime/dsound.c`).
  - Full `KERNEL32` + `USER32` shims (213/213 imports bound).
- **Direct3D 9 → Vulkan Bridge (`src/android/d3d9_bridge_android.cpp`):**
  - 32→64-bit D3D9 COM bridge targeting **DXVK 3.1.1** over Host WSI (`VK_KHR_android_surface`), including 3D volume `LockBox`/`UnlockBox`.
  - **64 KiB `mprotect` + `SIGSEGV` dirty-chunk tracker** for large `D3DLOCK_DISCARD` buffers.
  - **State & constant deduplication cache** to eliminate redundant D3D9 state submissions.
  - **Mobile TBDR & Thermal Tuning:**
    - Zero-spin `clock_nanosleep` FPS limiter (supports unlocked high refresh / 120–200+ FPS).
    - Work-only ADPF + LTPO frame-rate hints.
    - Cool mobile resolution presets (`360p`–`1080p`).
- **Startup Shader Pre-Compilation & Auto-Save Cache:**
  - Pre-compiles shaders from `dxvk/dmc4_shader_bank.bin` into `dxvk/vk_pipeline_cache.bin` on startup with a progress HUD and automatic cache save on `onPause`.
- **Mali-G57 / Dimensity & Older Adreno Compatibility (`patches/dxvk-vanilla-d3d9-mali.patch`):**
  - **Hardware BC1–5 → ASTC 4×4 + EAC transcoding** (including `ATI1`/`ATI2` stride fix and 3D volume BC transcoding) for GPUs without hardware BC texture support (`Mali-G57 MC2`, etc.).
  - **ARM Proprietary Vulkan feature profile:** Disables unsupported/buggy features (`storagePushConstant16/8`, `khrMaintenance5`, `extendedDynamicState3*`, `depthBiasControl*`, `attachmentFeedbackLoopLayout`, `depthBounds`, `shaderFloatControls2`, `shaderFloat16`, `graphicsPipelineLibrary`).
  - **Conservative SPIR-V + Flat Buffer Layouts + Exact Fragment I/O Matching.**
  - **IR-Level Specialization Constant Baking & Helper Inlining:** Bakes D3D9 `OpSpecConstant` values into IR before SPIR-V emission, folds constant-selector `OpSwitch` blocks, eliminates dead `isNull`/`isDepth`/`fetch4`/`fog`/`alphaTest`/`clipPlane` branches, and inlines single-block helper functions directly into `main()` to prevent SPIR-V compiler crashes on Mali-G57 drivers.
  - **Upgraded ARM64 Crash Telemetry (`framework/win32/runtime/rt32.c`):** Reports faulting thread name, `tid`, registers, `dladdr` library/offset/symbol, and last DXVK pipeline compile info (`dxvk_get_last_compile_info()`).

---

## Performance

- **Snapdragon 8s Gen 4 (Adreno 825):** Runs smoothly at **120+ FPS** with improved thermals.
- **MediaTek Dimensity 6020 (Mali-G57 MC2 49.1.0):** BC1–5 → ASTC/EAC transcoding and D3D9 SM3 IR spec-constant baking fixes implemented (device testing in progress).

---

## Repository Layout

| Path | Description |
| --- | --- |
| `src/android/d3d9_bridge_android.cpp` | 32→64-bit D3D9 COM bridge, BC→ASTC/EAC transcoder, dirty-chunk tracker, state cache, shader pre-compiler |
| `src/android/dmc4_entry.c` | Android `NativeActivity` entry point, signal handlers, JNI bridge, gamepad input |
| `src/android/android_platform.c` | Android platform shim (display modes, merged touch + physical XInput pad) |
| `src/android/bc_transcode.h` | Software BC1–5 fallback / ASTC+EAC transcode helpers |
| `android_pkg/` | Android manifest, resources, and `MainActivity.java` (UI, shader startup HUD, touch controls) |
| `framework/win32/runtime/` | Win32 / CRT / User32 / Kernel32 / DirectSound8 → AAudio / COM32 runtime shims |
| `patches/dxvk-android.patch` | Base DXVK 3.1.1 Android patch (Host WSI, `VK_SUBOPTIMAL_KHR`, pipeline cache, async compilation) |
| `patches/dxvk-vanilla-d3d9-mali.patch` | Vanilla D3D9 + Mali-G57 patch (BC→ASTC/EAC remap, Mali feature profile, IR spec-constant baking, switch folding, `dxvk_get_last_compile_info`) |
| `native.txt` | Native ARM64 CRT/SSE2 libm hook addresses for `recomp_w32.py` |
| `scripts/build_dmc4_vanilla_apk.sh` | Compiles lifted `gen/*.c`, Win32 runtime, Android bridge, Java/DEX, bundles DXVK `.so`s, and signs `DMC4VanillaRecomp-arm64.apk` |

---

## Setup & Building

### Prerequisites
- Linux / WSL2 with Python 3, `meson`, `ninja`, `javac`, and Android SDK/NDK (`ndk/27.2.12479018`, `build-tools/35.0.0`, `platforms/android-35`).
- DXVK 3.1.1 source in `framework/third_party/dxvk` with `patches/dxvk-android.patch` followed by `patches/dxvk-vanilla-d3d9-mali.patch` applied, built into `build/dxvk-android/`.
- Your legal DRM-free copy of `DevilMayCry4_DX9.exe` placed at `orig.exe`.

### Build Steps
```bash
# 1. Statically lift the executable into gen/
python3 framework/win32/tools/recomp_w32.py orig.exe gen --native native.txt

# 2. Build DXVK D3D9 library for Android ARM64
ninja -C build/dxvk-android src/d3d9/libdxvk_d3d9.so

# 3. Build and sign the ARM64 APK
bash scripts/build_dmc4_vanilla_apk.sh
```

### On Device
1. Install `DMC4VanillaRecomp-arm64.apk`.
2. Copy `DevilMayCry4_DX9.exe` and the `nativePC/` folder from your legal DMC4 install into a folder on your phone.
3. Grant **All Files Access**, select that folder in the app launcher, and play!

---

## Credits
- [NightSightProductions/RE1-Remake-Recomp](https://github.com/NightSightProductions/RE1-Remake-Recomp) & `Recomp-Framework` for the static recompilation toolchain and Win32 runtime base.
- [DXVK](https://github.com/doitsujin/dxvk) for Direct3D 9-to-Vulkan translation.

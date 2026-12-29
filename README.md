# switch-Muramasa

A native **Nintendo Switch (AArch64 / Horizon OS)** port of *Full Metal Daemon: Muramasa* (装甲恶鬼村正), built via **static x86-to-C11-to-ARM64 recompilation** combined with a **native C11/ARM64 script execution layer**, multi-core asset preloading/caching, native NEON/GPU compositing, and native Switch audio/input backends.

> **Legal Notice:** This repository contains **zero** copyrighted game assets, scripts, executables, fonts, audio, images, or save files. You must legally own the original PC release of *Full Metal Daemon: Muramasa* and supply your own game data files on your Switch SD card.

---

## 1. Technical Architecture & Implementation Principles

Rather than running an x86 dynamic binary translator (JIT) or interpreter on the Switch, this port compiles the entire binary ahead-of-time into **native AArch64 machine code** and progressively replaces the hottest engine and script subsystems with pure C11/ARM64/NEON/GPU implementations while preserving original game semantics, script ordering, save format, audio/video timing, and visual fidelity.

```text
  Original PC Assets (User-Supplied on sdmc:/muramasa/)
   ├── nss.npa / cg*.npa / sound*.npa / voice*.npa / system.npa / font.ttf
   ▼
 ┌─────────────────────────────────────────────────────────────────────────┐
 │                    Nintendo Switch (AArch64 / libnx)                    │
 │                                                                         │
 │  Core 0 (Guest & Native Script Runtime)                                 │
 │   ├─ Native C11 Script Tokenizer (0x472E50: 100% native)                │
 │   ├─ Native C11 Script Evaluator (t39_fast_eval + literal/tex fastpath) │
 │   │   └─ 99.95% of script evaluations execute natively in ARM64 C11     │
 │   ├─ Native Variable & Object-Tree Lookup Accelerators (0x462600/44C6F0)│
 │   ├─ Original Engine Interfaces (static-recompiled C → ARM64)           │
 │   │   └─ Object tree, animations, scene state, saves, waits, input      │
 │   └─ Native C 3×3 Box Blur & NEON Blitters                              │
 │                                                                         │
 │  Core 1 (Presenter + I/O & Image Acceleration)                          │
 │   ├─ GPU-Resident Compositing & Linear/FSR1 Presentation (deko3d)       │
 │   ├─ 256 MiB Whole-Entry NPA RAM Cache & Idle Preloader (T27)           │
 │   └─ 64 MiB Decoded-BGRA LRU Image Cache (stb_image)                    │
 │                                                                         │
 │  Core 2 (Audio Thread)                                                  │
 │   └─ 48 kHz Real-Time Audio Mixer & stb_vorbis OGG Decoder (audren)     │
 └─────────────────────────────────────────────────────────────────────────┘
```

### 1.1 Static x86 → C11 → ARM64 Recompilation & TLS Guard
- The original Win32 x86 executable is statically lifted ahead-of-time into C11 (`generated/startup_lifted.c`) and compiled with **devkitA64 (`aarch64-none-elf-gcc`)** into a standard Horizon OS `.nro` homebrew executable.
- Guest CPU state (`B04CpuState`) is pinned in Thread-Local Storage (TLS) with a build-time ELF verifier (`b04_check_tls_guard.py`) confirming `g_b04_cpu` placement and guard integrity (`TLSGUARD ok=1`) on every build.
- Win32 API calls (threading, events/mutexes, file I/O, DirectDraw/DirectSound/DirectInput, timers) are implemented directly against `libnx` primitives in `b04_probe.c` and `host/switch_main.c`.

### 1.2 Native ARM64 Script Execution Layer (`host/script_vm/`)
The Nitroplus NSS scripting engine was historically one of the heaviest CPU consumers when executed through lifted register-machine C code. To eliminate x86-lifted script overhead without altering story semantics:
- **100% Native Tokenizer (`0x472E50`)**: All script tokenization runs natively in pure C11 (`old_tokenize_472E50 = 0`).
- **Fail-Closed Pure C11 Expression Evaluator (`t39_fast_eval.{h,c}`)**:
  - Zero-heap, thread-safe parser and evaluator supporting arithmetic, comparisons, short-circuit boolean logic, string concatenation, CP932/GBK multibyte variable identifiers, mixed-type coercions matching `0x00439170`, indexed array reads (`#arr[i][j]`), and staged fail-closed indexed lvalue assignments (`#arr[i] = ...`).
  - Explicit `FOUND / MISSING / ERROR` read-only lookup contract: missing variables yield exact original engine defaults without allocating guest records during reads, while any unproven construct fails closed with **zero partial writes**.
- **Direct Native Engine-Interface Dispatch (`t39_ar52_dispatch.{h,c}`, `t39_real_bridge.inc`)**:
  - Pure and read-only builtins (`Strstr`, `Count`, `VariableValue`, `ExistSave`, `Random`, `Time`, `PassageTime`, `ModuleFileName`) and stateful engine constructors/commands (`Array`, `AssocArray`, `Conquest`) dispatch directly to the original engine's variable tables, save probes (`0x0046E650`), and object interfaces.
  - Direct native literal fast-path at `0x47B0B0` (`B04_AR50_LITERAL_NATIVE`) and texture-load flag update at `0x462B42` (`B04_AR52_TEXLOAD_NATIVE`) bypass the lifted evaluator completely while preserving exact caller ABI and memory layout.
- **Native Lookup Accelerators (`t39_native_lookup.{h,c}`, `t39_native_objpath.{h,c}`, `t39_var_cache.{h,c}`)**:
  - Direct C11 table/tree traversal for `0x00462600` (variable records) and `0x0044C6F0` (object tree paths including `@` prefixes and `*` wildcards) with live-verified per-thread caching.

### 1.3 Multi-Core Asset Preloading, Image Caching & Graphics Pipeline
- **Whole-Entry NPA RAM Preloader (`host/t27_npa_cache.inc`)**:
  - Small archives (`<= 16 MiB`, e.g., `nss.npa`, `system.npa`) are cached in RAM; large archives (`cg*.npa`, `voice*.npa`, `sound*.npa`) use a bounded **256 MiB** exact-entry RAM cache preloaded asynchronously on **Core 1** from an ordered manifest. On-demand chunking was explicitly disabled after benchmarking showed Horizon FS IPC per-call latency caused regressions on cold reads.
- **Decoded BGRA Image LRU Cache (`host/t27_img_prefetch.{h,c}`)**:
  - Bounded **64 MiB** FNV-1a-keyed decoded BGRA8888 cache sitting in front of `stb_image`, eliminating redundant PNG/JPEG decodes during repeated dialogue portraits, UI updates, and battle scenes.
- **GPU Compositing & Native Blit/Blur (`host/gpu/`, `host/t04s_prof.inc`)**:
  - `deko3d`-based GPU-resident compositing and 1024×576 → 1280×720 presentation (`B04_GPU=1`), paired with a native C 3×3 box-blur (`0x465B10`, cutting single-call cost from ~2,223 ms lifted to ~70 ms native) and ARM64 NEON blitters.
- **Audio & Input**:
  - Dedicated **Core 2** 48 kHz audio mixer (`audren`) with `stb_vorbis` OGG decoding and zero-underrun buffering.
  - Native Switch touchscreen, Joy-Con/Pro Controller analog cursor, and D-pad menu-snapping support.

---

## 2. Verified Performance & Current Bottlenecks

All metrics below are measured on **Ryubing (Headless Vulkan, `--audio-volume 0`, isolated clean save)** running the full automated opening route from boot through title screen and dialogue milestones `text0010` → `text0080` (`1,608 / 1,608` glyphs, `0` audio underruns).

### 2.1 Script Execution Offload Progress (AR49 Baseline → Current AR54 Native)

| Metric | Baseline (`ar49run2`) | Current Native (`ar50run58`) | Change |
|---|---:|---:|---|
| Legacy x86-lifted `0x438820` calls (total) | 22,618 | **30** | **-99.87%** (`99.954%` of 65,155 evals native) |
| Background worker `tid=4` legacy `0x438820 / 438D10 / 439170` | 20,393 / 23,236 / 26,746 | **0 / 0 / 0** | **100.00% native ARM64** |
| Literal site `0x47B0B0` legacy calls | 10,566 | **0** (`10,977` native commits) | **-100.00%** |
| Texture-load site `0x462B42` legacy calls | 7 | **0** | **-100.00%** |
| Dialogue FPS (`text0010 → text0080`) | 51.31 avg / **33 min** | **53.26 avg / 41 min** | **+8 FPS minimum** |
| Full-route FPS (`first_submit → text0080`) | 45.72 avg / 3,764 ms max gap | **48.12 avg / 3,039 ms max gap** | **-725 ms worst stall** |
| Audio underruns / append errors | 0 / 0 | **0 / 0** | Clean |
| Rendered dialogue glyphs (`text0010 → text0080`) | 1,608 | **1,608** | Exact match |

### 2.2 Known Remaining Bottlenecks & Open Work
1. **Opening Cold Scene-Loading Gate Stalls (`1.5–3.0 s`)**:
   - While active gameplay dialogue (`text0010 → text0080`) runs smoothly at **53.26 FPS average / 41 FPS 1-second rolling minimum**, three cold scene-transition windows during the initial boot/opening still close the engine render gate for `1.5–3.0 s` (causing full-route rolling 1s minimum FPS to report `0` during those loading screens).
   - Attribution shows these stalls are dominated by: (a) cold first-time PNG/JPEG decodes (~400 ms), (b) one-time horizontal-text script rewriting & config parsing (`0x473280`), and (c) original game loading-screen `Sleep`/synchronization waits inside `0x46F150`.
2. **Remaining 30 Edge-Case Evaluator Fallbacks**:
   - Out of `65,155` script evaluations in the `text0080` route, `30` still fall back fail-closed to lifted `0x438820`: `LockVideo` (10), oversized/nested `Array` >16 args (7), `ImageVertical` (4), `ImageHorizon` (1), `AssocArray` (1), `Conquest` (1), `host` (4), and `range` (2).
3. **Top-Level NSS Control-Flow Compilation Across All 913 Scripts**:
   - While expression evaluation (`0x438820`) and tokenization (`0x472E50`) are 99.95%–100% native ARM64, the **top-level script control-flow loop** (`0x473C60` / `0x4786F0` / `0x473280`) still executes through the static-recompiled C shell. An offline audit of all **913 NSS files** (`17.04 MiB`, `489,270` lines, `139,284` calls) shows `912/913` files are structurally indexed, with cross-unit symbol binding and full offline bytecode lowering remaining as the next major milestone.
4. **Nintendo Switch Real Hardware (NS1) Verification**:
   - Earlier milestones ran on physical Nintendo Switch hardware, but the latest AR54 native script executor build (`ar50run58`) has so far been verified on **Win64 host** and **Ryubing (Vulkan)** only; full-route NS1 real-hardware verification and save/load/restart soak testing remain pending.

---

## 3. Installation & Deployment Guide (Nintendo Switch)

### 3.1 Prerequisites
- A modded Nintendo Switch running Atmosphere / Homebrew Launcher (`hbmenu`).
- A legally owned PC copy of *Full Metal Daemon: Muramasa* (Chinese/Japanese PC release).
- Built `b04-postinit.nro` binary (see Section 4 to build from source).

### 3.2 SD Card Directory Layout
Copy the built `.nro` into `/switch/` and place your original PC game assets into `sdmc:/muramasa/`:

```text
sdmc:/
├── switch/
│   └── muramasa/
│       └── b04-postinit.nro
└── muramasa/
    ├── Muramasa_chs.exe       # Original PC executable (read-only data reference)
    ├── font.ttf               # TrueType font for horizontal text rendering
    ├── cg.npa                 # Original PC game archive
    ├── cg2.npa                # Original PC game archive
    ├── nss.npa                # Original PC script archive
    ├── sound.npa              # Original PC audio archive
    ├── sound2.npa             # Original PC audio archive
    ├── system.npa             # Original PC UI/system archive
    ├── voice.npa              # Original PC voice archive
    ├── voice2.npa             # Original PC voice archive
    ├── savedata/              # Created automatically for game saves
    └── (optional feature toggle files below)
```

### 3.3 Recommended Opt-In Configuration Files (`sdmc:/muramasa/`)
All performance accelerations are opt-in and fail-closed. Create plain UTF-8 text files (no BOM) in `sdmc:/muramasa/` with the following contents:

| File | Value | Effect |
|---|---|---|
| `b04-present.txt` | `gpu_linear` | Enables hardware-accelerated `deko3d` 720p presentation (`~209–417 µs/frame` on real NS1) |
| `b04-t39-fast-eval.txt` | `1` | Enables native ARM64 script evaluator & lookup accelerators |
| `b04-t04s.txt` | `native` | Enables native C 3×3 box-blur (`0x465B10`) |
| `b04-t27-npa-ram.txt` | `1` | Enables 16 MiB small-archive RAM cache + 256 MiB NPA entry cache |
| `b04-t27-img-cache.txt` | `1` | Enables 64 MiB decoded-BGRA image LRU cache |
| `b04-d2v3.txt` | `auto` | Enables native NEON D2 compositing |
| `b04-t15.txt` | `off` | **Real NS1 hardware note**: keep `off` on Tegra X1 hardware (see below); `resident` is currently Ryubing-only |
| `b04-t15-fx.txt` | `off` | Keep `off` on real NS1 hardware alongside `b04-t15.txt` |

> **Real NS1 Hardware Note (`M9 queue failure` / `b04-gpu-safe.txt`)**:
> On real Tegra X1 Maxwell hardware, enabling `b04-t15.txt = resident` + `b04-t15-fx.txt = on` can flush >1 GiB during the opening CG and push the `deko3d` queue into an error state (`M9 queue failure, cpu on restart`), which creates `sdmc:/muramasa/b04-gpu-safe.txt` and forces CPU safe mode on subsequent launches. Keep `b04-t15.txt = off` and `b04-t15-fx.txt = off` while using `b04-present.txt = gpu_linear`, and delete `sdmc:/muramasa/b04-gpu-safe.txt` if it was created by an earlier run.

### 3.4 Custom Graphical Boot Loading Screen
During the initial asset & script load, `switch_main.c` automatically renders a `1280×720` graphical splash screen with an animated segmented progress bar and frees the decoded buffer the moment the game takes over the framebuffer:
- **Runtime SD card splash (no rebuild required)**: place any `1280×720` JPEG at `sdmc:/muramasa/boot_splash.jpg`.
- **Compile-time embedded splash**: convert your artwork via `host/packaging/make_splash_header.py` into `boot_splash_jpg.h` and build with `-DB04_EMBED_BOOT_SPLASH=1`.

### 3.5 Switch Controls
- **Touchscreen**: Direct tap to click UI buttons or advance dialogue.
- **Left Analog Stick**: Virtual mouse cursor movement.
- **D-Pad**: Snaps cursor directly between main menu / dialogue choices.
- **A Button**: Confirm / Left-click / Advance text.
- **B Button**: Cancel / Right-click / Open backlog or menu.
- **+ (Plus)**: Cleanly flush logs and exit to HOME / Homebrew Menu.

---

## 4. Building from Source & Packaging HOME Menu NSP

### 4.1 Nintendo Switch (`.nro`)
Requires **devkitPro (`devkitA64`, `libnx`, `deko3d`, `switch-tools`)** and Python 3.12+.

```bat
cd work\planb-recomp\round02-breakthrough
set B04_GPU=1
host\build-nro.cmd
```

Output:
- `build-switch\b04-postinit.elf` and `build-switch\b04-postinit.nro`
- `logs\nro-tlsguard.txt` (verify `ok=1` before deploying to Switch!)

### 4.2 Extracting the Original Game Icon & Building a Standalone HOME Menu `.nsp`
Launching via Applet Mode (Album) restricts available RAM. Rather than holding **R** over another game for Title Takeover every time, you can package the compiled `muramasa.elf` directly into a standalone, full-memory Switch HOME Menu **`.nsp`** (`Title ID: 0100B04000540000`, `pool_partition: 0`, 39-bit address space, 1 MiB main thread stack).

All helper scripts live in `work/planb-recomp/round02-breakthrough/host/packaging/`:

1. **Extract a `256×256` Switch JPEG icon from your legally owned `Muramasa_chs.exe`**:
   ```bash
   python work/planb-recomp/round02-breakthrough/host/packaging/extract_icon.py \
       --exe path/to/Muramasa_chs.exe \
       --out muramasa_icon.jpg
   ```
2. **(Optional) Generate a `1280×720` boot splash JPEG / C header**:
   ```bash
   python work/planb-recomp/round02-breakthrough/host/packaging/make_splash_header.py \
       --input path/to/splash_art.jpg \
       --jpg-out boot_splash.jpg \
       --header-out boot_splash_jpg.h
   ```
3. **Compile `hacBrewPack`** (open-source Switch NCA/NSP packager, e.g. `https://github.com/rlaphoenix/hacBrewPack`):
   ```bash
   git clone --depth 1 https://github.com/rlaphoenix/hacBrewPack.git
   cd hacBrewPack
   gcc -O2 -I. -Imbedtls/include *.c mbedtls/library/*.c -lws2_32 -o hacbrewpack.exe   # Windows MSYS2/MinGW
   # (On Linux/macOS omit -lws2_32)
   ```
4. **Build the standalone HOME Menu `.nsp`** using your own console's dumped `prod.keys`:
   ```bash
   python work/planb-recomp/round02-breakthrough/host/packaging/build_nsp.py \
       --elf path/to/muramasa.elf \
       --icon muramasa_icon.jpg \
       --keys path/to/prod.keys \
       --devkitpro /opt/devkitpro \
       --hacbrewpack path/to/hacbrewpack \
       --out Muramasa_AR54.nsp
   ```
   - `build_nsp.py` runs `elf2nso` → `npdmtool` (using `muramasa_npdm.json` with `allow_debug: true, force_debug: false`) → `nacptool` (patching UTF-8 display title `装甲恶鬼村正`) → `hacBrewPack` (automatically filtering non-32-hex 22.x keys into a temporary file that is deleted immediately after packing).
5. **Install on Switch**:
   - Open **DBI** → **Run MTP Responder** and copy `Muramasa_AR54.nsp` directly into **`5: SD Card install`**, or install `SD:/Muramasa_AR54.nsp` via DBI / Awoo / Sphaira.
   - Return to the Switch HOME Menu and launch **`装甲恶鬼村正`** directly in full-memory Application mode.

### 4.3 Windows x64 Verification Host (`.exe`)
Requires **Visual Studio 2022 Build Tools (x64)** for offline bit-exact differential verification and unit tests.

```bat
cd work\planb-recomp\round02-breakthrough
host\build-windows-x64.cmd
```

### 4.4 Running Standalone Native Script VM Unit Tests
```bat
cl /nologo /std:c11 /W4 /WX /O2 ^
   /Iwork\planb-recomp\round02-breakthrough\host\script_vm\runtime ^
   work\planb-recomp\round02-breakthrough\host\script_vm\runtime\t39_fast_eval.c ^
   work\planb-recomp\round02-breakthrough\host\script_vm\runtime\test_t39_fast_eval.c ^
   /Fe:test_t39_fast_eval.exe && test_t39_fast_eval.exe
```

---

## 5. Third-Party Libraries
See [THIRD_PARTY.md](THIRD_PARTY.md) for license notices covering `devkitPro`/`libnx`, `deko3d`, `stb_image`, `stb_truetype`, `stb_vorbis`, `zlib`, and AMD FidelityFX FSR1.

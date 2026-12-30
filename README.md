# switch-Muramasa

**Full Metal Daemon: Muramasa (装甲悪鬼村正 / 装甲恶鬼村正) on Nintendo Switch**

[English](README.md) | [简体中文](README.zh-CN.md) | [Technical architecture & benchmarks](TECHNICAL.md)

![Platform](https://img.shields.io/badge/Platform-Nintendo%20Switch-E60012)
![Architecture](https://img.shields.io/badge/Architecture-AArch64-2563EB)
![Method](https://img.shields.io/badge/Method-Static%20Recompilation-amber)
![Status](https://img.shields.io/badge/Status-Experimental-orange)

![Concept artwork: Full Metal Daemon Muramasa on a first-generation Nintendo Switch](docs/media/muramasa-switch-concept.jpg)

*AI-generated concept illustration of the intended handheld experience. Not an actual in-game screenshot or hardware test result.*

> **To the best of our knowledge, as of December 30, 2026, this may be the world's first publicly documented, title-specific native Nintendo Switch homebrew port of Full Metal Daemon: Muramasa based on static recompilation.**

Bring Nitroplus's 2009 PC visual novel to the original Nintendo Switch through ahead-of-time x86 → C11 → ARM64 recompilation, with native Switch graphics, audio and input. This is not a PC emulator running on the console, a cloud-streaming client, or an official Nintendo/Nitroplus release.

The goal is to preserve the original game's narrative, presentation and behavior while making the experience practical on portable hardware. This is an experimental community project, not a completed commercial port.

## Project highlights

- **Native AArch64 executable:** lifted x86 code is compiled ahead of time into a libnx homebrew NRO. No runtime x86 JIT is required by this approach.
- **Native script hot paths:** C11 tokenizer, expression evaluator and variable/object lookup, with conservative fallback to the statically recompiled engine when necessary.
- **Switch-specific rendering:** deko3d GPU presentation, NEON blitters, native blur and 720p output from the original 1024×576 canvas.
- **Multi-core loading:** bounded NPA archive and decoded-image caches to reduce repeated I/O and image decoding.
- **Native controls and audio:** touchscreen, Joy-Con / Pro Controller support and a dedicated audren mixer.
- **Bring your own game data:** this repository is intended to distribute port source, not the original game installation.

### Current status

The repo's AR54 benchmark (ar50run58) reports the following on **Ryubing headless Vulkan**, using a clean isolated save and the automated opening route through dialogue milestone `text0080`:

| Measurement | Reported result |
| --- | ---: |
| Native expression evaluations on this route | 65,125 / 65,155 (99.954%) |
| Dialogue FPS, average / 1-second rolling minimum | 53.26 / 41 |
| Full opening-route FPS average | 48.12 |
| Dialogue glyphs matching the reference | 1,608 / 1,608 |
| Audio underruns during the run | 0 |

Earlier milestones ran on original Switch hardware (NS1); the latest benchmarked AR54 build was verified on a Win64 host and Ryubing. Full-route NS1 testing, save/load/restart soak testing, all story routes and compatibility with other PC editions remain unfinished. Cold opening transitions can still take roughly 1.5–3 seconds. **Do not treat the emulator numbers as physical-console FPS.** See [technical details and limitations](TECHNICAL.md).

## Installation guide

### 1. Requirements

- A Nintendo Switch that already runs Atmosphère and the Homebrew Menu (hbmenu). This guide assumes an existing homebrew environment and does not cover modifying the console.
- A legally obtained, compatible PC installation of Full Metal Daemon: Muramasa. The current layout and executable name are based on the Chinese PC target (`Muramasa_chs.exe`); matching Japanese data may require validation. The English/GOG edition and other builds are not asserted compatible.
- SD-card space for the original data and saves; back up existing saves before testing.
- The port's `b04-postinit.nro`, built as described below.

**Download status:** as of this documentation update, GitHub [Releases](https://github.com/awangs1986/switch-Muramasa/releases) contains no published prebuilt NRO/NSP package. Build the source yourself, or use a matching build provided by the project maintainer when available. The source ZIP is not an installable NRO.

### 2. Build the NRO (Windows)

Install [devkitPro](https://github.com/devkitPro/installer) with the Nintendo Switch development toolchain (devkitA64, libnx, Switch tools, deko3d and [UAM](https://github.com/devkitPro/uam)), Git and Python 3.12 or newer. Confirm the following exist under your devkitPro root: `devkitA64/bin/aarch64-none-elf-gcc.exe`, `tools/bin/nacptool.exe`, `tools/bin/elf2nro.exe`, `tools/bin/uam.exe`, `libnx`, and the Switch portlibs headers/libraries.

Use Windows Command Prompt (cmd.exe), with the repository and toolchain in paths without spaces:

```bat
git clone https://github.com/awangs1986/switch-Muramasa.git
cd switch-Muramasa\work\planb-recomp\round02-breakthrough
notepad host\build-nro.cmd
```

The current batch script contains a developer-specific `DK` path. Change that line to your actual devkitPro directory, for example:

```bat
set "DK=C:\devkitPro"
```

Save the script locally, then run:

```bat
set B04_GPU=1
host\build-nro.cmd
```

Expected outputs are `build-switch\b04-postinit.nro` and `build-switch\b04-postinit.elf`. Check `logs\nro-compile-link.log` if compilation fails; verify `logs\nro-tlsguard.txt` reports `ok=1` (not `TLSGUARD_SKIPPED`). The GPU build uses UAM; FSR1 headers are optional for the basic GPU-linear build. The repo includes the lifted C source; this command compiles it rather than lifting a new PC executable.

The Windows script's inputs were checked against the public source tree, but this documentation update did not perform a fresh build or NS1 hardware test. Linux/macOS build scripts are not currently supplied.

### 3. Copy the original game files to the SD card

Install/copy your own compatible PC version first. **Copy, do not extract, the original NPA archives.** Keep original archive names and matching versions together. On the SD card, create a separate port directory and data directory:

```text
SD card root (sdmc:/)
├── switch/
│   └── muramasa/
│       └── b04-postinit.nro
└── muramasa/
    ├── Muramasa_chs.exe
    ├── font.ttf
    ├── cg.npa
    ├── cg2.npa
    ├── nss.npa
    ├── sound.npa
    ├── sound2.npa
    ├── system.npa
    ├── voice.npa
    ├── voice2.npa
    └── savedata/                     # Created by the program if absent
```

Use a legally available TrueType font covering the game's characters for `font.ttf`; no font is shipped here. The file names above are the documented target layout, not a guarantee for every PC edition. Keep all applicable original archives, not just a subset; do not rename unrelated executables to force compatibility. The host can search `/switch/muramasa/` for NPA data if the default directory has none, but prefer the above layout because configuration files use `/muramasa/`.

### 4. Set up the recommended performance profile

Create these plain UTF-8 text files (without BOM, one value per file) in `SD:/muramasa/`, alongside the archives. Make sure Windows has not added a second `.txt` extension.

| File name | Contents | Purpose |
| --- | --- | --- |
| `b04-present.txt` | `gpu_linear` | GPU-accelerated presentation |
| `b04-t39-fast-eval.txt` | `1` | Native script evaluator and lookup acceleration |
| `b04-t04s.txt` | `native` | Native box blur |
| `b04-t27-npa-ram.txt` | `1` | Bounded NPA archive RAM cache |
| `b04-t27-img-cache.txt` | `1` | Decoded image cache |
| `b04-d2v3.txt` | `auto` | Native NEON compositing |
| `b04-t15.txt` | `off` | Keep resident effects off on real NS1 hardware |
| `b04-t15-fx.txt` | `off` | Keep resident effects off on real NS1 hardware |

**Real hardware warning:** the experimental `resident` + effects-on combination was associated with a deko3d queue failure (`M9 queue failure`) on Tegra X1. Do not enable it on physical NS1. If a previous failed run created `b04-gpu-safe.txt`, retain safe mode while investigating; after disabling those effects, removing that marker permits retrying the GPU path. Back up saves first. Start with default/safe presentation if problems persist.

### 5. Launch and play

1. Insert the SD card and open hbmenu in **full-memory Application mode** via the existing homebrew environment (title takeover, rather than Album's restricted applet mode).
2. Browse to `muramasa/b04-postinit.nro` and start it.
3. Verify the title screen appears, advance through the opening dialogue, check sound and input, then try a new save and reload. Keep originals backed up during testing.

| Control | Action |
| --- | --- |
| Touchscreen | Tap to click / advance |
| Left stick | Move virtual pointer |
| D-pad | Navigate menus / snap between choices |
| A / + | Confirm or advance (A clicks when pointer is visible) |
| B | Right-click menu / cancel |
| X / − | Escape / system menu |
| Y / right-stick click | Hide or show text |
| L / ZL | Backlog |
| R / ZR | Skip while held |

For exit, use the game's supported quit/menu behavior or the homebrew environment after saving. The Plus button is **confirm/advance**, not an exit shortcut.

### 6. Optional: HOME Menu NSP packaging (advanced)

The NRO is the simplest install path. If you prefer a standalone HOME Menu application, the repository includes a **local** packaging helper, [host/packaging/build_nsp.py](work/planb-recomp/round02-breakthrough/host/packaging/build_nsp.py). It requires a compiled AArch64 ELF, a 256×256 JPEG icon you have permission to use, the devkitPro tools, [hacBrewPack](https://github.com/rlaphoenix/hacBrewPack), and your own console's key file. Keep keys strictly local; never upload them or share them in issues. No keys or packaged commercial game are supplied here.

From the `round02-breakthrough` directory in Windows Command Prompt (adjust example paths to your own local files):

```bat
python host\packaging\build_nsp.py ^
  --elf build-switch\b04-postinit.elf ^
  --icon C:\local\muramasa_icon.jpg ^
  --keys C:\local\prod.keys ^
  --devkitpro C:\devkitPro ^
  --hacbrewpack C:\local\hacbrewpack.exe ^
  --out build-switch\Muramasa_AR54.nsp
```

The helper packages the homebrew executable with its own application metadata. Install only your locally built package using the existing homebrew installation workflow on your own console. The same SD-card data layout still applies. This alternative was not freshly verified by this documentation update and is optional.

### 7. Troubleshooting

| Symptom | First check |
| --- | --- |
| NRO missing in hbmenu | Check `/switch/muramasa/b04-postinit.nro` and that it is a compiled NRO, not the downloaded source ZIP. |
| Boot/title does not appear | Match the documented PC edition, archive names and data root; run in Application mode. |
| Incorrect/blank glyphs | Use a readable TrueType font covering Chinese/Japanese as appropriate. |
| Lag during first loading | The opening has known cold-loading stalls; keep resident GPU effects disabled. |
| GPU queue error or black screen | Keep the safe marker, turn off resident effects, and test the default CPU path before retrying GPU. |
| Build failure | Check the hard-coded DK path, whitespace in paths, UAM, libnx and the compiler log. |

When reporting problems, include the commit/build ID, console model and firmware, PC edition (not game files), reproduction steps, the location or milestone, relevant diagnostic logs with private paths/identifiers removed, and configuration marker values. Never share copyrighted game archives, executables, saves or keys in issues.

### Custom loading screen

Place your own 1280×720 JPEG at `sdmc:/muramasa/boot_splash.jpg` to use it without rebuilding. The [optional splash tool](work/planb-recomp/round02-breakthrough/host/packaging/make_splash_header.py) can generate a C header; embedding also requires the appropriate build define `B04_EMBED_BOOT_SPLASH=1`.

## Credits, scope and rights

Original work: Nitroplus ([official PC game information](https://www.nitroplus.co.jp/game/18-muramasa/)). Nintendo Switch is a trademark of Nintendo. This is an independent, unofficial compatibility/porting project; neither company endorses it.

The first-port statement is carefully scoped to a public, title-specific native static-recompilation homebrew port, not to private experiments, PC emulation, Android engine projects, or merely a database platform listing. The original developer's published product information describes a Windows PC title; existing projects such as [NitroSharp](https://github.com/CommitteeOfZero/nitrosharp) and [ShinkiEMU](https://project-shinkirou.github.io/) are relevant engine/compatibility work, but their public documentation does not establish an earlier equivalent title-specific Switch static-recompilation port. No earlier verifiable equivalent was identified in the available public sources as of the date above. If you know an earlier comparable project, please open an issue with a primary source.

The original game and associated assets, music, scripts and fonts remain the property of their rights holders. Supply only your own lawfully acquired game data and respect applicable licenses. The project does not provide original PC installers, game archives or console keys. See [THIRD_PARTY.md](THIRD_PARTY.md) for third-party license notices; this repository has no top-level license grant at the time of this edit, so do not infer redistribution rights from public source availability.

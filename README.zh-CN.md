# switch-Muramasa

**《装甲恶鬼村正》（装甲悪鬼村正 / Full Metal Daemon: Muramasa）Nintendo Switch 原生移植项目**

[English](README.md) | [简体中文](README.zh-CN.md) | [技术架构与性能测试（英文）](TECHNICAL.md)

![Platform](https://img.shields.io/badge/Platform-Nintendo%20Switch-E60012)
![Architecture](https://img.shields.io/badge/Architecture-AArch64-2563EB)
![Method](https://img.shields.io/badge/Method-Static%20Recompilation-amber)
![Status](https://img.shields.io/badge/Status-Experimental-orange)

![《装甲恶鬼村正》在初代 Nintendo Switch 上运行的概念效果图](docs/media/muramasa-switch-concept.jpg)

*AI 生成的掌机运行概念效果图，并非游戏实机截图或真机测试凭证。*

> **据目前公开资料所知，截至 2026 年 12 月 30 日，本项目很可能是全球首个公开记录、针对《装甲恶鬼村正》本篇、基于静态重编译的 Nintendo Switch 原生 Homebrew 移植版本。**

将 Nitroplus 于 2009 年推出的经典 PC 视觉小说带到初代 Nintendo Switch。本项目采用 x86 → C11 → ARM64 静态重编译技术，结合原生图形、音频及输入后端，在 Switch 上运行游戏引擎。

这不是在 Switch 上运行 PC 模拟器，也不是云游戏串流或官方发行版本。项目目标是在保留原作剧情、画面表现和行为的前提下，让游戏适合掌机游玩。目前仍处于实验性开发阶段，尚未完成全流程验收。

## 项目特色

- **原生 ARM64 程序**：将提升后的 x86 代码提前编译为 AArch64 机器码，以 libnx Homebrew NRO 形式运行，无须在主机上执行 x86 JIT。
- **脚本执行原生加速**：C11 分词器、表达式求值和变量/对象查询；遇到无法保证正确性的路径，保守回退到静态重编译后的原引擎。
- **为 Switch 优化的图形管线**：deko3d GPU 显示、NEON 位图操作、原生模糊处理，将原版 1024×576 画面输出至 720p。
- **多核资源加载**：有限容量的 NPA 归档缓存与解码图像缓存，减少重复读取和解码。
- **原生音频与控制**：独立 audren 音频混音线程，支持触摸屏、Joy-Con、Pro 手柄。
- **自备正版游戏资料**：仓库旨在提供移植源码，不提供原版游戏安装包。

### 当前运行情况

项目原有 AR54 测试记录（ar50run58）采用 **Ryubing 无头 Vulkan 模式**，独立干净存档，从启动、标题界面自动推进至 `text0080` 对话里程碑：

| 指标 | 已记录结果 |
| --- | ---: |
| 测试路线原生表达式求值 | 65,125 / 65,155（99.954%） |
| 对话平均 FPS / 1 秒滚动最低 FPS | 53.26 / 41 |
| 完整开场路线平均 FPS | 48.12 |
| 与参考结果一致的对话字形 | 1,608 / 1,608 |
| 本次运行音频欠载次数 | 0 |

早期里程碑曾在初代 Switch（NS1）真机运行；上表对应的 AR54 尚只完成 Win64 验证主机与 Ryubing 验证。最新版本的真机完整路线、存档/读档/重启长时间测试、全剧情路线及其他 PC 发行版本的兼容性仍待完成。开场首次加载仍可能存在约 1.5–3 秒停顿。**请勿将模拟器的 FPS 当作 Switch 真机帧率。** 详细数据及剩余瓶颈见[技术文档](TECHNICAL.md)。

## 详细安装教程

### 第一步：准备工作

1. 一台已具备 Atmosphère 和 Homebrew Menu（hbmenu）运行环境的 Nintendo Switch。本教程只介绍安装移植程序，不涉及改造主机。
2. 合法取得且兼容的《装甲恶鬼村正》PC 游戏。当前文档及文件名以中文 PC 目标（`Muramasa_chs.exe`）为基础；日文版需要确认对应数据是否兼容，暂不保证英文/GOG 版或其他版本可直接运行。
3. 有足够存放游戏数据和存档的 SD 卡；测试之前请备份已有存档。
4. 本项目编译出的 `b04-postinit.nro`。

**目前下载状态：** 截至本次文档更新，仓库 [Releases](https://github.com/awangs1986/switch-Muramasa/releases) 尚无预编译 NRO/NSP 发布包。请先自行编译，或在维护者提供与源码匹配的构建产物后使用。GitHub 的源码 ZIP 不是可直接安装的 NRO。

### 第二步：自行编译 NRO（Windows）

安装 [devkitPro](https://github.com/devkitPro/installer)，选择 Nintendo Switch 开发工具链（devkitA64、libnx、Switch 工具、deko3d、[UAM 着色器编译器](https://github.com/devkitPro/uam)），并安装 Git 与 Python 3.12 或更新版本。

确认 devkitPro 安装目录下存在 `devkitA64/bin/aarch64-none-elf-gcc.exe`、`tools/bin/nacptool.exe`、`tools/bin/elf2nro.exe`、`tools/bin/uam.exe`、`libnx` 和 Switch portlibs 的头文件、库文件。

打开 Windows 命令提示符（cmd.exe），建议源码和工具链目录都不要包含空格，执行：

```bat
git clone https://github.com/awangs1986/switch-Muramasa.git
cd switch-Muramasa\work\planb-recomp\round02-breakthrough
notepad host\build-nro.cmd
```

当前批处理脚本中的 `DK` 为开发者本机的固定路径，需要在你自己的副本中改成实际安装位置，例如：

```bat
set "DK=C:\devkitPro"
```

保存脚本后，执行：

```bat
set B04_GPU=1
host\build-nro.cmd
```

编译成功后，预期产物为：

- `build-switch\b04-postinit.nro`：用于 Switch Homebrew Menu。
- `build-switch\b04-postinit.elf`：用于调试或可选 NSP 打包。

编译失败先检查 `logs\nro-compile-link.log`；确认 `logs\nro-tlsguard.txt` 显示 `ok=1`（`TLSGUARD_SKIPPED` 不代表通过）。GPU 构建需要 UAM；基本 GPU-linear 模式无需可选 FSR1 头文件。仓库已有提升后的 C 源码，这一步是编译移植程序，不会重新提取或转换另一版本的 PC 可执行文件。

本次文档更新已核对脚本引用的源码路径，但未重新编译或进行 NS1 真机测试。目前仓库没有提供 Linux/macOS 的对应构建脚本。

### 第三步：将文件复制至 SD 卡

先准备自己的兼容 PC 游戏安装目录。**原版 NPA 封包直接复制，不需要解包。** 保持原文件名称，避免混用不同版本的封包。

按以下目录结构放置：

```text
SD 卡根目录（sdmc:/）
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
    └── savedata/                     # 不存在时由程序创建
```

`font.ttf` 使用有权使用、覆盖游戏所需字符的 TrueType 字体，仓库不提供字体。上述为已记录的目标文件布局，不代表每种发行版的完整文件清单。请保留匹配版本的全部必要封包，不要通过重命名无关 EXE 强行兼容。默认目录无 NPA 时，运行时也会尝试 `/switch/muramasa/`，不过配置文件使用 `/muramasa/`，因此建议严格采用上面的布局。

### 第四步：配置推荐性能选项

在 `SD:/muramasa/` 游戏数据目录创建下列纯 UTF-8 文本文件（无 BOM，每个文件仅填写表中的值）。注意 Windows 不要自动再加一个 `.txt` 扩展名。

| 文件名 | 文件内容 | 作用 |
| --- | --- | --- |
| `b04-present.txt` | `gpu_linear` | GPU 加速显示 |
| `b04-t39-fast-eval.txt` | `1` | 原生脚本求值及查询加速 |
| `b04-t04s.txt` | `native` | 原生方框模糊 |
| `b04-t27-npa-ram.txt` | `1` | 有限容量 NPA 封包缓存 |
| `b04-t27-img-cache.txt` | `1` | 解码图像缓存 |
| `b04-d2v3.txt` | `auto` | 原生 NEON 合成 |
| `b04-t15.txt` | `off` | 初代 Switch 真机禁用驻留效果 |
| `b04-t15-fx.txt` | `off` | 初代 Switch 真机禁用驻留效果 |

**真机注意事项：** 在 Tegra X1 真机上，实验性 `resident` 与效果开启组合曾触发 deko3d 队列错误（`M9 queue failure`）。真机不要开启该组合。若此前异常退出生成了 `b04-gpu-safe.txt`，先保留安全模式排查；确认上述两个效果已关闭、备份存档后，再移除该标记可重试 GPU 路径。如仍有问题，先以默认/安全显示模式运行。

### 第五步：启动游戏

1. 将复制好文件的 SD 卡插回 Switch，在已有 Homebrew 环境中使用**完整内存 Application 模式**启动 hbmenu（title takeover），不要使用相册的受限 applet 模式。
2. 选择 `muramasa/b04-postinit.nro` 运行。
3. 首次运行先确认能进入标题界面、正常推进开场对话、播放声音和处理输入，再新建存档、读档测试。保留原存档备份。

| 按键 | 操作 |
| --- | --- |
| 触摸屏 | 点击按钮或推进对话 |
| 左摇杆 | 移动虚拟鼠标 |
| 十字键 | 菜单导航、选项吸附 |
| A / + | 确认、推进；显示指针时 A 为左键点击 |
| B | 右键菜单、取消 |
| X / − | Escape、系统菜单 |
| Y / 按下右摇杆 | 隐藏或显示文字 |
| L / ZL | 对话记录 |
| R / ZR | 按住跳过 |

退出时请先存档，使用游戏支持的退出菜单或 Homebrew 环境退出。Plus（+）键为确认/推进，并非退出键。

### 第六步（可选）：生成 HOME 菜单 NSP

直接使用 NRO 是最简单的方案。如果想从 HOME 菜单启动，项目还提供用于本地打包的 [build_nsp.py](work/planb-recomp/round02-breakthrough/host/packaging/build_nsp.py)。需要编译好的 AArch64 ELF、你有权使用的 256×256 JPEG 图标、devkitPro 打包工具、[hacBrewPack](https://github.com/rlaphoenix/hacBrewPack) 和本人主机的密钥文件。密钥仅限本机使用，禁止上传或在 Issue 里共享，仓库不提供任何密钥或商业游戏打包文件。

在 `round02-breakthrough` 目录下，用 Windows 命令提示符执行（将示例路径替换成本机实际路径）：

```bat
python host\packaging\build_nsp.py ^
  --elf build-switch\b04-postinit.elf ^
  --icon C:\local\muramasa_icon.jpg ^
  --keys C:\local\prod.keys ^
  --devkitpro C:\devkitPro ^
  --hacbrewpack C:\local\hacbrewpack.exe ^
  --out build-switch\Muramasa_AR54.nsp
```

打包脚本生成独立 Homebrew 应用及其元数据。请仅在本人主机已有的 Homebrew 安装环境中安装本地编译的包，游戏数据仍按第三步放置在 SD 卡。本次文档更新未重新验证 NSP 打包和安装，该路径为可选进阶操作。

### 第七步：常见问题

| 问题 | 优先检查 |
| --- | --- |
| hbmenu 找不到游戏 | 确认是已编译 NRO，并位于 `/switch/muramasa/b04-postinit.nro`，而非源码 ZIP。 |
| 无法进入标题界面 | 确认 PC 发行版、原始封包名称、SD 卡游戏目录及 Application 模式。 |
| 文字乱码或缺字 | 检查 `font.ttf` 是否有效且覆盖所需中文/日文字符。 |
| 首次场景切换卡顿 | 开场加载仍有已知瓶颈，真机保持驻留效果关闭。 |
| GPU 队列错误或黑屏 | 保留安全标记，关闭驻留效果，先验证默认 CPU 路径再重试 GPU。 |
| 编译失败 | 检查 DK 固定路径、路径中的空格、UAM、libnx 及编译日志。 |

反馈 Bug 时，请提供源码 commit 或构建 ID、主机型号和固件、PC 发行版本（不要附游戏文件）、复现步骤、发生位置或对话里程碑、脱敏后的诊断日志和配置文件取值。请勿在 GitHub Issue 上传原版游戏封包、可执行文件、存档或密钥。

### 自定义 Loading 画面

将自己有权使用的 1280×720 JPEG 放到 `sdmc:/muramasa/boot_splash.jpg` 即可自定义启动画面，无须重新编译。[可选的图片转换脚本](work/planb-recomp/round02-breakthrough/host/packaging/make_splash_header.py) 可生成 C 头文件，如需内嵌还应设置对应的构建宏 `B04_EMBED_BOOT_SPLASH=1`。

## 关于项目与版权

原作开发方：Nitroplus（[原作官方资料](https://www.nitroplus.co.jp/game/18-muramasa/)）。Nintendo Switch 为 Nintendo 的商标。本项目为独立、非官方的兼容性技术移植项目，与原厂及 Nintendo 无隶属或授权背书关系。

“全球首个”的表述特指公开记录的、针对本篇的静态重编译 Switch 原生 Homebrew 移植，不包括私人实验、PC 模拟器、Android 引擎项目或数据库单纯标注 Switch 平台。原开发商的产品资料为 Windows PC 版；[NitroSharp](https://github.com/CommitteeOfZero/nitrosharp)、[ShinkiEMU](https://project-shinkirou.github.io/) 等现有引擎/兼容项目值得参考，但其公开文档未证明存在更早的、针对本篇的 Switch 静态重编译移植。根据截至上述日期能够核实的公开资料，尚未找到更早的同类原生移植证据。如你知道更早的项目，欢迎带原始资料提出 Issue 纠正。

原版游戏、相关美术、音乐、脚本和字体的权利归原权利人所有。请自行提供合法取得的游戏资料、遵守适用许可证。本项目不提供原版 PC 安装包、游戏封包或主机密钥。第三方许可见 [THIRD_PARTY.md](THIRD_PARTY.md)；截至此次文档更新仓库没有顶层许可证声明，源码公开可见不自动意味着授权再分发。

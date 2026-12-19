<div align="center">

# ModernCore

**Direct3D 11.1 GPU-driven renderer & decoupled sub-tick engine for GTA: San Andreas**  
Built for **GTA:SA 1.0 US & SA-MP** (`ModernCore 1.2`, by Softik Inquisitor)

[![Telegram](https://img.shields.io/badge/Telegram-@softik__inquisitor-26A5E4?style=for-the-badge&logo=telegram&logoColor=white)](https://t.me/softik_inquisitor)
[![YouTube](https://img.shields.io/badge/YouTube-@softikq-FF0000?style=for-the-badge&logo=youtube&logoColor=white)](https://www.youtube.com/@softikq)
[![Discord](https://img.shields.io/badge/Discord-Bugs%20%26%20Support-5865F2?style=for-the-badge&logo=discord&logoColor=white)](https://discord.gg/a9tQ66UfpX)

[![Download Nightly](https://img.shields.io/badge/Nightly%20Build-Download%20Latest%20(Unreleased)-2EA043?style=for-the-badge&logo=githubactions&logoColor=white)](https://xkumorio.github.io/ModernCore/ModernCore%28tg%20%40softik_inquisitor%29.asi)

**Made by the community**

<p align="center">
  <a href="https://github.com/xKumorio"><img src="./.github/community/xKumorio.svg" alt="@xKumorio" width="104" height="94"></a>
  <a href="https://github.com/lamajey"><img src="./.github/community/lamajey.svg" alt="@lamajey" width="104" height="94"></a>
  <a href="https://github.com/arsum22"><img src="./.github/community/arsum22.svg" alt="@arsum22" width="104" height="94"></a>
  <a href="https://github.com/ShiroKSH"><img src="./.github/community/ShiroKSH.svg" alt="@ShiroKSH" width="104" height="94"></a>
  <a href="https://github.com/devodrag"><img src="./.github/community/devodrag.svg" alt="@devodrag" width="104" height="94"></a>
</p>

<br>

<a href="https://www.youtube.com/watch?v=_a0-gudJoJQ">
  <img src="./.github/youtube_preview.jpg" alt="Watch ModernCore showcase on YouTube" width="760">
</a>

[**▶ Watch on YouTube**](https://www.youtube.com/watch?v=_a0-gudJoJQ)

**English** | [**Русский**](./README_RU.md)

</div>

## Native D3D9 on Wine and older GPUs

Use the `native-d3d9` branch build. Set `NativeD3D9=1` and `Telemetry=0` under `[ModernCore]` in `ModernCore.ini`, then restart the game. The default `NativeD3D9=0` tries D3D11 first and falls back automatically on initialization failure. Wine can use wined3d.

On GTA SA 1.0 US the native path keeps stock occlusion, compatible CPU hooks, WorldPriorityBudget, SubtickEngine and Raw Input button latching. GPU replay, Hi-Z, HBAO, WorldTextGpu and the overlay are disabled. Check individual hook results in `ModernCore.log`. The `Native D3D9 STAT` line distinguishes full game cycles from extra simulation steps and target rates.

Native D3D9 disables automatic uploads. INI version 23 resets legacy opt-in defaults. D3D11 users can explicitly opt in with `Telemetry=1`. Process hooks keep the plugin loaded until exit. Close GTA before replacing or removing the ASI.


---

## What is this

GTA: San Andreas is a 2004 single-threaded DirectX 9 game. On a modern PC in crowded areas or big PvP fights, your GPU sits at 10-15% usage while one CPU core chokes on 2,000 draw calls per frame, old DX9 driver emulation, and PS2-era CPU occlusion. Even if you somehow push 300+ FPS, physics, swimming, and car braking break because game logic is hardcoded to 1 frame = 1 tick.

**ModernCore** is a standalone x86 `.asi` plugin (53,000+ lines of C++20 and HLSL) for **GTA:SA 1.0 US and SA-MP** that moves the entire game onto Direct3D 11.1, splits simulation from rendering, and moves world batching and occlusion onto the GPU.

No texture downscaling, no deleted map objects, and **no frame generation**. Every frame at 1500-3000+ FPS is a real 3D frame rendered with live 1000 Hz mouse input and GPU-interpolated vehicles, wheels, peds, and particles.

---

## Numbers

Tested on normal full-quality builds (not potato/low-poly modpacks):

| Scenario / Setup | Stock GTA:SA | With ModernCore | Notes |
| :--- | :---: | :---: | :--- |
| **SA-MP PvP / Turf War (+C)** | ~200-300 FPS | **2500+ FPS** | Smooth aim transitions, consistent +C |
| **Crowded city / heavy custom map** | 220 FPS | **1500 FPS** | ~6.8x uplift on the exact same spot |
| **Low-end PC (dense city)** | ~200 FPS (drops to 50) | **500-680 FPS** (peak 824) | **1% Low: 50 -> 380 FPS**, stutters gone |
| **MacBook in Parallels VM (4 vCPU, 4 GB RAM, 2K)** | Unplayable | **160-230 FPS** | Runs on virtual GPU (FL 11.0) |
| **Engine render time vs Windows limit** | 4-15 ms | **0.05 ms engine** (~20,000 FPS) | Capped by Windows `DXGI Present` (~0.20 ms) |

---

## How it works

### DirectX 9 -> Direct3D 11.1 (`D3D9Bridge`)
Intercepts `Direct3DCreate9` at startup and runs GTA:SA, RenderWare, SA-MP, ImGui, and mods natively on D3D11.1.
- Instant Alt+Tab with DXGI `FLIP_DISCARD`, tearing support, Borderless, and optional Exclusive Fullscreen (`/mc fse`).
- Renders directly to the swapchain backbuffer whenever possible (no redundant fullscreen copies).
- On-the-fly D3D9 SM 1.x/2.0/3.0 shader transpiler to HLSL/DXBC with disk caching (keeps custom shaders and fixed-function fog working).

### Decoupled loop & GPU sub-tick motion
Works like Minecraft or CS2:
- **Sim thread (30-100 Hz, configurable):** runs GTA physics, cars, swimming, animations, and SA-MP networking at the rate the 2004 engine expects. Nothing breaks.
- **Render thread (uncapped):** renders real 3D frames between sim ticks using the latest mouse angle and GPU-interpolated vehicle/wheel/ped/particle transforms.
- **World2D reprojection:** keeps 2D-projected ImGui/`mimgui` nametags and 3D labels locked to the live camera at 1000+ FPS.

### 1000 Hz RawInput & +C (`SubtickEngine`)
- Passive RawInput thread reads mouse movement straight from the hardware sensor at 1000-8000 Hz without fighting `dinput8` or other plugins.
- Reworked `mode 4 <-> mode 53` aim transition math keeps live camera vs bullet impact within ~1-2 cm at 30 m.
- Optional high-Hz +C subtick mode (`/mc cbug 100..1000`) and adaptive GPU queue pacing so the crosshair never feels floaty on GPU-bound setups.

### GPU-driven retained renderer & Hi-Z occlusion
- **Super-Bucket Mega-Draw:** captures buildings, vehicles, skinned peds, and Im3D effects (water, shadows, coronas) straight from RenderWare hooks into a unified GPU Mega-Buffer and `Texture2DArray` pool. Turns ~2,000 draw calls into a couple dozen GPU batches.
- **2-pass GPU Hi-Z culling:** replaces GTA's slow 2004 PS2 CPU occlusion with a compute-shader depth pyramid that drops 60-80% of occluded city geometry on the GPU.
- **2D HUD cache, GPU font atlas & Command Lists:** batches SA-MP chat and 3D labels on the GPU, caches static HUD layers, and replays D3D11 driver command lists in ~0.1-0.3 ms CPU per frame.

### CPU engine fixes & SSE2
- Rewrote hot GTA:SA math (triangle/box/sphere/LOS collisions, `CMatrix`, trig, RenderWare vectors, `Slerp`/`HAnim`) in 4-wide **SSE2**.
- Replaced linear model name lookups with an O(1) hash table, added static shadow caching, dynamic `CReferences` pool expansion, and `dsound` registry caching.

### Built-in DX11 HBAO & adaptive filtering
- Native D3D11 Ambient Occlusion (`/mc ao 0|1|2`) that works on **NVIDIA, AMD, and Intel** without NVIDIA Profile Inspector hacks, respects fog, and doesn't bleed through HUD.
- Adaptive anisotropic filtering holds 8x AF on fast GPUs and steps down automatically on low-VRAM / integrated cards.

---

## Install & Usage

1. Download the official **`ModernCore(tg @softik_inquisitor).asi`** from [GitHub Releases](https://github.com/xKumorio/ModernCore/releases) and put it into your GTA:SA 1.0 US / SA-MP folder (next to `gta_sa.exe`).
   All official releases are built automatically on **GitHub Actions** directly from this repository with **Immutable Releases**, **SHA-256 checksums**, and **SLSA build provenance attestations** (binaries can never be swapped after publishing and can be verified with `gh attestation verify`).
   - **Latest dev build (unreleased, from latest `main` commit):** [Direct download (`ModernCore-dev.zip`)](https://nightly.link/xKumorio/ModernCore/workflows/ci/main/ModernCore-dev.zip) or via [GitHub Actions CI](https://github.com/xKumorio/ModernCore/actions/workflows/ci.yml).
2. Launch the game. It only creates `ModernCore.ini` and `ModernCore.log` in the game folder.
3. Press **`F12`** in-game to open the settings overlay.

### Chat commands

| Command | What it does |
| :--- | :--- |
| `/mc` | Print command list in chat |
| `/mc fps <0 \| 10-10000>` | Render FPS limit (`0` = uncapped) |
| `/mc tick <0 \| 20-1000>` | World sim tickrate (`100` default, `60-100` for PvP, `0` = classic 1:1) |
| `/mc cbug <0 \| 100-1000>` | High-Hz +C input ticks on foot with a gun (`0` = off) |
| `/mc ao <0 \| 1 \| 2>` | Built-in DX11 Ambient Occlusion (`0` off, `1` med, `2` high) |
| `/mc cam [0 \| 1]` | Toggle 0 ms RawInput camera + GPU motion interpolation |
| `/mc fse [0 \| 1]` | Toggle Exclusive Fullscreen |
| `/mc hud` | Toggle overlay (`F12`) |
| `/mc lang [ru \| en]` | Switch UI/chat/INI language |
| `/mc debug [sec] [note]` | Record debug telemetry and upload report |
| `/mc reset` | Reset config to defaults |

---

## Building

Needs **Visual Studio 2022** with the **x86 Win32 C++** toolset.

```bat
build.bat           :: online build -> build\ModernCore.asi
build.bat offline   :: offline build -> build\offline\ModernCore(tg @softik_inquisitor).asi
```

Built with `/W4 /WX /GR- /EHs-c-`.

```text
src/
  core/      config, logging, boot sentinel, auto-degrade (L0-L5), SA-MP hooks, profiler
  gfx/       D3D9Bridge, D3D11.1 executor, shader transpiler, Mega-Draw, Hi-Z, HBAO, HUD cache
  input/     1000 Hz RawInput thread, camera orbit & aim transition math
  retained/  RenderWare leaf capture (buildings, cars, skinned peds, Im3D, World2D anchors)
  sim/       decoupled loop, subtick engine, SSE2 math, O(1) model hash, CPU optimizations
  ui/        in-game F12 menu & D3D11 telemetry HUD
```

---

## FAQ

**What is officially supported?**  
Only **GTA: San Andreas 1.0 US** and **SA-MP (0.3.7 R1-R5, 0.3.DL)**. Third-party custom launchers and modified clients are untested/unsupported - they might work, or they might not, no guarantees. Works on NVIDIA, AMD, Intel iGPUs, and macOS Parallels/CrossOver (D3D11 FL 11.0+).

**Does high FPS break GTA:SA swimming, cars, or physics?**  
No. World physics stay at 30-100 Hz while rendering runs uncapped, so swimming, braking, and animations behave normally.

**Is this Frame Generation (DLSS / Lossless Scaling)?**  
No. Zero AI interpolation, zero blur, zero added mouse lag. Every frame is freshly rasterized in 3D on Direct3D 11.1.

**Can you get banned for this?**  
No. No speedhack, no aimbot, no animation speedup. Character movement and physics stay vanilla. Built by Softik Inquisitor (creator of [`@sampAntistealerBot`](https://t.me/sampAntistealerBot)).

**Found a bug or crash?**  
Run `/mc debug 30` in-game and drop the report number or `ModernCore.log` in our [Discord server](https://discord.gg/a9tQ66UfpX).

---

## License

**Copyright (c) 2026 Softik Inquisitor.** Licensed under [CC BY-NC-SA 4.0](https://creativecommons.org/licenses/by-nc-sa/4.0/).

You are free to use, copy, modify, and share ModernCore and your own builds or forks, as long as you:

- **Attribution:** credit *"ModernCore by Softik Inquisitor"* with a link to this repository and the license, and note what you changed;
- **NonCommercial:** do not use it for commercial purposes (paid builds, monetized servers or launchers, commercial products);
- **ShareAlike:** release anything based on ModernCore under the same CC BY-NC-SA 4.0 license.

Commercial licenses for servers, launchers, and studios are available from the author via [Telegram](https://t.me/softik_inquisitor) or [Discord](https://discord.gg/a9tQ66UfpX). See [LICENSE](./LICENSE) for full terms.

---

<div align="center">

[![Telegram](https://img.shields.io/badge/Telegram-@softik__inquisitor-26A5E4?style=for-the-badge&logo=telegram&logoColor=white)](https://t.me/softik_inquisitor)
[![YouTube](https://img.shields.io/badge/YouTube-@softikq-FF0000?style=for-the-badge&logo=youtube&logoColor=white)](https://www.youtube.com/@softikq)
[![Discord](https://img.shields.io/badge/Discord-Bugs%20%26%20Support-5865F2?style=for-the-badge&logo=discord&logoColor=white)](https://discord.gg/a9tQ66UfpX)

</div>

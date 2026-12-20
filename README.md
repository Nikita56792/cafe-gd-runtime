# cafe-gd-runtime

Native C++20 runtime engine for Nintendo Wii U (IBM Espresso PowerPC 750CXe, AMD Latte GX2, Cafe OS / devkitPro WUT) designed to execute transpiled Godot 4 scenes and GDScript coroutines without a Godot runtime binary.

- Offline transpiler and asset/shader toolchain: [`gd2cpp-wiiu`](https://github.com/Nikita56792/gd2cpp-wiiu)
- Example game integration layer (Buckshot Roulette Wii U): [`buckshot-roulette-wiiu`](https://github.com/Nikita56792/buckshot-roulette-wiiu) ([Gameplay Video](https://www.youtube.com/watch?v=1WbnEluv--U))

## Subsystems

### Core & Coroutine Runtime (`src/core/`)
- **`co_task.h`**: C++20 coroutine runtime (`co::Task`, `co::wait`, `co::detach`) backing transpiled GDScript `await` chains, frame-stepped suspension, and cancellation on scene teardown.
- **`timer_queue.h`**: Deterministic frame-driven timer scheduler, signal wait handles, and `InputEvent` definitions.
- **`godot_compat.h` / `godot_file_access.h` / `godot_json.h` / `variant_file_codec.h`**: Compatibility primitives (`Variant`, `Array`, `Dictionary`, `FileAccess`, JSON, and binary variant serialization).
- **`save_file_manager.{h,cpp}` / `deferred_file_store.h`**: Cafe OS save-path storage and deferred writes.
- **`localization.h` / `wiiu_accounts.h` / `render_quality.h` / `network_diagnostics.h`**: Translation lookup, Wii U account Mii/name queries, render quality profiles, and diagnostic helpers.

### Math (`src/math/`)
- **`vec3.h`, `mat4.h`, `math.{h,cpp}`**: 3D vectors, quaternions, 4x4 matrices, transforms, and interpolation helpers matching Godot coordinate conventions.

### GX2 Renderer & Post-Processing (`src/gfx/`)
- **`gx2_renderer.h`**: Nintendo Wii U GX2 rendering backend supporting dual-screen output (TV + GamePad DRC), static batching, skinned meshes, dynamic point/directional lighting, skybox/procedural sky rendering, and post-processing.
- **28 Precompiled Shader Pairs**: 24 core shader pairs (`runtime_shader_sources.h` + `runtime_post_source.h`: mesh + 11 lit attenuation variants, directional lit, unshaded, UI/solid UI, 5 postprocess/CAS variants, sky/procedural-sky/sky-copy) plus 4 lobby canvas shaders compiled offline via CafeGLSL to GX2 `.gsh`.
- **AMD FidelityFX CAS (`vendor/fidelityfx-cas/ffx_a.h`, `ffx_cas.h`)**: Contrast Adaptive Sharpening pass for 720p-to-1080p TV upscaling and light CAS variants tuned for Latte R700 ALU budgets.
- **`gx2_texture_cache.h` / `texture_upload_policy.h` / `mesh_gpu_buffer.h` / `gx2_completion.h`**: GPU texture caching, BC/RGBA upload policy, vertex/index buffer management with `DCFlushRange` coherency, and GPU fence tracking.
- **`particle_system.h` / `cafeglsl_compiler.h`**: Particle updates and CafeGLSL header bindings.

### Hardware DSP Audio (`src/audio/`)
- **`ax_audio_engine.h`**: Hardware-mixed `sndcore2` (AX) audio engine offloaded to the Latte DSP (32 kHz internal mix rate with hardware SRC, `DCFlushRange` cache coherency before voice submission).
- **`wav_decoder.h`**: Big-endian-safe RIFF WAV decoder supporting PCM (`0x0001`) and 4-bit Microsoft IMA-ADPCM (`0x0011`) with `fact` chunk length and O(1) block seeking.
- **Core 2 Background Streaming (`stream_slot_sync.h`)**: Double-buffered music and long-stream decoding on a dedicated Cafe OS `OSThread` pinned to Core 2, leaving Core 0 free for frame logic.
- **Per-Display Audio Routing**: `AudioRoute::Both`, `AudioRoute::TVOnly`, and `AudioRoute::DRCOnly` allow simultaneous private audio on TV speakers and GamePad speakers for local asymmetric multiplayer.
- **`audio_bus_mixer.h` / `ax_low_pass.h`**: Godot-compatible audio bus routing and hardware AX biquad low-pass filter state.

### Input & Platform Lifecycle (`src/input/`, `src/ui/wiiu_swkbd.h`)
- **`input_manager.{h,cpp}`**: Unified input mapping across Wii U GamePad (`VPAD`, including touchscreen pointer), Wii Remote + IR pointer (`WPAD`/`KPAD`), Pro Controller, and Classic Controller, with deadzone normalization and rebindable actions.
- **`wiiu_swkbd.h`**: Wrapper around Wii U `nn::swkbd` for UTF-16 <-> UTF-8 on-screen keyboard entry; allocates work memory only while open and frees it immediately on close.
- **ProcUI Exit Discipline**: Designed around WUT `WHBProcIsRunning()` single-exit semantics so HOME Menu exit and software exit return cleanly to Wii U Menu without hanging on `ProcUIProcessMessages`.

### Scene Graph & Content Loaders (`src/scene/`, `src/content/`, `src/ui/`)
- **`node.{h,cpp}`, `scene_manager.{h,cpp}`, `special_nodes.h`, `scene_signal_bindings.h`**: Godot-like scene tree, `SceneSignalBindings` typed signal dispatch, raycast/bounds picking (`scene_picking.h`, `visible_bounds.h`), static batch tracking (`static_batch_members.h`), and dual-screen per-display visibility (`mp_view_visibility.h`, `mp_dual_screen_runtime.h`).
- **`autoplay_runtime.{h,cpp}`**: Runtime playback engine for compiled `OBA1` animations and timed method/audio events.
- **`manager_factory.h`**: Interface (`ManagerInstance`, `ExportBinder`) implemented by per-game code generated via `gd2cpp-wiiu/gen_manager_factory.py`.
- **`src/content/`**: Big-endian binary loaders for `OBPK` v1/v2 LZ4 asset packs (`asset_pack.h`), `OBL1` scenes (`layout_loader.{h,cpp}`), `OBA1` animations (`autoplay_loader.{h,cpp}`), meshes (`mesh_loader.{h,cpp}`), and skin weights (`skin_loader.{h,cpp}`).
- **`src/ui/`**: 2D UI renderer (`ui_renderer.h`), layout/input routing (`ui_layout.h`, `ui_input_router.h`), HUD/dialogue/menu helpers, and `font_embedded.h` declaration (generate `font_embedded.cpp` from any TTF using `gd2cpp-wiiu/generate_bitmap_font.py` and `xxd -i`).

## Repository Layout

```text
.
├── src/
│   ├── audio/                 # AX DSP engine, 4-bit IMA-ADPCM decoder, Core 2 streaming
│   ├── content/               # OBPK v2, OBL1, OBA1, mesh, and skin binary loaders
│   ├── core/                  # C++20 co::Task, timer queue, Godot compat, saves, i18n
│   ├── gfx/                   # GX2 renderer, texture cache, shaders, AMD FidelityFX CAS
│   ├── input/                 # VPAD, WPAD/KPAD IR, Pro/Classic controller input manager
│   ├── math/                  # Vec3, Mat4, Quaternion, transform helpers
│   ├── scene/                 # Node tree, SceneManager, SceneSignalBindings, AutoplayRuntime
│   └── ui/                    # UI renderer, menus, HUD, nn::swkbd wrapper
├── hello_gx2/                 # Minimal standalone GX2 bring-up sample (source + GLSL only)
└── research/
    └── cafeglsl-native/       # CafeGLSL C headers, license, and reference documentation
```

## Building

This repository provides the engine source tree and is built as part of a game CMake project (such as [`buckshot-roulette-wiiu`](https://github.com/Nikita56792/buckshot-roulette-wiiu)) using devkitPro `devkitPPC` and `wut`:

- Toolchain: `DEVKITPRO` + `devkitPPC` + `wut` (`$DEVKITPRO/cmake/WiiU.cmake`)
- C++ standard: C++20 (`-std=gnu++20`, coroutines enabled)
- Host unit tests: Portable components (`co_task.h`, `timer_queue.h`, `wav_decoder.h`, `asset_pack.h`, `layout_loader.cpp`, `autoplay_loader.cpp`, `scene_signal_bindings.h`, `scene_picking.h`, etc.) compile directly on macOS/Linux via `gd2cpp-wiiu/tests/`.

Note: `src/ui/font_embedded.cpp` and `src/scene/manager_factory.cpp` are intentionally omitted because they are generated from user-supplied fonts and transpiled game scripts respectively.

## Hardware Constraints (Nintendo Wii U)

- **CPU**: IBM Espresso 3-core PowerPC 750CXe @ 1.24 GHz (big-endian; Core 0 main loop, Core 1 Cafe OS, Core 2 audio streaming).
- **Cache Coherency**: CPU and Latte GPU/DSP are not hardware-coherent; buffers handed to GX2 or AX require explicit `DCFlushRange` / `DCInvalidateRange`.
- **Memory**: MEM1 (32 MB fast eDRAM, render targets/depth buffers) and MEM2 (1 GB available to applications). `nn::swkbd` work buffers are allocated transiently to keep MEM2 free during gameplay.

## Parhelio Links & Support

- **Website:** [parhelio.ru](https://parhelio.ru) (RU/CIS) · [global.parhelio.ru](https://global.parhelio.ru) (Global)
- **Showcase Gameplay:** [Buckshot Roulette Wii U port (YouTube)](https://www.youtube.com/watch?v=1WbnEluv--U)
- **Documentation:** [Wii U Porting Methodologies (RU)](https://parhelio.ru/docs/wiiu/porting-methodologies/) · [EN](https://parhelio.ru/docs/en/wiiu/porting-methodologies/) · [Buckshot Roulette Case Study (RU)](https://parhelio.ru/docs/games/buckshot-roulette/) · [EN](https://parhelio.ru/docs/en/games/buckshot-roulette/)
- **Parhelio Launcher:** [parhelio.ru/#launcher](https://parhelio.ru/#launcher)
- **Support / Donate:** [Boosty](https://boosty.to/parhelios/donate) · [ЮMoney](https://yoomoney.ru/to/4100119696403242)
- **Contact:** [help@parhelio.ru](mailto:help@parhelio.ru)

Independent project, not affiliated with Nintendo or original rights holders.

## Legal Notice

This repository contains engine code and third-party open-source headers (`AMD FidelityFX CAS` under MIT license, CafeGLSL headers under their included license). No copyrighted game assets, compiled Nintendo SDK binaries, or Wii U title keys are included.

## License

Released under the **MIT License** — see [LICENSE](LICENSE).

This software is provided **"AS IS"**, without warranty of any kind, express or implied. In no event shall the authors or copyright holders be liable for any claim, damages, or other liability arising from its use.

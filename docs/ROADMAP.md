# gmsrunner — Development Roadmap

This roadmap sequences the implementation of **gmsrunner** from initial scaffolding to full multi-version (WAD 8–17+) compatibility across **Windows, Linux, macOS, and WebAssembly**.

---

## 1. Guiding Principles

1. **Cross-Platform & WebAssembly from Phase 0**: Every phase must build cleanly across Windows, Linux, macOS, and Emscripten (WASM). Never defer WebAssembly constraints (inverted frame loop, VFS, 32-bit pointer safety, single-threaded core) to a late porting phase.
2. **Sample-Driven Verification**: Every phase concludes with objective milestone checks verified via `gmsrunner-cli` (`inspect`, `disasm`, `--headless`) and real sample runs against the 82 packages in `references/samples/`. Automated test suites are omitted unless explicitly requested.
3. **Vertical Slice Before Breadth**: Reach a real, playable rendered game by Phase 3 before expanding into the long tail of GML built-in functions, legacy D3D, physics, and modern WAD 17 extensions.
4. **Empirical Prioritization of Built-ins**: Implement GML built-in functions in frequency order observed across the 79 VM samples rather than alphabetically, unlocking maximum playable games early.
5. **Focused OpenGL 3.3 Core / WebGL 2.0 Rendering**: Keep the graphics stack direct and unified on the OpenGL 3.3 Core / WebGL 2.0 common subset with no multi-API RHI overhead.

---

## 2. Phase Overview

```mermaid
flowchart LR
    P0["Phase 0\nCMake + Submodules\n(Win/Lin/Mac/WASM)"]
    P1["Phase 1\nWAD 8-17 Loader\n& Corpus Inspector"]
    P2["Phase 2\nBytecode Linker\n& Core GML VM"]
    P3["Phase 3\nPlayable Vertical\nSlice (2D Core)"]
    P4["Phase 4\nFull GMS 1.x\n(WAD 8-16)"]
    P5["Phase 5\nFull GMS 2.x+\n(WAD 16-17)"]
    P6["Phase 6\nPhysics, Sequences,\nFX, UILR, Net"]
    P7["Phase 7\nOptimization, WASM\nShell & Tooling"]

    P0 --> P1 --> P2 --> P3 --> P4 --> P5 --> P6 --> P7
```

---

## 3. Detailed Phases & Milestones

### Phase 0 — Project Scaffolding, CMake + Git Submodules & Cross-Platform Bring-Up

**Objective**: Establish a clean C++20 CMake + Git Submodule build targeting Windows, Linux, macOS, and WebAssembly, with co-located `.h`/`.cpp` modules under `namespace gms`.

**Deliverables**:
- Initialize Git repository, `.gitignore` (ignoring `references/` and build outputs), and `.gitmodules` pinning initial submodules (`SDL3`, `stb`, `dr_libs`, `miniz`, `bzip2`, `yyjson`, plus generated GL 3.3 Core `glad` loader).
- Root `CMakeLists.txt` and `CMakePresets.json` (`windows-msvc`, `linux-gcc`, `linux-clang`, `macos`, `wasm-emscripten`), strict warning settings, and optional ASan/UBSan presets.
- `src/core/`: `log.h/.cpp`, `result.h`, `binary_reader.h/.cpp`, `utf8.h/.cpp`, `math_utils.h`.
- `src/platform/`:
  - `vfs.h/.cpp` with native OS provider (including case-insensitive bundle index) and Emscripten `MEMFS`/`IDBFS` provider.
  - `sdl_host.h/.cpp`: SDL3 windowing + OpenGL 3.3 Core context (desktop) and WebGL 2.0 canvas context (Emscripten).
  - Steppable host loop adapter (`while` loop on native, `emscripten_set_main_loop_arg` on WASM).
- Thin executables: `gmsrunner` (desktop), `gmsrunner-wasm` (Emscripten + minimal `shell.html`), and `gmsrunner-cli` (headless CLI entry point).

**Exit Criteria**:
- A blank SDL3 + OpenGL 3.3 Core / WebGL 2.0 window opens and clears smoothly on Windows, Linux, macOS, and in a browser via Emscripten.
- `gmsrunner-cli` compiles and runs cleanly across desktop targets.

---

### Phase 1 — Multi-Version WAD / IFF Loader & Corpus Validator

**Objective**: Parse, normalize, and verify **all 82 packages (WAD 8–17)** across Windows (`data.win`), Linux (`game.unx`), macOS/Apple (`game.ios`), and Android (`game.droid`).

**Deliverables**:
- `src/wad/` IFF container scanner (`FORM` directory, bounds checking, companion `audiogroup*.dat` loader, `options.ini` parser).
- `FormatProfile` and `CompatFlags` detector covering:
  - Early WAD 8 `GEN8` layouts vs standard WAD 8–14 `GEN8`.
  - WAD 14 → 15 binary boundary (`CODE`, `VARI`, `FUNC`).
  - WAD 16 dual era (GMS 1.4 vs GMS 2.0 `EMBI`/layers/sprites).
  - WAD 17 sub-eras (`TGIN`, `ACRV`/`SEQN`/`TAGS`, `FEDS`, `FEAT`, `PSEM`/`PSYS`, `UILR`).
  - Clean YYC detection (missing `CODE`/`VARI`/`FUNC` → structured `PackageIsYYC` result).
- Normalized chunk parsers for all 34 observed chunk types:
  - Core: `GEN8`, `OPTN`, `STRG`, `TXTR` (PNG + QOI + `2zoq` BZ2+QOI), `TPAG`, `SPRT` (v1/v2/v3, 9-slice, bitmasks), `BGND`, `PATH`, `SCPT`, `FONT`, `TMLN`, `OBJT`, `ROOM` (GMS1 backgrounds/tiles/views + GMS2 layers/tilemaps/cameras), `SOND`, `AUDO`, `EXTN`, `DAFL`.
  - Modern: `SHDR`, `AGRP`, `GLOB`, `LANG`, `EMBI`, `TGIN`, `ACRV`, `SEQN`, `TAGS`, `FEDS`, `FEAT`, `PSEM`, `PSYS`, `UILR`.
- CLI inspection command: `gmsrunner-cli inspect <data_file> --verify`.

**Exit Criteria**:
- **82 / 82 samples** in `references/samples/manifest.json` pass `gmsrunner-cli inspect --verify` with zero errors, matching recorded chunk lists, room counts, and code entry counts.
- Every embedded texture (`PNG`, `2zoq`) and audio blob (`WAV`, `OGG`) across the corpus decodes cleanly.
- All 3 YYC samples (`Paze`, `Spread a Smile`, `Valkyrie`) parse all asset chunks cleanly and report `YYC (no VM bytecode)`.

---

### Phase 2 — Bytecode Lowering, Linking & Core GML Virtual Machine

**Objective**: Decode and lower all WAD 8–17 bytecode into the Canonical VM IR and execute GML programs accurately in headless mode, validating against the Butterscotch VM fixtures.

**Deliverables**:
- Bytecode Linker & Normalizer (`src/wad/bytecode_linker.h/.cpp` → `src/vm/`):
  - Resolves WAD 8–14 and WAD 15–17 `VARI`/`FUNC` intrusive patch chains.
  - Handles GMS 2.3+ shared bytecode blobs (`sub_offset`) and `CodeLocals`.
  - Lowers both legacy (v8–14) and modern (v15–17 + `BREAK` `-1..-11`) instructions into Canonical `VmInstruction`.
  - `gmsrunner-cli disasm <data_file>` disassembler for inspecting lowered code.
- `src/vm/` Interpreter:
  - Portable 16-byte `RValue`, exact GML truthiness (`>= 0.5`), epsilon comparison (`math_get_epsilon`), type conversions, ref-counted strings.
  - `YYObjectBase`, dynamic variable maps, array system (1D/2D legacy + GMS 2.3 nested + Copy-on-Write owner semantics), hybrid RC + mark-and-sweep cycle GC.
  - Call stack, local/global/self/other/all/noone/static scoping, `with` environment stack (`PushEnv`/`PopEnv`) with safe object-hierarchy iteration.
  - GMS 2.3+ structs, constructors, bound/dynamic methods, static scopes, `try`/`catch`/`finally` stack unwinding, and all 16 observed `@@...@@` intrinsic compiler hooks.
- Core non-graphical GML built-ins required by headless execution: math, string, array, struct/variable reflection, `show_debug_message`, `game_end`, minimal instance/room/event lifecycle support.

**Exit Criteria**:
- **79 / 79 VM samples** link and disassemble 100% of their `CODE` entries via `gmsrunner-cli disasm` with zero unknown opcodes or dangling patch chains.
- **7 / 9 Butterscotch VM reference fixtures** execute with expected output via `gmsrunner-cli run --headless`:
  - `butterscotch-stack-unwinding` (WAD 13)
  - `butterscotch-lives-and-health-events-check` (WAD 13)
  - `butterscotch-object-index-iteration-test` (WAD 16)
  - `butterscotch-array-copy` (WAD 17)
  - `butterscotch-simple-structs-methods-and-dynamic-methods` (WAD 17)
  - `butterscotch-struct-get-names-test` (WAD 17)
  - `butterscotch-try-catch-finally-test` (WAD 17)

---

### Phase 3 — Playable 2D Vertical Slice (First End-to-End Games)

**Objective**: Bring up the real-time simulation loop, OpenGL 3.3 / WebGL 2.0 2D batch renderer, input, basic collision, and basic audio so simple games across WAD 11–17 are genuinely playable on desktop and WebAssembly.

**Deliverables**:
- `src/runtime/` Core Game Loop:
  - Full canonical event order (`Create`, `Destroy`, `Clean Up`, `Alarm`, `Begin/Normal/End Step`, `Keyboard`/`Mouse`, `Collision`, `Other`, `Draw`/`Draw GUI`, `Room Start`/`Room End`, `Game Start`/`Game End`).
  - Room lifecycle (`room_goto`, `room_goto_next`, `room_restart`, persistent instances, creation order, room/instance creation code).
  - Built-in instance motion (`speed`, `direction`, `hspeed`, `vspeed`, `gravity`, `friction`) and sprite animation (`image_index`, `image_speed`, `Animation End`).
- `src/gfx/` Core 2D OpenGL 3.3 Core / WebGL 2.0 Pipeline:
  - `GLStateCache` + dynamic 2D `BatchRenderer` (sprites, `draw_self`, `draw_sprite*`, basic 2D primitives `draw_rectangle`/`circle`/`line`/`triangle`, alpha/color tinting, standard blend modes).
  - Bitmap font renderer (`draw_text*`, `draw_set_font`, `draw_set_halign`/`valign`, `draw_set_color`/`alpha`).
  - Application surface FBO & basic viewport scaling (`keep aspect` / window resize).
- Core Collision Engine: AABB + rotated bbox (`place_meeting`, `instance_place`, `instance_position`, `position_meeting`, `collision_point/rectangle/circle/line`, `solid` rollback).
- `src/audio/` Core: SDL3 software mixer + WAV/OGG/MP3 playback (`audio_play_sound`, `audio_stop_sound`, `audio_is_playing`, plus basic legacy `sound_play`/`sound_stop`).
- Top ~150 most-used built-in functions & variables from the empirical corpus scan (including core DnD `action_*` helpers).

**Exit Criteria**:
- **First playable real games running at full framerate on Windows, Linux, macOS, and WebAssembly**:
  - `wad-11/gms-platformer-211749` (WAD 11, 4 code entries)
  - `wad-12/boredegg-214240` (WAD 12, 10 code entries)
  - `wad-13/bobby-the-slime-227730` (WAD 13, 3 code entries)
  - `wad-13/butterscotch-loritta-and-the-stars` (WAD 13, 12 rooms — 8th Butterscotch fixture)
  - `wad-17/no-they-arent` (WAD 17, 3 code entries)

---

### Phase 4 — Full GMS 1.x Compatibility (WAD 8–16)

**Objective**: Achieve broad, faithful playability across the entire GMS 1.0–1.4 sample set (WAD 8–16), covering all classic 2D & legacy 3D features.

**Deliverables**:
- **Surfaces & Views**: Arbitrary FBO `surface_*` creation/targeting/blitting/saving, full GMS1 8-view & 8-background rendering, legacy tile lists (`tile_*`), depth-sorted rendering.
- **Precise Collisions & Motion Planning**: 1-bit pixel-accurate masks (with scaling & rotation), ellipse/diamond masks, `mp_linear_step`, `mp_potential_step`, `mp_grid_*`.
- **Paths & Timelines**: Straight & smooth Catmull-Rom paths (`path_*`), path following (`path_start`, `Path End`), timelines (`timeline_*`) — validates the 9th Butterscotch fixture (`butterscotch-path-test`).
- **Complete Legacy APIs**:
  - Full DnD `action_*` suite.
  - Full legacy `sound_*` audio facade + external companion `.mp3`/`.ogg`/`.wav` loading.
  - Complete Data Structures (`ds_list`, `ds_map`, `ds_grid`, `ds_stack`, `ds_queue`, `ds_priority`) + JSON/secure serialization.
  - File & INI persistence (`ini_*`, `file_text_*`, `file_bin_*`, `file_find_*`, sandboxed to Save Area / IDBFS).
- **Procedural Particles**: `part_system_*`, `part_type_*`, `part_emitter_*`.
- **Legacy 3D (`d3d_*`)**: GL 3.3 / WebGL 2.0 shader emulation of `d3d_start`, projections, transforms, lighting, fog, culling, `d3d_primitive_*`, and `d3d_model_*`.
- **Gamepad & Extended Input**: SDL3 gamepad mapping (`gamepad_*`), virtual keys, mouse wheel, clipboard, window functions.

**Exit Criteria**:
- **9 / 9 Butterscotch fixtures** run cleanly (adding `butterscotch-path-test`).
- Curated GMS 1.x showcase games across every WAD version run playably with audio, rendering, and saves:
  - WAD 8: `Infestation`, `Bloom Effect (Open source)`, `Art I Fact`
  - WAD 10–12: `Star Saviours`, `Jewel Tetris Diamond`, `IDOL`, `Project Midnight`
  - WAD 13–15: `Fantastic Rush`, `Stophat`, `Dodgeball Duke`, `CLONE-FU`
  - WAD 16: `Flashlife`, `Spelunky Classic HD 1.1.7` (`game.unx` & `game.droid`), `Sonic Time Twisted 1.1.2` (`game.ios`, 54 rooms / 17,020 code entries)

---

### Phase 5 — Full GMS 2.x & Modern GameMaker Compatibility (WAD 16–17)

**Objective**: Support modern GMS 2.0–2026 rendering, shader translation, room layers, tilemaps, cameras, buffers, and modern GML libraries.

**Deliverables**:
- **Shader Pipeline & GLSL ES 1.00 → GLSL 330 Core Translator**:
  - Native GLSL ES 1.00 compilation on WebGL 2.0 (WASM).
  - Deterministic GLSL ES 1.00 → GLSL 330 Core rewriter for Windows/Linux/macOS OpenGL 3.3 Core.
  - Full `shader_*` uniform API (`shader_set`, `shader_reset`, `shader_get_uniform`, `shader_get_sampler_index`, `shader_set_uniform_*`, `texture_set_stage`), plus GM built-in uniforms (`gm_Matrices`, `gm_AlphaTest*`, `gm_Fog*`, `gm_Lights_*`).
- **GMS2 Rendering & Assets**:
  - Full Room Layer engine (`RoomLayer`: Background, Instance, Asset, Tilemap with flip/mirror/rotate bitmasks & animated tiles, Path) and `layer_*` GML API.
  - Camera & View Port system (`camera_*`, `view_camera`, `matrix_*`).
  - Custom Vertex Formats & Vertex Buffers (`vertex_format_*`, `vertex_create_buffer*`, `vertex_submit`).
  - Nine-slice sprites (`SPRT` v3), dynamic sprite/texture helpers, texture groups (`TGIN`), dynamic TrueType fonts (`stb_truetype`), and **SDF font rendering** (`__yy_sdf_shader`).
- **Binary Buffers & Audio Groups**:
  - Complete `buffer_*` API (fixed, grow, wrap, fast, aligned; poke/peek/read/write/seek/compress/decompress/save/load/base64/md5/sha1).
  - Full `AGRP` / `audiogroup*.dat` loading (`audio_group_load`, `audio_group_is_loaded`, `audio_group_set_gain`), 3D audio emitters/listeners, audio buffers.
- **Modern GML Standard Library**: `json_parse`/`json_stringify`, `struct_*` / `variable_struct_*`, `array_*` functional helpers (`array_foreach`, `array_map`, `array_filter`, `array_sort`, etc.), `time_source_*`, `tag_*` (`TAGS`), typed asset references (`PushRef` / `typeof` / `is_handle`).

**Exit Criteria**:
- All 10 VM shader-bearing games compile and render custom shaders cleanly on OpenGL 3.3 Core and WebGL 2.0 (including `Dry Fire`'s 9 bloom/post-process shaders, `Nothing in Particular`'s 3 shaders, `Spelunky 1.2.2`'s 12 Scribble shaders, and `Bouncy Golf`'s `__yy_sdf_shader`).
- Flagship WAD 17 titles run playably across all 4 platforms:
  - `Color Jump`, `Advantages`, `Escape`, `HOARDERS`, `Mortar Mayhem`, `Population Zero`, `Spell-Wits`, `Dry Fire`, `Nothing in Particular`, `Spelunky Classic HD 1.2.2` (`game.unx` & `game.droid`).

---

### Phase 6 — Advanced Subsystems (Physics, Sequences, Effects, UI Layers, Networking & Extensions)

**Objective**: Implement the remaining specialized GameMaker subsystems needed for complete feature coverage of the reference corpus.

**Deliverables**:
- **Box2D Physics (`src/physics/`)**: Add `Box2D` submodule; implement room physics worlds, object physics fixtures, density/friction/restitution, joints, impulses/forces, `phy_*` variables, `physics_*` functions (`Physics Tests` WAD 9, `LABRAT` WAD 15, `Squire` WAD 16, `Butterflies` WAD 17).
- **Sequences & Animation Curves (`SEQN`, `ACRV`)**: Keyframe/track evaluation, `animcurve_*`, `sequence_*`, `layer_sequence_*` (`Butterflies`).
- **Asset Particle Systems (`PSEM`, `PSYS`)**: Load and instantiate editor-authored particle systems (`Bouncy Golf` — 11 `PSEM` emitters).
- **Filter & Effect Layers (`FEDS`)**: Built-in post-process layer effects (blur, shake, pixelate, colorize, etc.) and `fx_*` / `layer_set_fx` API.
- **UI Layers (`UILR`)**: Add `Yoga` submodule for WAD 17 2024+ UI layers (`layer_ui_*`, `flexpanel_*`).
- **Async HTTP & Networking**: Non-blocking `http_get`/`http_request` (platform HTTP + Emscripten `emscripten_fetch`) and `network_*` sockets (TCP/UDP native; WebSockets on WASM) delivering `Async - HTTP` / `Async - Networking` events.
- **Extension Bridge (`src/ext/`)**: Safe stubbing + cross-platform shims (e.g., `window_frame` shim for `Sword of AlterKnight`) + opt-in native DLL/SO FFI mode.
- **Optional Spine / SWF Sprite Support**: Evaluate integrating `spine-c` / basic SWF vector tessellation if needed by corpus samples (e.g., `Dodgeball Duke`).

**Exit Criteria**:
- `Physics Tests`, `LABRAT`, `Squire`, `Bouncy Golf`, `Butterflies`, and `Sword of AlterKnight` run cleanly with full subsystem functionality.
- Broad corpus verification across the 79 VM samples reaches >90% boot-and-run compatibility.

---

### Phase 7 — Performance, WebAssembly Web Shell & Developer Tooling

**Objective**: Harden stability, optimize VM and rendering hot paths, and deliver a polished browser experience.

**Deliverables**:
- **VM & Runtime Optimization**:
  - Benchmark heavy games (`Sonic Time Twisted`, `Spelunky 1.2.2`, `Dry Fire`, `Butterflies`).
  - Inline caches for dynamic struct/instance variable lookups (`VarSlotId` + shape/slot caching), computed-goto interpreter tuning, zero-allocation frame loops, GC pause budgeting.
- **Polished WebAssembly Distribution**:
  - Minimal zero-dependency HTML/JS loader shell supporting URL game bundles (`.zip`/`.win`), local drag-and-drop play, browser Web Audio autoplay unlock prompt, fullscreen/high-DPI canvas scaling, optional virtual touch controls, and IndexedDB save management (`IDBFS` auto-sync).
  - Size optimization (`-Oz`, LTO, selective feature flags) targeting a compact `< 2 MB` gzipped `.wasm` payload.
- **Developer & Debugging Tools**:
  - `.yydebug` loader for GML source-line stack traces on runtime errors.
  - Built-in lightweight overlay / CLI profiler (FPS, draw calls, batch splits, instance count, GC heap stats, missing-function report).
- **WAD 6–7 Extension**: Extend `src/wad/` to support WAD 6 and WAD 7 if reference samples are acquired.

**Exit Criteria**:
- Consistent 60 FPS on flagship games across Windows, Linux, macOS, and Chromium/Firefox/Safari WebAssembly builds.
- Clean ASan/UBSan runs across flagship games in debug presets.

---

## 4. Progressive Sample Verification Matrix

| Milestone | Verification Target | Representative Samples |
| --- | --- | --- |
| **Phase 1** | 82/82 WAD parse + asset decode (`gmsrunner-cli inspect`) | All 82 samples (`data.win`, `game.unx`, `game.ios`, `game.droid`, YYC detection) |
| **Phase 2** | 79/79 bytecode link (`gmsrunner-cli disasm`) + 7/9 Butterscotch headless | Butterscotch WAD 13, 16, 17 VM reference fixtures |
| **Phase 3** | 8/9 Butterscotch + 5 playable 2D games | `GMS Platformer` (WAD 11), `BoredEgg` (WAD 12), `Bobby the slime` & `loritta-and-the-stars` (WAD 13), `No They Aren't` (WAD 17) |
| **Phase 4** | 9/9 Butterscotch + WAD 8–16 coverage | `Infestation` (8), `Art I Fact` (8), `Star Saviours` (10), `Fantastic Rush` (13), `Stophat` (14), `CLONE-FU` (15), `Flashlife` (16), `Spelunky 1.1.7` (16), `Sonic Time Twisted` (16) |
| **Phase 5** | Full WAD 17 GMS2 + 100% corpus shaders | `Color Jump`, `Advantages`, `HOARDERS`, `Spell-Wits`, `Dry Fire`, `Nothing in Particular`, `Spelunky 1.2.2` |
| **Phase 6** | Physics, Sequences, PSEM, Extensions | `Physics Tests` (9), `LABRAT` (15), `Squire` (16), `Bouncy Golf` (17), `Butterflies` (17), `Sword of AlterKnight` (17) |
| **Phase 7** | Performance, WASM <2 MB gz, Sanitizer-clean | Full 79-VM corpus verification across Win / Linux / macOS / WASM |

---

## 5. Risk Register & Mitigations

| Risk | Severity | Mitigation |
| --- | --- | --- |
| **Undocumented WAD sub-version struct differences** (especially within WAD 8, 16, and 17) | High | Cross-check every chunk parser against `GMAssetCompiler 2026`, all 13 IDA runner pseudocode files, and `gmsrunner-cli inspect` across all 82 samples; rely on structural bounds probes + `FormatProfile` rather than brittle WAD-number checks. |
| **GLSL ES 1.00 → Desktop GLSL 330 Core translation edge cases** (complex user shaders like `Nothing in Particular` / `Scribble`) | High | Validate shader translation and compilation directly against every shader extracted from all 13 shader-bearing corpus samples via `gmsrunner-cli` on both GL 3.3 Core and WebGL 2.0. |
| **Subtle GML runtime quirks** (CoW arrays, `other`/`with` binding, real truthiness `>= 0.5`, collision rounding, event order) | High | Cross-check directly against the 9 Butterscotch fixtures and `wad-15`/`wad-17` runner pseudocode before finalizing semantics. |
| **Long tail of 2,000+ GML built-in functions** | Medium | Implement built-ins in corpus-frequency order; emit structured missing-function reports in `gmsrunner-cli` so any game immediately prints its exact unimplemented API checklist. |
| **WebAssembly browser constraints** (Web Audio autoplay lock, no synchronous blocking I/O, 32-bit `size_t`, case-sensitive paths) | Medium | Enforce Emscripten builds from Phase 0; design steppable `tick()`, portable 16-byte `RValue`, case-insensitive VFS overlay, and non-blocking async queues from the start. |
| **OpenGL 3.3 Core vs WebGL 2.0 subtle state divergences** (VAO defaults, texture formats, FBO Y-orientation) | Medium | Enforce strict common-subset GL calls in `src/gfx/` (explicit VAOs, `GL_RGBA8` textures, no desktop-only GL features) and centralize all state transitions in `GLStateCache`. |

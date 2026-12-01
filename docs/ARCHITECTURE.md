# gmsrunner — System Architecture

## 1. Vision, Goals, and Scope

**gmsrunner** is a clean-room, cross-platform C++20 runtime for executing compiled **GameMaker Studio (GMS 1.x, GMS 2.x, and modern GameMaker 2022–2026)** VM game packages across **Windows, Linux, macOS, and WebAssembly (WASM)**.

### 1.1 Primary Goals

1. **Multi-Version Compatibility (WAD 8–17+, extensible to WAD 6–7)**: Load and run games exported across the full history of GameMaker Studio—from early GMS 1.0 (`WAD 8`) through GMS 1.4 (`WAD 14–16`), GMS 2.0–2.3 (`WAD 16–17`), and GameMaker 2022–2026 LTS (`WAD 17` with `FEDS`, `FEAT`, `PSEM`/`PSYS`, `UILR`)—from a single runner binary.
2. **True Cross-Platform Parity (Windows / Linux / macOS / WebAssembly)**: Treat WebAssembly as a first-class target from day one rather than a late port. Core architecture enforces a steppable (non-blocking) frame loop, virtualized filesystem, single-threaded deterministic core simulation, and a unified **OpenGL 3.3 Core / WebGL 2.0** renderer.
3. **Behavioral Fidelity**: Match official GameMaker VM semantics, dynamic type coercion, copy-on-write (CoW) array rules, event execution order, collision masks, and rendering state behavior, cross-checked against our reference corpus (82 game/test samples, 9 Butterscotch reference fixtures, decompiled WAD 8–17 runner listings, `GMAssetCompiler 2026.1.1.30`, and `GameMaker-HTML5`).
4. **Simplicity & Maintainability**: Keep the codebase lean, direct, and dependency-light—built with **CMake + Git Submodules**, co-located `.h` / `.cpp` files, a single unified `gms` namespace, and zero speculative multi-API graphics abstractions.

### 1.2 Explicit Non-Goals & Boundaries

- **YYC (YoYo Compiler) Native Binaries**: Games compiled with YYC omit `CODE`, `VARI`, and `FUNC` chunks from `data.win` and bake game logic as native machine code inside the host executable (e.g., `Paze`, `Spread a Smile`, and `Valkyrie` in `references/samples/wad-17/`). `gmsrunner`'s WAD loader parses and validates YYC asset chunks cleanly, but execution requires VM bytecode; attempting to run a YYC-only package emits a clear diagnostic error.
- **Alternative Graphics APIs (Vulkan / Metal / D3D12 / WebGPU)**: Rendering targets **OpenGL 3.3 Core** on desktop (using the OpenGL 3.3 Core subset supported identically on Windows, Linux, and macOS OpenGL 4.1 Core) and **WebGL 2.0** on WebAssembly. No multi-backend RHI abstraction is maintained.
- **Arbitrary Platform-Specific Binary Extensions**: Native `.dll`/`.so`/`.dylib` extensions (e.g., `window_frame.dll` in `Sword of AlterKnight`) cannot execute portably on other OSes or WebAssembly. `gmsrunner` provides an **Extension Bridge** with safe stubbing, built-in cross-platform shims for common extensions, and optional opt-in native FFI on matching desktop hosts.
- **IDE / Asset Compiler**: `gmsrunner` is a runtime only; compiling `.yyp`/`.gmx` project sources is out of scope.

---

## 2. Empirical Baseline from `references/`

Architecture choices are grounded directly in the workspace reference corpus (see [VERSION_COMPATIBILITY.md](VERSION_COMPATIBILITY.md) for the full breakdown):

| Reference Asset | Coverage & Architectural Role |
| --- | --- |
| `references/samples/` (`manifest.json`) | **82 real packages** across **WAD 8–17** (79 VM, 3 YYC; 76 Windows `data.win`, 2 Linux `game.unx`, 2 Android `game.droid`, 2 Apple/macOS `game.ios`), including **9 Butterscotch behavioral fixtures** across WAD 13, 16, and 17. |
| `references/runner-pseudocode/` | **13 Hex-Rays C listings** spanning WAD 8–17 Windows x86 runners plus standalone WAD 15 Windows x64 (with 22,049 PDB symbols & 4,028 struct definitions in `wad-15-windows-runner-x86_64.h`), WAD 16 GMS1 macOS x64, and WAD 17 GMS2 macOS x64. Ground truth for `RValue`, `YYObjectBase`, `CInstance`, `CCode`, `CRoom`, VM dispatch, and chunk loaders. |
| `references/assetcompiler/2026.1.1.30/` | Decompiled C# `GMAssetCompiler` (423 source files). Ground truth for modern WAD 17 serialization (`IFF.cs`, `WADSaver.cs`, `IFFSaver.cs`), VM opcode encoding (`eVM_Instruction.cs`, `eBreak.cs`, `GML2VM.cs`), and option/feature bitflags. |
| `references/runner/GameMaker-HTML5/` | Official JavaScript runtime (221 scripts). Clean, readable reference for GML built-in function semantics (`scripts/functions/`), room layers, sequences, particles, and WebGL batch rendering. |

Key empirical findings that directly shape the architecture:

1. **Binary Era Split at WAD 14 → 15**: WAD 8–14 store inline bytecode inside `CODE`, flat 12-byte `VARI`/`FUNC` tables, and legacy opcodes (`POP=0x41`, `CALL=0xDA`, `BRANCH=0xB7`, split comparison opcodes). WAD 15–17 use a shared bytecode pool with 20-byte `CODE` headers, count/header-prefixed `VARI`/`FUNC` + `CodeLocals`, unified `CMP=0x15`, and WAD 17 `BREAK` (`0xFF`) extended sub-opcodes (`-1` to `-11`).
2. **Sub-Version Diversity Inside WAD 8, 16, and 17**: Version bytes alone are insufficient. Early WAD 8 omits the 4-uint runtime version block in `GEN8`; WAD 16 spans both GMS 1.4 (`1.0.0.x`) and early GMS 2.0 (`2.0.0.0`); WAD 17 spans GMS 2.2 through 2026 LTS and must be discriminated via chunk presence (`TGIN`, `SEQN`, `ACRV`, `FEDS`, `FEAT`, `PSEM`/`PSYS`, `UILR`) and structural probes.
3. **Universal GLSL ES Shader Availability**: Across all 13 shader-using samples in the corpus (Windows, Linux, macOS, and Android; WAD 14–17), every shader embeds **GLSL ES 1.00** vertex and fragment source inside `SHDR`—even in Windows builds.
4. **Asset Format Diversity**: Textures use **PNG** (WAD 8–17) and **QOI / BZ2+QOI (`2zoq`)** (WAD 17 2022+). Audio spans embedded **WAV / OGG**, external companion **WAV / OGG / MP3**, external **`audiogroup*.dat`** IFF files, and both legacy `sound_*` (10 samples) and modern `audio_*` (39 samples) APIs. Legacy DnD `action_*` functions appear in the top 50 most-used symbols across the corpus.

---

## 3. High-Level Layered Architecture

`gmsrunner` is organized into strictly layered C++20 static libraries with unidirectional dependencies. Version-specific binary quirks are absorbed at the **Loader / Lowering boundary** so the VM, simulation runtime, and renderer operate on clean, normalized data structures.

```mermaid
flowchart TD
    subgraph Host["Host Applications (Thin Shells)"]
        NativeApp["gmsrunner\n(Windows / Linux / macOS)"]
        WasmApp["gmsrunner-wasm\n(Emscripten Shell + Canvas + IDBFS)"]
        CliApp["gmsrunner-cli\n(Headless Runner, WAD Inspector & Disassembler)"]
    end

    subgraph Engine["Engine Core (Platform-Independent C++20, namespace gms)"]
        Sim["gms_runtime\nGame Loop, Objects, Instances, Events,\nRooms/Layers, Collisions, Paths, Timelines,\nParticles, Sequences, UI Layers, Builtins"]
        VM["gms_vm\nCanonical Bytecode Interpreter, RValue,\nYYObjectBase, Hybrid RC+Cycle GC,\nScoping, Exceptions, Methods/Statics"]
        Wad["gms_wad\nIFF/WAD 8-17 Parser, FormatProfile Detector,\nAsset Decoder (PNG/QOI/BZ2/WAV/OGG),\nBytecode Linker & Normalizer"]
    end

    subgraph Subsystems["Domain Subsystems (namespace gms)"]
        Gfx["gms_gfx\nOpenGL 3.3 Core / WebGL 2.0 Renderer,\nGLSL ES->330 Translator, 2D Batcher,\nSurfaces, Cameras, Fonts/SDF, Legacy D3D"]
        Audio["gms_audio\nSoftware Mixer, Voice Pool, 3D Falloff,\nAudio Groups, WAV/OGG/MP3 Decoders"]
        Physics["gms_physics\nBox2D World, Fixtures, Joints (Optional per Room)"]
        Ext["gms_ext\nExtension Bridge, Built-in Shims, Safe Stubs"]
    end

    subgraph Platform["Platform Abstraction Layer (PAL, namespace gms)"]
        PAL["gms_platform\nSDL3 Window/Input/Gamepad/Audio Output,\nGL 3.3 Core & WebGL 2.0 Context,\nVirtualFileSystem (Native FS / MEMFS+IDBFS),\nAsync HTTP / Sockets, High-Res Clock"]
    end

    Host --> Sim
    Host --> PAL
    Sim --> VM
    Sim --> Wad
    Sim --> Gfx
    Sim --> Audio
    Sim --> Physics
    Sim --> Ext
    VM --> Wad
    Gfx --> PAL
    Audio --> PAL
    Wad --> PAL
```

### Core Architectural Principle: Normalize at Load Time

Rather than scattering `if (wad <= 14)` or `if (has_seqn && !has_feds)` checks across hot runtime loops:

1. **`FormatProfile` & `CompatFlags`** are computed once during package inspection.
2. **`gms_wad`** converts all versioned chunk layouts into a single normalized **`GameData`** asset graph.
3. **Bytecode Lowering & Linking** decodes WAD 8–14 or WAD 15–17 instructions once, resolves all intrusive `VARI`/`FUNC` linked-list patch chains into direct integer slot/symbol indices, and emits a **Canonical Internal Bytecode Stream**.
4. Runtime semantic differences (e.g., Copy-on-Write arrays, collision bbox rounding, `other` behavior, event ordering, legacy number/JSON parsing) are driven strictly by explicit boolean fields in `CompatFlags`.

---

## 4. Subsystem Design

### 4.1 Platform Abstraction Layer (`gms_platform`) & WebAssembly-First Model

All OS and browser interaction is isolated behind `gms_platform`:

- **Windowing, Events, Input & Audio Output**: Powered by **SDL3**, which natively supports Windows (Win32), Linux (X11/Wayland), macOS (Cocoa), and Emscripten (WebAssembly canvas, keyboard, mouse, touch, gamepad, and Web Audio stream).
- **Inverted, Steppable Frame Engine**:
  - `Engine` exposes `init()`, `load_package()`, `tick(double host_dt_sec)`, `render()`, and `shutdown()`.
  - **Native host**: Runs a precision frame-pacing loop (`room_speed` / `game_speed`, configurable sleep margin from `options.ini`, vsync).
  - **WebAssembly host**: Registers `emscripten_set_main_loop_arg` calling `Engine::tick()`, accumulating frame deltas so the browser event loop is never blocked.
  - Blocking GML dialogs (`show_message`, `get_string`) are routed through non-blocking platform adapters or handled cleanly in headless mode so WASM never deadlocks.
- **Virtual File System (`VirtualFileSystem`)**:
  - Mirrors GameMaker's two-zone sandbox:
    1. **Bundle Area (Read-Only)**: Main data file (`data.win`, `game.unx`, `game.ios`, `game.droid`), `options.ini`, `audiogroup*.dat`, companion external audio/fonts/JSON/datafiles. On POSIX/WASM, builds a **case-insensitive lookup index** over bundle files because Windows-authored games frequently mix filename casing.
    2. **Save / Working Area (Read-Write)**: Stores `ini_*`, `file_*`, `buffer_save`, `surface_save`, and `ds_*_write` artifacts. Maps to OS app-data/save directories on desktop and Emscripten **IDBFS** (IndexedDB-backed persistent storage) on WebAssembly.
  - Supports loading packages from a directory path, a single `.win`/`.unx`/`.ios`/`.droid` file, a `.zip`/`.apk` archive, or an in-memory buffer (for WASM fetch / drag-and-drop).
- **Concurrency Model**:
  - Core VM, simulation, and rendering are **strictly single-threaded**, avoiding mandatory `SharedArrayBuffer` / COOP+COEP browser header requirements on WebAssembly.
  - Audio mixing runs inside the platform audio callback (SDL3 audio stream / Web Audio Worklet).
  - Async I/O (HTTP, sockets, asset loading) pushes completion messages into a queue drained at the exact **Async Event** phase of the game loop.

---

### 4.2 WAD / IFF Loader & Format Detection (`gms_wad`)

#### Package Discovery & Container Parsing

- Parses the top-level `FORM` IFF container and builds a zero-copy chunk directory (`FourCC -> {offset, size}`).
- Validates `FORM` length, chunk bounds, and endianness (little-endian standard for all desktop/mobile/WASM targets).
- Supports companion IFF containers (`audiogroup1.dat`, `audiogroup2.dat`, …) loaded lazily or eagerly on `audio_group_load()`.

#### Two-Stage Format Profile Detection

1. **Header & Chunk Scan**:
   - Reads `GEN8` debug flag and `wad_version` byte (offset 1).
   - Handles early WAD 8 `GEN8` layout (88–124 bytes without the 4-uint runtime version block) by validating plausible `(major, minor, release, build)` bounds and `GEN8` total length before reading optional fields.
   - Records chunk presence bitmap (`SHDR`, `AGRP`, `GLOB`, `LANG`, `EMBI`, `TGIN`, `ACRV`, `SEQN`, `TAGS`, `FEDS`, `FEAT`, `PSEM`, `PSYS`, `UILR`, `GMEN`).
2. **Era & Compatibility Flag Resolution**:
   - Produces `FormatProfile` (`BytecodeEra::Legacy_8_14` vs `BytecodeEra::Modern_15_17`, `AssetEra::GMS1` / `GMS2_0` / `GMS2_3` / `GM2022_Plus` / `GM2023_Plus` / `GM2024_Plus`) and `CompatFlags` populated from `OPTN` flags (`YYOPTION_copyOnWriteEnabled`, `YYOPTION_collisionCompatibility`, `YYOPTION_ChangeEventOrder`, `YYOPTION_legacy_json_parsing`, `YYOPTION_legacy_number_conversion`, `YYOPTION_legacy_other_behaviour`, `YYOPTION_legacy_primitive_drawing`, etc.) and `FEAT` strings.

#### Unified In-Memory `GameData` Model

All versioned chunks lower into a clean, immutable asset store:

- **Strings (`STRG`)**: Interned UTF-8 string pool indexed by file offset and sequential ID.
- **Textures & Texture Pages (`TXTR`, `TPAG`, `TGIN`, `EMBI`)**: Decodes PNG, raw QOI (`qoif`), and BZip2-compressed QOI (`2zoq`) on demand or eagerly; preserves `TPAG` source/target rectangles and crop offsets.
- **Sprites (`SPRT`)**: Unifies GMS1 bitmap sprites, GMS2 playback-speed/frame-type sprites, nine-slice metadata, collision masks (separate/shared 1-bit bitmasks, bbox modes), and optional Spine/SWF descriptors.
- **Rooms (`ROOM`)**: Unifies GMS1 rooms (8 background slots, legacy tile lists, depth-sorted instances, 8 view slots) and GMS2 rooms (typed `RoomLayer` lists: Background, Instance, Asset, Tilemap, Path, Effect, Sequence, UI; GMS2 cameras) into a single layered room model where GMS1 rooms synthesize implicit layers from background/tile/instance depths.
- **Objects (`OBJT`), Scripts (`SCPT`, `GLOB`, `GMEN`), Timelines (`TMLN`), Paths (`PATH`), Fonts (`FONT`), Shaders (`SHDR`), Sounds (`SOND`, `AGRP`, `AUDO`)**: Normalized descriptors with resolved integer asset indices.
- **Modern Assets (`ACRV`, `SEQN`, `TAGS`, `FEDS`, `PSEM`, `PSYS`, `UILR`)**: Parsed into dedicated optional tables populated when chunks exist.

---

### 4.3 Bytecode Lowering & GML Virtual Machine (`gms_vm`)

#### Load-Time Bytecode Lowering & Linking

Instead of interpreting raw WAD-specific encodings at runtime:

1. **Patch Chain Resolution**: Walks every intrusive linked list in `VARI` and `FUNC` (both WAD 8–14 flat format and WAD 15–17 headered format with `instance_type` and `var_id`), resolving every variable and function call site to a dense integer `VarSlotId` or `FuncId`.
2. **Code Sub-Entry Sharing**: Maps GMS 2.3+ `CODE` sub-entries (multiple `CodeEntry` items sharing one parent bytecode buffer via `sub_offset`) and links `CodeLocals` tables.
3. **Opcode Normalization**: Decodes WAD 8–14 opcodes and WAD 15–17 opcodes (including `BREAK` `-1..-11` extended ops) into a compact, fixed-word **Canonical VM IR** (`VmInstruction`):
   - Uniform arithmetic/bitwise/unary/conversion ops (`ADD`, `SUB`, `MUL`, `DIV`, `REM`, `MOD`, `AND`, `OR`, `XOR`, `SHL`, `SHR`, `NEG`, `NOT`, `CONV`).
   - Uniform comparison (`CMP` with explicit `CmpOp`: `LT`, `LE`, `EQ`, `NE`, `GE`, `GT`).
   - Explicit stack & variable ops (`PUSH_IMM`, `PUSH_VAR`, `PUSH_LOCAL`, `PUSH_GLOBAL`, `PUSH_BUILTIN`, `POP_VAR`, `DUP`, `POPZ`).
   - Control flow (`JMP`, `JT`, `JF`, `PUSHENV`, `POPENV`, `CALL`, `CALLV`, `RET`, `EXIT`).
   - Modern array/struct/static/exception ops (`CHKINDEX`, `PUSHAF`, `POPAF`, `PUSHAC`, `SETOWNER`, `ISSTATICOK`, `SETSTATIC`, `SAVEAREF`, `RESTOREAREF`, `ISNULLISH`, `PUSHREF`).
4. **Disassembler**: Built-in canonical disassembler accessible via `gmsrunner-cli disasm` for inspecting lowered bytecode across any WAD version.

#### Value System (`RValue`) and Memory Management

- **`RValue` (16 bytes, portable across 32-bit WASM and 64-bit native)**:
  - Explicit 8-byte payload union (`double`, `int32_t`, `int64_t`, `bool`, `RefString*`, `RefArray*`, `YYObjectBase*`, `void*`, `AssetRef`) + `ValueKind` + `flags`. Avoids pointer-bit tagging so `wasm32` and `x86_64`/`arm64` share identical layout semantics.
- **Exact GML Semantics**:
  - Real truthiness threshold (`val >= 0.5`).
  - Real equality with configurable `math_get_epsilon()` (default `1e-5`).
  - Ref-counted immutable UTF-8 strings (`RefString`).
  - Dynamic arrays (`RefArray`) supporting:
    - Legacy GMS1/2 2D indexing (`arr[i, j]`) and 1D auto-resize on write.
    - **Copy-on-Write (CoW)** owner tracking (`owner` ID + `SetOwner` / `PushAC` / `SaveARef` / `RestoreARef`) toggled cleanly by `CompatFlags::copy_on_write`.
    - GMS 2.3+ reference-semantics nested arrays and `array_*` standard library.
- **Objects, Structs, Methods & Hybrid Garbage Collector**:
  - Unified `YYObjectBase` hierarchy: `Instance`, `GlobalScope`, `StructObject` (with prototype/static chain), `MethodObject` (bound `self` + `CodeId`), and `StaticScope`.
  - **Hybrid Reference Counting + Mark-and-Sweep Cycle Collector**: Immediate reclamation for acyclic strings/arrays/structs, with threshold-based mark-and-sweep over tracked `YYObjectBase` and `RefArray` nodes to reclaim cyclic struct/method graphs (matching GMS 2.3+ behavior).
- **Execution Engine**:
  - Explicit operand stack (`std::vector<RValue>`), call-frame stack (`CallFrame`), local variable frames, `with` environment stack (`EnvFrame` snapshotting instance IDs to remain safe under creation/destruction during iteration), and structured exception handler stack (`TryFrame` for `@@try_hook@@`, `@@try_unhook@@`, `@@throw@@`, `@@finish_catch@@`, `@@finish_finally@@`, and stack unwinding).
  - Registers all 16+ internal compiler hooks (`@@NewGMLObject@@`, `@@NewGMLArray@@`, `@@This@@`, `@@Other@@`, `@@Global@@`, `@@NullObject@@`, `@@SetStatic@@`, `@@CopyStatic@@`, `@@GetInstance@@`, `@@string@@`, `@@array_get@@`, `@@try_*@@`, `@@finish_*@@`, `@@throw@@`) as first-class VM intrinsics.
  - Dispatch uses computed-goto (`&&label`) on Clang/GCC/Emscripten with a clean standard `switch` fallback on MSVC.

---

### 4.4 Runtime Simulation Engine (`gms_runtime`)

#### Instance, Object & Room Management

- **Object Graph**: Precomputes ancestor chains and descendant object sets for O(1) `object_is_ancestor()` and fast `with (obj_parent)` / collision queries (preserving exact object-index iteration order).
- **Instance Pool & Lists**:
  - Monotonic instance IDs starting at `100001` (preserving room-baked instance IDs from `ROOM`).
  - Active and deactivated instance lists, per-object instance lists (direct + recursive), creation-order tracking, and deferred destruction queue (`marked` flag) so destroying instances mid-event never invalidates active iterators.
- **Unified Layer / Depth Pipeline**:
  - Every room manages ordered `RoomLayer` entries (Background, Instance, Tilemap, Asset, Path, Effect, Sequence, UI).
  - GMS1 rooms and dynamically changed `instance.depth` values integrate seamlessly through managed depth-bucket layers, preserving both GMS1 depth-order guarantees and GMS2 explicit layer APIs (`layer_*`).

#### Canonical GameMaker Frame Lifecycle

Each `Engine::tick()` executes one deterministic game step matching the official runner event order (respecting `CompatFlags::change_event_order`):

1. **Frame Begin & Input Snapshot**: Poll SDL3 events; compute keyboard/mouse/gamepad `held`, `pressed`, and `released` edge states; update `delta_time` and `current_time`.
2. **Room Transition Check**: If `room_goto` / `room_restart` is pending, run `Room End`, preserve `persistent` instances, tear down non-persistent room state, instantiate new room objects (`Create` → Instance Creation Code → `Game Start` on first room → `Room Start` → Room Creation Code).
3. **Begin Step** event (`EVENT_STEP_BEGIN`).
4. **Async Events**: Drain HTTP, Networking, Audio, Dialog, and System async event queues (`async_load` `ds_map`).
5. **Alarms**: Decrement `alarm[0..11]` where `>= 0`; fire `EVENT_ALARM` when reaching `0` (setting to `-1` prior to dispatch).
6. **Input Events**: Keyboard, Key Press, Key Release, Mouse (global & instance-local), Gesture.
7. **Normal Step** event (`EVENT_STEP_NORMAL`).
8. **Built-In Motion, Paths, Timelines & Physics**:
   - Advance timelines (`timeline_position += timeline_speed`).
   - Advance path followers (`path_position`), fire `Path End` triggers.
   - Apply `friction`, `gravity`/`gravity_direction`, update `xprevious`/`yprevious`, integrate `hspeed`/`vspeed` (for non-physics instances).
   - Step `Box2D` physics world if enabled on current room and sync `phy_*` transforms.
9. **Collision Pass**:
   - Broad-phase spatial grid / AABB index over active collidable instances.
   - Narrow-phase checks (AABB, rotated OBB/SAT, ellipse, diamond, and transformed 1-bit pixel masks, respecting `CompatFlags::collision_compatibility`).
   - Perform `solid` rollback to `(xprevious, yprevious)` before dispatching `EVENT_COLLISION`.
10. **Other & Animation Triggers**: Boundary/view intersection & exit events, `No More Lives` / `No More Health` edge triggers, sprite animation advance (`image_index += image_speed`, normalized for GMS1 frames/step vs GMS2 FPS/frames-per-game-frame) & `Animation End`.
11. **End Step** event (`EVENT_STEP_END`).
12. **Deferred Cleanup**: Execute `Destroy` and `Clean Up` events on marked instances and unlink them.
13. **Draw Pipeline**:
    - `Pre-Draw`
    - For each active View / Camera (binding `application_surface` when enabled):
      - `Draw Begin` → Depth-sorted layers (`Background`, `Tilemap`, `Asset`, `Instance` `Draw` or default `draw_self()`, `Sequence`, `Effect`, `Particle`) → `Draw End`
    - `Post-Draw` (automatic `application_surface` blit to window backbuffer with aspect-ratio / keep-aspect scaling unless disabled)
    - `Draw GUI Begin` → `Draw GUI` → `Draw GUI End`

#### Built-in GML Function & Variable Registry

- **Table-Driven Registration**: Mirrors the official runner's `Function_Add` and `Variable_BuiltIn_Add` registries:
  - Functions are registered into a fast lookup table keyed by name and bound to dense `FuncId`s at WAD load time—zero string hashing during VM execution.
  - Built-in instance and global variables (`x`, `y`, `sprite_index`, `room`, `view_xview`, `alarm`, etc.) register typed getter/setter thunks bound to negative/reserved `VarSlotId`s at load time.
- **Modular Function Suites**: Organized by domain (`math`, `string`, `instance`, `object`, `room`, `layer`, `camera`, `graphics`, `sprite`, `surface`, `shader`, `vertex`, `matrix`, `d3d`, `collision`, `motion_planning`, `path`, `timeline`, `audio`, `sound_legacy`, `ds`, `buffer`, `file_ini`, `particle`, `physics`, `sequence`, `struct_array`, `action_dnd`, `io_gamepad`, `window_os`, `http_network`, `debug`).

---

### 4.5 Graphics & Shader Architecture (`gms_gfx`)

Rendering is built directly on the common **OpenGL 3.3 Core / WebGL 2.0 (OpenGL ES 3.0)** feature intersection—eliminating RHI boilerplate while guaranteeing uniform behavior across all four target platforms.

| Platform | Context Profile | GL Header / Loader | Shader Target |
| --- | --- | --- | --- |
| **Windows** | OpenGL 3.3 Core | `glad` (GL 3.3 Core) | **GLSL 330 Core** (translated from `SHDR` GLSL ES 1.00) |
| **Linux** | OpenGL 3.3 Core | `glad` (GL 3.3 Core) | **GLSL 330 Core** (translated from `SHDR` GLSL ES 1.00) |
| **macOS** | OpenGL 3.3 Core (via macOS GL 4.1 Core context) | `glad` (GL 3.3 Core) | **GLSL 330 Core** (translated from `SHDR` GLSL ES 1.00) |
| **WebAssembly** | WebGL 2.0 (via Emscripten) | `<GLES3/gl3.h>` | Native **GLSL ES 1.00** (and GLSL ES 3.00 es for internal shaders) |

**Common Subset Discipline**:
- Use only features shared cleanly by OpenGL 3.3 Core and WebGL 2.0: VAOs, VBOs, FBOs (color + depth/stencil renderbuffers), 2D textures, explicit attribute locations, standard uniforms, separate blend modes, scissor, depth/stencil state.
- Avoid GL 3.3 features absent from WebGL 2.0 (geometry shaders, 1D textures, `glPolygonMode`, `GL_QUADS`, client-side vertex arrays).
- Wrap GL state behind a lightweight `GLStateCache` (avoiding redundant `glUseProgram`, `glBindTexture`, `glBlendFuncSeparate`, `glBindFramebuffer`, and `glBindVertexArray` calls).

#### Shader Pipeline

1. **WebAssembly (WebGL 2.0)**: Compiles `SHDR` GLSL ES 1.00 vertex/fragment sources natively in the browser—zero multi-MB shader compiler bloat in `.wasm`.
2. **Desktop (Windows / Linux / macOS OpenGL 3.3 Core)**: A compact, deterministic **GLSL ES 1.00 → GLSL 330 Core** source translator handles the well-defined delta:
   - Strips/adapts `precision` qualifiers, inserts `#version 330 core`.
   - Rewrites `attribute` → `in`, vertex `varying` → `out`, fragment `varying` → `in`, `texture2D`/`texture2DProj`/`textureCube` → `texture`/`textureProj`.
   - Rewrites `gl_FragColor` → explicit `out vec4 _gm_FragColor`.
   - Injects standard GameMaker built-in uniform/attribute declarations (`gm_Matrices`, `gm_BaseTexture`, `gm_AlphaTestEnabled`, `gm_AlphaRefValue`, `gm_FogStart`, `gm_RcpFogRange`, `gm_FogColour`, `gm_Lights_*`, `in_Position`, `in_Colour`, `in_TextureCoord`, `in_Normal`).
   - Binds standard vertex attribute locations consistently across all user and built-in shaders.

#### High-Level Rendering Features

- **Dynamic 2D Batch Renderer (`BatchRenderer`)**: Accumulates triangles for sprites, stretched/9-slice sprites, tilemaps, bitmap/SDF text glyphs, particles, and 2D primitives (`draw_rectangle`, `draw_circle`, `draw_primitive_*`) into a streaming VBO; automatically flushes only on texture, shader, blend mode, matrix, or FBO change.
- **Surfaces & Application Surface**: FBO-backed `surface_*` API with consistent coordinate / Y-flip handling between the default backbuffer and offscreen FBOs.
- **Fonts**: Bitmap atlas fonts (`FONT` glyph tables), dynamic TrueType font rasterization via `stb_truetype` (`font_add`), and SDF font rendering (`__yy_sdf_shader` / SDF spread uniforms).
- **Custom Vertex Buffers & Legacy D3D**: Full `vertex_format_*` / `vertex_create_buffer*` / `matrix_*` support, plus a built-in default 3D shader implementing legacy `d3d_*` fixed-function lighting, fog, culling, projection, and 3D models (`d3d_model_*`).

---

### 4.6 Audio Architecture (`gms_audio`)

- **Unified Software Mixer (`AudioMixer`)**: Renders mixed float32 PCM into a single stereo output stream provided by **SDL3 Audio**, guaranteeing identical mixing, pitch shifting, gain interpolation, track-position reporting, and 3D spatialization across Windows, Linux, macOS, and WebAssembly.
- **Decoders**: Lightweight C/C++ decoders for **WAV** (`dr_wav`), **OGG Vorbis** (`stb_vorbis`), and **MP3** (`dr_mp3`) supporting both in-memory static buffers (`AUDO` / `audiogroup*.dat`) and streaming from VFS for large music tracks.
- **Dual API Compatibility**:
  - Modern **`audio_*`** engine: sound instances, emitters, listener orientation, falloff models, gain fading, pitch, sync groups, audio groups (`AGRP`), and audio buffers (`audio_create_buffer_sound`).
  - Legacy **`sound_*`** compatibility facade (WAD 8–13): maps `sound_play`, `sound_loop`, `sound_stop`, `sound_volume`, `sound_fade`, etc. onto the same underlying voice pool.

---

### 4.7 Physics, Particles, Sequences, UI Layers & Extensions

- **Physics (`gms_physics`)**: Integrates **Box2D** behind `PhysicsWorld`. Instantiated per room only when `room.physics_world == true`; bridges `OBJT` physics properties, fixtures, joints, collision events, and `phy_*` built-in instance variables.
- **Particles**: Supports both procedural GMS1/GMS2 `part_system_*` / `part_type_*` / `part_emitter_*` APIs and WAD 17 asset-defined `PSEM` / `PSYS` chunks.
- **Sequences & Animation Curves (`SEQN`, `ACRV`)**: Evaluates Bezier/linear/Catmull-Rom animation curves and sequence tracks (graphic, sprite, instance, sound, text, broadcast messages) integrated into `RoomLayer`.
- **UI Layers (`UILR`)**: Integrates **Yoga** (git submodule) to resolve WAD 17 2024+ UI layer flexbox node trees.
- **Extension Bridge (`gms_ext`)**:
  - GML-based extensions execute automatically as compiled VM bytecode.
  - Native extension calls (`EXTN`) dispatch through `ExtensionRegistry`:
    1. Built-in cross-platform shims (e.g., common window/utility extensions).
    2. Optional opt-in native shared library loader (`dlopen`/`LoadLibrary`) on matching desktop hosts when explicitly enabled by CLI flag (`--allow-native-extensions`).
    3. Safe default stubbing returning zero/empty string with a one-time warning log so non-critical native DLLs never block cross-platform playability.

---

## 5. Code Conventions, Layout & Build Architecture

### 5.1 Project Conventions

- **Project Name**: `gmsrunner`
- **Language Standard**: C++20 (`CMAKE_CXX_STANDARD 20`, extensions off).
- **Namespace**: Single unified namespace **`namespace gms`** across all engine libraries and application code (internal linkage helpers use anonymous namespaces inside `.cpp` files; no deeply nested sub-namespaces).
- **Header / Source Co-location**: `.h` and `.cpp` files live side-by-side inside each module directory under `src/` (e.g., `src/vm/rvalue.h` and `src/vm/rvalue.cpp`), with `src/` added as the target include root so includes read cleanly as `#include "vm/rvalue.h"`.
- **Build & Dependency Management**: **CMake (3.25+) + Git Submodules** under `third_party/`, ensuring offline-friendly, pinned, reproducible builds across Windows, Linux, macOS, and Emscripten.
- **Testing Policy**: Automated unit/integration test suites are **not** authored unless explicitly requested. Validation is performed via built-in CLI tools (`gmsrunner-cli inspect`, `gmsrunner-cli disasm`, headless execution) and running target game packages directly.

### 5.2 Proposed Directory Structure

```text
gmsrunner/
├── CMakeLists.txt
├── CMakePresets.json              # windows-msvc, linux-gcc/clang, macos, wasm-emscripten
├── .gitmodules                    # Pinned third-party dependencies
├── cmake/                         # Compiler flags, Emscripten link options, helper macros
├── docs/
│   ├── ARCHITECTURE.md            # This document
│   ├── VERSION_COMPATIBILITY.md   # WAD 8-17 format & empirical corpus specification
│   └── ROADMAP.md                 # Phased milestones & sample verification targets
├── third_party/                   # Git submodules (SDL3, glad, stb, dr_libs, bzip2, miniz, box2d, yyjson, yoga)
├── src/
│   ├── core/                      # log.h/.cpp, result.h, binary_reader.h/.cpp, utf8.h/.cpp, math_utils.h
│   ├── platform/                  # platform.h/.cpp, sdl_host.h/.cpp, vfs.h/.cpp, clock.h/.cpp, net.h/.cpp
│   ├── wad/                       # iff_parser.h/.cpp, format_profile.h/.cpp, game_data.h/.cpp,
│   │                              # chunk_*.h/.cpp, image_decoder.h/.cpp, bytecode_linker.h/.cpp
│   ├── vm/                        # instruction.h/.cpp, disassembler.h/.cpp, rvalue.h/.cpp,
│   │                              # yy_object.h/.cpp, gc.h/.cpp, vm.h/.cpp, vm_intrinsics.h/.cpp
│   ├── runtime/                   # engine.h/.cpp, instance.h/.cpp, object.h/.cpp, room.h/.cpp,
│   │                              # layer.h/.cpp, collision.h/.cpp, path.h/.cpp, timeline.h/.cpp,
│   │                              # particle.h/.cpp, sequence.h/.cpp, ui_layer.h/.cpp,
│   │                              # builtins/ (builtin_registry.h/.cpp, builtin_math.h/.cpp, ...)
│   ├── gfx/                       # gl_context.h/.cpp, gl_state.h/.cpp, shader_translator.h/.cpp,
│   │                              # batch_renderer.h/.cpp, surface.h/.cpp, font_renderer.h/.cpp,
│   │                              # camera.h/.cpp, d3d_emulator.h/.cpp
│   ├── audio/                     # audio_mixer.h/.cpp, audio_decoder.h/.cpp, sound_manager.h/.cpp
│   ├── physics/                   # physics_world.h/.cpp, physics_body.h/.cpp
│   ├── ext/                       # extension_registry.h/.cpp, shims_*.h/.cpp
│   └── apps/
│       ├── desktop/               # main_desktop.cpp (gmsrunner)
│       ├── wasm/                  # main_wasm.cpp + shell.html (gmsrunner-wasm)
│       └── cli/                   # main_cli.cpp (gmsrunner-cli: inspect, disasm, headless run)
└── references/                    # Read-only reference corpus & decompilations (git-ignored)
```

### 5.3 Third-Party Dependencies (Git Submodules in `third_party/`)

Every submodule must compile cleanly under MSVC, GCC, Clang, and Emscripten (`em++`):

| Responsibility | Git Submodule | Notes |
| --- | --- | --- |
| Window, Input, Gamepad, GL Context, Audio Output | **SDL3** (`libsdl-org/SDL`) | Official support for Win32, X11/Wayland, macOS, and Emscripten. |
| Desktop OpenGL 3.3 Core Loader | **glad** (generated GL 3.3 Core C source committed or submodule) | Desktop only; Emscripten uses native `<GLES3/gl3.h>`. |
| PNG / TrueType / OGG Decoding | **stb** (`nothings/stb`: `stb_image.h`, `stb_truetype.h`, `stb_vorbis.c`) | Header-only / single C file; zero external deps. |
| WAV / MP3 Decoding | **dr_libs** (`mackron/dr_libs`: `dr_wav.h`, `dr_mp3.h`) | Single-header decoders; trivial WASM build. |
| BZip2 (for WAD 17 `2zoq` textures) | **bzip2** | Lightweight C library paired with internal ~150 LOC QOI decoder. |
| Compression (`zlib` / `.zip` bundles) | **miniz** (`richgel999/miniz`) | Used by `buffer_compress`, `.zip` bundle loading, PNG deflate if needed. |
| 2D Physics | **Box2D** (`erincatto/box2d`) | Matches official GM Box2D physics model; clean CMake + WASM build. |
| JSON (`json_encode`/`decode`, manifest) | **yyjson** (`ibireme/yyjson`) | Pure C, tiny binary size, very fast, zero C++ template bloat. |
| Flexbox UI Layers (Phase 6) | **Yoga** (`facebook/yoga`) | Matches official GM `UILR` layout engine. |

---

## 6. Key Architectural Decisions & Trade-Offs

| Decision | Chosen Approach | Alternative Considered | Rationale |
| --- | --- | --- | --- |
| **Multi-Version VM Execution** | Lower WAD 8–14 & 15–17 bytecode to a **Canonical Internal IR** at load time | Branch on WAD version inside the VM dispatch loop | Keeps the hot VM loop simple, fast, and clean; gives uniform disassembly and debugging across all WAD versions. |
| **Graphics Stack** | Direct **OpenGL 3.3 Core (Desktop) + WebGL 2.0 (WASM)** | Multi-backend RHI (Vulkan / Metal / WebGPU) | All sample shaders embed GLSL ES 1.00; WebGL 2.0 compiles them natively without multi-MB WASM compiler overhead, and OpenGL 3.3 Core covers Windows, Linux, and macOS cleanly with minimal code complexity. |
| **Dependency Management** | **CMake + Git Submodules** (`third_party/`) | `FetchContent` or `vcpkg` | Deterministic pinned versions, offline builds, zero external package-manager setup across Windows/Linux/macOS/Emscripten. |
| **Namespace & File Layout** | Unified `namespace gms`, co-located `.h`/`.cpp` under `src/<module>/` | Split `include/` + `src/` with nested namespaces | Faster navigation, less boilerplate, simpler CMake targets. |
| **GMS 2.3+ Memory Management** | **Hybrid Ref-Count + Mark-and-Sweep Cycle GC** | Pure ref-counting or pure tracing GC | Matches official GMS 2.3+ behavior; reclaims cyclic struct/method graphs while keeping deterministic cleanup for acyclic resources. |
| **WASM Concurrency** | **Single-threaded core + steppable `tick()`** | Emscripten pthreads + `SharedArrayBuffer` | Works on any static web host without COOP/COEP headers; deterministic frame execution. |
| **Audio Mixing** | **Engine-owned software mixer** fed into SDL3 audio stream | Platform-native high-level audio graphs | Identical pitch, gain ramp, track-position, and 3D falloff semantics on Windows, Linux, macOS, and WASM. |

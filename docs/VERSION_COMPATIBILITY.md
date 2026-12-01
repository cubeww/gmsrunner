# gmsrunner — Multi-Version Format & Compatibility Matrix

This document codifies the empirical binary, bytecode, asset, and semantic variations observed across the **82 GameMaker Studio samples (WAD 8–17)** in `references/samples/`, cross-referenced with `references/runner-pseudocode/` and `references/assetcompiler/2026.1.1.30/`.

---

## 1. Corpus Overview & Platform Coverage

- **Total samples**: 82 (79 VM bytecode packages + 3 YYC native packages).
- **WAD versions present**: WAD 8 through WAD 17 (WAD 6 and 7 are currently absent from the corpus and treated as future extension targets).
- **Package formats observed**:
  - Windows: `data.win` (76 samples)
  - Linux: `assets/game.unx` (2 samples: `Spelunky Classic HD 1.1.7`, `1.2.2`)
  - Android: `assets/game.droid` (2 samples: `Spelunky Classic HD 1.1.7`, `1.2.2`)
  - macOS / Apple: `*.app/Contents/Resources/game.ios` or standalone `game.ios` (2 samples: `Sonic Time Twisted 1.1.2`, `butterscotch-path-test`)
  - Companion external files: `options.ini`, `audiogroup*.dat` (IFF audio archives), external `.ogg`/`.mp3`/`.wav`, `.ttf`, `.png`, `.json`, `.obj`/`.mtl`, and platform native extensions (e.g., `window_frame.dll`).
- **YYC-only samples (no `CODE`/`VARI`/`FUNC` chunks)**:
  - `wad-17/paze/data.win`
  - `wad-17/spread-a-smile/data.win`
  - `wad-17/valkyrie/data.win`
  - These remain valuable **WAD asset parser test fixtures** (covering `TGIN`, `ACRV`, `SEQN`, `TAGS`, `FEDS`, `SHDR`, `audiogroup*.dat`), while runtime execution rejects YYC-only packages cleanly with an explicit diagnostic.

---

## 2. WAD Era & Chunk Evolution (WAD 8 → WAD 17)

All GameMaker data files share a top-level little-endian IFF container:

```text
"FORM" (4B) | total_size (u32)
  ├── Chunk FourCC (4B) | chunk_size (u32) | payload[chunk_size]
  └── ...
```

### 2.1 Chunk Presence Matrix by WAD Version

| WAD | Samples | Typical Runtime (`GEN8`) | `GEN8` Size | Bytecode Era | New / Notable Chunks Observed |
| --- | ---: | --- | --- | --- | --- |
| **8** | 5 | None (early) – `1.0.0.450` | 88–124 B | Legacy (v8–14) | Base 20 chunks: `GEN8`, `OPTN`, `EXTN`, `SOND`, `SPRT`, `BGND`, `PATH`, `SCPT`, `FONT`, `TMLN`, `OBJT`, `ROOM`, `DAFL`, `TPAG`, `CODE`, `VARI`, `FUNC`, `STRG`, `TXTR`, `AUDO`. Early builds omit the 4-uint runtime version tuple in `GEN8`. |
| **9** | 3 | `1.0.0.527` – `1.0.0.560` | 116–124 B | Legacy (v8–14) | Same 20 chunks; `GEN8` includes `(major, minor, release, build)` at offset 44. |
| **10** | 3 | `1.0.0.609` – `1.0.0.750` | 124–168 B | Legacy (v8–14) | Same 20 chunks. |
| **11** | 10 | `1.0.0.754` – `1.0.0.844` | 120–188 B | Legacy (v8–14) | Same 20 chunks; new `audio_*` begins appearing alongside legacy `sound_*`. |
| **12** | 5 | `1.0.0.867` – `1.0.0.872` | 128–224 B | Legacy (v8–14) | Same 20 chunks. |
| **13** | 11 | `1.0.0.929` – `1.0.0.1380` | 132–196 B | Legacy (v8–14) | Introduces **`SHDR`** (9/11 samples). Embedded OGG audio appears in `AUDO`. |
| **14** | 6 | `1.0.0.1567` – `1.0.0.1657` | 136–184 B | Legacy (v8–14) | Introduces **`AGRP`** (Audio Groups). Special sprite sentinel (`0xFFFFFFFF`, e.g., Spine/SWF) begins appearing in `SPRT`. |
| **15** | 4 | `1.0.0.1690` – `1.0.0.1763` | 140–176 B | **Modern (v15–17)** | **Major VM binary format break** (`CODE`/`VARI`/`FUNC` + opcodes). Introduces **`GLOB`** and **`LANG`** (in `1.0.0.1763`). |
| **16** | 11 | `1.0.0.1772`–`9999` **and** `2.0.0.0` | 136–352 B | Modern (v15–17) | **Dual era**: GMS 1.4 (`1.0.0.x`) and early GMS 2.0 (`2.0.0.0`: `Squire`, `Switch and Stack`, adding **`EMBI`**, GMS2 room layers, tilemaps, cameras, and GMS2 sprite headers). |
| **17** | 24 | `2.0.0.0` (all sub-eras) | 208–336 B | Modern (v15–17+) | Progressive sub-eras detected via marker chunks: **`TGIN`** (2.2+), **`ACRV` / `SEQN` / `TAGS`** (2.3+), **`FEDS`** & **`2zoq` BZ2+QOI textures** (2022.1+), **`FEAT`** (2022.8+), **`PSEM` / `PSYS`** (2023.2+), **`UILR`** (2024.13+), plus `GMEN` in 2026 compiler. |

---

## 3. FormatProfile & CompatFlags Detection Rules

Because WAD 8, WAD 16, and WAD 17 each contain structurally distinct sub-formats, `gms_wad` computes a deterministic `FormatProfile` during container scan:

### 3.1 Structural Detection Hierarchy

1. **WAD Byte (`GEN8[1]`)**:
   - `<= 14`: `BytecodeEra::Legacy_8_14` (inline `CODE`, flat `VARI`/`FUNC`, legacy opcodes).
   - `>= 15`: `BytecodeEra::Modern_15_17` (pooled `CODE`, headered `VARI`/`FUNC` + `CodeLocals`, modern opcodes).
2. **Early WAD 8 `GEN8` Probe**:
   - If `wad == 8`, inspect offset 44 (`major, minor, release, build`). Early WAD 8 builds lack this 16-byte tuple (offset 44 instead holds window width/height such as `640`, `768`, `480`, `800`). Validate `(major <= 2 && minor <= 10)` + remaining `GEN8` size before parsing extended header fields.
3. **GMS 1 vs GMS 2 Discrimination (Critical for WAD 16)**:
   - `GEN8.major >= 2` OR presence of `EMBI` / `TGIN` → `AssetEra::GMS2_0` or newer (GMS2 `ROOM` layer format, GMS2 `SPRT` header with `0xFFFFFFFF` sentinel + playback speed, `OPTN` v2, GMS2 `BGND`/tileset format, `FONT` GMS2 extensions).
4. **WAD 17 Sub-Era Markers**:
   - `TGIN` present → GMS 2.2+ (`TXTR` / `TGIN` group links).
   - `SEQN` / `ACRV` / `TAGS` present → GMS 2.3+ (structs, methods, `CODE` sub-functions sharing bytecode blobs, `SPRT` nine-slice v3, `OBJT` GMS 2.3 fields, `ROOM` sequence layers, `FUNC` locals layout, `BREAK` extended opcodes).
   - `FEDS` present → GM 2022.1+ (filter/effect layers, `TXTR` header extension supporting QOI / BZ2+QOI `2zoq`, `ROOM` effect layers).
   - `FEAT` present → GM 2022.8+ (feature flag string list, e.g., `nullish`, `audio-fx`, `filt+fx`, `svg`, `strip_unused_assets`).
   - `PSEM` / `PSYS` present → GM 2023.2+ (particle system assets, typed `Ref` values, `PushRef` break opcode).
   - `UILR` present → GM 2024.13+ (UI layers with Flexbox layout).
5. **Runtime Behavioral `CompatFlags` (from `OPTN` 64-bit flags in `WADSaver.cs`)**:
   - `copy_on_write_enabled` (`1 << 29`)
   - `collision_compatibility` (`1 << 27`)
   - `change_event_order` (`1 << 23`)
   - `legacy_json_parsing` (`1 << 30`)
   - `legacy_number_conversion` (`1 << 31`)
   - `legacy_other_behaviour` (`1 << 32`)
   - `audio_error_behaviour` (`1 << 33`)
   - `allow_instance_change` (`1 << 34`)
   - `legacy_primitive_drawing` (`1 << 35`)
   - `disable_sandbox` (`1 << 28`)

---

## 4. VM Bytecode & Metadata Differences

### 4.1 `CODE`, `VARI`, and `FUNC` Container Layout

| Chunk | WAD 8–14 (`Legacy_8_14`) | WAD 15–17 (`Modern_15_17`) |
| --- | --- | --- |
| **`CODE`** | Pointer table → entry: `name_ptr (u32)`, `length (u32)`, followed immediately by inline bytecode bytes. | Pointer table → contiguous bytecode pool + 20-byte headers: `name_ptr (u32)`, `length (u32)`, `locals_count (u16)`, `args_and_flags (u16)`, `rel_blob_offset (i32)`, `sub_offset (u32)`. GMS 2.3+ sub-functions share parent blobs via `sub_offset > 0`. |
| **`VARI`** | Flat array of 12-byte entries (`name_ptr`, `occurrences`, `first_addr`) spanning the chunk length. | 12-byte header (`var_count1`, `var_count2`, `max_local_var_count`) + 20-byte entries (`name_ptr`, `instance_type (i32)`, `var_id (i32)`, `occurrences`, `first_addr`). |
| **`FUNC`** | Flat array of 12-byte entries (`name_ptr`, `occurrences`, `first_addr`). | `func_count (u32)` + 12-byte entries, followed by `code_locals_count (u32)` + per-code local variable name/index lists. |

### 4.2 Instruction Encoding Shifts

| Operation | WAD 8–14 | WAD 15–17 (`eVM_Instruction.cs`) |
| --- | --- | --- |
| `CONV`, `MUL`, `DIV`, `REM`, `MOD`, `ADD`, `SUB`, `AND`, `OR`, `XOR`, `NEG`, `NOT`, `SHL`, `SHR` | Opcodes `0x03`–`0x10` | Opcodes `0x07`–`0x14` |
| Comparisons (`<`, `<=`, `==`, `!=`, `>=`, `>`) | 6 separate opcodes (`0x11`–`0x16`) | Unified `SET`/`CMP` (`0x15`) with condition code in byte 1 |
| `POP` | `0x41` (and `0x42` / `POPV`) | `0x45` (`eVMI_POP`), `0x05` (`eVMI_POPV`) |
| `DUP` | `0x82` | `0x86` (`eVMI_DUP`) |
| `PUSH` variants | `0xC0` (`PUSH`), `0x80` (`PUSHV`) | `0xC0` (`PUSH`), `0xC1` (`PUSH_LOCAL`), `0xC2` (`PUSH_GLOBAL`), `0xC3` (`PUSH_BUILTIN`), `0x84` (`PUSH_IMMEDIATE`) |
| Branches (`B`, `BT`, `BF`, `PUSHENV`, `POPENV`) | `0xB7`, `0xB8`, `0xB9`, `0xBB`, `0xBC` | `0xB6`, `0xB7`, `0xB8`, `0xBA`, `0xBB` |
| Calls & Return (`CALL`, `CALLV`, `RET`, `EXIT`, `POPZ`) | `0xDA`, `0x9A`, `0x9D`, `0x9E`, `0x9F` | `0xD9`, `0x99`, `0x9C`, `0x9D`, `0x9E` |
| Extended `BREAK` (`0xFF`) sub-opcodes | Debugger / break only | `eBreak.cs` signals `-1` (`ChkIndex`) through `-11` (`PushRef`): `PushAF`, `PopAF`, `PushAC`, `SetOwner`, `IsStaticOK`, `SetStatic`, `SaveARef`, `RestoreARef`, `IsNullish`, `PushRef` |

### 4.3 Internal VM Compiler Hooks Observed in Samples

All 16 `@@...@@` intrinsic calls found across the WAD 16–17 sample corpus must be supported by `gms_vm`:

- Object / Array / Scope construction: `@@NewGMLArray@@`, `@@NewGMLObject@@`, `@@This@@`, `@@Other@@`, `@@Global@@`, `@@NullObject@@`, `@@GetInstance@@`
- Static initialization: `@@SetStatic@@`, `@@CopyStatic@@`
- Structured exception handling: `@@try_hook@@`, `@@try_unhook@@`, `@@throw@@`, `@@finish_catch@@`, `@@finish_finally@@`
- Formatting & indexing helpers: `@@string@@`, `@@array_get@@`

---

## 5. Asset Format & Subsystem Usage in Corpus

### 5.1 Textures, Shaders, and Audio

- **Textures (`TXTR`)**:
  - WAD 8–16: 100% **PNG**.
  - WAD 17: **PNG** and **BZ2+QOI (`2zoq`)** (plus raw QOI `qoif` supported by `GMAssetCompiler 2026`).
- **Shaders (`SHDR`)**:
  - Present in 13 samples spanning WAD 14, 16, and 17 across Windows, macOS, Linux, and Android.
  - **100% of shaders in the corpus have `type = 1` (GLSL ES) and embed non-empty GLSL ES 1.00 vertex & fragment sources**, alongside desktop GLSL on desktop builds and HLSL9/HLSL11 on Windows builds.
  - Built-in SDF font shader (`__yy_sdf_shader`) appears in WAD 17 (`Bouncy Golf`).
- **Audio (`AUDO`, `SOND`, `AGRP`)**:
  - Embedded `AUDO` contains **WAV (RIFF)** (WAD 8–17), **OGG Vorbis** (WAD 13–17), or empty placeholders referencing external `.mp3`/`.ogg`/`.wav` files (WAD 8–13).
  - External audio groups (`audiogroup1.dat`, `audiogroup2.dat`) appear in WAD 17 samples (`Paze`, `Valkyrie`, etc.) and `AGRP` metadata in WAD 14–17.
  - API usage across the 79 VM samples: **39 samples use `audio_*`**, **10 samples use legacy `sound_*`**.

### 5.2 Empirical Subsystem Usage Across 79 VM Samples

| Subsystem | Sample Count | Representative Samples |
| --- | ---: | --- |
| Core 2D Sprites, Text, Input, Rooms, Instances | ~79 / 79 | All VM samples |
| Legacy DnD `action_*` functions | 23+ | `Infestation`, `Author Ninja`, `BoredEgg`, `Stophat`, `LABRAT`, `Flashlife` |
| Surfaces (`surface_*`) | 22 | `Art I Fact`, `Bloom Effect`, `Fantastic Rush`, `Dodgeball Duke`, `Dry Fire` |
| Data Structures (`ds_*`) | 19 | `Art I Fact`, `Star Saviours`, `Sonic Time Twisted`, `Spelunky`, `Butterflies` |
| INI Persistence (`ini_*`) | 19 | `Jewel Tetris Diamond`, `Star Saviours`, `jtpck`, `WASD`, `Spelunky` |
| Structs / Methods / Arrays (`@@NewGMLObject@@` etc.) | 18 | `Squire`, `Bouncy Golf`, `Butterflies`, `Dry Fire`, `Spelunky 1.2.2`, Butterscotch WAD 17 |
| File I/O (`file_*`) | 13 | `Star Saviours`, `jtpck`, `Infinite² Runners`, `Flashlife` |
| Particles (`part_*` + `PSEM`) | 12 | `Art I Fact`, `Physics Tests`, `Author Ninja`, `Bouncy Golf` (`PSEM`: 11 emitters) |
| Views / Cameras (`view_*`, `camera_*`) | 11+ | `Art I Fact`, `Squire`, `Advantages`, `Butterflies`, `Spelunky` |
| Custom Shaders (`shader_*`) | 9 (13 total with `SHDR`) | `Flashlife`, `Sonic Time Twisted`, `Advantages`, `Butterflies`, `Dry Fire`, `Nothing in Particular`, `Spelunky 1.2.2` |
| Binary Buffers (`buffer_*`) | 7 | `Sonic Time Twisted`, `Butterflies`, `Dry Fire`, `Spell-Wits` |
| Room Layers (`layer_*`) | 5+ (all GMS2 rooms) | `Squire`, `Butterflies`, `HOARDERS`, `Spell-Wits`, `Spelunky 1.2.2` |
| Legacy 3D (`d3d_*`) | 4 | `Bloom Effect`, `Infinite² Runners`, `CLONE-FU`, `Sonic Time Twisted` |
| Custom Vertex Buffers (`vertex_*`) | 4 | `Butterflies`, `Nothing in Particular`, `Spelunky 1.2.2` |
| HTTP / Networking (`http_*`, `network_*`) | 3 / 2 | `People Eating Tasty Animals`, `Butterflies`, `Dry Fire` |
| Box2D Physics (`physics_*` / physics rooms) | 2+ | `Physics Tests` (WAD 9), `LABRAT` (WAD 15), `Squire` (WAD 16), `Butterflies` (WAD 17) |
| Sequences (`SEQN` / `layer_sequence_*`) | 1+ | `Butterflies` |
| Native Extensions (`EXTN`) | 1 | `Sword of AlterKnight` (`window_frame.dll`) |

---

## 6. Reference Behavioral Fixtures (Butterscotch)

The 9 upstream Butterscotch fixtures included in `references/samples/` serve as targeted behavioral reference samples for validating subtle VM and runtime semantics via `gmsrunner-cli --headless`:

| Fixture | WAD | Platform | Primary Semantics Verified |
| --- | ---: | --- | --- |
| `butterscotch-lives-and-health-events-check` | 13 | Windows | Legacy `lives`/`health` globals and `No More Lives` / `No More Health` event dispatch |
| `butterscotch-stack-unwinding` | 13 | Windows | VM call-stack and `with` environment unwinding across nested returns / exits |
| `butterscotch-loritta-and-the-stars` | 13 | Windows | Multi-room GMS1 gameplay, objects, sprites, events, and transitions |
| `butterscotch-object-index-iteration-test` | 16 | Windows | `with (obj)` iteration order, inheritance hierarchy, and mid-loop mutation |
| `butterscotch-array-copy` | 17 | Windows | GMS 2.3+ array reference vs copy-on-write (`SetOwner`, `PushAC`, `PushAF`/`PopAF`) |
| `butterscotch-path-test` | 17 | Apple (`game.ios`) | `PATH` chunk parsing, smooth/straight path interpolation, and path following |
| `butterscotch-simple-structs-methods-and-dynamic-methods` | 17 | Windows | Constructors, `@@NewGMLObject@@`, bound methods, dynamic `method()`, `self`/`other` binding |
| `butterscotch-struct-get-names-test` | 17 | Windows | Struct dynamic fields, `variable_struct_get_names()`, static scopes |
| `butterscotch-try-catch-finally-test` | 17 | Windows | `@@try_hook@@`, `@@try_unhook@@`, `@@throw@@`, `@@finish_catch@@`, `@@finish_finally@@` |

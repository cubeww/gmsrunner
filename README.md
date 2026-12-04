# gmsrunner

Cross-platform C++20 GameMaker Studio VM runner targeting **Windows**, **Linux**, **macOS**, and **WebAssembly (WebGL 2.0)** with multi-version WAD (WAD 8–17+) support.

## Documentation

- [System Architecture](docs/ARCHITECTURE.md)
- [Multi-Version Compatibility Matrix](docs/VERSION_COMPATIBILITY.md)
- [Development Roadmap](docs/ROADMAP.md)

## Quick Start

Clone with submodules:

```bash
git clone --recursive <repo-url>
```

### Desktop (Windows MSVC / Linux / macOS)

```bash
# Windows (from Visual Studio Developer PowerShell / x64 Native Tools Command Prompt)
cmake --preset windows-msvc-debug
cmake --build --preset windows-msvc-debug

# Linux (requires the GTK 3 development package for game dialogs)
cmake --preset linux-debug
cmake --build --preset linux-debug

# macOS
cmake --preset macos-debug
cmake --build --preset macos-debug
```

### WebAssembly (Emscripten)

Ensure `EMSDK` is activated in your shell, then:

```bash
cmake --preset wasm-debug
cmake --build --preset wasm-debug
```

## Executables

- `gmsrunner`: Desktop (OpenGL 3.3 Core) and WebAssembly (`gmsrunner.html`, WebGL 2.0) graphical runner.
- `gmsrunner-cli`: Desktop command-line package inspector (`inspect`), disassembler (`disasm`), and headless runner (`run`).

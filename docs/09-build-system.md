# 9 — Build System

← [Custom Libraries](08-libs-modules.md) · [Index](index.md) · → [Key Dataflows](10-key-dataflows.md)

Quaesar-NG builds with **CMake ≥ 3.16** and C++20. This document maps the target
graph, the platform-specific quirks, and the helper scripts under `scripts/cmake/`.

## The target graph

Every box is a CMake target; arrows are `target_link_libraries(... PRIVATE ...)`
dependencies (the direction the link flows).

```mermaid
graph BT
    %% leaves
    ZLIB["zlibstatic"]
    EASTL["EASTL"]
    SDL["SDL2 (system/static)"]
    XDMS["xdms"]
    LZ4["lz4"]
    CAP["capstone"]
    EXP["exprParser"]
    ADF["adf"]

    %% core libs
    UAECORE["uae_lib"]
    VACORE["VACore"]
    QD["qd"]
    IMG["imgui"]
    NFD["nfd"]
    AMD["amDebugger"]

    %% backend impl
    VAMIMP["VAmigaImpLib<br/>(only if VAMIGA=ON)"]

    %% exe
    APP["quaesar (exe)<br/>QUAESAR_SOURCES = glob(src/**.cpp)"]

    UAECORE --> ZLIB
    VACORE --> ZLIB
    VACORE --> XDMS
    VACORE --> LZ4
    QD --> EASTL
    QD --> SDL
    QD --> IMG
    IMG --> SDL
    NFD --> SDL
    AMD --> QD
    AMD --> IMG
    AMD --> EXP
    AMD --> CAP
    VAMIMP --> VACORE
    VAMIMP --> AMD
    VAMIMP --> QD

    APP --> QD
    APP --> AMD
    APP --> UAECORE
    APP --> ADF
    APP --> NFD
    APP --> SDL
    APP --> VAMIMP
    APP -.->|"force_load / whole-archive"| AMD

    style APP fill:#1a2a3a,stroke:#48a,color:#fff
    style UAECORE fill:#3a1a1a,stroke:#a55,color:#fff
    style VACORE fill:#3a1a1a,stroke:#a55,color:#fff
    style AMD fill:#2a1a2a,stroke:#a4a,color:#fff
```

### Key facts

- **`quaesar` is a single executable.** All of `src/**/*.cpp` is globbed into
  `QUAESAR_SOURCES` (`file(GLOB_RECURSE)`), including the UAE application glue
  (`src/quasar_app/uae_imp/`) and the porting layer (`src/uae_lib_imp/`).
- **`uae_lib` does not link `amDebugger`.** The dependency arrow is one-way:
  the app pulls both in and wires them. This keeps the UAE core ignorant of the
  debugger.
- **`amDebugger` has no emulator-core dependency at all** — only `qd`, `imgui`,
  `exprParser`, `capstone`. That is what makes the backend swappable.
- **vAmiga is optional.** `VAmigaLib.cmake` is only included when `option(VAMIGA)`
  is `ON`; it adds `VACore` + `VAmigaImpLib` and registers the latter into
  `QUAESAR_EXTRA_LIBS` via the `quaesar_add_libs()` helper.
- **PowerPC boards are optional and off.** `option(PPC)` adds the board emulation
  to `uae_lib` and builds the `qemu-uae` library; see
  [below](#powerpc-accelerator-boards-optional-off-by-default).

## The `quaesar_add_libs()` indirection

Child CMake files can't easily append to the final exe's link line from a
different scope, so the root defines an accumulator:

```cmake
set(QUAESAR_EXTRA_LIBS "" CACHE INTERNAL "...")
function(quaesar_add_libs)
    foreach(lib IN LISTS ARGN)
        list(APPEND QUAESAR_EXTRA_LIBS "${lib}")
    endforeach()
    set(QUAESAR_EXTRA_LIBS "${QUAESAR_EXTRA_LIBS}" CACHE INTERNAL "" FORCE)
endfunction()
```

The final `target_link_libraries(quaesar ... ${QUAESAR_EXTRA_LIBS})` consumes it.
`VAmigaLib.cmake` calls `quaesar_add_libs(VAmigaImpLib)` — that's how the
optional vAmiga backend reaches the link line.

## The whole-archive dance (important)

`amDebugger` windows and app-parts self-register via `TS_BEGIN_REFLECT_CLASS`
static initializers (see [Custom Libraries](08-libs-modules.md)). A normal static
link would strip those object files because nothing references them by symbol.
So the build forces inclusion of the entire archive:

```mermaid
graph LR
    MAC["macOS"] --> FL["-Wl,-force_load,&lt;amDebugger&gt;"]
    LIN["Linux"] --> WA["-Wl,--whole-archive &lt;amDebugger&gt; -Wl,--no-whole-archive"]
    WIN["Windows / MSVC"] --> WHO["/WHOLEARCHIVE:amDebugger<br/>(INTERFACE link option)"]

    style MAC fill:#1a2a3a,stroke:#48a,color:#fff
```

If you ever see a debugger window silently missing from a fresh build, this is
the first thing to check.

## Resource embedding (`bin2c`)

At **configure time**, `scripts/cmake/bin2c.cmake` converts every file under
`resources/*` into `resources_inc.cpp` / `resources_inc.h` (byte arrays). These
generated files are compiled into the exe, so icons/layouts/fonts are baked in —
no external file dependencies at runtime except the Font Awesome TTF under
`data/static/`.

The bundled `resources/default_layout.ini` is also copied next to the binary as
a POST_BUILD step so the debugger dockspace isn't empty on first launch.

## Platform link specifics

| Platform | Notable link flags / libs |
|----------|---------------------------|
| **Windows (MSVC)** | Static CRT (`/MT[d]` via `CMAKE_MSVC_RUNTIME_LIBRARY`); `Ws2_32 Winmm Version Imm32 Setupapi`; `/SUBSYSTEM:WINDOWS`; `quaesar` is the VS startup project; depends on `quaesar-clang-format`. |
| **Linux/Unix** | links `dl`; compile defs `-DUAE=1 -D_cdecl= -DOS_NAME="linux" -DFSUAE`. |
| **macOS** | `-Wno-macro-redefined -Wno-deprecated-declarations`; `-force_load` for amDebugger. |

`FSUAE` and `UAE=1` are the preprocessor switches that select the POSIX
(FS-UAE) code paths inside the UAE core instead of the Win32 ones.

## Compiler options & helpers

`scripts/cmake/`:

| File | Purpose |
|------|---------|
| `compile_options.cmake` | Shared warning levels + `add_option_edit_and_continue(<target>)` (edit-and-continue / fast-iterate linking for `quaesar`, `qd`, `amDebugger`). |
| `format_sources.cmake` | The `quaesar-clang-format` custom target (Windows) — runs `bin/win/clang-format.exe`. |
| `bin2c.cmake` | Resource → C array converter (see above). |

All `file(GLOB ...)` calls in the library CMakeLists use **`CONFIGURE_DEPENDS`**
so adding/removing a source file triggers a re-glob on the next build instead of
being silently missed.

## UAE code generation (optional, off by default)

`uae_lib/CMakeLists.txt` defines `build68k`, `gencpu`, `gencomp`, `genblitter`
helper executables, gated behind `option(ENABLE_CODE_GENERATION OFF)`. These
regenerate the CPU opcode tables (`cputbl.h`, `cpudefs.cpp`, `blit.h`, ...) from
`table68k`. Leave off for normal builds — the generated tables are checked in.

## PowerPC accelerator boards (optional, off by default)

`-DPPC=ON` compiles the emulation of the CyberStormPPC and BlizzardPPC boards.
With the default `PPC=OFF` none of this is compiled, downloaded or needed.

| Part | `PPC=ON` |
|------|----------|
| `uae_lib` | adds `cpuboard.cpp`, `ncr_scsi.cpp`, `ppc/`, `qemuvga/lsi53c*.cpp`, `qemuvga/qemu*.cpp`; defines `WITH_PPC`, `WITH_QEMU_CPU` and `NCR` for the core and the application (`sysconfig.h` leaves them off) |
| `QemuUaeLib.cmake` | builds `qemu-uae`, the PowerPC core of QEMU 11.2.0 as a shared library, with `ExternalProject` from [amiberry-qemu-uae](https://github.com/BlitterStudio/amiberry-qemu-uae) at a fixed commit, and copies it next to the executable |

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DPPC=ON
cmake --build build
# ./quaesar and ./qemu-uae.dylib (Linux: ./qemu-uae.so)
```

The first build downloads QEMU (180 MB, checked against a SHA-256) and needs
about 1.5 GB in the build directory. Besides the normal prerequisites it needs a C
compiler, Ninja, `pkg-config`, GLib, zlib, `patch`, `xz`, `git`, `curl` or
`wget`, and Python 3.12 or newer:

```bash
brew install ninja pkg-config glib python xz                       # macOS
sudo apt-get install -y build-essential git curl ninja-build patch \
  pkg-config python3 python3-venv python3-pip python3-setuptools python3-wheel \
  xz-utils libglib2.0-dev zlib1g-dev libfdt-dev                    # Ubuntu 24.04
```

Configuring stops with a list of whatever is missing. The Python packages `pip`,
`setuptools` and `wheel` and the library `libfdt` are not checked: QEMU's
`configure` downloads them (PyPI, git) if they are not installed.

| Cache variable | Use |
|----------------|-----|
| `QEMU_UAE_LIBRARY` | a ready-made `qemu-uae` library (interface 3.8 or newer 3.x); nothing is downloaded or built |
| `QEMU_UAE_SOURCE_DIR` | a local checkout of amiberry-qemu-uae instead of a clone |
| `QEMU_UAE_TARBALL` | a local `qemu-11.2.0.tar.xz`; with `QEMU_UAE_SOURCE_DIR`, the Python packages and `libfdt` the build needs no network |
| `QEMU_UAE_JOBS` | parallel jobs of the QEMU build, which does not follow `-j` of the outer build |

At run time the emulator looks in `$QUAESAR_PLUGIN_DIR` if that is set, otherwise
next to the executable. The library links GLib dynamically, so a package that
contains it must contain GLib too.

**Platforms.** macOS on Apple Silicon and Linux. On Windows and for
cross-compiled libraries the configuration stops with a message.

**License.** The QEMU code is GPL version 2 as a whole; the repository with its
patches carries the GPL version 3 text. The library is a separate file and is not
linked, but check the terms before you distribute both together.

How to configure a board: [CLI Reference](13-cli-reference.md#powerpc-boards-build-option-ppc).

## Presets & directories

- `CMakePresets.json` — standard configure/build presets.
- Typical build dirs: `build/`, `cmake-build-debug/`, `cmake-build-release/`.
- Output exe lands at the **repo root** (`quaesar` / `quaesar-dbg`), not in the
  build dir, via `RUNTIME_OUTPUT_DIRECTORY`.

## Quick build (POSIX)

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
# binary: ./quaesar
```

---

← [Custom Libraries](08-libs-modules.md) · [Index](index.md) · → [Key Dataflows](10-key-dataflows.md)

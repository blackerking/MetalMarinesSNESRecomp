# Quick setup for testers (Windows / Linux)

This gets you from a fresh machine to a running build. You need your own
legally-dumped copy of the US Metal Marines (SNES) ROM -- **the ROM is
never included in this repo** and must not be shared; this project only
ever distributes source code.

## 0. Prerequisites

| | Windows | Linux |
|---|---|---|
| Git | [git-scm.com](https://git-scm.com/) (includes Git Bash, used below) | `sudo apt install git` (or your distro's equivalent) |
| CMake | [cmake.org](https://cmake.org/download/) (3.16+) | `sudo apt install cmake` |
| C compiler | Visual Studio 2022 (Desktop C++ workload) | `sudo apt install build-essential` |
| SDL2 | via [vcpkg](https://github.com/microsoft/vcpkg): `vcpkg install sdl2:x64-windows` | `sudo apt install libsdl2-dev` |
| Python | 3.9+ (needed by `tools/regen.sh`) | `sudo apt install python3` |
| Rust | for the native analyzer `tools/regen.sh` builds | [rustup.rs](https://rustup.rs/) |
| Ninja (optional, faster builds) | `winget install Ninja-build.Ninja` | `sudo apt install ninja-build` |

## 1. Clone

```bash
git clone --recurse-submodules <this repo's URL>
cd metalmarines
bash tools/bootstrap.sh
```

`bootstrap.sh` is safe to rerun any time; it makes sure the pinned
`snesrecomp` submodule is checked out at the right revision and applies the
shared-runtime patches in `patches/` to it. Those patches are not optional —
`patches/0001` fixes a 65816 emulation-mode stack bug that otherwise leaves
the game running with its stack on top of direct page. See
[patches/README.md](patches/README.md).

## 2. Provide and verify your ROM

Dump your own cartridge, or otherwise legally obtain a US release copy.
Name the file `metalmarines.sfc` and place it at the repository root, then
verify it's the expected release (this only checks *your* file against a
public hash -- it never uploads or shares the ROM itself):

```bash
# Windows (PowerShell):
Get-FileHash metalmarines.sfc -Algorithm SHA256

# Linux / Git Bash:
sha256sum metalmarines.sfc
```

Expected hash: `0a9609a505dd1555006b16f53d961b3ce50c518aa1597a77dcd46e55ecc716f`

If it doesn't match, the ROM is a different revision/region and the game
will very likely not boot correctly.

## 3. Generate and build

```bash
bash tools/regen.sh --no-tests
```

This turns the ROM into C (`src/gen/`, a few minutes). Then build the
**hybrid host**, `MetalMarinesAOTHost`, which runs that C -- it is what you
play. `-DMETALMARINES_AOT=ON` is what configures it.

**Windows** (CMake picks the Visual Studio generator, which doesn't need
`cl.exe` pre-loaded on PATH):
```bash
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DMETALMARINES_AOT=ON \
    -DCMAKE_TOOLCHAIN_FILE=<path-to-vcpkg>/scripts/buildsystems/vcpkg.cmake
cmake --build build --config RelWithDebInfo --target MetalMarinesAOTHost
```

**Linux** (the hybrid host is built and tested on Windows; on Linux it is
untested):
```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo -DMETALMARINES_AOT=ON
cmake --build build --target MetalMarinesAOTHost
```

Without `-DMETALMARINES_AOT=ON` only `MetalMarinesSNESRecomp` is configured:
Phase 1's executable, the whole game on the interpreter, kept as the
reference.

## 4. Run

```bash
build\RelWithDebInfo\MetalMarinesAOTHost.exe metalmarines.sfc --play   # Windows
build/MetalMarinesAOTHost metalmarines.sfc --play                       # Linux
```

A launcher opens first (ROM, window size, aspect; it can be told not to
appear again), then the game. See the "Controls" section in
[README.md](README.md) for the keyboard mapping (arrow keys / U-H-J-K for
D-pad, X/Y/Z/A/S/Q/E for the face and shoulder buttons, Enter for Start,
F10 for the menu). Settings are kept in `mm-launcher.ini` and `mm-video.ini`
in the directory you start it from.

## Troubleshooting

- **"cannot read ROM 'metalmarines.sfc'"**: the file isn't at the repo
  root, or is misnamed -- it must be exactly `metalmarines.sfc` in the same
  directory you run the built executable from.
- **CMake can't find SDL2**: double-check the vcpkg toolchain file path
  (Windows) or that `libsdl2-dev` is actually installed (Linux).
- **`METALMARINES_AOT=ON but src/gen is empty`**: run
  `bash tools/regen.sh --no-tests` before configuring.
- **The launcher never appears**: `SkipLauncher=1` in `mm-launcher.ini`;
  set it to 0. Without the `recomp-ui` submodule the host is built without
  a launcher and starts straight into the game.
- **No sound, or sound cuts out then never comes back** (Phase 1's
  `MetalMarinesSNESRecomp`): this project hit and fixed exactly this during
  its own Phase-1 bring-up (an unbounded drain-loop accumulator that
  permanently locked audio output after a transient stall) -- if you're on
  an older checkout, `git pull` and rebuild. See `src/main.c`'s audio-drain
  comments and `docs/ROM_MAP.md`'s "Input/HUD investigation" section for the
  full writeup if it recurs.

# Building Ironfang

| platform | |
| :-- | :-- |
| [Linux](#linux) | the simplest way, for your own PC |
| [Windows](#windows) | on Windows itself, or from Linux |
| [PCs with other processors](#pcs-with-other-processors) | the builds that the releases contain |
| [Linux on ARM](#linux-on-arm) | 64-bit ARM processors |
| [Android](#android) | phones and tablets |
| [Browser](#browser) | WebAssembly |

| for every platform | |
| :-- | :-- |
| [The network](#the-network) | where it comes from, and how to build without internet |
| [Build options](#build-options) | all settings of CMake |
| [Checking a build](#checking-a-build) | is it the same engine as a release, and is it as fast? |

You need CMake 3.19 or newer, Ninja, git and a C++17 compiler (GCC or Clang). Everything that is built goes into a
folder inside `build/`. Every platform builds the same engine, and `ironfang bench` prints the same number of nodes on
all of them.

## Linux

**1. Install the tools:**

```bash
# Debian / Ubuntu
sudo apt update && sudo apt install -y build-essential cmake ninja-build git
# Fedora / RHEL
sudo dnf install -y gcc-c++ cmake ninja-build git
# Arch Linux
sudo pacman -S --needed base-devel cmake ninja git
```

**2. Build and test.** The first `cmake` call downloads the network (105 MB):

```bash
git clone https://github.com/cmd-anurag/Ironfang.git && cd Ironfang
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build
```

**3. Check the result:**

```bash
./build/ironfang bench
git log -1 --format=%B | grep Bench
```

Both print the same number of nodes if everything is right. The finished program is `build/ironfang`.

**For a faster program**, install clang, llvm and lld and run `./dev build wt` (it needs Python 3). It builds with a
profile, like the releases, and prints where the program is.

## Windows

**Native, with MSYS2.** Install [MSYS2](https://www.msys2.org) and open its **CLANG64** shell.
This is the same compiler family (clang, lld, mingw-w64) as the cross-build below, which is the
tested one. Then:

```bash
pacman -S --needed git mingw-w64-clang-x86_64-clang mingw-w64-clang-x86_64-cmake \
    mingw-w64-clang-x86_64-ninja
git clone https://github.com/cmd-anurag/Ironfang.git && cd Ironfang
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build
./build/ironfang.exe bench
```

The UCRT64 shell (GCC, packages `mingw-w64-ucrt-x86_64-*`) should work the same way, but it is
untested. The `.exe` is statically linked, so no DLLs need to ship with it.

MSVC is not supported: the code relies on GCC/Clang builtins and inline assembly (`.incbin`
embeds the network).

**Cross-compiling from Linux with llvm-mingw.** This is how releases are built.

1. Unpack an [llvm-mingw](https://github.com/mstorsjo/llvm-mingw/releases) release
   (`llvm-mingw-<date>-ucrt-ubuntu-*-x86_64`) to `.dev/llvm-mingw`, or pass `-DLLVM_MINGW=<dir>`.
2. Configure and build:

   ```bash
   cmake -S . -B build/win -G Ninja --toolchain cmake/mingw-w64.cmake -DIRONFANG_MARCH=x86-64-v3
   cmake --build build/win
   ```

3. With Wine installed, `ctest --test-dir build/win` runs the tests through it, and so does
   `wine build/win/ironfang.exe bench`.

## PCs with other processors

`-march=native`, the default, optimises for the computer that builds the program. It may not run on older processors.
To build for a certain kind of processor instead, pass `IRONFANG_MARCH` to the first `cmake` call:

```bash
cmake -S . -B build/x86-64-v3 -G Ninja -DIRONFANG_MARCH=x86-64-v3
cmake --build build/x86-64-v3
```

The releases contain six builds for PCs, each for Linux and Windows, named as chess engines name them:

| build | for | `IRONFANG_MARCH` | further options |
| :-- | :-- | :-- | :-- |
| `x86-64-vnni512` | AVX-512 with VNNI: Intel Ice Lake, Cascade Lake and later processors with AVX-512, AMD Zen 4 and later | `x86-64-v4` | `-DIRONFANG_CPU_FLAGS=-mavx512vnni` |
| `x86-64-avx512` | AVX-512 F/BW/DQ/VL: Intel Skylake-SP, Skylake-X | `x86-64-v4` | |
| `x86-64-avxvnni` | AVX-VNNI: Intel Core from the 12th generation on, AMD Zen 5 | `x86-64-v3` | `-DIRONFANG_CPU_FLAGS=-mavxvnni` |
| `x86-64-bmi2` | AVX2 and BMI2: Intel Haswell and AMD Excavator onwards | `x86-64-v3` | |
| `x86-64-avx2` | AVX2, but a slow `pext`: AMD before Zen 3 (Zen 1, Zen 2, Excavator) | `x86-64-v3` | `-DIRONFANG_PEXT=OFF` |
| `x86-64-sse41-popcnt` | SSE4.2 and POPCNT, without AVX2: Intel Nehalem, AMD Bulldozer and later | `x86-64-v2` | |

- **Speed**, measured with bench on one core of the [test computer](README.md#the-test-computer): `x86-64-avxvnni` is about 4% faster than `x86-64-bmi2`,
  `x86-64-avx2` about 1% slower on a processor with a fast `pext`, and `x86-64-sse41-popcnt` reaches about 0.78 of its speed.
  The two builds for AVX-512 are not timed, because its processor does not have it. They are checked under Intel SDE.
- **`pext`** looks up the moves of sliding pieces. Builds without it use magic bitboards. A `-march=native` build on
  Zen 1 or Zen 2 makes this choice by itself.
- **`x86-64`** runs on any 64-bit PC, but only at about 1/5 of the speed of `x86-64-bmi2`, because it uses the plain
  C++ version of the network code. It is not released.
- **Other architectures** than x86-64, 64-bit ARM and WebAssembly would use the plain version too. They are untested.

## Linux on ARM

Releases ship two builds for 64-bit ARM (aarch64), for Linux only:

- `armv8` = `armv8-a`: the NEON network code, for every 64-bit ARM processor.
- `armv8-dotprod` = `armv8.2-a+dotprod`: the same with the dot product instruction `sdot`, for
  processors that list `asimddp` in `/proc/cpuinfo`.

Both are cross-compiled on an x86-64 computer with GCC and checked under QEMU, which shows that they
play the same moves, but not how fast they are on a real processor. Install the cross compiler and the
emulator (Arch Linux: `aarch64-linux-gnu-gcc` and `qemu-user`; Debian / Ubuntu:
`g++-aarch64-linux-gnu` and `qemu-user`), then:

```bash
cmake -S . -B build/arm -G Ninja --toolchain cmake/aarch64-linux.cmake   # armv8
cmake --build build/arm
ctest --test-dir build/arm                   # runs in the emulator
qemu-aarch64 -L /usr/aarch64-linux-gnu build/arm/ironfang bench
```

For the second build, add `-DIRONFANG_MARCH=armv8.2-a+dotprod`. The programs use the system's
C and C++ libraries, so the distribution must not be older than the cross compiler's (`GLIBC_2.38` with
Arch Linux: Debian 13 and Ubuntu 24.04 are new enough, Debian 12 is not). On an ARM computer itself, the commands for [Linux](#linux) should work as they
are, but this is untested.

## Android

Releases ship two builds for phones and tablets with a 64-bit ARM processor and Android 10 or later, for
chess apps that accept UCI engines, such as DroidFish:

- `android-armv8`: the same code as `armv8` above.
- `android-armv8-dotprod`: the same code as `armv8-dotprod`, for processors that list `asimddp`. It is about
  20% faster (on a Cortex-A78).

They are built on Linux with Google's Android NDK (clang). Unpack [NDK r30](https://developer.android.com/ndk/downloads)
to `.dev/android-ndk`, or pass `-DANDROID_NDK=<dir>`, then:

```bash
cmake -S . -B build/android -G Ninja --toolchain cmake/android.cmake     # android-armv8
cmake --build build/android
```

For the second build, add `-DIRONFANG_MARCH=armv8.2-a+dotprod`. The result runs only on Android, whose own
loader has to start it. A second build with `-DCMAKE_EXE_LINKER_FLAGS=-static` contains the same code and
also runs in the emulator, so `ctest` and `qemu-aarch64 <folder>/ironfang bench` work with it. The released
programs are compiled with a profile of the engine's own bench as well (`./dev build wt@android-armv8`).

## Browser

The browser engine is a Web Worker that speaks UCI over `postMessage`. It is single-threaded:
`go` returns after `bestmove`, so `go infinite` is refused. It has no Syzygy support.

Requirements: the [Emscripten SDK](https://emscripten.org/docs/getting_started/downloads.html),
Python 3 with numpy, and the `brotli` command-line tool. The build turns the default network into
the compressed int8 web net (`tools/nets/int8_net.py`).

```bash
git clone https://github.com/emscripten-core/emsdk .dev/emsdk
.dev/emsdk/emsdk install 7.0.5 && .dev/emsdk/emsdk activate 7.0.5
source .dev/emsdk/emsdk_env.sh
emcmake cmake -S . -B build/wasm -G Ninja
cmake --build build/wasm          # brotli -11 on the web net takes a few minutes
node tools/wasm/run.mjs build/wasm bench
```

`build/wasm` then holds the deployable engine:
- `ironfang.js` / `.wasm` (SIMD128, every browser);
- `ironfang-relaxed.js` / `.wasm` (relaxed SIMD, picked when the browser supports it);
- `ironfang-worker.js`;
- `net.json` and the versioned `.nnue.br` network the worker downloads and caches.

`native/` holds the uncompressed web net for native checks; it is not deployed. Usage from a page
is described at the top of [`web/engine/ironfang-worker.js`](../web/engine/ironfang-worker.js).

## The network

The first `cmake` call downloads the default network that `nets/nets.json` names (105 MB) and checks its sha256. To
build without an internet connection, put the `.nnue` file from the
[release `nets`](https://github.com/cmd-anurag/Ironfang/releases/tag/nets) into the folder `nets/` yourself.

Networks are named `ifn-XX`. `nets/nets.json` lists them with their sha256, width, training data and recipe. They are
trained with the program in `train/bullet`.

## Build options

| CMake option | Default | |
| :-- | :-- | :-- |
| `IRONFANG_MARCH` | `native` | value passed to `-march` (`armv8-a` with `cmake/aarch64-linux.cmake` and `cmake/android.cmake`) |
| `IRONFANG_CPU_FLAGS` | empty | extra `-m` flags after `-march` (e.g. `-mavx512vnni`) |
| `IRONFANG_PEXT` | `ON` | `OFF`: magic bitboards even when the target has BMI2 (for AMD before Zen 3) |
| `IRONFANG_NET` | empty | network to embed (a name from `nets/nets.json`; empty = its default) |
| `IRONFANG_L1` | empty | feature-transformer width (empty = the embedded network's) |
| `IRONFANG_WEB_STEP` | 3 | quantisation step of the web net's int8 rows (WebAssembly only) |

On Linux, CMake normally takes GCC. For Clang, add `-DCMAKE_CXX_COMPILER=clang++ -DCMAKE_C_COMPILER=clang`
to the first `cmake` call.

## Checking a build

To check that a build is the engine a release (or any commit) describes, put the release's tag in
place of `vN`:

```bash
git clone https://github.com/cmd-anurag/Ironfang.git && cd Ironfang
git checkout vN                                    # main may be ahead of the release
cmake -S . -B build -G Ninja && cmake --build build
ctest --test-dir build
./build/ironfang bench                             # Bench: <number> nodes ... nps
git log -1 --format=%B | grep Bench                # the expected number
printf 'uci\nquit\n' | ./build/ironfang            # id name Ironfang vN, and the embedded network
```

- **Same bench = same engine.** The node count depends only on the code and the net: every
  compiler, `-march` level and platform gives the same number. A match means the build searches
  and evaluates exactly like the version it came from; any functional difference (another commit,
  a local change, another net) changes it. Every commit message ends with its `Bench:`, and each
  release's notes repeat it.
- **The net is checked too.** CMake downloads the net `nets/nets.json` names and stops if its
  sha256 differs; the `uci` output names the embedded net.
- **Strength also depends on speed.** At a time control, a slower build plays weaker moves with the same
  code. To compare your build with a release, run `bench` three times with each program on the same
  computer, with nothing else running, and compare the middle values of `nps`. A `-march=native` build with
  GCC is about 10% slower than the release for that CPU, because releases are compiled with Clang and a
  profile of the engine at work. If the difference is much larger, check which
  [kind of processor](#pcs-with-other-processors) you built for.
- **A download can be checked too.** The release page shows the sha256 of every archive.
  `sha256sum <file>` has to print the same one.

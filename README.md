<img src="https://ironfang.pages.dev/favicon.svg" width="96" alt="Ironfang's icon: a steel fang">

# Ironfang

Ironfang is a UCI chess engine written in C++17. It pairs an alpha-beta search with an NNUE evaluation. Its
networks are trained from random initialisation by its own trainer, which is built on
[bullet](https://github.com/jw1912/bullet).

**[Play against it in your browser](https://ironfang.pages.dev)** · [Download](#download) ·
[Using it](#using-it) · [Build it yourself](#build-it-yourself) · [Features](#features) ·
[Development](#development)

## Download

1. Open the [newest release](https://github.com/cmd-anurag/Ironfang/releases/latest).
2. Take the file for your device. `vN` stands for the version:

   | your device | file |
   | :-- | :-- |
   | Windows 10 or 11 | `ironfang-vN-windows-x86-64-bmi2.zip` |
   | Linux | `ironfang-vN-linux-x86-64-bmi2.tar.gz` |
   | Linux on 64-bit ARM | `ironfang-vN-linux-armv8.tar.gz` |
   | Android 10 or later | `ironfang-vN-android-armv8.zip` |

3. Unpack it and add the program as a UCI engine to a chess program. Ironfang has no board of its own.
   Cute Chess, Arena, BanksiaGUI and Nibbler work, for example, and DroidFish on Android.

These files run on most devices. There are faster ones for newer processors, and one for PCs without AVX2.
The release page says which one fits yours. All of them play the same moves, only the speed differs.
The Linux programs need glibc 2.38 or newer, which Ubuntu 24.04 and Debian 13 have, for example. On an older
system, [build it yourself](#build-it-yourself).

## Using it

Your chess program shows these options:

| Option | Default | Range | Meaning |
| :-- | :-- | :-- | :-- |
| `Threads` | 1 | 1-128 | search threads (Lazy SMP) |
| `Hash` | 64 | 1-1048576 | transposition table size in MiB, rounded down to a power of two; it has to fit into the free memory |
| `MultiPV` | 1 | 1-218 | number of principal variations to report |
| `Move Overhead` | 10 | 0-5000 | milliseconds kept back per move for GUI or network lag |
| `EvalFile` | `<embedded>` | | load another `.nnue` network of the same width |
| `UCI_ShowWDL` | false | | add `wdl W D L` to every `info ... score`: win, draw and loss chances in per mille for the side to move, from a model fitted on Ironfang's own games with the default net |
| `SyzygyPath` | `<empty>` | | folder with [endgame tablebases](#endgame-tablebases) |
| `SyzygyProbeDepth` | 1 | 1-100 | minimum depth for tablebase probes inside the search |
| `Syzygy50MoveRule` | true | | treat wins and losses that the 50-move rule turns into draws as draws |

### Endgame tablebases

Ironfang reads Syzygy tablebases for up to seven pieces. Set `SyzygyPath` to the folder that contains the files:

- `.rtbw` files say whether a position is won, drawn or lost. They are required.
- `.rtbz` files say how to make progress in a won position. They are optional, but recommended.

Subfolders are not searched, but several folders can be given, separated by `;` on Windows and `:` elsewhere. Ironfang
answers `Syzygy tablebases loaded successfully (up to 5 pieces)`, with the number of pieces that it found.

### Commands

`go` understands `wtime`, `btime`, `winc`, `binc`, `movestogo`, `movetime`, `depth`, `nodes`, `infinite` and
`searchmoves`. Ironfang does not think on the opponent's time (`Ponder`) and does not play Chess960.

In a terminal, there are three more commands:

- `bench [depth]` searches a fixed set of positions and prints `Bench: <nodes> nodes <nps> nps`. The first
  number identifies the engine, the second is its speed.
- `perft <depth>` counts the leaf nodes of the legal move tree.
- `eval` prints the static evaluation of the current position.

## Build it yourself

The [building guide](docs/building.md) explains step by step how to build Ironfang for:

- [Linux](docs/building.md#linux)
- [Windows](docs/building.md#windows)
- [Linux on ARM](docs/building.md#linux-on-arm)
- [Android](docs/building.md#android)
- [Browser](docs/building.md#browser)

## Features

[The tour of the code](docs/code/README.md) explains how all of this works, also to readers who do not know
chess engines.

**Board and move generation**
- Bitboards. Slider attacks use `pext`/`pdep` with BMI2, otherwise magic bitboards with
  Ironfang's own multipliers (`tools/magics`).
- One legal move generator, staged for the search (captures, then quiets). Incremental Zobrist,
  pawn, minor- and major-piece keys. Static exchange evaluation. Upcoming-repetition detection
  (a hash table of all reversible moves).

**Search**
- Fail-soft principal variation search with a PV / CUT / ALL node model, iterative deepening and
  aspiration windows.
- Quiescence search with check evasions.
- Transposition table with 64-byte clusters, prefetching and huge pages on Linux.
- Selectivity: reverse futility pruning, razoring, null move with verification, ProbCut,
  late-move reductions, late-move / futility / SEE / history pruning, internal iterative
  reduction.
- Singular, double and triple extensions; multi-cut and negative extensions.
- Move ordering: butterfly, continuation, pawn and capture histories, killers and threat-aware
  quiet ordering. Correction histories adjust the static eval.
- Lazy SMP (up to 128 threads), MultiPV, `searchmoves`. Syzygy tablebases through Fathom.
- A time manager for sudden death, increment and repeating (`movestogo`) time controls.

**Evaluation**
- NNUE "K32H3": HalfKA inputs over 32 horizontally mirrored king buckets x 3 material regimes,
  a 768-wide feature transformer with pairwise multiplication, and 32 layer stacks (piece count x
  queens) of 32 -> 32 -> 1.
- Quantised int16/int8 inference with AVX-512, AVX2 (both also with VNNI), SSE4.1, NEON, WebAssembly
  SIMD128 / relaxed SIMD and scalar code paths. Accumulators update lazily, and a Finny table caches
  king-bucket refreshes.
- The default network is embedded in the binary. The networks are trained with
  [`train/bullet`](train/bullet) from random weights; `nets/nets.json` records their data and
  recipe.

## Development

Hand-written up to 1.0; since then AI-assisted coding under the author's design and architecture decisions, rules, and SPRT-gated choices. Own net, trained from random weights.

Contributions and reports of errors are welcome: [CONTRIBUTING.md](CONTRIBUTING.md) says how. The
[documentation](docs/README.md) shows how to set up a computer, and how changes are made and tested. The rules
of the project are in [RULES.md](RULES.md), and [docs/findings.md](docs/findings.md) collects what the
measurements have taught us, including what did not work.

## License

Copyright (C) 2025-2026 Anurag Kumar. Ironfang and its networks are licensed under the GNU Affero General Public
License, version 3: see [LICENSE](LICENSE).

[NOTICE](NOTICE) lists the parts that come from other projects. If a credit is missing or wrong, please open an
issue.

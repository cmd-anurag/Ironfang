# Tools: which one, when, and how

[setup.md](setup.md) explains how to install them, and [workflow.md](workflow.md) in which order to use them.

## Which tool for what

| question | tool |
| :-- | :-- |
| Is everything installed? | `./dev setup` |
| Does the code still work? | `ctest --test-dir build` |
| Is move generation still correct? | `./build/perft_test full 12` |
| Did I change how the engine plays? | `./build/ironfang bench` |
| What is the bench of another version? | `./dev bench <version>` |
| Does my change make the engine stronger? | `./dev sprt main <branch>` |
| Is my simplification at least not weaker? | `./dev sprt main <branch> --bounds nonreg` |
| How much stronger is one version than another? | `./dev match <old> <new> --games 1000` |
| Is my change faster? | `./dev nps <old> <new>` |
| May my commits go into `main`? | `./dev check` |
| Where would Ironfang stand on a rating list? | `tools/gauntlet/run.sh` |
| How do I train a network? | `ironfang-train` |
| Does the browser engine still work? | `./dev wasm` |
| How do I publish a version? | `./dev release vN` |
| What does the engine think of a position? | `./build/ironfang`, then type `position fen ...` and `go depth 20` |

Puzzles, single positions, games with a fixed number of nodes, and a deeper search do not measure strength.

## `./dev`

This is the project's main tool. `./dev -h` lists its commands, and `./dev <command> -h` shows all options of one of them.

**Naming a version.** Wherever a command expects a version, you can give anything that git knows: a branch, a release tag (`vN`), or a commit. `wt` stands for the working tree, including changes that are not committed yet. Two things can be added to the name:

- `wt@x86-64-sse41-popcnt` builds the version for a certain kind of processor. The names are those of the release builds; any value for the compiler's `-march` option works as well.
- `main:path/to/file.nnue` lets the version play with that network.

**Builds.** `./dev` builds a version when it needs it and keeps the result in `.dev/bin/`. You can therefore switch branches while a test is running. If clang is installed, it optimises the build with a profile from a bench run, which makes the engine 2 to 3% faster. Otherwise it uses GCC. The two kinds are never mixed in one test. The builds for Linux on ARM always come from GCC's cross compiler, without a profile, and those for Android always from Google's clang, with one. The ordinary build in `build/` is fine for tests and for the bench, but not for measuring speed.

**`sprt` and `match`.** The time control is `--tc stc` by default. `ltc`, `vstc` (4 seconds plus 0.04) and any other value such as `60+1` are possible too. With `--threads N`, each engine gets N threads and N times the memory, and fewer games run at once. `--concurrency N` sets the number of simultaneous games directly. Always add a `--note` that says what is tested, because it goes into the record together with the result.

**`nps`.** The two versions take turns on the same processor core, so that both suffer equally if the computer gets warm. The output ends with the ratio and its spread (`sd`). If the spread is much larger than 0.01, something else was running; repeat the measurement with `--pairs 12`. Differences below about 1% need the finer method described in [findings.md](findings.md), "Speed".

**The check of the rules.** After `./dev setup hooks`, git calls `./dev check` by itself and stops if something is wrong:

- **At a commit**, the message has to be one line and the `Bench:` line. If the commit changes the engine, the engine is built and its bench compared with that line. On `main`, a new bench or a new value in `include/searchparams.h` also needs a passed SPRT with this bench in `docs/tests.tsv`, and a second one at the long time control if the search has changed.
- **At a push**, the messages are checked again, and for `main` also the bench and the tests of the newest commit. A push that would replace commits, delete `main` or a tag, or move a tag is refused.

`./dev check` without an option does the same for all commits that the `main` on GitHub does not have. The other rules need a person: the check cannot tell where code comes from or whether a test was a fair one.

**`accept`.** If the author lets a change into `main` although its test did not pass, `./dev accept <id> "<reason>"` adds a line with the result `ACCEPTED` to `docs/tests.tsv`. The check treats it like a pass.

**`wasm`.** This builds the browser engine and checks that it finds the same bench as the normal engine with the same network. With `--browser chrome` or `--browser firefox` it also runs the engine in a real browser without a window.

**`release`.** This command needs a clean `main` that contains everything the `main` on GitHub has, and the default network has to be in the release `nets`. It does the following:

1. It raises the version number, builds the engine for every target, and runs the tests and the bench on each of them. The targets for x86-64 are built for Linux and Windows, those for ARM for Linux or Android. Only a Windows program for a processor that the computer lacks cannot be run; the command names these programs. It also checks the credits, as described below, and packs the archives. Every archive contains the program and the files `LICENSE` and `NOTICE`. Nothing is public until all of this has succeeded.
2. It commits the new number, sets a tag and pushes both.
3. It checks that the tag on GitHub is this commit, so that the public files are the ones that the programs were built from. Then it creates the release there, with the programs that were just tested. The release notes have a table that helps users choose a file.
4. If the variable `IRONFANG_DEPLOY_DIR` names a folder, it puts the program for this computer there, for example for a bot, and points the link `ironfang` to it.

If something fails, correct it and run the same command again. It builds and tests the programs again, and skips the other steps that are done already. `--local` ends before anything is published and leaves the archives in `.dev/release/vN`, `--no-deploy` skips the last step, and `--no-windows` skips the Windows builds. `--add-assets` adds builds for further processors to a version that is already published. The list of targets is `TARGETS` in the file `dev`.

**The check of the credits.** A compiler builds parts of its own libraries into a program, and some of their licences ask for a notice. The linker lists these parts. `release` and `wasm` compare the list with `RUNTIME_CREDITS` in the file `dev`, which says for every known library what `NOTICE` has to contain. If a library is unknown or its credit is missing, the command stops. Then read the licence of the library, add the credit to `NOTICE`, and add the library to `RUNTIME_CREDITS`. Code and data that we add ourselves are not covered by this check.

## Long runs

Many computers go to sleep when nobody uses them, even while a test is running. Start everything that runs unattended like this:

```bash
systemd-inhibit --what=sleep:idle --why="SPRT running" ./dev sprt main <branch> --note "..."
```

The log of a test is `.dev/runs/<id>.log` and its games are `.dev/runs/<id>.pgn`. The id is the time at which the test started.

During an SPRT, nothing else should use the processor. If something has to, for example a bot that plays with the engine, leave some threads free for it with `--concurrency`. Programs that need a lot of memory can cause games to be lost on time, so do not start any beside a test.

When you estimate how long something will take, use the log of an earlier run. With many games at once, each engine reaches only about a quarter of the speed it has alone.

## Gauntlet

A gauntlet is a match against several other engines whose ratings are known. The script plays the games, and `fit.py` turns them into a rating:

```bash
tools/gauntlet/run.sh main plentychess,reckless,pawnocchio,viridithas,stormphrax,berserk,rubichess 40 120+1.2
tools/gauntlet/fit.py .dev/runs/gauntlet-<id>.pgn --list blitz
```

The arguments of the script are the version, the opponents, the number of rounds and the time control. `tools/gauntlet/anchors.tsv` lists the opponents. In a round, every opponent plays one opening against Ironfang, with both colours, and no opening is used twice. The script stops by itself after the last round. It can be stopped earlier with `pkill -INT fastchess`, because every round contains all opponents. At 120+1.2 about 140 games are played per hour on the [test computer](README.md#the-test-computer). An opponent with a `-` in the table instead of a rating is unrated: `fit.py` rates it from its games, and it does not influence the rating of Ironfang.

`fit.py` rates on the scale of CCRL 40/15, or with `--list blitz` on that of CCRL Blitz. Choose the list whose time control is closer to yours. It accepts several files and rates them together. Opponents of about the same strength give the most reliable result. The method is described at the top of `fit.py`.

## Networks and training

`nets/nets.json` lists all networks with their training data and settings, and says which one is the default. CMake downloads the default network and compares its checksum. When you give `./dev` a network file, it recognises the width of the network and builds a matching engine.

The training program is called `ironfang-train`. Run it from the main folder of the repository. Without arguments, it prints all its options.

```bash
T=train/bullet/target/l768/release/ironfang-train
$T train --data a.binpack --data b.binpack --name ifn-XX --superbatches 300 --batches-per-sb 3052 --threads 4 --save-rate 20
$T train ... --resume train/bullet/checkpoints/ifn-XX-20 --start-sb 21
$T export train/bullet/checkpoints/ifn-XX-300 new.nnue
$T parity --engine build/ironfang --random 0
```

- **`train`** with these options is the recipe that the current network started from. It goes through 15 billion positions in about 27 hours on the [test computer](README.md#the-test-computer). A superbatch is 50 million positions, and `--save-rate 20` saves the state after every 20 of them.
- **`--resume`** continues an interrupted training from a saved state.
- **`export`** writes the network file. A message about saturated weights means that something is wrong.
- **`parity`** checks that the engine and the trainer calculate the same evaluation. Without `--random 0` it also tries random positions, and the engine refuses some of them because they are not legal.
- **`consumed`** finds out which part of the data an earlier training has read, so that a later one can leave it out.

Start a long training with `systemd-inhibit`, as above. If the processor has efficiency cores, let the program run on them, which keeps the computer much cooler and costs no speed. On Linux, `taskset -c <cores>` before the program does that, and `lscpu -e` shows the cores. The training stops when the terminal is closed.

## Checking every kind of processor

The network code has a separate version for each family of processor instructions. After a change to it, all of them have to give the same bench. This is how to run each one:

| version | how to run it |
| :-- | :-- |
| AVX2 with AVX-VNNI | `./dev bench wt@x86-64-avxvnni` |
| AVX2 without it | `./dev bench wt@x86-64-bmi2` |
| AVX-512 | `./dev bench wt@x86-64-avx512` and `wt@x86-64-vnni512`; without such a processor, Intel SDE imitates one |
| SSE4.1 | `./dev bench wt@x86-64-sse41-popcnt` |
| NEON | `./dev bench wt@armv8` and `wt@armv8-dotprod`, or `wt@android-armv8` and `wt@android-armv8-dotprod` for Android's compiler; QEMU imitates the processors |
| no special instructions | `./dev bench wt@x86-64` |
| WebAssembly | `./dev wasm` |

The browser engine uses its own network file, so its bench differs from the normal one. `./dev wasm` compares it with the right number by itself.

## Testing on a phone

QEMU cannot start the Android builds themselves, only a second version of them that is linked statically. It also says nothing about their speed. `tools/android/phone_test.sh` tests the real programs on a phone, in the terminal app Termux. It runs the test programs, checks the bench, searches with four threads, and compares the speed of the two builds on the fastest core. It takes about five minutes and needs no root.

This makes the archive for the phone:

```bash
P=build/ironfang-phone
for t in armv8 armv8-dotprod; do
  cmake --build $(dirname $(./dev build wt@android-$t))     # the test programs as well
  mkdir -p $P/$t && cp build/ndk-pgo-android-$t/{ironfang,perft_test,tt_test,search_test} $P/$t/
done
cp tools/android/phone_test.sh $P/test.sh
git log -1 --format=%B | sed -n 's/^Bench: //p' > $P/expected-bench
tar -C build -c ironfang-phone | xz -T4 --lzma2=preset=1,dict=128MiB > $P.tar.xz
```

Copy the file into the phone's folder `Download`, and type in Termux:

```bash
termux-setup-storage
pkg install xz-utils gawk util-linux
cp ~/storage/downloads/ironfang-phone.tar.xz ~ && cd ~ && tar -xf ironfang-phone.tar.xz
bash ironfang-phone/test.sh
```

Keep Termux in the foreground and the screen on, because Android gives programs in the background only the slow cores.

## Small tools

| tool | purpose |
| :-- | :-- |
| `tools/nets/int8_net.py` | makes the smaller network for the browser; the WebAssembly build runs it |
| `tools/magics/find_magics.cpp` | calculates the table in `src/precomputedmagics.cpp` |
| `tools/wasm/run.mjs`, `tools/wasm/browser_test.mjs` | run the browser engine without a browser, and in one |
| `tools/gauntlet/lowerpromo.py` | corrects the output of one opponent that writes promotions in capitals |

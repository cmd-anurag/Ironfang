# Setup: from an empty folder

Everybody needs step 1. The other steps depend on what you want to do:

| you want to | steps |
| :-- | :-- |
| build and change the engine | 1 |
| test changes with games, or compare the speed of two versions | 1, 2 |
| publish a version | 1, 2, 3 |
| build the browser engine | 1, 4 |
| measure the engine against others | 1, 2, 5 |
| train networks | 1, 2, 6 |

After step 1, the command `./dev setup` shows at any time what is installed and what is missing. It needs Python 3.

The package names in this guide are those of Arch Linux. The commands from step 2 on need Linux.

## 1. The engine

Follow the instructions for your platform in [building.md](building.md).

At the end, the bench of your engine and the one in the newest commit message have to be equal. If they are not, you have a different engine, for example because of a local change or another network. Find the reason before you continue.

Then let git check the rules for commits and tests by itself ([tooling.md](tooling.md#dev), "The check of the rules"):

```bash
./dev setup hooks
```

If you work with an AI agent, tell it in your own `AGENTS.md` or `CLAUDE.md`, which git ignores, to read [RULES.md](../RULES.md) first and to follow it.

## 2. Games and speed

```bash
sudo pacman -S --needed clang llvm lld python
./dev setup games
```

The second command downloads and builds fastchess, the program that plays the matches, and downloads two collections of openings. Their versions are fixed in the file `dev`. With other versions, new results could not be compared with the old ones.

To check that everything works, let the engine play against itself:

```bash
./dev match main main --games 20 --force
```

This takes about a minute. The match is recorded in `docs/tests.tsv`. Delete its line, because it is not the result of a test.

## 3. Releases

**Only for publishing a release**, or for testing its programs for every platform. To work on the engine, you can skip this step.

Install these tools:

- **The GitHub command-line tool**, which publishes the release: `sudo pacman -S github-cli`, then `gh auth login`.
- **llvm-mingw**, a compiler that makes Windows programs on Linux:

  ```bash
  N=llvm-mingw-20261215-ucrt-ubuntu-22.04-x86_64
  curl -L https://github.com/mstorsjo/llvm-mingw/releases/download/20261215/$N.tar.xz | tar -xJ -C .dev
  mv .dev/$N .dev/llvm-mingw
  ```

- **Wine**, which runs the Windows programs for the tests: `sudo pacman -S wine`.
- **Intel SDE**, which imitates processors with AVX-512 and AVX-VNNI. Download version 10.17.0 for Linux from Intel's page "Software Development Emulator" and unpack it so that the file `.dev/sde/sde64` exists. If your processor has all of these instructions, you do not need it, and `./dev setup` does not ask for it.
- **A compiler for ARM and an emulator** that runs its programs for the tests: `sudo pacman -S aarch64-linux-gnu-gcc qemu-user`.
- **The Android NDK**, Google's compiler for Android. By downloading it you accept [Google's licence terms](https://developer.android.com/ndk/downloads). The file has 739 MB, and 2.3 GB unpacked. The `&&` between the commands make sure that it is unpacked only if the checksum is right:

  ```bash
  N=android-ndk-r30-linux.zip
  curl -L -o .dev/$N https://dl.google.com/android/repository/$N &&
  echo "5107f898313790e449e87eee2183d9a20602dee9  .dev/$N" | sha1sum -c &&
  unzip -q .dev/$N -d .dev && mv .dev/android-ndk-r30 .dev/android-ndk && rm .dev/$N
  ```

## 4. The browser engine

```bash
sudo pacman -S --needed nodejs brotli python-numpy
git clone https://github.com/emscripten-core/emsdk .dev/emsdk
.dev/emsdk/emsdk install 7.0.5
.dev/emsdk/emsdk activate 7.0.5
```

Check it with `./dev wasm`. The first run takes a few minutes, because it compresses the network.

## 5. The gauntlet

The file `tools/gauntlet/anchors.tsv` lists the opponents. Its last column says where each one comes from. Put every program in the place that the columns `dir` and `cmd` name: `.dev/engines/<dir>/<cmd>`. For downloaded programs, compare the checksum with the one in the table (`sha256sum`). Programs that you compile yourself will have a different one.

## 6. Training

You need an NVIDIA graphics card. 4 GB of memory are enough for the current network.

```bash
sudo pacman -S --needed rust cuda
git clone https://github.com/jw1912/bullet .dev/bullet
git -C .dev/bullet checkout 5d70177
IRONFANG_L1=768 cargo build --release --manifest-path train/bullet/Cargo.toml --target-dir train/bullet/target/l768
```

The number 768 is the width of the network. If CUDA is not in `/opt/cuda`, set the variable `CUDA_PATH`. To check that the training program works, run its command `parity` ([tooling.md](tooling.md#networks-and-training), "Networks and training").

You can train on any data in the format `.binpack`. The current network was trained on the five files below, which have 106 GB together. Download them into a folder outside the repository. If a download is interrupted, start it again and it will continue:

```bash
for i in 0 1 2 3 4; do
  f=T60T70wIsRightFarseerT60T74T75T76.split_$i.binpack
  curl -L --fail -C - -o $f https://huggingface.co/datasets/vondele/from_kaggle_2/resolve/main/$f
done
```

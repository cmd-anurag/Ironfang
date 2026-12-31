# Ironfang: the rules

Ironfang is a UCI chess engine written in C++17. It uses bitboards, an alpha-beta search and a neural network (NNUE). The goal is maximum strength.

These rules apply to everyone who works here, people and AI agents alike. This file is their only home. [docs/README.md](docs/README.md) shows where everything else is written down. "The author" is Anurag Kumar, who makes the decisions.

## Hard rules

- **Only an SPRT decides** whether a change to how the engine plays goes in. Single positions, puzzles, games with a fixed number of nodes, counters and intuition never do.
- **Never force anything.** No `--force` push, `reset --hard`, `checkout -f` or `--no-verify`, no rewriting of history, no moving of release tags, no deleting of untracked work. If something fails, stop and report it.
- **AI tools may be used, and the [README](README.md) says so for the whole project.** That is why single commits, pull requests, tags, releases and code do not repeat it: no `Co-Authored-By`, no "Generated with ...".
- **Our own networks only.** Every network is trained by us and goes back to random weights. Any data may be used, also with scores from other engines, but another engine's network is never imported, fine-tuned or distilled.
- **Not a derivative of another engine.** Other engines may be read to learn which techniques exist, but the engine's code, formulas and constants are our own. Libraries, training tools and test positions may come from other projects, and [NOTICE](NOTICE) or a comment names them. Ironfang is measured only against itself, except in the gauntlet, which estimates its rating.
- **No special cases** for single positions or moves, and no tuning until one position works.
- **Secrets**, such as access tokens, never get into the repository. An AI agent does not read or print them.
- **Nothing private.** Documents, comments, commit messages and records contain no private details, such as addresses or the paths of somebody's computer.
- **`main` contains only what the engine and its releases need.** Diagnostic code stays on a branch of its own.
- **Only the author** publishes releases, and submits or announces the engine anywhere else.
- **An AI agent does not commit, push or merge in this repository without the author's approval.**

## Working

- Follow [docs/workflow.md](docs/workflow.md). Finish one task before you start the next.
- An issue is worked on in a branch of its own, never directly on `main`.
- Our own documents can be wrong. Check a claim against the measurements behind it.
- Say what you know and what you only suspect. Report your own mistakes and the steps you skipped. Disagree when the evidence does, with the author too. If you see something wrong in code you pass through, say so and propose a fix instead of working around it.
- The author decides how a change is tested. Recommend one way and give your reasons.
- New parts are written in their final form or left out, because temporary solutions distort every measurement that builds on them.
- Before a long run, say how long it will take. Take the estimate from an earlier log or a short trial.
- Before a measurement, write down which result leads to which action, and estimate what the matter can be worth at most. Plan the end of an analysis together with its beginning.
- Look at results separately by kind of position and by depth. An average can hide a loss in one part behind a gain in another.

## Building and checking

[docs/building.md](docs/building.md) explains how to build and test on each platform, and [docs/workflow.md](docs/workflow.md#a-change-that-does-not-affect-play) lists the commands to run after a change.

- There are no compiler warnings with GCC, clang and llvm-mingw. `src/syzygy` and `src/brotli` come from other projects and are not edited.
- Builds go into `build/` or a folder inside it, and nowhere else.
- After a change to move generation, to making moves or to the keys, the full perft test has to pass.
- After a change to the structure of the network or to `eval`, the trainer's parity test has to pass ([docs/tooling.md](docs/tooling.md#networks-and-training), "Networks and training").

## Commits and tests

1. Every commit message ends with a line `Bench: <number>`. If the number has not changed, no games are needed.
2. A commit message is one line that says what the change does, followed by the `Bench:` line.
3. A commit contains one change that is complete and can be reverted on its own. It may be small. Minor corrections to the wording of documents or comments are collected into one commit.
4. A change that alters the bench is made on a branch, and so is a new value in `include/searchparams.h`. It needs a passed SPRT at the short time control. Changes to the search need a second one at the long time control. Simplifications are tested with `--bounds nonreg`. The bounds are never widened.
5. Rules of the search that depend on each other are changed and tested together. If such a set brings no gain, it is put aside as a whole, because its parts would be too small to measure.
6. An SPRT runs until it passes or fails. A test that was stopped does not count as passed. It may be stopped early in these cases:
   - The author says so.
   - A large gain was expected, and a checkpoint was agreed on before the start, usually "after 1,000 games, stop if the result is below +10 Elo". For small expected gains there is no checkpoint.
   - No difference was expected, and a limit for the number of games was agreed on before the start.
   - The whole error margin still lies below zero after at least 1,000 games. Then propose to stop.
7. Tests, training and speed measurements never run at the same time on one computer, because they distort each other.
8. From the log of a test, read only the lines that start with `Elo`, `LLR`, `Games` and `Ptnml`.
9. A new network becomes the default only after it has passed an SPRT against the current one.
10. Releases are made from a clean `main`, with `./dev release`. Nothing else changes the version number.
11. Run `./dev setup hooks` once after you have cloned the repository. From then on, git checks these rules by itself at every commit and push, as far as a program can ([docs/tooling.md](docs/tooling.md), "The check of the rules"). If it refuses something, correct the cause.
12. Only the author can let a change into `main` whose test did not pass. The decision is recorded with `./dev accept`, and an AI agent runs this command only if the author has said so explicitly.

## Code style

- Types are written in `PascalCase`; functions, variables and members in `camelCase`; private data members end in `_`; fixed sizes are `UPPER_SNAKE`; tuned values are `PascalCase` and `constexpr`. Pieces are named, not numbered. Headers use `#pragma once`.
- Comments are for a reader who is new to the code. They explain what something does and why, and give contracts, units and ranges, in normal sentences. Every header starts by saying what it contains. A comment does not repeat the next line, and it contains no dates, versions or experiments.
- Format what you change: `git ls-files '*.cpp' '*.h' | xargs clang-format -i`.
- Code that is easier to read must not be slower.

## Traps

- Square 0 is a8 and square 63 is h1, so White moves toward smaller numbers. The networks and all tables depend on this.
- `BitBoard` stays one block of 256 bytes without pointers, because moves are taken back by copying it. A new key has to be added to `computeKeys` as well.
- The list of positions in `src/bench.cpp` is not edited, because that would change the bench of every version.

## Documentation

- Every fact has one home. Other documents link to it and do not repeat it.
- Everything is written in complete sentences that a person can follow, and for readers who do not know the project.
- Documents state facts, results and rules. They do not justify or defend them afterwards, and they do not explain more than the reader needs.
- `docs/code/` describes how the code works now. It contains no history, no dates and no experiments. A change to how the engine works includes the change to its description.
- `docs/code/` explains above all why the engine does something, in as few words as possible, to a reader who does not know how engines think. The reason stands where the thing itself is described, not in a section of its own. A rule of chess gets one sentence at most.
- [docs/findings.md](docs/findings.md) says what the measurements have taught us, including what did not work.
- A rule that exists only in a conversation or in an agent's private memory does not exist. Write it down here.

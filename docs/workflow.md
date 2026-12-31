# Workflow: the steps for each kind of work

[RULES.md](../RULES.md) says what the rules are. This page says how to work by them.

| what you change | section |
| :-- | :-- |
| documents, comments, names, tools | [A change that does not affect play](#a-change-that-does-not-affect-play) |
| how the engine plays | [A change to how the engine plays](#a-change-to-how-the-engine-plays) |
| less code for the same strength | [A simplification](#a-simplification) |
| only the speed | [A faster engine](#a-faster-engine) |
| the network | [A new network](#a-new-network) |
| the version | [A release](#a-release) |

## Before and after

1. Make sure that you start from a clean state: `git status` shows no changes, and the bench is the one in the newest commit message.
2. Find out what is already known. Look the topic up in [findings.md](findings.md) and in `docs/tests.tsv`, where `./dev` records every match.
3. If the work belongs to an issue, create a branch for it. Where a section below says "commit to `main`", commit to this branch instead, and merge it when the work is finished.
4. Do the work, following the matching section below.
5. Bring everything to an end as described under [Finishing](#finishing).

If you cannot write to this repository, [CONTRIBUTING.md](../CONTRIBUTING.md) says how your change gets into `main`.

## A change that does not affect play

For documents or comments only, nothing needs to be built or tested. For any other change, build the engine, run the tests, and compare the bench with the newest commit (for other platforms, see [building.md](building.md)):

```bash
cmake -S . -B build -G Ninja && cmake --build build
ctest --test-dir build --output-on-failure
./build/ironfang bench
git log -1 --format=%B | grep Bench
```

The two `Bench:` numbers have to match. If they do not, your change does affect play, and the next section applies. (`ctest` runs `perft_test`, `tt_test`, `search_test`, `uci_test` and a short `bench`, but does not check the full bench number.)

Run these as well when the change touches the matching part:

- Move generation, making moves or the keys: `./build/perft_test full 12` (the number is the thread count).
- The structure of the network or `eval`: the trainer's parity test ([tooling.md](tooling.md#networks-and-training), "Networks and training").
- The processor-specific network code: check every target ([tooling.md](tooling.md#checking-every-kind-of-processor), "Checking every kind of processor").
- Code that the search uses all the time: measure the speed with `./dev nps main wt` (see [A faster engine](#a-faster-engine)).

Then commit to `main`.

## A change to how the engine plays

1. **Create a branch** with a short name.
2. **Write down what you expect**: why the change should help, and by how much. Changes that promise less than about 5 Elo are hard to prove on their own. Put several well-founded ones together and test them once.
3. **Build and test** with the commands from [A change that does not affect play](#a-change-that-does-not-affect-play) (the bench should now differ). Commit the change with its new bench.
4. **Examine the change before you spend hours on games.** A new rule for leaving out moves, for example, should be compared with the old one at the same number of moves left out, separately for each depth. Otherwise it may only look better because it does more or less of the same.
5. **Start the short test** and give it a note:

   ```bash
   ./dev sprt main <branch> --note "what is tested"
   ```

6. **Look at the log after a minute** to see that games are being played, without crashes, illegal moves or losses on time. If the test runs unattended, read [tooling.md](tooling.md#long-runs), "Long runs", first.
7. **If the short test passes**, run the long one with `--tc ltc`, if the rules ask for it.
8. **If everything has passed**, commit the new lines of `docs/tests.tsv` on the branch and merge it into `main`. Describe the change in [code/](code/README.md).
9. **If a test fails or is stopped**, leave the branch as it is. The result still has to be written down, as described under [Finishing](#finishing), so that nobody tries the same thing again.

## Reading an SPRT

```bash
grep -E '^(Elo|LLR|Games|Ptnml)' .dev/runs/<id>.log | tail -4
```

The LLR decides. At +2.89 the change has passed, and at −2.25 it has failed. Any value between them only means that the test is not finished.

The Elo value comes with an error margin, and the true value lies within it in 95 of 100 cases. The margin shrinks slowly: it is about ±19 Elo after 300 games, ±11 after 1,000 and ±6 after 3,000. Early results therefore jump up and down, and that means nothing.

How long a test takes depends on how large the gain really is. On the [test computer](README.md#the-test-computer), about 1,900 short games are played per hour, or about 380 long ones. For the short test this means:

| true gain | games | hours |
| :-- | --: | --: |
| 25 Elo | 1,600 | 1 |
| 10 Elo | 4,000 | 2 |
| 5 Elo | 10,000 | 5 |
| none, until the test fails | 22,000 | 11 |

To stop a test, use `pkill -INT fastchess`. The result is recorded as stopped.

## A simplification

Work as for any other change to how the engine plays, but start the test with `--bounds nonreg`. If the simpler version is exactly as strong as the old one, the test needs about 23,000 games to pass. That is why a limit is agreed on beforehand. If the limit is reached and the result is not clearly negative, the simpler version stays.

## A faster engine

The bench has to stay the same, because the engine should search the same positions in less time. Measure the speed with `./dev nps main <branch>` while nothing else is running on the computer. No games are needed. If the engine is faster, commit the change to `main`.

## A new network

1. **Estimate first**: how much slower will the engine become, how long will the training take, and what can be gained at best?
2. **Try the idea on a small scale.** Training on one billion positions takes about two hours and is enough to compare two ideas with each other.
3. **Train the network** and export it, as described in [tooling.md](tooling.md), "Networks and training". Run the parity test.
4. **Test it** against the current network. The file does not have to be committed for this:

   ```bash
   ./dev sprt main main:path/to/new.nnue --note "data and settings"
   ```

5. **If it passes**, upload the file and add the network to `nets/nets.json`, including its checksum, data and settings. Make it the default, and commit with the new bench.

   ```bash
   gh release upload nets nets/ifn-XX.nnue --repo cmd-anurag/Ironfang
   ```

## A release

1. Check that `main` contains everything that should be in the release, and nothing else.
2. Let the new version play against the last release: `./dev match vOLD main --games 1000`. If there is a crash, an illegal move or a loss on time, find the cause first.

   ```bash
   grep -iE 'illegal move|disconnect|loses on time|timeout|stall|crashed|terminated' .dev/runs/<id>.log
   grep -E '^\[Termination ' .dev/runs/<id>.pgn | sort | uniq -c
   ```
3. Compare the speed with the last release, not only with the last commit: `./dev nps vOLD@x86-64-bmi2 main@x86-64-bmi2 --pairs 12`, and the same for `x86-64-sse41-popcnt`. If the new version is slower and no change explains it, find the cause first.
4. Run `./dev release vN`. It takes about 25 minutes. [tooling.md](tooling.md) explains what it does and how to continue after an error.
5. Download one of the published archives and run its bench, as a user would.

## Finishing

1. Check that the results of your matches are in `docs/tests.tsv`, including those that failed. `./dev` writes them there, together with your notes.
2. If a result changes or adds to what [findings.md](findings.md) says, correct that page. Failed ideas belong there too if they save others the same work.
3. If the engine works differently now, update its description in [code/](code/README.md).
4. If the author has made a decision from which a rule follows, add it to [RULES.md](../RULES.md).
5. Commit your work, and make sure that nothing you started is still running.

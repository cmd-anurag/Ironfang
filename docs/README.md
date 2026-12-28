# Documentation: where everything is

If you are new here, take three steps:

1. Set up your machine with [setup.md](setup.md).
2. Read the rules in [RULES.md](../RULES.md). They are two pages long and apply to people and AI agents alike.
3. Follow [workflow.md](workflow.md) while you work.

If you want to understand the engine itself, start with [the tour of the code](code/README.md).

## The documents

Every fact has one place, and the other documents link to it.

| document | answers the question | when to read it |
| :-- | :-- | :-- |
| [workflow.md](workflow.md) | What are the steps for this kind of work? | while doing the work |
| [setup.md](setup.md) | What do I have to install, and how? | once per machine |
| [building.md](building.md) | How do I build the engine on my platform? | before you build it |
| [tooling.md](tooling.md) | Which tool do I use for what, and how? | when you need the tool |
| [code/](code/README.md) | How does the engine work? | before you change its code |
| [findings.md](findings.md) | What did the measurements teach us? | before you propose or try something |

`./dev` records the result of every match in `docs/tests.tsv`, which it creates at the first one. Old lines in it are not changed. The other documents describe the present.

## The test computer

The times and speeds in these documents were measured on a laptop with an Intel i5-1240P (16 threads) and an NVIDIA RTX 2050, unless they say otherwise. Your computer may be faster or slower.

## The folders

| folder | contents |
| :-- | :-- |
| `src/`, `include/` | the engine |
| `tests/` | the test programs and their data |
| `tools/`, `dev` | the project's own tools |
| `train/bullet/` | the program that trains the networks |
| `web/engine/` | the browser engine's worker |
| `nets/` | the list of networks; the network files are downloaded and are not in git |
| `cmake/` | settings for building programs for Windows, Linux on ARM and Android on a Linux computer |
| `build/` | everything that is compiled; not in git, and safe to delete |
| `.dev/` | downloaded tools and the logs and games of your tests; not in git, so it exists only on your computer |

The network files are in a [release called `nets`](https://github.com/cmd-anurag/Ironfang/releases/tag/nets), and the programs in the other [releases](https://github.com/cmd-anurag/Ironfang/releases).

## Words you will meet

| word | meaning |
| :-- | :-- |
| bench | The number of positions the engine visits in a fixed search. It works like a fingerprint: two versions with the same bench play the same moves. |
| functional change | A change that alters the bench, and therefore the way the engine plays. |
| SPRT | A match between two versions that goes on until the result is statistically clear. The letters stand for sequential probability ratio test. |
| STC, LTC | The short and the long time control: 8 seconds per game plus 0.08 per move, and 40 seconds plus 0.4. |
| LLR | The evidence an SPRT has collected so far. |
| gain, nonreg | The two questions an SPRT can answer: "is the new version stronger?" and "is it at least not weaker?" |
| Elo, nElo | Playing strength, and playing strength adjusted for the number of draws. The bounds of an SPRT are given in nElo. |
| ptnml | How many pairs of games ended with 0, ½, 1, 1½ and 2 points. The two games of a pair start from the same opening with colours swapped. |
| nps | Positions searched per second. |
| ply | A half-move, that is, one move by one side. |
| base, dev | In a test, the old and the new version. |
| `ifn-XX` | A network. |
| the author | Anurag Kumar. |

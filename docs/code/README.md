# How Ironfang works: a tour of the code

This folder explains the engine's code to someone who can read C++ but has not seen this project before. It describes the code as it is now. Each document covers one part, explains the ideas behind it, and names the files and functions where they live, so that you can read the code next to it.

The documents do not repeat the values of constants, because those change with every tuning. They name them instead, and the header that defines a constant gives its value, its unit and its formula. What was measured, and what did not work, is in [findings.md](../findings.md).

| document | explains |
| :-- | :-- |
| this page | the way from a UCI command to a move, and which file does what |
| [board.md](board.md) | how a position and a move are stored, and how legal moves are found |
| [search.md](search.md) | how the engine looks ahead, and how it decides what not to look at |
| [nnue.md](nnue.md) | how a position is evaluated by the neural network |
| [tt.md](tt.md) | how results are remembered between searches of the same position |
| [timeman.md](timeman.md) | how long the engine thinks about a move |

If you are new to chess engines, read them in this order. The board comes first because everything else stands on it.

## From a command to a move

Ironfang is a program without a window. A chess interface starts it and talks to it over text lines, in a protocol called UCI. `src/main.cpp` starts the program and `src/uci.cpp` reads the lines.

Suppose the interface sends `position startpos moves e2e4` and then `go wtime 180000 btime 180000 winc 2000 binc 2000`. This is what happens:

1. `uci.cpp` sets up the board and plays the moves on it. It also keeps the list of earlier positions of the game, because a repetition can only be recognised by someone who remembers them.
2. For `go`, it asks the time manager how much time this move may take. It then starts the search in a thread of its own, so that it can still react to `stop` while the engine is thinking.
3. The search looks at the position one move deep, then two, then three, and so on. Every round is called an iteration. Nobody knows beforehand how deep the time will allow it to look, and this way there is always a finished answer. Each round also shows the next one which moves to try first. After each one it prints an `info` line with its best line of play so far.
4. Inside an iteration, the search walks through a tree of positions. In each position it does the same few things. It looks the position up in the transposition table, because it may have been there before by another order of moves. It asks the network for an evaluation, which is often clear enough to end the work there. Otherwise it tries the moves, the most promising first, because one good reply is usually enough to know that the opponent will avoid this position.
5. When the time manager says so, or when the hard limit is reached, the search stops. `uci.cpp` prints `bestmove` with the move it found.

## Which file does what

| file | role |
| :-- | :-- |
| `src/main.cpp`, `src/uci.cpp` | the start of the program and the UCI protocol |
| `include/types.h`, `include/move.h`, `src/move.cpp` | pieces, colours and moves, and their conversion from and to text |
| `include/bits.h` | working with sets of squares |
| `include/bitboard.h`, `src/bitboard.cpp` | the position, making moves, exchanges on a square |
| `include/attacks.h`, `src/attacks.cpp` | the attacks of all pieces, and the lines between squares |
| `include/magic.h`, `src/magic.cpp`, `src/precomputedmagics.cpp` | the tables for bishops, rooks and queens |
| `include/zobrist.h`, `src/zobrist.cpp` | the random numbers from which position keys are made |
| `include/movegen.h`, `src/movegen.cpp` | legal moves, and questions about a single move |
| `src/search/root.cpp` | the start and the end of a search, its iterations, its threads and its output |
| `src/search/search.cpp` | the search of the tree, from the root position to quiescence |
| `include/search.h` | what the rest of the program sees of the search |
| `include/search/running.h` | what `root.cpp` and `search.cpp` share, such as the limits of the running search |
| `include/search/picker.h` | the order in which a position's moves are tried |
| `include/search/history.h`, `include/search/learning.h` | the tables from which the search learns while it runs, and how they are updated |
| `include/search/worker.h` | everything that one search thread owns |
| `include/search/ttcut.h`, `include/search/repetition.h` | when a stored result may be used, and how a coming repetition is noticed |
| `include/searchparams.h` | every constant of the search, with its formula |
| `include/nnue.h` | what the rest of the program sees of the network |
| `include/accumulator.h`, `src/nnue/accumulator.cpp` | the first layer, kept up to date from move to move |
| `src/nnue/layers.cpp` | the small layers, from the accumulators to the score |
| `include/nnue/weights.h`, `src/nnue/load.cpp` | the weights in memory, and how they are loaded |
| `include/nnue/kernels*.h` | the inner loops, for each family of processors |
| `include/tt.h`, `src/tt.cpp`, `include/largepage.h` | the transposition table and the memory it lives in |
| `include/timeman.h`, `src/timeman.cpp` | the time manager |
| `include/tablebase.h`, `src/tablebase.cpp`, `src/syzygy/` | endgame tablebases, read by the Fathom library |
| `include/wdl.h`, `src/wdl.cpp` | the win, draw and loss chances shown with `UCI_ShowWDL` |
| `include/bench.h`, `src/bench.cpp` | the `bench` command, which searches a fixed list of positions to a fixed depth |
| `src/wasm/web.cpp`, `web/engine/` | the entry points of the browser engine and its worker |
| `tests/` | the test programs |

## Scores and their units

A score is always given from the point of view of the side to move: a positive number means that the side to move is better. When the search goes one move deeper, the point of view changes, and that is why you will see minus signs in front of every recursive call.

Inside the engine, scores are in the network's own unit, in which 250 stands for 100 centipawns. `NNUE::toCentipawns` converts them for the output. The scale is chosen so that +100 centipawns in the middlegame means a 50% chance to win.

Some scores do not come from the network. A mate is `MATE_SCORE` minus the number of half-moves until it happens, so that a shorter mate is worth more. A win known from a tablebase is a little lower than any mate. Everything beyond `DECISIVE_SCORE_THRESHOLD` belongs to one of these two groups, and the code calls such a score decisive.

The win, draw and loss chances of `UCI_ShowWDL` are for display only. `wdl.cpp` calculates them from the score and the material on the board, with a formula that was fitted to Ironfang's own games. The search never looks at them.

## Threads

The interface's lines are read in one thread, and the search runs in others. What each search thread needs for itself is collected in a `Worker`: its own board, its own network state, its own learning tables. The threads share only the transposition table and a few flags such as "stop now". This keeps them from waiting for each other. How several search threads work together is explained in [search.md](search.md), "Several threads".

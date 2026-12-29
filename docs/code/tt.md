# The transposition table

Files: `include/tt.h`, `src/tt.cpp`, `include/search/ttcut.h`, `include/largepage.h`.

## What it is for

The same position can be reached by different orders of moves, and every iteration of the search visits most positions of the one before again. The transposition table remembers what was found out about a position, so that the work is not done twice. It helps in three ways:

- If the position was already searched deeply enough, the stored result can replace the search completely.
- If it was searched less deeply, its best move is still very likely the best one to try first, and trying the best move first is what makes the search fast.
- The evaluation of the network is stored too, so the network does not have to run again.

## What an entry holds

An entry has 16 bytes: 8 for the key of the position and 8 for the data.

| part | meaning |
| :-- | :-- |
| score | the result of the search |
| evaluation | what the network said about the position, before any correction |
| move | the best move found |
| depth | how deeply the position was searched |
| bound | whether the score is exact, or only a lower or an upper limit |
| PV flag | whether the position was part of a main line |
| age | which search wrote the entry |

The bound needs an explanation. The search often stops looking at a position as soon as it knows that the result is good enough or too bad to matter. In that case it does not know the exact value. It only knows that the value is at least, or at most, a certain number, and that is what the bound says.

Four entries form a cluster of 64 bytes, which is exactly what the processor reads from memory in one step. The lowest bits of the key select the cluster, and all four entries in it are checked. The number of clusters is always a power of two. If you set `Hash` to 100 MB, the table therefore uses 64 MB. If the computer cannot provide the memory, the table keeps its size. In both cases the engine says how large the table is.

## Mate scores

A mate score counts the moves from the start of the search. If "mate in 5 half-moves" were stored as it is and read at another depth of the tree, it would be wrong. The table therefore stores mate and tablebase scores relative to the position itself. `store` and `probe` convert them, which is why both want to know the `ply`, the distance from the root.

## Using a stored result

The table itself decides nothing. Whether a stored score may replace a search is written down in one place, the function `ttCutoff`. All of these conditions have to hold:

- The stored search was at least as deep as the one that is needed now.
- The bound points the right way. A lower limit helps only if it is already high enough, and an upper limit only if it is already low enough.
- The 50-move rule does not get in the way. The key does not contain the counter for this rule, so a stored score may come from a moment when there was more time left. If the stored line is so long that it could run into the draw, the score is not used.

The search never uses a stored result to skip a position of the main line, because that would cut the line it reports short.

## Which entry has to go

If the position is already in its cluster, its entry is updated. The new result replaces the old one unless the old one comes from the current search and is clearly deeper. An exact result also replaces one that was only a limit. In every case, the best move is refreshed.

If the position is new and the cluster is full, one of the four entries has to go. It is the one with the smallest depth, but every search that has passed since an entry was written makes it look `TtAgeWeight` plies less deep. An old deep entry is thus worth as much as a fresh shallow one, and the table does not fill up with results from earlier moves of the game. The age is a small counter that goes up with every `go`.

A position whose evaluation is known but which has not been searched yet gets an entry too. It has no bound and never replaces a searched result of the same position.

## Several threads without locks

All search threads read and write the table at the same time, and locking it would cost too much. It can happen that one thread reads an entry while another is halfway through writing it, so that the key and the data do not belong together.

The table makes such an accident harmless. It does not store the key itself but the key combined with the data by XOR. When an entry is read, the same operation is applied again. If the two halves do not belong together, the result is not the key that was asked for, and the entry simply counts as not found.

## Speed

Before a new game the whole table is emptied. For one thread this would take many seconds if the table has hundreds of gigabytes, and the chess program might think that the engine hangs. Several threads therefore share the work, each with at least 1 GB.

A table of many megabytes does not fit into the processor's cache, so each access waits for the main memory. Two things reduce that wait. `prefetch` asks for a cluster long before it is needed: the search calls it before it makes a move. And `largepage.h` asks Linux to manage the table in pages of 2 MB instead of 4 KB, which spares the processor many address translations.

`hashfull`, the number shown in the `info` lines, is an estimate. It counts how many entries of a sample were written by the current search.

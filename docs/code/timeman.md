# The time manager

Files: `include/timeman.h`, `src/timeman.cpp`. The part that measures the time is in `src/search/root.cpp`.

## The task

In a game with a clock, the engine has to decide how long to think about each move. If it spends too little, it plays below its strength. If it spends too much, it gets into time trouble or loses on time. The time manager solves this in two steps. Before the search starts, it sets two limits. While the search runs, it decides after every iteration whether starting another one is worthwhile.

The two limits are:

- the **optimum**, the time a normal move should take;
- the **maximum**, which is never exceeded, whatever happens.

## Setting the limits

The time manager imagines that the game will last a certain number of further moves, the horizon. At the start of the game the horizon is about 40 moves, and it shrinks as the game goes on, but never below a minimum. Without an increment the minimum is much higher, because then the remaining time has to last for the rest of the game.

It then adds up the time that will be available over the horizon: the clock, plus the increments still to come, minus a small loss per move for the transmission (`Move Overhead`). Dividing by the horizon gives the time for an average move.

Not every move is average, though. Middlegame moves are usually the difficult ones, so their share is raised by up to `MidWeight`. The increase fades in after the opening and fades out toward the endgame.

Finally, two caps protect the clock. The optimum may use only a certain part of the remaining time. The maximum is limited to a multiple of the optimum, and also to a part of the clock plus the increment.

If the clock is refilled after a number of moves, as in "40 moves in 15 minutes", the interface sends `movestogo`. The horizon is then never longer than the moves that are left until the refill.

These examples show what comes out, in seconds:

| situation | optimum | maximum |
| :-- | --: | --: |
| 3 minutes + 2 seconds per move, first move | 6.5 | 14.3 |
| the same game, move 20, 2 minutes left | 8.1 | 17.8 |
| the same game, move 60, 20 seconds left | 3.3 | 5.0 |
| 3 minutes without increment, move 20, 100 seconds left | 3.3 | 7.3 |
| 40 moves in 15 minutes, first move | 22.5 | 49.4 |

## Stopping between iterations

Each iteration takes longer than the one before, so one that is started late will probably not be finished. After every iteration the search therefore calls `shouldStopBeforeNextIteration`. The function adjusts the optimum to what the search has seen so far:

- **The choice is clear.** If most of the work of the last iteration went into the best move, the alternatives were refuted quickly. The engine saves time.
- **The choice is unstable.** If the best move has just changed, or the score has dropped noticeably, the next iteration may well change it again. The engine takes up to twice the time.
- **The position is getting worse.** The more the score falls, the more extra time the move gets, up to a limit. The planned move has run into trouble, and this is the moment when finding a better one is worth the most.

The search stops if the adjusted time is used up. It also stops if a large part of it is gone, because the next iteration would hardly finish. How large that part is depends again on how clear the choice is. The maximum remains the upper limit in all cases.

There is one more reason to stop. If the engine has found a forced mate and has searched twice as deep as the mate is long, looking further is pointless, and the move is played at once.

## The hard limit

While an iteration is running, every search thread looks at the clock after every 1024 positions and stops everything once the maximum is reached. The only exception is the very first iteration, which is always finished, so that there is a move to play.

## Without a clock

With `go movetime`, the engine uses the given time minus the overhead, and the rules above do not apply. With `go depth`, `go nodes` or `go infinite` there is no time limit at all. In particular, `go infinite` keeps waiting for `stop` even if the search has nothing left to do.

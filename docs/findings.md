# What we measured

[The description of the code](code/README.md) explains how the engine works. This page collects the measurements behind it, and also the ideas that led nowhere, because they save others the same work. It is a selection of results that still hold for the engine as it is now, not a complete record. Some of them were measured with earlier versions.

Unless something else is said, a gain in Elo comes from games of Ironfang against Ironfang with 8 seconds per game plus 0.08 per move. The value after ± is the 95% margin. A test that stops as soon as it has passed shows a slightly too large gain, because lucky runs stop earlier.

## How strength is measured

Only games decide whether a change makes the engine stronger. These results show why nothing else is good enough:

- **Fewer mistakes do not have to mean more strength.** A set of new pruning rules made 25% fewer wrong decisions with the same amount of work. In 2,018 games it was worth −1 ± 8 Elo.
- **Gains shrink when there is more time.** A version that tried 1.8 times as many quiet moves before it skipped the rest gained 43 Elo with 10,000 positions per move, 28 with 100,000, and 20 ± 8 at 8 seconds per game. At 40 seconds per game nothing was left of it (−9 ± 26 after 196 games). Changes to the search are therefore tested at a longer time control too.
- **A rule can look better by cutting somewhere else.** When late-move pruning also read the history of the next move, it made 18% fewer errors. Most of that came from moving the cuts to depths where errors are rare. With the same number of cuts at every depth, 2.5 ± 1.0% were left.

## What each part of the search is worth

What would the search gain if one of its parts always decided correctly? To find out, 52,319 random parts of real search trees were searched again, with the right decisions looked up beforehand. An error is a result that differs from that of a search five plies deeper. The last column says how many times as many positions the normal search would need to be equally good.

| if this were perfect | errors | positions searched | is worth |
| :-- | --: | --: | --: |
| the order of the moves | same | × 0.74 | × 1.35 |
| the reductions | −11% | × 1.16 | × 1.22 |
| the skipping of moves | −5% | × 1.01 | × 1.15 |
| razoring and reverse futility pruning, null move, ProbCut, multi-cut, the cuts in quiescence search | −3% or less | × 1.00 to 1.07 | × 0.99 to 1.01 |
| all of these together | −18% | × 0.78 | × 2.31 |

- **Four out of five errors remain even with perfect decisions.** Only more depth or a better evaluation can avoid them.
- **Little of the rest can be reached.** An order learned from everything the search knows would save 0.5% of the positions, of 33% that a perfect order would save at the same nodes.
- **The rules are rarely wrong.** Between 0.1 and 1.5% of the moves they leave out would have refuted a position that no other move refuted.

This agrees with the games. Redesigning whole parts of the search gave no measurable gain:

| what was redesigned | Elo | games |
| :-- | --: | --: |
| how depth is distributed between moves | +3.5 ± 11.7 | 1,000 |
| the rules that give up a whole position, with one common model of the evaluation's error | +6.3 ± 12.1 | 1,000 |
| extensions | −5.2 ± 14.8 | 600 |
| several common techniques added together | −5.4 ± 15.4 | 580 |

What did help was replacing a set of rules that were shown to be wrong. Late-move pruning was the main one: the number of moves it allowed grew with the square of the depth, and at low depth it was wrong far too often. Now the number grows evenly with the depth. The whole set, tested together, was worth 40 ± 12 Elo.

**Tuning the constants.** All 111 constants of the search were tuned at once in 20,000 games. A version with the new values gained 25 ± 9 Elo over the one before. The same version without them gained 27 ± 12. So the gain came from the new code. The tuned values may have added a few Elo or none, which this many games cannot tell.

**The error of the evaluation does not grow with the depth.** In 4.4 million positions, a lead of about one pawn over beta was equally safe at depth 1 and at depth 12. The margin of reverse futility pruning grows with the depth for another reason: the more work a cut saves, the more a wrong one costs. A constant margin would accept as many errors at high depth as at low depth.

## Piece values

The search needs to know what a piece is worth, and the network can tell. There are two ways to ask it, and they give different answers. One removes a piece from many positions and looks at how far the evaluation drops. The other lets the two sides trade pieces and finds the values that predict who has gained. The values are in the network's unit, in which 250 stand for 100 centipawns. The first way used 242,600 positions, the second 129,000.

| | pawn | knight | bishop | rook | queen |
| :-- | --: | --: | --: | --: | --: |
| after removing the piece | 332 | 1,247 | 1,347 | 1,580 | 2,263 |
| after trades | 335 | 1,263 | 1,340 | 1,774 | 3,594 |

A side that has lost its queen for nothing is lost, and in lost positions the evaluation hardly drops any further. That is why the queen looks so cheap in the first row. With values from single removals, a queen was worth less than a knight and a bishop, and 15 of 56 kinds of trades had the wrong winner. With the values from trades, none has.

Both rows have a use. Futility pruning asks how far the evaluation moves when a piece is won for nothing, so it uses values like those in the first row. The exchange function `see` compares pieces with each other and uses the second. In games, the correction made no measurable difference (+3 ± 11 Elo).

Fixed values cannot follow the phase of the game. With at most six pieces left, the network prefers two rooks to a queen. In the middlegame it is the other way round.

## What a score means

Scores are shown so that +100 centipawns in the middlegame mean a 50% chance to win. This was measured in 888,000 positions from 5,679 games. The same chance needs a much higher score when there is less material on the board, counted here for both sides with 1, 3, 3, 5 and 9 points for the pieces:

| material on the board | 70–78 | 54–61 | 38–45 | 22–29 | 14–21 | 0–13 |
| :-- | --: | --: | --: | --: | --: | --: |
| score for a 50% chance, in centipawns | 85 | 100 | 120 | 162 | 262 | 626 |

No single scale can therefore turn a score into a chance. `UCI_ShowWDL` does it with a formula that also reads the material. It fits the measured scores for a 50% chance within 5%. With more time per game, the evaluations are more decisive, and the formula then shows somewhat too many draws.

## The network

**Width.** With a first layer of 1,024 numbers per side, the engine was 31 ± 14 Elo stronger than with 512 when both searched the same number of positions. With equal time it was 57 ± 18 weaker, because it was slower. The width of 768 is the compromise. Both networks of this comparison were trained on one billion positions.

**Data.** Five billion positions instead of one were worth 184 ± 24 Elo. The step from 512 numbers and 5 billion positions to 768 numbers and 15 billion was worth another 81 ± 17. The kind of data matters as well. One large set, taken as it is, cost about 40 Elo, both alone and as half of a mixture. The network trained on it judged most positions as well as the others, but it was badly wrong more often, mostly in endgames that were already won. We did not find out why.

**Which positions are left out.** Positions whose game ended differently than their score suggests are mostly left out of the training. Our filter is strict. When one side is a third of a pawn worse, it loses 26 to 37% of the games in the data, depending on the material, but the filter keeps only 1 to 5% of these losses. We tried a gentler filter that follows the data and keeps 38 to 90% of them. It did not help: the network trained with it was 10 ± 10 Elo weaker. Both networks were trained on one billion positions, and the test ended as soon as a gain had become unlikely, so the exact loss is uncertain.

**The average of two networks.** We trained our network further on 5.9 billion positions it had never seen. The result was no stronger than before (+1 ± 7 Elo). The average of the two, weight by weight, was 12 ± 6 Elo stronger than the first one, without any further training. The two can be averaged because one was trained on from the other, so every weight still has the same task in both. The average probably cancels part of what is chance in each of them.

It did not work a second time. We trained the averaged network further on the same 5.9 billion positions, with the gentler filter and a higher weight of the game result. The result was 21 ± 15 Elo weaker after 480 games, and the average of the two was 6 ± 8 Elo weaker after 2,176. We stopped both tests there, so the exact values are uncertain. The average apparently helps only if both networks are about equally strong.

**Inputs for attacks.** A network could also be told which piece attacks which. We built the inputs with empty weights to measure their price before training anything. The engine ran at 0.67 to 0.75 of its speed. Such a network would have to be 58 to 80 Elo better per position just to break even.

**A fifth of the first layer is never used.** 20.8% of its rows belong to inputs that cannot occur, such as a pawn on the first rank. They cost space in the file but no time.

### The small network for the browser

The browser engine uses the same network with 8 instead of 16 bits per number in the first layer. Together with a good compression this reduces the download from 105 to 24 MB.

- One step size for all numbers was better than finer steps for each row or king square. Finer steps bring the single numbers closer to the originals but make the evaluation worse.
- The rows of neighbouring king squares are similar. Storing only the difference to them is what makes the file small.
- The evaluation changes by 4.7 centipawns on average. No loss of strength was found (+11 ± 24 Elo after 280 games).
- The engine does not become faster, although it reads only half as many bytes.

## Speed

**What speed is worth.** A version that was 1.20 times as fast won by 35 ± 11 Elo. It also contained the new exchange values, which had measured +3 ± 11 on their own.

**What made it faster.** Thirteen changes that do not alter a single decision gave these 20%. The most useful ones follow one idea: do not wait, and do not calculate anything twice.

| change | speed |
| :-- | --: |
| find the best quiet move by comparing many keys at once, without a branch for each move | × 1.043 |
| rate quiet moves while they are generated, so that what depends on the piece is looked up once | × 1.041 |
| keep four positions per king square in the cache for new accumulators, not one | × 1.035 |
| write down only the part of a move that the network needs | × 1.015 |
| do other work first while a table entry is on its way from memory | × 1.013 |
| take back a move by copying the whole board | × 1.013 |
| ask for the table entry of the next move one move early | × 1.011 |

Large memory pages are worth about 3% where the system does not use them by itself, and a build that is optimised with a profile of the engine's own bench another 2 to 3%.

**What did not help**: smaller numbers in the first layer, other kinds of profiles, another linker, aligning functions in memory, and rearranging the finished program with BOLT. A cache for evaluations would have nothing to do, because the transposition table already stores them. Fewer than one evaluation in 2,000 is of a position that was evaluated before.

**Measuring small gains.** Two identical copies of a program can differ by 0.5% in speed for as long as the files exist, because of where they lie in memory. More runs do not help against that. For gains below 1%, both programs run at the same time on two equal processor cores, each run from a fresh copy, and the cores are swapped. This gives ±0.3% in less than a minute.

## Threads

With four threads instead of one, Ironfang is 86 ± 16 Elo stronger. It then searches 2.6 times as many positions per second on the [test computer](README.md#the-test-computer).

## Time

- An iteration takes about 1.7 times as long as the one before at 8 seconds per game, and 1.8 times at 40 seconds.
- On average, a move uses 76% of its planned time at the short time control and 68% at the long one, because the engine does not start an iteration that it would hardly finish.
- A plan that spent a fifth less time in moves 15 to 30, to have more later, looked weaker (−11 ± 13 Elo). Moves in the middlegame therefore get a larger share.
- The constants of the time manager were set with a simulation. They have never been tuned in games.

## Correctness

- **Moves.** All legal moves, their keys and the answers to questions about single moves are checked in more than a million positions.
- **Accumulators.** Updated accumulators were compared with newly calculated ones in 470 million evaluations, without a difference. Five errors planted on purpose were all found within 40 games. Without such a control, a test that finds nothing says little.
- **Illegal positions.** The search assumes that a king can never be captured. A position in which the side that has just moved is in check made it read outside a table. Such positions are now refused when they are entered.

# The search

Files: `src/search/root.cpp` for the root, its iterations and the threads, `src/search/search.cpp` for the tree, `include/search/` and `include/searchparams.h`.

## The idea

To find a good move, the engine tries its own moves, the opponent's replies, its replies to those, and so on. The positions form a tree, and at the ends of the tree the network says who stands better. If both sides always choose what is best for them, one can calculate back from the ends to the root and knows which move to play.

The trouble is the size of the tree. There are about 35 moves in an average position, so looking only six half-moves ahead would already mean almost two billion positions. The whole art of the search is therefore to leave things out. Ironfang does this in two different ways:

- **Without any risk**, by alpha-beta. Once a reply has been found that refutes a move, the other replies do not matter. How much this saves depends on the order of the moves. If the best move always came first, the two billion positions would shrink to about 86,000. If it always came last, nothing would be saved. That is why the engine puts so much work into guessing the best move before it searches it.
- **With a small risk**, by judging that a move or a whole position is very unlikely to matter, and looking at it less deeply or not at all. The time saved is spent on looking deeper everywhere else, and that is worth more than the occasional mistake. Most of this document is about these judgements.

## The window: alpha and beta

Suppose the engine has found a move that keeps the game level, and now looks at a second one. The first reply it tries wins a rook. It can stop right there. The second move is worse than the first, and it does not matter how much worse.

Two numbers carry this idea through the whole tree, and every call of `search` receives them. Alpha is the score that the side to move can already get elsewhere. Beta is the score at which the opponent would avoid this position, because the opponent has something better elsewhere. Only a score between the two is really interesting.

- If a move scores beta or more, the position is finished. The opponent will not allow it, and it does not matter how much better it could be. This is called a cutoff, or a fail high.
- If no move scores more than alpha, the position is not good enough. This is called a fail low.

Usually the window is as narrow as possible, and beta is alpha plus one. The search then answers only a yes-or-no question, "is this better than alpha?". That costs far less than finding the exact score, because a single good reply is enough for a "no". And "no" is what the engine expects, because the move it believes to be the best was searched first. Only positions on the main line are searched with a wide window. The code calls these PV nodes, for principal variation, and handles them in a separate version of the function (the template parameter `PV`).

## Three kinds of positions

The search has an expectation for every position before it looks at it:

- A **PV node** lies on the main line and needs an exact score.
- A **CUT node** is expected to have a move that refutes the opponent's last one.
- An **ALL node** is expected to have none, so all its moves will have to be tried.

The expectation tells the search where effort is wasted. At a CUT node one good move is enough. If the most promising moves have not refuted the position, the late ones hardly ever will, so they get less depth there than anywhere else.

The kinds alternate. If a position is expected to be refuted by its first move, then the position after that move is one in which nothing helps, and the other way round:

| position reached by | is expected to be |
| :-- | :-- |
| the first move of a PV node | a PV node |
| the first move of a CUT node | an ALL node |
| the first move of an ALL node | a CUT node |
| any later move | a CUT node |
| a later move that is searched again at full depth | an ALL node |

The last row follows from the shallow look that came before. It said that the move is good, so the opponent probably has nothing against it.

The expectation can be wrong, and nothing breaks if it is. It only decides how much effort a position deserves.

## What a returned score means

The search is fail-soft. That means it returns the score it really found, even if the score lies outside the window. A value of alpha or less is an upper limit for the true score, and a value of beta or more is a lower limit. A better limit helps later, when the stored result is used again.

This makes it important where a score comes from. A score that was found by searching is returned unchanged. A score that is a guess, or that comes from a shallower search than was asked for, may promise too much, so only part of its lead over beta is passed on. This applies to:

- quiescence search, when the evaluation alone already reaches beta (`QsPull`);
- ProbCut and multi-cut, which are explained below (`ShallowPull`).

Reverse futility pruning is the exception. It returns the evaluation as it is.

When a move is left out because the evaluation is far too low, the score it could have reached at best counts as its result. Without this, the returned upper limit would ignore the moves that were never tried.

Mates and tablebase results are never invented by such a rule. A null move, for example, can never return a mate score.

## The root and its iterations

`iterate` searches the root position to depth 1, then 2, then 3, and so on. This sounds wasteful, but it is not. Each iteration fills the tables that order the moves of the next one, and that saves more than the repetition costs. It also means that there is always a finished result when the time is up.

One more half-move rarely changes the score by much. From `AspDepth` on, an iteration therefore starts with a narrow window around the last score, because a narrow window cuts off more. This is called an aspiration window. It is wider when the score has been jumping around lately, since the last score is then a poorer guess. If the result falls outside, the window is moved and widened, and the iteration is repeated (`searchLine`).

If the time runs out in the middle of an iteration, its results are not lost. If a new move had already beaten the previous best one with an exact score, that move is played.

With `MultiPV`, the root is searched several times per iteration, and each pass leaves out the moves that were already chosen.

## One position, step by step

The function `search` handles one position. It is long, but it always goes through the same steps. The cheap ones come first, because they may make the rest unnecessary:

1. If no depth is left, hand over to quiescence search.
2. Return at once if the game would be over: a draw by material, by repetition or by the 50-move rule. Return also if even the fastest possible mate could not change the result, because a shorter one is already known.
3. Find out whether the king is in check and which pieces are pinned.
4. Look into the [transposition table](tt.md). Outside the main line, a deep enough result ends the work here.
5. Ask the endgame tablebases, if there are any and few enough pieces are left.
6. Evaluate the position, unless the king is in check. In check, a static evaluation means nothing, so all rules that need one are skipped.
7. Try to finish the whole position without looking at its moves ("Giving up a position early").
8. If there is no move from the table to start with, search a position of the main line or a CUT node one ply less deep. It is not worth the full price when the best move is unknown, and the next iteration will have one.
9. Go through the moves, best first. For each one, decide whether to skip it, extend it or reduce it, and search it.
10. Learn from the result, store it in the table and return it.

## The evaluation that the rules use

The network's evaluation goes through three steps before the rules see it:

1. **The 50-move rule.** When many moves have passed without a capture or a pawn move, the evaluation is slowly moved toward zero. Otherwise a side that is winning would be content to shuffle its pieces forever, because every such position looks equally good.
2. **Correction.** Millions of positions in one search share the same few pawn structures. If the network misjudges one of these structures, it does so in all of them. The search finds out, because it looks further than the network. It remembers in which direction, and by how much, the evaluation was wrong, and corrects it in similar positions. "Similar" means the same pawns, the same minor pieces, the same major pieces, the same pieces of one side, or the same last moves. There is one table for each kind of similarity, and together they are called the correction history. After a position has been searched, the difference between the result and the corrected evaluation goes back into these tables, unless the best move was a capture. In that case the difference comes from the exchange and says little about the structure.
3. **The transposition table.** If a stored result shows that the true score is higher or lower than the evaluation, it is the better guess and takes its place.

The code keeps both the corrected evaluation (`corrected`) and the final one (`eval`), because some rules need the evaluation without the last step.

Many rules also ask whether the position is `improving`. It is, if the evaluation is higher than the average of what it was at the side's last two turns. The evaluation says where a side stands, and `improving` says where it is heading. If things are going well, a high score can be trusted sooner, and a move that looks too weak deserves a second look.

## Giving up a position early

These rules can end the work on a position before any of its moves is searched in full. All of them say in some way that the matter is already decided. They apply only outside the main line, and never in check or when the window is about a mate.

**Razoring.** At very low depth, the evaluation is so far below alpha that only a capture could help. Quiescence search, which looks at captures, decides.

**Reverse futility pruning.** This is the opposite case. The evaluation is so far above beta that the opponent will hardly make up for it in the few moves that are left, and it is returned as the result. The deeper the search that is saved, the more a mistake costs. So the margin grows with the depth, and at high depth the rule is not used. The margin is smaller when the position is improving. Positions that were once on the main line are exempt, because a mistake there can change the move that is played.

**Null move.** The side to move passes, and the opponent gets two moves in a row. Passing is not legal in chess, but it is a very telling question: if the position is good enough even after giving away a move, it will be good enough after a real one. The answer is so clear that a much shallower search is enough. The reasoning fails where every move does harm and passing would be best (zugzwang). This occurs mostly in pawn endings, so the side to move must have a piece besides its king and pawns. At high depth, where a wrong answer would throw away a large part of the tree, the result is checked by a second search without the null move.

**ProbCut.** If a good capture beats beta by a clear margin in a shallow search, it will very probably beat beta in a deep one as well. The margin makes up for the missing depth.

## Which move comes first

Alpha-beta saves most when the best move is tried first. `Picker`, in `picker.h`, hands out the moves one by one in this order:

1. **The move from the transposition table.** It was the best one when this position was searched before, usually one ply less deep, and it mostly still is.
2. **Captures that do not lose material**, the most valuable victim first, with experience from earlier captures counted in. The search tries every move, so most positions in the tree arise from a bad one, and the punishment for a bad move is very often a capture.
3. **The killer**, a quiet move that has just refuted another move of the opponent in the same situation. The two positions differ by one move only, so what worked there often works here.
4. **The other quiet moves.**
5. **Captures that lose material**, and promotions to a lesser piece. They are rarely good, but a sacrifice has to be found somewhere.

The later groups are only generated when they are needed, and often a cutoff comes first.

Quiet moves have no obvious value, so their order comes from experience. The histories, described next, say how well a move has done before. A move also gains if it takes a piece away from an attack by a cheaper one, and loses if it walks into one. A safe check gets a bonus, because it leaves the opponent few replies.

## Learning while searching

Nobody has told Ironfang what a good quiet move is. It finds out during the search, because the same move is possible in very many positions of the tree. When a quiet move causes a cutoff, it is likely to be good in similar positions too, and the search keeps score of this in tables called histories (`history.h`). The move that caused the cutoff gets a bonus. The moves that were tried before it get a penalty, because they cost time and led to nothing. Both are larger at greater depth, because such a result cost more work and is more reliable.

What counts as a similar position differs from table to table:

| table | remembers how good a move was | because |
| :-- | :-- | :-- |
| main | for this side, depending on whether its start and its target were under attack | leaving a square in danger has a different purpose from leaving a safe one |
| continuation | as a reply to the opponent's last move, or as a follow-up to the own earlier moves | many moves make sense only as an answer or as part of a plan |
| pawn | with this pawn structure | the pawns decide where the pieces belong |
| capture | for captures: this piece taking that piece on this square | the value of the victim alone does not tell whether a capture works |

A bonus counts less the closer an entry already is to its limit. This keeps the numbers in a fixed range, and it means that recent experience weighs more than old experience, as it should in a game that moves on.

The search also learns in places other than a cutoff:

- If a stored result ends a position, the stored move gets a part of the bonus.
- If every reply to a quiet move of the opponent failed, that move was good and gets a bonus. If it was refuted at once, it gets a penalty.
- A quiet move that changed the evaluation in its own favour gets a small bonus, and one that made it worse gets a small penalty. This works before anything has been searched.

## Skipping moves

Some moves are not searched at all. This happens only at low depth, for two reasons. With few plies left, a quiet move has no time to show its point anyway. And a mistake does not last, because the next iterations reach the same position with more depth left, until the rule no longer applies.

Skipping starts only when a move has been found that does not lose by force, so that the engine never overlooks the only defence. It never happens at the root or in check.

For quiet moves:

- **Late-move pruning.** The moves come in a good order, so after a certain number of them the rest is very unlikely to help. The number grows with the depth, and faster when the position is improving.
- **History pruning.** The move has done badly so often that it is not worth a try.
- **Futility pruning.** The evaluation plus a margin does not reach alpha, and a quiet move rarely changes the evaluation by that much. The margin depends on the depth at which the move would really be searched. Moves that give check are exempt, because the evaluation does not see what a check can force.
- **Losing exchanges.** The piece could simply be taken on its new square.

For captures, there is a futility rule that adds the value of the captured piece, and a limit for how much material the exchange may lose. The limit grows with the depth, because with more moves to come a sacrifice has more time to pay off.

In positions of the main line, only late-move pruning and the exchange rules apply, and only up to `PvPruneDepth`. There are few such positions, and the choice of the move depends on them, so there is little to save and much to lose.

## Searching a move deeper

If one move is much better than all others, everything hangs on it. A mistake there could not be repaired by choosing something else, so it is worth a closer look. The search tests this for the move from the transposition table. It searches the same position again without that move, and with a window a little below the stored score. About half the depth is enough for this comparison and keeps it cheap. The outcome decides:

- **All other moves fail.** The move is singular and gets one more ply, or up to three if the others fail by a wide margin.
- **Another move also reaches beta.** Then there are at least two refutations, and it is very unlikely that both are wrong. The whole position is given up as a cutoff. This is called multi-cut.
- **Something in between.** The move is not special, and it may even be searched less deeply.

Each line has a budget for such extensions (`ExtBudget`), so that a chain of forced moves cannot grow without end.

## Searching a move less deeply

Late moves are rarely good, but leaving them all out would be dangerous. So they are searched with less depth first, and only if one of them surprises by beating alpha, it is searched again at full depth. This is called late-move reduction. It is the reason why the search reaches the depths it does, because most moves are late ones, and few of them need the second search.

The basic reduction grows with the depth and with the position of the move in the order. Then several circumstances change it:

| circumstance | reduction | because |
| :-- | :-- | :-- |
| a CUT node | more | one refutation is enough, and it is usually among the first moves |
| the position is not improving | more | a late move is even less likely to turn things around |
| the best move so far known is a capture, and this one is quiet | more | the position is about the capture, and a quiet move seldom answers it |
| several earlier moves from this position were refuted | more | the opponent seems to have an answer to everything here |
| the position is or was on the main line | less | a mistake here can change the move that is played |
| the move gives check | less | a check forces the opponent, and a shallow look may miss where it leads |
| the move is the killer | less | it has just worked in a neighbouring position |
| the move has a good or a bad history | less or more | this is what the histories are for |
| the evaluation needed a large correction | less | the network is unreliable here, so the search has to look for itself |

The reductions are calculated in units of 1/1024 ply, so that several small reasons can add up to a whole one. Captures that win or keep material are not reduced, and losing ones by one ply at most. There are only a few of them, so little would be saved, and a shallow look at an exchange is easily wrong.

After a reduced move, the position that follows looks at whether the reduction was justified. If the evaluation shows that the move was better than expected, the position takes back part of the lost depth. If the move was worse, it gives up one ply more. The code calls this hindsight depth.

## Quiescence search

The network cannot judge a position in the middle of an exchange. If the search stopped right after a queen takes a protected pawn, it would look as if the pawn had been won for nothing. So when the depth is used up, `qsearch` goes on with captures and promotions to a queen until the position is quiet. Quiet moves are left out, because they could go on forever, while captures run out by themselves.

The side to move is not forced to capture. It may also be content with the evaluation, and if that already reaches beta, the search ends there. Captures are skipped if even winning the piece would not reach alpha, or if they lose material. In check, there is no such choice, so all moves out of check are considered, quiet ones included. Once one of them has been found that does not lose by force, quiet moves that simply lose the piece are skipped.

## Draws by repetition and the 50-move rule

If a position inside the search tree has occurred before in the same line, it counts as a draw at once. If one side had something better, it could have played it the first time. Positions from the game itself have to occur twice before that, as the rules demand.

The search even notices a repetition one move earlier. If the side to move can reach an earlier position with a single move, it has at least a draw. `repetition.h` holds a table of all moves that can be taken back, indexed by the change they make to the position's key. A single lookup shows whether two positions are one such move apart.

After 50 moves without a capture or a pawn move, the game is a draw, unless the last move gave mate.

## Tablebases

With Syzygy tablebases, positions with few pieces are known exactly. At the root, `probeRoot` keeps only the moves that preserve the best result. Inside the search, `probeWDL` replaces the search of a position directly after a capture or a pawn move, because the tables do not know the counter for the 50-move rule.

## Several threads

With more than one thread, all of them search the same root position independently. They help each other only through the transposition table: what one thread has found, the others do not need to search. This works only if they are not all in the same place at the same time. Small differences in timing soon lead them apart, and every second helper starts one ply deeper to begin with. The method is called Lazy SMP. It needs almost no coordination, so the threads hardly ever wait for each other.

At the end, `chooseWorker` decides whose move is played. A thread that has found a forced mate comes first, because a mate is proven. Otherwise the threads that finished the deepest iteration count, and among them the move that most of them prefer. The scores are not compared. A thread that is one iteration behind often has the higher score only because it has not seen the refutation yet.

## Where to change something

Every number in this document has a name in `searchparams.h`, with a comment that gives its unit and its formula. The rules depend on each other: if one of them lets more moves through, the others see different positions. A change that looks obvious on paper can therefore lose strength, and only games can tell.

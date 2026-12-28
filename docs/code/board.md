# The board and its moves

Files: `include/bitboard.h`, `include/bits.h`, `include/move.h`, `include/attacks.h`, `include/magic.h` and `include/movegen.h`, with their `.cpp` files in `src/`.

The search visits more than a million positions per second, and in each of them it needs the attacks, the legal moves and a key. The less time this takes, the further the engine can look ahead. That is the reason behind almost everything on this page.

## Squares and bitboards

The 64 squares are numbered row by row from the top left of a printed diagram: a8 is 0, h8 is 7, and h1 is 63. White pawns therefore move toward smaller numbers. The text form of a position, called FEN, lists the squares in the same order. A FEN with pieces that no game can produce, such as nine pawns, is refused, because the lists of moves have no room for every imaginable position. The networks and all tables are built on this numbering.

A set of squares is stored in one 64-bit number with one bit per square. Such a number is called a bitboard. The advantage is that the processor can work on all squares at once. To find the squares that are attacked by a knight and occupied by an enemy, for example, a single AND of two bitboards is enough, where a loop would have to visit every square.

A `BitBoard` object is a whole position. It holds one bitboard for every kind of piece, one for all white and one for all black pieces. Bitboards answer "where are the knights?" at once, but not "what stands on e4?", so there is also a plain array with the piece on each square. Next to the pieces, the object stores the side to move, the castling rights, the en-passant square, the counter for the 50-move rule and several keys.

## Keys

The search constantly asks whether it has seen a position before. Comparing whole boards would be far too slow, so every position has a key, a 64-bit number that identifies it. It is made by combining random numbers, one for each piece on each square, with XOR. The technique is known as Zobrist hashing. A move changes only a few of these numbers, so the new key follows from the old one with a handful of operations.

The main key, `zobristKey`, describes the whole position. The transposition table and the repetition check use it. The other keys describe only a part of the position: the pawns, the minor pieces, the major pieces, and all pieces except pawns for each side. They let the search recognise what different positions have in common. If the network misjudges one pawn structure, for example, the search can correct this in every position with the same pawns ([search.md](search.md), "The evaluation that the rules use").

The board stores an en-passant square only if such a capture is really legal. Otherwise two positions that offer the same moves would have different keys, and the engine would miss a repetition.

## Making a move and taking it back

`makeMove` plays a move on the board and updates the keys along the way. There is no function that takes a move back. Instead, the search saves a copy of the board before the move and restores it afterwards. This is fast because the whole object is a block of 256 bytes without any pointers, and it is simple because nothing has to be undone piece by piece.

`stateAfter` calculates the new key without making the move. The search uses it to ask the memory for the next position's table entry early, so that the entry has arrived by the time it is needed.

## How a move is stored

A move fits into 16 bits, so it takes little room in the transposition table, which holds millions of them. Six bits are for the square it comes from, six for the square it goes to, and four for a flag. The flag marks moves that do more than carry a piece from one square to another: a pawn's double step, castling, en passant, and promotions together with the new piece. The value 0 means "no move". Functions such as `moveFrom` and `moveFlag` read the parts, and `moveToUCI` and `moveFromUCI` convert a move to and from text.

## Attacks

The attacks of knights, kings and pawns depend only on their square, so they are read from small tables. Those of bishops, rooks and queens also depend on the pieces in their way. Following each line square by square would be slow, so there is a large table with the answer for every arrangement of blockers that matters. The only question is how to find the right row quickly.

There are two ways, and the build chooses one of them. Processors with a fast `pext` instruction collect the relevant bits directly. All others multiply them with a "magic" number that happens to map every arrangement to its own row. Both give the same result.

## Finding the legal moves

The simple way to find the legal moves is to play each one and see whether the king could be taken. Most of that work would be wasted, because the search often needs only the first few moves of a position. Ironfang turns it around. It examines the position once, before any move is generated, and then generates only legal moves. The function `moveLimits` answers two questions:

- **Is the king in check, and what helps against it?** The result is a set of squares, `answers`, on which every piece other than the king has to land: the square of the checking piece and those between it and the king. Without a check it is the whole board, and with two checks at once it is empty.
- **Which pieces are pinned?** They may only move along the line of the pin. These lines are stored as two sets, one for ranks and files and one for diagonals.

Generating the moves then only means intersecting the attacks of each piece with these sets, and one AND removes all its illegal moves at once. Only the king needs something else, namely all squares the opponent attacks. `attackedSquares` calculates them as if the king were not there, because otherwise the square behind it would look safe from a rook.

Moves can be requested in groups (`MoveSet`): captures and promotions, quiet moves, or all of them. The search usually starts with the captures and often never needs the rest.

The same sets make it cheap to answer questions about a single move. `isLegal` checks a move that comes from the transposition table and may belong to a different position. `moveGivesCheck` tells whether a move attacks the enemy king, either directly or by opening a line.

## Exchanges on a square

Before the search spends time on a move, it wants to know whether the piece would simply be lost. The function `see` answers this without searching. It lets both sides capture on the same square in turn, always with their cheapest piece, and lets either side stop when continuing would lose material. The name stands for static exchange evaluation.

The answer is a quick estimate, because it ignores everything that happens away from that square. This is good enough to sort captures into promising and losing ones and to skip hopeless moves, and it costs a tiny part of what a search would. The function does not even calculate the exact result. It only says whether the exchange wins at least a certain amount, so it can stop as soon as that is certain.

The function takes into account that a piece can appear behind another one after a capture, and that a pinned piece may not take part. The piece values it uses, `SeeValue`, differ from those used elsewhere in the search. They are chosen so that adding and subtracting them gives the right winner of an exchange.

## Draws the board can see

`isMaterialDraw` recognises positions in which nobody can be mated, such as king and knight against king, so that the search does not waste time on them. Repetitions and the 50-move rule depend on the moves that came before, so the search takes care of them.

## How it is tested

The classic test for move generation is called perft: count all positions that can be reached in a given number of moves and compare the number with a known one. `perft_test` does this for many positions. It also checks, in every position it visits, that the shortcuts above agree with the slow and obvious method, and that the keys updated move by move equal the keys calculated from scratch.

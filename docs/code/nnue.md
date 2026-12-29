# The neural network

Files: `include/nnue.h`, `include/accumulator.h`, `include/nnue/` and `src/nnue/`. The training program is in `train/bullet/`.

## What it does

The network looks at a position and returns one number: how good the position is for the side to move. It does not calculate any moves. That is the task of the search.

Nobody has written down for Ironfang what makes a position good. The network has learned it from billions of positions, each with a score and the result of its game. That way it can weigh things that are hard to put into rules, for example how much an open king matters with the pieces that are left. What it cannot do is look ahead. That is why the search plays out captures before it relies on the answer ([search.md](search.md), "Quiescence search").

A larger network would judge better, but the search asks it more than a million times per second, and a slower answer means that the engine sees less far. The network is therefore built so that an answer can be found with very little work.

The key idea has the name NNUE, for efficiently updatable neural network. The first layer is by far the largest one, but its input hardly changes from one position to the next, because a move touches only two or three pieces. The engine keeps the result of this layer and corrects it after each move, instead of calculating it again. Everything after the first layer is small.

## The input

The network sees every position twice, once through White's eyes and once through Black's. These two views are called perspectives. In each of them, the board is turned so that the own side plays up the board. "My pawn on its starting square" thus looks the same for both colours, and the network has to learn it only once.

For each perspective, every piece on the board switches on exactly one input. Which one depends on four things:

- **The piece and its square.** There are five kinds of own pieces, five kinds of enemy pieces, and one shared kind for the two kings. With 64 squares each, that makes 704 inputs.
- **The square of the own king.** The value of a piece depends a lot on where the king stands. If the king is on the left half of the board, the board is mirrored, so that 32 king squares remain. Each of them has its own set of inputs.
- **The material on the board.** There are three sets, called regimes: the enemy has a queen; the enemy has none, but there are rooks or an own queen; or neither. An exposed king means something quite different once the queens are gone.

This gives 32 × 3 × 704 = 67,584 inputs, of which at most 32 are switched on at a time. The class `InputRows` in `src/nnue/accumulator.cpp` calculates the number of an input. The name K32H3, which appears in several places, stands for this arrangement. Stockfish uses the same one. The weights are our own.

## From the input to the score

```text
   own perspective            enemy perspective
   up to 32 of 67,584         up to 32 of 67,584
          |                           |
     768 numbers                 768 numbers        the accumulators, updated move by move
          |  multiplied in pairs      |
     384 numbers                 384 numbers
          +-------------+-------------+
                        |
                   32 numbers ----------------+     from here on, one of 32 small networks
                        |                     |
                   32 numbers                 |
                        |                     |
                     1 number  <--------------+
```

1. **The first layer.** Each input that is switched on has a row of 768 numbers. All rows are added up, and the sum is called the accumulator. There is one for each perspective.
2. **Multiplying in pairs.** The 768 numbers are limited to the range from 0 to 255, and each number of the first half is multiplied by its partner in the second half. This lets the network express "this and that at the same time". The results of both perspectives are put next to each other, those of the side to move first, so the network knows whose turn it is.
3. **The small layers.** Two layers with 32 outputs each follow, and then the final one. Each output is used twice, as it is and squared. The last layer also sees the output of the first small layer directly.
4. **A shortcut.** The difference between two outputs of the first small layer is added directly to the final result. This makes it easy for the network to learn the simple part of an evaluation, such as material.

There are 32 versions of the small layers. Which one is used depends on the number of pieces and on which sides have a queen (`smallLayerSet`). An endgame can thus be judged by different rules than an opening, at no extra cost, because only one version runs at a time. Stockfish uses the same shortcut and the same 32 versions.

All calculations use whole numbers. This is faster than floating-point arithmetic, and it guarantees that every computer gets exactly the same result.

The width of the first layer, 768, is fixed when the engine is compiled (`IRONFANG_L1`). The engine can only load networks of its own width.

## Keeping the accumulators up to date

The search makes many moves whose positions are never evaluated, because the transposition table already knows the answer or a rule ends the work before that. So the engine does not update an accumulator when a move is made. It only writes down what the move changes (`recordPendingMove`).

When an evaluation is needed, `evaluateLazy` brings the accumulator up to date, separately for each perspective:

- **Usually** it finds a finished accumulator a few moves earlier in the line and applies the changes since then. A normal move removes one row and adds one, and a capture removes two and adds one.
- **If the own king has moved or the regime has changed**, all inputs are different ones, and there is nothing to build on. The accumulator then has to be calculated from the pieces on the board.

The second case would be expensive if it started from zero, so there is a cache, known as a Finny table. For each king square and regime it remembers a few positions that were calculated recently, together with their accumulators. The engine takes the one that is most similar and applies only the differences.

After such a new calculation, the engine also fills in the accumulator of the position one move earlier. The sister moves will be examined next, and they can then start from there.

## Why it is fast

- **Most of the work is skipped.** After the multiplication in pairs, many of the 768 results are zero. The engine finds the groups of four that are not zero and calculates only with those. To make whole groups of zeros more likely, `orderPairs` rearranges the numbers when a network is loaded, so that the rarely active ones stand together. The result of the network does not change.
- **The processor works on many numbers at once.** Modern processors have instructions for whole groups of numbers. The code contains a version for AVX-512, AVX2 and SSE4.1 on Intel and AMD processors, one for NEON on 64-bit ARM processors under Linux and Android, one for WebAssembly, and a plain one for everything else. Each has a file of its own, `include/nnue/kernels_*.h`. The compiler options decide which of them is built, and all of them give the same results. The sums of the first layer are the exception: `kernels.h` contains them once, and the compiler translates them for every processor.
- **The small layers use special instructions where they exist.** These layers mostly multiply small numbers in groups of four and add up the products. Newer processors do this in a single step: with VNNI on Intel and AMD, and with the dot product instructions on ARM. Without them, the same sum takes a few steps more. The ARM instruction expects numbers with a sign, while the inputs of the layers have none. Both readings agree, because no input is larger than 127.
- **The memory is arranged for it.** The rows of the first layer take about 100 MB and are read in random order, so they live in large memory pages.

## The network files

The default network is part of the program: the compiler copies the file into it. The UCI option `EvalFile` loads another one. The engine checks a file before it uses it, and keeps the old network if something is wrong.

There are two formats. All numbers are stored with the lowest byte first.

**`.nnue`** contains the following, in this order:

| content | numbers |
| :-- | :-- |
| offsets of the first layer | 768 of 16 bits |
| rows of the first layer | 67,584 × 768 of 16 bits |
| then 32 times, once for each version of the small layers: | |
| first small layer | 32 offsets of 32 bits, 32 × 768 weights of 8 bits |
| second small layer | 32 offsets of 32 bits, 32 × 64 weights of 8 bits |
| final layer | 1 offset of 32 bits, 128 weights of 8 bits |

**`IFN8`** is a smaller format for the browser. It stores the rows of the first layer with 8 bits per number, arranged so that they compress well. `tools/nets/int8_net.py` creates such files and describes the format in detail.

## Changing the network's structure

The structure is defined twice: in `accumulator.h` and `src/nnue/` for playing, and in `train/bullet/src/arch.rs` for training. Both have to agree in every detail, or the engine will evaluate nonsense without any error message. The training program has a test for this, called `parity`, which compares the two on many positions.

#pragma once
// Syzygy endgame tablebases, read with Fathom: exact results for positions with few pieces, for nodes of the
// search and for the choice of the root moves. Builds without Fathom (WebAssembly) never find a table.
#include "bitboard.h"
#include "move.h"
#include <optional>
#include <string>
#include <vector>

namespace Tablebase {
// Unloads any tables, then loads those in the folder `path` (empty: none). False if it has none.
bool init(const std::string& path);
void free();
int maxPieces();  // of the largest table loaded, 0 without tables

void setProbeDepth(int depth);  // UCI SyzygyProbeDepth: nodes are looked up only from this depth on
int leastProbeDepth();
void set50MoveRule(bool enabled);  // UCI Syzygy50MoveRule: a win that the rule would end counts as a draw

// Is a table loaded that can hold this position? Castling rights are in none.
bool covers(const BitBoard& board);

// The value of a node: a win or loss (TABLEBASE_WIN_SCORE less ply) or a draw. Empty if the probe fails.
std::optional<int> probeWDL(const BitBoard& board, int ply);

// The root moves that keep the best result, and what they lead to: 1 a win, 0 a draw, -1 a loss. If a win is
// safe from the 50-move rule, these are all the moves that keep it safe, not only the fastest.
struct RootResult {
    std::vector<Move> moves;
    int outcome;
};
std::optional<RootResult> probeRoot(const BitBoard& board);
}  // namespace Tablebase

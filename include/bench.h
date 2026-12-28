#pragma once
// The bench: a search of fixed positions that measures the speed and identifies the behaviour of the engine.
#include <string>
#include <vector>

// The bench positions; also the sample NNUE uses to order its feature-transformer neurons.
extern const std::vector<std::string> BENCH_FENS;

// Searches every bench position to the given depth, each from a cleared state, and prints
// "Bench: <nodes> nodes <nps> nps". A change that leaves the number of nodes unchanged does not alter how the
// engine plays.
void runBench(int depth);

constexpr int BENCH_DEFAULT_DEPTH = 13;

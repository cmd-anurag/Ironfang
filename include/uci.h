#pragma once
// The UCI protocol (src/uci.cpp), over which a chess interface controls the engine.
#include <string>

// Reads commands from the standard input until `quit` or the end of the input.
void uciLoop();

// For hosts that deliver the commands one by one, as the browser's worker does: uciInit once, then uciCommand
// for every line. It returns false on `quit`. In single-threaded builds `go` returns after the search, having
// printed `bestmove`.
void uciInit();
bool uciCommand(const std::string& line);

#pragma once
// Time management: how long a move may take, and whether another iteration is worth starting.
#include <cstdint>

// The clock of the side to move, times in ms.
struct ClockState {
    int remaining = 0;  // may be below 0 if the time is up
    int increment = 0;
    int movesToGo = 0;  // moves until the clock is refilled ("40 moves in 15 minutes"); 0: never
    int gamePly = 0;    // half-moves played in the game
};

class TimeManager {
public:
    TimeManager() = default;  // no limit
    static TimeManager forClock(const ClockState& clock);
    // UCI movetime. The interface's limit covers the whole move, so the move overhead comes out of it.
    static TimeManager forMoveTime(int ms);

    // UCI "Move Overhead": the time in ms that a move loses outside the search, for stopping the threads and
    // for the way to the interface and back. Without an increment at least NoIncOverhead is reserved.
    static void setMoveOverhead(int ms);

    // ms; -1: no limit. Nothing goes on beyond the maximum.
    int getOptimumTime() const { return optimumTime_; }
    int getMaximumTime() const { return maximumTime_; }
    // The limits come from a clock, so a move may also take less.
    bool isClockGame() const { return isClockGame_; }

    // Whether to stop instead of starting iteration depth + 1. bestMoveNodeFraction: the share of the last
    // iteration's nodes that went into the best move. isUnstable: the best move or the score has just
    // changed. fallingEval: more than 1 if the score dropped.
    bool shouldStopBeforeNextIteration(int depth, int64_t elapsedMs, double bestMoveNodeFraction,
                                       bool isUnstable, double fallingEval) const;

private:
    int optimumTime_ = -1;
    int maximumTime_ = -1;
    bool isClockGame_ = false;
};

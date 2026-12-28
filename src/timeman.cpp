#include "timeman.h"
#include <algorithm>

namespace {
// Horizon: the clock and the increments still to come are planned over HorizonStart - HorizonSlope x move
// number moves, at least HorizonMin (HorizonMinNoInc without increment, where the clock alone pays for the
// rest of the game). Each of those moves also pays the move overhead. If the clock is refilled earlier, the
// horizon ends there.
constexpr double HorizonStart = 40.0;
constexpr double HorizonSlope = 0.53;
constexpr double HorizonMin = 10.0;
constexpr double HorizonMinNoInc = 40.0;
// Middlegame weight: a move's share rises from 1x to MidWeight x the even share over moves
// MidUpStart..MidUpEnd, stays there until MidDownStart and is back to 1x at MidDownEnd.
constexpr double MidWeight = 1.35;
constexpr int MidUpStart = 11;
constexpr int MidUpEnd = 13;
constexpr int MidDownStart = 34;
constexpr int MidDownEnd = 40;
// The optimum is at most OptClockShare of the clock. This also sets the reserve that the late game keeps
// when the increment pays for most moves. The maximum is at most MaxOptMul x the optimum, and at most
// MaxClockShare of the clock plus the increment.
constexpr double OptClockShare = 0.165;
constexpr double MaxOptMul = 2.2;
constexpr double MaxClockShare = 0.15;
constexpr int NoIncOverhead = 25;  // least move overhead without increment, ms

int moveOverheadMs = 10;

// 0 outside the middlegame, 1 inside it, linear in between.
double middlegameRamp(int moveNumber) {
    if (moveNumber <= MidUpStart || moveNumber >= MidDownEnd) return 0.0;
    if (moveNumber < MidUpEnd) return double(moveNumber - MidUpStart) / (MidUpEnd - MidUpStart);
    if (moveNumber <= MidDownStart) return 1.0;
    return double(MidDownEnd - moveNumber) / (MidDownEnd - MidDownStart);
}
}  // namespace

void TimeManager::setMoveOverhead(int ms) {
    moveOverheadMs = std::clamp(ms, 0, 5000);
}

TimeManager TimeManager::forMoveTime(int ms) {
    TimeManager manager;
    manager.optimumTime_ = manager.maximumTime_ = std::max(1, ms - moveOverheadMs);
    return manager;
}

TimeManager TimeManager::forClock(const ClockState& clock) {
    const int remaining = std::max(1, clock.remaining);
    const int increment = std::max(0, clock.increment);
    const int overhead = increment > 0 ? moveOverheadMs : std::max(moveOverheadMs, NoIncOverhead);

    const int moveNumber = std::max(0, clock.gamePly) / 2 + 1;
    double horizon =
        std::max(increment > 0 ? HorizonMin : HorizonMinNoInc, HorizonStart - HorizonSlope * moveNumber);
    if (clock.movesToGo > 0) horizon = std::min(horizon, double(clock.movesToGo));
    const double pool = std::max(1.0, remaining + increment * (horizon - 1) - overhead * (horizon + 1));
    const double weight = 1.0 + (MidWeight - 1.0) * middlegameRamp(moveNumber);

    const double optimum = std::min(pool / horizon * weight, OptClockShare * remaining);
    const double maximum = std::min(optimum * MaxOptMul, MaxClockShare * remaining + increment);
    TimeManager manager;
    manager.isClockGame_ = true;
    manager.maximumTime_ = std::max(1, static_cast<int>(std::min(maximum, double(remaining - overhead))));
    manager.optimumTime_ = std::max(1, std::min(static_cast<int>(optimum), manager.maximumTime_));
    return manager;
}

bool TimeManager::shouldStopBeforeNextIteration(int depth, int64_t elapsedMs, double bestMoveNodeFraction,
                                                bool isUnstable, double fallingEval) const {
    if (!isClockGame_) return false;

    // A best move that has kept most of the nodes saves time, an unstable one doubles it, and a falling
    // score extends it.
    double scale = 1.0;
    if (depth >= 6 && bestMoveNodeFraction >= 0.70) scale = std::max(0.55, 1.45 - bestMoveNodeFraction);
    if (isUnstable) scale *= 2.0;
    if (fallingEval > 1.0) scale *= std::min(1.5, fallingEval);
    const int totalTime = std::min(maximumTime_, static_cast<int>(optimumTime_ * scale));
    if (elapsedMs >= totalTime) return true;

    // From depth 5 on, stop also when a large part of the time is gone, because an iteration that starts late
    // rarely finishes: earlier for a clear best move, later while the move is unstable or the score falls.
    double largePart = 0.75;
    if (bestMoveNodeFraction >= 0.75)
        largePart = 0.60;
    else if (isUnstable || fallingEval > 1.1)
        largePart = 0.90;
    return depth >= 5 && elapsedMs >= totalTime * largePart;
}

// The UCI_ShowWDL model: win = sigmoid((score - a) / b), loss = sigmoid((-score - a) / b), draw =
// the rest, with a (the score of a 50% win) and b (its spread) smooth curves in the material: a
// middlegame value, a linear drift and an endgame rise. Measured in docs/findings.md, "What a score means".
#include "wdl.h"

#include "bits.h"
#include "search.h"

#include <algorithm>
#include <cmath>

namespace Wdl {

int material(const BitBoard& b) {
    return popcount(b.pieces(PT_PAWN)) + 3 * popcount(b.pieces(PT_KNIGHT) | b.pieces(PT_BISHOP)) +
           5 * popcount(b.pieces(PT_ROOK)) + 9 * popcount(b.pieces(PT_QUEEN));
}

PerMille fromScore(int score, int material) {
    if (isDecisiveOrTablebaseScore(score)) return score > 0 ? PerMille{1000, 0, 0} : PerMille{0, 0, 1000};

    // the fit's data covers material 6-78; outside it, hold the edge values
    const double m = std::clamp(material, 6, 78);
    const double a = 250.0 + 2.0 * (58.0 - m) + 2900.0 * std::exp(-m / 7.6);
    const double b = 104.0 - 0.75 * (58.0 - m) + 650.0 * std::exp(-m / 10.0);
    auto perMille = [&](double x) {
        return static_cast<int>(std::lround(1000.0 / (1.0 + std::exp((a - x) / b))));
    };
    const int win = perMille(score);
    const int loss = perMille(-score);
    return PerMille{win, 1000 - win - loss, loss};
}

}  // namespace Wdl

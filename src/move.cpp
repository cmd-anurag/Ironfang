#include "move.h"
#include "bitboard.h"
#include "types.h"
#include <string>

std::string moveToUCI(Move move) {
    if (move == NO_MOVE) return "0000";
    std::string text;
    for (const int square : {moveFrom(move), moveTo(move)}) {
        text += static_cast<char>('a' + square % 8);
        text += static_cast<char>('8' - square / 8);
    }
    if (isPromotion(move)) text += "  nbrq"[promotionType(move)];
    return text;
}

Move moveFromUCI(const std::string& text, const BitBoard& board) {
    Move moves[MAX_MOVES];
    const int count = generateLegalMoves(board, moves);
    for (int i = 0; i < count; ++i) {
        const std::string legal = moveToUCI(moves[i]);
        if (text == legal || (isQueenPromotion(moves[i]) && text + 'q' == legal)) return moves[i];
    }
    return NO_MOVE;
}

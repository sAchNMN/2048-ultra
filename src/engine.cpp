#include "engine.h"

#include <algorithm>
#include <cassert>
#include <sstream>

namespace game2048 {
namespace {

uint32_t slideLine(uint32_t line, bool towardHigh, uint64_t* gained) {
    int in[4];
    for (int i = 0; i < 4; ++i) {
        in[i] = static_cast<int>((line >> (i * 5)) & 31u);
    }
    if (towardHigh) {
        std::reverse(in, in + 4);
    }

    // Compact the non-empty tiles first, then merge neighbours in the
    // compacted sequence (zeros between equal tiles do not block a merge).
    int compact[4] = {0, 0, 0, 0};
    int compactCount = 0;
    for (int i = 0; i < 4; ++i) {
        if (in[i] != 0) {
            compact[compactCount++] = in[i];
        }
    }

    int out[4] = {0, 0, 0, 0};
    int count = 0;
    uint64_t score = 0;
    for (int i = 0; i < compactCount; ++i) {
        if (i + 1 < compactCount && compact[i] == compact[i + 1]) {
            // Exponent 31 is the representable ceiling (a 2^31 tile).
            // Two of those are beyond any reachable game state; clamping
            // keeps the board well-formed even for synthetic inputs.
            const int merged = std::min(compact[i] + 1, kMaxExponent);
            out[count++] = merged;
            if (merged > compact[i]) {
                score += (1ULL << merged);
            }
            ++i;
        } else {
            out[count++] = compact[i];
        }
    }
    if (towardHigh) {
        std::reverse(out, out + 4);
    }
    if (gained) {
        *gained = score;
    }
    return static_cast<uint32_t>(out[0])
         | (static_cast<uint32_t>(out[1]) << 5)
         | (static_cast<uint32_t>(out[2]) << 10)
         | (static_cast<uint32_t>(out[3]) << 15);
}

Board setColumn(Board board, int column, uint32_t line) {
    for (int row = 0; row < 4; ++row) {
        board = withExponentAt(board, row * 4 + column,
                               static_cast<int>((line >> (row * 5)) & 31u));
    }
    return board;
}

}  // namespace

const LineTables& LineTables::get() {
    static const LineTables tables;
    return tables;
}

LineTables::LineTables() {
    for (uint32_t line = 0; line <= kRowMask; ++line) {
        left[line] = slideLine(line, false, nullptr);
        right[line] = slideLine(line, true, nullptr);
    }
}

uint64_t lineGain(uint32_t line) {
    uint64_t gain = 0;
    slideLine(line, false, &gain);
    return gain;
}

MoveResult applyMove(Board board, Direction direction) {
    const LineTables& tables = LineTables::get();
    Board result = 0;
    uint64_t totalGain = 0;

    if (direction == kLeft || direction == kRight) {
        for (int row = 0; row < 4; ++row) {
            const uint32_t line = rowOf(board, row);
            const uint32_t moved = direction == kLeft ? tables.left[line]
                                                       : tables.right[line];
            totalGain += lineGain(line);
            result |= static_cast<Board>(moved) << (row * kRowBits);
        }
    } else {
        for (int column = 0; column < 4; ++column) {
            const uint32_t line = columnOf(board, column);
            const uint32_t moved = direction == kUp ? tables.left[line]
                                                     : tables.right[line];
            totalGain += lineGain(line);
            result = setColumn(result, column, moved);
        }
    }

    return {result, totalGain, result != board};
}

Board applyMoveNoGain(Board board, Direction direction) {
    const LineTables& tables = LineTables::get();
    Board result = 0;
    if (direction == kLeft || direction == kRight) {
        for (int row = 0; row < 4; ++row) {
            const uint32_t line = rowOf(board, row);
            const uint32_t moved = direction == kLeft ? tables.left[line]
                                                       : tables.right[line];
            result |= static_cast<Board>(moved) << (row * kRowBits);
        }
    } else {
        for (int column = 0; column < 4; ++column) {
            const uint32_t line = columnOf(board, column);
            const uint32_t moved = direction == kUp ? tables.left[line]
                                                     : tables.right[line];
            // Four 5-bit rows go into bits 0, 20, 40 and 60 of the column.
            result |= static_cast<Board>(moved & 31u) << (column * 5)
                    | static_cast<Board>((moved >> 5) & 31u) << (20 + column * 5)
                    | static_cast<Board>((moved >> 10) & 31u) << (40 + column * 5)
                    | static_cast<Board>((moved >> 15) & 31u) << (60 + column * 5);
        }
    }
    return result;
}

int emptyCount(Board board) {
    int count = 0;
    for (int i = 0; i < kCells; ++i) {
        count += exponentAt(board, i) == 0;
    }
    return count;
}

int maxExponent(Board board) {
    int result = 0;
    for (int i = 0; i < kCells; ++i) {
        const int exponent = exponentAt(board, i);
        if (exponent > result) {
            result = exponent;
        }
    }
    return result;
}

bool hasMoves(Board board) {
    if (board == 0) {
        return false;  // an empty board has no tile that could slide
    }
    for (int index = 0; index < kCells; ++index) {
        const int value = exponentAt(board, index);
        if (value == 0) {
            return true;
        }
        const int column = index & 3;
        const int row = index >> 2;
        if (column + 1 < 4 && value == exponentAt(board, index + 1)) {
            return true;
        }
        if (row + 1 < 4 && value == exponentAt(board, index + 4)) {
            return true;
        }
    }
    return false;
}

Board spawnRandomTile(Board board, Rng& rng, int* outIndex) {
    int empty[kCells];
    int count = 0;
    for (int i = 0; i < kCells; ++i) {
        if (exponentAt(board, i) == 0) {
            empty[count++] = i;
        }
    }
    if (count == 0) {
        if (outIndex) *outIndex = -1;
        return board;
    }
    const uint64_t randomCell = rng.next();
    const uint64_t randomValue = rng.next();
    const int index = empty[static_cast<int>(randomCell % static_cast<uint64_t>(count))];
    const int exponent = (randomValue % 10 == 0) ? 2 : 1;
    if (outIndex) *outIndex = index;
    return withExponentAt(board, index, exponent);
}

bool placeTile(Board& board, int index, int exponent) {
    if (index < 0 || index >= kCells || exponent <= 0 || exponent > kMaxExponent ||
        exponentAt(board, index) != 0) {
        return false;
    }
    board = withExponentAt(board, index, exponent);
    return true;
}

std::string boardToString(Board board) {
    std::ostringstream out;
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) {
            out << exponentAt(board, row * 4 + column) << ' ';
        }
        if (row != 3) {
            out << '\n';
        }
    }
    return out.str();
}

}  // namespace game2048

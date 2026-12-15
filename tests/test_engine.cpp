// Unit tests for the 2048 engine. No test framework is required.
// Build: g++ -O2 -std=c++20 -I src tests/test_engine.cpp src/engine.cpp src/ai.cpp -o build/test_engine.exe
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "ai.h"
#include "engine.h"

using namespace game2048;

namespace {

Board boardFromValues(const std::vector<int>& exponents) {
    assert(exponents.size() == 16);
    Board board = 0;
    for (int i = 0; i < 16; ++i) {
        board = withExponentAt(board, i, exponents[static_cast<size_t>(i)]);
    }
    return board;
}

std::vector<int> valuesOf(Board board) {
    std::vector<int> result(16);
    for (int i = 0; i < 16; ++i) result[static_cast<size_t>(i)] = exponentAt(board, i);
    return result;
}

// A deliberately independent, array-based reference implementation.
struct RefResult {
    std::vector<int> cells;
    unsigned long long gain;
    bool moved;
};

RefResult referenceMove(const std::vector<int>& cells, Direction direction) {
    std::vector<int> out(16, 0);
    unsigned long long gain = 0;
    bool moved = false;
    for (int line = 0; line < 4; ++line) {
        int input[4] = {0, 0, 0, 0};
        for (int k = 0; k < 4; ++k) {
            int row = 0, column = 0;
            if (direction == kLeft || direction == kRight) {
                row = line;
                column = (direction == kLeft) ? k : 3 - k;
            } else {
                column = line;
                row = (direction == kUp) ? k : 3 - k;
            }
            input[k] = cells[static_cast<size_t>(row * 4 + column)];
        }
        int compact[4] = {0, 0, 0, 0};
        int count = 0;
        for (int k = 0; k < 4; ++k) {
            if (input[k] != 0) compact[count++] = input[k];
        }
        int merged[4] = {0, 0, 0, 0};
        int outCount = 0;
        for (int k = 0; k < count; ++k) {
            if (k + 1 < count && compact[k] == compact[k + 1]) {
                const int exponent = compact[k] + 1;
                merged[outCount++] = exponent;
                gain += (1ULL << exponent);
                ++k;
            } else {
                merged[outCount++] = compact[k];
            }
        }
        // Pad the line toward the direction of travel and scatter it back.
        int padded[4] = {0, 0, 0, 0};
        if (direction == kLeft || direction == kUp) {
            for (int k = 0; k < 4; ++k) padded[k] = merged[k];
        } else {
            for (int k = 0; k < 4; ++k) padded[3 - k] = merged[k];
        }
        for (int k = 0; k < 4; ++k) {
            int row = 0, column = 0;
            if (direction == kLeft || direction == kRight) {
                row = line;
                column = k;
            } else {
                column = line;
                row = k;
            }
            out[static_cast<size_t>(row * 4 + column)] = padded[k];
        }
    }
    for (int i = 0; i < 16; ++i) {
        if (out[static_cast<size_t>(i)] != cells[static_cast<size_t>(i)]) moved = true;
    }
    return {out, gain, moved};
}

void testLineMoves() {
    Rng rng(1234567);
    for (int iteration = 0; iteration < 250000; ++iteration) {
        std::vector<int> cells(16);
        const uint64_t r = rng.next();
        const int fill = static_cast<int>(r % 9);
        for (int i = 0; i < 16; ++i) {
            const int roll = static_cast<int>(rng.next() % 10);
            cells[static_cast<size_t>(i)] = roll < fill ? 0 : std::min(15, 1 + roll / 3);
        }
        const Board board = boardFromValues(cells);
        for (int d = 0; d < 4; ++d) {
            const Direction direction = static_cast<Direction>(d);
            const MoveResult actual = applyMove(board, direction);
            const RefResult expected = referenceMove(cells, direction);
            if (valuesOf(actual.board) != expected.cells) {
                std::printf("MISMATCH iteration=%d direction=%d\ninput:", iteration, d);
                for (int value : cells) std::printf(" %d", value);
                std::printf("\nexpected:");
                for (int value : expected.cells) std::printf(" %d", value);
                std::printf("\nactual:  ");
                for (int value : valuesOf(actual.board)) std::printf(" %d", value);
                std::printf("\n");
                std::fflush(stdout);
                assert(false);
            }
            assert(actual.gained == expected.gain);
            assert(actual.moved == expected.moved);
        }
        // A board is playable exactly when at least one direction changes it.
        bool referenceHasMoves = false;
        for (int d = 0; d < 4; ++d) {
            if (referenceMove(cells, static_cast<Direction>(d)).moved) referenceHasMoves = true;
        }
        if (hasMoves(board) != referenceHasMoves) {
            std::printf("HASMOVES MISMATCH iteration=%d engine=%d reference=%d\ninput:",
                        iteration, static_cast<int>(hasMoves(board)), static_cast<int>(referenceHasMoves));
            for (int value : cells) std::printf(" %d", value);
            std::printf("\n");
            for (int d = 0; d < 4; ++d) {
                const RefResult r = referenceMove(cells, static_cast<Direction>(d));
                std::printf("direction %d moved=%d output:", d, static_cast<int>(r.moved));
                for (int value : r.cells) std::printf(" %d", value);
                std::printf("\n");
            }
            std::fflush(stdout);
            assert(false);
        }
        int referenceEmpty = 0;
        int referenceMax = 0;
        for (int value : cells) {
            if (value == 0) ++referenceEmpty;
            referenceMax = std::max(referenceMax, value);
        }
        assert(emptyCount(board) == referenceEmpty);
        assert(maxExponent(board) == referenceMax);
    }
}

void testKnownCases() {
    // [2, 2, 4, 0] moving left -> [4, 4, 0, 0], scoring 4. The freshly made
    // 4 must not merge again with the original 4 in the same move.
    {
        const Board before = boardFromValues({1, 1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
        const MoveResult left = applyMove(before, kLeft);
        assert(left.moved);
        assert(left.gained == 4);
        assert(exponentAt(left.board, 0) == 2 && exponentAt(left.board, 1) == 2);
        const MoveResult right = applyMove(before, kRight);
        assert(right.gained == 4);
        assert(exponentAt(right.board, 2) == 2 && exponentAt(right.board, 3) == 2);
    }
    // Four equal tiles merge into two tiles and score twice.
    {
        Board before = 0;
        for (int i = 0; i < 4; ++i) before = withExponentAt(before, i, 1);
        const MoveResult result = applyMove(before, kLeft);
        assert(result.gained == 8);
        assert(exponentAt(result.board, 0) == 2 && exponentAt(result.board, 1) == 2);
        assert(emptyCount(result.board) == 14);
    }
    // Vertical movement.
    {
        Board before = 0;
        before = withExponentAt(before, 0, 1);
        before = withExponentAt(before, 4, 1);
        before = withExponentAt(before, 8, 2);
        before = withExponentAt(before, 12, 0);
        const MoveResult up = applyMove(before, kUp);
        assert(up.moved && up.gained == 4);
        assert(exponentAt(up.board, 0) == 2 && exponentAt(up.board, 4) == 2);
        const MoveResult down = applyMove(before, kDown);
        assert(down.moved && down.gained == 4);
        assert(exponentAt(down.board, 8) == 2 && exponentAt(down.board, 12) == 2);
    }
    // An unmoving move keeps the board intact and earns nothing.
    {
        const Board full = boardFromValues({1, 2, 1, 2, 2, 1, 2, 1, 1, 2, 1, 2, 2, 1, 2, 1});
        for (int d = 0; d < 4; ++d) {
            const MoveResult result = applyMove(full, static_cast<Direction>(d));
            assert(!result.moved && result.gained == 0 && result.board == full);
        }
        assert(!hasMoves(full));
    }
    // Empty cells are detected, and an occupied cell refuses a new tile.
    {
        Board board = 0;
        assert(emptyCount(board) == 16);
        assert(placeTile(board, 5, 3));
        assert(!placeTile(board, 5, 1));
        assert(exponentAt(board, 5) == 3);
        assert(emptyCount(board) == 15);
    }
}

void testRandomPlayAndSpawn() {
    Rng rng(0xC0FFEE);
    Board board = 0;
    board = spawnRandomTile(board, rng);
    board = spawnRandomTile(board, rng);
    assert(emptyCount(board) == 14);
    uint64_t score = 0;
    while (hasMoves(board)) {
        int chosen = -1;
        for (int attempt = 0; attempt < 20 && chosen < 0; ++attempt) {
            const int direction = static_cast<int>(rng.next() % 4);
            if (applyMove(board, static_cast<Direction>(direction)).moved) chosen = direction;
        }
        if (chosen < 0) {
            for (int d = 0; d < 4; ++d) {
                if (applyMove(board, static_cast<Direction>(d)).moved) {
                    chosen = d;
                    break;
                }
            }
        }
        const MoveResult moved = applyMove(board, static_cast<Direction>(chosen));
        assert(moved.moved);
        score += moved.gained;
        board = spawnRandomTile(moved.board, rng);
        assert(emptyCount(moved.board) >= 1);
    }
    assert(!hasMoves(board));
    (void)score;

    int twos = 0;
    int fours = 0;
    for (int i = 0; i < 20000; ++i) {
        const Board single = spawnRandomTile(0, rng);
        int nonEmpty = 0;
        int exponent = 0;
        for (int c = 0; c < 16; ++c) {
            if (exponentAt(single, c) != 0) {
                ++nonEmpty;
                exponent = exponentAt(single, c);
            }
        }
        assert(nonEmpty == 1);
        if (exponent == 1) ++twos;
        else if (exponent == 2) ++fours;
        else assert(false);
    }
    // The 90/10 split should be comfortably within these wide bounds.
    assert(twos > 17400 && twos < 18600);
    assert(fours > 1400 && fours < 2600);
}

void testSolver() {
    Solver solver(16);
    solver.weights.empty = 2.7f;
    Board board = boardFromValues({1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
    const SearchResult result = solver.think(board, 50000);
    assert(result.move >= 0 && result.move < 4);
    const MoveResult moved = applyMove(board, static_cast<Direction>(result.move));
    assert(moved.moved);
    assert(result.depth >= 1);

    // No legal moves -> no move.
    const Board full = boardFromValues({1, 2, 1, 2, 2, 1, 2, 1, 1, 2, 1, 2, 2, 1, 2, 1});
    const SearchResult lost = solver.think(full, 20000);
    assert(lost.move == -1);

    // A cancelled search must return promptly (the caller discards its move).
    std::atomic<uint64_t> token{7};
    const auto started = std::chrono::steady_clock::now();
    const SearchResult cancelled = solver.think(board, 5000000, &token, 6);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - started)
                             .count();
    assert(cancelled.move >= 0);
    assert(elapsed < 300);
}

}  // namespace

int main() {
    std::printf("testLineMoves...\n");
    testLineMoves();
    std::printf("testKnownCases...\n");
    testKnownCases();
    std::printf("testRandomPlayAndSpawn...\n");
    testRandomPlayAndSpawn();
    std::printf("testSolver...\n");
    testSolver();
    std::printf("All engine tests passed.\n");
    return 0;
}

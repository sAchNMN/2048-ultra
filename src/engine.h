// Fast 2048 rules engine.
//
// A board is a 128-bit value. Every cell occupies 5 bits and stores the
// exponent of its tile (0 = empty, 1 = 2, 2 = 4, ... 11 = 2048). 5 bits per
// cell support exponents through 31, so the engine does not run into the
// 32768-tile ceiling of the more common 4-bits-per-cell implementations.
#pragma once

#include <cstdint>
#include <string>

namespace game2048 {

using Board = unsigned __int128;

enum Direction : int {
    kLeft = 0,
    kRight = 1,
    kUp = 2,
    kDown = 3,
};

constexpr int kSize = 4;
constexpr int kCells = 16;
constexpr int kBitsPerTile = 5;
constexpr int kMaxExponent = 31;
constexpr int kRowBits = kSize * kBitsPerTile;  // 20 bits per row
constexpr uint32_t kRowMask = (1u << kRowBits) - 1u;

// Small, fast, well-distributed PRNG (splitmix64).
class Rng {
public:
    explicit Rng(uint64_t seed = 0) : state_(seed) {}

    uint64_t next() {
        state_ += 0x9E3779B97F4A7C15ULL;
        uint64_t z = state_;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
    }

private:
    uint64_t state_;
};

// Precomputed line moves for every possible row (1,048,576 entries).
struct LineTables {
    uint32_t left[1u << kRowBits];
    uint32_t right[1u << kRowBits];

    static const LineTables& get();

private:
    LineTables();
};

inline int exponentAt(Board board, int index) {
    return static_cast<int>((board >> (index * kBitsPerTile)) & 31u);
}

inline Board withExponentAt(Board board, int index, int exponent) {
    const Board mask = static_cast<Board>(31u) << (index * kBitsPerTile);
    return (board & ~mask) | (static_cast<Board>(exponent) << (index * kBitsPerTile));
}

inline uint64_t tileValue(int exponent) {
    return exponent > 0 ? (1ULL << exponent) : 0ULL;
}

inline uint32_t rowOf(Board board, int row) {
    return static_cast<uint32_t>((board >> (row * kRowBits)) & kRowMask);
}

inline uint32_t columnOf(Board board, int column) {
    return static_cast<uint32_t>(exponentAt(board, column))
         | (static_cast<uint32_t>(exponentAt(board, 4 + column)) << 5)
         | (static_cast<uint32_t>(exponentAt(board, 8 + column)) << 10)
         | (static_cast<uint32_t>(exponentAt(board, 12 + column)) << 15);
}

struct MoveResult {
    Board board;
    uint64_t gained;
    bool moved;
};

// Applies a move. If the move changes nothing, `moved` is false and `board`
// equals the input board.
MoveResult applyMove(Board board, Direction direction);

// Same transition without accumulating score. Used in the search hot path,
// where the game score is irrelevant.
Board applyMoveNoGain(Board board, Direction direction);

// Score that a line contributes when slid in either direction (the merged
// values are identical no matter which end the line is compacted toward).
uint64_t lineGain(uint32_t line);

bool hasMoves(Board board);
int emptyCount(Board board);
int maxExponent(Board board);

// Adds a random tile: 90% a 2, 10% a 4, in a uniformly chosen empty cell.
// When outIndex is non-null it receives the chosen cell index.
Board spawnRandomTile(Board board, Rng& rng, int* outIndex = nullptr);

// Adds an explicit tile to an empty cell (returns false when occupied).
bool placeTile(Board& board, int index, int exponent);

std::string boardToString(Board board);

}  // namespace game2048

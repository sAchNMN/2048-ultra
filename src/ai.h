// Expectimax player for 2048.
//
// The search alternates between our turns (max over the four moves) and the
// random tile (expectation over every empty cell and both possible values).
// It uses iterative deepening, a transposition table and a hard time budget,
// and can be cancelled from another thread.
#pragma once

#include <atomic>
#include <cstdint>
#include <vector>

#include "engine.h"

namespace game2048 {

struct EvalWeights {
    float empty = 2.7f;         // per empty cell
    float smooth = 0.1f;        // per unit of adjacent exponent difference
    float mono = 1.0f;          // per unit of line monotonicity violation
    float logSum = 1.0f;        // * log2(sum of tile values)
    float maxExp = 0.0f;        // * highest exponent
    float merges = 0.0f;        // * number of adjacent equal pairs
    float corner = 0.0f;        // bonus when the largest tile is in a corner
    float snake = 0.0f;         // weight of the best snake-chain gradient
    float snakeDecay = 0.86f;   // positional decay of the snake weights
    float gain = 0.0f;          // * points scored by a merge during search
    float gameOver = -1000000.0f;
};

struct SearchResult {
    int move = -1;
    float value = 0.0f;
    int depth = 0;
    uint64_t nodes = 0;
};

class Solver {
public:
    explicit Solver(int tableBits = 19);

    EvalWeights weights;

    // Returns the best move, or move == -1 when the position is lost.
    // The budget is in microseconds; depth 1 is always completed.
    SearchResult think(Board board, int64_t budgetUs,
                       const std::atomic<uint64_t>* cancelFlag = nullptr,
                       uint64_t cancelToken = 0);

    float evaluate(Board board) const;

private:
    struct alignas(16) TTEntry {
        uint64_t low = 0;
        uint64_t high = 0;
        float value = 0.0f;
        uint8_t depth = 0;
        uint8_t type = 0;
        uint8_t generation = 0;
        uint8_t padding = 0;
        uint32_t padding2 = 0;
    };

    struct AbortSearch {};

    std::vector<TTEntry> table_;
    size_t tableMask_ = 0;
    uint8_t generation_ = 0;
    std::atomic<uint64_t>* cancelFlag_ = nullptr;
    uint64_t cancelToken_ = 0;
    uint64_t nodes_ = 0;
    uint64_t startNs_ = 0;
    uint64_t deadlineNs_ = 0;
    bool canAbort_ = false;

    size_t tableIndex(Board board) const;
    bool ttGet(Board board, int depth, int type, float& value) const;
    void ttPut(Board board, int depth, int type, float value);

    void checkAbort();
    uint64_t nowNs() const;

    float maxValue(Board board, int depth);
    float chanceValue(Board board, int depth);

    float snakeFeature(const int* exponents) const;
};

}  // namespace game2048

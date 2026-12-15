#include "ai.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>

namespace game2048 {
namespace {

inline uint64_t mix64(uint64_t x) {
    x ^= x >> 30;
    x *= 0xBF58476D1CE4E5B9ULL;
    x ^= x >> 27;
    x *= 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
}

constexpr int kSnakePaths[8][16] = {
    {0, 1, 2, 3, 7, 6, 5, 4, 8, 9, 10, 11, 15, 14, 13, 12},
    {3, 2, 1, 0, 4, 5, 6, 7, 11, 10, 9, 8, 12, 13, 14, 15},
    {12, 13, 14, 15, 11, 10, 9, 8, 4, 5, 6, 7, 3, 2, 1, 0},
    {15, 14, 13, 12, 8, 9, 10, 11, 7, 6, 5, 4, 0, 1, 2, 3},
    {0, 4, 8, 12, 13, 9, 5, 1, 2, 6, 10, 14, 15, 11, 7, 3},
    {12, 8, 4, 0, 1, 5, 9, 13, 14, 10, 6, 2, 3, 7, 11, 15},
    {3, 7, 11, 15, 14, 10, 6, 2, 1, 5, 9, 13, 12, 8, 4, 0},
    {15, 11, 7, 3, 2, 6, 10, 14, 13, 9, 5, 1, 0, 4, 8, 12},
};

inline float fastLog2(uint64_t value) {
    if (value == 0) {
        return 0.0f;
    }
    const int top = 63 - __builtin_clzll(value);
    if (top >= 24) {
        // The integer part is all that matters for large sums.
        const float mantissa = static_cast<float>(value >> (top - 23)) * (1.0f / 8388608.0f);
        return static_cast<float>(top) + (mantissa - 1.0f);
    }
    const float denominator = static_cast<float>(1ULL << top);
    return static_cast<float>(top) + static_cast<float>(value) / denominator - 1.0f;
}

}  // namespace

Solver::Solver(int tableBits) {
    if (tableBits < 10) tableBits = 10;
    if (tableBits > 22) tableBits = 22;
    table_.resize(static_cast<size_t>(1) << tableBits);
    tableMask_ = table_.size() - 1;
}

size_t Solver::tableIndex(Board board) const {
    const uint64_t low = static_cast<uint64_t>(board);
    const uint64_t high = static_cast<uint64_t>(board >> 64);
    return static_cast<size_t>(mix64(low ^ mix64(high + 0x9E3779B97F4A7C15ULL))) & tableMask_;
}

bool Solver::ttGet(Board board, int depth, int type, float& value) const {
    const TTEntry& entry = table_[tableIndex(board)];
    if (entry.generation == generation_ && entry.depth == depth && entry.type == type &&
        entry.low == static_cast<uint64_t>(board) &&
        entry.high == static_cast<uint64_t>(board >> 64)) {
        value = entry.value;
        return true;
    }
    return false;
}

void Solver::ttPut(Board board, int depth, int type, float value) {
    TTEntry& entry = table_[tableIndex(board)];
    // Always prefer the current search and deeper (more valuable) entries.
    if (entry.generation != generation_ || depth >= static_cast<int>(entry.depth)) {
        entry.low = static_cast<uint64_t>(board);
        entry.high = static_cast<uint64_t>(board >> 64);
        entry.value = value;
        entry.depth = static_cast<uint8_t>(depth);
        entry.type = static_cast<uint8_t>(type);
        entry.generation = generation_;
    }
}

uint64_t Solver::nowNs() const {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

void Solver::checkAbort() {
    if ((nodes_ & 127ULL) != 0) {
        return;
    }
    if (cancelFlag_ && cancelFlag_->load(std::memory_order_relaxed) != cancelToken_) {
        throw AbortSearch{};
    }
    if (canAbort_ && nowNs() >= deadlineNs_) {
        throw AbortSearch{};
    }
}

float Solver::snakeFeature(const int* e) const {
    float best = -std::numeric_limits<float>::infinity();
    // Weights are shared by all paths; only the first few positions matter
    // strongly because the sequence decays geometrically.
    for (const auto& path : kSnakePaths) {
        float weight = 1.0f;
        float score = 0.0f;
        for (int i = 0; i < 16; ++i) {
            score += weight * static_cast<float>(e[path[i]]);
            weight *= weights.snakeDecay;
        }
        if (score > best) best = score;
    }
    return best;
}

float Solver::evaluate(Board board) const {
    int e[16];
    int empties = 0;
    int maxE = 0;
    int merges = 0;
    uint64_t sum = 0;

    for (int i = 0; i < 16; ++i) {
        const int value = exponentAt(board, i);
        e[i] = value;
        if (value == 0) {
            ++empties;
        } else {
            if (value > maxE) maxE = value;
            sum += (1ULL << value);
        }
    }

    float smooth = 0.0f;
    float mono = 0.0f;

    // One fused pass per row/column computes smoothness, monotonicity
    // violation and the number of mergeable neighbours together.
    for (int row = 0; row < 4; ++row) {
        int previous = 0;
        float increase = 0.0f;
        float decrease = 0.0f;
        for (int column = 0; column < 4; ++column) {
            const int value = e[row * 4 + column];
            if (value == 0) continue;
            if (previous != 0) {
                const int difference = value - previous;
                smooth += static_cast<float>(std::abs(difference));
                if (difference > 0) {
                    increase += static_cast<float>(difference);
                } else if (difference < 0) {
                    decrease -= static_cast<float>(difference);
                } else {
                    ++merges;
                }
            }
            previous = value;
        }
        mono += std::min(increase, decrease);
    }
    for (int column = 0; column < 4; ++column) {
        int previous = 0;
        float increase = 0.0f;
        float decrease = 0.0f;
        for (int row = 0; row < 4; ++row) {
            const int value = e[row * 4 + column];
            if (value == 0) continue;
            if (previous != 0) {
                const int difference = value - previous;
                smooth += static_cast<float>(std::abs(difference));
                if (difference > 0) {
                    increase += static_cast<float>(difference);
                } else if (difference < 0) {
                    decrease -= static_cast<float>(difference);
                } else {
                    ++merges;
                }
            }
            previous = value;
        }
        mono += std::min(increase, decrease);
    }

    if (empties == 0 && merges == 0) {
        return weights.gameOver;
    }

    float score = weights.empty * static_cast<float>(empties)
                - weights.smooth * smooth
                - weights.mono * mono
                + weights.logSum * fastLog2(sum)
                + weights.maxExp * static_cast<float>(maxE)
                + weights.merges * static_cast<float>(merges);

    if (weights.corner != 0.0f) {
        const bool inCorner = e[0] == maxE || e[3] == maxE || e[12] == maxE || e[15] == maxE;
        score += weights.corner * (inCorner ? 1.0f : -1.0f);
    }
    if (weights.snake != 0.0f) {
        score += weights.snake * snakeFeature(e);
    }
    return score;
}

float Solver::maxValue(Board board, int depth) {
    if (depth == 0) {
        return evaluate(board);
    }

    float cached = 0.0f;
    if (ttGet(board, depth, 0, cached)) {
        return cached;
    }

    ++nodes_;
    checkAbort();

    float best = -std::numeric_limits<float>::infinity();
    for (int direction = 0; direction < 4; ++direction) {
        Board next;
        float gainBonus = 0.0f;
        if (weights.gain != 0.0f) {
            const MoveResult move = applyMove(board, static_cast<Direction>(direction));
            if (!move.moved) continue;
            next = move.board;
            gainBonus = weights.gain * static_cast<float>(move.gained);
        } else {
            next = applyMoveNoGain(board, static_cast<Direction>(direction));
            if (next == board) continue;
        }
        const float value = gainBonus + chanceValue(next, depth - 1);
        if (value > best) best = value;
    }
    if (best == -std::numeric_limits<float>::infinity()) {
        best = weights.gameOver;
    }
    ttPut(board, depth, 0, best);
    return best;
}

float Solver::chanceValue(Board board, int depth) {
    // At depth 0 (the last move of an iteration) transpositions are almost
    // nonexistent, so skipping the random-access table is noticeably faster.
    const bool useTable = depth > 0;
    float cached = 0.0f;
    if (useTable && ttGet(board, depth, 1, cached)) {
        return cached;
    }

    ++nodes_;
    checkAbort();

    float total = 0.0f;
    int empties = 0;
    for (int index = 0; index < 16; ++index) {
        if (exponentAt(board, index) != 0) continue;
        ++empties;
        const Board withTwo = withExponentAt(board, index, 1);
        const Board withFour = withExponentAt(board, index, 2);
        total += 0.9f * maxValue(withTwo, depth) + 0.1f * maxValue(withFour, depth);
    }
    if (empties == 0) {
        return evaluate(board);
    }
    const float value = total / static_cast<float>(empties);
    if (useTable) {
        ttPut(board, depth, 1, value);
    }
    return value;
}

SearchResult Solver::think(Board board, int64_t budgetUs,
                           const std::atomic<uint64_t>* cancelFlag,
                           uint64_t cancelToken) {
    SearchResult result;
    startNs_ = nowNs();
    deadlineNs_ = startNs_ + static_cast<uint64_t>(std::max<int64_t>(budgetUs, 1)) * 1000ULL;
    nodes_ = 0;
    cancelFlag_ = const_cast<std::atomic<uint64_t>*>(cancelFlag);
    cancelToken_ = cancelToken;
    canAbort_ = false;

    ++generation_;
    if (generation_ == 0) {
        std::fill(table_.begin(), table_.end(), TTEntry{});
        generation_ = 1;
    }

    struct RootMove {
        int direction;
        uint64_t gained;
        Board next;
        float order;
        float value;
    };
    RootMove moves[4];
    int count = 0;
    for (int direction = 0; direction < 4; ++direction) {
        Board next;
        uint64_t gained = 0;
        if (weights.gain != 0.0f) {
            const MoveResult move = applyMove(board, static_cast<Direction>(direction));
            if (!move.moved) continue;
            next = move.board;
            gained = move.gained;
        } else {
            next = applyMoveNoGain(board, static_cast<Direction>(direction));
            if (next == board) continue;
        }
        RootMove& root = moves[count++];
        root.direction = direction;
        root.gained = gained;
        root.next = next;
        root.order = evaluate(next);
        root.value = -std::numeric_limits<float>::infinity();
    }
    if (count == 0) {
        result.nodes = 0;
        return result;
    }

    for (int i = 1; i < count; ++i) {
        RootMove value = moves[i];
        int j = i - 1;
        while (j >= 0 && moves[j].order < value.order) {
            moves[j + 1] = moves[j];
            --j;
        }
        moves[j + 1] = value;
    }

    bool haveCompletedDepth = false;
    try {
        for (int depth = 1; depth <= 12; ++depth) {
            canAbort_ = haveCompletedDepth;
            for (int i = 0; i < count; ++i) {
                const float gainBonus = weights.gain * static_cast<float>(moves[i].gained);
                moves[i].value = gainBonus + chanceValue(moves[i].next, depth - 1);
            }
            int bestIndex = 0;
            for (int i = 1; i < count; ++i) {
                if (moves[i].value > moves[bestIndex].value) bestIndex = i;
            }
            result.move = moves[bestIndex].direction;
            result.value = moves[bestIndex].value;
            result.depth = depth;
            haveCompletedDepth = true;

            if (nowNs() >= deadlineNs_) {
                break;
            }
            for (int i = 1; i < count; ++i) {
                RootMove value = moves[i];
                int j = i - 1;
                while (j >= 0 && moves[j].value < value.value) {
                    moves[j + 1] = moves[j];
                    --j;
                }
                moves[j + 1] = value;
            }
        }
    } catch (const AbortSearch&) {
        // Keep the deepest fully completed result.
    }

    if (!haveCompletedDepth) {
        // Timed out or cancelled during the very first depth. The static
        // ordering still gives us a sensible, immediately available move.
        result.move = moves[0].direction;
        result.value = moves[0].order;
        result.depth = 0;
    }

    result.nodes = nodes_;
    cancelFlag_ = nullptr;
    return result;
}

}  // namespace game2048

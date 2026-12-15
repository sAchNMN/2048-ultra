// Headless self-play benchmark used while tuning the AI.
// Build: g++ -O3 -std=c++20 -I src tests/bench.cpp src/engine.cpp src/ai.cpp -o build/bench.exe
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "ai.h"
#include "engine.h"

using namespace game2048;

static void setWeight(EvalWeights& w, const std::string& name, float value) {
    if (name == "empty") w.empty = value;
    else if (name == "smooth") w.smooth = value;
    else if (name == "mono") w.mono = value;
    else if (name == "logsum") w.logSum = value;
    else if (name == "maxexp") w.maxExp = value;
    else if (name == "merges") w.merges = value;
    else if (name == "corner") w.corner = value;
    else if (name == "snake") w.snake = value;
    else if (name == "decay") w.snakeDecay = value;
    else if (name == "gain") w.gain = value;
    else std::fprintf(stderr, "unknown weight: %s\n", name.c_str());
}

int main(int argc, char** argv) {
    int games = 5;
    long long budgetUs = 10000;
    uint64_t seed = 1;
    int maxMoves = 200000;
    int tableBits = 19;
    std::string policy = "expectimax";
    EvalWeights weights;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--games" && i + 1 < argc) games = std::atoi(argv[++i]);
        else if (arg == "--budget" && i + 1 < argc) budgetUs = std::atoll(argv[++i]) * 1000LL;
        else if (arg == "--budget-us" && i + 1 < argc) budgetUs = std::atoll(argv[++i]);
        else if (arg == "--seed" && i + 1 < argc) seed = std::strtoull(argv[++i], nullptr, 10);
        else if (arg == "--max-moves" && i + 1 < argc) maxMoves = std::atoi(argv[++i]);
        else if (arg == "--tt" && i + 1 < argc) tableBits = std::atoi(argv[++i]);
        else if (arg == "--policy" && i + 1 < argc) policy = argv[++i];
        else if (arg == "--w" && i + 1 < argc) {
            std::string list = argv[++i];
            size_t start = 0;
            while (start < list.size()) {
                size_t comma = list.find(',', start);
                if (comma == std::string::npos) comma = list.size();
                const std::string pair = list.substr(start, comma - start);
                const size_t equals = pair.find('=');
                if (equals != std::string::npos) {
                    setWeight(weights, pair.substr(0, equals),
                              std::strtof(pair.substr(equals + 1).c_str(), nullptr));
                }
                start = comma + 1;
            }
        }
    }

    std::printf("policy=%s budget=%lldus games=%d seed=%llu tt=%d weights: empty=%.2f smooth=%.2f mono=%.2f "
                "logsum=%.2f maxexp=%.2f merges=%.2f corner=%.2f snake=%.2f decay=%.2f gain=%.4f\n",
                policy.c_str(), budgetUs, games, static_cast<unsigned long long>(seed), tableBits,
                weights.empty, weights.smooth, weights.mono, weights.logSum, weights.maxExp,
                weights.merges, weights.corner, weights.snake, weights.snakeDecay, weights.gain);

    int wins2048 = 0;
    int wins4096 = 0;
    int wins8192 = 0;
    double totalScore = 0;
    long long totalMoves = 0;
    double totalSeconds = 0;
    int bestTileOverall = 0;

    for (int game = 0; game < games; ++game) {
        Rng rng(seed + static_cast<uint64_t>(game) * 0x9E3779B97F4A7C15ULL);
        Solver solver(tableBits);
        solver.weights = weights;
        Board board = 0;
        board = spawnRandomTile(board, rng);
        board = spawnRandomTile(board, rng);
        uint64_t score = 0;
        int moves = 0;
        int depthCounts[16] = {0};
        const auto started = std::chrono::steady_clock::now();
        while (moves < maxMoves && hasMoves(board)) {
            SearchResult result;
            if (policy == "greedy") {
                float bestValue = -1e30f;
                for (int direction = 0; direction < 4; ++direction) {
                    const MoveResult candidate = applyMove(board, static_cast<Direction>(direction));
                    if (!candidate.moved) continue;
                    const float value = solver.evaluate(candidate.board)
                                      + solver.weights.gain * static_cast<float>(candidate.gained);
                    if (value > bestValue) {
                        bestValue = value;
                        result.move = direction;
                        result.value = value;
                    }
                }
                result.depth = 0;
            } else {
                result = solver.think(board, budgetUs);
            }
            if (result.move < 0) break;
            const MoveResult moved = applyMove(board, static_cast<Direction>(result.move));
            if (!moved.moved) {
                std::fprintf(stderr, "AI returned an illegal move\n");
                return 2;
            }
            score += moved.gained;
            board = spawnRandomTile(moved.board, rng);
            ++moves;
            if (result.depth >= 0 && result.depth < 16) ++depthCounts[result.depth];
        }
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        const int bestExp = maxExponent(board);
        const int bestTile = bestExp >= 1 ? static_cast<int>(1ULL << bestExp) : 0;
        if (bestTile >= 2048) ++wins2048;
        if (bestTile >= 4096) ++wins4096;
        if (bestTile >= 8192) ++wins8192;
        if (bestTile > bestTileOverall) bestTileOverall = bestTile;
        totalScore += static_cast<double>(score);
        totalMoves += moves;
        totalSeconds += seconds;
        std::printf("game %2d: score=%7llu tile=%6d moves=%5d time=%7.2fs depth:", game + 1,
                    static_cast<unsigned long long>(score), bestTile, moves, seconds);
        for (int d = 0; d < 12; ++d) {
            if (depthCounts[d]) std::printf(" %d:%d", d, depthCounts[d]);
        }
        std::printf("\n");
        std::fflush(stdout);
    }

    std::printf("SUMMARY 2048=%d/%d 4096=%d/%d 8192=%d/%d avgScore=%.0f bestTile=%d "
                "avgMoves=%.0f avgMsPerMove=%.3f\n",
                wins2048, games, wins4096, games, wins8192, games,
                totalScore / games, bestTileOverall,
                static_cast<double>(totalMoves) / games,
                totalSeconds * 1000.0 / static_cast<double>(std::max<long long>(1, totalMoves)));
    return 0;
}

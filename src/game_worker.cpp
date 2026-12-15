#include "game_worker.h"

#include <algorithm>
#include <chrono>
#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif

namespace game2048 {
namespace {

using Clock = std::chrono::steady_clock;

}  // namespace

uint64_t GameWorker::nowNs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            Clock::now().time_since_epoch())
            .count());
}

int64_t GameWorker::searchBudgetUs(long long speed) {
    if (speed <= 0) {
        // Uncapped mode: one quick expectimax layer, then move on immediately.
        return 1;
    }
    const int64_t intervalUs = 1000000LL / speed;
    if (intervalUs <= 350) {
        // At four-digit speeds the per-move time is smaller than the useful
        // search budget; the always-completed depth-1 layer is the fastest
        // sensible choice, with no artificial waiting on top.
        return 1;
    }
    int64_t budget = intervalUs * 55 / 100;
    if (budget < 1) budget = 1;
    if (budget > 200000) budget = 200000;  // at most 200 ms at slow speeds
    return budget;
}

GameWorker::GameWorker(uint64_t bestScore, long long speed, bool autoMode, uint64_t seed)
    : rng_(seed != 0 ? seed : (nowNs() ^ 0xD1B54A32D192ED03ULL)) {
    best_ = bestScore;
    speed_ = speed < 0 ? 0 : speed;
    autoMode_ = autoMode;
    shared_.best = best_;
    shared_.speed = speed_;
    shared_.autoMode = autoMode_;
    shared_.version = 1;
    publishVersion_ = 1;
}

GameWorker::~GameWorker() {
    stop();
}

void GameWorker::start() {
    if (started_) return;
    started_ = true;
    stop_.store(false, std::memory_order_relaxed);
    thread_ = std::thread(&GameWorker::workerLoop, this);
}

void GameWorker::stop() {
    if (!started_) return;
    stop_.store(true, std::memory_order_relaxed);
    commandEpoch_.fetch_add(1, std::memory_order_relaxed);
    cv_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
    started_ = false;
}

Snapshot GameWorker::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return shared_;
}

void GameWorker::pushCommand(Command command) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        commands_.push_back(command);
        commandEpoch_.fetch_add(1, std::memory_order_relaxed);
    }
    cv_.notify_all();
}

void GameWorker::togglePause() {
    pushCommand({CommandType::TogglePause, 0});
}

void GameWorker::restart() {
    pushCommand({CommandType::Restart, 0});
}

void GameWorker::setSpeed(long long movesPerSecond) {
    pushCommand({CommandType::SetSpeed, std::max<long long>(0, movesPerSecond)});
}

void GameWorker::toggleAutoMode() {
    pushCommand({CommandType::ToggleAutoMode, 0});
}

void GameWorker::setAutoMode(bool autoMode) {
    pushCommand({CommandType::SetAutoMode, autoMode ? 1 : 0});
}

void GameWorker::manualMove(Direction direction) {
    pushCommand({CommandType::ManualMove, static_cast<long long>(direction)});
}

void GameWorker::resetRate(uint64_t now) {
    rateTotalMoves_ = 0;
    rateStartNs_ = now;
    rateHasStart_ = true;
}

void GameWorker::recordMove(uint64_t now) {
    if (!rateHasStart_) resetRate(now);
    ++rateTotalMoves_;
}

double GameWorker::computeRate(uint64_t now) const {
    if (!rateHasStart_ || now <= rateStartNs_) return 0.0;
    return static_cast<double>(rateTotalMoves_) * 1000000000.0 /
           static_cast<double>(now - rateStartNs_);
}

Snapshot GameWorker::buildSnapshot(uint64_t now) const {
    Snapshot snapshot;
    snapshot.board = board_;
    snapshot.score = score_;
    snapshot.best = best_;
    snapshot.moves = moves_;
    snapshot.round = round_;
    snapshot.totalMoves = totalMoves_;
    snapshot.maxExponent = maxExponent_;
    snapshot.gameOver = gameOver_;
    snapshot.autoMode = autoMode_;
    snapshot.paused = paused_;
    snapshot.speed = speed_;
    snapshot.searchDepth = searchDepth_;
    snapshot.version = publishVersion_;
    snapshot.previousBoard = previousBoard_;
    snapshot.lastMove = lastMove_;
    snapshot.lastSpawn = lastSpawn_;
    if (autoMode_ && !paused_ && rateHasStart_) {
        snapshot.actualRate = computeRate(now);
    }
    return snapshot;
}

void GameWorker::publishCurrent(uint64_t now, bool force) {
    if (!force && lastPublishNs_ != 0 && now - lastPublishNs_ < 4000000ULL) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    shared_ = buildSnapshot(now);
    shared_.version = ++publishVersion_;
    lastPublishNs_ = now;
}

void GameWorker::newGame(bool resetRateWindow) {
    board_ = 0;
    board_ = spawnRandomTile(board_, rng_);
    board_ = spawnRandomTile(board_, rng_);
    score_ = 0;
    moves_ = 0;
    maxExponent_ = maxExponent(board_);
    gameOver_ = false;
    nextDueNs_ = 0;
    previousBoard_ = 0;
    lastMove_ = -1;
    lastSpawn_ = -1;
    ++round_;
    if (resetRateWindow) {
        resetRate(nowNs());
    }
}

void GameWorker::processCommands(bool& shouldResetTime) {
    std::deque<Command> local;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        local.swap(commands_);
    }
    if (local.empty()) return;
    shouldResetTime = true;

    for (const Command& command : local) {
        switch (command.type) {
            case CommandType::TogglePause:
                if (autoMode_ && !gameOver_) {
                    paused_ = !paused_;
                    nextDueNs_ = 0;
                    resetRate(nowNs());
                }
                break;
            case CommandType::Restart:
                paused_ = false;
                newGame(true);
                break;
            case CommandType::SetSpeed:
                speed_ = command.value;
                nextDueNs_ = 0;
                resetRate(nowNs());
                break;
            case CommandType::ToggleAutoMode:
            case CommandType::SetAutoMode: {
                const bool requested = command.type == CommandType::SetAutoMode
                                           ? command.value != 0
                                           : !autoMode_;
                if (requested != autoMode_) {
                    autoMode_ = requested;
                    paused_ = false;
                    nextDueNs_ = 0;
                    resetRate(nowNs());
                }
                break;
            }
            case CommandType::ManualMove: {
                if (autoMode_ || paused_ || gameOver_) break;
                const MoveResult moved = applyMove(board_, static_cast<Direction>(command.value));
                if (!moved.moved) break;
                score_ += moved.gained;
                const Board before = board_;
                int spawnIndex = -1;
                board_ = spawnRandomTile(moved.board, rng_, &spawnIndex);
                previousBoard_ = before;
                lastMove_ = static_cast<int>(command.value);
                lastSpawn_ = spawnIndex;
                ++moves_;
                ++totalMoves_;
                searchDepth_ = 0;
                maxExponent_ = maxExponent(board_);
                if (score_ > best_) best_ = score_;
                if (!hasMoves(board_)) {
                    gameOver_ = true;
                    paused_ = false;
                }
                break;
            }
        }
    }
}

bool GameWorker::waitUntil(uint64_t dueNs, uint64_t token) {
    const auto due = Clock::time_point(std::chrono::nanoseconds(dueNs));
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        if (stop_.load(std::memory_order_relaxed) ||
            commandEpoch_.load(std::memory_order_relaxed) != token ||
            !commands_.empty()) {
            return false;
        }
        const auto now = Clock::now();
        if (now >= due) return true;
        const auto remaining = std::chrono::duration_cast<std::chrono::nanoseconds>(due - now);
        // Sleep for the coarse part and spin only through the final
        // millisecond, which gives sub-millisecond pacing precision without
        // keeping the CPU busy across long delays.
        if (remaining > std::chrono::microseconds(2200)) {
            cv_.wait_for(lock, remaining - std::chrono::microseconds(1400));
        } else {
            lock.unlock();
            for (;;) {
                if (stop_.load(std::memory_order_relaxed) ||
                    commandEpoch_.load(std::memory_order_relaxed) != token) {
                    return false;
                }
                if (Clock::now() >= due) return true;
                const auto left = std::chrono::duration_cast<std::chrono::nanoseconds>(due - Clock::now());
                if (left > std::chrono::microseconds(180)) {
                    std::this_thread::yield();
                } else {
#if defined(__x86_64__) || defined(_M_X64)
                    _mm_pause();
#endif
                }
            }
        }
    }
}

void GameWorker::waitForCommand() {
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait(lock, [this] {
        return stop_.load(std::memory_order_relaxed) || !commands_.empty();
    });
}

void GameWorker::workerLoop() {
    Solver solver(19);
    uint64_t now = nowNs();
    newGame(true);
    resetRate(now);
    publishCurrent(now, true);

    while (!stop_.load(std::memory_order_relaxed)) {
        // Commands are checked between decisions. A command also bumps the
        // epoch, which cancels an in-flight search or pacing wait immediately.
        bool hadCommands = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            hadCommands = !commands_.empty();
        }
        if (hadCommands) {
            processCommands(hadCommands);
            if (stop_.load(std::memory_order_relaxed)) break;
            publishCurrent(nowNs(), true);
        }

        if (!autoMode_ || paused_) {
            waitForCommand();
            continue;
        }

        if (gameOver_) {
            // A lost game stays on screen until the player explicitly starts
            // the next one (Restart command, R, Space or the primary button).
            waitForCommand();
            continue;
        }

        const uint64_t token = commandEpoch_.load(std::memory_order_relaxed);
        if (speed_ != 0) {
            // Anchor the first slot of a new pacing schedule *before* the
            // search starts, so a slow first search cannot push the whole
            // schedule and skew the measured rate.
            now = nowNs();
            if (nextDueNs_ == 0) {
                nextDueNs_ = now + 1000000000ULL / static_cast<uint64_t>(speed_);
            }
        }
        const int64_t budgetUs = searchBudgetUs(speed_);
        const SearchResult decision = solver.think(board_, budgetUs, &commandEpoch_, token);
        if (stop_.load(std::memory_order_relaxed) ||
            commandEpoch_.load(std::memory_order_relaxed) != token) {
            continue;
        }
        if (decision.move < 0) {
            // A safe fallback for malformed/unplayable positions.
            gameOver_ = true;
            paused_ = false;
            now = nowNs();
            publishCurrent(now, true);
            continue;
        }

        if (speed_ != 0) {
            now = nowNs();
            if (nextDueNs_ > now) {
                if (!waitUntil(nextDueNs_, token)) continue;
                now = nowNs();
            }
        }

        std::unique_lock<std::mutex> lock(mutex_);
        if (stop_.load(std::memory_order_relaxed) ||
            commandEpoch_.load(std::memory_order_relaxed) != token ||
            !commands_.empty()) {
            continue;
        }

        const Board before = board_;
        const MoveResult moved = applyMove(board_, static_cast<Direction>(decision.move));
        if (!moved.moved) {
            // Should never happen with a legal decision; recover cleanly.
            lock.unlock();
            newGame(true);
            continue;
        }
        score_ += moved.gained;
        int spawnIndex = -1;
        board_ = spawnRandomTile(moved.board, rng_, &spawnIndex);
        previousBoard_ = before;
        lastMove_ = decision.move;
        lastSpawn_ = spawnIndex;
        ++moves_;
        ++totalMoves_;
        searchDepth_ = decision.depth;
        maxExponent_ = maxExponent(board_);
        if (score_ > best_) best_ = score_;

        now = nowNs();
        recordMove(now);
        if (!hasMoves(board_)) {
            gameOver_ = true;
            paused_ = false;
        } else if (speed_ != 0) {
            const uint64_t intervalNs = 1000000000ULL / static_cast<uint64_t>(speed_);
            nextDueNs_ += intervalNs;
            // If the target is unattainable (or the thread was descheduled),
            // do not accumulate an unbounded catch-up debt.
            if (nextDueNs_ + intervalNs < now) {
                nextDueNs_ = now + intervalNs;
            }
        }

        const bool force = gameOver_ || speed_ != 0 ||
                           lastPublishNs_ == 0 || now - lastPublishNs_ >= 4000000ULL;
        if (force) {
            shared_ = buildSnapshot(now);
            shared_.version = ++publishVersion_;
            lastPublishNs_ = now;
        }
    }
}

}  // namespace game2048

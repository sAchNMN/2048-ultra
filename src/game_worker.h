// Background game engine controller.
//
// The worker thread owns the live game and runs the AI. The UI thread only
// reads immutable snapshots and posts commands, which keeps the window
// responsive even in uncapped mode where the game may advance tens of
// thousands of times per second.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <thread>

#include "ai.h"
#include "engine.h"

namespace game2048 {

struct Snapshot {
    Board board = 0;
    uint64_t score = 0;
    uint64_t best = 0;
    uint64_t moves = 0;      // moves in the current round
    uint64_t round = 1;      // 1-based round number in this session
    uint64_t totalMoves = 0; // moves since the worker started
    int maxExponent = 0;
    bool gameOver = false;
    bool autoMode = true;
    bool paused = false;
    long long speed = 8;     // moves per second, 0 means uncapped
    double actualRate = 0.0; // measured moves per second
    int searchDepth = 0;     // depth of the AI decision that produced the board
    uint64_t version = 0;
    // Metadata for the interface animation (the last real move only).
    Board previousBoard = 0;
    int lastMove = -1;       // Direction, or -1 after a fresh board
    int lastSpawn = -1;      // cell index of the tile spawned after lastMove
};

class GameWorker {
public:
    GameWorker(uint64_t bestScore, long long speed, bool autoMode, uint64_t seed = 0);
    ~GameWorker();

    GameWorker(const GameWorker&) = delete;
    GameWorker& operator=(const GameWorker&) = delete;

    void start();
    void stop();

    Snapshot snapshot() const;

    void togglePause();
    void restart();
    void setSpeed(long long movesPerSecond);
    void toggleAutoMode();
    void setAutoMode(bool autoMode);
    void manualMove(Direction direction);

    // Exposed for tests and documentation: how much search time a target
    // speed receives.
    static int64_t searchBudgetUs(long long speed);

private:
    enum class CommandType : uint8_t {
        TogglePause,
        Restart,
        SetSpeed,
        ToggleAutoMode,
        SetAutoMode,
        ManualMove,
    };

    struct Command {
        CommandType type;
        long long value;
    };

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<Command> commands_;
    Snapshot shared_;
    std::atomic<bool> stop_{false};
    std::atomic<uint64_t> commandEpoch_{1};
    std::thread thread_;
    bool started_ = false;

    // Worker-thread-only state.
    Board board_ = 0;
    Rng rng_;
    uint64_t score_ = 0;
    uint64_t best_ = 0;
    uint64_t moves_ = 0;
    uint64_t totalMoves_ = 0;
    uint64_t round_ = 0;
    int maxExponent_ = 0;
    bool autoMode_ = true;
    bool paused_ = false;
    bool gameOver_ = false;
    long long speed_ = 8;
    int searchDepth_ = 0;
    uint64_t nextDueNs_ = 0;

    // Average active rate since the last reset (speed/pause/mode/restart).
    uint64_t rateTotalMoves_ = 0;
    uint64_t rateStartNs_ = 0;
    bool rateHasStart_ = false;

    uint64_t lastPublishNs_ = 0;
    uint64_t publishVersion_ = 0;
    Board previousBoard_ = 0;
    int lastMove_ = -1;
    int lastSpawn_ = -1;

    void workerLoop();
    void pushCommand(Command command);
    void processCommands(bool& shouldResetTime);
    void newGame(bool resetRateWindow);

    bool waitUntil(uint64_t dueNs, uint64_t token);
    void waitForCommand();
    void resetRate(uint64_t now);
    void recordMove(uint64_t now);
    double computeRate(uint64_t now) const;
    Snapshot buildSnapshot(uint64_t now) const;
    void publishCurrent(uint64_t now, bool force);

    static uint64_t nowNs();
};

}  // namespace game2048

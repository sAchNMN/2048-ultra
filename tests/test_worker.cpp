// Behavioural tests for the background game controller.
#include <cassert>
#include <chrono>
#include <cstdio>
#include <functional>
#include <thread>

#include "game_worker.h"

using namespace game2048;

static void sleepMs(int milliseconds) {
    std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
}

static bool waitFor(const GameWorker& worker, const std::function<bool(const Snapshot&)>& predicate,
                    int timeoutMs = 4000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate(worker.snapshot())) return true;
        sleepMs(2);
    }
    return false;
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    // 1. Uncapped autoplay runs flat-out, then *stops* at a lost game and
    //    waits for an explicit restart. Restart continues automatically.
    {
        GameWorker worker(0, 0, true, 42);
        worker.start();
        assert(waitFor(worker, [](const Snapshot& s) { return s.gameOver; }));
        const Snapshot ended = worker.snapshot();
        std::printf("uncapped game over: moves=%llu rounds=%llu best=%llu rate=%.0f/s\n",
                    static_cast<unsigned long long>(ended.totalMoves),
                    static_cast<unsigned long long>(ended.round),
                    static_cast<unsigned long long>(ended.best), ended.actualRate);
        assert(ended.autoMode && ended.speed == 0 && ended.gameOver && !ended.paused);
        assert(ended.totalMoves > 50);
        assert(ended.round == 1);
        assert(ended.best > 0);
        assert(ended.lastMove >= 0 && ended.lastMove <= 3);
        assert(ended.lastSpawn >= 0 && ended.lastSpawn < 16);

        // No timer may start the next round behind the player's back.
        sleepMs(180);
        const Snapshot still = worker.snapshot();
        assert(still.gameOver);
        assert(still.totalMoves == ended.totalMoves);
        assert(still.version == ended.version);

        // Explicit restart: new round, same speed, automatic play resumes
        // and keeps running at full speed until the next game over.
        const uint64_t movesBefore = ended.totalMoves;
        worker.restart();
        assert(waitFor(worker, [](const Snapshot& s) { return s.round == 2 && !s.gameOver; }, 1000) ||
               worker.snapshot().round == 2);
        sleepMs(80);
        const Snapshot round2 = worker.snapshot();
        assert(round2.round == 2);
        assert(round2.totalMoves > movesBefore);
        assert(round2.autoMode);
        worker.stop();
    }

    // 2. Finite pacing, pause/resume, manual mode and switching back to
    //    uncapped autoplay.
    {
        GameWorker worker(123, 20, true, 7);
        worker.start();
        sleepMs(350);
        const Snapshot before = worker.snapshot();
        sleepMs(1050);
        const Snapshot after = worker.snapshot();
        assert(!after.gameOver);  // 20/s cannot finish a game in ~1.4 s
        const uint64_t paced = after.totalMoves - before.totalMoves;
        std::printf("paced 20/s: moves=%llu measured=%.2f/s reported=%.2f/s\n",
                    static_cast<unsigned long long>(paced),
                    static_cast<double>(paced) / 1.05, after.actualRate);
        assert(paced >= 15 && paced <= 25);
        assert(after.actualRate > 14.0 && after.actualRate < 26.0);

        worker.togglePause();
        assert(waitFor(worker, [](const Snapshot& s) { return s.paused; }));
        sleepMs(30);
        const Snapshot paused1 = worker.snapshot();
        sleepMs(120);
        const Snapshot paused2 = worker.snapshot();
        assert(paused2.paused && paused2.totalMoves == paused1.totalMoves);
        assert(paused2.actualRate == 0.0);

        worker.togglePause();
        assert(waitFor(worker, [](const Snapshot& s) { return !s.paused; }));
        sleepMs(200);
        assert(worker.snapshot().totalMoves > paused2.totalMoves);

        // Manual mode: AI stops, explicit moves are accepted through the
        // command queue, and a restart preserves manual mode.
        worker.toggleAutoMode();
        assert(waitFor(worker, [](const Snapshot& s) { return !s.autoMode; }));
        sleepMs(20);
        const Snapshot manual = worker.snapshot();
        for (int d = 0; d < 4; ++d) {
            worker.manualMove(static_cast<Direction>(d));
        }
        sleepMs(50);
        const Snapshot moved = worker.snapshot();
        if (!manual.gameOver) {
            const uint64_t played = moved.totalMoves - manual.totalMoves;
            assert(played >= 1 && played <= 4);
        }
        const uint64_t roundBefore = moved.round;
        worker.restart();
        assert(waitFor(worker, [roundBefore](const Snapshot& s) {
            return s.round == roundBefore + 1 && s.moves == 0 && !s.gameOver;
        }));
        const Snapshot restarted = worker.snapshot();
        assert(!restarted.autoMode && restarted.score == 0 && restarted.best >= 123);
        assert(restarted.maxExponent >= 1);

        // Back to automatic, uncapped play from manual mode.
        const uint64_t beforeResume = restarted.totalMoves;
        worker.setSpeed(0);
        assert(waitFor(worker, [](const Snapshot& s) { return s.speed == 0; }));
        worker.toggleAutoMode();
        assert(waitFor(worker, [](const Snapshot& s) { return s.autoMode; }));
        sleepMs(120);
        const Snapshot resumed = worker.snapshot();
        assert(resumed.totalMoves > beforeResume);
        worker.stop();
    }

    // 3. Speed normalisation and search-budget monotonicity.
    {
        assert(GameWorker::searchBudgetUs(0) == 1);
        assert(GameWorker::searchBudgetUs(8) < GameWorker::searchBudgetUs(4));
        assert(GameWorker::searchBudgetUs(4) < GameWorker::searchBudgetUs(1));
        assert(GameWorker::searchBudgetUs(1) == 200000);
        GameWorker worker(321, 8, true, 9);
        worker.setSpeed(-5);
        worker.start();
        assert(waitFor(worker, [](const Snapshot& s) { return s.speed == 0; }));
        assert(worker.snapshot().best >= 321);
        worker.stop();
    }

    std::printf("All worker tests passed.\n");
    return 0;
}

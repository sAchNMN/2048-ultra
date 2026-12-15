// Measure pacing accuracy with automatic restarts supplied by the test
// harness (the real application stops at a lost game and waits for the player).
#include <chrono>
#include <cstdio>
#include <thread>

#include "game_worker.h"

using namespace game2048;
using Clock = std::chrono::steady_clock;

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const long long speeds[] = {2, 8, 64, 500, 1024, 4096, 8192, 0};
    for (long long speed : speeds) {
        GameWorker worker(0, speed, true, 12345);
        worker.start();
        uint64_t restartFromRound = 0;
        auto sample = [&]() {
            const Snapshot s = worker.snapshot();
            if (s.gameOver && s.round != restartFromRound) {
                restartFromRound = s.round;
                worker.restart();
            }
            return s;
        };
        auto spin = [&](int milliseconds) {
            const auto end = Clock::now() + std::chrono::milliseconds(milliseconds);
            while (Clock::now() < end) {
                sample();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        };

        spin(speed == 2 ? 1300 : 600);
        const Snapshot before = sample();
        const auto t0 = Clock::now();
        const int measureMs = speed == 2 ? 2500 : (speed == 0 ? 1500 : 1600);
        while (Clock::now() - t0 < std::chrono::milliseconds(measureMs)) {
            sample();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const Snapshot after = worker.snapshot();
        const double seconds = std::chrono::duration<double>(Clock::now() - t0).count();
        const uint64_t moves = after.totalMoves - before.totalMoves;
        std::printf("target=%7lld measured=%10.2f/s reported=%10.2f/s moves=%llu time=%.3fs\n",
                    speed, static_cast<double>(moves) / seconds, after.actualRate,
                    static_cast<unsigned long long>(moves), seconds);
        worker.stop();
    }
    return 0;
}

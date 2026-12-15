#include <chrono>
#include <cstdio>
#include <thread>
#include "game_worker.h"
using namespace game2048;
int main() {
    GameWorker worker(0, 8, true, 1);
    worker.start();
    auto start = std::chrono::steady_clock::now();
    uint64_t last = 0;
    double lastRate = -1.0;
    for (int i = 0; i < 700; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        Snapshot s = worker.snapshot();
        double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        if (s.totalMoves != last || std::abs(s.actualRate - lastRate) > 0.01) {
            std::printf("t=%7.1fms moves=%llu newmoves=%llu rate=%.3f round=%llu paused=%d\n", ms,
                        (unsigned long long)s.totalMoves, (unsigned long long)(s.totalMoves-last), s.actualRate,
                        (unsigned long long)s.round, (int)s.paused);
            last = s.totalMoves;
        }
        lastRate = s.actualRate;
    }
    worker.stop();
}

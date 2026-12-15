// Print the worker's measured active-game rate for several uncapped rounds.
#include <chrono>
#include <cstdio>
#include <thread>
#include "game_worker.h"
using namespace game2048;
int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    GameWorker worker(0, 0, true, 777);
    worker.start();
    for (int round = 1; round <= 6; ++round) {
        Snapshot s;
        do {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            s = worker.snapshot();
        } while (s.round != static_cast<uint64_t>(round) || !s.gameOver);
        std::printf("round %d: moves=%llu best=%llu reported=%.0f/s\n", round,
                    (unsigned long long)s.moves, (unsigned long long)s.best, s.actualRate);
        if (round < 6) {
            worker.restart();
            do {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            } while (worker.snapshot().round == static_cast<uint64_t>(round));
        }
    }
    worker.stop();
    return 0;
}

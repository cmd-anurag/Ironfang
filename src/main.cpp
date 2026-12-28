#include "bench.h"
#include "nnue.h"
#include "uci.h"

#include <cstdlib>
#include <string>

int main(int argc, char* argv[]) {
    // `ironfang bench [depth]` prints the bench signature and exits; anything else runs the UCI loop.
    if (argc >= 2 && std::string(argv[1]) == "bench") {
        NNUE::initialize();
        runBench(argc >= 3 ? std::atoi(argv[2]) : BENCH_DEFAULT_DEPTH);
        return 0;
    }
    uciLoop();
}

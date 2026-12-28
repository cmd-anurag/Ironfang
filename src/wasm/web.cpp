// Entry points of the WebAssembly build (web/engine/ironfang-worker.js drives them). The engine is
// single-threaded there: ironfang_command runs one UCI line to completion (a `go` returns after
// printing `bestmove`), and every output line reaches the host through stdout (Module.print).
#include "nnue.h"
#include "search.h"
#include "uci.h"

#include <brotli/decode.h>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include <emscripten/emscripten.h>

namespace {
// The web net ships brotli-compressed (tools/nets/int8_net.py --br): decompressed here, since browsers
// offer no brotli decoder to scripts (vendored decoder: src/brotli, MIT).
bool brotliDecode(const char* bytes, size_t size, std::vector<char>& out) {
    BrotliDecoderState* state = BrotliDecoderCreateInstance(nullptr, nullptr, nullptr);
    if (!state) return false;
    size_t availableIn = size;
    const auto* nextIn = reinterpret_cast<const uint8_t*>(bytes);
    size_t total = 0;
    out.resize(size_t{64} << 20);
    BrotliDecoderResult result;
    do {
        if (total == out.size()) out.resize(out.size() * 2);
        size_t availableOut = out.size() - total;
        auto* nextOut = reinterpret_cast<uint8_t*>(out.data()) + total;
        result =
            BrotliDecoderDecompressStream(state, &availableIn, &nextIn, &availableOut, &nextOut, nullptr);
        total = out.size() - availableOut;
    } while (result == BROTLI_DECODER_RESULT_NEEDS_MORE_OUTPUT);
    BrotliDecoderDestroyInstance(state);
    out.resize(total);
    return result == BROTLI_DECODER_RESULT_SUCCESS;
}

bool endsWith(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

}  // namespace

extern "C" {
EMSCRIPTEN_KEEPALIVE void ironfang_init() {
    uciInit();
}

// Loads a net from memory the host filled (the build embeds none); a file name ending in .br is
// brotli-compressed. Returns 1 on success.
EMSCRIPTEN_KEEPALIVE int ironfang_load_net(const char* bytes, size_t size, const char* name) {
    const std::string file(name);
    if (endsWith(file, ".br")) {
        std::vector<char> net;
        if (!brotliDecode(bytes, size, net)) {
            std::cout << "info string " << file << ": brotli data is damaged" << std::endl;
            return 0;
        }
        if (!NNUE::loadBuffer(net.data(), net.size(), file)) return 0;
    } else if (!NNUE::loadBuffer(bytes, size, file)) {
        return 0;
    }
    Search::newGame();
    return 1;
}

// Runs one UCI command. Returns 0 after `quit`, else 1.
EMSCRIPTEN_KEEPALIVE int ironfang_command(const char* line) {
    return uciCommand(line) ? 1 : 0;
}
}

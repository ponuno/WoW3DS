// w3lang_bench - PC timing/parity harness for the P7.2 language package.
#include <chrono>
#include <cstdio>
#include <string>

#include "../offline/party_lang.hpp"

using namespace w3n::offline;

int main(int argc, char** argv) {
    const char* path = argc > 1 ? argv[1] : "build/offline/party_en.w3lang";
    PartyLanguage lang;
    const auto t0 = std::chrono::steady_clock::now();
    std::string err;
    if (!lang.load(path, &err)) {
        std::printf("load failed: %s\n", err.c_str());
        return 1;
    }
    const auto t1 = std::chrono::steady_clock::now();
    std::string rep;
    float maxErr = 0.0f;
    const bool ok = lang.selfTest(&rep, &maxErr);
    std::printf("load: %.2f ms, memory %zu B, golden %s (max logit %.5f)\n",
                std::chrono::duration<double, std::milli>(t1 - t0).count(),
                lang.memoryBytes(), ok ? "PASS" : "FAIL", maxErr);
    if (!ok) return 2;

    const char* prompts[5] = {
        "<social>\nPlayer: Mira, tell me a joke.\n<bot><mage><sarcastic> ",
        "<combat>\nPlayer: Brom, ready to pull?\n<bot><warrior><confident> ",
        "<loot>\nPlayer: Rik, is this an upgrade?\n<bot><rogue><opportunistic> ",
        "<social>\nPlayer: Elara, how are you?\n<bot><priest><supportive> ",
        "<combat>\nPlayer: Everyone, fall back.\n<bot><warrior><confident> ",
    };
    double total = 0.0, worst = 0.0;
    for (int i = 0; i < 20; ++i) {
        const auto a = std::chrono::steady_clock::now();
        std::string out;
        lang.generate(prompts[i % 5], &out, 1000 + i, 110, &err);
        const auto b = std::chrono::steady_clock::now();
        const double ms = std::chrono::duration<double, std::milli>(b - a).count();
        total += ms;
        if (ms > worst) worst = ms;
        if (i < 5) std::printf("  %s\n", out.c_str());
    }
    std::printf("generation: avg %.2f ms, max %.2f ms over 20 replies\n", total / 20.0, worst);
    return 0;
}

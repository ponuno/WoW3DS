// brandon_bench — W3SLM feasibility harness (PC and 3DS).
//
//   brandon_bench [model.w3slm] [max_new_tokens] [log_path]
//
// Loads the model, checks the exported sample prompt/golden ids, builds a real ChatML prompt,
// generates text and reports prefill/first-token/per-token timing. On the 3DS the defaults point at
// sdmc:/3ds/w3dproto/party_slm.w3slm and write sdmc:/3ds/slm_bench.txt so the run can be measured
// without a debugger.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifdef __3DS__
#include <3ds.h>
#endif

#include "../offline/slm/brandon_slm.hpp"

using namespace w3n::offline;

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef __3DS__
    gfxInitDefault();
    consoleInit(GFX_TOP, nullptr);
    std::printf("Brandon SLM benchmark starting...\n");
    gfxFlushBuffers();
    gfxSwapBuffers();
#endif
#ifdef __3DS__
    const char* path = argc > 1 ? argv[1] : "sdmc:/3ds/w3dproto/party_slm.w3slm";
    const char* logPath = argc > 3 ? argv[3] : "sdmc:/3ds/slm_bench.txt";
#else
    const char* path = argc > 1 ? argv[1] : "build/offline/party_slm.w3slm";
    const char* logPath = argc > 3 ? argv[3] : nullptr;
#endif
    const int maxNew = argc > 2 ? std::atoi(argv[2]) : 24;
    FILE* log = logPath ? std::fopen(logPath, "w") : nullptr;
    auto out = [&](const char* fmt, auto... args) {
        std::printf(fmt, args...);
        if (log) { std::fprintf(log, fmt, args...); std::fflush(log); }
#ifdef __3DS__
        gfxFlushBuffers();
        gfxSwapBuffers();
#endif
    };
    BrandonSLM m;
    std::string err;
    out("loading %s\n", path);
    if (!m.load(path, &err)) {
        out("load failed: %s\n", err.c_str());
        if (log) std::fclose(log);
#ifdef __3DS__
        gfxExit();
#endif
        return 1;
    }
    out("W3SLM loaded: checksum %08x, context %d\n", m.checksum(), m.maxContext());

    // Golden smoke test on the exported prompt (no tokenizer involved). Keep it short on the
    // console: the PC test already proves full parity; this one is a low-cost sanity check.
    if (!m.samplePrompt().empty() && !m.sampleGolden().empty()) {
#ifdef __3DS__
        const int goldenN = std::min<int>(4, (int)m.sampleGolden().size());
#else
        const int goldenN = (int)m.sampleGolden().size();
#endif
        m.begin(m.samplePrompt(), goldenN, 0.0f);
        int gsteps = 0;
        while (m.busy() && gsteps < 2000) {
            m.step();
            ++gsteps;
#ifndef __3DS__
            if ((gsteps & 7) == 0) out("golden progress %d gen %d\n", gsteps, m.generatedCount());
#endif
        }
        out("golden steps %d\n", gsteps);
        const std::vector<uint16_t>& got = m.generatedIds();
        int same = 0;
        const size_t n = std::min(got.size(), m.sampleGolden().size());
        for (size_t i = 0; i < n; ++i) if (got[i] == m.sampleGolden()[i]) ++same;
        out("golden: %d/%zu tokens match\n", same, m.sampleGolden().size());
    }

    // Real prompt through the SentencePiece BPE tokenizer.
    std::vector<uint16_t> prompt;
    m.buildChatPrompt("You are Brom, a brave human warrior tank in a World of Warcraft party. "
                      "Answer in one short sentence.",
                      "Hi, how are you?", &prompt);
    out("tokenized prompt: %zu tokens\n", prompt.size());

    const auto t0 = std::chrono::steady_clock::now();
    m.begin(prompt, maxNew, 0.7f, 40);
    auto tPrefill = t0;
    bool gotPrefill = false;
    int steps = 0;
    while (m.busy()) {
        const bool ok = m.step();
#ifdef __3DS__
        out("step %d ok %d gen %d %.1f ms\n", steps, (int)ok, m.generatedCount(),
            m.lastTokenMicros() / 1000.0f);
#endif
        if (!gotPrefill && m.generatedCount() > 0) {
            tPrefill = std::chrono::steady_clock::now();
            gotPrefill = true;
        }
        if (!ok) break;
        if (++steps > 4000) break;
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double prefillMs = std::chrono::duration<double, std::milli>(tPrefill - t0).count();
    const double genSec = std::chrono::duration<double>(t1 - tPrefill).count();
    out("generated: '%s'\n", m.text().c_str());
    out("tokens %d | prefill %.1f ms | generation %.1f ms | %.2f tok/s | last %.1f ms/token\n",
        m.generatedCount(), prefillMs, genSec * 1000.0,
        m.generatedCount() / std::max(0.001, genSec), m.lastTokenMicros() / 1000.0);
    if (log) std::fclose(log);
#ifdef __3DS__
    out("done; press HOME to exit\n");
    gfxExit();
#endif
    return 0;
}

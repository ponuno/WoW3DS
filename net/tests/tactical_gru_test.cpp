// tactical_gru_test — W3GR v1 loader, fixed-point parity and independent recurrent states.
//
// Usage: tactical_gru_test [party.w3gr] [party.w3gr.golden]
// The model and golden vectors are produced by tools/offline_train/w3gr.py --selftest.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "../offline/offline_bots.hpp"
#include "../offline/tactical_gru.hpp"

using namespace w3n::offline;

static int g_ok = 0, g_fail = 0;
#define CHECK(c, ...) do { if (c) { ++g_ok; } else { ++g_fail; std::printf("FAIL line %d: ", __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static std::vector<uint8_t> readAll(const char* path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

static std::vector<int> parseInts(const std::string& text) {
    std::vector<int> out;
    size_t at = 0;
    while (at < text.size()) {
        while (at < text.size() && (text[at] == ' ' || text[at] == ',')) ++at;
        if (at >= text.size()) break;
        char* end = nullptr;
        const long v = std::strtol(text.c_str() + at, &end, 10);
        if (end == text.c_str() + at) break;
        out.push_back((int)v);
        at = (size_t)(end - text.c_str());
    }
    return out;
}

int main(int argc, char** argv) {
    const char* modelPath = argc > 1 ? argv[1] : "build/offline/party.w3gr";
    const char* goldenPath = argc > 2 ? argv[2] : "build/offline/party.w3gr.golden";

    TacticalPolicy policy;
    CHECK(policy.load(modelPath), "W3GR file loads: %s", modelPath);
    CHECK(policy.ready(), "policy is ready");
    CHECK(policy.version() == 1, "W3GR version %u", (unsigned)policy.version());
    CHECK(policy.featureLayout() == kGruFeatureLayout, "feature layout %u", (unsigned)policy.featureLayout());
    CHECK(kGruInputs == 64 && kGruWidth == 64 && kGruOutputs == 8, "shape 64/64/8");
    CHECK(kGruWeightBytes + kGruBiasBytes + kGruHeaderSize == 29808u, "file budget %u", (unsigned)(kGruWeightBytes + kGruBiasBytes + kGruHeaderSize));

    // Corrupt one payload byte: the checksum must reject it, never run a half-model.
    {
        std::vector<uint8_t> blob = readAll(modelPath);
        CHECK(blob.size() == 29808u, "model bytes %zu", blob.size());
        if (blob.size() > 128) {
            blob[96 + 100] ^= 0x5A;
            TacticalPolicy bad;
            CHECK(!bad.loadBuffer(blob.data(), blob.size()), "corrupt payload is rejected");
        }
        TacticalPolicy truncated;
        TacticalPolicy wrong;
        std::vector<uint8_t> wrongBlob = blob;
        if (wrongBlob.size() > 16) wrongBlob[16] = 9;   // wrong gate order
        CHECK(!truncated.loadBuffer(blob.data(), blob.size() - 1), "truncated file is rejected");
        CHECK(!wrong.loadBuffer(wrongBlob.data(), wrongBlob.size()), "wrong gate order is rejected");
    }

    // ---- golden parity: every sequence starts from a zero hidden state.
    {
        std::ifstream gf(goldenPath);
        CHECK((bool)gf, "golden file opens: %s", goldenPath);
        std::string line;
        GruState state;
        std::vector<int> features;
        int16_t lastScores[kGruOutputs] = {};
        int vectors = 0, mismatches = 0;
        while (std::getline(gf, line)) {
            if (line.empty() || line[0] == '#') continue;
            const size_t sp = line.find(' ');
            if (sp == std::string::npos) continue;
            const std::string key = line.substr(0, sp);
            const std::string rest = line.substr(sp + 1);
            if (key == "seq") {
                std::memset(&state, 0, sizeof state);
                features.clear();
                continue;
            }
            const std::vector<int> vals = parseInts(rest);
            if (key == "in") {
                CHECK(vals.size() == kGruInputs, "golden input size %zu", vals.size());
                features = vals;
                continue;
            }
            if (key == "h") {
                if (vals.size() != kGruWidth) { ++mismatches; continue; }
                int8_t in[kGruInputs];
                for (int i = 0; i < kGruInputs; ++i) in[i] = (int8_t)(features.empty() ? 0 : features[(size_t)i]);
                policy.forward(in, state, lastScores);
                ++vectors;
                for (int i = 0; i < kGruWidth; ++i)
                    if (state.h[i] != (int16_t)vals[(size_t)i]) { ++mismatches; break; }
                continue;
            }
            if (key == "out") {
                if (vals.size() != kGruOutputs) { ++mismatches; continue; }
                for (int i = 0; i < kGruOutputs; ++i)
                    if (lastScores[i] != (int16_t)vals[(size_t)i]) { ++mismatches; break; }
                continue;
            }
        }
        CHECK(vectors >= 8, "golden vectors exercised: %d", vectors);
        CHECK(mismatches == 0, "C++/Python hidden-state parity: %d mismatches", mismatches);
    }

    // ---- four independent states and explicit resets
    {
        policy.resetStates();
        CHECK(policy.steps(0) == 0 && policy.steps(3) == 0, "states start at step 0");
        int8_t a[kGruInputs], b[kGruInputs];
        for (int i = 0; i < kGruInputs; ++i) { a[i] = (int8_t)((i * 7) % 128); b[i] = (int8_t)((i * 13) % 128); }
        const int act0 = policy.infer(0, a);
        const int act1 = policy.infer(1, b);
        CHECK(act0 >= 0 && act1 >= 0, "both companions produced an action");
        CHECK(policy.steps(0) == 1 && policy.steps(1) == 1 && policy.steps(2) == 0, "steps tracked per companion");
        const int16_t* h0 = policy.hidden(0);
        const int16_t* h1 = policy.hidden(1);
        bool differs = false;
        for (int i = 0; i < kGruWidth; ++i) differs = differs || h0[i] != h1[i];
        CHECK(differs, "hidden states are independent");
        int16_t before[kGruWidth];
        std::memcpy(before, h0, sizeof before);
        policy.infer(1, a);
        CHECK(std::memcmp(before, policy.hidden(0), sizeof before) == 0, "companion 1 cannot mutate companion 0");
        policy.resetState(0);
        CHECK(policy.steps(0) == 0, "single-state reset");
        bool zero = true;
        for (int i = 0; i < kGruWidth; ++i) zero = zero && policy.hidden(0)[i] == 0;
        CHECK(zero, "reset clears the hidden vector");
        policy.resetStates();
        for (int i = 0; i < 4; ++i) CHECK(policy.steps(i) == 0, "reset all (%d)", i);
    }

    // ---- the legacy 24-feature view used by W3NN is the prefix of the 64-feature contract
    {
        TacticalFeatures f;
        for (int i = 0; i < kFeatureCount; ++i) f.set(i, (float)i / (float)kFeatureCount);
        CHECK(f.legacy() == f.v, "legacy view aliases the first bytes");
        CHECK(kLegacyFeatureCount == 24, "legacy W3NN width stays 24");
        CHECK(kFeatureCount == 64, "GRU feature width is 64");
        CHECK(f.v[0] == 0 && f.v[kFeatureCount - 1] > 100, "feature encoding is bounded");
    }

    std::printf("TACTICAL GRU: %d checks, %d failed -> %s\n", g_ok, g_fail, g_fail ? "FAIL" : "PASS");
    return g_fail ? 1 : 0;
}

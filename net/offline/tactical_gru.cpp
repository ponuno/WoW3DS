// tactical_gru.cpp — W3GR v1 loading and the deterministic INT8/Q14 forward pass.
#include "tactical_gru.hpp"

#include <cstdio>
#include <cstring>
#include <vector>

namespace w3n {
namespace offline {

namespace {

constexpr uint32_t kMagic = 0x52473357u;   // 'W','3','G','R' little-endian
constexpr uint16_t kVersion = 1;
constexpr uint32_t kPayloadBytes = kGruWeightBytes + kGruBiasBytes;
constexpr uint32_t kFileBytes = kGruHeaderSize + kPayloadBytes;

TacticalPolicy* g_tactical = nullptr;

uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t rd32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}
int16_t rd16s(const uint8_t* p) { return (int16_t)rd16(p); }

int16_t clampAct(int32_t v) {
    if (v < -16384) return -16384;
    if (v > 16384) return 16384;
    return (int16_t)v;
}

// sum(w_q * x_q14) / 127, with the same symmetric rounding as W3NN.
int32_t dotDiv127(const int8_t* w, const int16_t* x) {
    int32_t acc = 0;
    for (int i = 0; i < kGruWidth; ++i) acc += (int32_t)w[i] * (int32_t)x[i];
    return gruDiv127(acc);
}

// Encoder input is int8 in [0,127]. 16384/16129 = 1.01587, and 130/128 is 1.015625: a single
// shift-add keeps the conversion exact and integer-only.
int32_t inputDotScale(int32_t acc) { return (acc * 130) >> 7; }

}  // namespace

int32_t gruDiv127(int32_t n) {
    return n >= 0 ? (n + 63) / 127 : -((-n + 63) / 127);
}

int16_t gruSigmoid(int32_t q14) {
    if (q14 < -kGruActLimit) q14 = -kGruActLimit;
    if (q14 > kGruActLimit) q14 = kGruActLimit;
    const int idx = (q14 + kGruActLimit) >> kGruActShift;
    return kGruSigmoidLut[idx < 0 ? 0 : (idx >= kGruLutSize ? kGruLutSize - 1 : idx)];
}

int16_t gruTanh(int32_t q14) {
    if (q14 < -kGruActLimit) q14 = -kGruActLimit;
    if (q14 > kGruActLimit) q14 = kGruActLimit;
    const int idx = (q14 + kGruActLimit) >> kGruActShift;
    return kGruTanhLut[idx < 0 ? 0 : (idx >= kGruLutSize ? kGruLutSize - 1 : idx)];
}

uint32_t gruChecksum(const uint8_t* data, size_t size) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < size; ++i) {
        h ^= data[i];
        h *= 16777619u;
    }
    return h;
}

void TacticalPolicy::clear() {
    std::memset(encW_, 0, sizeof encW_);
    std::memset(encB_, 0, sizeof encB_);
    std::memset(wx_, 0, sizeof wx_);
    std::memset(wh_, 0, sizeof wh_);
    std::memset(gb_, 0, sizeof gb_);
    std::memset(outW_, 0, sizeof outW_);
    std::memset(outB_, 0, sizeof outB_);
    for (GruState& s : states_) {
        std::memset(s.h, 0, sizeof s.h);
        s.steps = 0;
    }
    ready_ = false;
    version_ = 0;
    featureLayout_ = 0;
    checksum_ = trainSamples_ = 0;
    inferences_ = resets_ = 0;
}

bool TacticalPolicy::load(const char* path) {
    clear();
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return false; }
    const long len = ftell(f);
    if (len != (long)kFileBytes) { fclose(f); return false; }
    // Load-time heap buffer only; inference never allocates. The 3DS main-thread stack is small,
    // so the ~30 KB model must not live in a local array.
    std::vector<uint8_t> buf((size_t)len);
    rewind(f);
    const size_t got = fread(buf.data(), 1, buf.size(), f);
    fclose(f);
    if (got != buf.size()) return false;
    return loadBuffer(buf.data(), buf.size());
}

bool TacticalPolicy::loadBuffer(const uint8_t* data, size_t size) {
    clear();
    if (!data || size != kFileBytes) return false;
    if (rd32(data) != kMagic) return false;
    if (rd16(data + 4) != kVersion) return false;
    if (rd16(data + 6) != kGruHeaderSize) return false;
    if (rd16(data + 8) != kGruInputs || rd16(data + 10) != kGruWidth ||
        rd16(data + 12) != kGruOutputs)
        return false;
    const uint16_t layout = rd16(data + 14);
    if (layout != kGruFeatureLayout) return false;
    if (data[16] != 0 || data[17] != 14) return false;   // z,r,n gate order; Q14 activations
    if (rd32(data + 20) != kGruWeightBytes || rd32(data + 24) != kGruBiasBytes) return false;
    encShift_ = data[48];
    gShift_[0] = data[49];
    gShift_[1] = data[50];
    gShift_[2] = data[51];
    outShift_ = data[52];
    if (encShift_ > 8 || outShift_ > 8 || gShift_[0] > 8 || gShift_[1] > 8 || gShift_[2] > 8)
        return false;
    const uint32_t want = rd32(data + 28);
    if (gruChecksum(data + kGruHeaderSize, kPayloadBytes) != want) return false;

    const uint8_t* p = data + kGruHeaderSize;
    size_t at = 0;
    for (int h = 0; h < kGruWidth; ++h)
        for (int i = 0; i < kGruInputs; ++i) encW_[h][i] = (int8_t)p[at++];
    for (int h = 0; h < kGruWidth; ++h) { encB_[h] = rd16s(p + at); at += 2; }
    for (int g = 0; g < 3; ++g)
        for (int h = 0; h < kGruWidth; ++h)
            for (int i = 0; i < kGruWidth; ++i) wx_[g][h][i] = (int8_t)p[at++];
    for (int g = 0; g < 3; ++g)
        for (int h = 0; h < kGruWidth; ++h)
            for (int i = 0; i < kGruWidth; ++i) wh_[g][h][i] = (int8_t)p[at++];
    for (int g = 0; g < 3; ++g)
        for (int h = 0; h < kGruWidth; ++h) { gb_[g][h] = rd16s(p + at); at += 2; }
    for (int o = 0; o < kGruOutputs; ++o)
        for (int h = 0; h < kGruWidth; ++h) outW_[o][h] = (int8_t)p[at++];
    for (int o = 0; o < kGruOutputs; ++o) { outB_[o] = rd16s(p + at); at += 2; }
    if (at != kPayloadBytes) return false;

    version_ = kVersion;
    featureLayout_ = layout;
    checksum_ = want;
    trainSamples_ = rd32(data + 32);
    ready_ = true;
    return true;
}

void TacticalPolicy::resetState(int companion) {
    if (companion < 0 || companion >= 4) return;
    std::memset(states_[companion].h, 0, sizeof states_[companion].h);
    states_[companion].steps = 0;
    ++resets_;
}

void TacticalPolicy::resetStates() {
    for (int i = 0; i < 4; ++i) resetState(i);
}

uint16_t TacticalPolicy::steps(int companion) const {
    return (companion >= 0 && companion < 4) ? states_[companion].steps : 0;
}

const int16_t* TacticalPolicy::hidden(int companion) const {
    return (companion >= 0 && companion < 4) ? states_[companion].h : nullptr;
}

void TacticalPolicy::forward(const int8_t in[kGruInputs], GruState& state,
                             int16_t scores[kGruOutputs]) const {
    if (!ready_ || !in) return;
    // Encoder: Dense 64 -> 64, ReLU.
    int16_t e[kGruWidth];
    for (int h = 0; h < kGruWidth; ++h) {
        int32_t acc = 0;
        for (int i = 0; i < kGruInputs; ++i) acc += (int32_t)in[i] * (int32_t)encW_[h][i];
        int32_t v = (inputDotScale(acc) >> encShift_) + (int32_t)encB_[h];
        if (v < 0) v = 0;
        e[h] = clampAct(v);
    }

    // GRU cell, gate order z, r, n.
    int16_t z[kGruWidth], r[kGruWidth], rh[kGruWidth];
    for (int j = 0; j < kGruWidth; ++j) {
        const int32_t pz = (dotDiv127(wx_[0][j], e) >> gShift_[0]) +
                           (dotDiv127(wh_[0][j], state.h) >> gShift_[0]) + gb_[0][j];
        const int32_t pr = (dotDiv127(wx_[1][j], e) >> gShift_[1]) +
                           (dotDiv127(wh_[1][j], state.h) >> gShift_[1]) + gb_[1][j];
        z[j] = gruSigmoid(pz);
        r[j] = gruSigmoid(pr);
        rh[j] = (int16_t)(((int32_t)r[j] * (int32_t)state.h[j]) >> 14);
    }
    for (int j = 0; j < kGruWidth; ++j) {
        const int32_t pn = (dotDiv127(wx_[2][j], e) >> gShift_[2]) +
                           (dotDiv127(wh_[2][j], rh) >> gShift_[2]) + gb_[2][j];
        const int32_t n = gruTanh(pn);
        const int32_t h = state.h[j];
        int32_t next = h + (((int32_t)z[j] * (n - h)) >> 14);
        if (next < -16384) next = -16384;
        if (next > 16384) next = 16384;
        state.h[j] = (int16_t)next;
    }
    if (state.steps < 0xFFFF) ++state.steps;

    if (scores) {
        for (int o = 0; o < kGruOutputs; ++o) {
            int32_t acc = 0;
            for (int h = 0; h < kGruWidth; ++h) acc += (int32_t)outW_[o][h] * (int32_t)state.h[h];
            int32_t s = (gruDiv127(acc) >> outShift_) + (int32_t)outB_[o];
            if (s < -32767) s = -32767;
            if (s > 32767) s = 32767;
            scores[o] = (int16_t)s;
        }
    }
}

int TacticalPolicy::infer(int companion, const int8_t in[kGruInputs], int16_t scores[kGruOutputs],
                          int32_t* margin) {
    if (!ready_ || !in || companion < 0 || companion >= 4) return -1;
    GruState& st = states_[companion];
    // A chain that grows forever both drifts and costs memory in the save-free model: cap it.
    if (st.steps >= kGruMaxSteps) {
        std::memset(st.h, 0, sizeof st.h);
        st.steps = 0;
        ++resets_;
    }
    int16_t local[kGruOutputs];
    int16_t* s = scores ? scores : local;
    forward(in, st, s);
    int best = 0;
    int second = -1;
    for (int i = 1; i < kGruOutputs; ++i) {
        if (s[i] > s[best]) {
            second = best;
            best = i;
        } else if (second < 0 || s[i] > s[second]) {
            second = i;
        }
    }
    ++inferences_;
    if (margin) *margin = second >= 0 ? (int32_t)s[best] - (int32_t)s[second] : 0;
    return best;
}

TacticalPolicy* tacticalPolicy() { return g_tactical; }
void setTacticalPolicy(TacticalPolicy* p) { g_tactical = p; }

}  // namespace offline
}  // namespace w3n

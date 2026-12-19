// brandon_slm.cpp вЂ” W3SLM v1 loader, SentencePiece BPE and incremental INT8 inference.
#include "brandon_slm.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace w3n {
namespace offline {

namespace {

constexpr uint32_t kMagic = 0x4D4C5333u;   // '3SLM' little-endian
constexpr uint16_t kVersion = 1;
void (*g_trace)(const char*) = nullptr;
void trace(const char* msg) { if (g_trace) g_trace(msg); }

uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t rd32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
uint32_t fnv(const uint8_t* p, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 16777619u; }
    return h;
}
size_t align4(size_t v) { return (v + 3u) & ~(size_t)3u; }

float silu(float x) { return x / (1.0f + std::exp(-x)); }

bool isSpaceByte(unsigned char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; }

// Split UTF-8 into codepoint-sized strings.
void splitUtf8(const std::string& s, std::vector<std::string>* out) {
    out->clear();
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = (unsigned char)s[i];
        size_t n = 1;
        if ((c & 0xE0) == 0xC0) n = 2;
        else if ((c & 0xF0) == 0xE0) n = 3;
        else if ((c & 0xF8) == 0xF0) n = 4;
        if (i + n > s.size()) n = 1;
        out->push_back(s.substr(i, n));
        i += n;
    }
}

std::string normalizePieceText(const std::string& text) {
    std::string out;
    out.reserve(text.size() + 4);
    // SentencePiece's normalizer inserts a word marker at the beginning and turns whitespace into
    // word markers. Trailing whitespace is dropped (sp.encode("<|im_end|>\n") == [marker, im_end]).
    static const char kMarker[] = "\xE2\x96\x81";   // U+2581
    size_t end = text.size();
    while (end > 0 && isSpaceByte((unsigned char)text[end - 1])) --end;
    out += kMarker;
    bool lastSpace = true;   // avoid duplicate leading markers
    for (size_t i = 0; i < end; ++i) {
        const unsigned char c = (unsigned char)text[i];
        if (isSpaceByte(c)) {
            if (!lastSpace) { out += kMarker; lastSpace = true; }
        } else {
            out.push_back((char)c);
            lastSpace = false;
        }
    }
    return out;
}

}  // namespace

bool BrandonSLM::load(const char* path, std::string* err) {
    clear();
    trace("load: start");
    FILE* f = std::fopen(path, "rb");
    if (!f) { lastError_ = "cannot open model"; if (err) *err = lastError_; return false; }
    trace("load: file open");
    std::fseek(f, 0, SEEK_END);
    const long len = std::ftell(f);
    if (len < 64 || len > 64 * 1024 * 1024) {
        std::fclose(f);
        lastError_ = "model size invalid";
        if (err) *err = lastError_;
        return false;
    }
    blob_.resize((size_t)len);
    std::rewind(f);
    const size_t got = std::fread(blob_.data(), 1, blob_.size(), f);
    std::fclose(f);
    if (got != blob_.size()) { lastError_ = "short read"; if (err) *err = lastError_; return false; }
    checksum_ = fnv(blob_.data(), blob_.size());
    trace("load: file read");

    const uint8_t* p = blob_.data();
    if (rd32(p) != kMagic || rd16(p + 4) != kVersion || rd16(p + 6) != 1) {
        lastError_ = "not a W3SLM v1 model";
        if (err) *err = lastError_;
        return false;
    }
    dim_ = rd16(p + 8);
    layers_ = rd16(p + 10);
    unique_ = rd16(p + 12);
    heads_ = rd16(p + 14);
    kvHeads_ = rd16(p + 16);
    vocab_ = rd16(p + 18);
    hidden_ = rd16(p + 20);
    maxSeq_ = rd16(p + 22);
    registers_ = rd16(p + 24);
    headDim_ = rd16(p + 26);
    const uint32_t promptCount = rd32(p + 28);
    const uint32_t goldenCount = rd32(p + 32);
    if (dim_ != 256 || layers_ != 24 || unique_ != 12 || heads_ != 8 || kvHeads_ != 2 ||
        vocab_ != 8192 || hidden_ != 720 || maxSeq_ != 512 || registers_ != 4 || headDim_ != 32) {
        lastError_ = "unsupported model shape";
        if (err) *err = lastError_;
        return false;
    }
    // Bound the KV cache for the console; chat prompts are far below 192 tokens.
    if (maxSeq_ > 192) maxSeq_ = 192;
    size_t at = 36;
    samplePrompt_.resize(promptCount);
    for (uint32_t i = 0; i < promptCount; ++i) { samplePrompt_[i] = rd16(p + at); at += 2; }
    sampleGolden_.resize(goldenCount);
    for (uint32_t i = 0; i < goldenCount; ++i) { sampleGolden_[i] = rd16(p + at); at += 2; }
    const uint32_t vocabCount = rd32(p + at); at += 4;
    if (vocabCount != (uint32_t)vocab_) { lastError_ = "vocab count mismatch"; if (err) *err = lastError_; return false; }
    pieces_.resize(vocab_);
    pieceIds_.clear();
    pieceIds_.reserve(vocab_ * 2);
    for (int i = 0; i < vocab_; ++i) {
        const uint16_t n = rd16(p + at); at += 2;
        if (at + n > blob_.size()) { lastError_ = "vocab overrun"; if (err) *err = lastError_; return false; }
        pieces_[i].assign((const char*)p + at, n);
        at += n;
        pieceIds_[pieces_[i]] = i;
    }
    scores_.resize(vocab_);
    for (int i = 0; i < vocab_; ++i) {
        std::memcpy(&scores_[i], p + at, 4);
        at += 4;
    }
    at = align4(at);
    imStart_ = pieceIds_.count("<|im_start|>") ? pieceIds_["<|im_start|>"] : -1;
    imEnd_ = pieceIds_.count("<|im_end|>") ? pieceIds_["<|im_end|>"] : -1;
    eos_ = pieceIds_.count("<|eos|>") ? pieceIds_["<|eos|>"] : -1;
    pad_ = pieceIds_.count("<|pad|>") ? pieceIds_["<|pad|>"] : 0;
    trace("load: vocab");

    tokEmb_ = (const int8_t*)(p + at);
    at += (size_t)vocab_ * dim_;
    at = align4(at);
    tokScale_ = (const float*)(p + at);
    at += (size_t)vocab_ * 4;
    at = align4(at);
    trace("load: embeddings");

    for (int b = 0; b < unique_; ++b) {
        Block& blk = blocks_[b];
        blk.attnNorm = (const float*)(p + at); at += (size_t)dim_ * 4;
        QuantMat* mats[4] = {&blk.wq, &blk.wk, &blk.wv, &blk.wo};
        const int rows[4] = {dim_, kvHeads_ * headDim_, kvHeads_ * headDim_, dim_};
        for (int m = 0; m < 4; ++m) {
            QuantMat& qm = *mats[m];
            qm.rows = rows[m];
            qm.cols = dim_;
            qm.w = (const int8_t*)(p + at);
            at += (size_t)qm.rows * qm.cols;
            at = align4(at);
            qm.scale = (const float*)(p + at);
            at += (size_t)qm.rows * 4;
            at = align4(at);
        }
        blk.ffnNorm = (const float*)(p + at); at += (size_t)dim_ * 4;
        QuantMat* fm[3] = {&blk.w1, &blk.w2, &blk.w3};
        const int frows[3] = {hidden_, dim_, hidden_};
        const int fcols[3] = {dim_, hidden_, dim_};
        for (int m = 0; m < 3; ++m) {
            QuantMat& qm = *fm[m];
            qm.rows = frows[m];
            qm.cols = fcols[m];
            qm.w = (const int8_t*)(p + at);
            at += (size_t)qm.rows * qm.cols;
            at = align4(at);
            qm.scale = (const float*)(p + at);
            at += (size_t)qm.rows * 4;
            at = align4(at);
        }
    }
    finalNorm_ = (const float*)(p + at); at += (size_t)dim_ * 4;
    dwa_ = (const float*)(p + at); at += (size_t)layers_ * (layers_ + 1) * 4;
    registerTokens_ = (const float*)(p + at); at += (size_t)registers_ * dim_ * 4;
    if (at > blob_.size()) {
        std::printf("W3SLM overrun: at %zu size %zu\n", at, blob_.size());
        lastError_ = "weight overrun";
        if (err) *err = lastError_;
        return false;
    }

    trace("load: weights");
    x_.assign(dim_, 0.0f);
    normed_.assign(dim_, 0.0f);
    q_.assign(dim_, 0.0f);
    k_.assign(kvHeads_ * headDim_, 0.0f);
    v_.assign(kvHeads_ * headDim_, 0.0f);
    attnOut_.assign(dim_, 0.0f);
    concat_.assign(dim_, 0.0f);
    ffnA_.assign(hidden_, 0.0f);
    ffnB_.assign(hidden_, 0.0f);
    allH_.assign((size_t)(layers_ + 1) * dim_, 0.0f);
    vFirst_.assign(kvHeads_ * headDim_, 0.0f);
    logits_.assign(vocab_, 0.0f);
    kCache_.assign((size_t)layers_ * maxSeq_ * kvHeads_ * headDim_, 0.0f);
    vCache_.assign((size_t)layers_ * maxSeq_ * kvHeads_ * headDim_, 0.0f);
    attnScores_.assign(maxSeq_, 0.0f);
    qx_.assign(hidden_, 0);
    trace("load: scratch");

    ropeCos_.assign((size_t)maxSeq_ * (headDim_ / 2), 0.0f);
    ropeSin_.assign((size_t)maxSeq_ * (headDim_ / 2), 0.0f);
    for (int pos = 0; pos < maxSeq_; ++pos) {
        for (int i = 0; i < headDim_ / 2; ++i) {
            const float freq = 1.0f / std::pow(10000.0f, (float)(2 * i) / (float)headDim_);
            const float angle = (float)pos * freq;
            ropeCos_[(size_t)pos * (headDim_ / 2) + i] = std::cos(angle);
            ropeSin_[(size_t)pos * (headDim_ / 2) + i] = std::sin(angle);
        }
    }
    ready_ = true;
    trace("load: ready");
    return true;
}

void BrandonSLM::setTrace(void (*fn)(const char*)) { g_trace = fn; }

void BrandonSLM::matvec(const QuantMat& m, const float* x, float* y) const {
    float xmax = 0.0f;
    for (int i = 0; i < m.cols; ++i) xmax = std::max(xmax, std::fabs(x[i]));
    if (xmax < 1e-8f) {
        std::memset(y, 0, sizeof(float) * (size_t)m.rows);
        return;
    }
    const float xs = xmax / 127.0f;
    int8_t* qx = qx_.data();
    const float inv = 1.0f / xs;
    for (int i = 0; i < m.cols; ++i) {
        float v = x[i] * inv;
        int q = (int)(v >= 0.0f ? v + 0.5f : v - 0.5f);
        if (q < -127) q = -127;
        if (q > 127) q = 127;
        qx[i] = (int8_t)q;
    }
    for (int r = 0; r < m.rows; ++r) {
        const int8_t* row = m.w + (size_t)r * m.cols;
        int32_t a0 = 0, a1 = 0, a2 = 0, a3 = 0;
        int i = 0;
        for (; i + 3 < m.cols; i += 4) {
            a0 += (int32_t)row[i] * qx[i];
            a1 += (int32_t)row[i + 1] * qx[i + 1];
            a2 += (int32_t)row[i + 2] * qx[i + 2];
            a3 += (int32_t)row[i + 3] * qx[i + 3];
        }
        for (; i < m.cols; ++i) a0 += (int32_t)row[i] * qx[i];
        y[r] = (float)(a0 + a1 + a2 + a3) * m.scale[r] * xs;
    }
}

void BrandonSLM::rmsnorm(const float* x, const float* weight, float* y) const {
    float ss = 0.0f;
    for (int i = 0; i < dim_; ++i) ss += x[i] * x[i];
    const float r = 1.0f / std::sqrt(ss / (float)dim_ + 1e-5f);
    for (int i = 0; i < dim_; ++i) y[i] = x[i] * r * weight[i];
}

void BrandonSLM::rope(float* vec, int heads, int pos) const {
    const float* cs = ropeCos_.data() + (size_t)pos * (headDim_ / 2);
    const float* sn = ropeSin_.data() + (size_t)pos * (headDim_ / 2);
    for (int h = 0; h < heads; ++h) {
        float* base = vec + (size_t)h * headDim_;
        for (int i = 0; i < headDim_ / 2; ++i) {
            const float x0 = base[2 * i], x1 = base[2 * i + 1];
            base[2 * i] = x0 * cs[i] - x1 * sn[i];
            base[2 * i + 1] = x0 * sn[i] + x1 * cs[i];
        }
    }
}

void BrandonSLM::attention(int layer, const float* q, const float* k, const float* v, float* out) {
    (void)k; (void)v;
    const float scale = 1.0f / std::sqrt((float)headDim_);
    const int rep = heads_ / kvHeads_;
    const size_t layerBase = (size_t)layer * maxSeq_ * kvHeads_ * headDim_;
    for (int h = 0; h < heads_; ++h) {
        const int kh = h / rep;
        const float* qh = q + (size_t)h * headDim_;
        float maxScore = -1e30f;
        for (int t = 0; t <= pos_; ++t) {
            const float* kt = kCache_.data() + layerBase + ((size_t)t * kvHeads_ + kh) * headDim_;
            float s = 0.0f;
            for (int d = 0; d < headDim_; ++d) s += qh[d] * kt[d];
            s *= scale;
            attnScores_[t] = s;
            if (s > maxScore) maxScore = s;
        }
        float sum = 0.0f;
        for (int t = 0; t <= pos_; ++t) {
            const float e = std::exp(attnScores_[t] - maxScore);
            attnScores_[t] = e;
            sum += e;
        }
        const float inv = sum > 0.0f ? 1.0f / sum : 0.0f;
        float* oh = out + (size_t)h * headDim_;
        for (int d = 0; d < headDim_; ++d) oh[d] = 0.0f;
        for (int t = 0; t <= pos_; ++t) {
            const float w = attnScores_[t] * inv;
            const float* vt = vCache_.data() + layerBase + ((size_t)t * kvHeads_ + kh) * headDim_;
            for (int d = 0; d < headDim_; ++d) oh[d] += w * vt[d];
        }
    }
}

bool BrandonSLM::evalToken(uint16_t token, bool wantLogits, int registerIndex) {
    if (pos_ >= maxSeq_) return false;
    if (registerIndex >= 0) {
        std::memcpy(x_.data(), registerTokens_ + (size_t)registerIndex * dim_, sizeof(float) * dim_);
    } else {
        if ((int)token >= vocab_) return false;
        const int8_t* row = tokEmb_ + (size_t)token * dim_;
        const float sc = tokScale_[token];
        for (int i = 0; i < dim_; ++i) x_[i] = (float)row[i] * sc;
    }
    std::memcpy(allH_.data(), x_.data(), sizeof(float) * dim_);

    for (int layer = 0; layer < layers_; ++layer) {
        const Block& b = blocks_[layer / 2];
        rmsnorm(x_.data(), b.attnNorm, normed_.data());
        matvec(b.wq, normed_.data(), q_.data());
        matvec(b.wk, normed_.data(), k_.data());
        matvec(b.wv, normed_.data(), v_.data());
        if (layer == 0) {
            std::memcpy(vFirst_.data(), v_.data(), sizeof(float) * (size_t)(kvHeads_ * headDim_));
        } else {
            for (int i = 0; i < kvHeads_ * headDim_; ++i) v_[i] += vFirst_[i];
        }
        rope(q_.data(), heads_, pos_);
        rope(k_.data(), kvHeads_, pos_);
        const size_t layerBase = (size_t)layer * maxSeq_ * kvHeads_ * headDim_;
        float* kc = kCache_.data() + layerBase + (size_t)pos_ * kvHeads_ * headDim_;
        float* vc = vCache_.data() + layerBase + (size_t)pos_ * kvHeads_ * headDim_;
        std::memcpy(kc, k_.data(), sizeof(float) * (size_t)(kvHeads_ * headDim_));
        std::memcpy(vc, v_.data(), sizeof(float) * (size_t)(kvHeads_ * headDim_));
        attention(layer, q_.data(), k_.data(), v_.data(), concat_.data());
        matvec(b.wo, concat_.data(), attnOut_.data());
        for (int i = 0; i < dim_; ++i) x_[i] += attnOut_[i];

        rmsnorm(x_.data(), b.ffnNorm, normed_.data());
        matvec(b.w1, normed_.data(), ffnA_.data());
        matvec(b.w3, normed_.data(), ffnB_.data());
        for (int i = 0; i < hidden_; ++i) ffnA_[i] = silu(ffnA_[i]) * ffnB_[i];
        matvec(b.w2, ffnA_.data(), attnOut_.data());
        for (int i = 0; i < dim_; ++i) x_[i] += attnOut_[i];

        std::memcpy(allH_.data() + (size_t)(layer + 1) * dim_, x_.data(), sizeof(float) * dim_);
        const float* wrow = dwa_ + (size_t)layer * (layers_ + 1);
        for (int d = 0; d < dim_; ++d) {
            float sum = 0.0f;
            for (int j = 0; j <= layer + 1; ++j) sum += wrow[j] * allH_[(size_t)j * dim_ + d];
            x_[d] = sum;
        }
    }

    if (wantLogits) {
        rmsnorm(x_.data(), finalNorm_, normed_.data());
        QuantMat out;
        out.w = tokEmb_;
        out.scale = tokScale_;
        out.rows = vocab_;
        out.cols = dim_;
        matvec(out, normed_.data(), logits_.data());
    }
    ++pos_;
    return true;
}

void BrandonSLM::clear() {
    blob_.clear();
    blob_.shrink_to_fit();
    pieces_.clear();
    scores_.clear();
    pieceIds_.clear();
    x_.clear(); normed_.clear(); q_.clear(); k_.clear(); v_.clear(); attnOut_.clear(); concat_.clear();
    ffnA_.clear(); ffnB_.clear(); allH_.clear(); vFirst_.clear(); logits_.clear();
    kCache_.clear(); vCache_.clear(); ropeCos_.clear(); ropeSin_.clear(); attnScores_.clear();
    qx_.clear();
    prompt_.clear(); generated_.clear(); text_.clear();
    samplePrompt_.clear(); sampleGolden_.clear();
    tokEmb_ = nullptr; tokScale_ = nullptr; finalNorm_ = nullptr; dwa_ = nullptr;
    registerTokens_ = nullptr;
    for (Block& b : blocks_) b = Block();
    ready_ = false;
    checksum_ = 0;
    pos_ = 0;
    prefillAt_ = 0;
    state_ = Idle;
    lastError_.clear();
}

void BrandonSLM::resetState() {    pos_ = 0;
    prefillAt_ = 0;
    generated_.clear();
    text_.clear();
    state_ = Idle;
    lastTokenMicros_ = 0;
    totalTokenMicros_ = 0;
    totalTokens_ = 0;
    prefillUs_ = generateUs_ = 0;
    generateSteps_ = 0;
    prefix_.clear();
    prefixLen_ = 0;
    prefixValid_ = false;
    lastCacheHit_ = false;
    std::fill(kCache_.begin(), kCache_.end(), 0.0f);
    std::fill(vCache_.begin(), vCache_.end(), 0.0f);
}

void BrandonSLM::begin(const std::vector<uint16_t>& prompt, int maxNewTokens, float temperature,
                       int topK) {
    resetState();
    if (!ready_ || prompt.empty()) return;
    prompt_ = prompt;
    if ((int)prompt_.size() + registers_ >= maxSeq_) {
        const int keep = maxSeq_ - registers_ - 2;
        prompt_.erase(prompt_.begin(), prompt_.begin() + (prompt_.size() - (size_t)keep));
    }
    maxNew_ = std::max(1, std::min(maxNewTokens, maxSeq_ - registers_ - (int)prompt_.size() - 2));
    temperature_ = temperature;
    topK_ = topK;
    state_ = Prefill;
}

void BrandonSLM::beginCached(const std::vector<uint16_t>& prefix,
                             const std::vector<uint16_t>& suffix, int maxNewTokens,
                             float temperature, int topK) {
    if (!ready_ || prefix.empty() || suffix.empty()) return;
    lastCacheHit_ = prefixValid_ && prefix_ == prefix;
    uint64_t prefixUs = 0;
    if (!lastCacheHit_) {
        const auto t0 = std::chrono::steady_clock::now();
        // Full reset only when the persona/system prefix changes (first message or another
        // companion). The prefix prefill runs on the caller's worker thread, not on the main loop.
        resetState();
        for (int r = 0; r < registers_; ++r) evalToken(0, false, r);
        for (uint16_t t : prefix) evalToken(t, false);
        prefixUs = (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(
                       std::chrono::steady_clock::now() - t0).count();
        prefix_ = prefix;
        prefixLen_ = pos_;
        prefixValid_ = true;
    } else {
        // Reuse the cached prefix KV; discard the previous turn's suffix by moving the cursor back.
        pos_ = prefixLen_;
    }
    prompt_ = suffix;
    generated_.clear();
    text_.clear();
    prefillAt_ = (size_t)registers_;   // suffix starts after the cached prefix
    const int room = maxSeq_ - prefixLen_ - (int)prompt_.size() - 2;
    maxNew_ = std::max(1, std::min(maxNewTokens, room));
    temperature_ = temperature;
    topK_ = topK;
    state_ = Prefill;
    // Per-reply statistics. Prefix work is counted only on a cache miss; the previous reply's
    // suffix/generation must never leak into the next measurement.
    prefillUs_ = prefixUs;
    generateUs_ = 0;
    generateSteps_ = 0;
    totalTokenMicros_ = 0;
    totalTokens_ = 0;
    lastTokenMicros_ = 0;
}

int BrandonSLM::sample() {
    if (logits_.empty()) return eos_;
    if (temperature_ <= 0.0f) {
        int best = 0;
        for (int i = 1; i < vocab_; ++i) if (logits_[i] > logits_[best]) best = i;
        return best;
    }
    // Repetition penalty on the last 24 generated tokens.
    for (size_t k = generated_.size() > 24 ? generated_.size() - 24 : 0; k < generated_.size(); ++k) {
        const int id = generated_[k];
        if (id >= 0 && id < vocab_) logits_[id] = logits_[id] > 0 ? logits_[id] / 1.15f : logits_[id] * 1.15f;
    }
    float maxv = -1e30f;
    for (int i = 0; i < vocab_; ++i) maxv = std::max(maxv, logits_[i]);
    float sum = 0.0f;
    for (int i = 0; i < vocab_; ++i) {
        logits_[i] = std::exp((logits_[i] - maxv) / std::max(0.01f, temperature_));
        sum += logits_[i];
    }
    if (!(sum > 0.0f)) return eos_;
    rng_ = rng_ * 1664525u + 1013904223u;
    float r = (float)((rng_ >> 8) & 0xFFFFFF) / (float)0x1000000 * sum;
    for (int i = 0; i < vocab_; ++i) {
        r -= logits_[i];
        if (r <= 0.0f) return i;
    }
    return vocab_ - 1;
}

bool BrandonSLM::step() {
    if (!ready_ || state_ == Idle || state_ == Done) return false;
    const State startedIn = state_;
    const auto t0 = std::chrono::steady_clock::now();
    bool more = false;
    if (state_ == Prefill) {
        if (pos_ < registers_) {
            more = evalToken(0, false, pos_);
            ++prefillAt_;
        } else {
            const size_t promptAt = prefillAt_ - (size_t)registers_;
            if (promptAt >= prompt_.size()) { state_ = Generate; return true; }
            const bool last = promptAt + 1 == prompt_.size();
            more = evalToken(prompt_[promptAt], last);
            ++prefillAt_;
            if (last) state_ = Generate;
        }
        if (!more) { state_ = Done; return false; }
    } else if (state_ == Generate) {
        const int tok = sample();
        if (tok < 0) { state_ = Done; return false; }
        if (tok == imEnd_ || tok == eos_) { state_ = Done; return false; }
        generated_.push_back((uint16_t)tok);
        if (tok < (int)pieces_.size()) {
            std::string piece = pieces_[tok];
            for (size_t i = 0; i + 2 < piece.size();) {
                if ((unsigned char)piece[i] == 0xE2 && (unsigned char)piece[i + 1] == 0x96 &&
                    (unsigned char)piece[i + 2] == 0x81) {
                    piece.replace(i, 3, " ");
                } else {
                    ++i;
                }
            }
            if (!(text_.empty() && !piece.empty() && piece[0] == ' ')) text_ += piece;
        }
        if ((int)generated_.size() >= maxNew_ || pos_ >= maxSeq_) { state_ = Done; return false; }
        if (!text_.empty() && (text_.back() == '.' || text_.back() == '!' || text_.back() == '?') &&
            (int)generated_.size() >= 5) {
            state_ = Done;
            return false;
        }
        // Evaluate the emitted token to prepare the next distribution.
        more = evalToken((uint16_t)tok, true);
        if (!more) state_ = Done;
    }
    const auto t1 = std::chrono::steady_clock::now();
    lastTokenMicros_ = (uint32_t)std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();
    totalTokenMicros_ += lastTokenMicros_;
    ++totalTokens_;
    if (startedIn == Prefill) prefillUs_ += lastTokenMicros_;
    else if (startedIn == Generate) {
        generateUs_ += lastTokenMicros_;
        ++generateSteps_;
    }
    return state_ != Done && state_ != Idle;
}

float BrandonSLM::tokensPerSecond() const {
    if (!totalTokenMicros_ || !totalTokens_) return 0.0f;
    return (float)totalTokens_ * 1e6f / (float)totalTokenMicros_;
}

bool BrandonSLM::generate(const std::vector<uint16_t>& prompt, int maxNewTokens, std::string* out) {
    begin(prompt, maxNewTokens, 0.0f, 40);
    while (busy()) step();
    if (out) *out = text_;
    return !text_.empty();
}

bool BrandonSLM::tokenize(const std::string& text, std::vector<uint16_t>* out) const {
    if (!out) return false;
    out->clear();
    const std::string norm = normalizePieceText(text);
    // Split into symbols, protecting ChatML special pieces.
    std::vector<std::string> syms;
    static const char* kSpecial[] = {"<|im_start|>", "<|im_end|>", "<|eos|>", "<|bos|>",
                                     "<|pad|>", "<|unk|>", "<|system|>", "<|user|>",
                                     "<|assistant|>"};
    size_t at = 0;
    while (at < norm.size()) {
        int special = -1;
        size_t specialLen = 0;
        for (const char* sp : kSpecial) {
            const size_t n = std::strlen(sp);
            if (norm.compare(at, n, sp) == 0) { special = 1; specialLen = n; break; }
        }
        if (special > 0) {
            syms.push_back(norm.substr(at, specialLen));
            at += specialLen;
            continue;
        }
        // one UTF-8 codepoint
        const unsigned char c = (unsigned char)norm[at];
        size_t n = 1;
        if ((c & 0xE0) == 0xC0) n = 2;
        else if ((c & 0xF0) == 0xE0) n = 3;
        else if ((c & 0xF8) == 0xF0) n = 4;
        if (at + n > norm.size()) n = 1;
        syms.push_back(norm.substr(at, n));
        at += n;
    }
    // BPE merges: highest-scoring adjacent piece, leftmost on ties. Special symbols never merge.
    auto isSpecial = [](const std::string& s) {
        return s.size() > 4 && s[0] == '<' && s[1] == '|';
    };
    while (syms.size() > 1) {
        int best = -1;
        int bestId = -1;
        float bestScore = -1e30f;
        for (size_t i = 0; i + 1 < syms.size(); ++i) {
            if (isSpecial(syms[i]) || isSpecial(syms[i + 1])) continue;
            const std::string merged = syms[i] + syms[i + 1];
            auto it = pieceIds_.find(merged);
            if (it == pieceIds_.end()) continue;
            const float sc = scores_[it->second];
            if (sc > bestScore) { bestScore = sc; best = (int)i; bestId = it->second; }
        }
        if (best < 0) break;
        syms[best] = pieces_[bestId];
        syms.erase(syms.begin() + best + 1);
    }
    for (const std::string& s : syms) {
        auto it = pieceIds_.find(s);
        if (it != pieceIds_.end()) out->push_back((uint16_t)it->second);
        else if (s.size() == 1) {
            auto unk = pieceIds_.find("<|unk|>");
            out->push_back((uint16_t)(unk != pieceIds_.end() ? unk->second : 1));
        }
    }
    return true;
}

std::string BrandonSLM::decode(const std::vector<uint16_t>& ids) const {
    std::string out;
    for (uint16_t id : ids) {
        if (id >= pieces_.size()) continue;
        if ((int)id == imStart_ || (int)id == imEnd_ || (int)id == eos_ || (int)id == pad_) continue;
        std::string p = pieces_[id];
        for (size_t i = 0; i + 2 < p.size();) {
            if ((unsigned char)p[i] == 0xE2 && (unsigned char)p[i + 1] == 0x96 &&
                (unsigned char)p[i + 2] == 0x81) {
                p.replace(i, 3, " ");
            } else {
                ++i;
            }
        }
        out += p;
    }
    if (!out.empty() && out[0] == ' ') out.erase(out.begin());
    return out;
}

void BrandonSLM::buildChatPrefix(const std::string& system, std::vector<uint16_t>* out) const {
    if (!out) return;
    out->clear();
    std::vector<uint16_t> seg;
    auto append = [&](const std::string& text) {
        tokenize(text, &seg);
        out->insert(out->end(), seg.begin(), seg.end());
    };
    append("<|im_start|>system\n");
    append(system);
    append("<|im_end|>\n");
    append("<|im_start|>user\n");
}

void BrandonSLM::buildChatSuffix(const std::string& user, std::vector<uint16_t>* out) const {
    if (!out) return;
    out->clear();
    std::vector<uint16_t> seg;
    auto append = [&](const std::string& text) {
        tokenize(text, &seg);
        out->insert(out->end(), seg.begin(), seg.end());
    };
    append(user);
    append("<|im_end|>\n");
    append("<|im_start|>assistant\n");
}

void BrandonSLM::buildChatPrompt(const std::string& system, const std::string& user,
                                 std::vector<uint16_t>* out) const {
    if (!out) return;
    std::vector<uint16_t> prefix, suffix;
    buildChatPrefix(system, &prefix);
    buildChatSuffix(user, &suffix);
    out->clear();
    out->insert(out->end(), prefix.begin(), prefix.end());
    out->insert(out->end(), suffix.begin(), suffix.end());
}

}  // namespace offline
}  // namespace w3n


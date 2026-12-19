// party_lang.cpp - P7.2 language package loader and Pure GRU inference.
#include "party_lang.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace w3n {
namespace offline {

namespace {
constexpr int kMaxDim = 192;       // GRU-S/M/L are 64/124/160; larger packages are refused
constexpr int kMaxVocab = 128;     // the shared TinyStories vocabulary is 98
constexpr int kTopK = 20;

uint32_t rd32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
float rdf(const uint8_t* p) {
    uint32_t v = rd32(p);
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}

uint32_t crc32_of(const uint8_t* data, size_t n, size_t zeroFrom, size_t zeroTo) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) {
        uint8_t b = (i >= zeroFrom && i < zeroTo) ? 0 : data[i];
        crc ^= b;
        for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

inline float sigmoidf(float x) {
    if (x >= 0.0f) return 1.0f / (1.0f + std::exp(-x));
    const float e = std::exp(x);
    return e / (1.0f + e);
}

std::vector<std::string> split(const std::string& s, char c) {
    std::vector<std::string> out;
    size_t a = 0;
    while (a <= s.size()) {
        size_t b = s.find(c, a);
        if (b == std::string::npos) b = s.size();
        out.push_back(s.substr(a, b - a));
        if (b == s.size()) break;
        a = b + 1;
    }
    return out;
}

struct XorShift {
    uint32_t s;
    explicit XorShift(uint32_t seed) : s(seed ? seed : 0x9E3779B9u) {}
    uint32_t next() {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return s;
    }
    float unit() { return (float)(next() >> 8) * (1.0f / 16777216.0f); }
};
}  // namespace

void PartyLanguage::unload() {
    loaded_ = false;
    dim_ = vocab_ = block_ = 0;
    scale_ = 8192.0f;
    memoryBytes_ = 0;
    vocabText_.clear();
    token_.clear(); pos_.clear(); wih_.clear(); whh_.clear(); bih_.clear(); bhh_.clear();
    gateW_.clear(); gateB_.clear(); memW_.clear(); memB_.clear(); lnW_.clear(); lnB_.clear();
    headW_.clear(); headB_.clear();
    templates_.clear(); intents_.clear(); people_.clear(); gold_.clear();
}

bool PartyLanguage::load(const char* path, std::string* err) {
    unload();
    FILE* f = fopen(path, "rb");
    if (!f) {
        lastError_ = std::string("no language package: ") + path;
        if (err) *err = lastError_;
        return false;
    }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); lastError_ = "seek failed"; if (err) *err = lastError_; return false; }
    const long len = ftell(f);
    if (len < 64 || len > 8 * 1024 * 1024) { fclose(f); lastError_ = "bad package size"; if (err) *err = lastError_; return false; }
    std::vector<uint8_t> buf((size_t)len);
    rewind(f);
    const size_t got = fread(buf.data(), 1, buf.size(), f);
    fclose(f);
    if (got != buf.size()) { lastError_ = "short read"; if (err) *err = lastError_; return false; }

    if (std::memcmp(buf.data(), "W3LG", 4) != 0) { lastError_ = "not a W3LG package"; if (err) *err = lastError_; return false; }
    const uint16_t ver = rd16(&buf[4]);
    const uint16_t hsize = rd16(&buf[6]);
    const uint32_t fsize = rd32(&buf[8]);
    const uint32_t count = rd32(&buf[12]);
    const uint32_t wantCrc = rd32(&buf[16]);
    if (ver != 1 || hsize < 32 || fsize != buf.size() || count == 0 || count > 32 ||
        hsize + count * 12 > buf.size()) {
        lastError_ = "bad package header"; if (err) *err = lastError_; return false;
    }
    const uint32_t gotCrc = crc32_of(buf.data(), buf.size(), 16, 20);
    if (gotCrc != wantCrc) { lastError_ = "package checksum mismatch"; if (err) *err = lastError_; return false; }

    const uint8_t* conf = nullptr; size_t confLen = 0;
    const uint8_t* vocb = nullptr; size_t vocbLen = 0;
    const uint8_t* q15 = nullptr; size_t q15Len = 0;
    const uint8_t* tmpl = nullptr; size_t tmplLen = 0;
    const uint8_t* intt = nullptr; size_t inttLen = 0;
    const uint8_t* pers = nullptr; size_t persLen = 0;
    const uint8_t* gold = nullptr; size_t goldLen = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* e = &buf[hsize + i * 12];
        const uint32_t off = rd32(e + 4), sz = rd32(e + 8);
        if (off > buf.size() || sz > buf.size() - off) { lastError_ = "section out of bounds"; if (err) *err = lastError_; return false; }
        if (std::memcmp(e, "CONF", 4) == 0) { conf = buf.data() + off; confLen = sz; }
        else if (std::memcmp(e, "VOCB", 4) == 0) { vocb = buf.data() + off; vocbLen = sz; }
        else if (std::memcmp(e, "Q15W", 4) == 0) { q15 = buf.data() + off; q15Len = sz; }
        else if (std::memcmp(e, "TMPL", 4) == 0) { tmpl = buf.data() + off; tmplLen = sz; }
        else if (std::memcmp(e, "INTT", 4) == 0) { intt = buf.data() + off; inttLen = sz; }
        else if (std::memcmp(e, "PERS", 4) == 0) { pers = buf.data() + off; persLen = sz; }
        else if (std::memcmp(e, "GOLD", 4) == 0) { gold = buf.data() + off; goldLen = sz; }
    }
    if (!conf || !vocb || !q15) { lastError_ = "package misses CONF/VOCB/Q15W"; if (err) *err = lastError_; return false; }

    // CONF is JSON; find the small set of fields we need without a JSON dependency.
    {
        std::string c((const char*)conf, confLen);
        auto field = [&](const char* key, int def) {
            std::string pat = std::string("\"") + key + "\"";
            size_t p = c.find(pat);
            if (p == std::string::npos) return def;
            p = c.find(':', p);
            if (p == std::string::npos) return def;
            return std::atoi(c.c_str() + p + 1);
        };
        dim_ = field("dim", 0);
        vocab_ = field("vocab", 0);
        block_ = field("block", 0);
        size_t sc = c.find("\"scale\"");
        if (sc != std::string::npos) {
            sc = c.find(':', sc);
            if (sc != std::string::npos) {
                const float v = std::strtof(c.c_str() + sc + 1, nullptr);
                if (v >= 512.0f && v <= 32768.0f) scale_ = v;
            }
        }
        size_t np = c.find("\"name\"");
        if (np != std::string::npos) {
            size_t q1 = c.find('"', c.find(':', np) + 1);
            size_t q2 = q1 == std::string::npos ? q1 : c.find('"', q1 + 1);
            if (q1 != std::string::npos && q2 != std::string::npos) modelName_ = c.substr(q1 + 1, q2 - q1 - 1);
        }
    }
    if (dim_ < 8 || dim_ > kMaxDim || vocab_ < 2 || vocab_ > kMaxVocab || block_ < 8 || block_ > 1024) {
        lastError_ = "unsupported model configuration"; if (err) *err = lastError_; return false;
    }

    // Vocabulary: u16 count, then {u8 length, utf8 bytes}.
    {
        if (vocbLen < 2) { lastError_ = "bad vocabulary"; if (err) *err = lastError_; return false; }
        const uint16_t n = rd16(vocb);
        if (n != vocab_) { lastError_ = "vocabulary count mismatch"; if (err) *err = lastError_; return false; }
        size_t p = 2;
        vocabText_.reserve(n);
        for (uint16_t i = 0; i < n; ++i) {
            if (p >= vocbLen) { lastError_ = "truncated vocabulary"; if (err) *err = lastError_; return false; }
            const uint8_t l = vocb[p++];
            if (p + l > vocbLen) { lastError_ = "truncated vocabulary"; if (err) *err = lastError_; return false; }
            vocabText_.emplace_back((const char*)vocb + p, l);
            p += l;
        }
    }

    // Q15 weights in the exporter's fixed order.
    const size_t expected = (size_t)vocab_ * dim_ + (size_t)block_ * dim_ +
                            (size_t)3 * dim_ * 2 * dim_ + (size_t)3 * dim_ * dim_ +
                            (size_t)3 * dim_ + (size_t)3 * dim_ + (size_t)dim_ + 1 +
                            (size_t)dim_ * dim_ + (size_t)dim_ + (size_t)dim_ + (size_t)dim_ +
                            (size_t)vocab_ * dim_ + (size_t)vocab_;
    if (q15Len != expected * 2) { lastError_ = "weight section size mismatch"; if (err) *err = lastError_; return false; }
    const int16_t* q = (const int16_t*)q15;
    size_t at = 0;
    auto take = [&](std::vector<float>& dst, size_t n) {
        dst.resize(n);
        for (size_t i = 0; i < n; ++i) dst[i] = (float)q[at + i] / scale_;
        at += n;
    };
    take(token_, (size_t)vocab_ * dim_);
    take(pos_, (size_t)block_ * dim_);
    take(wih_, (size_t)3 * dim_ * 2 * dim_);
    take(whh_, (size_t)3 * dim_ * dim_);
    take(bih_, (size_t)3 * dim_);
    take(bhh_, (size_t)3 * dim_);
    take(gateW_, (size_t)dim_);
    take(gateB_, 1);
    take(memW_, (size_t)dim_ * dim_);
    take(memB_, (size_t)dim_);
    take(lnW_, (size_t)dim_);
    take(lnB_, (size_t)dim_);
    take(headW_, (size_t)vocab_ * dim_);
    take(headB_, (size_t)vocab_);
    if (at != expected) { lastError_ = "weight count mismatch"; if (err) *err = lastError_; return false; }

    auto parseLines = [](const uint8_t* p, size_t n, std::vector<std::string>& out) {
        std::string s((const char*)p ? (const char*)p : "", n);
        size_t a = 0;
        while (a < s.size()) {
            size_t b = s.find('\n', a);
            if (b == std::string::npos) b = s.size();
            std::string line = trim(s.substr(a, b - a));
            if (!line.empty()) out.push_back(line);
            a = b + 1;
        }
    };
    if (tmpl) {
        std::vector<std::string> lines; parseLines(tmpl, tmplLen, lines);
        for (const std::string& line : lines) {
            auto p = split(line, '|');
            if (p.size() >= 3) templates_[p[0] + "|" + p[1]] = p[2];
        }
    }
    if (intt) {
        std::vector<std::string> lines; parseLines(intt, inttLen, lines);
        for (const std::string& line : lines) {
            auto p = split(line, '|');
            if (p.size() >= 2) intents_[p[0]] = std::vector<std::string>(p.begin() + 1, p.end());
        }
    }
    if (pers) {
        std::vector<std::string> lines; parseLines(pers, persLen, lines);
        for (const std::string& line : lines) {
            auto p = split(line, '|');
            if (p.size() >= 5) people_.push_back(Personality{p[0], p[1], p[2], p[3], p[4]});
        }
    }
    if (gold && goldLen >= 2) {
        size_t p = 2;
        const uint16_t records = rd16(gold);
        for (uint16_t r = 0; r < records && p + 2 <= goldLen; ++r) {
            Golden g;
            const uint16_t n = rd16(gold + p); p += 2;
            if (p + (size_t)n * 2 > goldLen) break;
            g.ids.resize(n);
            for (uint16_t i = 0; i < n; ++i) { g.ids[i] = rd16(gold + p); p += 2; }
            const size_t floats = (size_t)dim_ * 2 + (size_t)vocab_;
            if (p + floats * 4 > goldLen) break;
            g.h.resize(dim_); g.m.resize(dim_); g.logits.resize(vocab_);
            for (int i = 0; i < dim_; ++i) { g.h[i] = rdf(gold + p); p += 4; }
            for (int i = 0; i < dim_; ++i) { g.m[i] = rdf(gold + p); p += 4; }
            for (int i = 0; i < vocab_; ++i) { g.logits[i] = rdf(gold + p); p += 4; }
            gold_.push_back(std::move(g));
        }
    }

    memoryBytes_ = (token_.size() + pos_.size() + wih_.size() + whh_.size() + bih_.size() + bhh_.size() +
                    gateW_.size() + gateB_.size() + memW_.size() + memB_.size() + lnW_.size() + lnB_.size() +
                    headW_.size() + headB_.size()) * sizeof(float) + vocabText_.size() * 8 + 4096;
    loaded_ = true;
    ++stats.loadCount;
    lastError_.clear();
    if (err) err->clear();
    return true;
}

bool PartyLanguage::encode(const std::string& text, std::vector<uint16_t>& out) const {
    out.clear();
    if (!loaded_) return false;
    size_t i = 0;
    while (i < text.size()) {
        int matched = -1;
        size_t used = 1;
        for (size_t l = 1; l <= 4 && i + l <= text.size(); ++l) {
            const std::string key = text.substr(i, l);
            for (size_t v = 0; v < vocabText_.size(); ++v) {
                if (vocabText_[v] == key) { matched = (int)v; used = l; break; }
            }
        }
        if (matched < 0) {
            // Unknown character: the space token keeps the sequence bounded and valid.
            out.push_back((uint16_t)1);
            ++i;
        } else {
            out.push_back((uint16_t)matched);
            i += used;
        }
    }
    return true;
}

void PartyLanguage::step(uint16_t token, std::vector<float>& h, std::vector<float>& m, int& pos) const {
    const int d = dim_;
    const float* te = &token_[(size_t)token * d];
    const float* pe = &pos_[((size_t)std::min(pos, block_ - 1)) * d];
    float x[kMaxDim];
    for (int i = 0; i < d; ++i) x[i] = te[i] + pe[i];

    float ig[3 * kMaxDim];
    for (int i = 0; i < 3 * d; ++i) {
        const float* row = &wih_[(size_t)i * 2 * d];
        float s = bih_[(size_t)i];
        for (int j = 0; j < d; ++j) s += row[j] * x[j];
        for (int j = 0; j < d; ++j) s += row[d + j] * m[(size_t)j];
        ig[i] = s;
    }
    float hg[3 * kMaxDim];
    for (int i = 0; i < 3 * d; ++i) {
        const float* row = &whh_[(size_t)i * d];
        float s = bhh_[(size_t)i];
        for (int j = 0; j < d; ++j) s += row[j] * h[(size_t)j];
        hg[i] = s;
    }
    float zn[kMaxDim];
    for (int i = 0; i < d; ++i) {
        const float r = sigmoidf(ig[i] + hg[i]);
        const float z = sigmoidf(ig[d + i] + hg[d + i]);
        const float n = std::tanh(ig[2 * d + i] + r * hg[2 * d + i]);
        zn[i] = (1.0f - z) * n + z * h[(size_t)i];
    }
    for (int i = 0; i < d; ++i) h[(size_t)i] = zn[i];

    float p = gateB_[0];
    for (int j = 0; j < d; ++j) p += gateW_[(size_t)j] * h[(size_t)j];
    p = sigmoidf(p);
    for (int i = 0; i < d; ++i) {
        const float* row = &memW_[(size_t)i * d];
        float s = memB_[(size_t)i];
        for (int j = 0; j < d; ++j) s += row[j] * h[(size_t)j];
        const float cand = std::tanh(s);
        m[(size_t)i] = (1.0f - p) * m[(size_t)i] + p * cand;
    }
    ++pos;
}

void PartyLanguage::logits(const std::vector<float>& h, std::vector<float>& out) const {
    const int d = dim_;
    double mean = 0.0;
    for (int i = 0; i < d; ++i) mean += h[(size_t)i];
    mean /= d;
    double var = 0.0;
    for (int i = 0; i < d; ++i) { const double x = h[(size_t)i] - mean; var += x * x; }
    var = var / d + 1e-5;
    const float inv = (float)(1.0 / std::sqrt(var));
    float norm[kMaxDim];
    for (int i = 0; i < d; ++i) norm[i] = (float)((h[(size_t)i] - mean) * inv) * lnW_[(size_t)i] + lnB_[(size_t)i];
    out.resize(vocab_);
    for (int i = 0; i < vocab_; ++i) {
        const float* row = &headW_[(size_t)i * d];
        float s = headB_[(size_t)i];
        for (int j = 0; j < d; ++j) s += row[j] * norm[j];
        out[(size_t)i] = s;
    }
}

std::string PartyLanguage::decodeToken(uint16_t id) const {
    if (id >= vocabText_.size()) return std::string();
    // Multi-byte vocabulary rows are checkpoint remnants; the chat font is ASCII.
    if (vocabText_[id].size() != 1) return std::string();
    return vocabText_[id];
}

bool PartyLanguage::generate(const std::string& prompt, std::string* out, uint32_t seed,
                             int maxChars, std::string* err) {
    if (out) out->clear();
    if (!loaded_) { if (err) *err = "language package not loaded"; return false; }
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<uint16_t> ids;
    if (!encode(prompt, ids)) { if (err) *err = "prompt encoding failed"; return false; }
    if (ids.size() > (size_t)block_ - 4) ids.resize(block_ - 4);
    std::vector<float> h((size_t)dim_, 0.0f), m((size_t)dim_, 0.0f);
    int pos = 0;
    for (uint16_t t : ids) step(t, h, m, pos);
    std::vector<float> log;
    XorShift rng(seed);
    std::string text;
    int emptyStops = 0;
    for (int k = 0; k < maxChars && pos < block_; ++k) {
        logits(h, log);
        // Top-k candidate set on the stack (no allocation during generation).
        uint16_t idx[kTopK];
        float best[kTopK];
        int used = 0;
        for (int i = 0; i < vocab_; ++i) {
            const std::string tok = vocabText_[(size_t)i];
            if (tok.size() != 1) continue;
            const unsigned char c = (unsigned char)tok[0];
            if (c < 0x20 && i != 0) continue;             // control chars
            if (c == '<' || c == '>' || c == '|' || c == '\t') continue;
            if (c > 0x7e) continue;
            const float v = log[(size_t)i];
            if (used < kTopK) {
                idx[used] = (uint16_t)i; best[used] = v; ++used;
            } else {
                int worst = 0;
                for (int q = 1; q < kTopK; ++q) if (best[q] < best[worst]) worst = q;
                if (v > best[worst]) { best[worst] = v; idx[worst] = (uint16_t)i; }
            }
        }
        if (!used) break;
        float mx = best[0];
        for (int i = 1; i < used; ++i) if (best[i] > mx) mx = best[i];
        float sum = 0.0f;
        float probs[kTopK];
        for (int i = 0; i < used; ++i) { probs[i] = std::exp((best[i] - mx) / 0.65f); sum += probs[i]; }
        const float r = rng.unit() * sum;
        float c = 0.0f;
        int pick = 0;
        for (; pick < used; ++pick) { c += probs[pick]; if (r <= c) break; }
        if (pick >= used) pick = used - 1;
        const uint16_t nxt = idx[pick];
        if (nxt == 0) {
            if (!text.empty()) break;
            if (++emptyStops > 3) break;
            // keep the newline as a consumed token so the model can move on
            step(0, h, m, pos);
            continue;
        }
        const std::string piece = decodeToken(nxt);
        if (piece.empty()) { step(nxt, h, m, pos); continue; }
        text += piece;
        step(nxt, h, m, pos);
        if (text.size() >= (size_t)maxChars) break;
    }
    // Sanitize: printable ASCII, one line, no prompt/marker leakage.
    std::string clean;
    bool lastSpace = true;
    for (char ch : text) {
        const unsigned char c = (unsigned char)ch;
        if (c == '\n' || c == '\r') { if (!clean.empty()) break; continue; }
        if (c < 0x20 || c > 0x7e) continue;
        if (c == '<' || c == '>' || c == '|') break;
        if (c == ' ') { if (lastSpace) continue; lastSpace = true; }
        else lastSpace = false;
        clean += ch;
    }
    while (!clean.empty() && clean.back() == ' ') clean.pop_back();
    if (clean.empty()) {
        if (err) *err = "empty generation";
        return false;
    }
    if (out) *out = clean;
    ++stats.generated;
    stats.tokens += (uint32_t)(ids.size() + text.size());
    stats.lastMs = (float)std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (err) err->clear();
    return true;
}

bool PartyLanguage::selfTest(std::string* report, float* maxLogitError) {
    if (!loaded_) { if (report) *report = "not loaded"; return false; }
    if (gold_.empty()) { if (report) *report = "package has no golden vectors"; return false; }
    float worstH = 0.0f, worstM = 0.0f, worstL = 0.0f;
    char line[160];
    std::string out;
    for (size_t r = 0; r < gold_.size(); ++r) {
        const Golden& g = gold_[r];
        std::vector<float> h((size_t)dim_, 0.0f), m((size_t)dim_, 0.0f);
        int pos = 0;
        for (uint16_t t : g.ids) step(t, h, m, pos);
        std::vector<float> log;
        logits(h, log);
        for (int i = 0; i < dim_; ++i) {
            worstH = std::max(worstH, std::fabs(h[(size_t)i] - g.h[(size_t)i]));
            worstM = std::max(worstM, std::fabs(m[(size_t)i] - g.m[(size_t)i]));
        }
        for (int i = 0; i < vocab_; ++i) worstL = std::max(worstL, std::fabs(log[(size_t)i] - g.logits[(size_t)i]));
        std::snprintf(line, sizeof line, "gold %zu: h %.5f m %.5f logits %.5f; ", r, worstH, worstM, worstL);
        out += line;
    }
    const bool ok = worstH <= 2e-3f && worstM <= 2e-3f && worstL <= 5e-3f;
    if (maxLogitError) *maxLogitError = worstL;
    if (report) *report = out + (ok ? "PASS" : "FAIL");
    return ok;
}

std::string PartyLanguage::templateFor(const std::string& intent, const std::string& personality,
                                       const std::string& fallback) const {
    auto it = templates_.find(intent + "|" + personality);
    if (it != templates_.end()) return it->second;
    it = templates_.find(intent + "|confident");
    if (it != templates_.end()) return it->second;
    return fallback;
}

const std::vector<std::string>* PartyLanguage::intentPhrases(const std::string& intent) const {
    auto it = intents_.find(intent);
    return it == intents_.end() ? nullptr : &it->second;
}

}  // namespace offline
}  // namespace w3n

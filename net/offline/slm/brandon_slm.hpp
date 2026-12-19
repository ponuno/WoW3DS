// brandon_slm.hpp — W3SLM v1 runtime for Brandon-Tiny-10M-Instruct.
//
// The model is an INT8 transformer with float activations and an INT32 accumulator per dot
// product. It implements the exact architecture of the exported checkpoint:
//   24 logical layers from 12 block-shared weights, GQA (8 query / 2 KV heads), RoPE, RMSNorm,
//   SwiGLU, DenseFormer depth averaging, value residual and 4 register tokens.
//
// Inference is incremental: begin() prefills one prompt token per step() call and then emits one
// generated token per call. That keeps a slow 3DS token out of the render loop's critical path as
// much as possible; the scheduler decides when to spend a frame on a token.
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace w3n {
namespace offline {

class BrandonSLM {
public:
    bool load(const char* path, std::string* err = nullptr);
    void clear();
    static void setTrace(void (*fn)(const char*));
    bool ready() const { return ready_; }
    uint32_t checksum() const { return checksum_; }
    int maxContext() const { return maxSeq_; }
    const std::string& lastError() const { return lastError_; }

    // SentencePiece BPE encoding of arbitrary UTF-8 text (special ChatML tokens are handled by
    // buildChatPrompt, not by this function).
    bool tokenize(const std::string& text, std::vector<uint16_t>* out) const;
    std::string decode(const std::vector<uint16_t>& ids) const;

    // Build the ChatML prompt exactly like the training/evaluation code:
    //   <|im_start|>system ... <|im_end|> <|im_start|>user ... <|im_end|> <|im_start|>assistant
    // Each segment is SentencePiece-encoded separately (leading word marker included).
    void buildChatPrompt(const std::string& system, const std::string& user,
                         std::vector<uint16_t>* out) const;
    // Cached ChatML prefix/suffix. The prefix is the system header + persona + user header and is
    // prefilled once per companion; each turn only processes the suffix.
    void buildChatPrefix(const std::string& system, std::vector<uint16_t>* out) const;
    void buildChatSuffix(const std::string& user, std::vector<uint16_t>* out) const;
    void beginCached(const std::vector<uint16_t>& prefix, const std::vector<uint16_t>& suffix,
                     int maxNewTokens, float temperature, int topK = 40);
    bool prefixCached() const { return lastCacheHit_; }

    // Incremental generation.
    void begin(const std::vector<uint16_t>& prompt, int maxNewTokens, float temperature,
               int topK = 40);
    // Advances one prompt token during prefill, or emits one generated token. Returns true while
    // there is more work; false when done or idle.
    bool step();
    bool busy() const { return state_ != Idle && state_ != Done; }
    const std::string& text() const { return text_; }
    const std::vector<uint16_t>& generatedIds() const { return generated_; }
    int generatedCount() const { return (int)generated_.size(); }
    uint32_t lastTokenMicros() const { return lastTokenMicros_; }
    float tokensPerSecond() const;
    uint32_t prefillMs() const { return (uint32_t)(prefillUs_ / 1000); }
    uint32_t generationMs() const { return (uint32_t)(generateUs_ / 1000); }
    uint32_t generatedSteps() const { return generateSteps_; }
    float generationTokensPerSecond() const {
        return generateUs_ ? (float)generateSteps_ * 1e6f / (float)generateUs_ : 0.0f;
    }

    // Synchronous helper for tools/tests.
    bool generate(const std::vector<uint16_t>& prompt, int maxNewTokens, std::string* out);

    // Exported smoke-test data.
    const std::vector<uint16_t>& samplePrompt() const { return samplePrompt_; }
    const std::vector<uint16_t>& sampleGolden() const { return sampleGolden_; }

private:
    enum State : uint8_t { Idle = 0, Prefill, Generate, Done };

    struct QuantMat {
        const int8_t* w = nullptr;
        const float* scale = nullptr;
        int rows = 0, cols = 0;
    };
    struct Block {
        const float* attnNorm = nullptr;
        QuantMat wq, wk, wv, wo;
        const float* ffnNorm = nullptr;
        QuantMat w1, w2, w3;
    };

    bool evalToken(uint16_t token, bool wantLogits, int registerIndex = -1);
    void matvec(const QuantMat& m, const float* x, float* y) const;
    void rmsnorm(const float* x, const float* weight, float* y) const;
    void rope(float* vec, int heads, int pos) const;
    void attention(int layer, const float* q, const float* k, const float* v, float* out);
    int sample();
    void resetState();

    std::vector<uint8_t> blob_;
    std::vector<std::string> pieces_;
    std::vector<float> scores_;
    std::unordered_map<std::string, int> pieceIds_;
    uint32_t checksum_ = 0;
    bool ready_ = false;
    std::string lastError_;

    int dim_ = 0, layers_ = 0, unique_ = 0, heads_ = 0, kvHeads_ = 0, headDim_ = 0;
    int vocab_ = 0, hidden_ = 0, maxSeq_ = 0, registers_ = 0;
    int imStart_ = -1, imEnd_ = -1, eos_ = -1, pad_ = -1;

    const int8_t* tokEmb_ = nullptr;
    const float* tokScale_ = nullptr;
    Block blocks_[12];
    const float* finalNorm_ = nullptr;
    const float* dwa_ = nullptr;
    const float* registerTokens_ = nullptr;

    // Scratch (allocated once at load).
    std::vector<float> x_, normed_, q_, k_, v_, attnOut_, concat_, ffnA_, ffnB_;
    std::vector<float> allH_;        // (layers + 1) * dim
    std::vector<float> vFirst_;      // kvHeads * headDim
    std::vector<float> logits_;
    std::vector<float> kCache_, vCache_;   // layers * maxSeq * kvHeads * headDim
    std::vector<float> ropeCos_, ropeSin_, attnScores_;
    mutable std::vector<int8_t> qx_;

    State state_ = Idle;
    std::vector<uint16_t> prompt_;
    std::vector<uint16_t> generated_;
    size_t prefillAt_ = 0;
    int pos_ = 0;
    int maxNew_ = 0;
    float temperature_ = 0.0f;
    int topK_ = 40;
    uint32_t rng_ = 0x9E3779B9u;
    std::string text_;
    uint32_t lastTokenMicros_ = 0;
    uint64_t totalTokenMicros_ = 0;
    uint32_t totalTokens_ = 0;
    uint64_t prefillUs_ = 0, generateUs_ = 0;
    uint32_t generateSteps_ = 0;
    std::vector<uint16_t> samplePrompt_, sampleGolden_;
    std::vector<uint16_t> prefix_;
    int prefixLen_ = 0;
    bool prefixValid_ = false;
    bool lastCacheHit_ = false;
};

}  // namespace offline
}  // namespace w3n

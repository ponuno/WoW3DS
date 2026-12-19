// party_lang.hpp - P7.2 offline language package + Pure GRU inference.
//
// The production model is a 98-character Pure GRU (token + positional embedding, GRU cell
// with a memory input, priority gate, memory writer, LayerNorm and a character head). The
// package `party_en.w3lang` carries Q15 weights, vocabulary, templates, intent phrases,
// personality profiles and golden vectors. Inference happens in bounded buffers after load;
// generation performs no heap allocation.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace w3n {
namespace offline {

class PartyLanguage {
public:
    struct Personality {
        std::string id, name, cls, personality, tags;
    };

    bool load(const char* path, std::string* err = nullptr);
    bool loaded() const { return loaded_; }
    void unload();

    int dim() const { return dim_; }
    int vocabSize() const { return vocab_; }
    int blockSize() const { return block_; }
    size_t memoryBytes() const { return memoryBytes_; }
    const std::string& modelName() const { return modelName_; }

    // Generate a short English continuation after `prompt` (which should end with the
    // response marker). Returns false only when the model is missing or unusable.
    bool generate(const std::string& prompt, std::string* out, uint32_t seed = 1,
                  int maxChars = 120, std::string* err = nullptr);

    // Compare the C inference against the package's golden hidden/memory/logits.
    bool selfTest(std::string* report, float* maxLogitError = nullptr);

    // Language-package data used by the deterministic command/grounding layer.
    std::string templateFor(const std::string& intent, const std::string& personality,
                            const std::string& fallback = std::string()) const;
    const std::vector<std::string>* intentPhrases(const std::string& intent) const;
    const std::vector<Personality>& personalities() const { return people_; }
    const std::string& lastError() const { return lastError_; }

    // Statistics for the P7.2 report.
    struct Stats {
        uint32_t generated = 0, tokens = 0, loadCount = 0;
        float lastMs = 0.0f;
    } stats;

private:
    void step(uint16_t token, std::vector<float>& h, std::vector<float>& m, int& pos) const;
    void logits(const std::vector<float>& h, std::vector<float>& out) const;
    bool encode(const std::string& text, std::vector<uint16_t>& out) const;
    std::string decodeToken(uint16_t id) const;

    bool loaded_ = false;
    int dim_ = 0, vocab_ = 0, block_ = 0;
    float scale_ = 8192.0f;   // Q15 scale, read from the package (4096 for the TinyStories fine-tune)
    std::string modelName_, lastError_;
    size_t memoryBytes_ = 0;

    std::vector<std::string> vocabText_;      // UTF-8 sequence per token
    std::vector<int16_t> qToken_, qPos_;
    std::vector<int16_t> qWih_, qWhh_, qBih_, qBhh_;
    std::vector<int16_t> qGateW_, qGateB_, qMemW_, qMemB_;
    std::vector<int16_t> qLnW_, qLnB_, qHeadW_, qHeadB_;

    // Dequantised production weights (float activations, Q15 weights decoded once on load).
    std::vector<float> token_, pos_;
    std::vector<float> wih_, whh_, bih_, bhh_;
    std::vector<float> gateW_, gateB_, memW_, memB_, lnW_, lnB_, headW_, headB_;

    std::map<std::string, std::string> templates_;               // intent|personality -> text
    std::map<std::string, std::vector<std::string>> intents_;    // intent -> phrases
    std::vector<Personality> people_;

    struct Golden { std::vector<uint16_t> ids; std::vector<float> h, m, logits; };
    std::vector<Golden> gold_;
};

}  // namespace offline
}  // namespace w3n

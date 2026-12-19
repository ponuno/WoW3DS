// dialogue_manager.hpp — bounded dialogue scheduler around the existing shared language package.
//
// The model is one shared PartyLanguage instance; companions only provide a prompt/context. The
// scheduler:
//   * never runs inside World::step, rendering or tactical inference;
//   * generates at most one line per 2.5 s and only out of combat (combat lines use the
//     deterministic templates, so a slow generation can never delay a fight);
//   * caps the length, collapses whitespace, rejects duplicates and validates any suggested emote
//     through EmoteResolver;
//   * falls back to personality templates when the package is missing or generation fails.
#pragma once

#include <cstdint>
#include <string>

namespace w3n {
namespace offline {

class World;
class PartyLanguage;
class PersonalitySystem;
class EmotionEngine;
class RelationshipEngine;
class CompanionMemory;

struct DialogueLine {
    int who = -1;
    uint8_t priority = 1;
    uint8_t emotion = 0;
    uint32_t tag = 0;
    uint8_t participants = 0;
    std::string text;
    uint32_t emote = 0;          // verified Emotes.dbc id suggested by the model (0 = none)
};

class DialogueManager {
public:
    void setLanguage(PartyLanguage* language) { language_ = language; }
    void reset();

    // Queue an autonomous line. Higher priority wins when the queue is full. `scenario` selects
    // the template family ("combat", "victory", "heal", "rescue", "death", "quest", "loot",
    // "idle", "greet"). `context` is optional verified text for the prompt.
    bool queue(int who, uint8_t priority, uint32_t dueMs, const char* scenario,
               const char* context = nullptr, uint32_t tag = 0, uint8_t participants = 0);

    // One bounded step. Returns true when `out` contains a line to emit. Call after World::step,
    // never from inside it.
    bool update(World& w, const PersonalitySystem& people, const EmotionEngine& emotions,
                const RelationshipEngine& rel, const CompanionMemory& memory, uint32_t nowMs,
                DialogueLine* out);

    uint32_t generated() const { return generated_; }
    uint32_t fallbacks() const { return fallbacks_; }
    uint32_t dropped() const { return dropped_; }
    uint32_t lastGenerationMs() const { return lastGenerationMs_; }
    const std::string& lastError() const { return lastError_; }

    // Trims a generated string to a displayable English line. Static so tests can call it.
    static std::string sanitize(const std::string& text, int maxChars = 96);
    // Validates a model suggestion against the verified emote whitelist (0 = none).
    static uint32_t suggestedEmote(const std::string& text);

private:
    struct Item {
        int who = -1;
        uint8_t priority = 0;
        uint32_t dueMs = 0, tag = 0;
        uint8_t participants = 0;
        bool used = false;
        char scenario[16] = {};
        char context[128] = {};
    };
    bool buildPrompt(const World& w, const PersonalitySystem& people, const EmotionEngine& emotions,
                     const RelationshipEngine& rel, const CompanionMemory& memory, const Item& item,
                     uint32_t nowMs, std::string* prompt) const;
    std::string fallback(const World& w, const PersonalitySystem& people, const EmotionEngine& emotions,
                         const Item& item) const;
    bool duplicate(int who, const std::string& text, uint32_t nowMs) const;
    void rememberLine(int who, const std::string& text, uint32_t nowMs);

    PartyLanguage* language_ = nullptr;
    Item queue_[8];
    struct Spoken { uint32_t hash = 0; uint32_t ms = 0; };
    Spoken last_[4][4];
    int lastHead_[4] = {};
    uint32_t nextGenerateMs_ = 0;
    uint32_t generated_ = 0, fallbacks_ = 0, dropped_ = 0;
    uint32_t lastGenerationMs_ = 0;
    std::string lastError_;
};

}  // namespace offline
}  // namespace w3n

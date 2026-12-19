// emotion_engine.hpp — short-lived emotional state driven by verified gameplay events.
//
// Each companion owns one dominant emotion (with intensity, priority and expiry) plus per-emotion
// cooldowns. Personality and relationships modify intensity, not the base event. Low-priority
// reactions never interrupt critical combat: the dialogue/emote layers consult the world state
// before speaking or animating.
#pragma once

#include <cstdint>

#include "../events/world_event.hpp"

namespace w3n {
namespace offline {

class World;
class PersonalitySystem;
class RelationshipEngine;

enum Emotion : uint8_t {
    EmotionCalm = 0,
    EmotionHappy,
    EmotionSad,
    EmotionAngry,
    EmotionSurprised,
    EmotionGrateful,
    EmotionConfident,
    EmotionCurious,
    EmotionWorried,
    EmotionExcited,
    EmotionAffectionate,
    EmotionCount
};

const char* emotionName(uint8_t emotion);

struct EmotionState {
    uint8_t type = EmotionCalm;
    uint8_t intensity = 0;     // 0..100
    uint8_t priority = 0;      // 0..100, decides replacement
    uint32_t startMs = 0;
    uint32_t endMs = 0;
};

class EmotionEngine {
public:
    void reset();
    void onEvent(const WorldEvent& e, const World& w, const PersonalitySystem& people,
                 const RelationshipEngine& rel);
    void update(uint32_t nowMs);

    const EmotionState& state(int botIndex) const;
    uint8_t dominant(int botIndex) const;
    uint8_t intensity(int botIndex) const;
    const char* dominantName(int botIndex) const;
    uint32_t transitions(int botIndex) const;

    // True when a *new* verified state has just replaced the previous one.
    bool justChanged(int botIndex, uint8_t emotion) const;

    // Emote gate: dominant emotion is strong enough, the shared party state is not critical, the
    // per-companion and per-emotion cooldowns have elapsed. Returns the verified Emotes.dbc id.
    bool wantsEmote(int botIndex, const World& w, uint32_t nowMs, uint32_t* emoteId);
    void markEmote(int botIndex, uint32_t nowMs);

private:
    struct Companion {
        EmotionState s;
        uint32_t cooldown[EmotionCount] = {};
        uint32_t lastEmoteMs = 0;
        uint32_t transitions = 0;
        uint8_t previous = EmotionCalm;
        uint8_t lastNew = EmotionCalm;
        uint32_t lastNewMs = 0;
    };
    void setEmotion(int who, uint8_t emotion, uint8_t intensity, uint8_t priority,
                    uint32_t nowMs, uint32_t durationMs);
    uint8_t modify(int who, uint8_t emotion, uint8_t intensity, const PersonalitySystem& people,
                   const RelationshipEngine& rel, const WorldEvent& e) const;

    Companion c_[4];
};

}  // namespace offline
}  // namespace w3n

// emotion_engine.cpp — event reactions, priorities, cooldowns and the emote gate.
#include "emotion_engine.hpp"

#include <cstring>

#include "../offline_core.hpp"
#include "../personality/companion_personality.hpp"
#include "../personality/relationship_engine.hpp"
#include "emote_resolver.hpp"

namespace w3n {
namespace offline {

namespace {

struct EmotionDef {
    const char* name;
    uint8_t priority;
    uint32_t durationMs;
    EmoteSemantic semantic;
};

const EmotionDef kDefs[EmotionCount] = {
    {"calm", 0, 0, EmoteSemantic::None},
    {"happy", 35, 7000, EmoteSemantic::Cheer},
    {"sad", 80, 14000, EmoteSemantic::Sad},
    {"angry", 70, 9000, EmoteSemantic::Angry},
    {"surprised", 50, 5000, EmoteSemantic::Gasp},
    {"grateful", 65, 10000, EmoteSemantic::Thank},
    {"confident", 40, 8000, EmoteSemantic::Proud},
    {"curious", 25, 6000, EmoteSemantic::Curious},
    {"worried", 60, 9000, EmoteSemantic::Worried},
    {"excited", 75, 12000, EmoteSemantic::Cheer},
    {"affectionate", 45, 10000, EmoteSemantic::Affection},
};

uint8_t clampPct(int v) {
    if (v < 0) return 0;
    if (v > 100) return 100;
    return (uint8_t)v;
}

uint8_t defIntensity(uint8_t emotion) {
    switch (emotion) {
        case EmotionHappy: return 55;
        case EmotionSad: return 80;
        case EmotionAngry: return 65;
        case EmotionSurprised: return 60;
        case EmotionGrateful: return 65;
        case EmotionConfident: return 55;
        case EmotionCurious: return 45;
        case EmotionWorried: return 60;
        case EmotionExcited: return 85;
        case EmotionAffectionate: return 50;
        default: return 0;
    }
}

}  // namespace

const char* emotionName(uint8_t emotion) {
    return emotion < EmotionCount ? kDefs[emotion].name : "?";
}

void EmotionEngine::reset() {
    for (Companion& c : c_) c = Companion();
}

const EmotionState& EmotionEngine::state(int botIndex) const {
    static const EmotionState kEmpty;
    return (botIndex >= 0 && botIndex < 4) ? c_[botIndex].s : kEmpty;
}

uint8_t EmotionEngine::dominant(int botIndex) const { return state(botIndex).type; }
uint8_t EmotionEngine::intensity(int botIndex) const { return state(botIndex).intensity; }
const char* EmotionEngine::dominantName(int botIndex) const { return emotionName(dominant(botIndex)); }
uint32_t EmotionEngine::transitions(int botIndex) const {
    return (botIndex >= 0 && botIndex < 4) ? c_[botIndex].transitions : 0;
}

bool EmotionEngine::justChanged(int botIndex, uint8_t emotion) const {
    if (botIndex < 0 || botIndex >= 4) return false;
    return c_[botIndex].lastNew == emotion && c_[botIndex].s.type == emotion;
}

void EmotionEngine::setEmotion(int who, uint8_t emotion, uint8_t intensity, uint8_t priority,
                               uint32_t nowMs, uint32_t durationMs) {
    if (who < 0 || who >= 4 || emotion >= EmotionCount) return;
    Companion& c = c_[who];
    const uint32_t now = nowMs ? nowMs : 1;
    const bool expired = c.s.type == EmotionCalm || (c.s.endMs && now >= c.s.endMs);
    if (!expired && priority < c.s.priority) return;   // never interrupt a stronger reaction
    if (c.cooldown[emotion] && now >= c.cooldown[emotion] && now - c.cooldown[emotion] < 7000 && priority < 80)
        return;
    if (c.s.type == emotion) {
        // Refresh, but do not restart the cooldown or count it as a new transition.
        c.s.intensity = intensity > c.s.intensity ? intensity : c.s.intensity;
        c.s.endMs = now + durationMs;
        return;
    }
    c.previous = c.s.type;
    c.s.type = emotion;
    c.s.intensity = intensity;
    c.s.priority = priority;
    c.s.startMs = now;
    c.s.endMs = now + durationMs;
    c.cooldown[emotion] = now;
    ++c.transitions;
    c.lastNew = emotion;
    c.lastNewMs = now;
}

uint8_t EmotionEngine::modify(int who, uint8_t emotion, uint8_t intensity,
                              const PersonalitySystem& people, const RelationshipEngine& rel,
                              const WorldEvent& e) const {
    const CompanionPersonality& p = people.personality(who);
    int v = intensity;
    const int brave = p.trait(TraitBravery);
    const int compassion = p.trait(TraitCompassion);
    const int humor = p.trait(TraitHumor);
    const int curiosity = p.trait(TraitCuriosity);
    switch (emotion) {
        case EmotionHappy:
        case EmotionExcited:
            v += (humor - 50) / 5;
            break;
        case EmotionGrateful: {
            v += (compassion - 50) / 4;
            const int from = (int)e.value;   // filled by the caller for heal/rescue (1..4)
            if (from >= 1 && from <= 4) v += rel.get(who + 1, from, RelAffinity) / 8;
            break;
        }
        case EmotionSad: {
            v += (compassion - 50) / 4;
            const int lost = (int)e.value;
            if (lost >= 1 && lost <= 4) v += rel.get(who + 1, lost, RelAffinity) / 8;
            break;
        }
        case EmotionWorried:
            v += (compassion - 50) / 4;
            v -= (brave - 50) / 4;
            break;
        case EmotionAngry:
            v += (100 - compassion) / 8;
            v += rel.get(who + 1, 0, RelTension) / 10;
            break;
        case EmotionCurious:
            v += (curiosity - 50) / 4;
            break;
        case EmotionAffectionate:
            v += rel.get(who + 1, 0, RelAffinity) / 8;
            break;
        case EmotionConfident:
            v += (brave - 50) / 4;
            break;
        default:
            break;
    }
    return clampPct(v);
}

void EmotionEngine::onEvent(const WorldEvent& e, const World& w, const PersonalitySystem& people,
                            const RelationshipEngine& rel) {
    int src = people.indexOf(e.source);
    int tgt = people.indexOf(e.target);
    if (src < -1 || src > 3) src = -1;
    // When the player is the source/target, relationships still matter but there is no emotion
    // slot for the player: only companions react.
    const Entity* targetEnt = w.entity(e.target);
    const bool targetIsParty = targetEnt && (targetEnt->self || targetEnt->bot);
    const int cloneEventValue = e.value;

    switch (e.type) {
        case AiCombatStarted: {
            for (int i = 0; i < 4; ++i) {
                const bool bold = people.personality(i).trait(TraitBravery) > 65;
                const uint8_t emo = (bold || (e.seq & 1u)) ? EmotionConfident : EmotionSurprised;
                setEmotion(i, emo, defIntensity(emo), kDefs[emo].priority, e.timeMs,
                           kDefs[emo].durationMs);
            }
            break;
        }
        case AiDamageTaken: {
            if (!targetEnt || !targetIsParty) break;
            const float frac = targetEnt->maxHp ? (float)targetEnt->hp / (float)targetEnt->maxHp : 1.0f;
            if (tgt >= 0 && frac < 0.30f)
                setEmotion(tgt, EmotionWorried, 80, kDefs[EmotionWorried].priority, e.timeMs,
                           kDefs[EmotionWorried].durationMs);
            if (frac < 0.45f) {
                for (int i = 0; i < 4; ++i) {
                    if (i == tgt) continue;
                    setEmotion(i, EmotionWorried, 60, kDefs[EmotionWorried].priority, e.timeMs,
                               kDefs[EmotionWorried].durationMs);
                }
            }
            break;
        }
        case AiHeal: {
            WorldEvent copy = e;
            copy.value = src + 1;
            if (src >= 0)
                setEmotion(src, EmotionHappy, modify(src, EmotionHappy, defIntensity(EmotionHappy), people, rel, copy),
                           kDefs[EmotionHappy].priority, e.timeMs, kDefs[EmotionHappy].durationMs);
            if (tgt >= 0)
                setEmotion(tgt, EmotionGrateful,
                           modify(tgt, EmotionGrateful, defIntensity(EmotionGrateful), people, rel, copy),
                           kDefs[EmotionGrateful].priority, e.timeMs, kDefs[EmotionGrateful].durationMs);
            break;
        }
        case AiRescue: {
            WorldEvent copy = e;
            copy.value = src + 1;
            if (tgt >= 0)
                setEmotion(tgt, EmotionGrateful, 95, 85, e.timeMs, 12000);
            if (src >= 0)
                setEmotion(src, EmotionConfident, modify(src, EmotionConfident, 70, people, rel, copy),
                           kDefs[EmotionConfident].priority, e.timeMs, 8000);
            break;
        }
        case AiProtected: {
            const int healer = (int)e.value - 1;
            (void)healer;
            const WorldEvent copy = e;
            if (tgt >= 0)
                setEmotion(tgt, EmotionGrateful,
                           modify(tgt, EmotionGrateful, 80, people, rel, copy), 80, e.timeMs, 10000);
            break;
        }
        case AiBotDied:
        case AiAllyDied: {
            WorldEvent copy = e;
            copy.value = tgt + 1;
            for (int i = 0; i < 4; ++i) {
                if (i == tgt) continue;
                setEmotion(i, EmotionSad,
                           modify(i, EmotionSad, defIntensity(EmotionSad), people, rel, copy), 80,
                           e.timeMs, kDefs[EmotionSad].durationMs);
            }
            break;
        }
        case AiPlayerDied: {
            for (int i = 0; i < 4; ++i)
                setEmotion(i, EmotionSad, 90, 88, e.timeMs, 18000);
            break;
        }
        case AiResurrected: {
            const WorldEvent copy = e;
            (void)cloneEventValue;
            if (tgt >= 0)
                setEmotion(tgt, EmotionHappy, 70, 45, e.timeMs, 8000);
            else
                for (int i = 0; i < 4; ++i) setEmotion(i, EmotionHappy, 55, 40, e.timeMs, 6000);
            (void)copy;
            break;
        }
        case AiBossDefeated:
            for (int i = 0; i < 4; ++i)
                setEmotion(i, EmotionExcited, 95, 90, e.timeMs, 15000);
            break;
        case AiQuestCompleted:
            for (int i = 0; i < 4; ++i)
                setEmotion(i, EmotionExcited, 80, 72, e.timeMs, 12000);
            break;
        case AiLevelUp:
            if (src >= 0) setEmotion(src, EmotionHappy, 85, 55, e.timeMs, 9000);
            break;
        case AiLoot:
            if (src >= 0) setEmotion(src, EmotionHappy, 45, 32, e.timeMs, 5000);
            break;
        default:
            break;
    }
    (void)w;
}

void EmotionEngine::update(uint32_t nowMs) {
    for (Companion& c : c_) {
        if (c.s.type != EmotionCalm && c.s.endMs && nowMs >= c.s.endMs) {
            c.previous = c.s.type;
            c.s = EmotionState();
        }
    }
}

bool EmotionEngine::wantsEmote(int botIndex, const World& w, uint32_t nowMs, uint32_t* emoteId) {
    if (emoteId) *emoteId = 0;
    if (botIndex < 0 || botIndex >= 4) return false;
    Companion& c = c_[botIndex];
    if (c.s.type == EmotionCalm || c.s.intensity < 45) return false;
    const Entity* self = w.bot(botIndex);
    if (!self || !self->alive()) return false;
    // Never interrupt a critical moment: an ally below 35 % silences cosmetic emotes.
    if (w.lowestPartyHealthFraction() < 0.35f) return false;
    const uint32_t now = nowMs ? nowMs : 1;
    if (c.lastEmoteMs && now >= c.lastEmoteMs && now - c.lastEmoteMs < 9000) return false;
    const uint8_t emo = c.s.type;
    if (emo >= EmotionCount) return false;
    const uint32_t id = EmoteResolver::resolve(kDefs[emo].semantic);
    if (!id || !isVerifiedEmote(id)) return false;
    const uint32_t cd = EmoteResolver::cooldownMs(id);
    if (c.cooldown[emo] && now >= c.cooldown[emo] && now - c.cooldown[emo] < cd) return false;
    if (emoteId) *emoteId = id;
    return true;
}

void EmotionEngine::markEmote(int botIndex, uint32_t nowMs) {
    if (botIndex < 0 || botIndex >= 4) return;
    Companion& c = c_[botIndex];
    const uint32_t now = nowMs ? nowMs : 1;
    c.lastEmoteMs = now;
    c.cooldown[c.s.type] = now;
}

}  // namespace offline
}  // namespace w3n

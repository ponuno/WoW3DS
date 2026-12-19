// companion_ai.hpp — the per-session AI coordinator.
//
// Owns the personality, relationship, emotion, memory and dialogue systems. The tactical GRU and
// the movement controller stay in the simulation hot path; this coordinator runs *after*
// World::step and never touches authoritative combat state.
//
// Lifecycle is driven by OfflineSession:
//   begin()  on entering the world (load sidecars, configure profiles, reset recurrent state)
//   pump()   after a chat packet, to archive the turn before the next frame
//   update() once per frame after World::step (events, emotions, dialogue, emotes)
//   end()    on leaving the world (flush memory, save relationships/personality)
#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "events/world_event.hpp"
#include "personality/companion_personality.hpp"
#include "personality/relationship_engine.hpp"
#include "emotions/emotion_engine.hpp"
#include "memory/companion_memory.hpp"
#include "dialogue/dialogue_manager.hpp"

namespace w3n {
namespace offline {

class World;
class TacticalPolicy;
class BrandonSLM;

class CompanionAI {
public:
    bool begin(World& w, const char* savePath, const char* profileKey, uint32_t nowMs,
               std::string* err = nullptr);
    void end(World& w);
    bool active() const { return active_; }

    // Drain verified events and update personalities/relationships/emotions. No text generation.
    void pump(World& w, uint32_t nowMs);
    // The frame hook: pump + expiry + at most one scheduled dialogue turn / one emote.
    void update(World& w, uint32_t nowMs);

    void noteIgnoredRequest(World& w, int companionIndex, uint32_t nowMs);
    void setTactical(TacticalPolicy* policy) { tactical_ = policy; }
    void setSlm(BrandonSLM* slm) { slm_ = slm; }

    // Free-form player chat goes through the SLM when it is loaded. The generation runs on a
    // worker thread on the 3DS and incrementally on the PC; the reply is emitted with
    // World::speakNow when it is ready.
    bool requestChatReply(World& w, int who, const std::string& playerText, uint32_t nowMs);
    bool chatPending() const { return chatPending_; }
    PersonalitySystem& personalities() { return people_; }
    const PersonalitySystem& personalities() const { return people_; }
    RelationshipEngine& relationships() { return rel_; }
    const RelationshipEngine& relationships() const { return rel_; }
    EmotionEngine& emotions() { return emo_; }
    const EmotionEngine& emotions() const { return emo_; }
    CompanionMemory& memory() { return mem_; }
    const CompanionMemory& memory() const { return mem_; }
    DialogueManager& dialogue() { return dlg_; }
    const DialogueManager& dialogue() const { return dlg_; }

    uint32_t profileHash() const { return profileHash_; }
    uint32_t eventsProcessed() const { return eventsProcessed_; }
    uint32_t dialogueLines() const { return dialogueLines_; }
    uint32_t emotesSent() const { return emotesSent_; }
    const std::string& lastError() const { return lastError_; }

    // Serialized state (relationship + personality sidecars) for tests and the status screen.
    std::string relationshipBlob() const { return rel_.serialize(profileHash_); }
    std::string personalityBlob() const { return people_.serialize(profileHash_); }

private:
    void handleEvent(World& w, const WorldEvent& e, uint32_t nowMs);
    void archiveEvent(World& w, const WorldEvent& e);
    void scheduleReaction(World& w, const WorldEvent& e, uint32_t nowMs);
    void archiveConversation(int who, uint8_t participants, const char* text, uint32_t nowMs,
                             uint8_t importance);
    bool buildChatSystem(World& w, int who, const std::string& playerText, std::string* system);
    void finishChat(World& w, uint32_t nowMs);
    void runChatGeneration();
    static void chatThreadEntry(void* arg);
    bool loadState();
    bool saveState();

    std::string savePath_, profileKey_;
    uint32_t profileHash_ = 0;
    uint32_t eventsProcessed_ = 0;
    uint32_t dialogueLines_ = 0, emotesSent_ = 0;
    uint32_t nextMusingMs_ = 0;
    uint32_t lastStateSaveMs_ = 0;
    uint32_t savedChanges_ = 0;
    int musingTurn_ = 0;
    uint32_t heals_[4] = {};
    uint32_t rescues_[4] = {};
    bool active_ = false;

    TacticalPolicy* tactical_ = nullptr;
    BrandonSLM* slm_ = nullptr;
    bool chatPending_ = false;
    int chatWho_ = -1;
    uint32_t chatStartMs_ = 0;
    std::vector<uint16_t> chatPrefix_, chatSuffix_;
    std::string chatReply_;
    std::atomic<bool> chatThreadDone_{false};
    void* chatThread_ = nullptr;
    bool chatThreadStarted_ = false;
    std::string chatQueuedText_;
    int chatQueuedWho_ = -1;
    PersonalitySystem people_;
    RelationshipEngine rel_;
    EmotionEngine emo_;
    CompanionMemory mem_;
    DialogueManager dlg_;
    std::string lastError_;
};

}  // namespace offline
}  // namespace w3n

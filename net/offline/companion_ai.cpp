// companion_ai.cpp — event fan-out, archival, dialogue scheduling and sidecars.
#include "companion_ai.hpp"

#include <cstdio>
#include <cstring>
#include <vector>

#include "offline_core.hpp"
#include "tactical_gru.hpp"
#include "movement/human_movement.hpp"
#include "emotions/emote_resolver.hpp"
#include "slm/brandon_slm.hpp"
#ifdef __3DS__
#include <3ds.h>
#endif

namespace w3n {
namespace offline {

namespace {

std::string readFile(const std::string& path) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return std::string();
    std::fseek(f, 0, SEEK_END);
    const long n = std::ftell(f);
    if (n <= 0 || n > 64 * 1024) { std::fclose(f); return std::string(); }
    std::string out((size_t)n, '\0');
    std::rewind(f);
    const size_t got = std::fread(&out[0], 1, out.size(), f);
    std::fclose(f);
    return got == out.size() ? out : std::string();
}

bool writeAtomic(const std::string& path, const std::string& blob) {
    const std::string tmp = path + ".tmp";
    std::FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) return false;
    const bool ok = std::fwrite(blob.data(), 1, blob.size(), f) == blob.size();
    std::fflush(f);
    std::fclose(f);
    if (!ok) { std::remove(tmp.c_str()); return false; }
    const std::string bak = path + ".bak";
    std::remove(bak.c_str());
    std::rename(path.c_str(), bak.c_str());   // absent on first run: that is fine
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        std::remove(tmp.c_str());
        return false;
    }
    return true;
}

std::string characterName(const World& w, int index) {
    if (index <= 0) return w.playerProfile().name.empty() ? "you" : w.playerProfile().name;
    const CharacterProfile& p = w.botProfile(index - 1);
    return p.name.empty() ? std::string("companion") : p.name;
}

std::string itemName(const World& w, uint32_t entry) {
    const WorldData* d = w.data();
    if (d) if (const ItemTemplate* t = d->item(entry)) return t->name;
    return std::string("item ") + std::to_string(entry);
}

std::string questName(const World& w, uint32_t id) {
    const WorldData* d = w.data();
    if (d)
        for (const QuestDef& q : d->quests)
            if (q.id == id) return q.title;
    return std::string("quest ") + std::to_string(id);
}

std::string creatureName(const World& w, uint32_t entry) {
    const WorldData* d = w.data();
    if (d) if (const CreatureTemplate* t = d->creature(entry)) return t->name;
    return std::string("enemy");
}

bool partyInCombat(const World& w) {
    if (const Entity* p = w.player()) if (p->victim) return true;
    for (int i = 0; i < kMaxParty; ++i) {
        if (!w.companionInParty(i)) continue;
        const Entity* b = w.bot(i);
        if (b && b->victim) return true;
    }
    return false;
}

}  // namespace

bool CompanionAI::begin(World& w, const char* savePath, const char* profileKey, uint32_t nowMs,
                        std::string* err) {
    if (active_) end(w);
    savePath_ = savePath ? savePath : "offline_profile.w3d";
    profileKey_ = profileKey ? profileKey : "vanilla";
    profileHash_ = aiHash(profileKey_.c_str()) ^ (aiHash(savePath_.c_str()) * 16777619u) ^ 0x57334F46u;
    if (!profileHash_) profileHash_ = 1;
    eventsProcessed_ = dialogueLines_ = emotesSent_ = 0;
    lastStateSaveMs_ = nowMs;
    musingTurn_ = 0;
    std::memset(heals_, 0, sizeof heals_);
    std::memset(rescues_, 0, sizeof rescues_);
    chatPending_ = false;
    chatWho_ = -1;
    chatReply_.clear();
    chatSuffix_.clear();
    chatQueuedText_.clear();
    chatQueuedWho_ = -1;
    chatThreadDone_ = false;
    chatThreadStarted_ = false;
    chatThread_ = nullptr;
    lastError_.clear();

    people_.configure(w);
    rel_.configure(w);
    emo_.reset();
    HumanMovementController::reset();
    dlg_.reset();
    dlg_.setLanguage(&w.language());
    // The archive is optional: a failed SD write must never stop the offline world.
    mem_.begin(savePath_.c_str(), profileHash_, err);
    if (!mem_.active() && err && err->empty()) *err = mem_.lastError();

    loadState();
    savedChanges_ = rel_.changes();
    if (tactical_) tactical_->resetStates();
    nextMusingMs_ = nowMs + 32000 + (profileHash_ & 0x7FFFu);
    active_ = true;
    // A short greeting makes the companions feel present without spamming the chat log.
    dlg_.queue((int)((profileHash_ >> 4) & 3u), 4, nowMs + 1500, "greet", nullptr, profileHash_,
               0x1F);
    return true;
}

void CompanionAI::end(World& w) {
    (void)w;
    if (!active_) return;
#ifdef __3DS__
    if (chatThreadStarted_ && chatThread_) {
        if (!chatThreadDone_.load()) threadJoin((Thread)chatThread_, U64_MAX);
        threadFree((Thread)chatThread_);
        chatThread_ = nullptr;
    }
#endif
    chatThreadStarted_ = false;
    chatPending_ = false;
    chatWho_ = -1;
    chatReply_.clear();
    chatSuffix_.clear();
    chatQueuedText_.clear();
    chatQueuedWho_ = -1;
    saveState();
    mem_.end();
    dlg_.reset();
    dlg_.setLanguage(nullptr);
    active_ = false;
}

void CompanionAI::pump(World& w, uint32_t nowMs) {
    if (!active_) return;
    WorldEvent e;
    int drained = 0;
    while (drained < kAiEventQueue && w.aiEvents().poll(e)) {
        handleEvent(w, e, nowMs);
        ++drained;
        ++eventsProcessed_;
    }
    emo_.update(nowMs);
}

void CompanionAI::update(World& w, uint32_t nowMs) {
    if (!active_) return;
    pump(w, nowMs);

    // A player chat reply has priority over autonomous dialogue. On the 3DS it runs on a worker
    // thread, so the render loop stays responsive while a token is being computed.
    if (chatPending_) {
#ifdef __3DS__
        if (chatThreadStarted_) {
            if (!chatThreadDone_.load()) return;
            if (chatThread_) {
                threadJoin((Thread)chatThread_, U64_MAX);
                threadFree((Thread)chatThread_);
                chatThread_ = nullptr;
            }
            chatThreadStarted_ = false;
            finishChat(w, nowMs);
        } else {
            // Thread creation failed at request time; finishChat already provided a template.
            finishChat(w, nowMs);
        }
#else
        if (!slm_ || !slm_->busy()) {
            finishChat(w, nowMs);
        } else {
            slm_->step();
            if (!slm_->busy()) finishChat(w, nowMs);
        }
#endif
        return;
    }

    // An occasional out-of-combat musing is the only "free" dialogue the system initiates.
    if (nowMs >= nextMusingMs_ && !partyInCombat(w) && w.lowestPartyHealthFraction() > 0.55f) {
        const int who = (musingTurn_ + (int)((profileHash_ >> 8) & 3u)) & 3;
        ++musingTurn_;
        dlg_.queue(who, 0, nowMs, "idle", nullptr, profileHash_ ^ (uint32_t)musingTurn_, 0x1F);
        nextMusingMs_ = nowMs + 38000 + ((profileHash_ >> (musingTurn_ & 7)) & 0x3FFFu);
    }

    DialogueLine line;
    if (dlg_.update(w, people_, emo_, rel_, mem_, nowMs, &line) && line.who >= 0) {
        w.say(line.who, line.text.c_str());
        ++dialogueLines_;
        // World::say publishes AiCompanionSpoke only when the line actually passed its cooldowns;
        // the next pump archives exactly what was said, so there is no duplicate.
        if (line.emote && isVerifiedEmote(line.emote) && w.lowestPartyHealthFraction() >= 0.35f) {
            if (w.sendEmote(line.who, line.emote, nowMs)) {
                emo_.markEmote(line.who, nowMs);
                ++emotesSent_;
            }
        }
    }

    // One emotion-driven emote per frame at most; the gate inside EmotionEngine enforces the
    // 9 s / per-emotion cooldowns and suppresses cosmetic animation during critical moments.
    for (int i = 0; i < 4; ++i) {
        uint32_t id = 0;
        if (!emo_.wantsEmote(i, w, nowMs, &id)) continue;
        if (w.sendEmote(i, id, nowMs)) {
            emo_.markEmote(i, nowMs);
            ++emotesSent_;
        }
        break;
    }

    if (nowMs - lastStateSaveMs_ > 60000 && rel_.changes() != savedChanges_) {
        lastStateSaveMs_ = nowMs;
        saveState();
        savedChanges_ = rel_.changes();
    }
}

void CompanionAI::archiveConversation(int who, uint8_t participants, const char* text,
                                      uint32_t nowMs, uint8_t importance) {
    if (!text || !*text) return;
    mem_.append(MemoryConversation, who, participants, aiHashN(text, 32), text, importance, nowMs);
}

void CompanionAI::handleEvent(World& w, const WorldEvent& e, uint32_t nowMs) {
    people_.onEvent(e, w);
    rel_.onEvent(e, w, people_);
    emo_.onEvent(e, w, people_, rel_);
    archiveEvent(w, e);
    scheduleReaction(w, e, nowMs);

    if (tactical_) {
        if (e.type == AiPlayerDied || e.type == AiEncounterTransition) {
            tactical_->resetStates();
        } else if (e.type == AiBotDied) {
            const int who = people_.indexOf(e.target);
            if (who >= 0) tactical_->resetState(who);
        } else if (e.type == AiCompanionChanged) {
            const int who = people_.indexOf(e.target);
            if (who >= 0) tactical_->resetState(who);
        } else if (e.type == AiCombatEnded) {
            // A major encounter transition: clear stale recurrent state instead of carrying a
            // five-minute-old hidden vector into the next pull.
            tactical_->resetStates();
        }
    }
}

void CompanionAI::archiveEvent(World& w, const WorldEvent& e) {
    if (!mem_.active()) return;
    const int src = people_.indexOf(e.source);   // 0..3 or -1
    const int tgt = people_.indexOf(e.target);
    char text[128];
    switch (e.type) {
        case AiPlayerChat: {
            std::snprintf(text, sizeof text, "You: %.80s", e.text);
            mem_.append(MemoryConversation, -1, 0x01, aiHashN(e.text, 32), text, AiImportNormal,
                        e.timeMs);
            break;
        }
        case AiCompanionSpoke: {
            if (src < 0) break;
            std::snprintf(text, sizeof text, "%s: %.78s", characterName(w, src + 1).c_str(), e.text);
            mem_.append(MemoryConversation, src, 0x1F, aiHashN(e.text, 32), text, AiImportMinor,
                        e.timeMs);
            break;
        }
        case AiBotDied: {
            if (tgt < 0) break;
            std::snprintf(text, sizeof text, "%s fell in battle.", characterName(w, tgt + 1).c_str());
            mem_.append(MemoryEpisode, tgt, 0x1F, aiHash("death"), text, AiImportMajor, e.timeMs);
            break;
        }
        case AiPlayerDied: {
            std::snprintf(text, sizeof text, "The party lost %s.", characterName(w, 0).c_str());
            mem_.append(MemoryEpisode, -1, 0x1F, aiHash("death"), text, AiImportCritical, e.timeMs);
            break;
        }
        case AiResurrected: {
            const int who = people_.indexOf(e.source);
            if (who < 0) break;
            std::snprintf(text, sizeof text, "%s returned to the fight.",
                          characterName(w, who + 1).c_str());
            mem_.append(MemoryEpisode, who, 0x1F, aiHash("resurrect"), text, AiImportMinor,
                        e.timeMs);
            break;
        }
        case AiBossDefeated: {
            const std::string name = creatureName(w, e.data);
            std::snprintf(text, sizeof text, "The party defeated %s.", name.c_str());
            mem_.append(MemoryEpisode, -1, 0x1F, aiHash(name.c_str()), text, AiImportCritical,
                        e.timeMs);
            mem_.append(MemoryRelationship, -1, 0x1F, aiHash(name.c_str()), text, AiImportMajor,
                        e.timeMs);
            break;
        }
        case AiQuestCompleted: {
            const std::string name = questName(w, e.data);
            std::snprintf(text, sizeof text, "Completed quest %s.", name.c_str());
            mem_.append(MemoryEpisode, -1, 0x1F, aiHash(name.c_str()), text, AiImportMajor,
                        e.timeMs);
            mem_.append(MemoryRelationship, -1, 0x1F, aiHash("quest"), text, AiImportNormal,
                        e.timeMs);
            break;
        }
        case AiLevelUp: {
            const int who = people_.indexOf(e.source);
            std::snprintf(text, sizeof text, "%s reached level %d.",
                          characterName(w, who + 1).c_str(), (int)e.value);
            mem_.append(MemoryEpisode, who, 0x1F, aiHash("level"), text, AiImportMajor, e.timeMs);
            break;
        }
        case AiLoot: {
            if (src < 0) break;
            const std::string name = itemName(w, e.data);
            std::snprintf(text, sizeof text, "%s looted %s.", characterName(w, src + 1).c_str(),
                          name.c_str());
            mem_.append(MemoryEpisode, src, 0x1F, aiHash(name.c_str()), text,
                        e.data && e.value > 0 ? AiImportMinor : AiImportTrivial, e.timeMs);
            break;
        }
        case AiEquipped: {
            if (src < 0) break;
            const std::string name = itemName(w, e.data);
            std::snprintf(text, sizeof text, "%s equipped %s.",
                          characterName(w, src + 1).c_str(), name.c_str());
            mem_.append(MemoryPreference, src, 0x1F, aiHash(name.c_str()), text, AiImportMinor,
                        e.timeMs);
            break;
        }
        case AiRescue: {
            if (tgt >= 0) {
                std::snprintf(text, sizeof text, "%s saved %s.",
                              src >= 0 ? characterName(w, src + 1).c_str() : "You",
                              characterName(w, tgt + 1).c_str());
                mem_.append(MemoryRelationship, src >= 0 ? src : tgt, 0x1F, aiHash("rescue"), text,
                            AiImportMajor, e.timeMs);
            }
            if (src >= 0 && ++rescues_[src] % 2 == 0) {
                std::snprintf(text, sizeof text, "%s keeps saving the party.",
                              characterName(w, src + 1).c_str());
                mem_.append(MemoryPreference, src, 0x1F, aiHash("rescue"), text, AiImportNormal,
                            e.timeMs);
            }
            break;
        }
        case AiProtected: {
            if (src < 0) break;
            const int healer = tgt >= 0 ? tgt : (int)e.value - 1;
            std::snprintf(text, sizeof text, "%s pulled a mob off %s.",
                          characterName(w, src + 1).c_str(),
                          healer >= 0 ? characterName(w, healer + 1).c_str() : "the healer");
            mem_.append(MemoryRelationship, src, 0x1F, aiHash("protect"), text, AiImportMajor,
                        e.timeMs);
            break;
        }
        case AiHeal: {
            if (src < 0) break;
            if (++heals_[src] % 8 == 0) {
                std::snprintf(text, sizeof text, "%s has healed the party %u times.",
                              characterName(w, src + 1).c_str(), heals_[src]);
                mem_.append(MemoryPreference, src, 0x1F, aiHash("heal"), text, AiImportMinor,
                            e.timeMs);
            }
            break;
        }
        default:
            break;
    }
}

void CompanionAI::scheduleReaction(World& w, const WorldEvent& e, uint32_t nowMs) {
    const int src = people_.indexOf(e.source);
    const int tgt = people_.indexOf(e.target);
    const uint32_t seq = e.seq;
    switch (e.type) {
        case AiCombatStarted:
            if (seq % 5u < 2u) {
                dlg_.queue(0, 3, nowMs + 350, "combat", nullptr, aiHash("combat"), 0x1F);
                dlg_.queue(1, 1, nowMs + 1500, "combat", nullptr, aiHash("combat"), 0x1F);
            }
            break;
        case AiHeal:
            if (tgt >= 0 && tgt != src && seq % 4u == 0)
                dlg_.queue(tgt, 1, nowMs + 700, "heal", nullptr, aiHash("heal"), 0x1F);
            break;
        case AiRescue:
            if (tgt >= 0) dlg_.queue(tgt, 7, nowMs + 200, "rescue", nullptr, aiHash("rescue"), 0x1F);
            break;
        case AiProtected:
            if (tgt >= 0) dlg_.queue(1, 4, nowMs + 600, "rescue", nullptr, aiHash("protect"), 0x1F);
            break;
        case AiBotDied:
            dlg_.queue((seq & 3u) == 0 ? 1 : 0, 6, nowMs + 900, "death", nullptr,
                       aiHash("death"), 0x1F);
            break;
        case AiPlayerDied:
            dlg_.queue(1, 8, nowMs + 600, "death", nullptr, aiHash("death"), 0x1F);
            break;
        case AiBossDefeated:
            dlg_.queue(0, 6, nowMs + 500, "victory", nullptr, aiHash("victory"), 0x1F);
            break;
        case AiQuestCompleted:
            dlg_.queue(0, 4, nowMs + 400, "quest", nullptr, aiHash("quest"), 0x1F);
            break;
        case AiLevelUp:
            if (src >= 0) dlg_.queue(src, 3, nowMs + 500, "victory", nullptr, aiHash("level"), 0x1F);
            break;
        case AiLoot:
            if (src >= 0) dlg_.queue(src, 1, nowMs + 600, "loot", nullptr, aiHash("loot"), 0x1F);
            break;
        case AiCombatEnded:
            if (seq % 3u == 0) dlg_.queue(0, 2, nowMs + 700, "victory", nullptr, aiHash("victory"), 0x1F);
            break;
        default:
            break;
    }
}

bool CompanionAI::buildChatSystem(World& w, int who, const std::string& playerText,
                                 std::string* system) {
    if (!slm_ || who < 0 || who >= 4) return false;
    // Shared prefix: the same system text for every companion. The speaker's identity is placed
    // in the user turn, so the KV prefix stays valid when the player addresses someone else.
    *system = "You are a World of Warcraft party companion. Answer in one short sentence and stay in character.";
    (void)w;
    (void)playerText;
    return true;
}

void CompanionAI::chatThreadEntry(void* arg) {
    static_cast<CompanionAI*>(arg)->runChatGeneration();
}

void CompanionAI::runChatGeneration() {
    chatReply_.clear();
    if (!slm_) { chatThreadDone_ = true; return; }
    slm_->beginCached(chatPrefix_, chatSuffix_, 12, 0.7f, 40);
    while (slm_->busy()) {
        slm_->step();
#ifdef __3DS__
        // Yield to the render/main thread after every token. Prefill is still several seconds,
        // but the game stays responsive instead of appearing frozen.
        svcSleepThread(500000);   // 0.5 ms
#endif
    }
    chatReply_ = slm_->text();
    chatThreadDone_ = true;
}

bool CompanionAI::requestChatReply(World& w, int who, const std::string& playerText,
                                   uint32_t nowMs) {
    if (!slm_ || !slm_->ready() || playerText.empty()) return false;
    if (who < 0 || who >= 4) who = 0;
    // One generation at a time. Keep the newest message instead of silently dropping it: a real
    // conversation often sends the next line while the previous answer is still being generated.
    if (chatPending_) {
        chatQueuedText_ = playerText;
        chatQueuedWho_ = who;
        return true;
    }
    std::string system;
    if (!buildChatSystem(w, who, playerText, &system)) return false;
    const CompanionPersonality& p = people_.personality(who);
    std::string speakerTurn = std::string(p.name) + " (" + p.archetype + "): " + playerText;
    slm_->buildChatPrefix(system, &chatPrefix_);
    slm_->buildChatSuffix(speakerTurn, &chatSuffix_);
    if (chatSuffix_.empty()) return false;
    chatWho_ = who;
    chatStartMs_ = nowMs;
    chatReply_.clear();
    chatThreadDone_ = false;
    chatThreadStarted_ = false;
    chatPending_ = true;
#ifdef __3DS__
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    // Lower priority than the main/render thread: generation must never starve rendering.
    chatThread_ = threadCreate(chatThreadEntry, this, 32 * 1024, prio + 4, -1, false);
    if (chatThread_) {
        chatThreadStarted_ = true;
        if (FILE* tf = std::fopen("sdmc:/3ds/w3dproto/slm_thread.txt", "a")) {
            std::fprintf(tf, "thread started prio=%ld stack=32768\n", (long)(prio + 4));
            std::fclose(tf);
        }
    } else {
        if (FILE* tf = std::fopen("sdmc:/3ds/w3dproto/slm_thread.txt", "a")) {
            std::fprintf(tf, "threadCreate FAILED prio=%ld\n", (long)(prio + 4));
            std::fclose(tf);
        }
        // No worker thread: do not freeze the game with synchronous 5 tok/s inference.
        static const char* kFallback[4] = {
            "I am here. Speak plainly.", "I am listening.",
            "You have my attention. Briefly.", "Make it worth my time."};
        chatReply_ = kFallback[who & 3];
        finishChat(w, nowMs);
        return true;
    }
#else
    // PC/test path: run one incremental step per update, but start the cached sequence here.
    slm_->beginCached(chatPrefix_, chatSuffix_, 12, 0.7f, 40);
#endif
    return true;
}

void CompanionAI::finishChat(World& w, uint32_t nowMs) {
    if (!chatPending_) return;
    std::string reply = chatReply_.empty() && slm_ ? slm_->text() : chatReply_;
    reply = DialogueManager::sanitize(reply, 140);
    if (reply.empty() || reply.find("<|") != std::string::npos) {
        static const char* kFallback[4] = {
            "I am here. Speak plainly.", "I am listening.",
            "You have my attention. Briefly.", "Make it worth my time."};
        reply = kFallback[chatWho_ & 3];
    }
    if (chatWho_ >= 0 && chatWho_ < 4) {
        w.speakNow(chatWho_, reply);
        char buf[160];
        std::snprintf(buf, sizeof buf, "%s: %s", characterName(w, chatWho_ + 1).c_str(),
                      reply.c_str());
        archiveConversation(chatWho_, 0x1F, buf, nowMs, AiImportNormal);
#ifdef __3DS__
        if (FILE* rf = std::fopen("sdmc:/3ds/w3dproto/slm_reply.txt", "w")) {
            std::fprintf(rf, "who=%d gen=%d prefill_ms=%u gen_ms=%u gen_tps=%.2f cache=%d reply=%s\n",
                         chatWho_, slm_ ? slm_->generatedCount() : 0,
                         slm_ ? slm_->prefillMs() : 0, slm_ ? slm_->generationMs() : 0,
                         slm_ ? slm_->generationTokensPerSecond() : 0.0f,
                         slm_ && slm_->prefixCached() ? 1 : 0, reply.c_str());
            std::fclose(rf);
        }
        if (FILE* bf = std::fopen("sdmc:/3ds/w3dproto/slm_bench.txt", "a")) {
            std::fprintf(bf, "who=%d gen=%d prefill_ms=%u gen_ms=%u gen_tps=%.2f cache=%d reply=%s\n",
                         chatWho_, slm_ ? slm_->generatedCount() : 0,
                         slm_ ? slm_->prefillMs() : 0, slm_ ? slm_->generationMs() : 0,
                         slm_ ? slm_->generationTokensPerSecond() : 0.0f,
                         slm_ && slm_->prefixCached() ? 1 : 0, reply.c_str());
            std::fclose(bf);
        }
#endif
    }
    chatPending_ = false;
    chatWho_ = -1;
    chatReply_.clear();
    chatSuffix_.clear();
    chatThreadStarted_ = false;
    chatThread_ = nullptr;
    // Start the next queued player line, if one arrived during this generation.
    if (!chatQueuedText_.empty()) {
        const std::string next = chatQueuedText_;
        const int nextWho = chatQueuedWho_;
        chatQueuedText_.clear();
        chatQueuedWho_ = -1;
        requestChatReply(w, nextWho, next, nowMs);
    }
}

void CompanionAI::noteIgnoredRequest(World& w, int companionIndex, uint32_t nowMs) {    (void)w;
    if (companionIndex < 0 || companionIndex >= 4) return;
    rel_.noteIgnoredRequest(companionIndex, nowMs);
    const char* name = people_.personality(companionIndex).name;
    char text[96];
    std::snprintf(text, sizeof text, "%s felt ignored after a request.", name);
    mem_.append(MemoryRelationship, companionIndex, 0x1F, aiHash("ignored"), text, AiImportNormal,
                nowMs);
    dlg_.queue(companionIndex, 5, nowMs + 1200, "idle", text, aiHash("ignored"), 0x1F);
}

bool CompanionAI::loadState() {
    bool ok = false;
    const std::string relPath = savePath_ + ".rel";
    std::string blob = readFile(relPath);
    if (!blob.empty() && rel_.deserialize(blob, profileHash_)) {
        ok = true;
    } else {
        blob = readFile(relPath + ".bak");
        if (!blob.empty() && rel_.deserialize(blob, profileHash_)) {
            ok = true;
        } else if (!blob.empty()) {
            std::remove(relPath.c_str());
        }
    }
    const std::string perPath = savePath_ + ".per";
    std::string per = readFile(perPath);
    if (!per.empty() && people_.deserialize(per, profileHash_)) {
        ok = true;
    } else {
        per = readFile(perPath + ".bak");
        if (!per.empty() && people_.deserialize(per, profileHash_)) ok = true;
    }
    return ok;
}

bool CompanionAI::saveState() {
    bool ok = writeAtomic(savePath_ + ".rel", rel_.serialize(profileHash_));
    ok = writeAtomic(savePath_ + ".per", people_.serialize(profileHash_)) && ok;
    return ok;
}

}  // namespace offline
}  // namespace w3n

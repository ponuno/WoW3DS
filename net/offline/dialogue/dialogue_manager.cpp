// dialogue_manager.cpp — the scheduler, prompt builder, templates and text hygiene.
#include "dialogue_manager.hpp"

#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>

#include "../offline_core.hpp"
#include "../party_lang.hpp"
#include "../personality/companion_personality.hpp"
#include "../personality/relationship_engine.hpp"
#include "../emotions/emotion_engine.hpp"
#include "../emotions/emote_resolver.hpp"
#include "../memory/companion_memory.hpp"

namespace w3n {
namespace offline {

namespace {

struct ScenarioDef {
    const char* key;
    // one line per companion index, two variants
    const char* lines[4][2];
};

const ScenarioDef kScenarios[] = {
    {"combat", {
        {"Tank has it. Burn it down.", "On me. Keep it off the healer."},
        {"I have you. Stay in range.", "Healing. Watch your feet."},
        {"I'll burn it from here.", "Target marked. Starting the cast."},
        {"Flanks are clear.", "I have the runner."}}},
    {"victory", {
        {"Good fight. Reform.", "That's how it's done."},
        {"Everyone is breathing. Good.", "Patch up and move."},
        {"Efficient. I approve.", "Not bad at all."},
        {"Clean kill.", "They never saw the angle."}}},
    {"heal", {
        {"Thanks. I needed that.", "Good heal."},
        {"You're patched up.", "Stay with me; I have more."},
        {"Much better.", "Adequate. Thank you."},
        {"Appreciated.", "I'm good. Keep moving."}}},
    {"rescue", {
        {"You saved my hide. I owe you.", "That was close."},
        {"I thought we lost you.", "Don't scare me like that."},
        {"That was almost tragic.", "I'll remember that."},
        {"Good save. I'll cover you.", "Close one."}}},
    {"death", {
        {"We lost one. Reset.", "Fall back and regroup."},
        {"I couldn't reach them.", "Regroup. We try again."},
        {"That went badly.", "We need a better plan."},
        {"Bad pull. Reset.", "Regroup. No heroics."}}},
    {"quest", {
        {"Objective complete. Good work.", "That's done."},
        {"A good deed. Let's continue.", "Well done, all."},
        {"Competence. Refreshing.", "That was almost elegant."},
        {"Done cleanly.", "One less problem."}}},
    {"loot", {
        {"Good find.", "That will help."},
        {"A useful blessing.", "Take what you need."},
        {"I could use that.", "Not bad."},
        {"Nice.", "I'll take the next one."}}},
    {"idle", {
        {"Quiet. I don't trust it.", "Where to next?"},
        {"Take a moment. We earned it.", "Everyone all right?"},
        {"I could be studying.", "This scenery is adequate."},
        {"Tracks here. Something passed.", "I'll watch the road."}}},
    {"greet", {
        {"Ready when you are.", "Lead the way."},
        {"Good to see you.", "I'm here."},
        {"You're late. Or early.", "Let's not waste the daylight."},
        {"I'm with you.", "Point the way."}}},
};
const ScenarioDef* findScenario(const char* key) {
    if (!key) return nullptr;
    for (const ScenarioDef& s : kScenarios)
        if (std::strcmp(s.key, key) == 0) return &s;
    return nullptr;
}

// Case-insensitive search used only for emote-suggestion validation.
bool hasWord(const char* text, const char* word) {
    if (!text || !word || !*word) return false;
    const size_t n = std::strlen(word);
    for (const char* p = text; *p; ++p) {
        if (!std::isalpha((unsigned char)*p)) continue;
        size_t i = 0;
        while (i < n && p[i] &&
               std::tolower((unsigned char)p[i]) == std::tolower((unsigned char)word[i]))
            ++i;
        if (i == n && !std::isalpha((unsigned char)p[n])) return true;
    }
    return false;
}

}  // namespace

void DialogueManager::reset() {
    for (Item& i : queue_) i = Item();
    for (int w = 0; w < 4; ++w) {
        lastHead_[w] = 0;
        for (int i = 0; i < 4; ++i) last_[w][i] = Spoken();
    }
    nextGenerateMs_ = 0;
    generated_ = fallbacks_ = dropped_ = lastGenerationMs_ = 0;
    lastError_.clear();
}

bool DialogueManager::queue(int who, uint8_t priority, uint32_t dueMs, const char* scenario,
                            const char* context, uint32_t tag, uint8_t participants) {
    if (who < 0 || who >= 4 || !scenario) return false;
    Item* slot = nullptr;
    for (Item& i : queue_)
        if (!i.used) { slot = &i; break; }
    if (!slot) {
        Item* lowest = &queue_[0];
        for (Item& i : queue_)
            if (i.used && i.priority < lowest->priority) lowest = &i;
        if (priority <= lowest->priority) {
            ++dropped_;
            return false;
        }
        slot = lowest;
        ++dropped_;
    }
    *slot = Item();
    slot->used = true;
    slot->who = who;
    slot->priority = priority;
    slot->dueMs = dueMs;
    slot->tag = tag;
    slot->participants = participants;
    std::snprintf(slot->scenario, sizeof slot->scenario, "%s", scenario);
    if (context) std::snprintf(slot->context, sizeof slot->context, "%s", context);
    return true;
}

std::string DialogueManager::sanitize(const std::string& text, int maxChars) {
    std::string out;
    out.reserve(text.size());
    bool space = false;
    bool inTag = false;
    for (char c : text) {
        if (c == '<') { inTag = true; continue; }
        if (c == '>') { inTag = false; continue; }
        if (inTag) continue;
        const unsigned char u = (unsigned char)c;
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
        if (u < 32 || u > 126) continue;
        if (c == ' ') {
            if (out.empty() || space) continue;
            space = true;
        } else {
            space = false;
        }
        out.push_back(c);
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '.' || out.back() == ',')) {
        if (out.back() == '.') break;   // keep a final full stop
        out.pop_back();
    }
    if (out.size() > 1 && out.back() == ' ') out.pop_back();
    if ((int)out.size() > maxChars) {
        out.resize((size_t)maxChars);
        const size_t cut = out.find_last_of(" ,.;:!?");
        if (cut != std::string::npos && cut > (size_t)maxChars / 2) out.resize(cut);
        while (!out.empty() && out.back() == ' ') out.pop_back();
    }
    if (!out.empty() && out[0] >= 'a' && out[0] <= 'z') out[0] = (char)(out[0] - 'a' + 'A');
    return out;
}

uint32_t DialogueManager::suggestedEmote(const std::string& text) {
    if (text.empty()) return 0;
    int n = 0;
    const VerifiedEmote* list = verifiedEmotes(&n);
    for (int i = 0; i < n; ++i)
        if (hasWord(text.c_str(), list[i].name)) return list[i].id;
    static const char* kSemantic[] = {"happy", "excited", "grateful", "surprised", "sad",
                                      "confident", "curious", "angry", "worried", "affectionate"};
    for (const char* s : kSemantic)
        if (hasWord(text.c_str(), s)) return EmoteResolver::resolveSuggestion(s);
    return 0;
}

bool DialogueManager::buildPrompt(const World& w, const PersonalitySystem& people,
                                  const EmotionEngine& emotions, const RelationshipEngine& rel,
                                  const CompanionMemory& memory, const Item& item, uint32_t nowMs,
                                  std::string* prompt) const {
    const CompanionPersonality& p = people.personality(item.who);
    prompt->clear();
    *prompt += "<";
    *prompt += item.scenario[0] ? item.scenario : "idle";
    *prompt += ">";
    *prompt += emotionName(emotions.dominant(item.who));
    *prompt += " <bot><";
    *prompt += p.archetype;
    *prompt += "><";
    *prompt += p.style;
    *prompt += "> ";

    MemoryContext ctx;
    buildMemoryContext(memory, item.who, item.tag, nowMs, &ctx);
    for (int i = 0; i < ctx.count && prompt->size() < 260; ++i) {
        *prompt += ctx.lines[i];
        *prompt += " | ";
    }
    if (item.context[0] && prompt->size() < 300) {
        *prompt += item.context;
        *prompt += " | ";
    }
    if (prompt->size() < 340) {
        *prompt += "you feel ";
        *prompt += emotionName(emotions.dominant(item.who));
        *prompt += " toward them. ";
    }
    // Relationship context is one short clause, not a dump.
    if (prompt->size() < 380) {
        const Entity* player = w.player();
        (void)player;
        char relbuf[96];
        std::snprintf(relbuf, sizeof relbuf, "trust %d respect %d.",
                      rel.get(item.who + 1, 0, RelTrust), rel.get(item.who + 1, 0, RelRespect));
        *prompt += relbuf;
    }
    *prompt += " <bot><";
    *prompt += p.archetype;
    *prompt += "><";
    *prompt += p.style;
    *prompt += ">";
    return true;
}

std::string DialogueManager::fallback(const World& w, const PersonalitySystem& people,
                                      const EmotionEngine& emotions, const Item& item) const {
    (void)w;
    const ScenarioDef* s = findScenario(item.scenario);
    if (!s) s = findScenario("idle");
    const int who = (item.who >= 0 && item.who < 4) ? item.who : 0;
    // The emotion may pick a different family than the event scenario.
    const uint8_t emo = emotions.dominant(who);
    const ScenarioDef* alt = nullptr;
    if (emo == EmotionSad) alt = findScenario("death");
    else if (emo == EmotionGrateful) alt = findScenario("rescue");
    else if (emo == EmotionHappy || emo == EmotionExcited) alt = findScenario("victory");
    if (alt && (item.priority < 6 || !s)) s = alt;
    const uint32_t pick = item.tag ^ (item.dueMs / 1000u) ^ (uint32_t)who * 2654435761u;
    std::string out = s->lines[who & 3][(pick >> 3) & 1u];
    (void)people;
    return sanitize(out, 96);
}

bool DialogueManager::duplicate(int who, const std::string& text, uint32_t nowMs) const {
    if (who < 0 || who >= 4) return true;
    const uint32_t h = aiHash(text.c_str());
    for (int i = 0; i < 4; ++i) {
        const Spoken& s = last_[who][i];
        if (s.hash == h && nowMs >= s.ms && nowMs - s.ms < 20000) return true;
    }
    return false;
}

void DialogueManager::rememberLine(int who, const std::string& text, uint32_t nowMs) {
    if (who < 0 || who >= 4) return;
    Spoken& s = last_[who][lastHead_[who]];
    s.hash = aiHash(text.c_str());
    s.ms = nowMs ? nowMs : 1;
    lastHead_[who] = (lastHead_[who] + 1) % 4;
}

bool DialogueManager::update(World& w, const PersonalitySystem& people,
                             const EmotionEngine& emotions, const RelationshipEngine& rel,
                             const CompanionMemory& memory, uint32_t nowMs, DialogueLine* out) {
    if (!out) return false;
    out->text.clear();
    out->who = -1;
    out->emote = 0;

    // Choose the highest-priority due item; ties go to the oldest.
    Item* best = nullptr;
    for (Item& i : queue_) {
        if (!i.used || nowMs < i.dueMs) continue;
        if (!best || i.priority > best->priority ||
            (i.priority == best->priority && i.dueMs < best->dueMs))
            best = &i;
    }
    if (!best) return false;

    const Entity* p = w.player();
    bool combat = p && p->victim;
    for (int i = 0; i < kMaxParty && !combat; ++i) {
        const Entity* b = w.bot(i);
        if (b && b->victim) combat = true;
    }

    std::string text;
    bool usedModel = false;
    if (language_ && language_->loaded() && !combat && nowMs >= nextGenerateMs_) {
        std::string prompt;
        buildPrompt(w, people, emotions, rel, memory, *best, nowMs, &prompt);
        const auto t0 = std::chrono::steady_clock::now();
        std::string generated;
        const uint32_t seed = aiHash(prompt.c_str()) ^ (nowMs / 1000u) ^ ((uint32_t)best->who << 16);
        if (language_->generate(prompt, &generated, seed ? seed : 1, 90, &lastError_)) {
            text = sanitize(generated, 90);
            usedModel = !text.empty();
        }
        lastGenerationMs_ = (uint32_t)std::chrono::duration<double, std::milli>(
                                std::chrono::steady_clock::now() - t0).count();
        nextGenerateMs_ = nowMs + 2500;
    }
    if (!usedModel) {
        text = fallback(w, people, emotions, *best);
        ++fallbacks_;
    }
    if (text.empty() || duplicate(best->who, text, nowMs)) {
        // A model line can be empty or a duplicate; always retry with the deterministic family.
        text = fallback(w, people, emotions, *best);
        if (usedModel) {
            usedModel = false;
            ++fallbacks_;
        } else {
            Item copy = *best;
            copy.dueMs += 977;
            text = fallback(w, people, emotions, copy);
        }
        if (text.empty() || duplicate(best->who, text, nowMs)) {
            best->used = false;
            ++dropped_;
            return false;
        }
    }

    out->who = best->who;
    out->priority = best->priority;
    out->emotion = emotions.dominant(best->who);
    out->tag = best->tag;
    out->participants = best->participants;
    out->text = text;
    out->emote = suggestedEmote(text);
    if (usedModel) ++generated_;
    rememberLine(best->who, text, nowMs);
    best->used = false;
    return true;
}

}  // namespace offline
}  // namespace w3n

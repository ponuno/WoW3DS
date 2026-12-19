// party_brain.cpp - P7.2 command understanding, grounding and conversational memory.
#include "party_brain.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "offline_core.hpp"
#include "party_lang.hpp"

namespace w3n {
namespace offline {

namespace {

std::string lower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

std::string normalize(const std::string& in) {
    std::string s;
    s.reserve(in.size() + 2);
    s += ' ';
    for (char c : in) {
        const unsigned char u = (unsigned char)c;
        if (std::isalnum(u) || c == '\'' || c == '-') s += (char)std::tolower(u);
        else s += ' ';
    }
    s += ' ';
    // collapse runs of spaces
    std::string out;
    out.reserve(s.size());
    bool sp = false;
    for (char c : s) {
        if (c == ' ') { if (!sp) out += c; sp = true; }
        else { out += c; sp = false; }
    }
    return out;
}

bool has(const std::string& s, const char* phrase) { return s.find(phrase) != std::string::npos; }

bool any(const std::string& s, std::initializer_list<const char*> phrases) {
    for (const char* p : phrases) if (has(s, p)) return true;
    return false;
}

std::string after(const std::string& s, const char* phrase) {
    size_t p = s.find(phrase);
    if (p == std::string::npos) return std::string();
    p += std::strlen(phrase);
    while (p < s.size() && s[p] == ' ') ++p;
    return s.substr(p);
}

std::string trimWords(std::string s) {
    const char* drop[] = {" the ", " a ", " an ", " your ", " my ", " old ", " new ", " that ", " this "};
    for (const char* d : drop) {
        size_t p;
        while ((p = s.find(d)) != std::string::npos) s.erase(p, std::strlen(d) - 1);
    }
    while (!s.empty() && s.front() == ' ') s.erase(s.begin());
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}

// Greetings and thanks are simple social intents; the tiny character model tends to answer them
// with a command acknowledgement from the corpus ("On it", "Understood"). These intents therefore
// use the deterministic personality templates, and model output is accepted only when it actually
// fits the intent. Generic chat/joke lines reject command acknowledgements as non-sequiturs.
bool socialReplyFits(PartyIntent intent, const std::string& out, const std::string& playerText) {
    if (out.size() < 2) return false;
    const std::string low = lower(out);
    if (low == lower(playerText)) return false;
    if (intent == PartyIntent::Greet)
        return any(low, {" hello", " hi ", " hey", "greet", "good to see", "welcome", "well met",
                         "morning", "evening", "good day", "i am here", "at your service"});
    if (intent == PartyIntent::Thanks)
        return any(low, {" welcome", "glad", "anytime", "any time", "no problem", "pleasure",
                         "honor", "that is what", "of course"});
    static const char* kAcks[] = {"on it", "understood", "following", "holding", "assisting",
                                  "right away", "moving with you", "ready when you are", "yes sir",
                                  "as you say"};
    for (const char* a : kAcks)
        if (low.find(a) != std::string::npos) return false;
    return true;
}

const char* kClass[4] = {"warrior", "priest", "mage", "rogue"};
const char* kPers[4] = {"confident", "supportive", "sarcastic", "opportunistic"};

int numAfter(const std::string& s, const char* phrase, int def) {
    const std::string rest = after(s, phrase);
    for (size_t i = 0; i < rest.size(); ++i) {
        if (std::isdigit((unsigned char)rest[i])) {
            int v = 0;
            while (i < rest.size() && std::isdigit((unsigned char)rest[i])) { v = v * 10 + (rest[i] - '0'); ++i; }
            return v;
        }
    }
    return def;
}

bool isSingleTarget(PartyIntent i) {
    switch (i) {
        case PartyIntent::StatusMana: case PartyIntent::StatusHealth: case PartyIntent::StatusGear:
        case PartyIntent::StatusBag: case PartyIntent::ExplainAttack: case PartyIntent::GiveJunk:
        case PartyIntent::GiveItem: case PartyIntent::TakeItem: case PartyIntent::EquipItem:
        case PartyIntent::UnequipItem: case PartyIntent::AutoOn: case PartyIntent::AutoOff:
        case PartyIntent::AutoToggle: case PartyIntent::RoleTank: case PartyIntent::RoleHealer:
        case PartyIntent::RoleDps: case PartyIntent::RoleCaster: case PartyIntent::RoleNext:
        case PartyIntent::Ready: case PartyIntent::Joke: case PartyIntent::Mode: return true;
        default: return false;
    }
}

const ItemInstance* findBagItem(const World& w, int who, const std::string& phrase, uint64_t* id) {
    const CharacterProfile& p = w.botProfile(who);
    const std::string want = trimWords(phrase);
    for (int s = 0; s < kBagSlots; ++s) {
        const uint64_t iid = p.bagIds[(size_t)s];
        if (!iid) continue;
        const ItemInstance* it = w.item(iid);
        if (!it || !w.data()) continue;
        const ItemTemplate* t = w.data()->item(it->entry);
        if (!t) continue;
        const std::string nm = lower(t->name);
        if (want.empty() || nm.find(want) != std::string::npos || want.find(nm) != std::string::npos) {
            if (id) *id = iid;
            return it;
        }
    }
    return nullptr;
}

std::string itemName(const World& w, uint32_t entry) {
    if (w.data()) if (const ItemTemplate* t = w.data()->item(entry)) return t->name;
    return "item";
}

}  // namespace

void PartyBrain::reset() {
    for (Memory& m : mem_) m = Memory();
    for (int i = 0; i < 4; ++i) eventCd_[i] = 0;
    for (std::string& s : lastEvent_) s.clear();
}

const char* PartyBrain::personality(int who) const {
    if (who < 0 || who >= 4) return kPers[0];
    return kPers[who];
}

const char* PartyBrain::className(int who) const {
    if (who < 0 || who >= 4) return kClass[0];
    return kClass[who];
}

int PartyBrain::resolveWho(const std::string& text) const {
    if (any(text, {" everyone ", " party ", " all of you ", " guys ", " team "})) return -1;
    // Explicit names win over class/role words: "Brom, switch to healer" addresses Brom.
    if (has(text, " brom ")) return 0;
    if (has(text, " elara ")) return 1;
    if (has(text, " mira ")) return 2;
    if (has(text, " rik ")) return 3;
    if (has(text, " warrior ") || has(text, " tank ")) return 0;
    if (has(text, " priest ") || has(text, " healer ")) return 1;
    if (has(text, " mage ") || has(text, " caster ")) return 2;
    if (has(text, " rogue ") || has(text, " dps ")) return 3;
    return -1;
}

PartyParse PartyBrain::parse(const std::string& raw, const World& w) const {
    (void)w;
    PartyParse p;
    const std::string s = normalize(raw);
    p.who = resolveWho(s);
    if (s.find(" everyone ") != std::string::npos || s.find(" party ") != std::string::npos) p.who = -1;

    auto set = [&](PartyIntent i, float c = 0.95f) { p.intent = i; p.confidence = c; };
    // Specific questions and management first; generic combat words come later.
    if (has(s, " why ") && any(s, {" attack", " damage", " dps", " hit", " fighting"})) set(PartyIntent::ExplainAttack);
    else if (has(s, " mana") || has(s, " out of mana") || has(s, " mana check")) set(PartyIntent::StatusMana);
    else if (any(s, {" how much health", " how is your health", " are you hurt", " your health", " hp"})) set(PartyIntent::StatusHealth);
    else if (any(s, {" show your gear", " your gear", " equipment", " wearing", " stats ", " gear "})) set(PartyIntent::StatusGear);
    else if (any(s, {" my bags", " what do i have", " my inventory", " items "}) || s == " items ") set(PartyIntent::Items);
    else if (any(s, {" junk", " shinies", " empty your bags", " clear your bags", " hand over the loot", " hand over your junk", " old gear"})) set(PartyIntent::GiveJunk);
    else if (any(s, {" show your bag", " your bag", " inventory", " what do you have", " what are you carrying", " bag "})) set(PartyIntent::StatusBag);
    else if (has(s, " give me ") || has(s, " hand me ")) {
        p.item = trimWords(after(s, " give me "));
        if (p.item.empty()) p.item = trimWords(after(s, " hand me "));
        if (p.item.empty() || has(s, " junk") || has(s, " everything") || has(s, " all ")) set(PartyIntent::GiveJunk);
        else set(PartyIntent::GiveItem, 0.8f);
    }
    else if (has(s, " take ") && has(s, " from ")) {
        p.item = trimWords(after(s, " take "));
        set(PartyIntent::TakeItem, 0.75f);
    }
    else if (has(s, " auto ") || has(s, " auto-equip")) {
        if (has(s, " off") || has(s, " stop")) set(PartyIntent::AutoOff);
        else if (has(s, " on") || has(s, " start")) set(PartyIntent::AutoOn);
        else set(PartyIntent::AutoToggle);
    }
    else if (has(s, " unequip")) set(PartyIntent::UnequipItem);
    else if (has(s, " equip ") || has(s, " wear ")) {
        p.item = trimWords(after(s, has(s, " equip ") ? " equip " : " wear "));
        set(PartyIntent::EquipItem, 0.85f);
    }
    else if (has(s, " role ") && has(s, " next")) set(PartyIntent::RoleNext);
    else if (any(s, {" switch to ", " become the ", " role ", " go healer", " go tank", " go dps", " heal from now on"})) {
        if (has(s, " healer") || has(s, " heal ")) set(PartyIntent::RoleHealer);
        else if (has(s, " tank") || has(s, " warrior")) set(PartyIntent::RoleTank);
        else if (has(s, " caster") || has(s, " mage")) set(PartyIntent::RoleCaster);
        else set(PartyIntent::RoleDps);
    }
    else if (has(s, " loot rate")) { p.number = (uint32_t)numAfter(s, " loot rate ", 100); set(PartyIntent::LootRate); }
    else if (has(s, " loot mode") || has(s, " loot smart") || has(s, " smart loot") || has(s, " loot manual") || has(s, " loot autonomous")) {
        if (has(s, " manual")) set(PartyIntent::LootManual);
        else if (has(s, " autonomous") || has(s, " auto loot")) set(PartyIntent::LootAutonomous);
        else set(PartyIntent::LootSmart);
    }
    else if (has(s, " loot rare")) set(has(s, " off") || has(s, " no") ? PartyIntent::LootRareOff : PartyIntent::LootRareOn);
    else if (any(s, {" fall back", " retreat", " run back", " pull out", " get out", " get back", " back off"})) set(PartyIntent::Retreat);
    else if (any(s, {" regroup", " everyone back", " gather up", " reset", " group up"})) set(PartyIntent::Regroup);
    else if (any(s, {" prepare", " get ready", " ready up", " buff up"})) set(PartyIntent::Prepare);
    else if (any(s, {" hold dps", " stop attacking", " ease off", " wait for the tank", " hold damage"})) set(PartyIntent::HoldDps);
    else if (any(s, {" release", " burn it down", " full dps", " go all out"})) set(PartyIntent::Release);
    else if (any(s, {" go passive", " passive mode", " passive", " do not attack", " dont attack"})) set(PartyIntent::Passive);
    else if (any(s, {" go defensive", " defensive mode", " defensive", " only fight if attacked"})) set(PartyIntent::Defensive);
    else if (has(s, " protect ") || has(s, " guard ")) { p.item = "healer"; set(PartyIntent::Defensive); }
    else if (any(s, {" go aggressive", " aggressive mode", " aggressive", " attack anything"})) set(PartyIntent::Aggressive);
    else if (any(s, {" follow me", " follow", " come with me", " stay close", " move with me"})) set(PartyIntent::Follow);
    else if (any(s, {" stay here", " hold this spot", " wait here", " do not move", " dont move", " stay put", " stay"})) set(PartyIntent::Stay);
    else if (any(s, {" heal me", " patch me up", " i need a heal", " save me", " top me off", " keep me alive", " heal"})) set(PartyIntent::HealMe);
    else if (has(s, " focus ")) {
        p.item = trimWords(after(s, " focus "));
        set(PartyIntent::Focus, 0.8f);
    }
    else if (has(s, " tank ") && has(s, " add")) {
        p.item = trimWords(after(s, " tank "));
        set(PartyIntent::Tank, 0.8f);
    }
    else if (any(s, {" attack my target", " attack", " assist", " help me kill", " help me", " engage", " take it down", " take that", " grab", " kill it", " kill that", " on that target"}))
        set(PartyIntent::Assist);
    else if (has(s, " mode ") && any(s, {" follow", " stay", " retreat"})) {
        p.item = has(s, " follow") ? "follow" : has(s, " stay") ? "stay" : "retreat";
        set(PartyIntent::Mode);
    }
    else if (has(s, " moon")) set(PartyIntent::Moon);
    else if (any(s, {" are you ready", " ready to go", " can we pull", " are you set", " status?", " ready"})) set(PartyIntent::Ready);
    else if (any(s, {" hello", " hi ", " good morning", " good evening", " morning", " you there", " hey "})) set(PartyIntent::Greet);
    else if (any(s, {" thanks", " thank you", " good save", " nice heal", " appreciate"})) set(PartyIntent::Thanks);
    else if (any(s, {" joke", " funny", " make me laugh", " say something funny"})) set(PartyIntent::Joke);
    else set(PartyIntent::Chat, 0.5f);

    // A single-target intent without a resolved companion is a clarification, never a guess.
    if (isSingleTarget(p.intent) && p.who < 0) p.ambiguous = true;
    // "attack" with no target and no explicit creature is still a valid group assist.
    if (p.intent == PartyIntent::Assist) p.ambiguous = false;
    return p;
}

std::string PartyBrain::fill(const std::string& tmpl, const World& w, int who, const PartyParse& p) const {
    std::string out = tmpl;
    const Entity* b = who >= 0 ? w.bot(who) : nullptr;
    const CharacterProfile& prof = w.botProfile(who < 0 ? 0 : who);
    int pct = 0;
    if (b) pct = b->maxPower ? (int)(b->power * 100 / (int)b->maxPower) : 0;
    auto rep = [&](const char* k, const std::string& v) {
        size_t at;
        while ((at = out.find(k)) != std::string::npos) out.replace(at, std::strlen(k), v);
    };
    rep("{pct}", std::to_string(pct));
    rep("{hp}", std::to_string(b && b->maxHp ? (int)(b->hp * 100 / (int)b->maxHp) : 0));
    rep("{name}", prof.name);
    rep("{count}", std::to_string(p.number));
    rep("{item}", p.item);
    rep("{state}", p.number ? std::to_string(p.number) : std::string("ready"));
    rep("{role}", "dps");
    rep("{target}", p.target ? "that target" : "no target");
    rep("{reason}", "I am moving into range.");
    return out;
}

bool PartyBrain::execute(World& w, const PartyParse& p, uint32_t nowMs, std::string* out, bool* acted) {
    *acted = false;
    Entity* player = w.player();
    Entity* b = (p.who >= 0 && p.who < 4) ? w.bot(p.who) : nullptr;
    const std::string fallback = lang_ ? lang_->templateFor("fallback", personality(p.who < 0 ? 0 : p.who), "Understood.")
                                      : "Understood.";
    auto ack = [&]() { if (out->empty()) *out = fallback; };
    switch (p.intent) {
        case PartyIntent::Follow: w.setAllPartyCommands(0, nowMs); *acted = true; ack(); return true;
        case PartyIntent::Stay: w.setAllPartyCommands(2, nowMs); *acted = true; ack(); return true;
        case PartyIntent::Assist: {
            w.setAllPartyCommands(1, nowMs);
            const uint64_t target = player ? player->target : 0;
            if (target) for (int i = 0; i < kMaxParty; ++i) if (w.companionInParty(i)) if (Entity* e = w.bot(i)) e->focusGuid = target;
            *acted = true; ack(); return true;
        }
        case PartyIntent::Retreat: w.setAllPartyCommands(3, nowMs); *acted = true; ack(); return true;
        case PartyIntent::Regroup: {
            w.setAllPartyCommands(0, nowMs);
            for (int i = 0; i < kMaxParty; ++i) if (w.companionInParty(i)) if (Entity* e = w.bot(i)) { e->victim = 0; e->focusGuid = 0; e->recoveringUntilMs = 0; }
            *acted = true; ack(); return true;
        }
        case PartyIntent::Prepare: {
            w.setAllPartyCommands(1, nowMs);
            for (int i = 0; i < kMaxParty; ++i) if (w.companionInParty(i)) if (Entity* e = w.bot(i)) { e->focusGuid = 0; e->holdDps = false; }
            *acted = true; ack(); return true;
        }
        case PartyIntent::HoldDps: {
            for (int i = 0; i < kMaxParty; ++i) if (w.companionInParty(i)) if (Entity* e = w.bot(i)) e->holdDps = (i != 0);
            *acted = true; ack(); return true;
        }
        case PartyIntent::Release: {
            for (int i = 0; i < kMaxParty; ++i) if (w.companionInParty(i)) if (Entity* e = w.bot(i)) e->holdDps = false;
            *acted = true; ack(); return true;
        }
        case PartyIntent::Passive: case PartyIntent::Defensive: case PartyIntent::Aggressive: {
            const uint8_t mode = p.intent == PartyIntent::Passive ? 0 : (p.intent == PartyIntent::Defensive ? 1 : 2);
            for (int i = 0; i < kMaxParty; ++i) {
                if (!w.companionInParty(i)) continue;
                Entity* e = w.bot(i);
                if (!e) continue;
                e->behavior = mode;
                e->tacticalMode = mode == 0 ? 0 : 1;
                e->victim = 0;
            }
            *acted = true; ack();
            if (p.intent == PartyIntent::Defensive && p.item == "healer") *out = "I will keep the healer safe.";
            return true;
        }
        case PartyIntent::HealMe: {
            if (!player) { *out = "You are not in the world."; return false; }
            if (w.companionInParty(1)) if (Entity* h = w.bot(1)) { h->victim = 0; h->focusGuid = player->guid; }
            *acted = true;
            *out = lang_ ? lang_->templateFor("ready", "supportive", "Healing you now.") : "Healing you now.";
            return true;
        }
        case PartyIntent::Focus: case PartyIntent::Tank: {
            if (!player) { *out = "You are not in the world."; return false; }
            uint64_t target = 0;
            float best = 1e9f;
            const std::string want = p.item.empty() ? std::string() : lower(p.item);
            if (w.data()) {
                for (int i = 0; i < kMaxEntities; ++i) {
                    Entity* e = w.byIndex(i);
                    if (!e || !e->used || e->objType != 3 || !e->alive()) continue;
                    const CreatureTemplate* ct = w.data()->creature(e->entry);
                    if (!ct) continue;
                    if (!want.empty() && lower(ct->name).find(want) == std::string::npos) continue;
                    const float d = w.distance(*player, *e);
                    if (d < best) { best = d; target = e->guid; }
                }
            }
            if (!target) { *out = "I see no such target."; return false; }
            for (int i = 0; i < kMaxParty; ++i) {
                if (!w.companionInParty(i)) continue;
                if (p.intent == PartyIntent::Tank && i != 0) continue;
                if (Entity* e = w.bot(i)) { e->focusGuid = target; e->tacticalMode = 1; }
            }
            *acted = true; ack(); return true;
        }
        case PartyIntent::GiveJunk: case PartyIntent::GiveItem: case PartyIntent::TakeItem: {
            if (p.who < 0) { *out = "Which companion?"; return false; }
            CharacterProfile& prof = w.botProfile(p.who);
            int moved = 0;
            if (p.intent == PartyIntent::GiveJunk) {
                for (int s = 0; s < kBagSlots; ++s) {
                    const uint64_t id = prof.bagIds[(size_t)s];
                    if (!id) continue;
                    if (w.transferItem(id, 0, nowMs)) ++moved;
                }
            } else {
                uint64_t id = 0;
                if (!findBagItem(w, p.who, p.item, &id)) { *out = "I do not carry that."; return false; }
                if (w.transferItem(id, 0, nowMs)) moved = 1;
            }
            if (!moved) { *out = "I have nothing to give."; return false; }
            *acted = true;
            std::string line = lang_ ? lang_->templateFor("give_junk_done", personality(p.who), "Gave you {count} items.") : "Gave you {count} items.";
            PartyParse pp = p;
            pp.number = (uint32_t)moved;
            *out = fill(line, w, p.who, pp);
            if (out->empty()) *out = "Trade is open.";
            return true;
        }
        case PartyIntent::EquipItem: {
            if (p.who < 0) { *out = "Which companion?"; return false; }
            uint64_t id = 0;
            if (!findBagItem(w, p.who, p.item, &id)) { *out = "I do not have that in my bag."; return false; }
            if (!w.equipFromBag(1 + p.who, id, nowMs)) { *out = "I cannot equip that."; return false; }
            *acted = true;
            *out = "Equipped " + itemName(w, w.item(id) ? w.item(id)->entry : 0) + ".";
            return true;
        }
        case PartyIntent::UnequipItem: {
            if (p.who < 0) { *out = "Which companion?"; return false; }
            CharacterProfile& prof = w.botProfile(p.who);
            for (int slot = 0; slot < 19; ++slot) {
                if (!prof.equipIds[(size_t)slot]) continue;
                if (w.unequipSlot(1 + p.who, (uint8_t)slot, nowMs)) { *acted = true; *out = "Unequipped it."; return true; }
                break;
            }
            *out = "Nothing to unequip.";
            return false;
        }
        case PartyIntent::AutoOn: case PartyIntent::AutoOff: case PartyIntent::AutoToggle: {
            if (p.who < 0) { *out = "Which companion?"; return false; }
            CharacterProfile& prof = w.botProfile(p.who);
            const bool on = p.intent == PartyIntent::AutoOn ? true :
                            p.intent == PartyIntent::AutoOff ? false : !prof.autoEquip;
            prof.autoEquip = on;
            *acted = true;
            std::string line = lang_ ? lang_->templateFor("auto_changed", personality(p.who), "Auto equip is {state}.") : "Auto equip is {state}.";
            PartyParse pp = p; pp.number = on ? 1 : 0;
            *out = fill(line, w, p.who, pp);
            if (out->find(" 1.") != std::string::npos) *out = "Auto equip is on.";
            else if (out->find(" 0.") != std::string::npos) *out = "Auto equip is off.";
            return true;
        }
        case PartyIntent::RoleTank: case PartyIntent::RoleHealer: case PartyIntent::RoleDps: case PartyIntent::RoleCaster: {
            if (p.who < 0) { *out = "Which companion?"; return false; }
            CharacterProfile& prof = w.botProfile(p.who);
            prof.role = p.intent == PartyIntent::RoleTank ? 0 : p.intent == PartyIntent::RoleHealer ? 1 :
                        p.intent == PartyIntent::RoleDps ? 2 : 3;
            if (Entity* e = w.bot(p.who)) e->botRole = prof.role;
            w.recalcStats(1 + p.who);
            if (Entity* e = w.bot(p.who)) {
                w.aiEvents().setTime(w.nowMs());
                w.aiEvents().publish(AiCompanionChanged, e->guid, e->guid);
            }
            *acted = true;
            std::string line = lang_ ? lang_->templateFor("role_changed", personality(p.who), "I will do it.") : "I will do it.";
            static const char* names[4] = {"tank", "healer", "dps", "caster"};
            const size_t at = line.find("{role}");
            if (at != std::string::npos) line.replace(at, 6, names[prof.role & 3]);
            *out = line;
            return true;
        }
        case PartyIntent::RoleNext: {
            if (p.who < 0) { *out = "Which companion?"; return false; }
            CharacterProfile& prof = w.botProfile(p.who);
            prof.role = (uint8_t)((prof.role + 1) & 3);
            if (Entity* e = w.bot(p.who)) e->botRole = prof.role;
            w.recalcStats(1 + p.who);
            if (Entity* e = w.bot(p.who)) {
                w.aiEvents().setTime(w.nowMs());
                w.aiEvents().publish(AiCompanionChanged, e->guid, e->guid);
            }
            *acted = true;
            static const char* names[4] = {"tank", "healer", "dps", "caster"};
            *out = prof.name + " is now " + names[prof.role & 3] + ".";
            return true;
        }
        case PartyIntent::LootManual: case PartyIntent::LootSmart: case PartyIntent::LootAutonomous: {
            LootSettings s = w.lootSettings();
            s.mode = p.intent == PartyIntent::LootManual ? 0 : (p.intent == PartyIntent::LootSmart ? 1 : 2);
            w.setLootSettings(s);
            *acted = true;
            *out = std::string("Loot mode: ") + (s.mode == 0 ? "manual." : s.mode == 1 ? "smart." : "autonomous.");
            return true;
        }
        case PartyIntent::LootRate: {
            if (p.number < 50 || p.number > 500) { *out = "Loot rate must be 50 to 500."; return false; }
            LootSettings s = w.lootSettings();
            s.equipmentRatePct = (uint16_t)p.number;
            w.setLootSettings(s);
            *acted = true;
            *out = "Loot rate: " + std::to_string(p.number) + "%.";
            return true;
        }
        case PartyIntent::LootRareOn: case PartyIntent::LootRareOff: {
            LootSettings s = w.lootSettings();
            s.allowRare = p.intent == PartyIntent::LootRareOn;
            w.setLootSettings(s);
            *acted = true;
            *out = s.allowRare ? "Companions may claim rare loot." : "Rare loot stays with you.";
            return true;
        }
        case PartyIntent::StatusMana: {
            if (!b) { *out = "I am not in the party."; return false; }
            *out = lang_ ? lang_->templateFor("status_mana", personality(p.who), "I have {pct}% mana.") : "I have {pct}% mana.";
            *out = fill(*out, w, p.who, p);
            return true;
        }
        case PartyIntent::StatusHealth: {
            if (!b) { *out = "I am not in the party."; return false; }
            *out = lang_ ? lang_->templateFor("status_health", personality(p.who), "I am at {hp}% health.") : "I am at {hp}% health.";
            *out = fill(*out, w, p.who, p);
            return true;
        }
        case PartyIntent::StatusGear: {
            if (!b) { *out = "I am not in the party."; return false; }
            const CharacterProfile& prof = w.botProfile(p.who);
            std::string line = prof.name + " wears:";
            int n = 0;
            for (int slot = 0; slot < 19 && n < 4; ++slot)
                if (const ItemInstance* it = w.item(prof.equipIds[(size_t)slot])) {
                    line += " " + itemName(w, it->entry);
                    ++n;
                }
            if (!n) line += " nothing.";
            *out = line;
            return true;
        }
        case PartyIntent::Items: {
            const CharacterProfile& prof = w.playerProfile();
            std::string line = "Your bags:";
            int n = 0;
            for (int slot = 0; slot < kBagSlots && n < 6; ++slot)
                if (const ItemInstance* it = w.item(prof.bagIds[(size_t)slot])) {
                    line += " " + itemName(w, it->entry);
                    ++n;
                }
            if (!n) line = "Your bags are empty.";
            *out = line;
            return true;
        }
        case PartyIntent::StatusBag: {
            if (!b) { *out = "I am not in the party."; return false; }
            const CharacterProfile& prof = w.botProfile(p.who);
            std::string line = prof.name + " carries:";
            int n = 0;
            for (int slot = 0; slot < kBagSlots && n < 4; ++slot)
                if (const ItemInstance* it = w.item(prof.bagIds[(size_t)slot])) {
                    line += " " + itemName(w, it->entry);
                    ++n;
                }
            if (!n) line += " nothing.";
            *out = line;
            return true;
        }
        case PartyIntent::ExplainAttack: {
            if (!b) { *out = "I am not in the party."; return false; }
            std::string why;
            if (!b->alive()) why = "I am dead. Bring me back.";
            else if (b->behavior == 0) why = "I am in passive mode.";
            else if (b->holdDps) why = "I am holding DPS.";
            else if (!b->victim) {
                const Entity* t = player ? w.entity(player->target) : nullptr;
                if (!t || !t->alive()) why = "You have no target.";
                else if (w.distance(*b, *t) > 30.0f) why = "That target is out of range. Move closer.";
                else if (b->powerType == 0 && b->maxPower && b->power * 100 < (int32_t)b->maxPower * 20) why = "I am low on mana.";
                else why = "I am moving into range.";
            } else if (b->castSpell) why = "I am casting.";
            else why = "I am on the target. The swing timer is running.";
            *out = lang_ ? lang_->templateFor("why_not_attacking", personality(p.who), why) : why;
            if (out->find("{reason}") != std::string::npos) *out = why;
            return true;
        }
        case PartyIntent::Ready: {
            if (!b) { *out = "I am not in the party."; return false; }
            const bool ready = b->alive() && (b->powerType != 0 || !b->maxPower || b->power * 100 >= (int32_t)b->maxPower * 25);
            *out = lang_ ? lang_->templateFor("ready", personality(p.who), ready ? "Ready." : "I need mana.") : (ready ? "Ready." : "I need mana.");
            return true;
        }
        case PartyIntent::Mode: {
            if (p.who < 0) { *out = "Which companion?"; return false; }
            const uint8_t m = p.item == "follow" ? 0 : (p.item == "stay" ? 2 : 3);
            w.setPartyCommand(p.who, m, nowMs);
            *acted = true;
            *out = std::string("Mode: ") + (p.item.empty() ? "assist" : p.item) + ".";
            return true;
        }
        case PartyIntent::Moon:
            *out = "The party acknowledges with a moon.";
            return true;
        case PartyIntent::Greet: case PartyIntent::Thanks: case PartyIntent::Joke: case PartyIntent::Chat:
            return true;   // handled by the generator / template fallback
        default:
            return true;
    }
}

std::string PartyBrain::generate(World& w, int who, const std::string& text, uint32_t nowMs, const char* scenario) {
    if (!lang_ || !lang_->loaded()) return std::string();
    const int idx = who < 0 ? 0 : who;
    std::string prompt = std::string("<") + scenario + ">\n";
    const Memory& m = mem_[idx];
    if (m.count > 0) {
        const Turn& t = m.turns[(m.head + 7) % 8];
        if (t.ms == 0 || nowMs - t.ms < 60000) {
            prompt += "Player: " + t.player + "\n";
            prompt += std::string("<bot><") + className(idx) + "><" + personality(idx) + "> " + t.bot + "\n";
        }
    }
    prompt += "Player: " + text + "\n";
    prompt += std::string("<bot><") + className(idx) + "><" + personality(idx) + "> ";
    const uint32_t seed = w.rng().next() | 1u;
    std::string out, err;
    if (!lang_->generate(prompt, &out, seed, 110, &err)) return std::string();
    if (out.size() < 2) return std::string();
    const std::string low = lower(out);
    if (low.find("player:") != std::string::npos || out.find('<') != std::string::npos) return std::string();
    return out;
}

void PartyBrain::remember(int who, const std::string& player, const std::string& bot, uint32_t nowMs) {
    const int idx = who < 0 ? 0 : (who > 3 ? 3 : who);
    Memory& m = mem_[idx];
    Turn& t = m.turns[m.head];
    t.player = player;
    t.bot = bot;
    t.ms = nowMs ? nowMs : 1;
    m.head = (m.head + 1) % 8;
    if (m.count < 8) ++m.count;
}

std::string PartyBrain::serialize() const {
    std::string out;
    auto clean = [](std::string s) {
        for (char& c : s) if (c == '|' || c == '\n' || c == '\r') c = ' ';
        return s;
    };
    for (int i = 0; i < 4; ++i) {
        const Memory& m = mem_[i];
        std::string player, bot;
        if (m.count > 0) {
            const Turn& t = m.turns[(m.head + 7) % 8];
            player = clean(t.player);
            bot = clean(t.bot);
        }
        out += std::to_string(i) + "|" + std::to_string(m.relationship) + "|" + player + "|" + bot + "\n";
    }
    return out;
}

void PartyBrain::deserialize(const std::string& blob) {
    reset();
    size_t a = 0;
    while (a < blob.size()) {
        size_t b = blob.find('\n', a);
        if (b == std::string::npos) b = blob.size();
        const std::string line = blob.substr(a, b - a);
        a = b + 1;
        std::vector<std::string> parts;
        size_t p = 0;
        while (p <= line.size() && parts.size() < 4) {
            size_t q = line.find('|', p);
            if (q == std::string::npos) q = line.size();
            parts.push_back(line.substr(p, q - p));
            p = q + 1;
        }
        if (parts.size() < 4) continue;
        const int who = std::atoi(parts[0].c_str());
        if (who < 0 || who > 3) continue;
        Memory& m = mem_[who];
        m.relationship = (uint32_t)std::max(0, std::atoi(parts[1].c_str()));
        if (!parts[2].empty() || !parts[3].empty()) {
            Turn& t = m.turns[0];
            t.player = parts[2];
            t.bot = parts[3];
            t.ms = 0;   // restored: usable once, no stale local timestamp
            m.count = 1;
            m.head = 1;
        }
    }
}

int PartyBrain::handle(World& w, const std::string& text, uint32_t nowMs, std::string* reply) {
    reply->clear();
    const PartyParse p = parse(text, w);
    if (p.ambiguous) {
        *reply = lang_ ? lang_->templateFor("clarify", personality(p.who < 0 ? 0 : p.who),
                                           "Which companion, and what should they do?")
                       : "Which companion, and what should they do?";
        remember(p.who, text, *reply, nowMs);
        return p.who;
    }
    std::string out;
    bool acted = false;
    execute(w, p, nowMs, &out, &acted);
    if (out.empty()) {
        const char* scenario = "social";
        if (w.player() && (w.player()->victim || (w.bot(0) && w.bot(0)->victim))) scenario = "combat";
        const int who = p.who < 0 ? 0 : p.who;
        if (p.intent == PartyIntent::Greet || p.intent == PartyIntent::Thanks) {
            // Greetings/thanks: deterministic personality lines. The model is not used here.
            const char* key = p.intent == PartyIntent::Greet ? "greet" : "thanks";
            if (lang_) out = lang_->templateFor(key, personality(who), "");
            if (out.empty())
                out = p.intent == PartyIntent::Greet ? "I am here. What do you need?"
                                                     : "You are welcome.";
        } else if (p.intent == PartyIntent::Chat || p.intent == PartyIntent::Joke) {
            out = generate(w, p.who, text, nowMs, scenario);
            if (!out.empty() && !socialReplyFits(p.intent, out, text)) out.clear();
            if (out.empty() && lang_) {
                const char* key = p.intent == PartyIntent::Joke ? "joke" : "fallback";
                out = lang_->templateFor(key, personality(who), "");
            }
            if (out.empty()) {
                static const char* kChat[4] = {
                    "I am here. Speak plainly.", "I am listening.",
                    "You have my attention. Briefly.", "Make it worth my time."};
                out = p.intent == PartyIntent::Joke ? "I am out of jokes." : kChat[who & 3];
            }
        }
        if (out.empty()) out = "Understood.";
    }
    *reply = out;
    remember(p.who, text, out, nowMs);
    return p.who;
}

bool PartyBrain::eventLine(World& w, int who, const std::string& intent, uint32_t nowMs, std::string* reply) {
    (void)w;
    if (who < 0 || who >= 4) return false;
    if (eventCd_[who] && nowMs - eventCd_[who] < 7000) return false;
    if (!lastEvent_[who].empty() && lastEvent_[who] == intent && nowMs - eventCd_[who] < 20000) return false;
    std::string out = lang_ ? lang_->templateFor(intent, personality(who), "") : "";
    if (out.empty()) return false;
    *reply = out;
    eventCd_[who] = nowMs ? nowMs : 1;
    lastEvent_[who] = intent;
    return true;
}

// ---------------------------------------------------------------- World hooks
// "/p invite <name>", "/p kick <name>", "/p group": the first word is a command, anything else is talk.
bool World::handleGroupChat(const std::string& text, uint32_t nowMs) {
    const size_t first = text.find_first_not_of(" \t");
    if (first == std::string::npos) return false;
    const std::string s = text.substr(first);
    const size_t sp = s.find_first_of(" \t");
    const std::string cmd = lower(s.substr(0, sp));
    std::string rest;
    if (sp != std::string::npos) {
        const size_t b = s.find_first_not_of(" \t", sp);
        if (b != std::string::npos) rest = s.substr(b);
    }
    auto say = [&](const std::string& msg) { emitText(SimEvent::Message, 0, msg.c_str()); };
    auto findBot = [&](const std::string& want) -> int {
        const std::string w = lower(want);
        if (w.empty()) return -1;
        for (int i = 0; i < kMaxParty; ++i) {
            const std::string n = lower(botProfile(i).name);
            if (!n.empty() && (n == w || n.compare(0, w.size(), w) == 0)) return i;
        }
        return -1;
    };
    if (cmd == "invite" || cmd == "inv") {
        if (rest.empty()) { say("Usage: /p invite <companion>"); return true; }
        const int i = findBot(rest);
        if (i < 0) say("No companion named '" + rest + "'. Hire one at an innkeeper first.");
        else if (companionInParty(i)) say(botProfile(i).name + " is already in your group.");
        else if (inviteCompanion(i, nowMs)) say(botProfile(i).name + " joins your group.");
        else say(botProfile(i).name + " cannot join the group.");
        return true;
    }
    if (cmd == "kick" || cmd == "dismiss") {
        if (rest.empty()) { say("Usage: /p kick <companion>"); return true; }
        const int i = findBot(rest);
        if (i < 0) say("No companion named '" + rest + "'.");
        else if (!companionInParty(i)) say(botProfile(i).name + " is not in your group.");
        else if (dismissCompanion(i, nowMs)) say(botProfile(i).name + " leaves your group.");
        else say(botProfile(i).name + " cannot leave the group.");
        return true;
    }
    if (cmd == "group" || cmd == "party" || cmd == "roster") {
        std::string line = "Group:";
        bool any = false;
        for (int i = 0; i < kMaxParty; ++i)
            if (companionInParty(i) && bot(i)) { line += " " + botProfile(i).name; any = true; }
        say(any ? line : std::string("Your group has no companions. /p invite <name> adds one."));
        return true;
    }
    return false;
}

void World::handlePartyChat(const std::string& text, uint32_t nowMs) {
    if (text.empty()) return;
    if (handleGroupChat(text, nowMs)) return;   // /p invite, /p kick, /p group
    aiEvents_.setTime(nowMs ? nowMs : now_);
    aiEvents_.publish(AiPlayerChat, player_ ? player_->guid : 0, 0, 0, 0, text.c_str());
    std::string reply;
    const int who = brain_.handle(*this, text, nowMs, &reply);
    if (!reply.empty()) speakNow(who, reply);
}

void World::speakNow(int who, const std::string& text) {
    if (text.empty()) return;
    // The event text buffer is bounded; chat lines are short by design.
    std::string line = text.substr(0, 150);
    if (who >= 0 && who < kMaxParty && bots_[who]) {
        aiEvents_.setTime(now_);
        aiEvents_.publish(AiCompanionSpoke, bots_[who]->guid, 0, 0, 0, line.c_str());
        emitText(SimEvent::Chat, bots_[who]->guid, line.c_str());
    } else if (bots_[0]) {
        aiEvents_.setTime(now_);
        aiEvents_.publish(AiCompanionSpoke, bots_[0]->guid, 0, 0, 0, line.c_str());
        emitText(SimEvent::Chat, bots_[0]->guid, line.c_str());
    }
}

}  // namespace offline
}  // namespace w3n

// offline_commands.cpp — P6-G party commands, P6-H TinyChat and P6-E companion management.
//
// All of it is deterministic: commands are parsed as plain text, dialogue is selected from fixed
// phrase tables with cooldowns and deduplication, and every management action goes through the same
// World item/equipment API as loot and combat.
#include "offline_core.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace w3n {
namespace offline {

namespace {

float dist2d(float ax, float ay, float bx, float by) {
    const float dx = ax - bx, dy = ay - by;
    return std::sqrt(dx * dx + dy * dy);
}

std::string lower(const std::string& s) {
    std::string o;
    o.reserve(s.size());
    for (char c : s) o += (char)std::tolower((unsigned char)c);
    return o;
}

// ChatIntent -> three short variants. Kept deliberately small so a 3DS chat line fits.
const char* kPhrases[ChatCount][3] = {
    {"Following.", "Right behind you.", "Moving with you."},                          // AckFollow
    {"Holding here.", "I'll stay put.", "Guarding this spot."},                        // AckStay
    {"Assisting.", "On your target.", "Ready to engage."},                             // AckAssist
    {"Falling back.", "Breaking off!", "Pulling out."},                                // AckRetreat
    {"Focusing that one.", "Marked target.", "I see it."},                             // AckFocus
    {"Ready when you are.", "Waiting for the pull.", "Prepared."},                     // AckPrepare
    {"Holding DPS.", "Easing off the target.", "Throttling down."},                    // AckHold
    {"Mana is low. Give me a moment.", "I need to recover.", "Running low on mana."},  // LowMana
    {"This is an upgrade. Thanks.", "I'll put this on.", "Better than mine."},         // Equipped
    {"Rare loot! Your call, boss.", "That one is yours.", "Fine drop."},               // RareLoot
    {"They're on me! Help.", "Tank, pick it up!", "I'm being hit!"},                   // HealerAttacked
    {"You're hurt. Healing you.", "Watch your health!", "Hold still."},                // PlayerLow
    {"I'm down...", "Need a res.", "I fell."},                                        // BotDied
    {"We wiped. Regroup.", "Everyone down. Let's reset.", "That went badly."},          // Wipe
    {"Ready to pull.", "Whenever you are.", "Let's go."},                              // ReadyPull
    {"I have them. Burn it down.", "Threat is mine.", "Engaged."},                     // Threat
    {"Level up! Well fought.", "Stronger already.", "That's the level."},               // Level
};

std::string itemNameOf(const WorldData* d, uint32_t entry) {
    if (const ItemTemplate* t = d ? d->item(entry) : nullptr) return t->name;
    return "Item " + std::to_string(entry);
}

uint8_t roleOfToken(const std::string& t) {
    if (t == "tank") return (uint8_t)Role::Tank;
    if (t == "healer" || t == "heal") return (uint8_t)Role::Healer;
    if (t == "caster" || t == "mage") return (uint8_t)Role::Caster;
    return (uint8_t)Role::Dps;
}

}  // namespace

void World::say(int botIndex, const char* text) {
    if (!text || botIndex < 0 || botIndex >= kMaxParty) return;
    if (!bots_[botIndex]) return;
    if (chatGroupCd_ && now_ - chatGroupCd_ < 2500) return;
    if (chatCd_[botIndex] && now_ - chatCd_[botIndex] < 6000) return;
    if (lastChatMs_[botIndex] && now_ - lastChatMs_[botIndex] < 20000 &&
        std::strncmp(lastChatText_[botIndex], text, sizeof(lastChatText_[botIndex]) - 1) == 0)
        return;
    chatGroupCd_ = now_ ? now_ : 1;
    chatCd_[botIndex] = now_ ? now_ : 1;
    lastChatMs_[botIndex] = now_ ? now_ : 1;
    std::strncpy(lastChatText_[botIndex], text, sizeof(lastChatText_[botIndex]) - 1);
    aiEvents_.setTime(now_);
    aiEvents_.publish(AiCompanionSpoke, bots_[botIndex]->guid, 0, 0, 0, text);
    emitText(SimEvent::Chat, bots_[botIndex]->guid, text);
}

void World::sayPhrase(int botIndex, uint8_t intent) {
    if (intent >= ChatCount) return;
    // P7.2: personality templates for the event lines that have package entries; otherwise the
    // P6 deterministic phrase table remains the fallback.
    const char* key = nullptr;
    switch (intent) {
        case ChatLowMana: key = "low_mana"; break;
        case ChatRareLoot: key = "rare_loot"; break;
        case ChatWipe: key = "wipe"; break;
        case ChatLevel: key = "level_up"; break;
        default: break;
    }
    if (key) {
        std::string line;
        if (brain_.eventLine(*this, botIndex, key, now_, &line)) { speakNow(botIndex, line); return; }
    }
    const int variant = (int)rng_.below(3);
    say(botIndex, kPhrases[intent][variant]);
}

void World::noteEquipped(int owner, uint32_t entry) {
    if (owner <= 0 || owner > kMaxParty) return;
    const ItemTemplate* t = data_ ? data_->item(entry) : nullptr;
    if (!t || t->quality < 2) return;
    sayPhrase(owner - 1, ChatEquipped);
}

void World::noteLootRare(int owner, uint32_t entry) {
    (void)owner;
    (void)entry;
    sayPhrase(1, ChatRareLoot);
}

namespace {

int findBotByName(const CharacterProfile* profiles, const std::string& token) {
    if (token.empty()) return -1;
    if (token.size() == 1 && token[0] >= '1' && token[0] <= '4') return token[0] - '1';
    const std::string t = lower(token);
    for (int i = 0; i < kMaxParty; ++i) {
        const std::string n = lower(profiles[1 + i].name);
        if (n == t || n.rfind(t, 0) == 0 || t.rfind(n, 0) == 0) return i;
    }
    return -1;
}

}  // namespace

void World::handleLegacyPartyChat(const std::string& raw, uint32_t nowMs) {
    (void)nowMs;
    std::string s;
    for (char c : raw) s += (char)std::tolower((unsigned char)c);
    size_t at = 0;
    while (at < s.size() && (s[at] == '!' || s[at] == '@' || s[at] == ' ')) ++at;
    s = s.substr(at);
    if (s.empty()) return;

    // Split into words.
    std::string w[8];
    int nw = 0;
    size_t p = 0;
    while (p < s.size() && nw < 8) {
        while (p < s.size() && s[p] == ' ') ++p;
        size_t q = p;
        while (q < s.size() && s[q] != ' ') ++q;
        if (q > p) w[nw++] = s.substr(p, q - p);
        p = q;
    }
    if (nw == 0) return;
    const std::string cmd = w[0];
    auto ack = [&](int bot, uint8_t intent) { sayPhrase(bot < 0 ? 0 : bot, intent); };
    auto line = [&](const std::string& t) { emitText(SimEvent::Message, player_ ? player_->guid : 0, t.c_str()); };

    // ---- group commands
    if (cmd == "follow") { setAllPartyCommands(0, now_); ack(0, ChatAckFollow); return; }
    if (cmd == "assist" || cmd == "attack") { setAllPartyCommands(1, now_); ack(0, ChatAckAssist); return; }
    if (cmd == "stay") { setAllPartyCommands(2, now_); ack(0, ChatAckStay); return; }
    if (cmd == "retreat" || (cmd == "fall" && nw > 1 && w[1] == "back")) {
        setAllPartyCommands(3, now_); ack(1, ChatAckRetreat); return;
    }
    if (cmd == "passive" || cmd == "defensive" || cmd == "aggressive") {
        for (int i = 0; i < kMaxParty; ++i) {
            Entity* b = bot(i);
            if (!b) continue;
            b->behavior = cmd == "passive" ? 0 : (cmd == "defensive" ? 1 : 2);
            b->tacticalMode = cmd == "passive" ? 0 : 1;
            b->victim = 0;
        }
        ack(0, cmd == "passive" ? ChatAckFollow : ChatAckAssist);
        return;
    }
    if (cmd == "regroup") {
        setAllPartyCommands(0, now_);
        for (int i = 0; i < kMaxParty; ++i)
            if (Entity* b = bot(i)) { b->victim = 0; b->focusGuid = 0; b->recoveringUntilMs = 0; }
        ack(1, ChatAckFollow);
        return;
    }
    if (cmd == "prepare") {
        setAllPartyCommands(1, now_);
        for (int i = 0; i < kMaxParty; ++i)
            if (Entity* b = bot(i)) { b->focusGuid = 0; b->holdDps = false; }
        ack(0, ChatAckPrepare);
        return;
    }
    if (cmd == "hold") {
        const bool dpsOnly = nw > 1 && w[1] == "dps";
        for (int i = 0; i < kMaxParty; ++i)
            if (Entity* b = bot(i)) b->holdDps = dpsOnly ? (i != 0) : true;
        ack(3, ChatAckHold);
        return;
    }
    if (cmd == "release" || cmd == "burn") {
        for (int i = 0; i < kMaxParty; ++i)
            if (Entity* b = bot(i)) b->holdDps = false;
        ack(2, ChatAckAssist);
        return;
    }
    if (cmd == "focus" || cmd == "tank") {
        if (nw < 2) { line("Usage: /p focus <part of a creature name>"); return; }
        std::string want;
        for (int i = 1; i < nw; ++i) { if (i > 1) want += ' '; want += w[i]; }
        uint64_t target = 0;
        float best = 1e9f;
        for (int i = 0; i < kMaxEntities; ++i) {
            Entity* e = byIndex(i);
            if (!e || !e->used || e->objType != 3 || !e->alive() || !data_) continue;
            const CreatureTemplate* t = data_->creature(e->entry);
            if (!t) continue;
            const std::string nm = lower(t->name);
            if (nm.find(want) == std::string::npos) continue;
            const float d = player_ ? dist2d(player_->x, player_->y, e->x, e->y) : 0.0f;
            if (d < best) { best = d; target = e->guid; }
        }
        if (!target) { line("No hostile matching '" + want + "'."); return; }
        const int idx = cmd == "tank" ? 0 : -1;
        for (int i = 0; i < kMaxParty; ++i) {
            if (idx >= 0 && i != idx) continue;
            if (Entity* b = bot(i)) { b->focusGuid = target; b->tacticalMode = 1; }
        }
        ack(cmd == "tank" ? 0 : 2, ChatAckFocus);
        return;
    }
    if (cmd == "heal" && nw > 1 && w[1] == "me") {
        if (Entity* h = bot(1)) { h->victim = 0; h->focusGuid = player_ ? player_->guid : 0; }
        ack(1, ChatHealerAttacked);
        return;
    }
    if (cmd == "moon") { line("The party acknowledges with a moon."); return; }

    // ---- loot policy (P6-C)
    if (cmd == "loot") {
        if (nw >= 3 && w[1] == "rate") {
            const int v = std::atoi(w[2].c_str());
            if (v < 50 || v > 500) { line("Loot rate must be between 50 and 500 (100 = Vanilla)."); return; }
            loot_.equipmentRatePct = (uint16_t)v;
            line("Equipment loot rate: " + std::to_string(v) + "%.");
            return;
        }
        if (nw >= 3 && w[1] == "mode") {
            if (w[2] == "manual") loot_.mode = 0;
            else if (w[2] == "smart" || w[2] == "auto") loot_.mode = 1;
            else if (w[2] == "autonomous") loot_.mode = 2;
            else { line("Loot mode: manual, smart or autonomous."); return; }
            line(std::string("Loot mode: ") + (loot_.mode == 0 ? "manual" : loot_.mode == 1 ? "smart auto" : "autonomous"));
            return;
        }
        if (nw >= 3 && w[1] == "rare") {
            loot_.allowRare = w[2] == "on" || w[2] == "yes" || w[2] == "1";
            line(std::string("Companions may claim rare equipment: ") + (loot_.allowRare ? "yes" : "no"));
            return;
        }
        line("Loot: /p loot rate <50-500>, /p loot mode manual|smart|autonomous, /p loot rare on|off.");
        return;
    }

    // ---- companion management (P6-E); item numbers are the bag slots shown by /p items
    if (cmd == "items") {
        std::string out = "Bags:";
        int shown = 0;
        const CharacterProfile& pp = profiles_[0];
        for (int i = 0; i < kBagSlots && shown < 6; ++i) {
            const ItemInstance* it = item(pp.bagIds[(size_t)i]);
            if (!it) continue;
            out += " " + std::to_string(i + 1) + "=" + itemNameOf(data_, it->entry);
            if (it->count > 1) out += "x" + std::to_string(it->count);
            ++shown;
        }
        if (!shown) out = "Your bags are empty.";
        line(out);
        return;
    }
    if (cmd == "gear" || cmd == "bag" || cmd == "stats") {
        if (nw < 2) { line("Usage: /p " + cmd + " <companion>"); return; }
        const int bi = findBotByName(profiles_, w[1]);
        if (bi < 0) { line("No companion named '" + w[1] + "'."); return; }
        CharacterProfile& p = profiles_[1 + bi];
        Entity* b = bot(bi);
        std::string out;
        char buf[120];
        if (cmd == "gear") {
            out = p.name + " gear:";
            for (int slot = 0; slot < 19; ++slot)
                if (const ItemInstance* it = item(p.equipIds[(size_t)slot]))
                    out += " " + itemNameOf(data_, it->entry);
            if (out.size() < 12) out = p.name + " wears nothing.";
        } else if (cmd == "bag") {
            out = p.name + " bag:";
            for (int i = 0; i < kBagSlots; ++i)
                if (const ItemInstance* it = item(p.bagIds[(size_t)i]))
                    out += " " + std::to_string(i + 1) + "=" + itemNameOf(data_, it->entry);
        } else if (b) {
            std::snprintf(buf, sizeof buf, "%s: level %u, hp %d/%u, power %d/%u, AP %d, armor %u, crit %u%%",
                          p.name.c_str(), (unsigned)p.level, b->hp, b->maxHp, b->power, b->maxPower, b->attackPower,
                          b->armor, (unsigned)b->critPct);
            out = buf;
        }
        line(out.substr(0, 150));
        return;
    }
    if (cmd == "give" || cmd == "take" || cmd == "equip" || cmd == "unequip" || cmd == "auto" || cmd == "role" ||
        cmd == "mode") {
        if (cmd == "role" && nw >= 3) {
            const int bi = findBotByName(profiles_, w[1]);
            if (bi < 0) { line("Unknown companion."); return; }
            uint8_t role = roleOfToken(w[2]);
            if (w[2] == "next") role = (uint8_t)((profiles_[1 + bi].role + 1) % 4);
            profiles_[1 + bi].role = role;
            if (Entity* b = bot(bi)) b->botRole = role;
            recalcStats(1 + bi);
            static const char* kRoles[4] = {"tank", "healer", "dps", "caster"};
            line(profiles_[1 + bi].name + " role: " + kRoles[role & 3] + ".");
            return;
        }
        if (cmd == "auto" && nw >= 3) {
            const int bi = findBotByName(profiles_, w[1]);
            if (bi < 0) { line("Unknown companion."); return; }
            bool on = w[2] == "on" || w[2] == "yes";
            if (w[2] == "toggle") on = !profiles_[1 + bi].autoEquip;
            profiles_[1 + bi].autoEquip = on;
            line(profiles_[1 + bi].name + " auto-equip " + (on ? "on." : "off."));
            return;
        }
        if (cmd == "mode" && nw >= 3) {
            const int bi = findBotByName(profiles_, w[1]);
            if (bi < 0) { line("Unknown companion."); return; }
            uint8_t m = 1;
            if (w[2] == "follow") m = 0;
            else if (w[2] == "stay") m = 2;
            else if (w[2] == "retreat") m = 3;
            setPartyCommand(bi, m, now_);
            line(profiles_[1 + bi].name + " mode: " + w[2] + ".");
            return;
        }
        if ((cmd == "give") && nw >= 3) {
            const int slot = std::atoi(w[1].c_str()) - 1;
            const int bi = findBotByName(profiles_, w[2]);
            if (bi < 0 || slot < 0 || slot >= kBagSlots) { line("Usage: /p give <bag slot> <companion>"); return; }
            const uint64_t id = profiles_[0].bagIds[(size_t)slot];
            if (!id) { line("That bag slot is empty."); return; }
            if (transferItem(id, 1 + bi, now_))
                line("Gave " + itemNameOf(data_, item(id) ? item(id)->entry : 0) + " to " + profiles_[1 + bi].name + ".");
            else
                line("No free bag slot for " + profiles_[1 + bi].name + ".");
            return;
        }
        if (cmd == "take" && nw >= 3) {
            const int bi = findBotByName(profiles_, w[1]);
            const int slot = std::atoi(w[2].c_str()) - 1;
            if (bi < 0 || slot < 0 || slot >= kBagSlots) { line("Usage: /p take <companion> <bag slot>"); return; }
            const uint64_t id = profiles_[1 + bi].bagIds[(size_t)slot];
            if (!id) { line("That bag slot is empty."); return; }
            if (transferItem(id, 0, now_)) line("Took the item from " + profiles_[1 + bi].name + ".");
            else line("Your bags are full.");
            return;
        }
        if (cmd == "equip" && nw >= 3) {
            const int bi = findBotByName(profiles_, w[1]);
            const int slot = std::atoi(w[2].c_str()) - 1;
            if (bi < 0 || slot < 0 || slot >= kBagSlots) { line("Usage: /p equip <companion> <bag slot>"); return; }
            const uint64_t id = profiles_[1 + bi].bagIds[(size_t)slot];
            if (!id) { line("That bag slot is empty."); return; }
            if (equipFromBag(1 + bi, id, now_)) line(profiles_[1 + bi].name + " equips " + itemNameOf(data_, item(id)->entry) + ".");
            else line("That item cannot be equipped (class, level or slot).");
            return;
        }
        if (cmd == "unequip" && nw >= 3) {
            const int bi = findBotByName(profiles_, w[1]);
            const int slot = std::atoi(w[2].c_str());
            if (bi < 0 || slot < 0 || slot > 18) { line("Usage: /p unequip <companion> <slot 0-18>"); return; }
            const bool ok = unequipSlot(1 + bi, (uint8_t)slot, now_);
            line(ok ? profiles_[1 + bi].name + " unequips the item." : "Cannot unequip (bag full or slot empty).");
            return;
        }
        line("Commands: /p give|take|equip|unequip|auto|role|bag|gear|stats|items.");
        return;
    }

    line("Party: follow, stay, assist, passive, defensive, aggressive, focus, tank, hold dps, regroup, prepare.");
}

}  // namespace offline
}  // namespace w3n

// companion_personality.cpp — the four archetypes and bounded personality drift.
#include "companion_personality.hpp"

#include <cstdio>
#include <cstring>

#include "../offline_core.hpp"

namespace w3n {
namespace offline {

namespace {

constexpr uint32_t kMagic = 0x53503357u;   // 'W3PS'
constexpr uint16_t kVersion = 1;
constexpr int kPayloadPerBot = 24;         // index/cls/role/pad + 6*i16 + events u32 + idHash u32
constexpr int kPayloadBytes = kPayloadPerBot * 4;
constexpr int kHeaderBytes = 16;
constexpr int16_t kExpressionLimit = 20;

uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t rd32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}
void wr16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
void wr32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

enum Archetype { ArchWarrior = 0, ArchPriest, ArchMage, ArchHunter, ArchRogue };

const uint8_t kBase[5][TraitCount] = {
    //              brave compassion humor curiosity independence sociability
    /*warrior*/   {85, 60, 70, 45, 55, 65},
    /*priest*/    {45, 90, 40, 55, 45, 75},
    /*mage*/      {55, 50, 80, 90, 75, 60},
    /*hunter*/    {70, 55, 60, 85, 90, 50},
    /*rogue*/     {65, 45, 65, 80, 90, 45},
};

const char* kArchName[5] = {"warrior", "priest", "mage", "hunter", "rogue"};
const char* kStyle[5] = {"confident", "caring", "sarcastic", "observant", "opportunistic"};

int archetypeFor(uint8_t cls, uint8_t role) {
    switch (cls) {
        case 1: return ArchWarrior;
        case 5: return ArchPriest;
        case 8: return ArchMage;
        case 3: return ArchHunter;
        case 4: return ArchRogue;
        default: break;
    }
    switch ((Role)role) {
        case Role::Tank: return ArchWarrior;
        case Role::Healer: return ArchPriest;
        case Role::Caster: return ArchMage;
        case Role::Dps: return ArchHunter;
        default: return ArchHunter;
    }
}

void copyName(char* dst, size_t n, const std::string& s) {
    std::snprintf(dst, n, "%s", s.c_str());
}

}  // namespace

uint32_t personalityChecksum(const uint8_t* data, size_t size) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < size; ++i) {
        h ^= data[i];
        h *= 16777619u;
    }
    return h;
}

void PersonalitySystem::reset() {
    for (int i = 0; i < 4; ++i) {
        people_[i] = CompanionPersonality();
        lastDriftMs_[i] = 0;
    }
    configured_ = false;
    checksum_ = 0;
}

void PersonalitySystem::configure(const World& w) {
    reset();
    for (int i = 0; i < 4; ++i) {
        CompanionPersonality& p = people_[i];
        p.botIndex = (uint8_t)i;
        const Entity* b = w.bot(i);
        p.guid = b ? b->guid : 0;
        const WorldData* d = w.data();
        const uint8_t cls = (d && i < kMaxParty) ? d->bots[(size_t)i].cls : 1;
        const uint8_t role = b ? b->botRole : 2;
        p.cls = cls;
        p.role = role;
        const int arch = archetypeFor(cls, role);
        std::snprintf(p.archetype, sizeof p.archetype, "%s", kArchName[arch]);
        std::snprintf(p.style, sizeof p.style, "%s", kStyle[arch]);
        copyName(p.name, sizeof p.name, w.botProfile(i).name);
        if (!p.name[0]) std::snprintf(p.name, sizeof p.name, "Companion%d", i + 1);
        const uint32_t idHash = aiHash(p.name);
        std::snprintf(p.id, sizeof p.id, "c%u_%08x", (unsigned)i, idHash);
        for (int t = 0; t < TraitCount; ++t) {
            p.base[t] = kBase[arch][t];
            p.expression[t] = 0;
        }
        p.events = 0;
    }
    configured_ = true;
}

const CompanionPersonality& PersonalitySystem::personality(int botIndex) const {
    static const CompanionPersonality kEmpty;
    return (botIndex >= 0 && botIndex < 4) ? people_[botIndex] : kEmpty;
}

int PersonalitySystem::indexOf(uint64_t guid) const {
    if (!guid) return -1;
    for (int i = 0; i < 4; ++i)
        if (people_[i].guid == guid) return i;
    return -1;
}

const CompanionPersonality* PersonalitySystem::byGuid(uint64_t guid) const {
    const int i = indexOf(guid);
    return i >= 0 ? &people_[i] : nullptr;
}

void PersonalitySystem::onEvent(const WorldEvent& e, const World& w) {
    if (!configured_) return;
    (void)w;
    auto drift = [&](int who, uint8_t trait, int delta) {
        if (who < 0 || who >= 4 || delta == 0) return;
        if (lastDriftMs_[who] && e.timeMs && e.timeMs - lastDriftMs_[who] < 1500) return;
        lastDriftMs_[who] = e.timeMs ? e.timeMs : 1;
        int v = (int)people_[who].expression[trait] + delta;
        if (v > kExpressionLimit) v = kExpressionLimit;
        if (v < -kExpressionLimit) v = -kExpressionLimit;
        people_[who].expression[trait] = (int16_t)v;
        ++people_[who].events;
    };

    switch (e.type) {
        case AiHeal: {
            const int src = indexOf(e.source);
            if (src >= 0) drift(src, TraitCompassion, 1);
            break;
        }
        case AiRescue: {
            const int src = indexOf(e.source);
            const int tgt = indexOf(e.target);
            if (src >= 0) drift(src, TraitCompassion, 2);
            if (tgt >= 0) drift(tgt, TraitCompassion, 1);
            break;
        }
        case AiCombatEnded:
            for (int i = 0; i < 4; ++i) drift(i, TraitBravery, 1);
            break;
        case AiBossDefeated:
            for (int i = 0; i < 4; ++i) { drift(i, TraitBravery, 2); drift(i, TraitSociability, 1); }
            break;
        case AiQuestCompleted:
            for (int i = 0; i < 4; ++i) drift(i, TraitCuriosity, 1);
            break;
        case AiBotDied:
        case AiAllyDied:
            for (int i = 0; i < 4; ++i) drift(i, TraitCompassion, 1);
            break;
        case AiProtected: {
            const int tank = indexOf(e.source);
            if (tank >= 0) drift(tank, TraitBravery, 1);
            break;
        }
        default:
            break;
    }
}

std::string PersonalitySystem::serialize(uint32_t profileHash) const {
    std::string out;
    out.resize(kHeaderBytes + kPayloadBytes);
    uint8_t* p = (uint8_t*)&out[0];
    std::memset(p, 0, out.size());
    wr32(p + 0, kMagic);
    wr16(p + 4, kVersion);
    wr16(p + 6, 4);
    wr32(p + 8, 0);   // checksum filled below
    wr32(p + 12, profileHash);
    size_t at = kHeaderBytes;
    for (int i = 0; i < 4; ++i) {
        const CompanionPersonality& c = people_[i];
        p[at + 0] = (uint8_t)i;
        p[at + 1] = c.cls;
        p[at + 2] = c.role;
        p[at + 3] = 0;
        for (int t = 0; t < TraitCount; ++t) wr16(p + at + 4 + t * 2, (uint16_t)c.expression[t]);
        wr32(p + at + 16, c.events);
        wr32(p + at + 20, aiHash(c.name));
        at += kPayloadPerBot;
    }
    wr32(p + 8, personalityChecksum(p + kHeaderBytes, kPayloadBytes));
    return out;
}

bool PersonalitySystem::deserialize(const std::string& blob, uint32_t profileHash) {
    if (blob.size() != (size_t)(kHeaderBytes + kPayloadBytes)) return false;
    const uint8_t* p = (const uint8_t*)blob.data();
    if (rd32(p) != kMagic || rd16(p + 4) != kVersion || rd16(p + 6) != 4) return false;
    if (rd32(p + 12) != profileHash) return false;   // profile isolation
    if (rd32(p + 8) != personalityChecksum(p + kHeaderBytes, kPayloadBytes)) return false;
    checksum_ = rd32(p + 8);
    size_t at = kHeaderBytes;
    for (int i = 0; i < 4; ++i) {
        const uint32_t nameHash = aiHash(people_[i].name);
        if (rd32(p + at + 20) == nameHash && p[at] == (uint8_t)i) {
            for (int t = 0; t < TraitCount; ++t) {
                int16_t v = (int16_t)rd16(p + at + 4 + t * 2);
                if (v > kExpressionLimit) v = kExpressionLimit;
                if (v < -kExpressionLimit) v = -kExpressionLimit;
                people_[i].expression[t] = v;
            }
            people_[i].events = rd32(p + at + 16);
        }
        at += kPayloadPerBot;
    }
    return true;
}

}  // namespace offline
}  // namespace w3n

// relationship_engine.cpp — verified, directional trust/affinity/respect/tension.
#include "relationship_engine.hpp"

#include <cstdio>
#include <cstring>

#include "../offline_core.hpp"
#include "companion_personality.hpp"

namespace w3n {
namespace offline {

namespace {

constexpr uint32_t kMagic = 0x4C523357u;   // 'W3RL'
constexpr uint16_t kVersion = 1;
constexpr int kValues = 5 * 5 * 4;
constexpr int kHeaderBytes = 20;
constexpr int kPayloadBytes = kValues * 2;
constexpr uint32_t kPairRateMs = 2500;

uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t rd32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}
void wr16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
void wr32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

}  // namespace

void RelationshipEngine::reset() {
    std::memset(rel_, 0, sizeof rel_);
    std::memset(lastMs_, 0, sizeof lastMs_);
    changes_ = 0;
    configured_ = false;
}

void RelationshipEngine::configure(const World& w) {
    reset();
    for (int a = 0; a < 5; ++a) {
        for (int b = 0; b < 5; ++b) {
            if (a == b) continue;
            if (a == 0) {          // the player toward a companion
                rel_[a][b][RelTrust] = 45;
                rel_[a][b][RelAffinity] = 35;
                rel_[a][b][RelRespect] = 45;
                rel_[a][b][RelTension] = 5;
            } else if (b == 0) {   // a companion toward the player
                rel_[a][b][RelTrust] = 50;
                rel_[a][b][RelAffinity] = 40;
                rel_[a][b][RelRespect] = 55;
                rel_[a][b][RelTension] = 2;
            } else {               // companion to companion
                rel_[a][b][RelTrust] = 45;
                rel_[a][b][RelAffinity] = 40;
                rel_[a][b][RelRespect] = 45;
                rel_[a][b][RelTension] = 3;
            }
        }
    }
    // The tank/healer pair starts with a little more mutual trust: it is the backbone of a party.
    rel_[1][2][RelTrust] = rel_[2][1][RelTrust] = 55;
    (void)w;
    configured_ = true;
}

int RelationshipEngine::indexOf(uint64_t guid, const World& w) const {
    if (!guid) return -1;
    if (const Entity* p = w.player()) if (p->guid == guid) return 0;
    for (int i = 0; i < kMaxParty; ++i) {
        if (const Entity* b = w.bot(i)) if (b->guid == guid) return i + 1;
    }
    return -1;
}

int RelationshipEngine::get(int from, int to, int dim) const {
    if (from < 0 || from > 4 || to < 0 || to > 4 || dim < 0 || dim >= RelDimCount) return 0;
    return rel_[from][to][dim];
}

RelationshipValues RelationshipEngine::values(int from, int to) const {
    RelationshipValues out;
    if (from < 0 || from > 4 || to < 0 || to > 4) return out;
    for (int d = 0; d < RelDimCount; ++d) out.v[d] = rel_[from][to][d];
    return out;
}

void RelationshipEngine::adjust(int from, int to, int dim, int delta, uint32_t nowMs,
                                bool rateLimited) {
    if (from < 0 || from > 4 || to < 0 || to > 4 || from == to) return;
    if (dim < 0 || dim >= RelDimCount || delta == 0) return;
    if (rateLimited) {
        const uint32_t t = nowMs ? nowMs : 1;
        if (lastMs_[from][to] && t - lastMs_[from][to] < kPairRateMs) return;
        lastMs_[from][to] = t;
    }
    int v = (int)rel_[from][to][dim] + delta;
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    rel_[from][to][dim] = (int16_t)v;
    ++changes_;
}

void RelationshipEngine::onEvent(const WorldEvent& e, const World& w,
                                 const PersonalitySystem& people) {
    if (!configured_) return;
    (void)people;
    const int src = indexOf(e.source, w);
    const int tgt = indexOf(e.target, w);
    const uint32_t now = e.timeMs;

    switch (e.type) {
        case AiHeal: {
            if (src >= 0 && tgt >= 0 && src != tgt) {
                adjust(tgt, src, RelTrust, 1, now, true);
                adjust(tgt, src, RelAffinity, 1, now, true);
                adjust(tgt, src, RelRespect, 1, now, true);
                adjust(src, tgt, RelAffinity, 1, now, true);
            }
            break;
        }
        case AiRescue: {
            if (src >= 0 && tgt >= 0 && src != tgt) {
                adjust(tgt, src, RelTrust, 4, now, false);
                adjust(tgt, src, RelAffinity, 5, now, false);
                adjust(tgt, src, RelRespect, 4, now, false);
                adjust(tgt, src, RelTension, -2, now, false);
                adjust(src, tgt, RelAffinity, 2, now, false);
                // Witnesses respect the rescuer a little more.
                for (int i = 1; i <= 4; ++i)
                    if (i != src && i != tgt) adjust(i, src, RelRespect, 1, now, false);
            }
            break;
        }
        case AiProtected: {
            // target = the protected healer; value = healer index + 1 (fallback)
            const int healer = (tgt >= 1) ? tgt - 1 : (int)e.value - 1;
            if (src >= 1 && healer >= 0 && healer <= 3 && src != healer + 1) {
                adjust(healer + 1, src, RelTrust, 3, now, true);
                adjust(healer + 1, src, RelRespect, 3, now, true);
                adjust(healer + 1, src, RelAffinity, 2, now, true);
                adjust(src, healer + 1, RelAffinity, 1, now, true);
            }
            break;
        }
        case AiBossDefeated: {
            for (int a = 0; a < 5; ++a)
                for (int b = 0; b < 5; ++b) {
                    if (a == b) continue;
                    adjust(a, b, RelTrust, 2, now, false);
                    adjust(a, b, RelRespect, 2, now, false);
                    adjust(a, b, RelAffinity, 2, now, false);
                    adjust(a, b, RelTension, -1, now, false);
                }
            break;
        }
        case AiQuestCompleted: {
            for (int a = 0; a < 5; ++a)
                for (int b = 0; b < 5; ++b) {
                    if (a == b) continue;
                    adjust(a, b, RelRespect, 1, now, false);
                    adjust(a, b, RelAffinity, 1, now, false);
                }
            break;
        }
        case AiBotDied:
        case AiAllyDied: {
            if (tgt >= 1) {
                for (int i = 0; i < 5; ++i)
                    if (i != tgt) adjust(i, tgt, RelAffinity, 1, now, false);
            }
            break;
        }
        case AiPlayerDied: {
            for (int i = 1; i <= 4; ++i) adjust(i, 0, RelAffinity, 1, now, false);
            break;
        }
        case AiCommand: {
            if (tgt >= 1) {
                adjust(tgt, 0, RelTrust, 1, now, true);
                adjust(tgt, 0, RelRespect, 1, now, true);
            }
            break;
        }
        default:
            break;
    }
}

void RelationshipEngine::noteIgnoredRequest(int companionIndex, uint32_t nowMs) {
    if (companionIndex < 0 || companionIndex >= kMaxParty) return;
    const int who = companionIndex + 1;
    adjust(who, 0, RelTension, 4, nowMs, false);
    adjust(who, 0, RelTrust, -2, nowMs, false);
    adjust(who, 0, RelAffinity, -1, nowMs, false);
}

std::string RelationshipEngine::summary(int from, int to) const {
    char buf[96];
    std::snprintf(buf, sizeof buf, "trust %d, affinity %d, respect %d, tension %d",
                  get(from, to, RelTrust), get(from, to, RelAffinity),
                  get(from, to, RelRespect), get(from, to, RelTension));
    return buf;
}

std::string RelationshipEngine::profileSummary(int from, const World& w) const {
    std::string out;
    for (int i = 1; i <= 4; ++i) {
        if (i == from) continue;
        const Entity* b = w.bot(i - 1);
        if (!b) continue;
        out += w.botProfile(i - 1).name;
        out += ": ";
        out += summary(from, i);
        out += "; ";
    }
    return out;
}

std::string RelationshipEngine::serialize(uint32_t profileHash) const {
    std::string out;
    out.resize(kHeaderBytes + kPayloadBytes);
    uint8_t* p = (uint8_t*)&out[0];
    std::memset(p, 0, out.size());
    wr32(p + 0, kMagic);
    wr16(p + 4, kVersion);
    wr16(p + 6, kValues);
    wr32(p + 8, profileHash);
    wr32(p + 12, changes_);
    size_t at = kHeaderBytes;
    for (int a = 0; a < 5; ++a)
        for (int b = 0; b < 5; ++b)
            for (int d = 0; d < RelDimCount; ++d) {
                wr16(p + at, (uint16_t)rel_[a][b][d]);
                at += 2;
            }
    wr32(p + 16, personalityChecksum(p + kHeaderBytes, kPayloadBytes));
    return out;
}

bool RelationshipEngine::deserialize(const std::string& blob, uint32_t profileHash) {
    if (blob.size() != (size_t)(kHeaderBytes + kPayloadBytes)) return false;
    const uint8_t* p = (const uint8_t*)blob.data();
    if (rd32(p) != kMagic || rd16(p + 4) != kVersion || rd16(p + 6) != kValues) return false;
    if (rd32(p + 8) != profileHash) return false;   // never mix Vanilla and Turtle relationships
    if (rd32(p + 16) != personalityChecksum(p + kHeaderBytes, kPayloadBytes)) return false;
    size_t at = kHeaderBytes;
    for (int a = 0; a < 5; ++a)
        for (int b = 0; b < 5; ++b)
            for (int d = 0; d < RelDimCount; ++d) {
                int v = (int)(int16_t)rd16(p + at);
                at += 2;
                if (v < 0) v = 0;
                if (v > 100) v = 100;
                rel_[a][b][d] = (int16_t)v;
            }
    changes_ = rd32(p + 12);
    configured_ = true;
    return true;
}

}  // namespace offline
}  // namespace w3n

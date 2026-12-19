// companion_personality.hpp — immutable base personality + slow, event-driven expression.
//
// Every companion has six base traits that never change, and a small expression offset that can
// drift by a bounded amount after verified gameplay. The language model may *phrase* a reply,
// but it can never rewrite the base traits: they are const after configure().
#pragma once

#include <cstdint>
#include <string>

#include "../events/world_event.hpp"

namespace w3n {
namespace offline {

class World;
struct Entity;

enum Trait : uint8_t {
    TraitBravery = 0,
    TraitCompassion,
    TraitHumor,
    TraitCuriosity,
    TraitIndependence,
    TraitSociability,
    TraitCount
};

enum RelationshipDim : uint8_t {
    RelTrust = 0,
    RelAffinity,
    RelRespect,
    RelTension,
    RelDimCount
};

struct CompanionPersonality {
    uint8_t botIndex = 0;
    uint8_t cls = 1;
    uint8_t role = 2;
    uint64_t guid = 0;
    char id[16] = {};
    char name[24] = {};
    char archetype[16] = {};
    char style[16] = {};        // style tag for the language model prompt
    uint8_t base[TraitCount] = {};
    int16_t expression[TraitCount] = {};
    uint32_t events = 0;

    uint8_t trait(uint8_t t) const {
        const int v = (int)base[t] + (int)expression[t];
        return (uint8_t)(v < 0 ? 0 : (v > 100 ? 100 : v));
    }
    // Normalized 0..1 for prompts/tests.
    float trait01(uint8_t t) const { return (float)trait(t) / 100.0f; }
};

class PersonalitySystem {
public:
    // Reads class/role/name from the world's bot profiles and selects the archetype. Keeps the
    // previous emotional expression only when the same companion index and profile are restored.
    void configure(const World& w);

    const CompanionPersonality& personality(int botIndex) const;
    const CompanionPersonality* byGuid(uint64_t guid) const;
    int indexOf(uint64_t guid) const;   // -1 = not a companion

    // Verified events only. Drift is bounded to +/-20 points and rate-limited.
    void onEvent(const WorldEvent& e, const World& w);

    void reset();

    // Persistence: the base traits are re-derived from the data pack; only the expression and
    // event counters are stored. The blob is bound to one world profile.
    std::string serialize(uint32_t profileHash) const;
    bool deserialize(const std::string& blob, uint32_t profileHash);
    uint32_t checksum() const { return checksum_; }

private:
    CompanionPersonality people_[4];
    uint32_t lastDriftMs_[4] = {};
    uint32_t checksum_ = 0;
    bool configured_ = false;
};

// Shared by personality/relationship serialization.
uint32_t personalityChecksum(const uint8_t* data, size_t size);

}  // namespace offline
}  // namespace w3n

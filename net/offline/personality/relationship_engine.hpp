// relationship_engine.hpp — directed relationships between the player and the four companions.
//
// Indices: 0 = player, 1..4 = companions (bot index + 1). Every value is directional: the tank
// can respect the mage while the mage considers the tank reckless. Values are bounded 0..100 and
// only verified World events may change them. There is no time-based decay.
#pragma once

#include <cstdint>
#include <string>

#include "../events/world_event.hpp"

namespace w3n {
namespace offline {

class World;
class PersonalitySystem;

struct RelationshipValues {
    int16_t v[4] = {};   // RelTrust, RelAffinity, RelRespect, RelTension
};

class RelationshipEngine {
public:
    void configure(const World& w);
    void reset();

    // Verified gameplay only. Rate-limited per directed pair so a long fight cannot saturate it.
    void onEvent(const WorldEvent& e, const World& w, const PersonalitySystem& people);

    // The parser can report a request the player deliberately ignored; kept explicit so the
    // relationship layer never guesses intent from silence.
    void noteIgnoredRequest(int companionIndex, uint32_t nowMs);

    int get(int from, int to, int dim) const;
    RelationshipValues values(int from, int to) const;
    uint32_t changes() const { return changes_; }

    // "trust 62, affinity 48, respect 60, tension 4" for prompts and the status screen.
    std::string summary(int from, int to) const;
    std::string profileSummary(int from, const World& w) const;

    // Versioned, checksummed and bound to one world profile.
    std::string serialize(uint32_t profileHash) const;
    bool deserialize(const std::string& blob, uint32_t profileHash);

private:
    void adjust(int from, int to, int dim, int delta, uint32_t nowMs, bool rateLimited);
    int indexOf(uint64_t guid, const World& w) const;

    int16_t rel_[5][5][4] = {};
    uint32_t lastMs_[5][5] = {};
    uint32_t changes_ = 0;
    bool configured_ = false;
};

}  // namespace offline
}  // namespace w3n

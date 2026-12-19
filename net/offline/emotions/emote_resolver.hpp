// emote_resolver.hpp — semantic emotes mapped to the exact 1.12.1 Emotes.dbc ids that this
// client can actually play.
//
// Verification trail (all on this repository, no assumptions):
//   * SMSG_EMOTE (0x103) is parsed by net/game_social.cpp as u32 emote + u64 guid;
//   * it is rendered by proto3ds/source/unit_state.cpp through EmoteTable::anim();
//   * net/tables.cpp carries the built-in 1.12 Emotes.dbc ids for the common one-shot animations.
// Only ids present in that built-in table (and therefore with a non-zero animation) are listed
// here. /thank, /gasp and /proud are *not* in the verified table, so the resolver intentionally
// maps those semantics to the closest verified animation instead of inventing an id.
#pragma once

#include <cstdint>

namespace w3n {
namespace offline {

enum class EmoteSemantic : uint8_t {
    None = 0,
    Cheer,       // /cheer      4
    Thank,       // /bow        2   (the verified social thank gesture)
    Gasp,        // /exclamation 5  (no /gasp id in the 1.12 built-in table)
    Sad,         // /cry       18
    Proud,       // /flex      23  (no /proud id in the built-in table)
    Curious,     // /question   6
    Angry,       // /roar      15
    Affection,   // /kiss      17
    Worried,     // /question   6
};

struct VerifiedEmote {
    const char* name;
    uint32_t id;
    uint32_t animation;
    uint32_t cooldownMs;
};

// Null-terminated whitelist. Unknown ids are never sent.
const VerifiedEmote* verifiedEmotes(int* count);
bool isVerifiedEmote(uint32_t id);
uint32_t emoteAnimation(uint32_t id);
const char* emoteName(uint32_t id);

class EmoteResolver {
public:
    // Semantic -> verified id (0 = no suitable verified animation).
    static uint32_t resolve(EmoteSemantic semantic);
    // Name -> verified id (0 if the name is not whitelisted).
    static uint32_t resolveName(const char* name);
    // A language model may suggest a semantic or a name. Anything that is not on the whitelist is
    // rejected: a model can never produce an arbitrary packet id.
    static uint32_t resolveSuggestion(const char* suggestion);
    static uint32_t cooldownMs(uint32_t id);
};

}  // namespace offline
}  // namespace w3n

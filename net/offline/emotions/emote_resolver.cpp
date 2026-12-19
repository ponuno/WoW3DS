// emote_resolver.cpp — the verified whitelist and semantic mapping.
#include "emote_resolver.hpp"

#include <cctype>
#include <cstring>

namespace w3n {
namespace offline {

namespace {

// ids -> animation ids from net/tables.cpp EmoteTable::anim() built-ins.
const VerifiedEmote kEmotes[] = {
    {"talk", 1, 60, 6000},
    {"bow", 2, 66, 8000},
    {"wave", 3, 67, 7000},
    {"cheer", 4, 68, 9000},
    {"exclamation", 5, 64, 8000},
    {"question", 6, 65, 8000},
    {"eat", 7, 61, 15000},
    {"dance", 10, 69, 20000},
    {"laugh", 11, 70, 9000},
    {"sleep", 12, 100, 20000},
    {"sit", 13, 97, 20000},
    {"rude", 14, 73, 12000},
    {"roar", 15, 74, 10000},
    {"kneel", 16, 75, 9000},
    {"kiss", 17, 76, 12000},
    {"cry", 18, 77, 12000},
    {"chicken", 19, 78, 12000},
    {"beg", 20, 79, 12000},
    {"applaud", 21, 80, 9000},
    {"shout", 22, 81, 9000},
    {"flex", 23, 82, 9000},
    {"shy", 24, 83, 12000},
    {"point", 25, 84, 8000},
    {"salute", 27, 25, 8000},
};
constexpr int kEmoteCount = (int)(sizeof(kEmotes) / sizeof(kEmotes[0]));

bool sameWord(const char* a, const char* b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (std::tolower((unsigned char)*a) != std::tolower((unsigned char)*b)) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

bool containsWord(const char* text, const char* word) {
    if (!text || !word) return false;
    const size_t n = std::strlen(word);
    if (!n) return false;
    for (const char* p = text; *p; ++p) {
        if (!std::isalpha((unsigned char)p[0])) continue;
        size_t i = 0;
        while (i < n && p[i] &&
               std::tolower((unsigned char)p[i]) == std::tolower((unsigned char)word[i]))
            ++i;
        if (i == n && !std::isalpha((unsigned char)p[n])) return true;
    }
    return false;
}

}  // namespace

const VerifiedEmote* verifiedEmotes(int* count) {
    if (count) *count = kEmoteCount;
    return kEmotes;
}

bool isVerifiedEmote(uint32_t id) {
    for (const VerifiedEmote& e : kEmotes)
        if (e.id == id) return true;
    return false;
}

uint32_t emoteAnimation(uint32_t id) {
    for (const VerifiedEmote& e : kEmotes)
        if (e.id == id) return e.animation;
    return 0;
}

const char* emoteName(uint32_t id) {
    for (const VerifiedEmote& e : kEmotes)
        if (e.id == id) return e.name;
    return "";
}

uint32_t EmoteResolver::resolve(EmoteSemantic semantic) {
    switch (semantic) {
        case EmoteSemantic::Cheer: return 4;
        case EmoteSemantic::Thank: return 2;
        case EmoteSemantic::Gasp: return 5;
        case EmoteSemantic::Sad: return 18;
        case EmoteSemantic::Proud: return 23;
        case EmoteSemantic::Curious: return 6;
        case EmoteSemantic::Angry: return 15;
        case EmoteSemantic::Affection: return 17;
        case EmoteSemantic::Worried: return 6;
        default: return 0;
    }
}

uint32_t EmoteResolver::resolveName(const char* name) {
    if (!name || !*name) return 0;
    for (const VerifiedEmote& e : kEmotes)
        if (sameWord(name, e.name)) return e.id;
    return 0;
}

uint32_t EmoteResolver::resolveSuggestion(const char* suggestion) {
    if (!suggestion || !*suggestion) return 0;
    // A suggestion may be an exact whitelisted name, a semantic word, or a numeric id. The
    // numeric form is still validated; an unknown id is dropped, never forwarded.
    const char* s = suggestion;
    while (*s && !std::isalnum((unsigned char)*s)) ++s;
    uint32_t numeric = 0;
    bool digits = *s != '\0';
    for (const char* p = s; *p; ++p) {
        if (!std::isdigit((unsigned char)*p)) { digits = false; break; }
        numeric = numeric * 10 + (uint32_t)(*p - '0');
    }
    if (digits && isVerifiedEmote(numeric)) return numeric;

    for (const VerifiedEmote& e : kEmotes)
        if (containsWord(s, e.name)) return e.id;

    if (containsWord(s, "happy") || containsWord(s, "excited")) return resolve(EmoteSemantic::Cheer);
    if (containsWord(s, "grateful") || containsWord(s, "thanks")) return resolve(EmoteSemantic::Thank);
    if (containsWord(s, "surprised")) return resolve(EmoteSemantic::Gasp);
    if (containsWord(s, "sad")) return resolve(EmoteSemantic::Sad);
    if (containsWord(s, "confident")) return resolve(EmoteSemantic::Proud);
    if (containsWord(s, "curious")) return resolve(EmoteSemantic::Curious);
    if (containsWord(s, "angry")) return resolve(EmoteSemantic::Angry);
    if (containsWord(s, "affectionate")) return resolve(EmoteSemantic::Affection);
    if (containsWord(s, "worried")) return resolve(EmoteSemantic::Worried);
    return 0;
}

uint32_t EmoteResolver::cooldownMs(uint32_t id) {
    for (const VerifiedEmote& e : kEmotes)
        if (e.id == id) return e.cooldownMs;
    return 0;
}

}  // namespace offline
}  // namespace w3n

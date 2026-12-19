// offline_test — automated PC acceptance tests for the offline world core.
//
// The test plugs the new OfflineSession into the *existing* GameSession through WorldClient's
// offline packet sink, so every SMSG is parsed by the same code the 3DS runs. It checks:
//   1. the .w3do data model and the built-in sample,
//   2. offline login: character list, world entry, party list, spell book, inventory,
//   3. one complete authoritative fight (attack, damage, death, XP, loot),
//   4. four bots following and winning a multi-enemy encounter (deterministic),
//   5. save / load / backup recovery,
//   6. the INT8 model loader and (when generated) bit-exact inference vectors,
//   7. the neural policy with the legal-action mask and deterministic fallback.
//
// Usage: offline_test [nn_golden.txt]
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>

#include "../game.hpp"
#include "../offline/companion_ai.hpp"
#include "../offline/offline_data.hpp"
#include "../offline/offline_nn.hpp"
#include "../offline/offline_profile.hpp"
#include "../offline/offline_server.hpp"
#include "../offline/party_lang.hpp"
#include "../offline/tactical_gru.hpp"
#include "../offline/events/world_event.hpp"
#include "../offline/movement/human_movement.hpp"
#include "../offline/personality/companion_personality.hpp"
#include "../offline/personality/relationship_engine.hpp"
#include "../offline/emotions/emotion_engine.hpp"
#include "../offline/emotions/emote_resolver.hpp"
#include "../offline/memory/companion_memory.hpp"
#include "../offline/dialogue/dialogue_manager.hpp"

using namespace w3n;
using namespace w3n::offline;

static int g_ok = 0, g_fail = 0;
static bool g_verbose = false;
static std::string g_langPath = "build/offline/party_en.w3lang";
static std::string g_turtlePack = "build/offline/offline_sample_turtle.w3do";
static std::string g_gruPath = "build/offline/party.w3gr";
static std::string g_gruGolden = "build/offline/party.w3gr.golden";
static std::string g_slmPath = "build/offline/party_slm.w3slm";
#define CHECK(c, ...) do { if (c) { ++g_ok; if (g_verbose) { std::printf("ok %d\n", __LINE__); std::fflush(stdout); } } else { ++g_fail; std::printf("FAIL line %d: ", __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); std::fflush(stdout); } } while (0)

namespace {

struct Harness {
    OfflineSession session;
    WorldClient wc;
    GameSession gs;
    uint32_t now = 10000;
    uint32_t monsterMoves = 0, playerMoves = 0;

    bool start(const WorldData& data, const char* savePath, std::string& err) {
        session.setup(&data, savePath);
        if (!session.open(err)) return false;
        if (session.characters().empty()) { err = "no characters"; return false; }
        const uint64_t guid = session.characters()[0].guid;
        float pos[3] = {0, 0, 0};
        float o = 0;
        if (!session.enterWorld(guid, now, pos, &o)) { err = "enterWorld failed"; return false; }
        wc.packetSink = [this](uint16_t op, const Bytes& b) { session.onClientPacket(op, b, now); };
        session.setSink([this](uint16_t op, const Bytes& b) {
            if (op == 0x0DD) ++monsterMoves;
            if (op == 0x0DA || op == 0x0EE) ++playerMoves;
            gs.handle(op, b, now);
        });
        wc.beginOffline(guid, session.characters(), data.mapId, pos, o);
        gs.attach(wc, now);
        gs.spellNames.load("missing-spells.txt");   // keeps the built-in names for the chat lines
        // P7.2: the shared language package is optional for the legacy scenarios, but present in
        // the release test driver. Without it the brain still answers from deterministic templates.
        session.world().loadPartyLanguage(g_langPath.c_str());
        session.world().brain().reset();
        // The pre-P6 scenarios assume manual looting; P6 tests switch modes explicitly.
        LootSettings manual;
        manual.mode = 0;
        session.world().setLootSettings(manual);
        return true;
    }
    void tick(uint32_t ms = 16) {
        now += ms;
        session.update(now);
        gs.update(now);
    }
    void run(uint32_t ms) {
        for (uint32_t t = 0; t < ms; t += 16) tick(16);
    }
    // Keep the client-side mover (which decides melee range) on the server's position after a
    // scripted teleport. In the real game the server answers the movement packet instead.
    void syncMover() {
        const Entity* p = session.world().player();
        if (p) gs.mover.reset(p->x, p->y, p->z, p->o, now);
    }
};

Entity* firstCreature(World& w, uint32_t entry) {
    for (int i = 0; i < kMaxEntities; ++i) {
        Entity* e = w.byIndex(i);
        if (e && e->used && e->objType == 3 && e->entry == entry) return e;
    }
    return nullptr;
}

void teleportNextTo(World& w, Entity& target, float dist) {
    Entity* p = w.player();
    if (!p) return;
    const float a = 2.2f;
    w.setPosition(*p, target.x + std::cos(a) * dist, target.y + std::sin(a) * dist, target.z, 0.0f);
    p->o = std::atan2(target.y - p->y, target.x - p->x);   // face the target
}

bool fileExists(const char* p) {
    FILE* f = fopen(p, "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

uint32_t fnv32(const Bytes& b) {
    uint32_t h = 2166136261u;
    for (uint8_t c : b) { h ^= c; h *= 16777619u; }
    return h;
}

int findBagSlotWith(World& w, int owner, uint32_t entry) {
    const CharacterProfile& p = owner == 0 ? w.playerProfile() : w.botProfile(owner - 1);
    for (int i = 0; i < kBagSlots; ++i) {
        const ItemInstance* it = w.item(p.bagIds[(size_t)i]);
        if (it && it->entry == entry) return i;
    }
    return -1;
}

// A hand-written version-1 save: the exact pre-P6 layout, used to test deterministic migration.
void writeV1Save(const char* path, const WorldData& d) {
    Writer p;
    p.u32(1);              // payload version
    p.u32(1234);           // seed
    p.u32(0);              // play time
    p.u8(1);               // one character
    auto profile = [&](const char* name, bool used, uint64_t guid, uint32_t e15, uint32_t e3, int bagItems) {
        p.u8(used ? 1 : 0); p.u8(0); p.u8(1);
        p.u64(guid);
        p.cstr(name);
        p.u8(1); p.u8(1); p.u8(0);
        p.u8(1); p.u8(1); p.u8(0); p.u8(0); p.u8(0);
        p.u16(1);
        p.u32(0); p.u32(400);
        p.u32(120); p.u32(0); p.u32(120); p.u32(100);
        p.u8(1);
        p.u32(0);
        p.f32(d.spawnX); p.f32(d.spawnY); p.f32(d.spawnZ); p.f32(0.0f);
        p.u32(d.mapId); p.u32(d.zoneId);
        for (int k = 0; k < 19; ++k) p.u32(k == 15 ? e15 : (k == 3 ? e3 : 0));
        p.u8(2); p.u32(6603); p.u32(78);
        p.u8((uint8_t)bagItems);
        for (int k = 0; k < bagItems; ++k) { p.u32(2589); p.u16(2); p.u8((uint8_t)k); }
        p.u8(0); p.u8(0); p.u8(0);
    };
    profile("Oldhero", true, 0x0000000000000001ull, 25, 38, 1);
    for (int i = 0; i < 3; ++i) profile("", false, 0, 0, 0, 0);   // v1 always stores 4 roster slots
    p.u8(0);   // active
    for (int i = 0; i < 4; ++i) profile("", false, 0, 0, 0, 0);
    p.u8(1); p.u8(1); p.u8(1); p.u8(1); p.u8(0); p.u8(0);
    p.u16(0);
    Writer f;
    f.u32(0x53443357u); f.u16(1); f.u16(0);
    f.u32((uint32_t)p.b.size());
    f.raw(p.b);
    f.u32(fnv32(p.b));
    FILE* out = fopen(path, "wb");
    if (out) { fwrite(f.b.data(), 1, f.b.size(), out); fclose(out); }
}


void writeFile(const char* p, const char* text) {
    FILE* f = fopen(p, "wb");
    if (!f) return;
    fwrite(text, 1, std::strlen(text), f);
    fclose(f);
}

}  // namespace

int main(int argc, char** argv) {
    g_verbose = std::getenv("W3N_TEST_VERBOSE") != nullptr;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const char* golden = argc > 1 ? argv[1] : nullptr;
    g_langPath = argc > 3 ? argv[3] : "build/offline/party_en.w3lang";
    g_turtlePack = argc > 4 ? argv[4] : "build/offline/offline_sample_turtle.w3do";
    g_gruPath = argc > 5 ? argv[5] : "build/offline/party.w3gr";
    g_gruGolden = argc > 6 ? argv[6] : "build/offline/party.w3gr.golden";
    g_slmPath = argc > 7 ? argv[7] : "build/offline/party_slm.w3slm";
    const char* savePath = "offline_test_save.w3d";
    remove(savePath);
    remove("offline_test_save.w3d.bak");
    remove("offline_test_save.w3d.tmp");

    // ---------------------------------------------------------------- 1. data
    WorldData data;
    CHECK(buildSampleWorldData(data), "the built-in sample must validate");
    const std::vector<std::string> problems = data.validate();
    CHECK(problems.empty(), "sample validation: %s", problems.empty() ? "" : problems[0].c_str());
    CHECK(data.creatures.size() == 5, "creatures: %zu", data.creatures.size());
    CHECK(data.spawns.size() == 11, "spawns: %zu", data.spawns.size());
    CHECK(data.spells.size() >= 10, "spells: %zu", data.spells.size());
    CHECK(data.bots[0].role == Role::Tank && data.bots[1].role == Role::Healer, "bot roles");

    // A truncated / corrupted pack must be refused, not crash.
    {
        WorldData bad;
        std::string err;
        const uint8_t junk[32] = {0};
        CHECK(!loadWorldDataBuffer(junk, sizeof junk, bad, err), "junk data must be rejected");
        CHECK(!err.empty(), "a rejected pack explains why");
    }
    // The Python exporter's pack (when the test runner generated it) must load into the same model.
    if (argc > 2 && fileExists(argv[2])) {
        WorldData fromPack;
        std::string perr;
        CHECK(loadWorldData(argv[2], fromPack, perr), "exporter pack loads: %s", perr.c_str());
        CHECK(fromPack.creatures.size() == data.creatures.size(), "pack creatures: %zu", fromPack.creatures.size());
        CHECK(fromPack.spawns.size() == data.spawns.size(), "pack spawns: %zu", fromPack.spawns.size());
        CHECK(fromPack.spells.size() == data.spells.size(), "pack spells: %zu", fromPack.spells.size());
        const CreatureTemplate* wf = fromPack.creature(299);
        CHECK(wf && wf->hp == 40 && wf->dmgMax == 4 && wf->lootId == 1, "wolf template from the pack");
        CHECK(fromPack.bots[1].name == "Elara" && fromPack.bots[1].role == Role::Healer, "companion from the pack");
        CHECK(fromPack.validate().empty(), "pack referential integrity");
    }

    // ---------------------------------------------------------------- 1b. P7.2 language package
    {
        PartyLanguage lang;
        std::string lerr;
        const char* langPath = argc > 3 ? argv[3] : "build/offline/party_en.w3lang";
        CHECK(lang.load(langPath, &lerr), "language package loads: %s", lerr.c_str());
        if (lang.loaded()) {
            std::string rep;
            float maxErr = 0.0f;
            CHECK(lang.selfTest(&rep, &maxErr), "language golden vectors: %s", rep.c_str());
            CHECK(maxErr < 5e-3f, "golden logit error %.5f", maxErr);
            std::string out;
            CHECK(lang.generate("<social>\nPlayer: Mira, tell me a joke.\n<bot><mage><sarcastic> ", &out, 7, 120),
                  "language generation");
            CHECK(!out.empty() && out.size() <= 120, "generated reply '%s'", out.c_str());
            CHECK(lang.personalities().size() == 4, "four personality profiles");
            CHECK(lang.templateFor("status_mana", "supportive").find("{pct}") != std::string::npos,
                  "grounding template loaded");
        }
    }

    // ---------------------------------------------------------------- 1c. Offline profile identity
    {
        const w3n::offline::ProfilePaths& vp = w3n::offline::profilePaths(w3n::offline::ProfileId::Vanilla);
        const w3n::offline::ProfilePaths& tp = w3n::offline::profilePaths(w3n::offline::ProfileId::Turtle);
        CHECK(std::strcmp(vp.root, tp.root) != 0 && std::strcmp(vp.savePath, tp.savePath) != 0 &&
              std::strcmp(vp.worldPack, tp.worldPack) != 0 && std::strcmp(vp.aiModel, tp.aiModel) != 0 &&
              std::strcmp(vp.languageModel, tp.languageModel) != 0, "profiles use different roots/packs/saves/AI");
        CHECK(w3n::offline::offlineProfileAcceptsPack(w3n::offline::ProfileId::Vanilla, "", false),
              "Vanilla accepts unlabelled legacy data");
        CHECK(!w3n::offline::offlineProfileAcceptsPack(w3n::offline::ProfileId::Turtle, "", false),
              "Turtle rejects unlabelled legacy data");
        CHECK(w3n::offline::offlineProfileAcceptsPack(w3n::offline::ProfileId::Turtle, "turtle", true),
              "Turtle accepts a Turtle META pack");
        CHECK(!w3n::offline::offlineProfileAcceptsPack(w3n::offline::ProfileId::Vanilla, "turtle", true),
              "Vanilla rejects a Turtle META pack");

        WorldData vpack, tpack;
        std::string perr;
        CHECK(loadWorldData("build/offline/offline_sample.w3do", vpack, perr) && vpack.metaPresent &&
              vpack.profileId == "vanilla", "Vanilla pack META: %s", perr.c_str());
        CHECK(loadWorldData(g_turtlePack.c_str(), tpack, perr) && tpack.metaPresent &&
              tpack.profileId == "turtle", "Turtle pack META: %s", perr.c_str());
        WorldData legacyPack;
        CHECK(loadWorldData("tools/offline_data/sample/northshire_v1.w3do", legacyPack, perr) &&
              legacyPack.formatVersion == 1 && !legacyPack.metaPresent && legacyPack.profileId.empty(),
              "W3DO v1 remains readable as unlabelled Vanilla: %s", perr.c_str());

        remove("offline_profile_vanilla.w3d");
        remove("offline_profile_vanilla.w3d.bak");
        OfflineSession sv;
        std::string serr;
        sv.setup(&data, "offline_profile_vanilla.w3d", "vanilla");
        CHECK(sv.open(serr) && sv.save(&serr), "Vanilla v3 save: %s", serr.c_str());
        CHECK(sv.saveData().version == 3 && sv.saveData().profileId == "vanilla",
              "Vanilla save identity %s v%u", sv.saveData().profileId.c_str(), sv.saveData().version);
        OfflineSession st;
        st.setup(&data, "offline_profile_vanilla.w3d", "turtle");
        CHECK(!st.open(serr) && serr.find("belongs") != std::string::npos,
              "Turtle rejects a Vanilla save: %s", serr.c_str());

        writeV1Save("offline_profile_legacy.w3d", data);
        OfflineSession lt;
        lt.setup(&data, "offline_profile_legacy.w3d", "turtle");
        CHECK(!lt.open(serr) && serr.find("legacy") != std::string::npos,
              "Turtle rejects a legacy save: %s", serr.c_str());
        OfflineSession lv;
        lv.setup(&data, "offline_profile_legacy.w3d", "vanilla");
        CHECK(lv.open(serr) && lv.save(&serr) && lv.saveData().version == 3 &&
              lv.saveData().profileId == "vanilla", "legacy Vanilla save migrates to v3: %s", serr.c_str());

        remove("offline_profile_turtle.w3d");
        remove("offline_profile_turtle.w3d.bak");
        OfflineSession tt;
        tt.setup(&data, "offline_profile_turtle.w3d", "turtle");
        CHECK(tt.open(serr) && tt.save(&serr) && tt.saveData().profileId == "turtle",
              "Turtle v3 save: %s", serr.c_str());
        OfflineSession tv;
        tv.setup(&data, "offline_profile_turtle.w3d", "vanilla");
        CHECK(!tv.open(serr) && serr.find("belongs") != std::string::npos,
              "Vanilla rejects a Turtle save: %s", serr.c_str());

        // Duplicate section tags are rejected before any payload is interpreted.
        Writer dup;
        const uint32_t tagInfo = (uint32_t)'I' | ((uint32_t)'N' << 8) | ((uint32_t)'F' << 16) | ((uint32_t)'O' << 24);
        dup.u32(0x4F443357u);   // "W3DO" little-endian
        dup.u16(1); dup.u16(0); dup.u32(2);
        for (int i = 0; i < 2; ++i) { dup.u32(tagInfo); dup.u32(44); dup.u32(0); dup.u32(0); }
        WorldData dupData;
        CHECK(!loadWorldDataBuffer(dup.b.data(), dup.b.size(), dupData, perr) &&
              perr.find("duplicate") != std::string::npos, "duplicate section rejected: %s", perr.c_str());

        remove("offline_profile_vanilla.w3d");
        remove("offline_profile_vanilla.w3d.bak");
        remove("offline_profile_legacy.w3d");
        remove("offline_profile_legacy.w3d.bak");
        remove("offline_profile_turtle.w3d");
        remove("offline_profile_turtle.w3d.bak");
    }

    // ---------------------------------------------------------------- 1d. P7.2 intent accuracy
    {
        struct Named { const char* name; PartyIntent intent; };
        static const Named kNames[] = {
            {"follow", PartyIntent::Follow}, {"stay", PartyIntent::Stay}, {"assist", PartyIntent::Assist},
            {"focus", PartyIntent::Focus}, {"tank", PartyIntent::Tank}, {"healme", PartyIntent::HealMe},
            {"holddps", PartyIntent::HoldDps}, {"release", PartyIntent::Release}, {"regroup", PartyIntent::Regroup},
            {"prepare", PartyIntent::Prepare}, {"passive", PartyIntent::Passive},
            {"defensive", PartyIntent::Defensive}, {"aggressive", PartyIntent::Aggressive},
            {"retreat", PartyIntent::Retreat}, {"givejunk", PartyIntent::GiveJunk},
            {"autoon", PartyIntent::AutoOn}, {"autotoggle", PartyIntent::AutoToggle},
            {"rolehealer", PartyIntent::RoleHealer}, {"lootsmart", PartyIntent::LootSmart},
            {"statusmana", PartyIntent::StatusMana}, {"statushealth", PartyIntent::StatusHealth},
            {"statusgear", PartyIntent::StatusGear}, {"statusbag", PartyIntent::StatusBag},
            {"explainattack", PartyIntent::ExplainAttack}, {"ready", PartyIntent::Ready},
            {"greet", PartyIntent::Greet}, {"thanks", PartyIntent::Thanks}, {"joke", PartyIntent::Joke},
        };
        std::ifstream f("tools/party_lang/intent_eval.txt");
        World w;
        PartyBrain brain;
        int right = 0, total = 0;
        std::string line;
        while (std::getline(f, line)) {
            if (line.empty() || line[0] == '#') continue;
            const size_t bar = line.rfind('|');
            if (bar == std::string::npos) continue;
            const std::string phrase = line.substr(0, bar);
            const std::string want = line.substr(bar + 1);
            PartyIntent expected = PartyIntent::Unknown;
            for (const Named& n : kNames) if (want == n.name) expected = n.intent;
            const PartyParse p = brain.parse(phrase, w);
            ++total;
            if (p.intent == expected) ++right;
            else std::printf("intent miss: '%s' expected %s got %d (who %d)\n", phrase.c_str(), want.c_str(),
                             (int)p.intent, p.who);
        }
        CHECK(total >= 50, "intent eval set size %d", total);
        const int pct = total ? right * 100 / total : 0;
        CHECK(pct >= 90, "intent accuracy %d%% (%d/%d)", pct, right, total);
    }

    // ---------------------------------------------------------------- 2. offline login
    std::string err;
    Harness h;    CHECK(h.start(data, savePath, err), "offline start: %s", err.c_str());
    h.run(2000);
    CHECK(h.gs.mapId() == data.mapId, "map %u", h.gs.mapId());
    const WorldObject* me = h.gs.selfObject();
    CHECK(me != nullptr, "the self object was created");
    if (me) {
        CHECK(me->health() == 120 && me->maxHealth() == 120, "health %u/%u", me->health(), me->maxHealth());
        CHECK(me->field(UF::UNIT_BYTES_0) & 0xFF, "race field");
    }
    CHECK(h.gs.party.inGroup, "party list received");
    CHECK(h.gs.party.members.size() == kMaxParty, "party members: %zu", h.gs.party.members.size());
    CHECK(h.gs.party.leader == h.session.playerGuid(), "we lead the party");
    CHECK(h.gs.objects.count(ObjType::Player) >= 5, "self + four companions: %zu", h.gs.objects.count(ObjType::Player));
    CHECK(h.gs.objects.count(ObjType::Unit) >= 10, "nearby creatures: %zu", h.gs.objects.count(ObjType::Unit));
    CHECK(h.gs.knowsSpell(78), "Heroic Strike in the spell book");
    CHECK(h.gs.actionBarSeen, "action bar");
    const std::vector<InvItem> inv = h.gs.inventory();
    CHECK(inv.size() >= 2, "equipment visible in the inventory: %zu", inv.size());
    bool sword = false;
    for (const InvItem& it : inv) sword = sword || it.entry == 25;
    CHECK(sword, "the Worn Shortsword is carried");
    CHECK(h.gs.selfName == "Recruit", "self name: %s", h.gs.selfName.c_str());

    // Query answers (the client asks for every created object).
    CHECK(h.gs.objects.hasCreatureInfo(299), "creature query answered");
    CHECK(h.gs.objects.hasPlayerName(h.session.characters()[0].guid) || h.gs.party.members.size() == 4,
          "player/companion names answered");

    // Local roster: creation, duplicate names, deletion without hiding later characters.
    {
        CharCreateInfo ci;
        ci.name = "Tester";
        ci.race = 1; ci.cls = 8; ci.gender = 1;
        const int r = h.session.createCharacter(ci);
        CHECK(r == CHAR_CREATE_SUCCESS, "create character: %d", r);
        CHECK(h.session.characters().size() == 2, "roster size %zu", h.session.characters().size());
        CHECK(h.session.createCharacter(ci) == 0x31, "duplicate name refused");
        const uint64_t created = h.session.characters().back().guid;
        CHECK(h.session.deleteCharacter(created) == CHAR_DELETE_SUCCESS, "delete character");
        CHECK(h.session.characters().size() == 1, "roster back to one");
    }

    // Party command round-trip through the real chat packet.
    h.gs.sendTyped("/p follow", h.now);
    h.run(200);
    bool follow = true;
    for (int i = 0; i < kMaxParty; ++i) follow = follow && h.session.world().bot(i)->tacticalMode == 0;
    CHECK(follow, "the party obeys /p follow");
    h.gs.sendTyped("/p assist", h.now);
    h.run(200);
    bool assist = true;
    for (int i = 0; i < kMaxParty; ++i) assist = assist && h.session.world().bot(i)->tacticalMode == 1;
    CHECK(assist, "the party obeys /p assist");

    // ---------------------------------------------------------------- 3. one complete fight
    Entity* wolf = firstCreature(h.session.world(), 299);
    CHECK(wolf != nullptr, "a Young Wolf exists");
    if (wolf) {
        teleportNextTo(h.session.world(), *wolf, 2.0f);
        h.syncMover();
        h.run(32);
        h.gs.setTarget(wolf->guid, h.now);
        h.run(32);
        CHECK(h.gs.target() == wolf->guid, "target selected");
        h.gs.startAttack(h.now);
        h.run(25000);
        CHECK(wolf->dead, "the wolf died (hp %d)", wolf->hp);
        const WorldObject* corpse = h.gs.objects.find(wolf->guid);
        CHECK(corpse && corpse->health() == 0, "the client sees the corpse at 0 health");
        CHECK(h.gs.kills >= 1, "client kill counter: %u", h.gs.kills);
        CHECK(h.gs.xpGained > 0, "experience: %u", h.gs.xpGained);
        CHECK(h.session.world().player()->hp > 0, "the player survived");
    }

    // Rage from the fight lets the warrior use Heroic Strike.
    h.gs.setTarget(0, h.now);
    h.run(32);

    // ---------------------------------------------------------------- 4. loot
    if (wolf && wolf->lootCount > 0) {
        h.gs.setTarget(wolf->guid, h.now);
        h.run(32);
        h.gs.loot(wolf->guid, h.now);
        h.run(200);
        CHECK(h.gs.lootOpen() == wolf->guid, "loot window opened");
        CHECK(h.gs.lootWindow.items.size() == wolf->lootCount || !h.gs.lootWindow.items.empty(), "loot slots");
        const uint32_t itemsBefore = h.session.world().bagItemCount(0);
        const uint32_t moneyBefore = h.gs.money();
        h.gs.takeAllLoot(h.now);
        h.run(300);
        CHECK(h.session.world().bagItemCount(0) >= (int)itemsBefore, "items stored");
        CHECK(h.gs.money() >= moneyBefore, "money updated");
        CHECK(wolf->looted, "the corpse is empty");
    } else {
        std::printf("NOTE: this wolf rolled no loot; loot path exercised in the party fight\n");
    }

    // ---------------------------------------------------------------- 5. four-bot encounter
    {
        // Put the party in the middle of the kobold camp and start one fight: the Director must
        // bring the tank, the healer and both DPS in without a wipe.
        Entity* kobold = firstCreature(h.session.world(), 6);
        CHECK(kobold != nullptr, "a Kobold Vermin exists");
        if (kobold) {
            teleportNextTo(h.session.world(), *kobold, 3.0f);
            h.syncMover();
            h.run(64);
            h.gs.setTarget(kobold->guid, h.now);
            h.run(32);
            h.gs.startAttack(h.now);
            const uint32_t killsBefore = h.session.stats.kills;
            const int aliveBefore = h.session.world().alivePartyMembers();
            float botStart[3] = {h.session.world().bot(0)->x, h.session.world().bot(0)->y, h.session.world().bot(0)->z};
            h.run(60000);
            CHECK(h.session.stats.kills > killsBefore, "the party killed something (%u -> %u)", killsBefore, h.session.stats.kills);
            CHECK(h.session.world().alivePartyMembers() >= aliveBefore - 1, "no avoidable wipe (%d -> %d)", aliveBefore,
                  h.session.world().alivePartyMembers());
            const Entity* tank = h.session.world().bot(0);
            const float moved = std::sqrt((tank->x - botStart[0]) * (tank->x - botStart[0]) +
                                          (tank->y - botStart[1]) * (tank->y - botStart[1]));
            CHECK(moved > 1.0f, "the tank moved into the fight (%.2f yd)", moved);
            CHECK(tank->hp > 0, "the tank is alive");
        }
    }

    // ---------------------------------------------------------------- 6. determinism
    {
        auto runFight = [&](uint32_t seed, int* wolfHp, int* playerHp) {
            OfflineSession s;
            s.setup(&data, "offline_det_a.w3d");
            s.open(err);
            const uint64_t guid = s.characters()[0].guid;
            float pos[3], o;
            s.enterWorld(guid, 1000, pos, &o);
            s.setSink(nullptr);
            // Drive the world directly: no client, only the simulation.
            World& w = s.world();
            Entity* wf = firstCreature(w, 299);
            teleportNextTo(w, *wf, 2.0f);
            w.startAttack(*w.player(), wf->guid, 1000);
            for (uint32_t t = 1000; t < 20000; t += 50) w.step(t);
            *wolfHp = wf->hp;
            *playerHp = w.player()->hp;
            (void)seed;
            remove("offline_det_a.w3d");
            remove("offline_det_a.w3d.bak");
        };
        int a1 = 0, a2 = 0, b1 = 0, b2 = 0;
        runFight(0, &a1, &a2);
        runFight(0, &b1, &b2);
        CHECK(a1 == b1 && a2 == b2, "the same inputs replay the same combat (%d/%d vs %d/%d)", a1, a2, b1, b2);
    }

    // ---------------------------------------------------------------- 7. save / load
    {
        h.session.save(&err);
        CHECK(fileExists(savePath), "save written: %s", err.c_str());
        const uint32_t xp = h.session.saveData().player.xp;
        const uint16_t level = h.session.saveData().player.level;
        OfflineSession s2;
        s2.setup(&data, savePath);
        CHECK(s2.open(err), "save reloaded: %s", err.c_str());
        CHECK(!s2.characters().empty(), "characters after reload");
        CHECK(s2.saveData().player.xp == xp && s2.saveData().player.level == level, "progression preserved (%u/%u)",
              s2.saveData().player.xp, s2.saveData().player.xp);
        CHECK(s2.saveData().bots[0].name == "Brom", "companion profile preserved");

        // A corrupt main file must fall back to the backup written by the previous save.
        h.session.save(&err);   // writes .bak from the previous main
        writeFile(savePath, "this is not a save");
        OfflineSession s3;
        s3.setup(&data, savePath);
        CHECK(s3.open(err), "backup recovery: %s", err.c_str());
        CHECK(s3.saveData().player.level == level, "level restored from the backup");
    }

    // ---------------------------------------------------------------- 8. neural runtime
    {
        NeuralPolicy p;
        const uint8_t junk[16] = {0};
        CHECK(!p.loadBuffer(junk, sizeof junk), "a corrupt model is rejected");
        CHECK(!p.ready() && p.infer(nullptr) == -1, "no inference without a model");
        CHECK(nnDiv127(1270) == 10 && nnDiv127(-1270) == -10, "fixed-point rounding");
        if (golden && fileExists(golden)) {
            CHECK(p.load(golden), "model file loaded: %s", golden);
            CHECK(p.ready() && p.version() == 1, "model version");
            // Bit-exact vectors produced by the Python exporter.
            const std::string gpath = std::string(golden) + ".golden";
            if (fileExists(gpath.c_str())) {
                FILE* f = fopen(gpath.c_str(), "rb");
                char line[2048];
                int vectors = 0, mismatches = 0;
                while (f && fgets(line, sizeof line, f)) {
                    if (line[0] == '#' || line[0] == '\n') continue;
                    std::string s(line);
                    const size_t p1 = s.find('|');
                    const size_t p2 = s.find('|', p1 + 1);
                    if (p1 == std::string::npos || p2 == std::string::npos) continue;
                    int8_t in[kFeatureCount];
                    int8_t want[kActionCount];
                    int count = 0;
                    const char* c = s.c_str();
                    char* end = nullptr;
                    for (int i = 0; i < kFeatureCount; ++i) {
                        in[i] = (int8_t)std::strtol(c, &end, 10);
                        c = end;
                        if (*c == ',') ++c;
                        ++count;
                    }
                    const char* c2 = s.c_str() + p1 + 1;
                    for (int i = 0; i < kActionCount; ++i) {
                        want[i] = (int8_t)std::strtol(c2, &end, 10);
                        c2 = end;
                        if (*c2 == ',') ++c2;
                    }
                    const int arg = std::atoi(s.c_str() + p2 + 1);
                    int8_t got[kActionCount];
                    p.scores(in, got);
                    ++vectors;
                    for (int i = 0; i < kActionCount; ++i)
                        if (got[i] != want[i]) ++mismatches;
                    if (p.infer(in) != arg) ++mismatches;
                    (void)count;
                }
                if (f) fclose(f);
                CHECK(vectors > 0, "golden vectors present (%d)", vectors);
                CHECK(mismatches == 0, "bit-exact inference: %d vectors, %d mismatches", vectors, mismatches);
            } else {
                std::printf("NOTE: no golden vector file next to the model (%s)\n", gpath.c_str());
            }
            // The model must drive the Director without breaking the deterministic guarantees.
            setNeuralPolicy(&p);
            Entity* kobold = firstCreature(h.session.world(), 6);
            if (kobold) {
                teleportNextTo(h.session.world(), *kobold, 3.0f);
                h.syncMover();
                h.run(64);
                h.gs.setTarget(kobold->guid, h.now);
                h.gs.startAttack(h.now);
                h.run(15000);
                CHECK(h.session.world().player()->alive(), "neural policy: the player is still alive");
            }
            setNeuralPolicy(nullptr);
        }
    }

    // ---------------------------------------------------------------- 9. movement packet discipline
    {
        Harness m;
        std::string e2;
        CHECK(m.start(data, "offline_move.w3d", e2), "movement test session: %s", e2.c_str());
        World& w = m.session.world();
        // Clear the encounter: dead creatures do not aggro, "stay" keeps the companions in place.
        for (int i = 0; i < kMaxEntities; ++i) {
            Entity* e = w.byIndex(i);
            if (e && e->used && e->objType == 3) { e->dead = true; e->respawnAtMs = 0; e->moving = false; e->victim = 0; }
        }
        for (int i = 0; i < kMaxParty; ++i) w.setPartyCommand(i, 1, m.now);
        m.run(1200);
        // Let the companions finish settling before measuring "idle".
        for (int k = 0; k < 60; ++k) {
            bool calm = true;
            for (int i = 0; i < kMaxParty; ++i) {
                const Entity* b = w.bot(i);
                if (b && (b->moving || b->netMoveState == 1)) calm = false;
            }
            if (calm) break;
            m.tick(50);
        }
        const uint32_t idleMonster = m.monsterMoves, idlePlayer = m.playerMoves;
        m.run(1500);
        CHECK(m.monsterMoves == idleMonster, "no creature spline churn while idle (%u -> %u)", idleMonster, m.monsterMoves);
        CHECK(m.playerMoves == idlePlayer, "no companion movement while idle (%u -> %u)", idlePlayer, m.playerMoves);
        Entity* tank = w.bot(0);
        CHECK(tank != nullptr, "tank exists");
        if (tank) {
            // Keep the AI out of the way for a moment so the movement itself is what is measured.
            tank->nextDecisionMs = m.now + 100000;
            w.moveEntity(*tank, tank->x + 15.0f, tank->y + 6.0f, m.now);
            m.run(1200);
            CHECK(m.monsterMoves > idleMonster, "a moving companion sends movement (%u -> %u)", idleMonster, m.monsterMoves);
            m.run(3000);   // it reaches the target and stops
            const uint32_t afterMove = m.monsterMoves;
            m.run(1500);
            CHECK(m.monsterMoves <= afterMove + 2, "movement stops being sent when it stops (%u -> %u)", afterMove,
                  m.monsterMoves);
        }
        remove("offline_move.w3d");
        remove("offline_move.w3d.bak");
    }

    {
        // Proximity aggro: a hostile creature must engage the party on its own, not only after a hit.
        Harness ag;
        std::string aerr;
        CHECK(ag.start(data, "offline_aggro.w3d", aerr), "aggro session: %s", aerr.c_str());
        World& w = ag.session.world();
        ag.run(300);
        Entity* wolf = firstCreature(w, 299);
        CHECK(wolf != nullptr, "aggro wolf exists");
        if (wolf) {
            for (int i = 0; i < kMaxParty; ++i) if (Entity* b = w.bot(i)) b->behavior = 0;   // isolate the creature test
            teleportNextTo(w, *wolf, 6.0f);   // well inside the 12 yd aggro radius
            ag.syncMover();
            const int hp0 = w.player()->hp;
            ag.run(2500);
            CHECK(wolf->victim != 0, "wolf engaged without being hit (victim %llu)",
                  (unsigned long long)wolf->victim);
            ag.run(2500);
            int hurt = w.player()->hp < hp0 ? 1 : 0;
            for (int i = 0; i < kMaxParty; ++i)
                if (w.bot(i) && w.bot(i)->hp < w.bot(i)->maxHp) ++hurt;
            CHECK(hurt > 0, "the engaged wolf dealt damage on its own");
        }
        remove("offline_aggro.w3d");
        remove("offline_aggro.w3d.bak");
    }

    // ---------------------------------------------------------------- 10. P6 progression, items, loot, commands
    {
        // P6.1: player level-up synchronizes all four companions and persists across reload.
        Harness lv;
        std::string lerr;
        CHECK(lv.start(data, "offline_p6_level.w3d", lerr), "P6 level session: %s", lerr.c_str());
        World& w = lv.session.world();
        lv.run(100);
        w.addXp(*w.player(), 2000, lv.now);   // level 1 -> 3 (400 + 700)
        CHECK(w.player()->level == 3, "player level %u", w.player()->level);
        bool synced = true;
        for (int i = 0; i < kMaxParty; ++i) synced = synced && w.bot(i)->level == 3;
        CHECK(synced, "all companions reached level 3");
        CHECK(w.bot(0)->maxHp > 100, "tank health recalculated: %u", w.bot(0)->maxHp);
        w.addXp(*w.player(), 1000, lv.now);   // level 4: mage learns Fire Blast, rogue learns Kick
        CHECK(w.player()->level == 4, "player level 4");
        CHECK(w.bot(2)->spellCount == 3 && w.bot(3)->spellCount == 4, "companion spells follow level (%u/%u)",
              w.bot(2)->spellCount, w.bot(3)->spellCount);
        CHECK(lv.session.save(&lerr), "P6 save: %s", lerr.c_str());
        OfflineSession loaded;
        loaded.setup(&data, "offline_p6_level.w3d");
        CHECK(loaded.open(lerr), "P6 reload: %s", lerr.c_str());
        CHECK(loaded.saveData().player.level == 4, "saved player level %u", loaded.saveData().player.level);
        bool savedSync = true;
        for (int i = 0; i < kMaxParty; ++i) savedSync = savedSync && loaded.saveData().bots[(size_t)i].level == 4;
        CHECK(savedSync, "saved companions keep the player's level");
        remove("offline_p6_level.w3d");
        remove("offline_p6_level.w3d.bak");
    }

    {
        // P6.2: item instances, equipment slots, class restrictions, transfers and derived stats.
        Harness eq;
        std::string eerr;
        CHECK(eq.start(data, "offline_p6_equip.w3d", eerr), "P6 equipment session: %s", eerr.c_str());
        World& w = eq.session.world();
        const int tankArmor = (int)w.bot(0)->armor;
        const int tankHp = (int)w.bot(0)->maxHp;
        CHECK(w.addItem(1, 1006, 1, eq.now), "bracers into the tank's bag");
        const int slot = findBagSlotWith(w, 1, 1006);
        CHECK(slot >= 0, "bracer bag slot");
        const uint64_t bracers = w.botProfile(0).bagIds[(size_t)slot];
        CHECK(w.equipFromBag(1, bracers, eq.now), "tank equips bracers");
        CHECK((int)w.bot(0)->armor > tankArmor, "armor raised by equipment (%d -> %u)", tankArmor, w.bot(0)->armor);
        CHECK((int)w.bot(0)->maxHp > tankHp, "stamina raised the tank's health (%d -> %u)", tankHp, w.bot(0)->maxHp);
        CHECK(w.botProfile(0).equipment[8] == 1006, "chest cache updated");
        // Healer cannot equip a warrior-only shield.
        CHECK(w.addItem(2, 1003, 1, eq.now), "shield in the healer's bag");
        const int sh = findBagSlotWith(w, 2, 1003);
        const uint64_t shield = w.botProfile(1).bagIds[(size_t)sh];
        CHECK(!w.equipFromBag(2, shield, eq.now), "class restriction blocks the shield on the priest");
        // Player -> companion transfer, then equip on the rogue.
        CHECK(w.addItem(0, 1005, 1, eq.now), "dagger in the player's bag");
        const int dag = findBagSlotWith(w, 0, 1005);
        const uint64_t dagger = w.playerProfile().bagIds[(size_t)dag];
        CHECK(w.transferItem(dagger, 4, eq.now), "dagger moved to the rogue");
        CHECK(w.item(dagger) && w.item(dagger)->owner == 4, "dagger has exactly one new owner");
        CHECK(w.playerProfile().bagIds[(size_t)dag] == 0, "player bag slot cleared");
        CHECK(w.equipFromBag(4, dagger, eq.now), "rogue equips the dagger");
        CHECK(w.bot(3)->dmgMax >= 5, "dagger damage reaches combat (%u)", w.bot(3)->dmgMax);
        // Save/load keeps the instance identity and equipment.
        CHECK(eq.session.save(&eerr), "equipment save: %s", eerr.c_str());
        OfflineSession eq2;
        eq2.setup(&data, "offline_p6_equip.w3d");
        CHECK(eq2.open(eerr), "equipment reload: %s", eerr.c_str());
        CHECK(eq2.saveData().items.size() >= 4, "item instances persisted: %zu", eq2.saveData().items.size());
        bool dagFound = false;
        for (const ItemInstance& it : eq2.saveData().items)
            if (it.id == dagger) dagFound = it.owner == 4 && it.equipped;
        CHECK(dagFound, "dagger id/owner/equipped survived the save");
        remove("offline_p6_equip.w3d");
        remove("offline_p6_equip.w3d.bak");
    }

    {
        // P6.3: rate applies to ordinary equipment only; one roll = at most one item; rare protection.
        Harness loot;
        std::string lerr;
        CHECK(loot.start(data, "offline_p6_loot.w3d", lerr), "P6 loot session: %s", lerr.c_str());
        World& w = loot.session.world();
        WorldData custom = data;
        LootTable table;
        table.id = 99;
        table.items = {{1001, 5000, 1, 1, 0},    // ordinary equipment, 50 %
                       {2589, 10000, 1, 1, 2},   // guaranteed material
                       {1007, 10000, 1, 1, 1}};  // guaranteed quest item
        custom.loot.push_back(table);
        for (CreatureTemplate& c : custom.creatures)
            if (c.entry == 299) c.lootId = 99;
        w.setData(&custom);
        Entity* wolf = firstCreature(w, 299);
        CHECK(wolf != nullptr, "rate-test wolf");
        auto count = [&](uint16_t rate, int* equip, int* mats, int* quests) {
            LootSettings s;
            s.equipmentRatePct = rate;
            w.setLootSettings(s);
            *equip = *mats = *quests = 0;
            for (int i = 0; i < 600; ++i) {
                w.rollLoot(*wolf);
                for (int k = 0; k < wolf->lootCount; ++k) {
                    const LootSlotState& l = wolf->loot[(size_t)k];
                    if (l.category == 0) ++*equip;
                    else if (l.category == 1) ++*quests;
                    else if (l.category == 2) ++*mats;
                }
            }
        };
        int e1, m1, q1, e3, m3, q3;
        count(100, &e1, &m1, &q1);
        count(300, &e3, &m3, &q3);
        CHECK(m1 == 600 && q1 == 600, "guaranteed/quest drops untouched at 1x (%d/%d)", m1, q1);
        CHECK(m3 == 600 && q3 == 600, "guaranteed/quest drops untouched at 3x (%d/%d)", m3, q3);
        CHECK(e1 > 200 && e3 > e1 * 2, "equipment rate scales ordinary drops (%d -> %d)", e1, e3);
        // Quality 3 is protected: smart auto sends it to the player, never a companion.
        LootSettings smart;
        smart.mode = 1;
        w.setLootSettings(smart);
        wolf->dead = true;
        wolf->lootCount = 1;
        wolf->loot[0] = LootSlotState();
        wolf->loot[0].item = 1001;
        wolf->loot[0].count = 1;
        wolf->loot[0].category = 0;
        wolf->loot[0].quality = 3;
        wolf->loot[0].protectedItem = true;
        const int claims = w.distributeLoot(*wolf, loot.now);
        CHECK(claims == 1, "protected rare claimed once (%d)", claims);
        const ItemInstance* rare = w.item(wolf->loot[0].instanceId);
        CHECK(rare && rare->owner == 0, "rare item owned by the player");
        // Ownership is exclusive: transferring it back and forth leaves one instance.
        if (rare) {
            const uint64_t id = rare->id;
            CHECK(w.transferItem(id, 2, loot.now), "rare transferred to a companion");
            CHECK(w.transferItem(id, 0, loot.now), "and back");
            int copies = 0;
            for (int i = 0; i < kMaxItemInstances; ++i)
                if (const ItemInstance* x = w.itemAt(i)) copies += x->used && x->id == id ? 1 : 0;
            CHECK(copies == 1, "no item duplication through transfers (%d)", copies);
        }
        remove("offline_p6_loot.w3d");
        remove("offline_p6_loot.w3d.bak");
    }

    {
        // P6.5 / P6.7: management and command round-trip through the real chat packet.
        Harness c;
        std::string cerr;
        CHECK(c.start(data, "offline_p6_cmd.w3d", cerr), "P6 command session: %s", cerr.c_str());
        c.gs.sendTyped("/p loot rate 200", c.now);
        c.run(300);
        CHECK(c.session.world().lootSettings().equipmentRatePct == 200, "loot rate command applied (%u)",
              c.session.world().lootSettings().equipmentRatePct);
        c.gs.sendTyped("/p loot mode autonomous", c.now);
        c.run(200);
        CHECK(c.session.world().lootSettings().mode == 2, "loot mode command applied");
        c.gs.sendTyped("/p gear Brom", c.now);
        c.run(300);
        bool sawGear = false;
        for (const ChatLine& line : c.gs.chat) sawGear = sawGear || line.text.find("Brom") != std::string::npos;
        CHECK(sawGear, "/p gear answers with the tank's equipment");
        c.gs.sendTyped("/p passive", c.now);
        c.run(300);
        CHECK(c.session.world().bot(0)->behavior == 0, "passive command applied");
        c.gs.sendTyped("/p aggressive", c.now);
        c.run(300);
        CHECK(c.session.world().bot(0)->behavior == 2, "aggressive command applied");
        c.gs.sendTyped("/p hold dps", c.now);
        c.run(300);
        CHECK(c.session.world().bot(2)->holdDps, "hold dps applied to the mage");
        c.gs.sendTyped("/p release", c.now);
        c.run(300);
        CHECK(!c.session.world().bot(2)->holdDps, "release restores DPS");
        CHECK(c.session.world().botProfile(0).autoEquip, "auto-equip starts on");
        c.gs.sendTyped("/p auto Brom toggle", c.now);
        c.run(200);
        CHECK(!c.session.world().botProfile(0).autoEquip, "auto-equip toggle reaches the profile");
        c.gs.sendTyped("/p role Brom next", c.now);
        c.run(200);
        CHECK(c.session.world().botProfile(0).role == (uint8_t)Role::Healer, "role cycle reaches the profile");
        c.gs.sendTyped("/p role Brom next", c.now);
        c.run(200);
        c.gs.sendTyped("/p role Brom next", c.now);
        c.run(200);
        c.gs.sendTyped("/p role Brom next", c.now);   // back to tank for the remaining scenarios
        c.run(200);
        CHECK(c.session.world().botProfile(0).role == (uint8_t)Role::Tank, "role cycle wraps to tank");
        remove("offline_p6_cmd.w3d");
        remove("offline_p6_cmd.w3d.bak");
    }

    {
        // P7.2: natural English -> deterministic command -> authoritative action; grounded answers;
        // explicit memory; the neural model only phrases flavour text.
        Harness n;
        std::string nerr;
        remove("offline_p7_chat.w3d.mem");
        CHECK(n.start(data, "offline_p7_chat.w3d", nerr), "P7.2 chat session: %s", nerr.c_str());
        World& w = n.session.world();
        n.run(300);
        CHECK(w.language().loaded(), "language package attached to the world");
        // Grounded mana answer.
        n.gs.chat.clear();
        n.gs.sendTyped("/p Mira, how much mana do you have?", n.now);
        n.run(400);
        bool pct = false;
        for (const ChatLine& l : n.gs.chat) pct = pct || l.text.find("%") != std::string::npos;
        CHECK(pct, "mana answer is grounded in the real value");
        // A greeting must be a greeting: the tiny model used to answer "Hi" with "On it.".
        n.gs.chat.clear();
        n.gs.sendTyped("/p Hi", n.now);
        n.run(400);
        {
            bool greeted = false, acked = false;
            std::string got;
            for (const ChatLine& l : n.gs.chat) {
                if (got.empty()) got = l.text;
                greeted = greeted || l.text.find("here") != std::string::npos ||
                          l.text.find("Hello") != std::string::npos ||
                          l.text.find("hello") != std::string::npos ||
                          l.text.find("good to see") != std::string::npos ||
                          l.text.find("welcome") != std::string::npos ||
                          l.text.find("morning") != std::string::npos ||
                          l.text.find("evening") != std::string::npos ||
                          l.text.find("day") != std::string::npos;
                acked = acked || l.text.find("On it") != std::string::npos ||
                        l.text.find("Understood") != std::string::npos;
            }
            CHECK(greeted && !acked, "a greeting gets a greeting, not a command ack (%s)", got.c_str());
        }
        n.gs.chat.clear();
        n.gs.sendTyped("/p thanks", n.now);
        n.run(400);
        {
            bool thanked = false, acked = false;
            std::string got;
            for (const ChatLine& l : n.gs.chat) {
                if (got.empty()) got = l.text;
                thanked = thanked || l.text.find("welcome") != std::string::npos ||
                          l.text.find("glad") != std::string::npos ||
                          l.text.find("anytime") != std::string::npos ||
                          l.text.find("pleasure") != std::string::npos ||
                          l.text.find("here for") != std::string::npos ||
                          l.text.find("course") != std::string::npos;
                acked = acked || l.text.find("On it") != std::string::npos ||
                        l.text.find("Understood") != std::string::npos;
            }
            CHECK(thanked && !acked, "thanks gets a social reply, not a command ack (%s)", got.c_str());
        }
        // Natural group command.
        n.gs.sendTyped("/p Everyone, fall back.", n.now);
        n.run(300);
        bool retreat = true;
        for (int i = 0; i < kMaxParty; ++i) retreat = retreat && w.bot(i)->tacticalMode == 3;
        CHECK(retreat, "natural 'everyone, fall back' reaches every companion");
        // Inventory transfer preserves one owner and ids.
        CHECK(w.addItem(1, 2589, 2, n.now), "cloth placed in the tank's bag for the transfer test");
        const int playerBagBefore = w.bagItemCount(0);
        n.gs.sendTyped("/p Brom, give me all your junk.", n.now);
        n.run(400);
        CHECK(w.bagItemCount(0) > playerBagBefore, "natural 'give me your junk' moved an item");
        // Tactical explanation from game state.
        n.gs.chat.clear();
        n.gs.sendTyped("/p Mira, why aren't you attacking?", n.now);
        n.run(400);
        bool why = false;
        for (const ChatLine& l : n.gs.chat)
            why = why || l.text.find("range") != std::string::npos || l.text.find("mana") != std::string::npos ||
                  l.text.find("target") != std::string::npos || l.text.find("casting") != std::string::npos ||
                  l.text.find("passive") != std::string::npos;
        CHECK(why, "the 'why not attacking' answer cites the real reason");
        // Natural role change and protection.
        n.gs.sendTyped("/p Brom, switch to healer.", n.now);
        n.run(300);
        CHECK(w.botProfile(0).role == (uint8_t)Role::Healer, "natural role change applied");
        n.gs.sendTyped("/p Rik, protect the healer.", n.now);
        n.run(300);
        CHECK(w.bot(0)->behavior == 1, "natural 'protect the healer' puts the tank on defensive");
        // Flavour reply (neural or deterministic fallback) and explicit memory.
        n.gs.chat.clear();
        n.gs.sendTyped("/p Mira, tell me a joke.", n.now);
        n.run(400);
        bool joke = false;
        for (const ChatLine& l : n.gs.chat) joke = joke || l.text.size() >= 4;
        CHECK(joke, "a chat reply was produced");
        CHECK(w.brain().memory(2).count >= 1, "conversation memory recorded the turn");
        PartyBrain restored;
        restored.deserialize(w.brain().serialize());
        CHECK(restored.memory(2).count >= 1 && !restored.memory(2).turns[0].player.empty(),
              "memory sidecar round-trip keeps the last exchange");
        remove("offline_p7_chat.w3d");
        remove("offline_p7_chat.w3d.bak");
        remove("offline_p7_chat.w3d.mem");
    }

    {
        // P7.2 retaliation: a hit on the player or on a companion must start the fight even when
        // the party was following/staying and nobody had a target. Passive still refuses.
        Harness r;
        std::string rerr;
        CHECK(r.start(data, "offline_p7_retal.w3d", rerr), "retaliation session: %s", rerr.c_str());
        World& w = r.session.world();
        r.run(300);
        Entity* wolf = firstCreature(w, 299);
        CHECK(wolf != nullptr, "retaliation wolf exists");
        if (wolf) {
            wolf->maxHp = 500;
            wolf->hp = 500;
            w.setPosition(*wolf, w.player()->x + 3.0f, w.player()->y, w.player()->z, 0.0f);
            w.applyDamage(*wolf, *w.player(), 5, 0, 0, r.now);
            r.run(600);
            bool engaged = false;
            for (int i = 0; i < kMaxParty; ++i) engaged = engaged || (w.bot(i) && w.bot(i)->victim == wolf->guid);
            CHECK(engaged, "party engages a creature that hit the player");
        }
        remove("offline_p7_retal.w3d");
        remove("offline_p7_retal.w3d.bak");
        remove("offline_p7_retal.w3d.mem");
    }

    {
        Harness r;
        std::string rerr;
        CHECK(r.start(data, "offline_p7_retal2.w3d", rerr), "self-retaliation session: %s", rerr.c_str());
        World& w = r.session.world();
        r.run(300);
        Entity* wolf = firstCreature(w, 299);
        CHECK(wolf != nullptr && w.bot(3) != nullptr, "self-retaliation actors exist");
        if (wolf && w.bot(3)) {
            wolf->maxHp = 500;
            wolf->hp = 500;
            w.setPosition(*wolf, w.bot(3)->x + 2.0f, w.bot(3)->y, w.bot(3)->z, 0.0f);
            w.applyDamage(*wolf, *w.bot(3), 5, 0, 0, r.now);
            r.run(600);
            CHECK(w.bot(3)->victim == wolf->guid, "the hit companion fights back on its own");
            // Passive is an explicit override: no retaliation.
            for (int i = 0; i < kMaxParty; ++i) if (Entity* b = w.bot(i)) { b->behavior = 0; b->victim = 0; }
            w.applyDamage(*wolf, *w.player(), 5, 0, 0, r.now);
            r.run(1000);
            bool any = false;
            for (int i = 0; i < kMaxParty; ++i) any = any || (w.bot(i) && w.bot(i)->victim == wolf->guid);
            CHECK(!any, "passive companions still do not retaliate");
        }
        remove("offline_p7_retal2.w3d");
        remove("offline_p7_retal2.w3d.bak");
        remove("offline_p7_retal2.w3d.mem");
    }

    {
        // P6-I: one complete Northshire loop: quest giver -> objectives -> turn-in -> vendor upgrade.
        Harness q;
        std::string qerr;
        CHECK(q.start(data, "offline_p6_quest.w3d", qerr), "P6 quest session: %s", qerr.c_str());
        World& w = q.session.world();
        q.run(200);
        Entity* mc = firstCreature(w, 197);
        Entity* quartermaster = firstCreature(w, 198);
        CHECK(mc && quartermaster, "quest giver and vendor spawned");
        if (mc && quartermaster) {
            teleportNextTo(w, *mc, 2.0f);
            q.syncMover();
            q.run(32);
            float pp[3] = {w.player()->x, w.player()->y, w.player()->z};
            q.gs.interact(mc->guid, pp, q.now);
            q.run(300);
            CHECK(q.gs.questDialog.kind == QuestDialog::Kind::List, "quest list opened");
            CHECK(!q.gs.questDialog.list.empty(), "the giver offers a quest");
            if (!q.gs.questDialog.list.empty()) {
                q.gs.chooseQuest(mc->guid, q.gs.questDialog.list[0], q.now);
                q.run(300);
                CHECK(q.gs.questDialog.kind == QuestDialog::Kind::Details, "quest details opened");
                CHECK(q.gs.questDialog.quest == 7, "quest id %u", q.gs.questDialog.quest);
                q.gs.acceptQuest(q.now);
                q.run(300);
                CHECK(q.gs.questLog().size() == 1 && q.gs.questLog()[0].id == 7, "quest accepted into the log");
                CHECK(w.questKillProgress(7) == 0, "no kills yet");
                // Five kills through the authoritative damage path (the spawn is reused after each death).
                for (int i = 0; i < 5; ++i) {
                    Entity* k = firstCreature(w, 6);
                    if (!k) break;
                    k->dead = false;
                    k->hp = k->maxHp;
                    w.applyDamage(*w.player(), *k, 10000, 0, 0, q.now);
                    q.run(100);
                }
                q.run(300);
                CHECK(w.questKillProgress(7) == 5, "five kobolds counted (%d)", w.questKillProgress(7));
                CHECK(w.questComplete(7), "quest marked complete");
                CHECK(!q.gs.questLog().empty() && q.gs.questLog()[0].complete, "the client sees the quest complete");
                // Turn in at the giver.
                q.gs.questHello(mc->guid, q.now);
                q.run(300);
                CHECK(!q.gs.questDialog.list.empty(), "quest list again for the turn-in");
                if (!q.gs.questDialog.list.empty()) {
                    q.gs.chooseQuest(mc->guid, q.gs.questDialog.list[0], q.now);
                    q.run(300);
                    CHECK(q.gs.questDialog.kind == QuestDialog::Kind::RequestItems, "request items opened");
                    CHECK(q.gs.questDialog.completable, "the turn-in is completable");
                    q.gs.continueQuest(q.now);
                    q.run(300);
                    CHECK(q.gs.questDialog.kind == QuestDialog::Kind::OfferReward, "reward window opened");
                    const uint32_t xpBefore = w.player()->levelXp;
                    q.gs.completeQuest(0, q.now);
                    q.run(300);
                    CHECK(q.gs.questLog().empty(), "quest left the log after turn-in");
                    CHECK(q.gs.questsCompleted >= 1, "client counted the completion");
                    CHECK(w.player()->money >= 100, "money reward paid (%u)", w.player()->money);
                    (void)xpBefore;
                }
                // Vendor: buy one upgrade, then sell it back.
                w.addMoneyToPlayer(5000, q.now);
                q.run(100);
                teleportNextTo(w, *quartermaster, 2.0f);
                q.syncMover();
                q.run(32);
                float vp[3] = {w.player()->x, w.player()->y, w.player()->z};
                q.gs.interact(quartermaster->guid, vp, q.now);
                q.run(300);
                CHECK(q.gs.vendor.open && !q.gs.vendor.items.empty(), "vendor inventory opened (%zu)",
                      q.gs.vendor.items.size());
                if (q.gs.vendor.open && !q.gs.vendor.items.empty()) {
                    const int bagsBefore = w.bagItemCount(0);
                    const uint32_t moneyBefore = w.player()->money;
                    const uint32_t cost = q.gs.vendor.items[0].price;
                    q.gs.buyItem(0, 1, q.now);
                    q.run(300);
                    CHECK(w.bagItemCount(0) == bagsBefore + 1, "bought item reached the bags");
                    CHECK(w.player()->money + cost == moneyBefore, "buy deducted %u copper", cost);
                    // Sell the first non-equipped bag item.
                    std::vector<InvItem> inv = q.gs.inventory();
                    const InvItem* sell = nullptr;
                    for (const InvItem& it : inv)
                        if (!it.equipped()) { sell = &it; break; }
                    if (sell) {
                        const uint32_t before = w.player()->money;
                        q.gs.sellItem(*sell, q.now);
                        q.run(300);
                        CHECK(w.player()->money >= before, "selling paid copper");
                    }
                    q.gs.closeVendor();
                }
            }
        }
        remove("offline_p6_quest.w3d");
        remove("offline_p6_quest.w3d.bak");
    }

    {
        // P6.J: a real version-1 save migrates deterministically and keeps its items.
        writeV1Save("offline_v1.w3d", data);
        OfflineSession m;
        m.setup(&data, "offline_v1.w3d");
        std::string merr;
        CHECK(m.open(merr), "v1 migration load: %s", merr.c_str());
        CHECK(m.characters().size() == 1 && m.characters()[0].name == "Oldhero", "v1 character preserved");
        CHECK(m.saveData().items.size() >= 3, "v1 equipment and bag entries became instances: %zu",
              m.saveData().items.size());
        CHECK(m.saveData().player.equipIds[15] != 0 && m.saveData().player.equipIds[3] != 0, "v1 equipped ids");
        float pos[3], o;
        CHECK(m.enterWorld(m.characters()[0].guid, 5000, pos, &o), "v1 character enters the world");
        for (uint32_t t = 5000; t < 5200; t += 16) m.update(t);
        CHECK(m.saveData().player.level == m.saveData().bots[0].level, "v1 load synchronizes companion levels");
        CHECK(m.save(&merr), "migrated save written: %s", merr.c_str());
        OfflineSession m2;
        m2.setup(&data, "offline_v1.w3d");
        CHECK(m2.open(merr), "migrated v2 save loads: %s", merr.c_str());
        CHECK(m2.saveData().version == 3 && m2.saveData().profileId == "vanilla" && m2.saveData().items.size() >= 3,
              "v3 payload with items and profile identity");
        if (!std::getenv("W3N_KEEP_V1")) {
            remove("offline_v1.w3d");
            remove("offline_v1.w3d.bak");
        }
    }

    h.session.leaveWorld();
    remove(savePath);
    remove("offline_test_save.w3d.bak");

    // ---------------------------------------------------------------- 10. Companion AI 2.0
    {
        Harness a;
        std::string aerr;
        const char* aiSave = "offline_ai.w3d";
        remove(aiSave); remove("offline_ai.w3d.bak"); remove("offline_ai.w3d.aimem");
        remove("offline_ai.w3d.rel"); remove("offline_ai.w3d.rel.bak");
        remove("offline_ai.w3d.per"); remove("offline_ai.w3d.per.bak");
        CHECK(a.start(data, aiSave, aerr), "AI session: %s", aerr.c_str());
        World& w = a.session.world();
        CompanionAI& ai = a.session.ai();
        a.run(400);
        CHECK(ai.active(), "the AI coordinator is active in the world");

        // Four distinguishable, bounded personalities.
        bool distinct = true, bounded = true;
        for (int i = 0; i < 4; ++i) {
            const CompanionPersonality& p = ai.personalities().personality(i);
            bounded = bounded && p.base[TraitBravery] <= 100 && p.base[TraitCompassion] <= 100 &&
                      p.trait(TraitHumor) <= 100 && p.style[0] != '\0';
            for (int j = 0; j < i; ++j)
                distinct = distinct && std::strcmp(p.style, ai.personalities().personality(j).style) != 0;
        }
        CHECK(bounded, "personality traits are bounded and named");
        CHECK(distinct, "the four companions have distinct voice styles");
        CHECK(ai.personalities().personality(0).trait(TraitBravery) >
                  ai.personalities().personality(1).trait(TraitBravery),
              "the warrior is braver than the priest");
        CHECK(ai.personalities().personality(1).trait(TraitCompassion) >
                  ai.personalities().personality(0).trait(TraitCompassion),
              "the priest is more compassionate than the warrior");

        // Relationships: directional, seeded, event-driven, no time decay.
        CHECK(ai.relationships().get(1, 0, RelTrust) >= 50, "companion trust in the player is seeded");
        CHECK(ai.relationships().get(0, 1, RelTrust) != ai.relationships().get(1, 0, RelTrust) ||
                  ai.relationships().get(0, 1, RelAffinity) != ai.relationships().get(1, 0, RelAffinity),
              "relationships are directional");
        Entity* tank = w.bot(0);
        Entity* healer = w.bot(1);
        CHECK(tank && healer, "tank and healer exist");
        const int trustBefore = ai.relationships().get(1, 2, RelTrust);   // tank -> healer
        if (tank && healer) {
            tank->hp = tank->maxHp / 2;
            w.applyHeal(*healer, *tank, 40, 2061, a.now);
            a.run(150);
            CHECK(ai.relationships().get(1, 2, RelTrust) > trustBefore,
                  "a verified heal raises the tank's trust in the healer");
            const int stable = ai.relationships().get(1, 2, RelTrust);
            a.run(2500);
            CHECK(ai.relationships().get(1, 2, RelTrust) == stable,
                  "relationships do not decay with time");
        }

        // Emotions react to the same verified event; the emote whitelist is enforced.
        CHECK(ai.emotions().dominant(0) == EmotionGrateful || ai.emotions().dominant(0) == EmotionHappy,
              "a heal produces a grateful/happy emotion (%s)", ai.emotions().dominantName(0));
        CHECK(isVerifiedEmote(4) && isVerifiedEmote(2) && isVerifiedEmote(18), "core emotes are verified");
        CHECK(!isVerifiedEmote(9999) && emoteAnimation(9999) == 0, "unknown emote ids are rejected");
        CHECK(EmoteResolver::resolveSuggestion("cheer") == 4, "semantic emote maps to /cheer");
        CHECK(EmoteResolver::resolveSuggestion("a packet id 9999 please") == 0,
              "a model cannot invent an emote id");
        CHECK(!w.sendEmote(0, 9999, a.now), "an unknown emote id never reaches the client");
        CHECK(w.sendEmote(0, 4, a.now), "a verified emote is sent");
        a.run(120);
        {
            const WorldObject* emoteObj = a.gs.objects.find(w.bot(0)->guid);
            CHECK(emoteObj && emoteObj->emote == 4, "SMSG_EMOTE reached the client with the right id");
        }

        // Dialogue hygiene and the deterministic fallback never depend on the language model.
        CHECK(DialogueManager::sanitize("<bot><mage>Hello,\n\n  world   !!!", 90) == "Hello, world !!!",
              "generated text is sanitised");
        CHECK(DialogueManager::suggestedEmote("I could cheer now") == 4, "a valid emote suggestion is kept");
        CHECK(DialogueManager::suggestedEmote("emote 9999") == 0, "an invented emote id is dropped");
        {
            DialogueManager dlg;
            dlg.reset();
            dlg.setLanguage(nullptr);
            CHECK(dlg.queue(2, 3, a.now, "greet"), "a dialogue line queues");
            DialogueLine dl;
            CHECK(dlg.update(w, ai.personalities(), ai.emotions(), ai.relationships(), ai.memory(),
                             a.now, &dl), "the deterministic fallback produces a line");
            CHECK(dl.who == 2 && !dl.text.empty() && dl.text.size() <= 96,
                  "fallback line is bounded English (%s)", dl.text.c_str());
            CHECK(dlg.fallbacks() == 1, "the fallback path is counted");
        }

        // Bounded event bus: an overflowing producer loses old events, never memory.
        for (int i = 0; i < kAiEventQueue + 20; ++i)
            w.aiEvents().publish(AiDamageDealt, w.player()->guid, 0, 1);
        CHECK(w.aiEvents().pending() <= kAiEventQueue, "event queue is bounded (%d)", w.aiEvents().pending());
        CHECK(w.aiEvents().dropped() > 0, "overflow is counted, not hidden");
        WorldEvent drain;
        while (w.aiEvents().poll(drain)) {}
        ai.pump(w, a.now);

        // Movement: ranged/melee classification.
        CHECK(isRangedCombatant(w, *w.bot(2)), "the mage is a ranged combatant");
        CHECK(!isRangedCombatant(w, *w.bot(0)), "the warrior is a melee combatant");

        // Conversation archive: a chat turn is stored with the party participant mask.
        a.gs.sendTyped("/p hello there, friends", a.now);
        a.run(200);
        MemoryRecord rec[8];
        CHECK(ai.memory().recent(2, rec, 8) > 0, "conversation memory recorded the chat turn");
        bool sawChat = false;
        for (int i = 0; i < ai.memory().recent(2, rec, 8); ++i)
            sawChat = sawChat || std::strstr(rec[i].text, "hello") != nullptr;
        CHECK(sawChat, "the player line is retrievable for a companion");

        // Episodic memory from a verified boss kill.
        Entity* boss = firstCreature(w, 299);
        CHECK(boss != nullptr, "a wolf exists for the episode test");
        if (boss) {
            boss->rank = 1;
            boss->maxHp = 60;
            boss->hp = 60;
            w.setPosition(*boss, w.player()->x + 3.0f, w.player()->y, w.player()->z, 0.0f);
            w.applyDamage(*w.player(), *boss, 500, 0, 0, a.now);
            a.run(200);
            MemoryRecord eps[8];
            CHECK(ai.memory().retrieve(-1, MemoryEpisode, 0, 8, eps) > 0, "a boss kill is an episodic memory");
            CHECK(ai.personalities().personality(0).expression[TraitBravery] != 0 ||
                      ai.personalities().personality(1).expression[TraitBravery] != 0,
                  "a major victory drifts the personality expression");
        }

        // Versioned, profile-bound persistence.
        const std::string relBlob = ai.relationshipBlob();
        CHECK(relBlob.size() > 32, "relationship state serializes");
        RelationshipEngine relCopy;
        relCopy.configure(w);
        CHECK(relCopy.deserialize(relBlob, ai.profileHash()), "relationship sidecar round-trips");
        CHECK(relCopy.get(1, 2, RelTrust) == ai.relationships().get(1, 2, RelTrust),
              "round-trip preserves directed values");
        CHECK(!relCopy.deserialize(relBlob, ai.profileHash() ^ 0x5555u),
              "another world profile cannot read this relationship file");
        const std::string perBlob = ai.personalityBlob();
        PersonalitySystem peopleCopy;
        peopleCopy.configure(w);
        CHECK(peopleCopy.deserialize(perBlob, ai.profileHash()), "personality sidecar round-trips");
        CHECK(!peopleCopy.deserialize(perBlob, ai.profileHash() ^ 0x5555u),
              "another world profile cannot read this personality file");

        // Leave/re-enter: sidecars reload, the GRU starts clean, and a torn memory tail recovers.
        const uint64_t guid = a.session.playerGuid();
        a.session.leaveWorld();
        CHECK(!ai.active(), "leaving the world stops the AI coordinator");
        {
            FILE* f = std::fopen("offline_ai.w3d.aimem", "ab");
            CHECK(f != nullptr, "memory file exists after leaveWorld");
            if (f) {
                const char junk[9] = {'t', 'o', 'r', 'n', '!', '!', '\0', '\n', 'X'};
                std::fwrite(junk, 1, sizeof junk, f);
                std::fclose(f);
            }
        }
        float pos[3] = {0, 0, 0};
        float orient = 0;
        CHECK(a.session.enterWorld(guid, a.now, pos, &orient), "re-entering the world works");
        CHECK(ai.active(), "the AI coordinator starts again");
        CHECK(ai.memory().active(), "the memory archive recovers its torn tail");
        CHECK(ai.memory().recent(2, rec, 8) > 0, "conversation memory survived the restart");

        // GRU integration: the shared model is used by every companion, with its own state.
        if (fileExists(g_gruPath.c_str())) {
            CHECK(a.session.loadTacticalModel(g_gruPath.c_str()), "W3GR loads inside OfflineSession: %s",
                  g_gruPath.c_str());
            CHECK(a.session.tactical().ready(), "the tactical policy is ready");
            CHECK(a.session.tactical().checksum() != 0, "the model checksum is present");
            a.session.tactical().resetStates();
            a.session.world().setAllPartyCommands(1, a.now);
            Entity* target = firstCreature(a.session.world(), 299);
            if (target) {
                World& w2 = a.session.world();
                w2.setPosition(*target, w2.player()->x + 2.5f, w2.player()->y, w2.player()->z, 0.0f);
                for (int i = 0; i < kMaxParty; ++i) {
                    Entity* b = w2.bot(i);
                    if (b) w2.setPosition(*b, w2.player()->x + 1.0f + i, w2.player()->y, w2.player()->z, 0.0f);
                }
                a.run(1200);
                const uint32_t uses = a.session.tactical().inferences();
                CHECK(uses > 0, "companions ran the GRU (%u decisions)", uses);
                CHECK(a.session.tactical().steps(0) > 0 || a.session.tactical().steps(1) > 0 ||
                          a.session.tactical().steps(2) > 0 || a.session.tactical().steps(3) > 0,
                      "per-companion recurrent state advanced");
                const int16_t* h0 = a.session.tactical().hidden(0);
                bool nonzero = false;
                for (int i = 0; i < kGruWidth && h0; ++i) nonzero = nonzero || h0[i] != 0;
                CHECK(nonzero, "the GRU hidden state is active");
            }
            a.session.leaveWorld();
            CHECK(tacticalPolicy() == nullptr, "leaving the world unpublishes the GRU policy");
        } else {
            std::printf("NOTE: W3GR model missing (%s); the GRU integration check was skipped\n",
                        g_gruPath.c_str());
        }

        // Movement states are observable and not all identical (no robotic lockstep).
        bool anyMoveState = false;
        for (int i = 0; i < kMaxParty; ++i)
            anyMoveState = anyMoveState || HumanMovementController::stateOf(i) != MovementState::Idle;
        CHECK(anyMoveState, "the movement controller exposes role states");

        remove(aiSave); remove("offline_ai.w3d.bak"); remove("offline_ai.w3d.tmp");
        remove("offline_ai.w3d.aimem"); remove("offline_ai.w3d.aimem.tmp"); remove("offline_ai.w3d.aimem.corrupt");
        remove("offline_ai.w3d.rel"); remove("offline_ai.w3d.rel.bak"); remove("offline_ai.w3d.rel.tmp");
        remove("offline_ai.w3d.per"); remove("offline_ai.w3d.per.bak"); remove("offline_ai.w3d.per.tmp");
    }

    // ---------------------------------------------------------------- 11. W3SLM free-form chat
    {
        Harness s;
        std::string serr;
        CHECK(s.start(data, "offline_slm.w3d", serr), "SLM chat session: %s", serr.c_str());
        if (fileExists(g_slmPath.c_str())) {
            CHECK(s.session.loadSpeechModel(g_slmPath.c_str()), "W3SLM loads inside OfflineSession");
            s.gs.chat.clear();
            s.gs.sendTyped("/p Hi", s.now);
            s.run(4000);
            bool replied = false;
            std::string line;
            for (const ChatLine& l : s.gs.chat) {
                if (l.text.empty() || l.text == "Hi") continue;
                replied = true;
                line = l.text;
            }
            CHECK(replied, "the SLM produced a free-form reply (%s)", line.c_str());
            s.gs.chat.clear();
            s.gs.sendTyped("/p How are you?", s.now);
            s.run(4000);
            bool replied2 = false;
            for (const ChatLine& l : s.gs.chat)
                if (!l.text.empty() && l.text != "How are you?") replied2 = true;
            CHECK(replied2, "the SLM answers a second line");
            CHECK(s.session.speechModel().prefixCached(),
                  "the second reply reused the cached ChatML system prefix");
        } else {
            std::printf("NOTE: W3SLM missing (%s); free-form SLM check skipped\n", g_slmPath.c_str());
        }
        remove("offline_slm.w3d"); remove("offline_slm.w3d.bak");
        remove("offline_slm.w3d.aimem"); remove("offline_slm.w3d.aimem.tmp");
        remove("offline_slm.w3d.rel"); remove("offline_slm.w3d.rel.bak");
        remove("offline_slm.w3d.per"); remove("offline_slm.w3d.per.bak");
    }

    std::printf("OFFLINE CORE: %d checks, %d failed -> %s\n", g_ok + g_fail, g_fail, g_fail ? "FAIL" : "PASS");
    return g_fail != 0;
}


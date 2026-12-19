#include "login.hpp"

#include <cstdio>
#include <cstring>
#include <cstdarg>
#include <string.h>
#include <sys/stat.h>
#ifdef __3DS__
#include <malloc.h>
#include <3ds.h>
#endif

#include <algorithm>

#include "glue_data.hpp"
#include "perflog.hpp"
#include "ui_style.hpp"
#include "world.h"

static const char* kCfgPath = "sdmc:/3ds/w3dproto/login.cfg";
static const char* kGluePath = "sdmc:/3ds/w3dproto/glue.txt";
static const char* kOfflineModelPath = "sdmc:/3ds/w3dproto/offline/party.w3nn";
static const char* kOfflineTracePath = "sdmc:/3ds/w3dproto/offline_trace.txt";
static const char* kOfflineBuildTag = "offline-2026-11-17-p72";

static bool fileExists(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

static bool parseHexKey(const std::string& text, w3n::Bytes& out) {
    out.clear();
    if (text.empty()) return true;
    if (text.size() != 32) return false;
    for (size_t i = 0; i < text.size(); i += 2) {
        char* end = nullptr;
        const unsigned long v = strtoul(text.substr(i, 2).c_str(), &end, 16);
        if (!end || *end) return false;
        out.push_back((uint8_t)v);
    }
    return out.size() == 16;
}

// Offline companions and creatures are server-driven, so their Z must follow the same terrain
// the player walks on. Without this the bots keep the spawn height and walk on air.
static bool offlineGroundAt(float x, float y, float zRef, float* z) {
    bool held = false;
    return streamerFloorHeight(x, y, zRef, z, nullptr, &held) && !held;
}

namespace {
bool copyFile(const char* src, const char* dst) {
    FILE* in = fopen(src, "rb");
    if (!in) return false;
    FILE* out = fopen(dst, "wb");
    if (!out) { fclose(in); return false; }
    char buf[4096];
    size_t n;
    bool ok = true;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0)
        if (fwrite(buf, 1, n, out) != n) { ok = false; break; }
    fclose(in);
    if (fclose(out) != 0) ok = false;
    return ok;
}

void ensureDir(const std::string& path) { mkdir(path.c_str(), 0777); }

// Vanilla only: keep the old global save as a one-time migration, never expose it to Turtle.
void migrateLegacyVanillaSave(const w3n::offline::ProfilePaths& p) {
    if (!p.legacySavePath || !fileExists(p.legacySavePath) || fileExists(p.savePath)) return;
    if (!copyFile(p.legacySavePath, p.savePath)) return;
    const std::string bak = std::string(p.savePath) + ".legacy.bak";
    copyFile(p.legacySavePath, bak.c_str());
}
}  // namespace

// A crash that leaves no frame of evidence is expensive: every offline step appends one line to a
// small file and closes it at once, so even a hard fault leaves a trace on the SD card.
static void offlineTrace(const char* fmt, ...) {
    FILE* f = fopen(kOfflineTracePath, "a");
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

void LoginFlow::init() {
    remove(kOfflineTracePath);
    offlineTrace("boot %s", kOfflineBuildTag);
    FILE* f = fopen(kCfgPath, "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof line, f)) {
            std::string s(line);
            while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
            size_t eq = s.find('=');
            if (eq == std::string::npos) continue;
            std::string k = s.substr(0, eq), v = s.substr(eq + 1);
            if (k == "server") server_ = v;
            else if (k == "account") account_ = v;
            else if (k == "protocol") protocol_ = atoi(v.c_str()) == 8 ? 8 : 3;
            else if (k == "client") { forever_ = v == "forever"; turtle_ = v == "turtle"; }   // 6.58 / Forever
            else if (k == "forever_build") foreverBuild_ = (uint32_t)strtoul(v.c_str(), nullptr, 10);
            else if (k == "forever_auth_key") parseHexKey(v, foreverAuthKey_);
            else if (k == "forever_ca") foreverCa_ = v;
            else if (k == "log") logOn_ = atoi(v.c_str()) != 0;
            else if (k == "realm") lastRealm_ = v;
            else if (k == "character") lastChar_ = v;
            else if (k == "offline_profile") w3n::offline::parseProfileId(v, offlineProfile_);
        }
        fclose(f);
    }
    texts_.load(kGluePath);   // optional: the game's own texts, clothes of new characters, zone names
    if (foreverAuthKey_.empty()) parseHexKey("0597e74b01a3f779d849ffe9b3270196", foreverAuthKey_);   // 1.60.1.70888
    phase_ = Phase::Menu;
    offlineTrace("init done");
}

void LoginFlow::saveConfig() {
    mkdir("sdmc:/3ds", 0777);
    mkdir("sdmc:/3ds/w3dproto", 0777);
    FILE* f = fopen(kCfgPath, "w");
    if (!f) return;
    // The password is never stored.
    std::string authKey;
    for (uint8_t b : foreverAuthKey_) { char h[3]; snprintf(h, sizeof h, "%02x", b); authKey += h; }
    fprintf(f, "server=%s\naccount=%s\nprotocol=%d\nclient=%s\nlog=%d\nrealm=%s\ncharacter=%s\noffline_profile=%s\nforever_build=%u\nforever_auth_key=%s\nforever_ca=%s\n",
            server_.c_str(), account_.c_str(), protocol_, forever_ ? "forever" : (turtle_ ? "turtle" : "vanilla"), logOn_ ? 1 : 0,
            lastRealm_.c_str(), lastChar_.c_str(), w3n::offline::profileKey(offlineProfile_),
            (unsigned)foreverBuild_, authKey.c_str(), foreverCa_.c_str());
    fclose(f);
}

bool LoginFlow::editText(const char* hint, std::string& value, bool password, int maxLen) {
    SwkbdState kb;
    char buf[128];
    swkbdInit(&kb, SWKBD_TYPE_WESTERN, 2, std::min<int>(maxLen, (int)sizeof(buf) - 1));
    swkbdSetHintText(&kb, hint);
    if (!password) swkbdSetInitialText(&kb, value.c_str());
    swkbdSetPasswordMode(&kb, password ? SWKBD_PASSWORD_HIDE_DELAY : SWKBD_PASSWORD_NONE);
    swkbdSetValidation(&kb, SWKBD_NOTEMPTY_NOTBLANK, 0, 0);
    SwkbdButton b = swkbdInputText(&kb, buf, sizeof buf);
    ui_.touched();
    if (b != SWKBD_BUTTON_RIGHT) return false;
    value = buf;
    memset(buf, 0, sizeof buf);
    return true;
}

void LoginFlow::message(const std::string& text) {
    model_.message = text;
    wait_.clear();
    waitFixed_ = false;
    busy_ = Busy::None;
    ui_.touched();
}

// ----------------------------------------------------------------- what the screens ask for
void LoginFlow::act(GlueAction a) {
    using ui::tr;
    switch (a) {
        case GlueAction::None: break;
        case GlueAction::EditServer:
            if (editText(tr("Server: host or host:port (3724 by default)", "Сервер: адрес или адрес:порт (по умолчанию 3724)"), server_, false))
                saveConfig();
            break;
        case GlueAction::EditAccount:
            if (editText(tr("Account name", "Учётная запись"), account_, false, 32)) saveConfig();
            break;
        case GlueAction::EditPassword: {
            std::string p;
            if (editText(tr("Password", "Пароль"), p, true, 32)) { std::fill(password_.begin(), password_.end(), '\0'); password_ = p; }
            std::fill(p.begin(), p.end(), '\0');
            break;
        }
        case GlueAction::Login:
            if (account_.empty() && !editText(tr("Account name", "Учётная запись"), account_, false, 32)) break;
            saveConfig();
            if (password_.empty()) {
                std::string p;
                if (!editText(tr("Password", "Пароль"), p, true, 32)) break;
                password_ = p;
                std::fill(p.begin(), p.end(), '\0');
            }
            wait_ = tr("Connecting...", "Соединение...");
            waitFixed_ = false;
            pending_ = Pending::Auth;   // next frame (the dialog is on the screen): the connect starts; polled from then on (6.55)
            break;
        case GlueAction::Offline:
            startOffline();
            break;
        case GlueAction::Explore:
            phase_ = Phase::Offline;   // the developer's free-camera flight of the current map
            break;
        case GlueAction::Quit:
            quit_ = true;
            break;
        case GlueAction::ToggleProtocol:
            // 1.12 protocol 3 -> protocol 8 -> Forever 1.60 -> Turtle 1.18 -> back.
            if (forever_) { forever_ = false; turtle_ = false; protocol_ = 3; }
            else if (turtle_) { turtle_ = false; protocol_ = 3; }
            else if (protocol_ == 3) protocol_ = 8;
            else if (protocol_ == 8) { protocol_ = 3; forever_ = true; }
            else { turtle_ = true; protocol_ = 3; }
            if (forever_ && (server_.empty() || server_ == "127.0.0.1:3724")) server_ = "eu.logon.foreverwow.biz:1119";
            saveConfig();
            break;
        case GlueAction::ToggleLog:
            logOn_ = !logOn_;
            saveConfig();
            break;
        case GlueAction::ToggleOfflineProfile:
            offlineProfile_ = w3n::offline::otherProfile(offlineProfile_);
            saveConfig();
            ui_.touched();
            break;
        case GlueAction::DismissMessage:
            model_.message.clear();
            break;
        case GlueAction::CancelWait:
            pending_ = Pending::None;
            wait_.clear();
            if (forever_) {
                foreverClient_.close();
                phase_ = (phase_ == Phase::WorldConnecting || phase_ == Phase::RealmSelect) ? Phase::RealmSelect : Phase::Menu;
            } else if (phase_ == Phase::Authenticating || phase_ == Phase::Menu) { auth_.close(); phase_ = Phase::Menu; }
            else if (phase_ == Phase::WorldConnecting || phase_ == Phase::RealmSelect) { world_.close(); phase_ = Phase::RealmSelect; }
            break;
        case GlueAction::RealmAccept: {
            const auto& rs = forever_ ? foreverRealms_ : auth_.realms();
            if (ui_.realm < 0 || ui_.realm >= (int)rs.size()) break;
            const w3n::Realm& r = rs[(size_t)ui_.realm];
            if (r.flags & 0x02) { message(tr("That realm is offline.", "Этот мир сейчас не в сети.")); break; }
            lastRealm_ = r.name;
            saveConfig();
            wait_ = std::string(tr("Connecting to ", "Соединение с ")) + r.name + "...";
            waitFixed_ = false;
            pending_ = Pending::World;
            break;
        }
        case GlueAction::RealmCancel:
            if (forever_) foreverClient_.close(); else auth_.close();
            phase_ = Phase::Menu;
            break;
        case GlueAction::EnterWorld: {
            if (offline_) { enterWorldOffline(); break; }
            const auto& cs = forever_ ? foreverChars_ : world_.characters();
            if (ui_.character < 0 || ui_.character >= (int)cs.size() || busy_ != Busy::None) break;
            if (forever_) {
                if (ui_.character >= (int)foreverGuids_.size() || !foreverClient_.enter(foreverGuids_[(size_t)ui_.character])) {
                    message(tr("Could not start Forever world entry.", "Не удалось начать вход в мир Forever."));
                    break;
                }
                charName_ = cs[(size_t)ui_.character].name;
                lastChar_ = charName_;
                saveConfig();
                phase_ = Phase::EnteringWorld;
                wait_ = tr("Entering Forever world...", "Вход в мир Forever...");
                waitFixed_ = true;
            } else enterWorld();
            break;
        }
        case GlueAction::CreateNew: {
            if (forever_) { message(tr("Forever character creation is not wired yet.", "Создание персонажей Forever пока не подключено.")); break; }
            const auto& cs = world_.characters();
            uint8_t race = 1, sex = 0;
            if (ui_.character >= 0 && ui_.character < (int)cs.size()) { race = cs[(size_t)ui_.character].race; sex = cs[(size_t)ui_.character].gender; }
            phase_ = Phase::CharCreate;
            model_.appearanceKnown = false;
            ui_.startCreate(race, sex, model_);
            lookPending_ = true;
            break;
        }
        case GlueAction::DeleteCharacter: {
            if (forever_) { message(tr("Forever character deletion is not wired yet.", "Удаление персонажей Forever пока не подключено.")); break; }
            const auto& cs = world_.characters();
            if (ui_.character < 0 || ui_.character >= (int)cs.size()) break;
            if (offline_) {
                const int r = offlineSession_.deleteCharacter(cs[(size_t)ui_.character].guid);
                world_.offlineSetDeleteResult(r);
                if (r == w3n::CHAR_DELETE_SUCCESS) {
                    world_.offlineSetCharacters(offlineSession_.characters());
                    ui_.character = 0;
                    phase_ = Phase::CharSelect;
                    ui_.touched();
                } else {
                    message(w3n::charDeleteResultText((uint8_t)r));
                }
                break;
            }
            world_.deleteCharacter(cs[(size_t)ui_.character].guid);
            busy_ = Busy::Delete;
            wait_ = tr("Deleting character...", "Удаление персонажа...");
            waitFixed_ = true;
            waitSince_ = w3n::nowMs();
            break;
        }
        case GlueAction::ChangeRealm:
            if (offline_) { leaveOffline(); break; }
            if (forever_) foreverClient_.close(); else world_.close();
            phase_ = Phase::RealmSelect;
            break;
        case GlueAction::Back:
            if (offline_) { leaveOffline(); break; }
            if (forever_) foreverClient_.close(); else { world_.close(); auth_.close(); }
            phase_ = Phase::Menu;
            break;
        case GlueAction::EditName: {
            std::string n = ui_.create.name;
            if (editText(tr("Name (2 to 12 letters)", "Имя (от 2 до 12 букв)"), n, false, 12)) {
                // the game's form: the first letter capital, the rest small (Latin)
                for (size_t i = 0; i < n.size(); ++i)
                    if ((unsigned char)n[i] < 128) n[i] = (char)(i ? tolower((unsigned char)n[i]) : toupper((unsigned char)n[i]));
                ui_.create.name = n;
            }
            break;
        }
        case GlueAction::CreateAccept: {
            if (ui_.create.name.empty()) { act(GlueAction::EditName); if (ui_.create.name.empty()) break; }
            w3n::CharCreateInfo ci;
            ci.name = ui_.create.name;
            ci.race = ui_.create.race;
            ci.cls = ui_.create.cls;
            ci.gender = ui_.create.sex;
            ci.skin = ui_.create.skin;
            ci.face = ui_.create.face;
            ci.hairStyle = ui_.create.hairStyle;
            ci.hairColor = ui_.create.hairColor;
            ci.facialHair = ui_.create.facial;
            if (offline_) {
                const int r = offlineSession_.createCharacter(ci);
                world_.offlineSetCreateResult(r);
                if (r == w3n::CHAR_CREATE_SUCCESS) {
                    world_.offlineSetCharacters(offlineSession_.characters());
                    selectAfterList_ = ci.name;
                    selectByName(ci.name);
                    phase_ = Phase::CharSelect;
                    ui_.touched();
                } else {
                    message(w3n::charCreateResultText((uint8_t)r));
                }
                break;
            }
            world_.createCharacter(ci);
            busy_ = Busy::Create;
            wait_ = tr("Creating character...", "Создание персонажа...");
            waitFixed_ = true;
            waitSince_ = w3n::nowMs();
            break;
        }
        case GlueAction::CreateBack:
            phase_ = Phase::CharSelect;
            break;
    }
}

void LoginFlow::selectByName(const std::string& name) {
    const auto& cs = forever_ ? foreverChars_ : world_.characters();
    for (size_t i = 0; i < cs.size(); ++i)
        if (cs[i].name == name) { ui_.character = (int)i; ui_.modelYaw = 0; ui_.touched(); return; }
}

void LoginFlow::enterWorld() {
    const w3n::Character& c = world_.characters()[(size_t)ui_.character];
    charName_ = c.name;
    lastChar_ = c.name;
    saveConfig();
    world_.login(c.guid);
    phase_ = Phase::EnteringWorld;
    wait_ = ui::tr("Entering world...", "Вход в мир...");
    waitFixed_ = true;
}

// ----------------------------------------------------------------- offline
bool LoginFlow::startOffline() {
    using ui::tr;
    const w3n::offline::ProfilePaths& paths = w3n::offline::profilePaths(offlineProfile_);
    offlineTrace("startOffline: entry profile=%s", paths.key);
    perf::event("offline: build %s profile %s", kOfflineBuildTag, paths.key);
    mkdir("sdmc:/3ds/w3dproto", 0777);
    mkdir("sdmc:/3ds/w3dproto/profiles", 0777);
    ensureDir(paths.root);
    ensureDir(std::string(paths.root) + "/saves");
    ensureDir(std::string(paths.root) + "/assets");
    std::string err;
    offlineData_ = w3n::offline::WorldData();
    bool loaded = false;
    const char* packUsed = nullptr;
    if (fileExists(paths.worldPack)) {
        packUsed = paths.worldPack;
        loaded = w3n::offline::loadWorldData(paths.worldPack, offlineData_, err);
    } else if (fileExists(paths.samplePack)) {
        packUsed = paths.samplePack;
        loaded = w3n::offline::loadWorldData(paths.samplePack, offlineData_, err);
    } else if (offlineProfile_ == w3n::offline::ProfileId::Vanilla && paths.legacyWorldPack &&
               fileExists(paths.legacyWorldPack)) {
        packUsed = paths.legacyWorldPack;
        loaded = w3n::offline::loadWorldData(paths.legacyWorldPack, offlineData_, err);
    } else if (offlineProfile_ == w3n::offline::ProfileId::Vanilla) {
        packUsed = "built-in sample";
        loaded = w3n::offline::buildSampleWorldData(offlineData_);
        if (!loaded) err = "the built-in offline sample is invalid";
    } else {
        err = std::string("Turtle world pack missing: export a Turtle-labelled W3DO v3 to ") + paths.worldPack +
              " (a Turtle profile never falls back to the Vanilla sample)";
    }
    uint32_t packSpawns = (uint32_t)offlineData_.spawns.size();
    if (offlineData_.streamed) {
        packSpawns = 0;
        for (const w3n::offline::RegionInfo& region : offlineData_.regions) packSpawns += region.spawnCount;
    }
    offlineTrace("startOffline: pack=%d source=%s creatures=%u spawns=%u regions=%u err=%s", loaded ? 1 : 0,
                 packUsed ? packUsed : "none", (unsigned)offlineData_.creatures.size(),
                 packSpawns, (unsigned)offlineData_.regions.size(), err.c_str());
    if (loaded && offlineData_.pack) {
        const auto& ps = offlineData_.pack->stats();
        offlineTrace("stream: global=%lluB index=%lluB open=%uus mem=%zuB regions=%u/%u cache=%uB",
                     (unsigned long long)ps.globalBytes, (unsigned long long)ps.indexBytes,
                     ps.openUs, offlineData_.memoryBytes(), ps.residentRegions,
                     ps.regionsInPack, ps.residentBytes);
    }
    if (!loaded) {
        message(std::string(tr("Cannot open the offline world: ", "Не удалось открыть офлайн-мир: ")) + err);
        phase_ = Phase::Offline;
        return false;
    }
    // The pack's META identity is authoritative. Legacy v1 / P6-v2 packs have no META and are
    // accepted only as unlabelled Vanilla; a Turtle profile must never silently use them.
    const std::string packProfile = offlineData_.profileId;
    if (!packProfile.empty() && packProfile != paths.key) {
        message(std::string(tr("This world pack belongs to profile '", "Этот мир принадлежит профилю '")) +
                packProfile + "', but the selected profile is '" + paths.key + "'.");
        phase_ = Phase::Offline;
        return false;
    }
    if (offlineProfile_ == w3n::offline::ProfileId::Turtle && packProfile != "turtle") {
        message(tr("Turtle requires a Turtle-labelled W3DO v2 pack (META.profileId=turtle).",
                   "Для Turtle нужен W3DO v2 с META.profileId=turtle."));
        phase_ = Phase::Offline;
        return false;
    }
    if (offlineProfile_ == w3n::offline::ProfileId::Vanilla && packProfile == "turtle") {
        message(tr("A Turtle world pack cannot be opened in the Vanilla profile.",
                   "Мир Turtle нельзя открыть в профиле Vanilla."));
        phase_ = Phase::Offline;
        return false;
    }
    migrateLegacyVanillaSave(paths);
    offlineSession_.setup(&offlineData_, paths.savePath, paths.key);
    offlineSession_.setGroundQuery(&offlineGroundAt);
    const char* langPath = paths.languageModel;
    if (!fileExists(langPath) && offlineProfile_ == w3n::offline::ProfileId::Vanilla &&
        fileExists("sdmc:/3ds/w3dproto/party_en.w3lang"))
        langPath = "sdmc:/3ds/w3dproto/party_en.w3lang";
    if (offlineSession_.world().loadPartyLanguage(langPath))
        offlineTrace("startOffline: language package loaded (%s)", langPath);
    else
        offlineTrace("startOffline: language package missing (%s); deterministic templates only", langPath);
    offlineTrace("startOffline: setup done");
    if (!offlineSession_.open(err)) {
        // A corrupt or wrong-profile save must not lock the player out: move it aside and retry.
        const std::string first = err;
        const std::string corrupt = std::string(paths.savePath) + ".corrupt";
        rename(paths.savePath, corrupt.c_str());
        rename((std::string(paths.savePath) + ".bak").c_str(), (corrupt + ".bak").c_str());
        if (!offlineSession_.open(err)) {
            offlineTrace("startOffline: open failed %s / %s", first.c_str(), err.c_str());
            message(std::string(tr("Offline profile: ", "Офлайн-профиль: ")) + first + " / " + err);
            phase_ = Phase::Offline;
            return false;
        }
        message(tr("The offline save was unreadable or belonged to another profile; a new profile was started (corrupt copy kept).",
                   "Сохранение повреждено или относится к другому профилю: создан новый профиль (копия сохранена)."));
    }
    offlineTrace("startOffline: open ok chars=%u", (unsigned)offlineSession_.characters().size());
    const char* gruPath = paths.tacticalModel;
    if (!fileExists(gruPath) && offlineProfile_ == w3n::offline::ProfileId::Vanilla &&
        fileExists("sdmc:/3ds/w3dproto/party.w3gr"))
        gruPath = "sdmc:/3ds/w3dproto/party.w3gr";
    if (offlineSession_.loadTacticalModel(gruPath))
        offlineTrace("startOffline: W3GR GRU loaded (%s)", gruPath);
    else
        offlineTrace("startOffline: W3GR GRU missing (%s); W3NN/Utility AI only", gruPath);
    const char* slmPath = paths.speechModel;
    if (!fileExists(slmPath) && offlineProfile_ == w3n::offline::ProfileId::Vanilla &&
        fileExists("sdmc:/3ds/w3dproto/party_slm.w3slm"))
        slmPath = "sdmc:/3ds/w3dproto/party_slm.w3slm";
    offlineTrace("startOffline: loading W3SLM (%s)", slmPath);
#ifdef __3DS__
    {
        struct mallinfo mi = mallinfo();
        const u32 freeBytes = osGetMemRegionFree(MEMREGION_APPLICATION);
        offlineTrace("startOffline: free app mem=%u KB heap=%d KB",
                     (unsigned)(freeBytes / 1024), mi.fordblks / 1024);
        // Target is the 178 MB CIA. Do not gate the model on the .3dsx heap, which is much smaller.
    }
#endif
    w3n::offline::BrandonSLM::setTrace([](const char* msg) { offlineTrace("slm: %s", msg); });
    if (slmPath && offlineSession_.loadSpeechModel(slmPath))
        offlineTrace("startOffline: W3SLM speech model loaded (%s)", slmPath);
    else if (slmPath)
        offlineTrace("startOffline: W3SLM missing (%s): %s", slmPath,
                     offlineSession_.lastError().c_str());
    const char* modelPath = paths.aiModel;
    if (!fileExists(modelPath) && offlineProfile_ == w3n::offline::ProfileId::Vanilla &&
        fileExists(kOfflineModelPath))
        modelPath = kOfflineModelPath;
    offlinePolicyLoaded_ = offlinePolicy_.load(modelPath);
    offlineTrace("startOffline: model=%d (%s)", offlinePolicyLoaded_ ? 1 : 0, modelPath);
    w3n::offline::setNeuralPolicy(offlinePolicyLoaded_ ? &offlinePolicy_ : nullptr);
    offline_ = true;
    phase_ = Phase::CharSelect;
    busy_ = Busy::None;
    pending_ = Pending::None;
    wait_.clear();
    waitFixed_ = false;
    world_.offlineSetCharacters(offlineSession_.characters());
    ui_.character = 0;
    selectByName(lastChar_);
    offlineTrace("startOffline: mirrored=%u profile=%s", (unsigned)world_.characters().size(), paths.key);
    ui_.touched();
    offlineTrace("startOffline: done");
    return true;
}

void LoginFlow::enterWorldOffline() {
    const auto& cs = world_.characters();
    if (ui_.character < 0 || ui_.character >= (int)cs.size()) return;
    offlineTrace("enterWorldOffline: %s", cs[(size_t)ui_.character].name.c_str());
    charName_ = cs[(size_t)ui_.character].name;
    lastChar_ = charName_;
    saveConfig();
    phase_ = Phase::EnteringWorld;
    wait_ = ui::tr("Entering world...", "Вход в мир...");
    waitFixed_ = true;
}

void LoginFlow::leaveOffline() {
    if (offline_ && phase_ == Phase::InWorld) {
        offlineSession_.leaveWorld();
        game_.detach();
        world_.packetSink = nullptr;
        offlineSession_.setSink(nullptr);
    }
    w3n::offline::setNeuralPolicy(nullptr);
    offlinePolicyLoaded_ = false;
    offline_ = false;
    world_.offlineSetCharacters(std::vector<w3n::Character>());
    phase_ = Phase::Menu;
    wait_.clear();
    waitFixed_ = false;
    busy_ = Busy::None;
}

void LoginFlow::loadDataTables() {
    game_.spellNames.load("sdmc:/3ds/w3dproto/spells.txt");   // optional, from w3dconv
    if (!game_.factions.loaded()) game_.factions.load("sdmc:/3ds/w3dproto/factions.txt");
    if (!game_.talents.loaded()) game_.talents.load("sdmc:/3ds/w3dproto/talents.txt");
    if (!game_.spellDesc.loaded()) game_.spellDesc.load("sdmc:/3ds/w3dproto/spelldesc.bin");
    if (!game_.skills.loaded()) game_.skills.load("sdmc:/3ds/w3dproto/skills.txt");
    if (!game_.recipes.loaded()) game_.recipes.load("sdmc:/3ds/w3dproto/recipes.txt");
    if (!game_.taxiTable.loaded()) game_.taxiTable.load("sdmc:/3ds/w3dproto/taxi.txt");
    if (!game_.locks.loaded()) game_.locks.load("sdmc:/3ds/w3dproto/locks.txt");
    if (!game_.areaTriggers.loaded()) game_.areaTriggers.load("sdmc:/3ds/w3dproto/areatriggers.txt");
    if (!game_.emotes.loaded()) game_.emotes.load("sdmc:/3ds/w3dproto/emotes.txt");
    game_.objects.setTransportsFile("sdmc:/3ds/w3dproto/transports.txt");
}

// ----------------------------------------------------------------- the network
void LoginFlow::network() {
    if (offline_) { networkOffline(); return; }
    if (forever_) { networkForever(); return; }
    using ui::tr;
    w3n::ClientVersion ver = turtle_ ? w3n::ClientVersion::turtle() : w3n::ClientVersion();
    ver.authProtocol = (uint8_t)protocol_;
    // 7.18: the game language the server localizes quests, NPC names and gossip by. The converter's glue.txt carries the
    // one it was built with; an older pack of a vanilla client falls back to the interface language (Settings > Interface
    // > Language). A Turtle client keeps its own enUS unless glue.txt names a language.
    const std::string& gameLocale = texts_.gameLocale();
    ver.locale = !gameLocale.empty() ? gameLocale : (turtle_ ? std::string("enUS") : std::string(ui::languageCode(ui::g_lang)));
    // 7.32: declare an Intel Mac: vMaNGOS with Warden.OSXEnabled = 0 (SoloCraft) then
    // opens no Warden session. Its checks would attest the 32-bit 1.12 client's memory
    // and files, which this console does not have.
    ver.clientOs = "OSX";
    if (pending_ == Pending::Auth) {   // the "Connecting..." dialog was drawn last frame
        pending_ = Pending::None;
        bool ok = auth_.start(server_, account_, password_, ver);
        std::fill(password_.begin(), password_.end(), '\0');
        password_.clear();
        if (!ok) { message(auth_.error()); phase_ = Phase::Menu; return; }
        phase_ = Phase::Authenticating;   // (6.55: "Connecting..." stays up until the server answers; Cancel works meanwhile)
    } else if (pending_ == Pending::World) {
        pending_ = Pending::None;
        const w3n::Realm& r = auth_.realms()[(size_t)ui_.realm];
        if (!world_.start(r.address, auth_.account(), auth_.sessionKey(), ver)) {
            message(world_.error());
            phase_ = Phase::RealmSelect;
            return;
        }
        phase_ = Phase::WorldConnecting;
        model_.realmName = r.name;
    }
    switch (phase_) {
        case Phase::Authenticating:
            auth_.update();
            if (auth_.state() == w3n::AuthClient::State::Failed) { message(auth_.error()); phase_ = Phase::Menu; }
            else if (auth_.state() == w3n::AuthClient::State::Connecting) {}
            else if (auth_.state() != w3n::AuthClient::State::Done) wait_ = tr("Authenticating...", "Проверка учётной записи...");
            else {
                wait_.clear();
                phase_ = Phase::RealmSelect;
                ui_.realm = 0;
                const auto& rs = auth_.realms();
                int online = -1, onlineCount = 0;
                for (size_t i = 0; i < rs.size(); ++i) {
                    if (rs[i].name == lastRealm_) ui_.realm = (int)i;
                    if (!(rs[i].flags & 0x02)) { online = (int)i; ++onlineCount; }
                }
                // as the game does: straight to the realm played last (or the only one); the list otherwise
                bool known = false;
                for (const auto& r : rs) known |= r.name == lastRealm_ && !(r.flags & 0x02);
                if (!known && onlineCount == 1) { ui_.realm = online; known = true; }
                if (known) act(GlueAction::RealmAccept);
            }
            break;
        case Phase::WorldConnecting:
            world_.update();
            if (world_.state() == w3n::WorldClient::State::Failed) { message(world_.error()); phase_ = Phase::RealmSelect; }
            else if (world_.state() == w3n::WorldClient::State::InQueue) {
                char b[96];
                snprintf(b, sizeof b, "%s %u", tr("Position in queue:", "Место в очереди:"), (unsigned)world_.queuePosition());
                wait_ = b;
            } else if (world_.state() == w3n::WorldClient::State::CharSelect) {
                wait_.clear();
                phase_ = Phase::CharSelect;
                ui_.character = 0;
                selectByName(lastChar_);
            } else if (world_.state() != w3n::WorldClient::State::Connecting) {   // (6.55: "Connecting to ..." until then)
                wait_ = tr("Retrieving character list...", "Получение списка персонажей...");
            }
            break;
        case Phase::CharSelect:
        case Phase::CharCreate: {
            world_.update();
            if (world_.state() == w3n::WorldClient::State::Failed) {
                message(std::string(tr("Disconnected: ", "Соединение потеряно: ")) + world_.error());
                phase_ = Phase::Menu;
                break;
            }
            int r = world_.takeCreateResult();
            if (r >= 0 && busy_ == Busy::Create) {
                if (r == w3n::CHAR_CREATE_SUCCESS) {
                    selectAfterList_ = ui_.create.name;
                    busy_ = Busy::List;
                    wait_ = tr("Retrieving character list...", "Получение списка персонажей...");
                } else {
                    message(w3n::charCreateResultText((uint8_t)r));
                }
            }
            r = world_.takeDeleteResult();
            if (r >= 0 && busy_ == Busy::Delete) {
                if (r == w3n::CHAR_DELETE_SUCCESS) {
                    busy_ = Busy::List;
                    selectAfterList_.clear();
                    ui_.character = 0;
                } else {
                    message(w3n::charDeleteResultText((uint8_t)r));
                }
            }
            if (busy_ == Busy::List && world_.state() == w3n::WorldClient::State::CharSelect) {
                busy_ = Busy::None;
                wait_.clear();
                waitFixed_ = false;
                phase_ = Phase::CharSelect;
                if (!selectAfterList_.empty()) selectByName(selectAfterList_);
                selectAfterList_.clear();
                ui_.touched();
            }
            if ((busy_ == Busy::Create || busy_ == Busy::Delete) && w3n::nowMs() - waitSince_ > 15000)
                message(tr("The server did not answer.", "Сервер не ответил."));
            break;
        }
        case Phase::EnteringWorld:
            world_.update();
            if (world_.state() == w3n::WorldClient::State::Failed) {
                message(world_.error());
                phase_ = Phase::Menu;
            } else if (world_.state() == w3n::WorldClient::State::InWorld) {
                wait_.clear();
                sessionT0_ = w3n::nowMs();
                if (logOn_ && log_.open("sdmc:/3ds/w3dproto/session.w3dl")) {
                    // LOGIN_VERIFY_WORLD is consumed by WorldClient: keep a copy for replays.
                    w3n::Writer w;
                    const float* p = world_.position();
                    w.u32(world_.mapId());
                    w.f32(p[0]); w.f32(p[1]); w.f32(p[2]); w.f32(world_.orientation());
                    log_.write(0, 0, 0x236, w.b);
                    game_.tap = [this](uint32_t ms, int dir, uint16_t op, const w3n::Bytes& d) { log_.write(ms, dir, op, d); };
                } else {
                    game_.tap = nullptr;
                }
                loadDataTables();
                game_.attach(world_, sessionMs());
                phase_ = Phase::InWorld;
                entered_ = true;
            }
            break;
        case Phase::InWorld:
            world_.update();   // keep-alive pings, drain server packets
            if (world_.state() == w3n::WorldClient::State::Failed) {
                game_.detach();
                log_.close();
                logoutPending_ = false;
                message(std::string(tr("Disconnected: ", "Соединение потеряно: ")) + world_.error());
                phase_ = Phase::Menu;
            } else if (logoutPending_) {
                const auto st = world_.state();
                if (world_.takeLogoutRefused()) {   // in combat, for example
                    logoutPending_ = false;
                    game_.addSystem(tr("You can't log out now.", "Сейчас нельзя выйти."), sessionMs());
                } else if (st == w3n::WorldClient::State::CharSelect) {   // the list is here: the character screen
                    logoutPending_ = false;
                    game_.detach();
                    log_.close();
                    wait_.clear();
                    waitFixed_ = false;
                    busy_ = Busy::None;
                    pending_ = Pending::None;
                    phase_ = Phase::CharSelect;
                    ui_.character = 0;
                    selectByName(charName_);
                    ui_.touched();
                } else if (st == w3n::WorldClient::State::Done) {   // the server did not answer in time
                    logoutPending_ = false;
                    game_.detach();
                    log_.close();
                    message(tr("The server did not answer.", "Сервер не ответил."));
                    phase_ = Phase::Menu;
                }
            }
            break;
        default:
            break;
    }
}

// ----------------------------------------------------------------- Forever worker
void LoginFlow::refreshForeverCharacters() {
    const auto list = foreverClient_.characters();
    foreverChars_.clear();
    foreverGuids_.clear();
    foreverChars_.reserve(list.size());
    foreverGuids_.reserve(list.size());
    for (const wf::EnumCharacter& src : list) {
        w3n::Character c;
        c.name = src.name;
        c.race = src.race;
        c.cls = src.classId;
        c.gender = src.sex;
        c.level = src.level;
        c.map = (uint32_t)src.mapId;
        c.zone = (uint32_t)src.zoneId;
        c.firstLogin = src.firstLogin;
        for (int i = 0; i < 8; ++i) c.guid |= (uint64_t)src.guid[i] << (8 * i);
        foreverChars_.push_back(std::move(c));
        foreverGuids_.emplace_back(src.guid, src.guid + 16);
    }
}

void LoginFlow::networkForever() {
    using ui::tr;
    if (pending_ == Pending::Auth) {
        pending_ = Pending::None;
        if (!foreverAuthKey_.empty() && foreverAuthKey_.size() != 16) {
            message(tr("Forever auth key must be 16 bytes.", "Ключ авторизации Forever должен быть 16 байт."));
            phase_ = Phase::Menu;
            return;
        }
        const bool ok = foreverClient_.start(server_, account_, password_, foreverBuild_, foreverAuthKey_, foreverCa_);
        std::fill(password_.begin(), password_.end(), '\0');
        password_.clear();
        if (!ok) { message(foreverClient_.error()); phase_ = Phase::Menu; return; }
        phase_ = Phase::Authenticating;
    } else if (pending_ == Pending::World) {
        pending_ = Pending::None;
        if (ui_.realm < 0 || ui_.realm >= (int)foreverRealms_.size() || !foreverClient_.joinRealm((size_t)ui_.realm)) {
            message(tr("Could not join the Forever realm.", "Не удалось подключиться к миру Forever."));
            phase_ = Phase::RealmSelect;
            return;
        }
        phase_ = Phase::WorldConnecting;
        model_.realmName = foreverRealms_[(size_t)ui_.realm].name;
    }

    foreverClient_.update();
    const wf::ForeverClient::State st = foreverClient_.state();
    switch (phase_) {
        case Phase::Authenticating:
            if (st == wf::ForeverClient::State::Failed) { message(foreverClient_.error()); phase_ = Phase::Menu; }
            else if (st == wf::ForeverClient::State::WaitRealms) {
                foreverRealms_ = foreverClient_.realms();
                wait_.clear();
                phase_ = Phase::RealmSelect;
                ui_.realm = 0;
                int online = -1, onlineCount = 0;
                for (size_t i = 0; i < foreverRealms_.size(); ++i) {
                    if (foreverRealms_[i].name == lastRealm_) ui_.realm = (int)i;
                    if (!(foreverRealms_[i].flags & 0x02)) { online = (int)i; ++onlineCount; }
                }
                bool known = false;
                for (const auto& r : foreverRealms_) known |= r.name == lastRealm_ && !(r.flags & 0x02);
                if (!known && onlineCount == 1) { ui_.realm = online; known = true; }
                if (known) act(GlueAction::RealmAccept);
            } else wait_ = tr("Authenticating Forever...", "Проверка учётной записи Forever...");
            break;
        case Phase::WorldConnecting:
            if (st == wf::ForeverClient::State::Failed) { message(foreverClient_.error()); phase_ = Phase::RealmSelect; }
            else if (st == wf::ForeverClient::State::CharSelect) {
                refreshForeverCharacters();
                wait_.clear();
                phase_ = Phase::CharSelect;
                ui_.character = 0;
                selectByName(lastChar_);
                ui_.touched();
            } else wait_ = tr("Retrieving Forever characters...", "Получение персонажей Forever...");
            break;
        case Phase::CharSelect:
            if (st == wf::ForeverClient::State::Failed) { message(foreverClient_.error()); phase_ = Phase::Menu; }
            break;
        case Phase::EnteringWorld:
            if (st == wf::ForeverClient::State::Failed) { message(foreverClient_.error()); phase_ = Phase::CharSelect; }
            else if (st == wf::ForeverClient::State::WorldConfirmed) {
                foreverMap_ = foreverClient_.mapId();
                foreverClient_.position(foreverPos_);
                foreverOrient_ = foreverClient_.orientation();
                char report[256];
                snprintf(report, sizeof report, "Forever world entry confirmed: map %u at %.2f %.2f %.2f, %d packets",
                         (unsigned)foreverMap_, foreverPos_[0], foreverPos_[1], foreverPos_[2], foreverClient_.packetsIn());
                FILE* wf = fopen("sdmc:/3ds/w3dproto/forever_world.txt", "w");
                if (wf) { fprintf(wf, "%s\n", report); fclose(wf); }
                FILE* lf = fopen("sdmc:/3ds/w3dproto/forever_probe.txt", "w");
                if (lf) {
                    const std::string text = foreverClient_.logText();
                    fwrite(text.data(), 1, text.size(), lf);
                    fclose(lf);
                }
                message(report);
                phase_ = Phase::CharSelect;
                ui_.touched();
            }
            break;
        default:
            break;
    }
}

// ----------------------------------------------------------------- offline session driver
void LoginFlow::networkOffline() {
    using ui::tr;
    switch (phase_) {
        case Phase::EnteringWorld: {
            offlineTrace("networkOffline: entering world");
            const auto& cs = world_.characters();
            if (ui_.character < 0 || ui_.character >= (int)cs.size()) {
                message(tr("No character selected.", "Персонаж не выбран."));
                phase_ = Phase::CharSelect;
                break;
            }
            const w3n::Character& c = cs[(size_t)ui_.character];
            sessionT0_ = w3n::nowMs();
            float pos[3] = {0, 0, 0};
            float o = 0;
            if (!offlineSession_.enterWorld(c.guid, 0, pos, &o)) {
                offlineTrace("networkOffline: enterWorld failed");
                message(tr("The offline character could not enter the world.", "Персонаж не смог войти в мир."));
                phase_ = Phase::CharSelect;
                break;
            }
            offlineTrace("networkOffline: world reset at %.1f %.1f %.1f", pos[0], pos[1], pos[2]);
            // The same logical message boundary as a network session: CMSG out, SMSG in.
            world_.packetSink = [this](uint16_t op, const w3n::Bytes& d) {
                offlineSession_.onClientPacket(op, d, sessionMs());
            };
            offlineSession_.setSink([this](uint16_t op, const w3n::Bytes& d) {
                game_.handle(op, d, sessionMs());
            });
            world_.beginOffline(c.guid, offlineSession_.characters(), offlineSession_.mapId(), pos, o);
            offlineTrace("networkOffline: beginOffline map=%u", offlineSession_.mapId());
            loadDataTables();
            offlineTrace("networkOffline: tables loaded");
            game_.tap = nullptr;
            game_.attach(world_, 0);
            offlineTrace("networkOffline: attached");
            offlineSimTicks_ = offlineSimMaxTicks_ = 0;
            offlineFrames_ = 0;
            offlineReportMs_ = sessionMs();
            {
                const w3n::offline::WorldData* d = offlineSession_.world().data();
                perf::event("offline: pack '%s', map %u | %u creatures, %u spawns, %u items, %u spells | policy %d",
                            d ? d->name.c_str() : "?", (unsigned)offlineSession_.mapId(),
                            d ? (unsigned)d->creatures.size() : 0u, d ? (unsigned)d->spawns.size() : 0u,
                            d ? (unsigned)d->items.size() : 0u, d ? (unsigned)d->spells.size() : 0u,
                            offlinePolicyLoaded_ ? 1 : 0);
            }
            phase_ = Phase::InWorld;
            wait_.clear();
            waitFixed_ = false;
            entered_ = true;
            break;
        }
        case Phase::InWorld: {
            // Fixed-step simulation, bot director, packets and (optionally) the tiny policy.
            const uint64_t t0 = svcGetSystemTick();
            offlineSession_.update(sessionMs());
            const uint64_t dt = svcGetSystemTick() - t0;
            offlineSimTicks_ += dt;
            if (dt > offlineSimMaxTicks_) offlineSimMaxTicks_ = dt;
            ++offlineFrames_;
            if (sessionMs() - offlineReportMs_ >= 1000) {
                const double avg = offlineFrames_ ? (double)offlineSimTicks_ * 1000.0 / (double)SYSCLOCK_ARM11 / (double)offlineFrames_ : 0.0;
                const double mx = (double)offlineSimMaxTicks_ * 1000.0 / (double)SYSCLOCK_ARM11;
                int used = 0;
                for (int i = 0; i < w3n::offline::kMaxEntities; ++i) {
                    const w3n::offline::Entity* e = offlineSession_.world().byIndex(i);
                    if (e && e->used) ++used;
                }
                perf::event("offline: %u frames, sim avg %.2f ms max %.2f ms | %u packets in / %u out | %d entities | policy %d | chat %.2f ms, lang %u/%.2f ms",
                            (unsigned)offlineFrames_, avg, mx, (unsigned)offlineSession_.stats.packetsIn, (unsigned)offlineSession_.stats.packetsOut, used,
                            offlinePolicyLoaded_ ? 1 : 0,
                            offlineSession_.stats.lastChatMs,
                            (unsigned)offlineSession_.world().language().stats.generated,
                            offlineSession_.world().language().stats.lastMs);
                offlineSimTicks_ = offlineSimMaxTicks_ = 0;
                offlineFrames_ = 0;
                offlineReportMs_ = sessionMs();
            }
            break;
        }
        default:
            break;
    }
}

// ----------------------------------------------------------------- the screens
void LoginFlow::fillModel() {
    switch (phase_) {
        case Phase::Menu: case Phase::Authenticating: model_.screen = GlueScreen::Login; break;
        case Phase::RealmSelect: model_.screen = GlueScreen::RealmList; break;
        case Phase::WorldConnecting:
            model_.screen = world_.state() == w3n::WorldClient::State::CharSelect ? GlueScreen::CharSelect : GlueScreen::RealmList;
            break;
        case Phase::CharSelect: case Phase::EnteringWorld: model_.screen = GlueScreen::CharSelect; break;
        case Phase::CharCreate: model_.screen = GlueScreen::CharCreate; break;
        default: break;
    }
    model_.server = server_;
    model_.account = account_;
    model_.havePassword = !password_.empty();
    model_.protocol = protocol_;
    model_.turtle = turtle_;
    model_.forever = forever_;
    glue::setTurtle(turtle_);
    model_.packetLog = logOn_;
    model_.wait = wait_;
    model_.waitFixed = waitFixed_;
    model_.realms = forever_ ? &foreverRealms_ : &auth_.realms();
    model_.chars = forever_ ? &foreverChars_ : &world_.characters();
    model_.texts = &texts_;
    model_.offline = offline_;
    model_.offlineProfileName = offlineProfile_ == w3n::offline::ProfileId::Turtle ? "World: Turtle" : "World: Vanilla";
    if (phase_ == Phase::CharCreate) {   // the choices of the chosen race / sex, from its CHRS entry
        const uint8_t* blob = nullptr;
        uint32_t size = 0;
        const int st = streamerCharInfo(ui_.create.race, ui_.create.sex, &blob, &size);
        model_.appearanceKnown = st == 1;
        if (st == 1) {
            glue::appearanceFrom(blob, size, ui_.create.skin, ui_.create.hairStyle, model_.appearance);
            if (lookPending_) {   // as the game: a new character starts with a random look
                ui_.randomize(model_);
                glue::appearanceFrom(blob, size, ui_.create.skin, ui_.create.hairStyle, model_.appearance);
                lookPending_ = false;
            }
            ui_.clampLook(model_.appearance);
            glue::appearanceFrom(blob, size, ui_.create.skin, ui_.create.hairStyle, model_.appearance);   // after the clamp
        }
    }
}

bool LoginFlow::update(u32 down, u32 held, bool touching, int tx, int ty, float dt) {
    if (phase_ == Phase::Offline) return false;
    network();
    if (phase_ == Phase::InWorld) return false;
    fillModel();
    GlueInput in;
    in.down = down;
    in.held = held;
    in.touching = touching;
    in.touchDown = touching && !touchWas_;
    touchWas_ = touching;
    in.tx = tx;
    in.ty = ty;
    in.dt = dt;
    const GlueAction a = ui_.update(model_, in);
    if (a != GlueAction::None) {
        act(a);
        fillModel();
    }
    if (phase_ == Phase::Offline || phase_ == Phase::InWorld) return false;
    ui_.buildTop(top_, model_);
    ui_.buildBottom(bottom_, model_);
    return true;
}

LoginFlow::Scene LoginFlow::scene() const {
    Scene s;
    const auto& cs = forever_ ? foreverChars_ : world_.characters();
    if (phase_ == Phase::CharCreate) {
        const GlueCreate& c = ui_.create;
        s.id = c.race;
        s.character = true;
        s.look = W3dLook{c.race, c.sex, c.skin, c.face, c.hairStyle, c.hairColor, c.facial};
        uint32_t disp[19];
        uint8_t inv[19];
        if (texts_.outfit(c.race, c.cls, c.sex, disp, inv))
            for (int k = 0; k < W3D_EQ_SLOTS && k < 19; ++k) { s.equip[k] = disp[k]; s.equipInv[k] = inv[k]; }
        s.yaw = ui_.modelYaw;
    } else if ((phase_ == Phase::CharSelect || phase_ == Phase::EnteringWorld) && model_.screen == GlueScreen::CharSelect) {
        if (ui_.character >= 0 && ui_.character < (int)cs.size()) {
            const w3n::Character& c = cs[(size_t)ui_.character];
            s.id = c.race;
            s.character = true;
            s.look = W3dLook{c.race, c.gender, c.skin, c.face, c.hairStyle, c.hairColor, c.facialHair};
            for (int k = 0; k < W3D_EQ_SLOTS; ++k) { s.equip[k] = c.equipDisplay[k]; s.equipInv[k] = c.equipInv[k]; }
            s.yaw = ui_.modelYaw;
        } else {
            s.id = 1;   // an empty list: the human scene without anyone
        }
    }
    return s;
}

bool LoginFlow::requestCharacterList() {
    if (forever_) return false;
    if (offline_) {
        if (phase_ != Phase::InWorld) return false;
        offlineSession_.leaveWorld();
        game_.detach();
        world_.packetSink = nullptr;
        offlineSession_.setSink(nullptr);
        world_.offlineSetCharacters(offlineSession_.characters());
        phase_ = Phase::CharSelect;
        ui_.character = 0;
        selectByName(charName_);
        ui_.touched();
        return false;   // no server-side logout timer in offline mode
    }
    if (phase_ != Phase::InWorld || logoutPending_ || world_.state() != w3n::WorldClient::State::InWorld) return false;
    game_.mover.stopAll(sessionMs());
    game_.update(sessionMs());   // the stop packets leave before the request
    world_.logout(true);
    logoutPending_ = true;
    return true;
}

void LoginFlow::cancelLogout() {
    if (logoutPending_ && world_.cancelLogout()) logoutPending_ = false;
}

void LoginFlow::shutdown() {
    w3n::offline::setNeuralPolicy(nullptr);
    if (forever_) foreverClient_.close();
    if (offline_) {
        if (phase_ == Phase::InWorld) {
            offlineSession_.leaveWorld();
            game_.detach();
            world_.packetSink = nullptr;
        }
        offline_ = false;
        log_.close();
        world_.close();
        auth_.close();
        w3n::netShutdown();
        return;
    }
    if (world_.state() == w3n::WorldClient::State::InWorld) {
        game_.mover.stopAll(sessionMs());
        game_.update(sessionMs());
        game_.detach();
        world_.logout();
        u64 until = osGetTime() + 1000;   // give the request a moment to leave
        while (osGetTime() < until) { world_.update(); svcSleepThread(10 * 1000000LL); }
    }
    log_.close();
    world_.close();
    auth_.close();
    w3n::netShutdown();
}

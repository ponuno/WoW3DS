// w3dgui.exe — standalone converter window for every converter run (stage 5.22, laid out again in 5.35h, standalone
// since the converter is one executable): everything is written to ONE folder that is copied to sdmc:/3ds/w3dproto/.
// The window contains all conversion logic itself (w3dcore + the w3dconv / w3docc entry points): one step is run by
// starting this same executable again with hidden internal arguments, so only this one .exe is needed; the logic of
// the steps is in gui_core.h.
//
// The window is deliberately simple: pick the client's Data folder and an output folder, press Start. Everything is
// converted in one run (all maps, dungeons, raids, interface, sound, models, creatures, players, ships, game objects
// and horizon meshes); the client's language and all converter options are detected automatically.
//
// 5.35h: the window takes the converter's output from a shared buffer on a timer. It used to post one window message per
// line: an "Everything" run prints ~40 000 lines, the burst at the end (checking the packs) overflowed the thread's message
// queue (10 000 messages), and the final "done" message was lost - the window kept "running" after w3dconv had finished.
// A step now also ends when the process ends, even if something else still holds the pipe.
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <cctype>
#include <cwchar>
#include <deque>
#include <string>
#include <vector>

#include "gui_core.h"

namespace {

enum {
    ID_DATA = 100, ID_DATA_BROWSE, ID_OUT, ID_OUT_BROWSE, ID_START, ID_CANCEL, ID_OPEN, ID_LOG, ID_STATUS, ID_STAGE,
    ID_LOCALE, ID_LAB_DATA_TITLE, ID_LAB_DATA_HINT, ID_LAB_OUT_TITLE, ID_LAB_OUT_HINT, ID_LAB_PRESET_TITLE,
    ID_BULLET1, ID_BULLET2, ID_BULLET3
};
// 7.14: the game languages of the DBC text columns (the converter gets --locale).
const wchar_t* const kLocaleLabels[] = {L"English (enUS)", L"English UK (enGB)", L"Korean (koKR)", L"French (frFR)", L"German (deDE)",
                                        L"Chinese (zhCN)", L"Taiwanese (zhTW)", L"Spanish (esES)", L"Mexican Spanish (esMX)", L"Russian (ruRU)"};
const char* const kLocaleCodes[] = {"enUS", "enGB", "koKR", "frFR", "deDE", "zhCN", "zhTW", "esES", "esMX", "ruRU"};
constexpr int kLocaleCount = (int)(sizeof(kLocaleCodes) / sizeof(kLocaleCodes[0]));
int localeIndex(const std::string& code) {
    for (int i = 0; i < kLocaleCount; ++i) if (code == kLocaleCodes[i]) return i;
    return 0;
}
std::wstring widen(const std::string& s);
std::wstring localeLabel(const std::string& code) {
    const int i = localeIndex(code);
    return i >= 0 ? kLocaleLabels[i] : widen(code);
}
// 7.16: the client's own language, so the user does not have to know the four-letter code. WTF\Config.wtf has
// `SET locale "enUS"` (deDE, frFR, ruRU ...); Data\<code>\ folders show the other languages the client carries.
bool dirExists(const std::wstring& p);
std::string canonicalLocale(const std::string& code) {
    if (code.size() != 4) return "";
    for (int i = 0; i < kLocaleCount; ++i) {
        bool same = true;
        for (int k = 0; k < 4 && same; ++k) same = tolower((unsigned char)code[(size_t)k]) == tolower((unsigned char)kLocaleCodes[i][k]);
        if (same) return kLocaleCodes[i];
    }
    return "";
}
std::wstring dirOfData(const std::string& dataDir) {
    std::wstring d = widen(dataDir);
    while (!d.empty() && (d.back() == L'\\' || d.back() == L'/')) d.pop_back();
    const size_t cut = d.find_last_of(L"\\/");
    return cut == std::wstring::npos ? L"" : d.substr(0, cut);
}
std::string readSmallFile(const std::wstring& path) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return "";
    const DWORD size = GetFileSize(f, nullptr);
    if (size == INVALID_FILE_SIZE || size > (1u << 20)) { CloseHandle(f); return ""; }
    std::string text(size, '\0');
    DWORD got = 0;
    const bool ok = size == 0 || (ReadFile(f, &text[0], size, &got, nullptr) && got == size);
    CloseHandle(f);
    if (!ok) return "";
    text.resize(got);
    return text;
}
std::string clientLocaleFromConfig(const std::string& dataDir) {
    const std::wstring root = dirOfData(dataDir);
    if (root.empty()) return "";
    std::string text = readSmallFile(root + L"\\WTF\\Config.wtf");
    if (text.empty()) text = readSmallFile(root + L"\\Data\\WTF\\Config.wtf");   // if the client root was picked by mistake
    std::string low = text;
    for (char& c : low) c = (char)tolower((unsigned char)c);
    for (size_t p = low.find("set locale"); p != std::string::npos; p = low.find("set locale", p + 10)) {
        const size_t q = text.find('"', p);
        if (q == std::string::npos) continue;
        const size_t e = text.find('"', q + 1);
        if (e == std::string::npos) break;
        const std::string code = canonicalLocale(text.substr(q + 1, e - q - 1));
        if (!code.empty()) return code;
    }
    return "";
}
constexpr UINT_PTR kTimer = 1, kLangTimer = 2, kAnimTimer = 3;
constexpr size_t kLogLines = 600;   // lines kept in the window (the whole log is in log_*.txt)

// ---- look of the window
constexpr int kW = 720, kH = 656;   // client size
constexpr int kM = 24;              // outer margin
constexpr int kCardW = kW - 2 * kM;
constexpr int kEditY1 = 140, kEditY2 = 236, kEditH = 32;
constexpr int kProgressY = 456, kProgressH = 10;
const COLORREF kBg = RGB(244, 246, 250);
const COLORREF kCardBorder = RGB(220, 227, 238);
const COLORREF kText = RGB(15, 23, 42);
const COLORREF kMuted = RGB(100, 116, 139);
const COLORREF kSecondaryText = RGB(51, 65, 85);
const COLORREF kAccent = RGB(47, 107, 222);
const COLORREF kAccentPressed = RGB(30, 77, 167);
const COLORREF kAccentDisabled = RGB(167, 187, 226);
const COLORREF kEditBorder = RGB(203, 213, 225);
const COLORREF kTrack = RGB(226, 232, 240);

HWND g_wnd = nullptr;
HFONT g_font = nullptr, g_bold = nullptr, g_small = nullptr, g_title = nullptr, g_sub = nullptr, g_mono = nullptr;
HBRUSH g_bgBrush = nullptr, g_whiteBrush = nullptr;
HANDLE g_thread = nullptr;
volatile LONG g_cancel = 0;
CRITICAL_SECTION g_cs;
HANDLE g_child = nullptr;   // the running converter step, for Cancel
std::wstring g_exeDir, g_selfPath;   // directory of this .exe, full path of this .exe (standalone child runs)
std::vector<std::string> g_localeItems;
std::string g_scannedData;
std::string g_locale = "enUS";
bool g_scanSelectClient = true;
bool g_running = false;
int g_outcome = 0;          // 0 none / running, 1 done, 2 errors, 3 cancelled

// shared with the worker thread (under g_cs)
std::deque<std::wstring> g_lines;
bool g_linesDirty = false;
std::wstring g_status, g_stage;
bool g_statusDirty = false;
bool g_finished = false;    // the worker is done; g_failed = steps with errors, -1 = cancelled
int g_failed = 0;
ULONGLONG g_startTick = 0;

std::wstring widen(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}
std::string narrow(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}
std::wstring getText(int id) {
    HWND h = GetDlgItem(g_wnd, id);
    int n = GetWindowTextLengthW(h);
    std::wstring w((size_t)n + 1, L'\0');
    GetWindowTextW(h, &w[0], n + 1);
    w.resize((size_t)n);
    return w;
}
void setText(int id, const std::wstring& s) { SetWindowTextW(GetDlgItem(g_wnd, id), s.c_str()); }
void updateLangLabel() {
    setText(ID_LOCALE, L"Language: " + localeLabel(g_locale) + L"  \u25BE");
}

std::wstring settingsPath() { return g_exeDir + L"w3dgui.ini"; }

// The window has no conversion options: every run converts everything with the settings that suit the 3DS best.
w3gui::Settings buildSettings() {
    w3gui::Settings s;
    s.data = narrow(getText(ID_DATA));
    s.out = narrow(getText(ID_OUT));
    s.locale = g_locale;
    s.everything = true;
    s.packWorld = true;
    s.creatures = s.players = s.items = s.transports = true;
    s.gameobjects = true;
    s.dungeons = true;
    s.ui = s.sound = true;
    s.hlod = true;
    s.pvs = false;
    s.quality = 0;   // fast textures (the best choice on a 3DS)
    return s;
}

void writeUi(const w3gui::Settings& s) {
    setText(ID_DATA, widen(s.data));
    setText(ID_OUT, widen(s.out));
    std::string loc = canonicalLocale(s.locale);
    g_locale = loc.empty() ? "enUS" : loc;
    g_localeItems.assign(kLocaleCodes, kLocaleCodes + kLocaleCount);
    updateLangLabel();
    if (HWND b = GetDlgItem(g_wnd, ID_LOCALE)) InvalidateRect(b, nullptr, FALSE);
}

// 7.16: reads the client's language through the converter's --list-locales, which checks the client's DBC text columns
// and Data\<code>\ folders. Only a language that the client really carries is selected; the client's WTF\Config.wtf
// language is preferred when it is available.
bool runCapture(const std::wstring& args, std::string& out) {
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 1 << 16)) return false;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = wr;
    si.hStdInput = nul;
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + g_selfPath + L"\" --w3d-internal-cli " + args;
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    const BOOL ok = CreateProcessW(g_selfPath.c_str(), buf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, g_exeDir.c_str(), &si, &pi);
    CloseHandle(wr);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) { CloseHandle(rd); return false; }
    const ULONGLONG start = GetTickCount64();
    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr)) break;
        if (avail) {
            char b[4096];
            DWORD n = 0;
            if (!ReadFile(rd, b, sizeof b, &n, nullptr) || !n) break;
            out.append(b, n);
            continue;
        }
        if (WaitForSingleObject(pi.hProcess, 20) == WAIT_OBJECT_0) break;
        if (GetTickCount64() - start > 15000) { TerminateProcess(pi.hProcess, 1); break; }
    }
    for (;;) {   // what the child wrote just before it ended
        DWORD avail = 0;
        if (!PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr) || !avail) break;
        char b[4096];
        DWORD n = 0;
        if (!ReadFile(rd, b, sizeof b, &n, nullptr) || !n) break;
        out.append(b, n);
    }
    CloseHandle(rd);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return true;
}

void scanAvailableLanguages(bool selectClient, bool force = false) {
    std::string data = narrow(getText(ID_DATA));
    while (data.size() > 1 && (data.back() == '\\' || data.back() == '/')) data.pop_back();
    if (!force && data == g_scannedData) return;
    g_scannedData = data;
    if (data.empty()) {
        updateLangLabel();
        return;
    }
    HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    std::string raw;
    runCapture(L"--data \"" + widen(data) + L"\" --list-locales", raw);
    SetCursor(old);
    std::vector<std::string> found;
    size_t at = 0;
    while (at < raw.size()) {
        size_t e = raw.find_first_of("\r\n", at);
        if (e == std::string::npos) e = raw.size();
        std::string line = raw.substr(at, e - at);
        at = e + 1;
        while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) line.erase(line.begin());
        while (!line.empty() && (line.back() == ' ' || line.back() == '\t')) line.pop_back();
        const std::string code = canonicalLocale(line);
        if (!code.empty() && std::find(found.begin(), found.end(), code) == found.end()) found.push_back(code);
    }
    if (found.empty()) {
        if (g_localeItems.empty()) g_localeItems.assign(kLocaleCodes, kLocaleCodes + kLocaleCount);
        updateLangLabel();   // keep the current/default language
        return;
    }
    std::vector<std::string> ordered;
    for (int i = 0; i < kLocaleCount; ++i)
        if (std::find(found.begin(), found.end(), kLocaleCodes[i]) != found.end()) ordered.push_back(kLocaleCodes[i]);
    const std::string client = clientLocaleFromConfig(data);
    std::string want = selectClient && !client.empty() ? client : g_locale;
    if (std::find(ordered.begin(), ordered.end(), want) == ordered.end()) {
        if (std::find(ordered.begin(), ordered.end(), "enUS") != ordered.end()) want = "enUS";
        else want = ordered.front();
    }
    g_locale = want;
    g_localeItems = ordered;
    updateLangLabel();
    if (HWND b = GetDlgItem(g_wnd, ID_LOCALE)) InvalidateRect(b, nullptr, FALSE);
}

void saveSettings() {
    std::string text = w3gui::serialize(buildSettings());
    HANDLE f = CreateFileW(settingsPath().c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD n;
    WriteFile(f, text.data(), (DWORD)text.size(), &n, nullptr);
    CloseHandle(f);
}

w3gui::Settings loadSettings(bool* found = nullptr) {
    if (found) *found = false;
    HANDLE f = CreateFileW(settingsPath().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {   // first start: "Everything" is what most people want
        w3gui::Settings s;
        s.everything = true;
        return s;
    }
    if (found) *found = true;
    std::string text(1 << 16, '\0');
    DWORD n = 0;
    ReadFile(f, &text[0], (DWORD)text.size(), &n, nullptr);
    CloseHandle(f);
    text.resize(n);
    return w3gui::parse(text);
}

// ---- output of the worker: into the shared buffer, shown by the timer
void addLine(const std::wstring& s) {
    EnterCriticalSection(&g_cs);
    g_lines.push_back(s);
    while (g_lines.size() > kLogLines) g_lines.pop_front();
    g_linesDirty = true;
    // the stage: the converter's section headers ("== map 1 (Kalimdor): 1018 tiles", "== creatures, ...")
    if (s.size() > 3 && s.compare(0, 3, L"== ") == 0) { g_stage = s.substr(3); g_statusDirty = true; }
    LeaveCriticalSection(&g_cs);
}
void setStatus(const std::wstring& s) {
    EnterCriticalSection(&g_cs);
    g_status = s;
    g_statusDirty = true;
    LeaveCriticalSection(&g_cs);
}

bool dirExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

bool nonAscii(const std::string& s) {
    for (unsigned char c : s) if (c > 127) return true;
    return false;
}

// Runs one converter step in this same executable (w3dconv or w3docc entry point), copies its output to the window and
// to the step's log file. Returns its exit code (-1: cannot start).
int runStep(const w3gui::Step& st, const std::wstring& outDir) {
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 1 << 16)) return -1;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = wr;
    si.hStdInput = nul;
    PROCESS_INFORMATION pi{};
    const bool occ = st.exe.find("w3docc") != std::string::npos;   // horizon / PVS steps use the w3docc entry point
    std::string args = occ ? "--w3d-internal-occ" : "--w3d-internal-cli";
    for (const auto& a : st.args) args += " " + w3gui::quoteArg(a);
    std::wstring cmd = L"\"" + g_selfPath + L"\" " + widen(args);
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    BOOL ok = CreateProcessW(g_selfPath.c_str(), buf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS, nullptr,
                             g_exeDir.c_str(), &si, &pi);
    CloseHandle(wr);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) { CloseHandle(rd); return -1; }
    EnterCriticalSection(&g_cs);
    g_child = pi.hProcess;
    LeaveCriticalSection(&g_cs);
    HANDLE logf = CreateFileW((outDir + L"\\" + widen(st.logFile)).c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    std::string pending;
    char chunk[8192];
    auto take = [&](DWORD n) {
        if (logf != INVALID_HANDLE_VALUE) { DWORD w; WriteFile(logf, chunk, n, &w, nullptr); }
        pending.append(chunk, n);
        size_t at;
        while ((at = pending.find_first_of("\r\n")) != std::string::npos) {
            std::string line = pending.substr(0, at);
            pending.erase(0, at + 1);
            if (!line.empty()) addLine(widen(line));
        }
    };
    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr)) break;   // the writer closed it: everything read
        if (avail) {
            DWORD n = 0;
            if (!ReadFile(rd, chunk, std::min<DWORD>(avail, sizeof chunk), &n, nullptr) || !n) break;
            take(n);
            continue;
        }
        // nothing to read: the step is over when the process is, even if something else still holds the pipe
        if (WaitForSingleObject(pi.hProcess, 50) == WAIT_OBJECT_0) {
            while (PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr) && avail) {
                DWORD n = 0;
                if (!ReadFile(rd, chunk, std::min<DWORD>(avail, sizeof chunk), &n, nullptr) || !n) break;
                take(n);
            }
            break;
        }
    }
    if (!pending.empty()) addLine(widen(pending));
    CloseHandle(rd);
    if (logf != INVALID_HANDLE_VALUE) CloseHandle(logf);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    EnterCriticalSection(&g_cs);
    g_child = nullptr;
    LeaveCriticalSection(&g_cs);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (int)code;
}

struct Job { w3gui::Settings s; };

DWORD WINAPI worker(LPVOID p) {
    Job* job = (Job*)p;
    const w3gui::Settings& s = job->s;
    std::wstring outDir = widen(s.out);
    SHCreateDirectoryExW(nullptr, outDir.c_str(), nullptr);
    std::vector<w3gui::Step> steps = w3gui::buildSteps(s);
    int failed = 0;
    for (size_t i = 0; i < steps.size() && !g_cancel; ++i) {
        addLine(L"");
        addLine(L"=== Step " + std::to_wstring(i + 1) + L" of " + std::to_wstring(steps.size()) + L": " + widen(steps[i].title) + L" ===");
        setStatus(L"Step " + std::to_wstring(i + 1) + L" of " + std::to_wstring(steps.size()) + L": " + widen(steps[i].title));
        if (steps[i].needsPack && failed) {   // 6.54e: its pack may be missing or broken
            addLine(L"Skipped: an earlier step failed.");
            continue;
        }
        const bool occ = steps[i].exe.find("w3docc") != std::string::npos;
        if (!occ && !steps[i].exe.empty() && steps[i].exe != "w3dconv.exe") {
            ++failed;
            addLine(L"!!! Unknown converter step program: " + widen(steps[i].exe));
            continue;
        }
        int rc = runStep(steps[i], outDir);
        if (g_cancel) break;
        if (rc != 0) {
            ++failed;
            wchar_t hex[16];
            std::swprintf(hex, 16, L"0x%08X", (unsigned)rc);
            const wchar_t* what = (unsigned)rc == 0xC0000005u ? L" = access violation (the converter crashed)"
                                  : (unsigned)rc == 0xC00000FDu ? L" = stack overflow"
                                  : (unsigned)rc == 0xC0000374u ? L" = heap corruption"
                                  : (unsigned)rc == 0xC0000409u ? L" = fast-fail / stack buffer overrun"
                                  : rc == 3 ? L" = aborted (see the FATAL line at the end of the log)"
                                  : rc == 4 ? L" = a pack did not pass its check (see INVALID in the log)"
                                  : rc == 5 ? L" = cannot write the spill file (disk full or file over 4 GB on FAT32)" : L"";
            addLine(L"!!! The step ended with code " + std::to_wstring(rc) + L" (" + hex + what + L"), log: " + widen(steps[i].logFile));
            addLine(L"!!! Look at the LAST lines of that log: a line starting with FATAL says what was being converted.");
        } else {
            addLine(L"Step done.");
        }
    }
    EnterCriticalSection(&g_cs);
    g_failed = g_cancel ? -1 : failed;
    g_finished = true;
    LeaveCriticalSection(&g_cs);
    delete job;
    return 0;
}

void setRunning(bool running) {
    g_running = running;
    for (int id : {ID_DATA, ID_DATA_BROWSE, ID_OUT, ID_OUT_BROWSE, ID_START, ID_LOCALE})
        EnableWindow(GetDlgItem(g_wnd, id), !running);
    EnableWindow(GetDlgItem(g_wnd, ID_CANCEL), running);
    for (int id : {ID_DATA_BROWSE, ID_OUT_BROWSE, ID_START, ID_CANCEL, ID_OPEN, ID_LOCALE}) {
        HWND b = GetDlgItem(g_wnd, id);
        if (b) InvalidateRect(b, nullptr, FALSE);
    }
    RECT pr{kM, kProgressY, kM + kCardW, kProgressY + kProgressH};
    InvalidateRect(g_wnd, &pr, FALSE);
}

std::wstring elapsed() {
    if (!g_startTick) return L"";
    const ULONGLONG s = (GetTickCount64() - g_startTick) / 1000;
    wchar_t b[32];
    if (s >= 3600) std::swprintf(b, 32, L"%llu:%02llu:%02llu", s / 3600, s / 60 % 60, s % 60);
    else std::swprintf(b, 32, L"%llu:%02llu", s / 60, s % 60);
    return b;
}

// The timer: the newest lines into the log box, the status line, the end of the run.
void tick() {
    std::wstring text, status, stage;
    bool linesDirty, finished;
    int failed;
    EnterCriticalSection(&g_cs);
    linesDirty = g_linesDirty;
    if (linesDirty) {
        for (const std::wstring& l : g_lines) { text += l; text += L"\r\n"; }
        g_linesDirty = false;
    }
    g_statusDirty = false;
    status = g_status;
    stage = g_stage;
    finished = g_finished;
    failed = g_failed;
    g_finished = false;
    LeaveCriticalSection(&g_cs);
    if (linesDirty) {
        HWND h = GetDlgItem(g_wnd, ID_LOG);
        SendMessageW(h, WM_SETREDRAW, FALSE, 0);
        SetWindowTextW(h, text.c_str());
        SendMessageW(h, EM_SETSEL, (WPARAM)text.size(), (LPARAM)text.size());
        SendMessageW(h, EM_SCROLLCARET, 0, 0);
        SendMessageW(h, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(h, nullptr, TRUE);
    }
    if (g_running) {
        setText(ID_STATUS, status + L"   (" + elapsed() + L")");
        setText(ID_STAGE, stage.empty() ? L"" : L"Now: " + stage);
    }
    if (finished) {
        if (g_thread) { WaitForSingleObject(g_thread, 5000); CloseHandle(g_thread); g_thread = nullptr; }
        const std::wstring out = getText(ID_OUT), took = elapsed();
        g_startTick = 0;
        if (failed < 0) {
            g_outcome = 3;
            setRunning(false);
            setText(ID_STATUS, L"Cancelled after " + took + L".");
            addLine(L"Cancelled.");
        } else if (failed == 0) {
            g_outcome = 1;
            setRunning(false);
            setText(ID_STATUS, L"Done in " + took + L". Copy the contents of the output folder to sdmc:/3ds/w3dproto/");
            addLine(L"All done in " + took + L". Copy the contents of " + out + L" to sdmc:/3ds/w3dproto/ on the SD card.");
        } else {
            g_outcome = 2;
            setRunning(false);
            setText(ID_STATUS, L"Finished with errors after " + took + L": see the log (log_*.txt in the output folder).");
            addLine(L"Steps with errors: " + std::to_wstring(failed) + L". The logs are in " + out);
        }
        setText(ID_STAGE, L"");
        FlashWindow(g_wnd, TRUE);
        tick();   // the last lines
    }
}

void startRun() {
    w3gui::Settings s = buildSettings();
    std::string bad = w3gui::validate(s);
    if (bad.empty() && !dirExists(widen(s.data))) bad = "Data folder not found: " + s.data;
    if (!bad.empty()) {
        MessageBoxW(g_wnd, widen(bad).c_str(), L"WoW 3DS Converter", MB_ICONWARNING);
        return;
    }
    saveSettings();
    EnterCriticalSection(&g_cs);
    g_lines.clear();
    g_linesDirty = true;
    g_stage.clear();
    g_finished = false;
    LeaveCriticalSection(&g_cs);
    if (nonAscii(s.data) || nonAscii(s.out))
        addLine(L"Warning: the paths contain non-Latin letters, the converter may fail to open them. Prefer paths like C:\\wow\\Data and C:\\w3dproto.");
    addLine(L"Everything: every map, dungeon and raid, plus interface, sound, models, creatures, players, ships and game objects.");
    g_outcome = 0;
    g_cancel = 0;
    g_startTick = GetTickCount64();
    setRunning(true);
    g_thread = CreateThread(nullptr, 0, worker, new Job{s}, 0, nullptr);
}

std::wstring browse(HWND owner, const wchar_t* title) {
    BROWSEINFOW bi{};
    bi.hwndOwner = owner;
    bi.lpszTitle = title;
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return L"";
    wchar_t path[MAX_PATH] = {};
    SHGetPathFromIDListW(pidl, path);
    CoTaskMemFree(pidl);
    return path;
}

HWND mk(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id, DWORD ex = 0, HFONT f = nullptr) {
    HWND c = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h, g_wnd, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(c, WM_SETFONT, (WPARAM)(f ? f : g_font), TRUE);
    return c;
}
HWND label(const wchar_t* t, int x, int y, int w, int h, int id, HFONT f = nullptr, DWORD style = 0) {
    return mk(L"STATIC", t, style, x, y, w, h, id, 0, f);
}

void createControls() {
    const DWORD editStyle = WS_TABSTOP | ES_AUTOHSCROLL;
    const DWORD btnStyle = BS_OWNERDRAW | WS_TABSTOP;
    const int x = kM + 20, w = kCardW - 40;   // inside a card
    const int editW = w - 112, browseX = x + editW + 12;
    // ---- folders
    label(L"WoW 1.12 Data folder", x, 112, 220, 19, ID_LAB_DATA_TITLE, g_bold);
    label(L"The folder that contains the .MPQ files", 270, 113, 406, 17, ID_LAB_DATA_HINT, g_small, SS_RIGHT);
    HWND e1 = mk(L"EDIT", L"", editStyle, x, kEditY1, editW, kEditH, ID_DATA);
    SendMessageW(e1, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(8, 8));
    mk(L"BUTTON", L"Browse...", btnStyle, browseX, kEditY1, 100, kEditH, ID_DATA_BROWSE);

    label(L"Output folder", x, 208, 220, 19, ID_LAB_OUT_TITLE, g_bold);
    label(L"Copy its contents to sdmc:/3ds/w3dproto/ on the SD card", 270, 209, 406, 17, ID_LAB_OUT_HINT, g_small, SS_RIGHT);
    HWND e2 = mk(L"EDIT", L"", editStyle, x, kEditY2, editW, kEditH, ID_OUT);
    SendMessageW(e2, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(8, 8));
    mk(L"BUTTON", L"Browse...", btnStyle, browseX, kEditY2, 100, kEditH, ID_OUT_BROWSE);

    // ---- preset information
    label(L"Convert everything", x, 300, 300, 22, ID_LAB_PRESET_TITLE, g_bold);
    mk(L"BUTTON", L"", btnStyle, x + w - 260, 298, 260, 26, ID_LOCALE, 0, g_small);
    label(L"\u2022  Every map, dungeon and raid in one shared asset pool", x, 328, w, 17, ID_BULLET1, g_small);
    label(L"\u2022  Interface, texts, sounds and music, models, creatures, players, ships and game objects", x, 346, w, 17, ID_BULLET2, g_small);
    label(L"\u2022  Horizon meshes for distant buildings generated automatically", x, 364, w, 17, ID_BULLET3, g_small);

    // ---- actions
    mk(L"BUTTON", L"Start conversion", btnStyle, kM, 404, 170, 40, ID_START, 0, g_bold);
    mk(L"BUTTON", L"Cancel", btnStyle | WS_DISABLED, 206, 404, 110, 40, ID_CANCEL);
    mk(L"BUTTON", L"Open output folder", btnStyle, kW - kM - 190, 404, 190, 40, ID_OPEN);

    // ---- status and log
    label(L"Ready.", kM, 472, kCardW, 21, ID_STATUS, g_bold, SS_ENDELLIPSIS);
    label(L"", kM, 494, kCardW, 18, ID_STAGE, g_small, SS_ENDELLIPSIS);
    HWND logBox = mk(L"EDIT", L"", WS_TABSTOP | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL,
                     kM, 518, kCardW, 122, ID_LOG, 0, g_mono);
    SendMessageW(logBox, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(8, 8));
    SendMessageW(logBox, EM_SETLIMITTEXT, 0x7FFFFFFE, 0);
}

// ---- painting
void fillSolid(HDC dc, const RECT& r, COLORREF c) {
    HBRUSH b = CreateSolidBrush(c);
    FillRect(dc, &r, b);
    DeleteObject(b);
}
void fillRound(HDC dc, const RECT& r, int radius, COLORREF fill, COLORREF border) {
    HBRUSH b = CreateSolidBrush(fill);
    HPEN p = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, p);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, radius * 2, radius * 2);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(b);
    DeleteObject(p);
}
void drawCard(HDC dc, int x, int y, int w, int h) {
    RECT sh{x, y + 2, x + w, y + h + 2};
    fillRound(dc, sh, 12, RGB(232, 237, 246), RGB(232, 237, 246));
    RECT r{x, y, x + w, y + h};
    fillRound(dc, r, 12, RGB(255, 255, 255), kCardBorder);
}
RECT ctrlRect(int id) {
    RECT r{};
    HWND c = GetDlgItem(g_wnd, id);
    if (c) {
        GetWindowRect(c, &r);
        MapWindowPoints(nullptr, g_wnd, (LPPOINT)&r, 2);
    }
    return r;
}
void drawEditBorder(HDC dc, int id) {
    RECT r = ctrlRect(id);
    if (!r.right) return;
    InflateRect(&r, 1, 1);
    const bool focus = GetFocus() == GetDlgItem(g_wnd, id);
    fillSolid(dc, r, focus ? kAccent : kEditBorder);
}
void drawHeader(HDC dc) {
    const int topR = 19, topG = 43, topB = 76;
    const int botR = 27, botG = 71, botB = 125;
    for (int y = 0; y <= 80; ++y) {
        const int r = topR + (botR - topR) * y / 80;
        const int g = topG + (botG - topG) * y / 80;
        const int b = topB + (botB - topB) * y / 80;
        RECT row{0, y, kW, y + 1};
        fillSolid(dc, row, RGB(r, g, b));
    }
    RECT strip{0, 81, kW, 84};
    fillSolid(dc, strip, RGB(59, 130, 246));

    const int oldBk = SetBkMode(dc, TRANSPARENT);
    HGDIOBJ oldFont = SelectObject(dc, g_title);
    SetTextColor(dc, RGB(255, 255, 255));
    RECT tr{26, 14, kW - 124, 48};
    DrawTextW(dc, L"WoW 3DS Converter", -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, g_sub);
    SetTextColor(dc, RGB(190, 214, 246));
    RECT sr{27, 49, kW - 130, 71};
    DrawTextW(dc, L"Turn a World of Warcraft 1.12 client into a ready-to-play pack for Nintendo 3DS", -1, &sr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    RECT br{kW - 24 - 74, 22, kW - 24, 62};
    fillRound(dc, br, 10, RGB(59, 130, 246), RGB(125, 170, 250));
    SelectObject(dc, g_bold);
    SetTextColor(dc, RGB(255, 255, 255));
    DrawTextW(dc, L"3DS", -1, &br, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, oldFont);
    SetBkMode(dc, oldBk);
}
void drawProgress(HDC dc) {
    RECT tr{kM, kProgressY, kM + kCardW, kProgressY + kProgressH};
    HRGN clip = CreateRoundRectRgn(tr.left, tr.top, tr.right + 1, tr.bottom + 1, 10, 10);
    const int saved = SaveDC(dc);
    SelectClipRgn(dc, clip);
    fillSolid(dc, tr, kTrack);
    if (g_running) {
        const int total = tr.right - tr.left, seg = 210;
        const int pos = (int)((GetTickCount64() / 6) % (ULONGLONG)(total + seg)) - seg;
        RECT fr{std::max<LONG>(tr.left, tr.left + pos), tr.top, std::min<LONG>(tr.right, tr.left + pos + seg), tr.bottom};
        if (fr.right > fr.left) fillSolid(dc, fr, kAccent);
    } else if (g_outcome == 1) {
        fillSolid(dc, tr, RGB(22, 163, 74));
    } else if (g_outcome == 2) {
        fillSolid(dc, tr, RGB(220, 38, 38));
    } else if (g_outcome == 3) {
        fillSolid(dc, tr, RGB(148, 163, 184));
    }
    RestoreDC(dc, saved);
    DeleteObject(clip);
}
void drawAll(HDC dc, const RECT& client) {
    FillRect(dc, &client, g_bgBrush);
    drawHeader(dc);
    drawCard(dc, kM, 100, kCardW, 88);
    drawCard(dc, kM, 196, kCardW, 88);
    drawCard(dc, kM, 292, kCardW, 98);
    drawEditBorder(dc, ID_DATA);
    drawEditBorder(dc, ID_OUT);
    drawEditBorder(dc, ID_LOG);
    drawProgress(dc);
}

bool drawButton(const DRAWITEMSTRUCT* ds) {
    if (!ds || ds->CtlType != ODT_BUTTON) return false;
    const int id = (int)ds->CtlID;
    const bool primary = id == ID_START;
    const bool pressed = (ds->itemState & ODS_SELECTED) != 0;
    const bool disabled = (ds->itemState & ODS_DISABLED) != 0;
    const bool focus = (ds->itemState & ODS_FOCUS) != 0;
    COLORREF fill, border, text;
    if (primary) {
        fill = disabled ? kAccentDisabled : pressed ? kAccentPressed : kAccent;
        border = focus && !disabled ? RGB(147, 197, 253) : fill;
        text = disabled ? RGB(240, 244, 252) : RGB(255, 255, 255);
    } else {
        fill = disabled ? RGB(243, 245, 249) : pressed ? RGB(226, 235, 250) : RGB(255, 255, 255);
        border = focus && !disabled ? kAccent : disabled ? RGB(226, 232, 240) : kEditBorder;
        text = disabled ? RGB(156, 163, 175) : RGB(30, 41, 59);
    }
    HDC dc = ds->hDC;
    FillRect(dc, &ds->rcItem, g_bgBrush);
    RECT r = ds->rcItem;
    InflateRect(&r, -1, -1);
    fillRound(dc, r, 8, fill, border);
    wchar_t txt[64] = {};
    GetWindowTextW(ds->hwndItem, txt, 64);
    HFONT f = (HFONT)SendMessageW(ds->hwndItem, WM_GETFONT, 0, 0);
    if (!f) f = g_font;
    HGDIOBJ of = SelectObject(dc, f);
    const int ob = SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, text);
    RECT tr = ds->rcItem;
    DrawTextW(dc, txt, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SetBkMode(dc, ob);
    SelectObject(dc, of);
    return true;
}

LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
        case WM_CREATE: {
            g_wnd = h;
            createControls();
            bool found = false;
            writeUi(loadSettings(&found));
            g_scanSelectClient = !found;   // first start / new settings: take the client's own language
            SetTimer(h, kTimer, 250, nullptr);
            SetTimer(h, kLangTimer, 200, nullptr);   // detect the client's language after the window is up
            SetTimer(h, kAnimTimer, 33, nullptr);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(h, &ps);
            RECT ur{};
            GetUpdateRect(h, &ur, FALSE);
            const RECT pr{kM, kProgressY, kM + kCardW, kProgressY + kProgressH};
            if (ur.left >= pr.left && ur.top >= pr.top && ur.right <= pr.right && ur.bottom <= pr.bottom) {
                fillSolid(dc, ps.rcPaint, kBg);
                drawProgress(dc);
            } else {
                RECT cr{};
                GetClientRect(h, &cr);
                HDC mem = CreateCompatibleDC(dc);
                HBITMAP bmp = CreateCompatibleBitmap(dc, cr.right, cr.bottom);
                HGDIOBJ old = SelectObject(mem, bmp);
                drawAll(mem, cr);
                BitBlt(dc, 0, 0, cr.right, cr.bottom, mem, 0, 0, SRCCOPY);
                SelectObject(mem, old);
                DeleteObject(bmp);
                DeleteDC(mem);
            }
            EndPaint(h, &ps);
            return 0;
        }
        case WM_DRAWITEM:
            return drawButton((const DRAWITEMSTRUCT*)l) ? TRUE : FALSE;
        case WM_CTLCOLORSTATIC: {
            HDC dc = (HDC)w;
            HWND c = (HWND)l;
            const int id = GetDlgCtrlID(c);
            if (id == ID_STATUS || id == ID_STAGE) {
                SetTextColor(dc, id == ID_STATUS ? kText : kMuted);
                SetBkColor(dc, kBg);
                return (LRESULT)g_bgBrush;
            }
            if (id == ID_DATA || id == ID_OUT) {   // a disabled edit control asks for a static colour
                SetTextColor(dc, kMuted);
                SetBkColor(dc, RGB(255, 255, 255));
                return (LRESULT)g_whiteBrush;
            }
            if (id == ID_LAB_DATA_HINT || id == ID_LAB_OUT_HINT) SetTextColor(dc, kMuted);
            else if (id == ID_BULLET1 || id == ID_BULLET2 || id == ID_BULLET3) SetTextColor(dc, kSecondaryText);
            else SetTextColor(dc, kText);
            SetBkColor(dc, RGB(255, 255, 255));
            return (LRESULT)g_whiteBrush;
        }
        case WM_CTLCOLOREDIT: {
            HDC dc = (HDC)w;
            SetTextColor(dc, kText);
            SetBkColor(dc, RGB(255, 255, 255));
            return (LRESULT)g_whiteBrush;
        }
        case WM_TIMER:
            if (w == kLangTimer) {
                KillTimer(h, kLangTimer);
                scanAvailableLanguages(g_scanSelectClient, true);
                g_scanSelectClient = false;
            } else if (w == kAnimTimer) {
                if (g_running) {
                    RECT pr{kM, kProgressY, kM + kCardW, kProgressY + kProgressH};
                    InvalidateRect(h, &pr, FALSE);
                }
            } else if (w == kTimer) {
                tick();
            }
            return 0;
        case WM_COMMAND: {
            const int id = LOWORD(w), ev = HIWORD(w);
            if ((id == ID_DATA || id == ID_OUT || id == ID_LOG) && (ev == EN_SETFOCUS || ev == EN_KILLFOCUS)) {
                RECT r = ctrlRect(id);
                InflateRect(&r, 3, 3);
                InvalidateRect(h, &r, FALSE);
                if (id == ID_DATA && ev == EN_KILLFOCUS) scanAvailableLanguages(true);
                return 0;
            }
            switch (id) {
                case ID_DATA_BROWSE: {
                    std::wstring p = browse(h, L"Data folder of the WoW 1.12 client");
                    if (!p.empty()) { setText(ID_DATA, p); scanAvailableLanguages(true, true); }
                    return 0;
                }
                case ID_LOCALE: {
                    if (g_running) return 0;
                    std::vector<std::string> items = g_localeItems.empty()
                                                         ? std::vector<std::string>(kLocaleCodes, kLocaleCodes + kLocaleCount)
                                                         : g_localeItems;
                    HMENU menu = CreatePopupMenu();
                    if (!menu) return 0;
                    for (size_t i = 0; i < items.size(); ++i) {
                        const UINT flags = MF_STRING | (items[i] == g_locale ? MF_CHECKED : 0);
                        AppendMenuW(menu, flags, (UINT_PTR)(i + 1), kLocaleLabels[localeIndex(items[i])]);
                    }
                    RECT br = ctrlRect(ID_LOCALE);
                    POINT pt{br.right, br.bottom + 2};
                    ClientToScreen(h, &pt);
                    SetForegroundWindow(h);
                    const int cmd = (int)TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTALIGN | TPM_TOPALIGN, pt.x, pt.y, 0, h, nullptr);
                    DestroyMenu(menu);
                    if (cmd >= 1 && (size_t)cmd <= items.size()) {
                        g_locale = items[(size_t)cmd - 1];
                        updateLangLabel();
                        InvalidateRect(GetDlgItem(h, ID_LOCALE), nullptr, FALSE);
                        saveSettings();
                    }
                    return 0;
                }
                case ID_OUT_BROWSE: {
                    std::wstring p = browse(h, L"Output folder");
                    if (!p.empty()) setText(ID_OUT, p);
                    return 0;
                }
                case ID_START: startRun(); return 0;
                case ID_CANCEL:
                    InterlockedExchange(&g_cancel, 1);
                    EnterCriticalSection(&g_cs);
                    if (g_child) TerminateProcess(g_child, 1);
                    LeaveCriticalSection(&g_cs);
                    return 0;
                case ID_OPEN: {
                    std::wstring o = getText(ID_OUT);
                    if (!o.empty() && dirExists(o)) ShellExecuteW(h, L"open", o.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                    return 0;
                }
            }
            break;
        }
        case WM_CLOSE:
            if (g_thread) {
                if (MessageBoxW(h, L"A conversion is running. Cancel it and exit?", L"WoW 3DS Converter", MB_YESNO | MB_ICONQUESTION) != IDYES) return 0;
                InterlockedExchange(&g_cancel, 1);
                EnterCriticalSection(&g_cs);
                if (g_child) TerminateProcess(g_child, 1);
                LeaveCriticalSection(&g_cs);
                WaitForSingleObject(g_thread, 5000);
            }
            saveSettings();
            KillTimer(h, kTimer);
            KillTimer(h, kLangTimer);
            KillTimer(h, kAnimTimer);
            DestroyWindow(h);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

}  // namespace

int runConverterGui(HINSTANCE inst, int show) {
    InitializeCriticalSection(&g_cs);
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    g_selfPath = path;
    g_exeDir = path;
    g_exeDir.resize(g_exeDir.find_last_of(L'\\') + 1);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc{sizeof icc, ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    g_bgBrush = CreateSolidBrush(kBg);
    g_whiteBrush = CreateSolidBrush(RGB(255, 255, 255));
    g_font = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                         CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_bold = CreateFontW(-15, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                         CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_small = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                          CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_title = CreateFontW(-26, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                          CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_sub = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                        CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_mono = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                         CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
    WNDCLASSW wc{};
    wc.lpfnWndProc = proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = g_bgBrush;
    wc.lpszClassName = L"w3dgui";
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    RegisterClassW(&wc);
    RECT r{0, 0, kW, kH};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&r, style, FALSE);
    HWND w = CreateWindowW(L"w3dgui", L"WoW 3DS Converter", style | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
                           r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
    ShowWindow(w, show);
    UpdateWindow(w);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(w, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    DeleteObject(g_bgBrush);
    DeleteObject(g_whiteBrush);
    DeleteObject(g_font);
    DeleteObject(g_bold);
    DeleteObject(g_small);
    DeleteObject(g_title);
    DeleteObject(g_sub);
    DeleteObject(g_mono);
    return (int)msg.wParam;
}

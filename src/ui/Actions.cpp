// Backend-facing logic of the UI: refresh, staging, commit, pull, stash, auto-checkout, settings.
#include "ui/Actions.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <memory>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>
#include <thread>

#include "imgui.h"
#include "ui/UiCommon.h"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#include <wincrypt.h>
#endif

namespace gitp4 {

namespace testhooks {
static AppState* g_current = nullptr;
AppState* Current() { return g_current; }
void SetCurrent(AppState* st) { g_current = st; }
void ConfirmModal(AppState& st) { st.testConfirm = true; }
void CancelModal(AppState& st) { st.testCancel = true; }
}  // namespace testhooks

int MakeAllWritable(const std::string& rootUtf8) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (rootUtf8.empty()) return 0;
    const fs::path root = fs::u8path(rootUtf8);
    if (!fs::is_directory(root, ec)) return 0;
    int changed = 0;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (!it->is_regular_file(e2)) continue;
        if ((it->status(e2).permissions() & fs::perms::owner_write) != fs::perms::none) continue;
        fs::permissions(it->path(), fs::perms::owner_write, fs::perm_options::add, e2);  // clears READ-ONLY
        if (!e2) ++changed;
    }
    return changed;
}

int MakeFilesReadOnly(const std::vector<std::string>& pathsUtf8) {
    namespace fs = std::filesystem;
    const fs::perms kWrite = fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write;
    int changed = 0;
    for (const auto& p : pathsUtf8) {
        std::error_code ec;
        const fs::path path = fs::u8path(p);
        if (!fs::is_regular_file(path, ec)) continue;
        if ((fs::status(path, ec).permissions() & fs::perms::owner_write) == fs::perms::none) continue;
        fs::permissions(path, kWrite, fs::perm_options::remove, ec);  // sets READ-ONLY on Windows
        if (!ec) ++changed;
    }
    return changed;
}

bool StatLocalFile(const std::string& utf8Path, bool& writable) {
    std::error_code ec;
    std::filesystem::file_status status = std::filesystem::status(std::filesystem::u8path(utf8Path), ec);
    writable = false;
    if (ec || !std::filesystem::exists(status)) return false;
    writable = (status.permissions() & std::filesystem::perms::owner_write) != std::filesystem::perms::none;
    return true;
}

namespace ui {

namespace fs = std::filesystem;

static const char* kStagingPrefix = "[GitP4 staging]";
static const char* kStashPrefix = "[GitP4 stash]";
static const char* kStagingDesc =
    "[GitP4 staging] Files staged in Git4V. This description is replaced by your commit message.";
static const char* kStashDesc =
    "[GitP4 stash] Files stashed (shelved) by Git4V. Use Unstash in Git4V to bring them back.";

static double Now() { return ImGui::GetCurrentContext() ? ImGui::GetTime() : 0.0; }

// ---------------------------------------------------------------------------------------
// logging / feedback
// ---------------------------------------------------------------------------------------
void AddLog(AppState& st, LogLine::Kind kind, const std::string& text) {
    std::time_t t = std::time(nullptr);
    std::tm tmv{};
#ifdef _WIN32
    localtime_s(&tmv, &t);
#else
    localtime_r(&t, &tmv);
#endif
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    st.log.push_back(LogEntry{kind, buf, text});
    while (st.log.size() > 5000) st.log.pop_front();
    if (st.logAutoScroll) st.logScrollToBottom = true;
}

void ShowToast(AppState& st, const std::string& text, bool error) {
    Toast t;
    t.text = text;
    t.error = error;
    t.timeLeft = error ? 8.0f : 4.0f;
    st.toasts.push_back(t);
    if (st.toasts.size() > 5) st.toasts.erase(st.toasts.begin());
}

// Reports an error result. Returns r.ok.
static bool Check(AppState& st, const Result& r, const std::string& what) {
    for (const auto& w : r.warnings) AddLog(st, LogLine::Kind::Warning, w);
    if (r.ok) return true;
    AddLog(st, LogLine::Kind::Error, what + " failed: " + r.error);
    ShowToast(st, what + " failed: " + FirstLine(r.error), true);
    return false;
}

// Wraps a write callback: counts the write as in flight so the file watcher ignores the disk
// events our own command causes (sync/revert/submit touch files and their read-only flag).
static DoneCallback TrackDone(AppState& st, DoneCallback cb) {
    ++st.writeOpsInFlight;
    AppState* s = &st;
    return [s, cb](const Result& r) {
        --s->writeOpsInFlight;
        s->watchQuietUntil = Now() + 3.0;
        if (cb) cb(r);
    };
}
template <typename T>
static Callback<T> Track(AppState& st, Callback<T> cb) {
    ++st.writeOpsInFlight;
    AppState* s = &st;
    return [s, cb](const Result& r, T v) {
        --s->writeOpsInFlight;
        s->watchQuietUntil = Now() + 3.0;
        if (cb) cb(r, std::move(v));
    };
}

void OpenModal(AppState& st, ModalKind kind) {
    st.modal = kind;
    st.modalJustRequested = true;
    st.testConfirm = false;
    st.testCancel = false;
}

// ---------------------------------------------------------------------------------------
// settings
// ---------------------------------------------------------------------------------------
// Global values: autoCheckout, lastTab, uiScale, theme.
// Per workspace ("ws.<server>|<client>.<key>=value"): stagingChange.
// Safety state is NOT kept here any more: whether a stash exists is read from the server
// (the shelf of the "[GitP4 stash]" changelist), and allwrite/clobber from the client spec.
static const char* kLegacySettingsFile = "gitp4_settings.txt";

std::string DefaultSettingsPath() {
    // GITP4_SETTINGS_FILE: use another settings file (demo runs, testing) instead of the real one.
    const std::string over = EnvVar("GITP4_SETTINGS_FILE");
    {
        if (!over.empty()) return over;
    }
#ifdef _WIN32
    wchar_t* appdata = nullptr;
    size_t len = 0;
    if (_wdupenv_s(&appdata, &len, L"APPDATA") == 0 && appdata) {
        std::unique_ptr<wchar_t, void (*)(wchar_t*)> guard(appdata, [](wchar_t* p) { free(p); });
        if (*appdata) {
            fs::path p = fs::path(appdata) / L"GitP4" / L"settings.txt";
            return p.u8string();
        }
    }
#endif
    return kLegacySettingsFile;
}

static std::string WorkspaceKey(const AppState& st) {
    if (st.info.serverAddress.empty() && st.info.client.empty()) return std::string();
    return st.info.serverAddress + "|" + st.info.client;
}

// ---------------------------------------------------------------------------------------
// API key storage: encrypted at rest with Windows DPAPI (CryptProtectData, current-user scope)
// so the settings file never holds the key in plain text. Base64 wraps the encrypted bytes so
// they fit on one "key=value" line. Non-Windows builds (tests) keep it in plain base64 - no real
// key is ever present there.
// ---------------------------------------------------------------------------------------
static const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static std::string Base64Encode(const unsigned char* data, size_t len) {
    std::string out;
    out.reserve((len + 2) / 3 * 4);
    size_t i = 0;
    for (; i + 2 < len; i += 3) {
        unsigned v = (unsigned(data[i]) << 16) | (unsigned(data[i + 1]) << 8) | data[i + 2];
        out += kB64[(v >> 18) & 0x3F];
        out += kB64[(v >> 12) & 0x3F];
        out += kB64[(v >> 6) & 0x3F];
        out += kB64[v & 0x3F];
    }
    if (len - i == 1) {
        unsigned v = unsigned(data[i]) << 16;
        out += kB64[(v >> 18) & 0x3F];
        out += kB64[(v >> 12) & 0x3F];
        out += "==";
    } else if (len - i == 2) {
        unsigned v = (unsigned(data[i]) << 16) | (unsigned(data[i + 1]) << 8);
        out += kB64[(v >> 18) & 0x3F];
        out += kB64[(v >> 12) & 0x3F];
        out += kB64[(v >> 6) & 0x3F];
        out += "=";
    }
    return out;
}

static std::vector<unsigned char> Base64Decode(const std::string& in) {
    static int rev[256];
    static bool init = false;
    if (!init) {
        for (int i = 0; i < 256; ++i) rev[i] = -1;
        for (int i = 0; i < 64; ++i) rev[(unsigned char)kB64[i]] = i;
        init = true;
    }
    std::vector<unsigned char> out;
    int val = 0, bits = -8;
    for (unsigned char c : in) {
        if (c == '=' || c == '\0') break;
        if (rev[c] < 0) continue;
        val = (val << 6) | rev[c];
        bits += 6;
        if (bits >= 0) {
            out.push_back(static_cast<unsigned char>((val >> bits) & 0xFF));
            bits -= 8;
        }
    }
    return out;
}

#ifdef _WIN32
static std::string ProtectSecret(const std::string& plain) {
    if (plain.empty()) return std::string();
    DATA_BLOB in{static_cast<DWORD>(plain.size()), reinterpret_cast<BYTE*>(const_cast<char*>(plain.data()))};
    DATA_BLOB out{};
    if (!CryptProtectData(&in, L"GitP4 settings", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
        return std::string();
    std::string b64 = Base64Encode(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return b64;
}
static std::string UnprotectSecret(const std::string& stored) {
    std::vector<unsigned char> raw = Base64Decode(stored);
    if (raw.empty()) return std::string();
    DATA_BLOB in{static_cast<DWORD>(raw.size()), raw.data()};
    DATA_BLOB out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
        return std::string();
    std::string plain(reinterpret_cast<char*>(out.pbData), out.cbData);
    LocalFree(out.pbData);
    return plain;
}
#else
static std::string ProtectSecret(const std::string& plain) {
    return Base64Encode(reinterpret_cast<const unsigned char*>(plain.data()), plain.size());
}
static std::string UnprotectSecret(const std::string& stored) {
    auto raw = Base64Decode(stored);
    return std::string(raw.begin(), raw.end());
}
#endif

static void ReadSettingsFile(AppState& st, const fs::path& path, bool globalsOnly) {
    std::ifstream in(path);
    if (!in) return;
    std::string line;
    while (std::getline(in, line)) {
        size_t eq = line.find('=');
        if (eq == std::string::npos || line.empty() || line[0] == '#') continue;
        std::string k = Trim(line.substr(0, eq)), v = Trim(line.substr(eq + 1));
        if (k.rfind("ws.", 0) == 0) {
            if (globalsOnly) continue;
            size_t dot = k.rfind('.');
            if (dot == std::string::npos || dot <= 3) continue;
            st.workspaceSettings[k.substr(3, dot - 3)][k.substr(dot + 1)] = v;
            continue;
        }
        if (k == "autoCheckout") st.autoCheckout = (v == "1");
        else if (k == "autoUpdate") st.autoUpdate = (v != "0");
        else if (k == "p4Port") st.p4Port = v;
        else if (k == "p4Client") st.p4Client = v;
        else if (k == "lastTab") st.lastTab = (v == "history") ? "history" : "changes";
        else if (k == "theme") {
            ThemeId t;
            if (ThemeFromKey(v, t)) st.theme = t;
        } else if (k == "uiScale") {
            float f = std::strtof(v.c_str(), nullptr);
            if (f >= 0.5f && f <= 3.0f) st.uiScale = f;
        } else if (k == "anthropicApiKey" && !globalsOnly) {
            st.anthropicApiKey = UnprotectSecret(v);
        }
        // Old files also had allWriteKnown / allWrite / stashApplied: ignored on purpose
        // (safety state must come from the server, not from a local file).
    }
}

void LoadSettings(AppState& st) {
    if (st.settingsPath.empty()) st.settingsPath = DefaultSettingsPath();
    const fs::path path = fs::u8path(st.settingsPath);
    std::error_code ec;
    if (!fs::exists(path, ec)) {
        // One-time migration of the global values from the old working-directory file.
        const fs::path legacy = fs::u8path(kLegacySettingsFile);
        if (st.settingsPath != kLegacySettingsFile && fs::exists(legacy, ec)) ReadSettingsFile(st, legacy, true);
        return;
    }
    ReadSettingsFile(st, path, false);
}

// Writes to "<file>.tmp" and renames it over the real file, so a crash or a full disk never
// leaves a half-written settings file.
void SaveSettings(const AppState& st) {
    const std::string target = st.settingsPath.empty() ? DefaultSettingsPath() : st.settingsPath;
    const fs::path path = fs::u8path(target);
    std::error_code ec;
    if (path.has_parent_path()) fs::create_directories(path.parent_path(), ec);
    fs::path tmp = path;
    tmp += ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) return;
        out << "# GitP4 settings\n";
        out << "autoCheckout=" << (st.autoCheckout ? 1 : 0) << "\n";
        out << "autoUpdate=" << (st.autoUpdate ? 1 : 0) << "\n";
        out << "lastTab=" << st.lastTab << "\n";
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.2f", st.uiScale);
        out << "uiScale=" << buf << "\n";
        out << "theme=" << ThemeKey(st.theme) << "\n";
        if (!st.p4Port.empty()) out << "p4Port=" << st.p4Port << "\n";
        if (!st.p4Client.empty()) out << "p4Client=" << st.p4Client << "\n";
        if (!st.anthropicApiKey.empty()) out << "anthropicApiKey=" << ProtectSecret(st.anthropicApiKey) << "\n";
        for (const auto& ws : st.workspaceSettings)
            for (const auto& kv : ws.second)
                if (!kv.second.empty()) out << "ws." << ws.first << "." << kv.first << "=" << kv.second << "\n";
        out.flush();
        if (!out) {
            out.close();
            fs::remove(tmp, ec);
            return;
        }
    }
    fs::rename(tmp, path, ec);  // replaces the old file (MoveFileExW REPLACE_EXISTING on Windows)
    if (ec) fs::remove(tmp, ec);
}

// Remembers which changelist is the staging changelist of this server+workspace, so a failed
// submit (description already replaced) or a renamed description doesn't "lose" it.
static void RememberStaging(AppState& st, int change) {
    const std::string key = WorkspaceKey(st);
    if (key.empty() || st.rememberedStaging == change) return;
    st.rememberedStaging = change;
    if (change > 0) st.workspaceSettings[key]["stagingChange"] = std::to_string(change);
    else st.workspaceSettings[key].erase("stagingChange");
    SaveSettings(st);
}

// ---------------------------------------------------------------------------------------
// watcher
// ---------------------------------------------------------------------------------------
static void StopWatcher(AppState& st) {
    if (st.watcher) st.watcher->Stop();
    st.watcher.reset();
    st.watchPending.clear();
}

// Loads the rules Perforce itself uses: every name in P4IGNORE (';'-separated). A bare name
// (".p4ignore", "p4ignore.txt") is looked up in every folder under the client root; a path is
// loaded as one file that applies to its own folder.
static void LoadIgnoreRules(AppState& st) {
    std::string names = st.info.ignoreFile.empty() ? std::string(".p4ignore") : st.info.ignoreFile;
    size_t start = 0;
    while (start <= names.size()) {
        size_t end = names.find(';', start);
        if (end == std::string::npos) end = names.size();
        std::string name = names.substr(start, end - start);
        start = end + 1;
        while (!name.empty() && name.back() == ' ') name.pop_back();
        while (!name.empty() && name.front() == ' ') name.erase(name.begin());
        if (name.empty()) continue;
        if (name.find('/') == std::string::npos && name.find('\\') == std::string::npos) {
            st.ignore.Load(st.info.clientRoot, name);
            continue;
        }
        std::ifstream in(std::filesystem::u8path(name));
        if (!in) continue;
        std::vector<std::string> lines;
        for (std::string line; std::getline(in, line);) lines.push_back(line);
        st.ignore.AddPatterns(std::filesystem::u8path(name).parent_path().u8string(), lines);
    }
}

static void ReloadIgnoreRules(AppState& st) {
    st.ignore = P4Ignore();  // Load() only adds rules: start fresh
    LoadIgnoreRules(st);
}

static void StartWatcher(AppState& st) {
    StopWatcher(st);
    st.watcherFailed = false;
    if (st.conn != ConnState::Connected || st.info.clientRoot.empty()) return;
    ReloadIgnoreRules(st);
    st.watchRoot = st.info.clientRoot;
    st.watcher = std::make_unique<FileWatcher>();
    if (!st.watcher->Start(st.watchRoot)) {
        st.watcherFailed = true;
        st.watcher.reset();
        AddLog(st, LogLine::Kind::Warning,
               "No manual checkout: can't watch " + st.watchRoot +
                   " (file watching is only available on Windows). Use Refresh to see changes.");
        return;
    }
    AddLog(st, LogLine::Kind::Info, "No manual checkout: watching " + st.watchRoot);
}

void SetAutoCheckout(AppState& st, bool on) {
    if (on) {
        if (!st.autoCheckout) OpenModal(st, ModalKind::AutoCheckoutInfo);  // modal enables it
        return;
    }
    st.autoCheckout = false;
    StopWatcher(st);
    SaveSettings(st);
    AddLog(st, LogLine::Kind::Info, "No manual checkout: off");
}

// Called by the AutoCheckoutInfo modal when the user confirms.
void EnableAutoCheckoutConfirmed(AppState& st) {
    st.autoCheckout = true;
    SaveSettings(st);
    StartWatcher(st);
}

// Files that were changed and are now back to the depot version: `p4 revert -a` takes them out of
// Changes again. Only files GitP4 has seen with real changes (knownChanged) are considered, only
// plain edits in the default / staging changelist, and `revert -a` itself never touches a file
// whose content differs - so nothing can be lost. `only` (optional) limits it to these depot paths.
static void RevertUnchangedFiles(AppState& st, const std::set<std::string>* only = nullptr) {
    if (st.conn != ConnState::Connected || !st.backend || st.shuttingDown) return;
    if (st.committing || st.stashBusy || st.revertingUnchanged || st.knownChanged.empty()) return;
    std::vector<std::string> paths;
    for (const auto& e : st.opened) {
        if (e.action != FileAction::Edit || e.depotPath.empty()) continue;
        if (e.change != 0 && e.change != st.stagingChange) continue;  // stash / someone else's changelist
        const std::string key = NormPath(e.depotPath);
        if (!st.knownChanged.count(key)) continue;
        if (only && !only->count(key)) continue;
        paths.push_back(e.depotPath);
    }
    if (paths.empty()) return;
    st.revertingUnchanged = true;
    AppState* s = &st;
    const int ep = st.epoch;
    st.backend->RevertUnchanged(paths, Track<std::vector<std::string>>(st, [s, ep](const Result& r, std::vector<std::string> done) {
        if (s->epoch != ep) return;  // Connect() resets the flag
        s->revertingUnchanged = false;
        Check(*s, r, "Removing unchanged files");
        if (done.empty()) return;
        for (const auto& d : done) {
            s->knownChanged.erase(NormPath(d));
            AddLog(*s, LogLine::Kind::Info, "unchanged again, removed from Changes: " + d);
        }
        ShowToast(*s, Plural(done.size(), "file is", "files are") + " back to the server version - removed from Changes");
        s->diff.cache.clear();
        RequestRefresh(*s, kRefreshOpened | kRefreshReconcile);
    }));
}

static void FinishWatchBatch(AppState& st) {
    st.watchBatchInFlight = false;
}

// Step 3 of a watcher batch: `p4 edit` only the files whose content really differs.
static void AutoCheckoutEdit(AppState& st, int ep, std::vector<std::string> edits) {
    AppState* s = &st;
    st.backend->Edit(edits, 0, TrackDone(st, [s, ep, edits](const Result& er) {
        if (s->epoch != ep) return;  // Connect() already reset the batch state
        FinishWatchBatch(*s);
        if (Check(*s, er, "Auto-checkout")) {
            for (const auto& e : edits) {
                AddLog(*s, LogLine::Kind::Info, "auto-checkout: " + e);
                s->knownChanged.insert(NormPath(e));  // it differed from the depot when it was checked out
            }
            ShowToast(*s, "Checked out " + Plural(edits.size(), "file", "files") + " automatically");
        }
        RequestRefresh(*s, kRefreshOpened);
    }));
}

// A batch of watcher events: fstat -> decide -> p4 diff -se (content really changed?) -> p4 edit.
// Saving a file without changes, P4V "Get Latest", an external sync or a revert all touch files
// without changing them relative to the have revision: those must never be checked out (and
// for +l files that would take the lock).
static void ProcessWatchBatch(AppState& st) {
    if (st.watchBatchInFlight || st.watchPending.empty() || !st.backend) return;
    std::vector<std::string> batch;
    while (!st.watchPending.empty() && batch.size() < 100) {
        auto it = st.watchPending.begin();
        if (!st.ignore.IsIgnored(*it)) batch.push_back(*it);
        st.watchPending.erase(it);
    }
    if (batch.empty()) return;
    st.watchBatchInFlight = true;
    AppState* s = &st;
    const int ep = st.epoch;
    st.backend->Fstat(batch, [s, ep, batch](const Result& r, std::vector<FileEntry> entries) {
        if (s->epoch != ep) return;  // Connect() already reset the batch state
        // Paths that are not in the depot make fstat report "no such file": expected, not logged.
        // A real failure (e.g. connection lost) just means nothing gets checked out.
        if (!r.ok && entries.empty())
            AddLog(*s, LogLine::Kind::Warning, "auto-checkout: fstat failed: " + FirstLine(r.error));
        std::map<std::string, const FileEntry*> byLocal;
        for (const auto& e : entries) {
            if (!e.localPath.empty()) byLocal[NormPath(e.localPath)] = &e;
        }
        std::vector<std::string> candidates;          // local paths
        std::map<std::string, std::string> depotOf;   // NormPath(local) -> depot path
        bool wantReconcile = false;
        for (const auto& p : batch) {
            auto it = byLocal.find(NormPath(p));
            const FileEntry* fe = it == byLocal.end() ? nullptr : it->second;
            bool writable = false;
            const bool exists = s->statLocalFile && s->statLocalFile(p, writable);
            CheckoutDecision d = DecideCheckout(p, fe, exists, s->ignore);
            switch (d.kind) {
                case CheckoutDecision::Kind::AutoEdit:
                case CheckoutDecision::Kind::AutoEditLocked: {
                    // A read-only file can't have been saved by an editor: it was most likely
                    // written by p4 itself (sync/revert). Don't check it out.
                    if (exists && !writable) break;
                    candidates.push_back(p);
                    if (fe && !fe->depotPath.empty()) depotOf[NormPath(p)] = fe->depotPath;
                    break;
                }
                case CheckoutDecision::Kind::Conflict: {
                    bool dup = false;
                    for (auto& c : s->conflicts) {
                        if (c.path == p) { c.reason = d.reason; dup = true; }
                    }
                    if (!dup) s->conflicts.push_back(ConflictBanner{p, d.reason});
                    AddLog(*s, LogLine::Kind::Warning, "auto-checkout blocked: " + p + " - " + d.reason);
                    break;
                }
                case CheckoutDecision::Kind::NewFile:
                case CheckoutDecision::Kind::Deleted:
                    s->reconcilePaths.insert(p);
                    wantReconcile = true;
                    break;
                default: break;
            }
        }
        if (wantReconcile) s->reconcileDebounceAt = Now() + 1.5;
        {
            // Saved files that are already checked out: if the content is the depot version again,
            // they leave Changes.
            std::set<std::string> savedOpened;
            for (const auto& e : entries)
                if (e.opened && e.action == FileAction::Edit && !e.depotPath.empty()) savedOpened.insert(NormPath(e.depotPath));
            if (!savedOpened.empty()) RevertUnchangedFiles(*s, &savedOpened);
        }
        if (candidates.empty()) {
            FinishWatchBatch(*s);
            return;
        }
        // Read-only: which of the candidates really differ from the have revision?
        s->backend->DiffChanged(candidates, [s, ep, candidates, depotOf](const Result& r2, std::vector<FileEntry> diff) {
            if (s->epoch != ep) return;
            if (!r2.ok) {
                // Can't tell: do nothing (a missed checkout is shown under Changes anyway;
                // an unnecessary +l lock blocks teammates).
                AddLog(*s, LogLine::Kind::Warning, "auto-checkout: could not compare files (p4 diff -se): " +
                                                       FirstLine(r2.error) + " - nothing checked out");
                FinishWatchBatch(*s);
                return;
            }
            std::set<std::string> changed;
            for (const auto& e : diff) {
                if (!e.localPath.empty()) changed.insert(NormPath(e.localPath));
                if (!e.depotPath.empty()) changed.insert(NormPath(e.depotPath));
            }
            std::vector<std::string> edits, unchanged;
            for (const auto& p : candidates) {
                auto d = depotOf.find(NormPath(p));
                const std::string depot = d == depotOf.end() ? std::string() : d->second;
                if (changed.count(NormPath(p)) || (!depot.empty() && changed.count(NormPath(depot))))
                    edits.push_back(depot.empty() ? p : depot);
                else
                    unchanged.push_back(p);
            }
            if (!unchanged.empty())
                AddLog(*s, LogLine::Kind::Info, "auto-checkout: not checking out " + Plural(unchanged.size(), "file", "files") +
                                                     " whose content equals the version you have (e.g. touched by a sync)");
            if (edits.empty()) {
                FinishWatchBatch(*s);
                return;
            }
            AutoCheckoutEdit(*s, ep, edits);
        });
    });
}

// New / deleted files reported by the watcher: reconcile -n only those paths and merge the
// result into the Changes list (instead of rescanning the whole workspace on the worker).
static void ReconcileWatchedPaths(AppState& st) {
    if (st.reconcilePaths.empty() || !st.backend) return;
    std::vector<std::string> paths(st.reconcilePaths.begin(), st.reconcilePaths.end());
    st.reconcilePaths.clear();
    AppState* s = &st;
    const int ep = st.epoch;
    st.backend->ReconcilePreviewPaths(paths, [s, ep, paths](const Result& r, std::vector<FileEntry> files) {
        if (s->epoch != ep) return;
        if (!Check(*s, r, "Scanning changed files")) return;
        std::set<std::string> asked;
        for (const auto& p : paths) asked.insert(NormPath(p));
        std::set<std::string> found;
        for (const auto& f : files) {
            if (!f.localPath.empty()) found.insert(NormPath(f.localPath));
            if (!f.depotPath.empty()) found.insert(NormPath(f.depotPath));
        }
        auto& rec = s->reconcile;
        rec.erase(std::remove_if(rec.begin(), rec.end(),
                                 [&](const FileEntry& e) {
                                     return (!e.localPath.empty() && (asked.count(NormPath(e.localPath)) ||
                                                                      found.count(NormPath(e.localPath)))) ||
                                            (!e.depotPath.empty() && found.count(NormPath(e.depotPath)));
                                 }),
                  rec.end());
        for (auto& f : files) rec.push_back(std::move(f));
        s->rowsDirty = true;
    });
}

static void TickWatcher(AppState& st) {
    if (!st.autoCheckout || st.conn != ConnState::Connected) return;
    const double now = Now();
    if (!st.watcher || !st.watcher->Running()) {
        // Watcher not available: fall back to a slow periodic refresh (read-only).
        if (now - st.lastFallbackRefresh > 120.0) {
            st.lastFallbackRefresh = now;
            if (st.frame > 1) RequestRefresh(st, kRefreshOpened | kRefreshReconcile);
        }
        if (st.watcher && !st.watcher->Running() && !st.watcherFailed && now >= st.watcherRetryAt) {
            st.watcherRetryAt = now + 10.0;
            AddLog(st, LogLine::Kind::Warning, "File watcher stopped - restarting it");
            StartWatcher(st);
        }
        // events injected while the watcher is down (tests) are still processed
        if (st.writeOpsInFlight == 0 && now >= st.watchQuietUntil) ProcessWatchBatch(st);
        return;
    }
    bool rescan = false;
    for (auto& p : st.watcher->PollChanges()) {
        if (p == st.watchRoot) rescan = true;  // events were lost: rescan everything
        else st.watchPending.insert(p);
    }
    if (rescan) RequestRefresh(st, kRefreshOpened | kRefreshReconcile);
    // While our own p4 command runs (and shortly after) the events are kept, not dropped: a
    // +l file saved during a long Pull must still get its lock. They are checked once things
    // are quiet; files our command wrote are filtered out by the read-only and diff checks.
    if (st.writeOpsInFlight > 0 || now < st.watchQuietUntil) return;
    ProcessWatchBatch(st);
}


// ---------------------------------------------------------------------------------------
// connection + refresh
// ---------------------------------------------------------------------------------------
void Connect(AppState& st) {
    ++st.epoch;
    st.conn = ConnState::Connecting;
    st.connError.clear();
    st.opened.clear();
    st.reconcile.clear();
    st.pending.clear();
    st.incoming.clear();
    st.openedLoaded = st.reconcileLoaded = st.incomingLoaded = false;
    st.refreshWanted = st.refreshInFlight = 0;
    st.stagingChange = 0;
    st.rememberedStaging = 0;
    st.stashChange = 0;
    st.stashShelved.clear();
    st.stashShelfKnown = false;
    st.stashAppliedChange = 0;
    // Everything an old-epoch callback would have cleared (those callbacks bail out on the
    // epoch check, so without this auto-checkout / staging would stay blocked forever).
    st.watchBatchInFlight = false;
    st.watchPending.clear();
    st.reconcilePaths.clear();
    st.reconcileDebounceAt = -1.0;
    st.creatingStaging = false;
    st.stagingWaiters.clear();
    st.stashBusy = false;
    st.revertingUnchanged = false;
    st.knownChanged.clear();
    st.pullPreparing = false;
    st.pullOverlapLocal.clear();
    st.pullBlockedReason.clear();
    st.allWriteKnown = false;
    st.workspaces.clear();
    st.workspacesLoading = st.workspacesLoaded = false;
    st.workspacesError.clear();
    st.history.clear();
    st.historyLoaded = st.historyLoading = st.historyRequested = false;
    st.rowsDirty = true;
    AppState* s = &st;
    const int ep = st.epoch;
    st.backend->SetConnectionOverride(Trim(st.p4Port), Trim(st.p4Client));
    st.backend->Connect([s, ep](const Result& r, ConnectionInfo info) {
        if (s->epoch != ep) return;
        if (!r.ok) {
            s->conn = ConnState::Failed;
            s->info = info;  // what we did learn (server, user, workspace valid?) drives the setup card
            s->connError = r.error.empty() ? "Could not connect to the Perforce server." : r.error;
            AddLog(*s, LogLine::Kind::Error, "Connect failed: " + s->connError);
            return;
        }
        s->info = info;
        if (!info.loggedIn) {
            s->conn = ConnState::Failed;
            s->connError = "You are not logged in to " + info.serverAddress +
                           (info.user.empty() ? std::string() : " as " + info.user) +
                           ".\nLog in with P4V or run `p4 login` in a terminal, then click Retry.";
            AddLog(*s, LogLine::Kind::Error, "Not logged in");
            return;
        }
        s->conn = ConnState::Connected;
        for (const auto& w : r.warnings) AddLog(*s, LogLine::Kind::Warning, w);
        AddLog(*s, LogLine::Kind::Info,
               "Connected to " + info.serverAddress + " as " + info.user + "@" + info.client + " (root " +
                   info.clientRoot + ")" + (info.clientOptions.empty() ? std::string() : ", options: " + info.clientOptions));
        s->allWriteKnown = !info.clientOptions.empty();
        s->allWrite = HasClientOption(info.clientOptions, "allwrite");
        {
            auto ws = s->workspaceSettings.find(WorkspaceKey(*s));
            if (ws != s->workspaceSettings.end()) {
                auto it = ws->second.find("stagingChange");
                if (it != ws->second.end()) s->rememberedStaging = std::atoi(it->second.c_str());
            }
        }
        RequestRefresh(*s, kRefreshAll);
        if (s->autoCheckout) StartWatcher(*s);
    });
}

static void UpdateStashDerived(AppState& st) {
    st.stashAppliedChange = (st.stashChange > 0 && st.stashShelfKnown && st.stashShelved.empty()) ? st.stashChange : 0;
}

// Read-only: what is shelved in the stash changelist (the shelf is the stash).
static void RefreshStashShelf(AppState& st) {
    if (st.stashChange <= 0) {
        st.stashShelved.clear();
        st.stashShelfKnown = true;
        UpdateStashDerived(st);
        return;
    }
    AppState* s = &st;
    const int ep = st.epoch;
    const int cl = st.stashChange;
    st.backend->DescribeShelved(cl, [s, ep, cl](const Result& r, ChangeDetail d) {
        if (s->epoch != ep || s->stashChange != cl) return;
        if (!Check(*s, r, "Reading the stash")) return;
        s->stashShelved = std::move(d.files);
        s->stashShelfKnown = true;
        UpdateStashDerived(*s);
    });
}

static void FindSpecialChanges(AppState& st) {
    int staging = 0, stash = 0;
    bool rememberedPending = false;
    for (const auto& c : st.pending) {
        if (!c.client.empty() && !st.info.client.empty() && c.client != st.info.client) continue;
        std::string d = Trim(c.description);
        if (d.rfind(kStagingPrefix, 0) == 0) staging = std::max(staging, c.number);
        if (d.rfind(kStashPrefix, 0) == 0) stash = std::max(stash, c.number);
        if (st.rememberedStaging > 0 && c.number == st.rememberedStaging && d.rfind(kStashPrefix, 0) != 0)
            rememberedPending = true;
    }
    // The remembered staging changelist wins even if its description was changed (e.g. a
    // failed submit whose description could not be restored).
    if (rememberedPending) staging = st.rememberedStaging;
    if (!st.creatingStaging) {
        st.stagingChange = staging;
        if (staging > 0) RememberStaging(st, staging);
    }
    if (st.stashChange != stash) {
        st.stashChange = stash;
        st.stashShelved.clear();
        st.stashShelfKnown = false;
    }
    RefreshStashShelf(st);
}

static void StartRefreshes(AppState& st) {
    if (st.conn != ConnState::Connected) return;
    AppState* s = &st;
    const int ep = st.epoch;
    const int start = st.refreshWanted & ~st.refreshInFlight;
    if (start & kRefreshOpened) {
        st.refreshWanted &= ~kRefreshOpened;
        st.refreshInFlight |= kRefreshOpened;
        st.backend->GetPendingChanges([s, ep](const Result& r, std::vector<Changelist> cls) {
            if (s->epoch != ep) return;
            if (Check(*s, r, "Listing pending changelists")) {
                s->pending = std::move(cls);
                FindSpecialChanges(*s);
            }
        });
        st.backend->GetOpened([s, ep](const Result& r, std::vector<FileEntry> files) {
            if (s->epoch != ep) return;
            s->refreshInFlight &= ~kRefreshOpened;
            if (Check(*s, r, "Listing opened files")) {
                s->opened = std::move(files);
                s->openedLoaded = true;
                s->rowsDirty = true;
                RevertUnchangedFiles(*s);
                std::vector<std::string> adds;
                for (const auto& e : s->opened)
                    if (e.action == FileAction::Add && !e.localPath.empty())
                        adds.push_back(e.localPath);
                if (adds.empty()) {
                    s->ignoredAdds.clear();
                } else {
                    s->backend->CheckIgnored(adds, [s, ep](const Result& r2, std::vector<std::string> ign) {
                        if (s->epoch != ep || !r2.ok) return;
                        s->ignoredAdds.clear();
                        for (const auto& p : ign) s->ignoredAdds.insert(NormPath(p));
                        s->rowsDirty = true;
                    });
                }
            }
            StartRefreshes(*s);
        });
    }
    if (start & kRefreshReconcile) {
        st.refreshWanted &= ~kRefreshReconcile;
        st.refreshInFlight |= kRefreshReconcile;
        st.backend->ReconcilePreview([s, ep](const Result& r, std::vector<FileEntry> files) {
            if (s->epoch != ep) return;
            s->refreshInFlight &= ~kRefreshReconcile;
            if (Check(*s, r, "Scanning workspace for changes")) {
                s->reconcile = std::move(files);
                s->reconcileLoaded = true;
                s->rowsDirty = true;
            }
            StartRefreshes(*s);
        });
    }
    if (start & kRefreshSync) {
        st.refreshWanted &= ~kRefreshSync;
        st.refreshInFlight |= kRefreshSync;
        st.lastSyncPreview = Now();
        st.backend->SyncPreview([s, ep](const Result& r, std::vector<SyncEntry> entries) {
            if (s->epoch != ep) return;
            s->refreshInFlight &= ~kRefreshSync;
            if (Check(*s, r, "Checking for incoming changes")) {
                s->incoming = std::move(entries);
                s->incomingLoaded = true;
                // Remember where the workspace really is, so a restart still knows it is at an
                // older change (history fades the newer ones).
                if (s->incoming.empty()) {
                    s->workspaceAt = 0;
                } else {
                    s->backend->GetHaveChange([s, ep](const Result& hr, int have) {
                        if (s->epoch != ep || !hr.ok || have <= 0) return;
                        s->backend->GetSubmittedChanges(1, [s, ep, have](const Result& hr2, std::vector<Changelist> head) {
                            if (s->epoch != ep || !hr2.ok || head.empty()) return;
                            s->workspaceAt = head.front().number > have ? have : 0;
                        });
                    });
                }
            }
            StartRefreshes(*s);
        });
    }
}

void LoadWorkspaces(AppState& st) {
    if (st.workspacesLoading || st.workspacesLoaded) return;
    st.workspacesLoading = true;
    st.workspacesError.clear();
    AppState* s = &st;
    const int ep = st.epoch;
    st.backend->ListWorkspaces([s, ep](const Result& r, std::vector<WorkspaceInfo> list) {
        if (s->epoch != ep) return;
        s->workspacesLoading = false;
        s->workspacesLoaded = true;
        s->workspaces = std::move(list);
        if (!r.ok) s->workspacesError = FirstLine(r.error);
    });
}

void RequestRefresh(AppState& st, int flags) {
    if (st.shuttingDown) return;
    st.refreshWanted |= flags;
    StartRefreshes(st);
}

void RebuildRows(AppState& st) {
    st.rowsDirty = false;
    st.rows.clear();
    std::set<std::string> openedKeys;
    for (const auto& e : st.opened) {
        if (!e.depotPath.empty()) openedKeys.insert(NormPath(e.depotPath));
        if (!e.localPath.empty()) openedKeys.insert(NormPath(e.localPath));
        UiFile f;
        f.e = e;
        f.key = FileKey(e);
        f.name = FileName(e.depotPath.empty() ? e.localPath : e.depotPath);
        f.dir = DisplayDir(st, e);
        if (st.stagingChange != 0 && e.change == st.stagingChange) f.group = UiFile::Group::Staged;
        else if (e.change == 0) f.group = UiFile::Group::Changes;
        else f.group = UiFile::Group::Other;
        // Only plain adds: "unmark" of a move/add would undo a rename (see DoDiscard).
        f.ignoredAdd = e.action == FileAction::Add && !e.localPath.empty() &&
                       st.ignoredAdds.count(NormPath(e.localPath)) > 0;
        st.rows.push_back(std::move(f));
    }
    for (const auto& e : st.reconcile)
        if (e.action == FileAction::Edit && !e.depotPath.empty()) st.knownChanged.insert(NormPath(e.depotPath));
    for (const auto& e : st.reconcile) {
        if ((!e.depotPath.empty() && openedKeys.count(NormPath(e.depotPath))) ||
            (!e.localPath.empty() && openedKeys.count(NormPath(e.localPath))))
            continue;
        UiFile f;
        f.e = e;
        f.e.opened = false;
        f.key = FileKey(e);
        f.name = FileName(e.localPath.empty() ? e.depotPath : e.localPath);
        f.dir = DisplayDir(st, e);
        f.group = UiFile::Group::Changes;
        f.notOpened = true;
        st.rows.push_back(std::move(f));
    }
    std::stable_sort(st.rows.begin(), st.rows.end(), [](const UiFile& a, const UiFile& b) {
        if (a.group != b.group) return a.group < b.group;
        if (a.e.change != b.e.change) return a.e.change < b.e.change;
        if (a.dir != b.dir) return a.dir < b.dir;
        return a.name < b.name;
    });
    // drop selection of rows that no longer exist
    std::set<std::string> keys;
    for (const auto& r : st.rows) keys.insert(r.key);
    for (auto it = st.selected.begin(); it != st.selected.end();) {
        if (!keys.count(*it)) it = st.selected.erase(it);
        else ++it;
    }
    // keep the diff target's entry fresh (action may have changed)
    if (st.diff.target.kind == DiffTarget::Kind::Workspace) {
        const UiFile* row = FindRow(st, st.focusKey);
        if (!row) {
            // the file was committed / reverted: nothing to show any more
            st.diff.target = DiffTarget{};
            st.diff.doc.reset();
            st.focusKey.clear();
        } else {
            if (row->e.action != st.diff.target.file.action || row->notOpened != st.diff.target.notOpened ||
                row->e.haveRev != st.diff.target.file.haveRev) {
                DiffTarget t;
                t.kind = DiffTarget::Kind::Workspace;
                t.file = row->e;
                t.notOpened = row->notOpened;
                SetDiffTarget(st, t);
            } else {
                st.diff.target.file = row->e;
            }
        }
    }
}

const UiFile* FindRow(const AppState& st, const std::string& key) {
    for (const auto& r : st.rows)
        if (r.key == key) return &r;
    return nullptr;
}

std::vector<std::string> StagedKeys(const AppState& st) {
    std::vector<std::string> k;
    for (const auto& r : st.rows)
        if (r.group == UiFile::Group::Staged) k.push_back(r.key);
    return k;
}

bool CanDiscard(const UiFile& row) {
    if (row.notOpened) return !row.e.localPath.empty() || !row.e.depotPath.empty();
    return row.e.opened;
}

DiscardKind DiscardKindOf(const UiFile& row) {
    if (row.notOpened)
        return (row.e.action == FileAction::Add || row.e.action == FileAction::MoveAdd) ? DiscardKind::DeleteNew
                                                                                       : DiscardKind::Restore;
    return IsAddAction(row.e.action) ? DiscardKind::Unmark : DiscardKind::Revert;
}

void SelectWorkspaceFile(AppState& st, const std::string& key) {
    st.focusKey = key;
    const UiFile* row = FindRow(st, key);
    if (!row) return;
    DiffTarget t;
    t.kind = DiffTarget::Kind::Workspace;
    t.file = row->e;
    t.notOpened = row->notOpened;
    SetDiffTarget(st, t);
}

// ---------------------------------------------------------------------------------------
// history (read-only)
// ---------------------------------------------------------------------------------------
void LoadHistory(AppState& st) {
    if (st.conn != ConnState::Connected || st.historyLoading) return;
    st.historyLoading = true;
    st.historyRequested = true;
    AppState* s = &st;
    const int ep = st.epoch;
    st.backend->GetSubmittedChanges(st.historyMax, [s, ep](const Result& r, std::vector<Changelist> cls) {
        if (s->epoch != ep) return;
        s->historyLoading = false;
        if (Check(*s, r, "Loading history")) {
            s->history = std::move(cls);
            s->historyLoaded = true;
        }
    });
}

void SelectHistoryChange(AppState& st, int change) {
    if (st.selectedChange == change && (st.detailLoading || st.detail.change.number == change)) return;
    st.selectedChange = change;
    st.detail = ChangeDetail{};
    st.detailLoading = true;
    st.selectedHistoryFile = -1;
    AppState* s = &st;
    const int ep = st.epoch;
    st.backend->Describe(change, [s, ep, change](const Result& r, ChangeDetail d) {
        if (s->epoch != ep || s->selectedChange != change) return;
        s->detailLoading = false;
        if (!Check(*s, r, "Describing change " + std::to_string(change))) return;
        s->detail = std::move(d);
        if (!s->detail.files.empty()) SelectHistoryFile(*s, 0);
    });
}

void SelectHistoryFile(AppState& st, int index) {
    if (index < 0 || index >= static_cast<int>(st.detail.files.size())) return;
    st.selectedHistoryFile = index;
    const DescribedFile& f = st.detail.files[static_cast<size_t>(index)];
    DiffTarget t;
    t.kind = DiffTarget::Kind::History;
    t.depotPath = f.depotPath;
    t.rev = f.rev;
    t.action = f.action;
    t.fileType = f.fileType;
    SetDiffTarget(st, t);
}

// ---------------------------------------------------------------------------------------
// writes: staging
// ---------------------------------------------------------------------------------------
// Writes that change what is staged / opened must not interleave with a commit (the commit
// verifies the changelist contents) or with a stash/unstash sequence.
static bool BlockedByRunningSequence(AppState& st, const char* what) {
    if (st.committing) {
        ShowToast(st, std::string(what) + ": wait until the commit has finished.", true);
        return true;
    }
    if (st.stashBusy) {
        ShowToast(st, std::string(what) + ": wait until the stash / unstash has finished.", true);
        return true;
    }
    return false;
}

static void EnsureStaging(AppState& st, std::function<void(int)> then) {
    if (st.stagingChange > 0) {
        then(st.stagingChange);
        return;
    }
    st.stagingWaiters.push_back(std::move(then));
    if (st.creatingStaging) return;
    st.creatingStaging = true;
    AppState* s = &st;
    const int ep = st.epoch;
    st.backend->CreateChange(kStagingDesc, Track<int>(st, [s, ep](const Result& r, int number) {
        if (s->epoch != ep) return;  // reconnected: the next refresh finds the CL by its description
        s->creatingStaging = false;
        int cl = 0;
        if (Check(*s, r, "Creating the staging changelist") && number > 0) {
            cl = number;
            s->stagingChange = number;
            RememberStaging(*s, number);
            AddLog(*s, LogLine::Kind::Info, "Staging changelist is " + std::to_string(number));
        }
        auto waiters = std::move(s->stagingWaiters);
        s->stagingWaiters.clear();
        for (auto& w : waiters) w(cl);
        s->rowsDirty = true;
    }));
}

static void StageImpl(AppState& st, const std::vector<std::string>& keys, bool deletesConfirmed) {
    if (st.conn != ConnState::Connected) return;
    if (BlockedByRunningSequence(st, "Stage")) return;
    std::vector<std::string> reopen, reconcile;
    size_t deletes = 0;
    for (const auto& k : keys) {
        const UiFile* r = FindRow(st, k);
        if (!r || r->group == UiFile::Group::Staged) continue;
        if (r->notOpened) {
            reconcile.push_back(r->e.localPath.empty() ? r->e.depotPath : r->e.localPath);
            if (r->e.action == FileAction::Delete) ++deletes;
        } else {
            reopen.push_back(r->e.depotPath.empty() ? r->e.localPath : r->e.depotPath);
        }
    }
    if (reopen.empty() && reconcile.empty()) return;
    // Staging several files at once that include files deleted on disk opens them for delete:
    // committing that deletes them from the depot for everyone. Ask first.
    if (deletes > 0 && keys.size() > 1 && !deletesConfirmed) {
        st.modalKeys = keys;
        OpenModal(st, ModalKind::StageDeletes);
        return;
    }
    AppState* s = &st;
    EnsureStaging(st, [s, reopen, reconcile](int cl) {
        if (cl <= 0) return;
        if (!reopen.empty())
            s->backend->Reopen(reopen, cl, TrackDone(*s, [s](const Result& r) { Check(*s, r, "Stage"); }));
        if (!reconcile.empty())
            s->backend->Reconcile(reconcile, cl, TrackDone(*s, [s](const Result& r) { Check(*s, r, "Stage (check out)"); }));
        RequestRefresh(*s, kRefreshOpened);
    });
}

void Stage(AppState& st, const std::vector<std::string>& keys) { StageImpl(st, keys, false); }

void StageConfirmed(AppState& st) {
    std::vector<std::string> keys = std::move(st.modalKeys);
    st.modalKeys.clear();
    StageImpl(st, keys, true);
}

size_t CountStageDeletes(const AppState& st, const std::vector<std::string>& keys) {
    size_t n = 0;
    for (const auto& k : keys) {
        const UiFile* r = FindRow(st, k);
        if (r && r->notOpened && r->group != UiFile::Group::Staged && r->e.action == FileAction::Delete) ++n;
    }
    return n;
}

void Unstage(AppState& st, const std::vector<std::string>& keys) {
    if (st.conn != ConnState::Connected) return;
    if (BlockedByRunningSequence(st, "Unstage")) return;
    std::vector<std::string> paths;
    for (const auto& k : keys) {
        const UiFile* r = FindRow(st, k);
        if (!r || r->group != UiFile::Group::Staged) continue;
        paths.push_back(r->e.depotPath.empty() ? r->e.localPath : r->e.depotPath);
    }
    if (paths.empty()) return;
    AppState* s = &st;
    st.backend->Reopen(paths, 0, TrackDone(st, [s](const Result& r) { Check(*s, r, "Unstage"); }));
    RequestRefresh(st, kRefreshOpened);
}

// ---------------------------------------------------------------------------------------
// writes: discard
// ---------------------------------------------------------------------------------------
void RequestDiscard(AppState& st, const std::vector<std::string>& keys) {
    st.modalKeys.clear();
    for (const auto& k : keys) {
        const UiFile* r = FindRow(st, k);
        if (r && CanDiscard(*r)) st.modalKeys.push_back(k);
    }
    if (st.modalKeys.empty()) {
        ShowToast(st, "Nothing to discard.", true);
        return;
    }
    OpenModal(st, ModalKind::Discard);
}

// Only a plain add can be "unmarked" while keeping the file. A move/add is half of a rename:
// reverting it moves the file back (the file at the new name is removed) - that's a discard.
bool IsAddAction(FileAction a) { return a == FileAction::Add; }

void RequestUnmarkIgnoredAdds(AppState& st) {
    std::vector<std::string> keys;
    for (const auto& r : st.rows)
        if (r.ignoredAdd && CanDiscard(r) && IsAddAction(r.e.action)) keys.push_back(r.key);
    if (!keys.empty()) RequestDiscard(st, keys);
}

// Moves a new (untracked) file to the Recycle Bin; elsewhere it is deleted. Refuses anything that
// isn't a plain file inside the workspace root.
static bool TrashLocalFile(const std::string& rootUtf8, const std::string& pathUtf8, std::string& err) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const std::string root = NormPath(rootUtf8);
    const std::string p = NormPath(pathUtf8);
    if (root.empty() || p.size() <= root.size() || p.compare(0, root.size(), root) != 0 || p[root.size()] != '/') {
        err = pathUtf8 + " is outside the workspace";
        return false;
    }
    const fs::path path = fs::u8path(pathUtf8);
    if (!fs::exists(path, ec)) return true;  // already gone
    if (!fs::is_regular_file(path, ec)) {
        err = pathUtf8 + " is not a plain file";
        return false;
    }
#ifdef _WIN32
    std::wstring w = path.wstring();
    w.push_back(L'\0');  // SHFileOperation wants a double-null terminated list
    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_DELETE;
    op.pFrom = w.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;
    if (SHFileOperationW(&op) != 0 || op.fAnyOperationsAborted) {
        err = "couldn't move " + pathUtf8 + " to the Recycle Bin";
        return false;
    }
    return true;
#else
    if (!fs::remove(path, ec) || ec) {
        err = "couldn't delete " + pathUtf8;
        return false;
    }
    return true;
#endif
}

void DoDiscard(AppState& st) {
    if (BlockedByRunningSequence(st, "Discard")) {
        st.modalKeys.clear();
        return;
    }
    std::vector<std::string> adds, others, restores, newFiles;
    for (const auto& k : st.modalKeys) {
        const UiFile* r = FindRow(st, k);
        if (!r || !CanDiscard(*r)) continue;
        const std::string path = r->e.depotPath.empty() ? r->e.localPath : r->e.depotPath;
        switch (DiscardKindOf(*r)) {
            case DiscardKind::Unmark: adds.push_back(path); break;
            case DiscardKind::Revert: others.push_back(path); break;
            case DiscardKind::Restore: restores.push_back(r->e.localPath.empty() ? r->e.depotPath : r->e.localPath); break;
            case DiscardKind::DeleteNew:
                if (!r->e.localPath.empty()) newFiles.push_back(r->e.localPath);
                break;
        }
    }
    st.modalKeys.clear();
    AppState* s = &st;
    auto finish = [s]() {
        s->diff.cache.clear();
        s->diff.cacheKey.clear();
        RequestRefresh(*s, kRefreshOpened | kRefreshReconcile);
    };
    if (!newFiles.empty()) {
        // New files Perforce has never seen: nothing to restore, so they go to the Recycle Bin.
        size_t done = 0;
        std::string firstErr;
        for (const auto& p : newFiles) {
            std::string err;
            if (TrashLocalFile(st.info.clientRoot, p, err)) ++done;
            else if (firstErr.empty()) firstErr = err;
        }
        st.watchQuietUntil = Now() + 3.0;
        AddLog(st, LogLine::Kind::Info,
               "Removed " + Plural(done, "new file", "new files") + " from the workspace (Recycle Bin)");
        if (!firstErr.empty()) ShowToast(st, "Discard: " + firstErr, true);
        else ShowToast(st, "Removed " + Plural(done, "new file", "new files") + (done ? " (in the Recycle Bin)" : ""));
        finish();
    }
    if (!restores.empty()) {
        // Not checked out: p4 sync -f <file>#have puts the file back to the version you pulled.
        const size_t n = restores.size();
        st.backend->RestoreHave(restores,
                                Track<std::vector<std::string>>(st, [s, n, finish](const Result& r, std::vector<std::string> done) {
                                    if (Check(*s, r, "Discard") || !done.empty())
                                        ShowToast(*s, "Discarded changes to " +
                                                          (done.size() >= n ? Plural(n, "file", "files")
                                                                            : std::to_string(done.size()) + " of " +
                                                                                  Plural(n, "file", "files")),
                                                  done.size() < n);
                                    finish();
                                }));
    }
    if (!adds.empty()) {
        // revert -k: only the "opened for add" state goes away, the files stay exactly as they are.
        const size_t n = adds.size();
        st.backend->Revert(adds, 0, true,
                           Track<std::vector<std::string>>(st, [s, n, finish](const Result& r, std::vector<std::string> done) {
                               if (Check(*s, r, "Unmark for add") || !done.empty())
                                   ShowToast(*s, "Unmarked " + (done.size() == n ? Plural(n, "file", "files")
                                                                                : std::to_string(done.size()) + " of " +
                                                                                      Plural(n, "file", "files")) +
                                                     " for add (still on disk)",
                                             done.size() != n);
                               finish();
                           }));
    }
    if (!others.empty()) {
        const size_t n = others.size();
        st.backend->Revert(others, 0, false,
                           Track<std::vector<std::string>>(st, [s, n, finish](const Result& r, std::vector<std::string> done) {
                               if (Check(*s, r, "Discard") || !done.empty())
                                   ShowToast(*s, "Discarded changes to " +
                                                     (done.size() >= n ? Plural(n, "file", "files")
                                                                       : std::to_string(done.size()) + " of " +
                                                                             Plural(n, "file", "files")),
                                             done.size() < n);
                               finish();
                           }));
    }
}

// ---------------------------------------------------------------------------------------
// .p4ignore
// ---------------------------------------------------------------------------------------
static bool IsNewFileRow(const UiFile& r) {
    return r.e.action == FileAction::Add || r.e.action == FileAction::MoveAdd;
}

// Workspace-relative path with '/' separators; empty if the file isn't under the client root.
static std::string RelToRoot(const AppState& st, const std::string& localPath) {
    namespace fs = std::filesystem;
    if (st.info.clientRoot.empty() || localPath.empty()) return std::string();
    const std::string root = NormPath(st.info.clientRoot);
    const std::string p = NormPath(localPath);
    if (p.size() <= root.size() + 1 || p.compare(0, root.size(), root) != 0 || p[root.size()] != '/') return std::string();
    std::string rel = localPath.substr(root.size());  // same length as the normalised prefix
    for (char& c : rel)
        if (c == '\\') c = '/';
    while (!rel.empty() && rel.front() == '/') rel.erase(rel.begin());
    return rel;
}

static std::string PatternFor(const AppState& st, const UiFile& r, IgnoreScope scope) {
    const std::string rel = RelToRoot(st, r.e.localPath);
    if (rel.empty()) return std::string();
    switch (scope) {
        case IgnoreScope::File: return "/" + rel;
        case IgnoreScope::Extension: {
            const size_t slash = rel.rfind('/');
            const std::string name = slash == std::string::npos ? rel : rel.substr(slash + 1);
            const size_t dot = name.rfind('.');
            if (dot == std::string::npos || dot + 1 >= name.size()) return std::string();
            return "*" + name.substr(dot);
        }
        case IgnoreScope::Folder: {
            const size_t slash = rel.rfind('/');
            if (slash == std::string::npos) return std::string();  // the workspace root itself
            return "/" + rel.substr(0, slash) + "/";
        }
    }
    return std::string();
}

bool CanIgnore(const UiFile& row, IgnoreScope scope) {
    if (!IsNewFileRow(row) || row.e.localPath.empty()) return false;
    if (scope == IgnoreScope::File) return true;
    // Extension / folder need a name part we can build a pattern from.
    const std::string& p = row.e.localPath;
    const size_t slash = p.find_last_of("/\\");
    const std::string name = slash == std::string::npos ? p : p.substr(slash + 1);
    if (scope == IgnoreScope::Extension) {
        const size_t dot = name.rfind('.');
        return dot != std::string::npos && dot + 1 < name.size();
    }
    return slash != std::string::npos;
}

void AddToIgnore(AppState& st, const std::vector<std::string>& keys, IgnoreScope scope) {
    namespace fs = std::filesystem;
    if (st.conn != ConnState::Connected || st.info.clientRoot.empty()) return;
    std::vector<std::string> patterns;
    for (const auto& k : keys) {
        const UiFile* r = FindRow(st, k);
        if (!r || !CanIgnore(*r, scope)) continue;
        const std::string pat = PatternFor(st, *r, scope);
        if (pat.empty() || std::find(patterns.begin(), patterns.end(), pat) != patterns.end()) continue;
        patterns.push_back(pat);
    }
    if (patterns.empty()) {
        ShowToast(st, "Nothing to ignore: only new files (not yet in Perforce) can go in .p4ignore.", true);
        return;
    }
    // The first plain name in P4IGNORE (".p4ignore" if it isn't set), at the workspace root.
    std::string fileName = ".p4ignore";
    {
        std::string names = st.info.ignoreFile;
        size_t start = 0;
        while (start <= names.size()) {
            size_t end = names.find(';', start);
            if (end == std::string::npos) end = names.size();
            std::string n = Trim(names.substr(start, end - start));
            start = end + 1;
            if (!n.empty() && n.find('/') == std::string::npos && n.find('\\') == std::string::npos) {
                fileName = n;
                break;
            }
        }
    }
    const fs::path path = fs::u8path(st.info.clientRoot) / fs::u8path(fileName);
    std::string existing;
    {
        std::ifstream in(path, std::ios::binary);
        if (in) existing.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    std::set<std::string> have;
    {
        std::istringstream ss(existing);
        for (std::string line; std::getline(ss, line);) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            have.insert(line);
        }
    }
    std::string add;
    size_t added = 0;
    for (const auto& p : patterns) {
        if (have.count(p)) continue;
        add += p + "\n";
        ++added;
    }
    if (added == 0) {
        ShowToast(st, "Already in " + fileName + ".");
        return;
    }
    if (!existing.empty() && existing.back() != '\n') add.insert(add.begin(), '\n');
    {
        std::ofstream out(path, std::ios::binary | std::ios::app);
        if (!out) {
            ShowToast(st, "Couldn't write " + fileName + " in " + st.info.clientRoot, true);
            return;
        }
        out << add;
        out.flush();
        if (!out) {
            ShowToast(st, "Couldn't write " + fileName + " in " + st.info.clientRoot, true);
            return;
        }
    }
    std::string joined;
    for (const auto& pat : patterns) joined += (joined.empty() ? "" : ", ") + pat;
    AddLog(st, LogLine::Kind::Info, "Added to " + fileName + ": " + joined);
    ReloadIgnoreRules(st);
    std::string msg = "Added " + Plural(added, "pattern", "patterns") + " to " + fileName;
    if (st.info.ignoreFile.empty() || st.info.ignoreFile.find(fileName) == std::string::npos)
        msg += " (Perforce only reads it if P4IGNORE=" + fileName + ")";
    ShowToast(st, msg);
    RequestRefresh(st, kRefreshOpened | kRefreshReconcile);
}

// ---------------------------------------------------------------------------------------
// writes: commit
// ---------------------------------------------------------------------------------------
void RequestCommit(AppState& st) {
    if (st.committing || st.stashBusy || st.stagingChange <= 0 || StagedKeys(st).empty() || Trim(st.summary).empty())
        return;
    OpenModal(st, ModalKind::Commit);
}

void DoCommit(AppState& st) {
    if (st.committing || st.stashBusy || st.stagingChange <= 0) return;
    std::string msg = Trim(st.summary);
    if (msg.empty()) return;
    // Exactly the files the confirmation showed; the backend aborts if the changelist on the
    // server holds anything else (e.g. a Stage that was still queued).
    std::vector<std::string> expected;
    for (const auto& r : st.rows) {
        if (r.group != UiFile::Group::Staged) continue;
        if (r.e.depotPath.empty()) {
            ShowToast(st, "Commit: " + r.name + " has no depot path yet - refresh and try again.", true);
            return;
        }
        expected.push_back(r.e.depotPath);
    }
    if (expected.empty()) return;
    st.committing = true;
    AppState* s = &st;
    const int cl = st.stagingChange;
    st.backend->Submit(cl, msg, expected, Track<int>(st, [s, cl](const Result& r, int submitted) {
        s->committing = false;
        if (Check(*s, r, "Commit")) {
            ShowToast(*s, "Committed change " + std::to_string(submitted > 0 ? submitted : cl));
            s->summary.clear();
            if (s->stagingChange == cl) s->stagingChange = 0;  // a new one is created on next stage
            if (s->rememberedStaging == cl) RememberStaging(*s, 0);
            s->selected.clear();
            s->diff.cache.clear();
            if (s->historyRequested) LoadHistory(*s);
        }
        RequestRefresh(*s, kRefreshAll);
    }));
}

// ---------------------------------------------------------------------------------------
// writes: pull
// ---------------------------------------------------------------------------------------
// Always previews first (sync -n + reconcile -n, read-only) so the modal shows what will
// really happen, then asks. Nothing is synced without the confirmation.
void RequestPull(AppState& st) {
    if (st.conn != ConnState::Connected || st.pullPreparing) return;
    // A sync in the middle of a commit or a stash/unstash sequence would change the files those
    // steps are verifying / reverting.
    if (BlockedByRunningSequence(st, "Pull")) return;
    st.pullPreparing = true;
    st.pullOverlapLocal.clear();
    st.pullBlockedReason.clear();
    AppState* s = &st;
    const int ep = st.epoch;
    st.backend->SyncPreview([s, ep](const Result& r, std::vector<SyncEntry> entries) {
        if (s->epoch != ep) return;
        if (!Check(*s, r, "Pull (checking for incoming changes)")) {
            s->pullPreparing = false;
            s->incomingLoaded = false;
            return;
        }
        s->incoming = std::move(entries);
        s->incomingLoaded = true;
        s->lastSyncPreview = Now();
        s->backend->ReconcilePreview([s, ep](const Result& r2, std::vector<FileEntry> files) {
            if (s->epoch != ep) return;
            s->pullPreparing = false;
            if (!Check(*s, r2, "Pull (scanning your workspace)")) return;  // refuse: can't tell what's at risk
            s->reconcile = std::move(files);
            s->reconcileLoaded = true;
            s->rowsDirty = true;
            if (s->incoming.empty()) {
                s->workspaceAt = 0;
                ShowToast(*s, "Already up to date");
                return;
            }
            std::set<std::string> localOnly;
            for (const auto& e : s->reconcile) {
                if (!e.depotPath.empty()) localOnly.insert(NormPath(e.depotPath));
                if (!e.localPath.empty()) localOnly.insert(NormPath(e.localPath));
            }
            for (const auto& in : s->incoming)
                if (localOnly.count(NormPath(in.depotPath)) || (!in.localPath.empty() && localOnly.count(NormPath(in.localPath))))
                    s->pullOverlapLocal.push_back(in.depotPath);
            // With "clobber" (or options unknown) p4 sync overwrites writable files that aren't
            // checked out: the local changes to these files would be lost.
            const bool clobber = s->info.clientOptions.empty() || HasClientOption(s->info.clientOptions, "clobber");
            if (clobber && !s->pullOverlapLocal.empty())
                s->pullBlockedReason = s->info.clientOptions.empty()
                                           ? "Git4V couldn't read your workspace options, so it has to assume Pull "
                                             "would overwrite the files below (\"clobber\")."
                                           : "Your workspace has the \"clobber\" option: Pull would overwrite the files "
                                             "below and your changes to them would be lost.";
            OpenModal(*s, ModalKind::Pull);
        });
    });
}

void DoPull(AppState& st) {
    if (st.conn != ConnState::Connected || !st.incomingLoaded || st.pullPreparing) return;
    if (BlockedByRunningSequence(st, "Pull")) return;
    if (!st.pullBlockedReason.empty()) {
        ShowToast(st, "Pull blocked: stage (check out) your changed files first.", true);
        return;
    }
    AppState* s = &st;
    st.backend->Sync(Track<std::vector<SyncEntry>>(st, [s](const Result& r, std::vector<SyncEntry> synced) {
        if (Check(*s, r, "Pull")) {
            const bool wasBack = s->workspaceAt > 0;
            s->workspaceAt = 0;
            if (wasBack && s->allWrite && !s->info.clientRoot.empty() && !s->writableJob) {
                auto job = std::make_shared<WritableJob>();
                s->writableJob = job;
                auto fn = s->makeWritable;
                const std::string root = s->info.clientRoot;
                std::thread([job, fn, root]() {
                    job->changed = fn ? fn(root) : 0;
                    job->done = true;
                }).detach();
            }
            ShowToast(*s, synced.empty() ? std::string("Already up to date")
                                         : "Pulled " + Plural(synced.size(), "file", "files"));
            s->diff.cache.clear();
            if (s->historyRequested) LoadHistory(*s);
        }
        RequestRefresh(*s, kRefreshAll);
    }));
}

// Go back to how the project was at a submitted change (p4 sync @change). Same safety as Pull:
// preview first; opened files are never touched by sync; with "clobber" files you changed
// without checking them out would be overwritten, so that is refused.
void RequestGoBack(AppState& st, int change) {
    if (st.conn != ConnState::Connected || st.goBackPreparing || change <= 0) return;
    if (BlockedByRunningSequence(st, "Go back")) return;
    st.goBackPreparing = true;
    st.goBackOverlapLocal.clear();
    st.goBackOpened.clear();
    st.goBackBlockedReason.clear();
    AppState* s = &st;
    const int ep = st.epoch;
    st.backend->SyncPreviewAt(change, [s, ep, change](const Result& r, std::vector<SyncEntry> entries) {
        if (s->epoch != ep) return;
        if (!Check(*s, r, "Go back (checking what would change)")) {
            s->goBackPreparing = false;
            return;
        }
        s->goBackFiles = std::move(entries);
        s->backend->ReconcilePreview([s, ep, change](const Result& r2, std::vector<FileEntry> files) {
            if (s->epoch != ep) return;
            s->goBackPreparing = false;
            if (!Check(*s, r2, "Go back (scanning your workspace)")) return;
            s->reconcile = std::move(files);
            s->reconcileLoaded = true;
            s->rowsDirty = true;
            if (s->goBackFiles.empty()) {
                ShowToast(*s, "Already at change " + std::to_string(change));
                return;
            }
            std::set<std::string> localOnly, opened;
            for (const auto& e : s->reconcile) {
                if (!e.depotPath.empty()) localOnly.insert(NormPath(e.depotPath));
                if (!e.localPath.empty()) localOnly.insert(NormPath(e.localPath));
            }
            for (const auto& e : s->opened) opened.insert(NormPath(e.depotPath));
            for (const auto& f : s->goBackFiles) {
                if (opened.count(NormPath(f.depotPath))) s->goBackOpened.push_back(f.depotPath);
                else if (localOnly.count(NormPath(f.depotPath)) || (!f.localPath.empty() && localOnly.count(NormPath(f.localPath))))
                    s->goBackOverlapLocal.push_back(f.depotPath);
            }
            const bool clobber = s->info.clientOptions.empty() || HasClientOption(s->info.clientOptions, "clobber");
            if (clobber && !s->goBackOverlapLocal.empty())
                s->goBackBlockedReason = "You changed these files without staging them and would lose the changes. "
                                         "Stage or discard them first:";
            s->goBackChange = change;
            OpenModal(*s, ModalKind::GoBack);
        });
    });
}

void DoGoBack(AppState& st) {
    if (st.conn != ConnState::Connected || st.goBackPreparing || st.goBackChange <= 0) return;
    if (BlockedByRunningSequence(st, "Go back")) return;
    if (!st.goBackBlockedReason.empty()) {
        ShowToast(st, "Blocked: stage or discard your changed files first.", true);
        return;
    }
    AppState* s = &st;
    const int change = st.goBackChange;
    st.backend->SyncAt(change, Track<std::vector<SyncEntry>>(st, [s, change](const Result& r, std::vector<SyncEntry> synced) {
        // Skipped writable files (noclobber) are reported as errors, but the rest did move.
        const bool ok = Check(*s, r, "Go back");
        if (ok || !synced.empty()) {
            s->workspaceAt = change;
            MakeWorkspaceReadOnly(*s);  // an old version isn't for editing
            ShowToast(*s, "Workspace is now at change " + std::to_string(change) + " (" +
                              Plural(synced.size(), "file", "files") + ")");
            s->diff.cache.clear();
        }
        RequestRefresh(*s, kRefreshAll);
    }));
}

// ---------------------------------------------------------------------------------------
// writes: stash
// ---------------------------------------------------------------------------------------
// The shelf on the server IS the stash. Order of a stash (each step only after the previous
// one succeeded, so a failure at any point leaves the local files untouched):
//   reopen staged files -> stash CL, shelve, describe -S (what is really on the shelf),
//   revert -c <stash CL> exactly the files that are on the shelf.
// Unstash: pre-checks (opened? changed without checkout? locked by someone?), unshelve,
// verify every shelved file is now opened, then reopen into Staged and delete the shelf.
bool HasStash(const AppState& st) {
    return st.stashChange > 0 && (!st.stashShelfKnown || !st.stashShelved.empty());
}
static bool HasUnappliedStash(const AppState& st) { return HasStash(st); }

void RequestStash(AppState& st) {
    if (st.conn != ConnState::Connected) return;
    if (BlockedByRunningSequence(st, "Stash")) return;
    if (StagedKeys(st).empty()) {
        ShowToast(st, "Stage the files you want to stash first.", true);
        return;
    }
    if (HasUnappliedStash(st)) {
        ShowToast(st, "There already is a stash (change " + std::to_string(st.stashChange) +
                          "). Unstash it first.", true);
        return;
    }
    OpenModal(st, ModalKind::Stash);
}

static void EndStash(AppState& st, int flags) {
    st.stashBusy = false;
    st.diff.cache.clear();
    RequestRefresh(st, flags);
}

// Moves files back from the stash CL into Staged (rollback after a failed step).
static void StashRollback(AppState& st, const std::vector<std::string>& paths, int staging, const std::string& why) {
    AddLog(st, LogLine::Kind::Warning, "Stash: " + why + " - nothing was reverted; moving the files back to Staged.");
    AppState* s = &st;
    if (staging > 0 && !paths.empty())
        st.backend->Reopen(paths, staging, TrackDone(st, [s](const Result& r) {
            Check(*s, r, "Stash rollback");
            EndStash(*s, kRefreshOpened);
        }));
    else
        EndStash(st, kRefreshOpened);
}

void DoStash(AppState& st) {
    if (HasUnappliedStash(st) || st.committing || st.stashBusy || st.conn != ConnState::Connected) return;
    std::vector<std::string> paths;
    for (const auto& r : st.rows)
        if (r.group == UiFile::Group::Staged && !r.e.depotPath.empty()) paths.push_back(r.e.depotPath);
    if (paths.empty()) return;
    st.stashBusy = true;
    AppState* s = &st;
    const int ep = st.epoch;
    const int staging = st.stagingChange;
    auto withStash = [s, ep, paths, staging](int stashCl) {
        if (s->epoch != ep) return;
        if (stashCl <= 0) { EndStash(*s, kRefreshOpened); return; }
        // 1) move the staged files into the stash changelist
        s->backend->Reopen(paths, stashCl, TrackDone(*s, [s, ep, paths, stashCl, staging](const Result& r1) {
            if (s->epoch != ep) return;
            if (!Check(*s, r1, "Stash (move files)")) {
                StashRollback(*s, paths, staging, "moving the files failed");
                return;
            }
            // 2) shelve - only after the reopen succeeded
            s->backend->Shelve(stashCl, TrackDone(*s, [s, ep, paths, stashCl, staging](const Result& r2) {
                if (s->epoch != ep) return;
                const bool shelveOk = Check(*s, r2, "Stash (shelve)");
                // 3) what is really on the shelf?
                s->backend->DescribeShelved(stashCl, [s, ep, paths, stashCl, staging, shelveOk](const Result& r3, ChangeDetail d) {
                    if (s->epoch != ep) return;
                    if (!Check(*s, r3, "Stash (check the shelf)")) {
                        StashRollback(*s, paths, staging, "could not verify the shelf");
                        return;
                    }
                    std::set<std::string> shelved;
                    for (const auto& f : d.files) shelved.insert(f.depotPath);
                    if (!shelveOk) {
                        // Partial shelf of files that are still intact locally: remove it so it
                        // isn't mistaken for a stash, then put the files back.
                        if (!shelved.empty())
                            s->backend->DeleteShelf(stashCl, TrackDone(*s, [s](const Result& rd) {
                                Check(*s, rd, "Stash (remove partial shelf)");
                            }));
                        StashRollback(*s, paths, staging, "shelving failed");
                        return;
                    }
                    std::vector<std::string> revert, notShelved;
                    for (const auto& p : paths) (shelved.count(p) ? revert : notShelved).push_back(p);
                    s->stashShelved = d.files;
                    s->stashShelfKnown = true;
                    UpdateStashDerived(*s);
                    if (!notShelved.empty()) {
                        for (const auto& p : notShelved)
                            AddLog(*s, LogLine::Kind::Warning, "Stash: " + p + " is not on the shelf - it is kept as it is.");
                        if (staging > 0)
                            s->backend->Reopen(notShelved, staging, TrackDone(*s, [s](const Result& rr) {
                                Check(*s, rr, "Stash (keep unshelved files staged)");
                            }));
                    }
                    if (revert.empty()) {
                        ShowToast(*s, "Stash: nothing was shelved, nothing was reverted.", true);
                        EndStash(*s, kRefreshOpened);
                        return;
                    }
                    // 4) revert ONLY the shelved files, and only in the stash changelist
                    const size_t want = revert.size(), skipped = notShelved.size();
                    s->backend->Revert(revert, stashCl, false,
                                       Track<std::vector<std::string>>(*s, [s, stashCl, want, skipped](const Result& r4, std::vector<std::string> done) {
                                           Check(*s, r4, "Stash (revert local files)");
                                           if (!done.empty())
                                               ShowToast(*s, "Stashed " + Plural(done.size(), "file", "files") +
                                                                 " in shelved change " + std::to_string(stashCl) +
                                                                 (skipped ? " (" + std::to_string(skipped) + " not shelved, kept)" : std::string()),
                                                         done.size() != want || skipped > 0);
                                           EndStash(*s, kRefreshOpened | kRefreshReconcile);
                                       }));
                });
            }));
        }));
    };
    if (st.stashChange > 0) {
        withStash(st.stashChange);
    } else {
        st.backend->CreateChange(kStashDesc, Track<int>(st, [s, ep, withStash](const Result& r, int number) {
            if (s->epoch != ep) return;
            if (!Check(*s, r, "Creating the stash changelist") || number <= 0) {
                EndStash(*s, kRefreshOpened);
                return;
            }
            s->stashChange = number;
            s->stashShelved.clear();
            s->stashShelfKnown = true;
            withStash(number);
        }));
    }
}

void RequestUnstash(AppState& st) {
    if (st.conn != ConnState::Connected) return;
    if (BlockedByRunningSequence(st, "Unstash")) return;
    if (!HasUnappliedStash(st)) {
        ShowToast(st, "Nothing stashed.", true);
        return;
    }
    OpenModal(st, ModalKind::Unstash);
}

static void FailUnstash(AppState& st, const std::string& msg, const std::vector<std::string>& files) {
    AddLog(st, LogLine::Kind::Error, "Unstash: " + msg);
    for (const auto& f : files) AddLog(st, LogLine::Kind::Error, "  " + f);
    ShowToast(st, "Unstash: " + msg + " The stash is kept.", true);
    EndStash(st, kRefreshOpened | kRefreshReconcile);
}

void DoUnstash(AppState& st) {
    if (!HasUnappliedStash(st) || st.committing || st.stashBusy || st.conn != ConnState::Connected) return;
    st.stashBusy = true;
    AppState* s = &st;
    const int ep = st.epoch;
    const int stashCl = st.stashChange;
    // 1) what is on the shelf (fresh)
    st.backend->DescribeShelved(stashCl, [s, ep, stashCl](const Result& r1, ChangeDetail d) {
        if (s->epoch != ep) return;
        if (!Check(*s, r1, "Unstash (read the shelf)")) { EndStash(*s, kRefreshOpened); return; }
        s->stashShelved = d.files;
        s->stashShelfKnown = true;
        UpdateStashDerived(*s);
        if (d.files.empty()) {
            ShowToast(*s, "Nothing stashed.", true);
            EndStash(*s, kRefreshOpened);
            return;
        }
        std::vector<std::string> depots;
        for (const auto& f : d.files) depots.push_back(f.depotPath);
        // 2) pre-checks (read-only): opened anywhere by me, or exclusively by someone else?
        s->backend->Fstat(depots, [s, ep, stashCl, depots](const Result& r2, std::vector<FileEntry> fst) {
            if (s->epoch != ep) return;
            if (!r2.ok && fst.empty()) { FailUnstash(*s, "could not check the files (" + FirstLine(r2.error) + ").", {}); return; }
            std::vector<std::string> opened, locked;
            for (const auto& e : fst) {
                if (e.opened) opened.push_back(e.depotPath + " (already checked out)");
                else if (e.otherLock) locked.push_back(e.depotPath + " (locked by " +
                                                          (e.otherOpen.empty() ? std::string("someone else") : e.otherOpen[0]) + ")");
            }
            if (!opened.empty()) {
                FailUnstash(*s, "you have stashed files checked out again - commit, unstage or discard them first.", opened);
                return;
            }
            if (!locked.empty()) {
                FailUnstash(*s, "a teammate has an exclusive (+l) stashed file checked out.", locked);
                return;
            }
            // 3) changed on disk without checkout? unshelve would overwrite those (clobber, or
            // read-only files whose content was changed anyway).
            s->backend->DiffChanged(depots, [s, ep, stashCl](const Result& r3, std::vector<FileEntry> changed) {
                if (s->epoch != ep) return;
                if (!r3.ok) { FailUnstash(*s, "could not compare local files (" + FirstLine(r3.error) + ").", {}); return; }
                if (!changed.empty()) {
                    std::vector<std::string> list;
                    for (const auto& c : changed) list.push_back(c.depotPath.empty() ? c.localPath : c.depotPath);
                    FailUnstash(*s, "you changed stashed files since stashing (not checked out) - stage or move "
                                    "those changes first so they aren't overwritten.", list);
                    return;
                }
                // 4) unshelve
                s->backend->Unshelve(stashCl, TrackDone(*s, [s, ep, stashCl](const Result& r4) {
                    if (s->epoch != ep) return;
                    if (!Check(*s, r4, "Unstash")) {
                        FailUnstash(*s, "Perforce did not restore every file (see the Log). Files that were "
                                        "restored are in changelist " + std::to_string(stashCl) + ".", {});
                        return;
                    }
                    // 5) verify every shelved file is opened now
                    s->backend->GetOpened([s, ep, stashCl](const Result& r5, std::vector<FileEntry> files) {
                        if (s->epoch != ep) return;
                        if (!Check(*s, r5, "Unstash (verify)")) { FailUnstash(*s, "could not verify the result.", {}); return; }
                        std::set<std::string> openedHere;
                        for (const auto& f : files)
                            if (f.change == stashCl) openedHere.insert(f.depotPath);
                        std::vector<std::string> missing, restored;
                        for (const auto& f : s->stashShelved)
                            (openedHere.count(f.depotPath) ? restored : missing).push_back(f.depotPath);
                        if (!missing.empty()) {
                            FailUnstash(*s, "some stashed files were not restored.", missing);
                            return;
                        }
                        // 6) into Staged, then delete the shelf (everything is safely opened locally)
                        EnsureStaging(*s, [s, ep, stashCl, restored](int cl) {
                            if (s->epoch != ep) return;
                            auto deleteShelf = [s, stashCl, restored]() {
                                s->backend->DeleteShelf(stashCl, TrackDone(*s, [s, stashCl, restored](const Result& r7) {
                                    if (Check(*s, r7, "Unstash (delete the shelf)")) {
                                        s->stashShelved.clear();
                                        s->stashShelfKnown = true;
                                        UpdateStashDerived(*s);
                                        ShowToast(*s, "Unstashed " + Plural(restored.size(), "file", "files"));
                                    } else {
                                        ShowToast(*s, "Unstashed, but the shelf of change " + std::to_string(stashCl) +
                                                          " could not be deleted (see the Log).", true);
                                    }
                                    EndStash(*s, kRefreshOpened | kRefreshReconcile);
                                }));
                            };
                            if (cl <= 0) { deleteShelf(); return; }
                            s->backend->Reopen(restored, cl, TrackDone(*s, [s, deleteShelf](const Result& r6) {
                                Check(*s, r6, "Unstash (stage files)");
                                deleteShelf();
                            }));
                        });
                    });
                }));
            });
        });
    });
}

// ---------------------------------------------------------------------------------------
// writes: allwrite
// ---------------------------------------------------------------------------------------
// Read-only again like a normal Perforce workspace: every file the workspace has, except files you
// have checked out and files you changed without checking out (those must stay editable).
void MakeWorkspaceReadOnly(AppState& st) {
    if (st.conn != ConnState::Connected || st.writableJob) return;
    AppState* s = &st;
    const int ep = st.epoch;
    st.backend->GetHaveFiles([s, ep](const Result& r, std::vector<FileEntry> have) {
        if (s->epoch != ep || !r.ok) return;
        std::set<std::string> keep;
        for (const auto& e : s->opened) keep.insert(NormPath(e.localPath));
        for (const auto& e : s->reconcile) keep.insert(NormPath(e.localPath));
        std::vector<std::string> paths;
        for (const auto& h : have)
            if (!keep.count(NormPath(h.localPath))) paths.push_back(h.localPath);
        if (paths.empty() || s->writableJob) return;
        auto job = std::make_shared<WritableJob>();
        job->readOnly = true;
        s->writableJob = job;
        auto fn = s->makeReadOnly;
        std::thread([job, fn, paths = std::move(paths)]() {
            job->changed = fn ? fn(paths) : 0;
            job->done = true;
        }).detach();
    });
}

void DoSetAllWrite(AppState& st, bool allWrite) {
    if (st.conn != ConnState::Connected || st.workspaceAt > 0) return;
    AppState* s = &st;
    st.backend->SetWorkspaceAllWrite(allWrite, TrackDone(st, [s, allWrite](const Result& r) {
        if (!Check(*s, r, "Changing workspace option allwrite")) return;
        s->info.clientOptions = SetClientOption(s->info.clientOptions, "allwrite", "noallwrite", allWrite);
        s->allWriteKnown = true;
        s->allWrite = allWrite;
        ShowToast(*s, allWrite ? "Allwrite is on" : "Allwrite is off");
        if (!allWrite) MakeWorkspaceReadOnly(*s);  // back to normal: unchanged files are read-only again
        if (allWrite && !s->info.clientRoot.empty() && !s->writableJob) {
            // Files already on disk are still read-only: clear that now, off the UI thread.
            auto job = std::make_shared<WritableJob>();
            s->writableJob = job;
            auto fn = s->makeWritable;
            const std::string root = s->info.clientRoot;
            std::thread([job, fn, root]() {
                job->changed = fn ? fn(root) : 0;
                job->done = true;
            }).detach();
        }
    }));
}

// ---------------------------------------------------------------------------------------
// exit
// ---------------------------------------------------------------------------------------
bool DrainBeforeExit(AppState& st, int timeoutMs) {
    if (!st.backend) return true;
    st.shuttingDown = true;
    if (!st.backend->Busy()) return true;
    AddLog(st, LogLine::Kind::Info, "Finishing " + Plural(static_cast<size_t>(std::max(st.writeOpsInFlight, 1)),
                                                        "operation", "operations") + " before exit...");
    const auto start = std::chrono::steady_clock::now();
    // Callbacks run here (on this thread) and may queue the next step of a sequence
    // (e.g. stash: shelve -> describe -> revert), so keep pumping until nothing is left.
    while (st.backend->Busy()) {
        st.backend->Pump();
        if (std::chrono::steady_clock::now() - start > std::chrono::milliseconds(timeoutMs)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    st.backend->Pump();
    return !st.backend->Busy();
}

// ---------------------------------------------------------------------------------------
// per frame
// ---------------------------------------------------------------------------------------
void Tick(AppState& st) {
    const double now = Now();
    const float dt = ImGui::GetIO().DeltaTime;
    if (st.writableJob && st.writableJob->done) {
        const int n = st.writableJob->changed;
        const bool ro = st.writableJob->readOnly;
        st.writableJob.reset();
        if (n > 0) ShowToast(st, "Made " + Plural(static_cast<size_t>(n), "file", "files") + (ro ? " read-only" : " writable"));
    }
    for (auto& t : st.toasts) t.timeLeft -= dt;
    st.toasts.erase(std::remove_if(st.toasts.begin(), st.toasts.end(), [](const Toast& t) { return t.timeLeft <= 0.0f; }),
                    st.toasts.end());
    if (st.conn != ConnState::Connected) return;

    // Pull (N): refreshed every 3 minutes (read-only sync -n).
    if (st.lastSyncPreview >= 0.0 && now - st.lastSyncPreview > 180.0) RequestRefresh(st, kRefreshSync);

    if (st.reconcileDebounceAt >= 0.0 && now >= st.reconcileDebounceAt) {
        st.reconcileDebounceAt = -1.0;
        ReconcileWatchedPaths(st);
    }
    TickWatcher(st);
    if (st.rowsDirty) RebuildRows(st);
}

// ---------------------------------------------------------------------------------------
// platform
// ---------------------------------------------------------------------------------------
void OpenInExplorer(const std::string& localPath) {
#ifdef _WIN32
    if (localPath.empty()) return;
    std::string arg = "/select,\"" + localPath + "\"";
    int n = MultiByteToWideChar(CP_UTF8, 0, arg.c_str(), -1, nullptr, 0);
    if (n <= 0) return;
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, arg.c_str(), -1, &w[0], n);
    ShellExecuteW(nullptr, L"open", L"explorer.exe", w.c_str(), nullptr, SW_SHOWNORMAL);
#else
    (void)localPath;
#endif
}

}  // namespace ui

namespace testhooks {
void InjectWatchEvents(AppState& st, const std::vector<std::string>& paths) {
    for (const auto& p : paths) st.watchPending.insert(p);
}
}  // namespace testhooks

}  // namespace gitp4

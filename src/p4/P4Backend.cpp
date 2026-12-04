// Real Perforce backend on top of the Perforce C++ API (P4API).
//
// ALL P4API usage of the project lives in this file, so API mismatches stay localized.
// Verified against P4API 2026.1.3141402 headers (vs2022_static, OpenSSL 3.5).
// Remaining spots whose *runtime* behaviour must be checked on the real server are marked
// with "P4API-CHECK:".
//
// Design
//  - One worker std::thread owns ONE ClientApi connection. It connects lazily on the first
//    job and reconnects when ClientApi::Dropped() reports the connection is gone.
//  - Jobs are std::function<void()> in a FIFO queue -> strict ordering as required by the
//    IP4Backend threading contract.
//  - The worker never calls user callbacks. Results and log lines go into a mutex-protected
//    outbox (in order) which Pump() drains on the UI thread.
//  - Tagged protocol is set for the whole connection (SetProtocol("tag")). Spec forms
//    (change / client) are therefore read with tagged "-o" and the form text is rebuilt by
//    BuildSpecForm() from the ordered tagged fields; it is fed back with "-i" through
//    ClientUser::InputData. This is the same round trip as `p4 x -o | p4 x -i`, and it
//    avoids having to parse/patch free-form text (Description continuation lines etc.).
//  - No passwords: Prompt() is overridden to fail, nothing ever runs `p4 login` (only
//    `login -s`, which never prompts).
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "core/IP4Backend.h"

// P4API headers (include/p4 is on the include path, see cmake/P4API.cmake).
#include "clientapi.h"
#include "errornum.h"
#include "i18napi.h"
#include "ignore.h"
#include "p4libs.h"

#ifndef GITP4_VERSION
#define GITP4_VERSION "0.1"
#endif

namespace gitp4 {
namespace {

constexpr size_t kBatchSize = 500;     // max paths per command
constexpr size_t kLogPathArgs = 12;    // paths shown in a logged command line
constexpr size_t kLogMaxLines = 100;   // per message kind per command

using Dict = std::map<std::string, std::string>;
using OrderedDict = std::vector<std::pair<std::string, std::string>>;

// Everything one command produced.
struct CmdOutput {
    std::vector<Dict> stats;            // tagged records
    std::vector<OrderedDict> ordered;   // same records in server order (for spec forms)
    std::vector<std::string> infos;     // E_INFO messages / OutputInfo
    std::vector<std::string> empties;   // E_WARN with generic EV_EMPTY ("file(s) up-to-date.")
    std::vector<std::string> warnings;  // other E_WARN
    std::vector<std::string> errors;    // >= E_FAILED, OutputError, connection problems
    std::string data;                   // print output (OutputText / OutputBinary)
    bool connectionFailed = false;

    void Append(CmdOutput&& o) {
        auto mv = [](auto& dst, auto& src) {
            dst.insert(dst.end(), std::make_move_iterator(src.begin()), std::make_move_iterator(src.end()));
        };
        mv(stats, o.stats);
        mv(ordered, o.ordered);
        mv(infos, o.infos);
        mv(empties, o.empties);
        mv(warnings, o.warnings);
        mv(errors, o.errors);
        data += o.data;
        connectionFailed = connectionFailed || o.connectionFailed;
    }
};

std::string Trim(std::string s) {
    size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return s.substr(b, e - b);
}

std::string ToLower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

bool Contains(const std::string& hay, const char* needle) { return hay.find(needle) != std::string::npos; }

int ToInt(const std::string& s, int def = 0) {
    if (s.empty()) return def;
    char* end = nullptr;
    long v = std::strtol(s.c_str(), &end, 10);
    return end == s.c_str() ? def : (int)v;
}

int64_t ToInt64(const std::string& s) {
    if (s.empty()) return 0;
    return (int64_t)std::strtoll(s.c_str(), nullptr, 10);
}

const std::string& Get(const Dict& d, const char* key) {
    static const std::string empty;
    auto it = d.find(key);
    return it == d.end() ? empty : it->second;
}

bool Has(const Dict& d, const char* key) { return d.find(key) != d.end(); }

std::string Join(const std::vector<std::string>& v, const char* sep) {
    std::string r;
    for (size_t i = 0; i < v.size(); ++i) {
        if (i) r += sep;
        r += v[i];
    }
    return r;
}

// "binary+FlS5" -> true. Only the "+l" modifier style is recognised (old "ltext"-style
// type names are not used on this server).
bool HasLockModifier(const std::string& type) {
    size_t plus = type.find('+');
    if (plus == std::string::npos) return false;
    return type.find('l', plus + 1) != std::string::npos;
}

// "%40" -> "@" etc. (depot / client syntax escapes).
std::string UnescapeP4(const std::string& s) {
    std::string r;
    r.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            std::string hex = s.substr(i + 1, 2);
            if (hex == "40") { r += '@'; i += 2; continue; }
            if (hex == "23") { r += '#'; i += 2; continue; }
            if (hex == "25") { r += '%'; i += 2; continue; }
            if (hex == "2A" || hex == "2a") { r += '*'; i += 2; continue; }
        }
        r += s[i];
    }
    return r;
}

// --------------------------------------------------------------------------------------
// ClientUser that collects everything instead of printing it.
// --------------------------------------------------------------------------------------
class CollectingUser : public ClientUser {
public:
    CollectingUser(CmdOutput& out, const std::string* input) : out_(out), input_(input) {}

    // Bring the other Prompt overloads into scope (avoid -Woverloaded-virtual hiding).
    using ClientUser::Prompt;

    void OutputStat(StrDict* varList) override {
        Dict d;
        OrderedDict od;
        StrRef var, val;
        for (int i = 0; varList->GetVar(i, var, val); ++i) {
            std::string k(var.Text(), (size_t)var.Length());
            std::string v(val.Text(), (size_t)val.Length());
            if (k == "func" || k == "specFormatted") continue;
            d[k] = v;
            od.emplace_back(std::move(k), std::move(v));
        }
        out_.stats.push_back(std::move(d));
        out_.ordered.push_back(std::move(od));
    }

    // Message() is how 2002.1+ servers deliver info/warnings/errors. The stock
    // implementation forwards to OutputInfo/HandleError; we classify directly.
    void Message(Error* err) override { Classify(err); }
    void HandleError(Error* err) override { Classify(err); }

    void OutputInfo(char /*level*/, const char* data) override {
        if (data) out_.infos.push_back(Trim(data));
    }
    void OutputError(const char* errBuf) override {
        if (errBuf) out_.errors.push_back(Trim(errBuf));
    }
    void OutputText(const char* data, int length) override {
        if (data && length > 0) out_.data.append(data, (size_t)length);
    }
    void OutputBinary(const char* data, int length) override {
        if (data && length > 0) out_.data.append(data, (size_t)length);
    }

    // Spec forms for "change -i" / "client -i".
    void InputData(StrBuf* strbuf, Error* e) override {
        if (!input_) {
            e->Set(E_FAILED, "GitP4: command unexpectedly asked for input");
            return;
        }
        strbuf->Set(input_->c_str(), (int)input_->size());
    }

    // Never answer password / confirmation prompts: this app must not handle passwords.
    void Prompt(const StrPtr& msg, StrBuf& rsp, int noEcho, Error* e) override {
        (void)msg; (void)noEcho;
        rsp.Clear();
        e->Set(E_FAILED, "Not logged in - log in with P4V or run `p4 login`");
    }
    void Prompt(Error* err, StrBuf& rsp, int noEcho, Error* e) override {
        (void)err; (void)noEcho;
        rsp.Clear();
        e->Set(E_FAILED, "Not logged in - log in with P4V or run `p4 login`");
    }
    void Prompt(const StrPtr& msg, StrBuf& rsp, int noEcho, int noOutput, Error* e) override {
        (void)noOutput;
        Prompt(msg, rsp, noEcho, e);
    }
    void Prompt(Error* err, StrBuf& rsp, int noEcho, int noOutput, Error* e) override {
        (void)noOutput;
        Prompt(err, rsp, noEcho, e);
    }
    // Never launch an external editor (we always use -o / -i).
    void Edit(FileSys* /*f1*/, Error* e) override {
        e->Set(E_FAILED, "GitP4: command unexpectedly tried to open an editor");
    }

private:
    void Classify(Error* err) {
        if (!err) return;
        StrBuf buf;
        err->Fmt(buf, EF_PLAIN);
        std::string text = Trim(std::string(buf.Text(), (size_t)buf.Length()));
        const int sev = err->GetSeverity();
        if (sev <= E_INFO) {
            out_.infos.push_back(std::move(text));
        } else if (sev == E_WARN) {
            // P4API-CHECK: verify on the server that "file(s) up-to-date" etc. carry EV_EMPTY.
            // EV_EMPTY = "action returned empty results" (file(s) up-to-date, no file(s) to
            // reconcile, file(s) not opened on this client, ...). Not a problem.
            if (err->GetGeneric() == EV_EMPTY)
                out_.empties.push_back(std::move(text));
            else
                out_.warnings.push_back(std::move(text));
        } else {
            out_.errors.push_back(std::move(text));
        }
    }

    CmdOutput& out_;
    const std::string* input_;
};

// --------------------------------------------------------------------------------------
// Spec form builder: tagged "-o" record (in server order) -> form text for "-i".
//  - lowercase keys are protocol extras (func, specdef, extraTag0, ...) -> skipped
//  - "Name0, Name1, ..." -> list field   "Name:\n\t<v0>\n\t<v1>\n"
//  - Description or any multi-line value -> text field "Name:\n\t<line>\n..."
//  - everything else -> "Name:\t<value>"
// overrides: replace a field's value (scalar/text); removeLists: drop a list field.
// --------------------------------------------------------------------------------------
std::string BuildSpecForm(const OrderedDict& fields, const std::map<std::string, std::string>& overrides,
                          const std::set<std::string>& removeLists) {
    std::set<std::string> keys;
    for (auto& kv : fields) keys.insert(kv.first);

    auto listBase = [&](const std::string& k) -> std::string {
        size_t p = k.size();
        while (p > 0 && std::isdigit((unsigned char)k[p - 1])) --p;
        if (p == 0 || p == k.size()) return {};
        std::string base = k.substr(0, p);
        return keys.count(base + "0") ? base : std::string{};
    };
    auto emitText = [](std::string& out, const std::string& name, const std::string& value) {
        out += name + ":\n";
        std::string v = value;
        while (!v.empty() && (v.back() == '\n' || v.back() == '\r')) v.pop_back();
        std::istringstream ss(v);
        std::string line;
        bool any = false;
        while (std::getline(ss, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            out += "\t" + line + "\n";
            any = true;
        }
        if (!any) out += "\t\n";
        out += "\n";
    };

    std::string out;
    std::set<std::string> emittedLists, emittedScalars;
    for (auto& kv : fields) {
        const std::string& k = kv.first;
        if (k.empty() || !std::isupper((unsigned char)k[0])) continue;
        std::string base = listBase(k);
        if (!base.empty()) {
            if (emittedLists.count(base) || removeLists.count(base)) continue;
            emittedLists.insert(base);
            out += base + ":\n";
            for (int i = 0;; ++i) {
                std::string ik = base + std::to_string(i);
                auto it = std::find_if(fields.begin(), fields.end(), [&](auto& f) { return f.first == ik; });
                if (it == fields.end()) break;
                out += "\t" + it->second + "\n";
            }
            out += "\n";
            continue;
        }
        if (removeLists.count(k)) continue;
        emittedScalars.insert(k);
        auto ov = overrides.find(k);
        const std::string& value = ov != overrides.end() ? ov->second : kv.second;
        if (k == "Description" || value.find('\n') != std::string::npos)
            emitText(out, k, value);
        else
            out += k + ":\t" + value + "\n\n";
    }
    // Overrides for fields the server did not send (e.g. empty Description).
    for (auto& ov : overrides)
        if (!emittedScalars.count(ov.first)) emitText(out, ov.first, ov.second);
    return out;
}

// --------------------------------------------------------------------------------------
// Library init (process wide, ref counted).
// --------------------------------------------------------------------------------------
std::mutex g_libMutex;
int g_libRefs = 0;

void LibAddRef() {
    std::lock_guard<std::mutex> lock(g_libMutex);
    if (g_libRefs++ == 0) {
        Error e;
        P4Libraries::Initialize(P4LIBRARIES_INIT_ALL, &e);  // OpenSSL, curl, sqlite, P4
    }
}

void LibRelease() {
    std::lock_guard<std::mutex> lock(g_libMutex);
    if (--g_libRefs == 0) {
        Error e;
        P4Libraries::Shutdown(P4LIBRARIES_INIT_ALL, &e);
    }
}

std::string QuoteArg(const std::string& a) {
    if (a.find_first_of(" \t\"") == std::string::npos && !a.empty()) return a;
    return "\"" + a + "\"";
}

// Escapes the Perforce wildcard characters in a LOCAL path ("icon@2x.png" -> "icon%402x.png").
// Depot / client syntax ("//...") is passed through untouched: Perforce reports it already
// escaped, and escaping it again would turn "%40" into "%2540".
std::string EscapeLocalPath(const std::string& p) {
    if (p.compare(0, 2, "//") == 0) return p;
    std::string r;
    r.reserve(p.size() + 8);
    for (char c : p) {
        switch (c) {
            case '%': r += "%25"; break;
            case '@': r += "%40"; break;
            case '#': r += "%23"; break;
            case '*': r += "%2A"; break;
            default: r += c; break;
        }
    }
    return r;
}

// "//depot/a.cpp\t# edit" (form style) -> "//depot/a.cpp"
std::string StripFilesComment(const std::string& v) {
    std::string s = v;
    size_t tab = s.find('\t');
    if (tab != std::string::npos) s = s.substr(0, tab);
    size_t hash = s.find(" #");
    if (hash != std::string::npos) s = s.substr(0, hash);
    return Trim(s);
}

// --------------------------------------------------------------------------------------
// The backend
// --------------------------------------------------------------------------------------
class P4Backend final : public IP4Backend {
public:
    P4Backend() {
        LibAddRef();
        worker_ = std::thread([this] { WorkerMain(); });
    }

    ~P4Backend() override {
        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            stop_ = true;
        }
        queueCv_.notify_all();
        if (worker_.joinable()) worker_.join();
        LibRelease();
    }

    void SetLogSink(std::function<void(const LogLine&)> sink) override { logSink_ = std::move(sink); }

    void SetConnectionOverride(const std::string& port, const std::string& client) override {
        std::lock_guard<std::mutex> lock(overrideMutex_);
        overridePort_ = Trim(port);
        overrideClient_ = Trim(client);
    }

    // ---- connection ---------------------------------------------------------------
    void Connect(Callback<ConnectionInfo> cb) override {
        Enqueue([this, cb] {
            // Drop the old connection so the environment (P4PORT/P4CLIENT/P4USER, P4CONFIG,
            // registry set by P4V / `p4 set`) is read again by a fresh ClientApi.
            Disconnect();
            infoKnown_ = false;  // force a fresh `p4 info`
            clientValid_ = false;
            Result r;
            std::string err;
            if (!EnsureConnected(err)) {
                r.ok = false;
                r.error = err;
                Deliver(cb, r, ConnectionInfo{});
                return;
            }
            if (!clientValid_) {
                r.ok = false;
                r.error = "Workspace '" + info_.client +
                          "' is not known to the server. Set P4CLIENT (e.g. `p4 set P4CLIENT=_262667_DESKTOP`) "
                          "or use a P4CONFIG file.";
            }
            CmdOutput login = RunCmd("login", {"-s"}, true);
            info_.loggedIn = login.errors.empty() && !login.connectionFailed;
            if (!info_.loggedIn) {
                r.ok = false;
                if (!r.error.empty()) r.error += "\n";
                r.error += "Not logged in - log in with P4V or run `p4 login`";
                for (auto& e : login.errors) r.warnings.push_back(e);
            }
            info_.clientValid = clientValid_;
            if (info_.loggedIn && clientValid_) {
                // Read-only: the workspace Options (allwrite/clobber decide how safe Pull and
                // Unstash are). P4API-CHECK: tagged `client -o` has an "Options" field.
                CmdOutput co = RunCmd("client", {"-o"}, true);
                info_.clientOptions.clear();
                if (co.errors.empty() && !co.stats.empty()) info_.clientOptions = Get(co.stats.front(), "Options");
                if (info_.clientOptions.empty())
                    r.warnings.push_back("Could not read the workspace options (p4 client -o); "
                                         "GitP4 assumes the unsafe settings (allwrite clobber).");
            }
            Deliver(cb, r, info_);
        }, FailWith(cb));
    }

    // ---- read-only ----------------------------------------------------------------
    void ListWorkspaces(Callback<std::vector<WorkspaceInfo>> cb) override {
        Enqueue([this, cb] {
            std::vector<WorkspaceInfo> list;
            std::string err;
            if (!EnsureConnected(err)) { Deliver(cb, ErrorResult(err), list); return; }
            if (info_.user.empty()) { Deliver(cb, ErrorResult("No Perforce user known"), list); return; }
            CmdOutput out = RunCmd("clients", {"-u", info_.user}, true);
            for (auto& d : out.stats) {
                if (!Has(d, "client")) continue;
                WorkspaceInfo w;
                w.name = Get(d, "client");
                w.root = Get(d, "Root");
                w.host = Get(d, "Host");
                list.push_back(std::move(w));
            }
            Deliver(cb, ToResult(out), std::move(list));
        }, FailWith(cb));
    }

    void GetOpened(Callback<std::vector<FileEntry>> cb) override {
        Enqueue([this, cb] {
            std::vector<FileEntry> files;
            CmdOutput op = RunCmd("opened", {}, true);
            Result r = ToResult(op);
            if (!r.ok) { Deliver(cb, r, files); return; }

            std::vector<std::string> depotPaths;
            for (auto& d : op.stats) {
                if (!Has(d, "depotFile")) continue;
                FileEntry f;
                f.depotPath = Get(d, "depotFile");
                f.localPath = ToLocal(Get(d, "clientFile"));
                f.action = FileActionFromP4(Get(d, "action"));
                f.fileType = Get(d, "type");
                f.haveRev = ToInt(Get(d, "haveRev"), ToInt(Get(d, "rev")));
                f.change = ParseChange(Get(d, "change"));
                f.opened = true;
                f.lockedByMe = Has(d, "ourLock");
                f.exclusive = HasLockModifier(f.fileType);
                if (f.exclusive) f.lockedByMe = true;  // exclusive open == effectively our lock
                files.push_back(std::move(f));
                depotPaths.push_back(Get(d, "depotFile"));
            }

            if (!depotPaths.empty()) {
                CmdOutput fs = RunBatched("fstat", {}, depotPaths, true);
                std::map<std::string, const Dict*> byDepot;
                for (auto& d : fs.stats)
                    if (Has(d, "depotFile")) byDepot[Get(d, "depotFile")] = &d;
                for (auto& f : files) {
                    auto it = byDepot.find(f.depotPath);
                    if (it == byDepot.end()) continue;
                    FileEntry s = FromFstat(*it->second);
                    if (!s.localPath.empty()) f.localPath = s.localPath;
                    if (!s.fileType.empty()) f.fileType = s.fileType;
                    f.haveRev = s.haveRev;
                    f.headRev = s.headRev;
                    f.exclusive = f.exclusive || s.exclusive;
                    f.lockedByMe = f.lockedByMe || s.lockedByMe;
                    f.otherLock = s.otherLock;
                    f.otherOpen = s.otherOpen;
                    f.unresolved = s.unresolved;
                    f.needsSync = s.needsSync;
                }
                // fstat problems are not fatal for the opened list.
                for (auto& e : fs.errors) r.warnings.push_back(e);
                for (auto& w : fs.warnings) r.warnings.push_back(w);
            }
            Deliver(cb, r, std::move(files));
        }, FailWith(cb));
    }

    void ReconcilePreview(Callback<std::vector<FileEntry>> cb) override {
        Enqueue([this, cb] {
            std::vector<FileEntry> files;
            std::string err;
            if (!EnsureConnected(err)) { Deliver(cb, ErrorResult(err), files); return; }
            CmdOutput out = RunCmd("reconcile", {"-n", "-m", ClientScope()}, true);
            Deliver(cb, ToResult(out), ParseReconcile(out));
        }, FailWith(cb));
    }

    void ReconcilePreviewPaths(const std::vector<std::string>& paths, Callback<std::vector<FileEntry>> cb) override {
        Enqueue([this, paths, cb] {
            if (paths.empty()) { Deliver(cb, Result{}, std::vector<FileEntry>{}); return; }
            CmdOutput out = RunBatched("reconcile", {"-n", "-m"}, paths, true);
            Deliver(cb, ToResult(out), ParseReconcile(out));
        }, FailWith(cb));
    }

    void DiffChanged(const std::vector<std::string>& paths, Callback<std::vector<FileEntry>> cb) override {
        Enqueue([this, paths, cb] {
            std::vector<FileEntry> files;
            if (paths.empty()) { Deliver(cb, Result{}, files); return; }
            // Read-only. -se = files NOT opened whose content differs from the have revision.
            // P4API-CHECK: tagged `diff -se` should report {depotFile, clientFile, rev, type}
            // per differing file; plain text lines (local paths) are handled as a fallback.
            CmdOutput out = RunBatched("diff", {"-se"}, paths, true);
            for (auto& d : out.stats) {
                if (!Has(d, "depotFile") && !Has(d, "clientFile")) continue;
                FileEntry f;
                f.depotPath = Get(d, "depotFile");
                f.localPath = ToLocal(Get(d, "clientFile"));
                f.haveRev = ToInt(Get(d, "rev"));
                f.fileType = Get(d, "type");
                files.push_back(std::move(f));
            }
            if (out.stats.empty()) {
                for (auto& line : out.infos) {
                    if (line.empty() || Contains(line, " - ")) continue;  // messages, not paths
                    FileEntry f;
                    if (line.compare(0, 2, "//") == 0) f.depotPath = line; else f.localPath = line;
                    files.push_back(std::move(f));
                }
            }
            Deliver(cb, ToResult(out), std::move(files));
        }, FailWith(cb));
    }

    void Fstat(const std::vector<std::string>& paths, Callback<std::vector<FileEntry>> cb) override {
        Enqueue([this, paths, cb] {
            std::vector<FileEntry> files;
            if (paths.empty()) { Deliver(cb, Result{}, files); return; }
            CmdOutput out = RunBatched("fstat", {}, paths, true);
            for (auto& d : out.stats)
                if (Has(d, "depotFile") || Has(d, "clientFile")) files.push_back(FromFstat(d));
            // "no such file(s)" for not-yet-added files is a warning, not an error.
            Deliver(cb, ToResult(out), std::move(files));
        }, FailWith(cb));
    }

    void CheckIgnored(const std::vector<std::string>& localPaths,
                      Callback<std::vector<std::string>> cb) override {
        Enqueue([this, localPaths, cb] {
            std::vector<std::string> ignored;
            std::string err;
            if (!EnsureConnected(err)) { Deliver(cb, ErrorResult(err), ignored); return; }
            Ignore* ign = client_->GetIgnore();
            const StrPtr& names = client_->GetIgnoreFile();
            if (ign && names.Length() > 0) {
                for (const auto& p : localPaths) {
                    StrRef path(p.c_str());
                    if (ign->Reject(path, names)) ignored.push_back(p);
                }
            }
            PostLog(LogLine::Kind::Info, "checked " + std::to_string(localPaths.size()) +
                                             " path(s) against P4IGNORE (" +
                                             std::string(names.Text(), (size_t)names.Length()) + "): " +
                                             std::to_string(ignored.size()) + " ignored");
            Deliver(cb, Result{}, std::move(ignored));
        }, FailWith(cb));
    }

    void SyncPreview(Callback<std::vector<SyncEntry>> cb) override {
        Enqueue([this, cb] {
            CmdOutput out = RunCmd("sync", {"-n"}, true);
            Deliver(cb, ToResult(out), ToSyncEntries(out));
        }, FailWith(cb));
    }

    void GetSubmittedChanges(int max, Callback<std::vector<Changelist>> cb) override {
        Enqueue([this, max, cb] {
            std::vector<Changelist> list;
            std::string err;
            if (!EnsureConnected(err)) { Deliver(cb, ErrorResult(err), list); return; }
            int m = max > 0 ? max : 50;
            CmdOutput out = RunCmd("changes", {"-l", "-s", "submitted", "-m", std::to_string(m), ClientScope()}, true);
            for (auto& d : out.stats)
                if (Has(d, "change")) list.push_back(ToChangelist(d));
            Deliver(cb, ToResult(out), std::move(list));
        }, FailWith(cb));
    }

    void GetHaveFiles(Callback<std::vector<FileEntry>> cb) override {
        Enqueue([this, cb] {
            std::vector<FileEntry> files;
            std::string err;
            if (!EnsureConnected(err)) { Deliver(cb, ErrorResult(err), files); return; }
            CmdOutput out = RunCmd("have", {ClientScope()}, true);
            for (auto& d : out.stats) {
                if (!Has(d, "depotFile")) continue;
                FileEntry f;
                f.depotPath = Get(d, "depotFile");
                f.localPath = ToLocal(Get(d, "path"));
                if (f.localPath.empty()) f.localPath = ToLocal(Get(d, "clientFile"));
                f.haveRev = ToInt(Get(d, "haveRev"));
                if (!f.localPath.empty()) files.push_back(std::move(f));
            }
            Deliver(cb, ToResult(out), std::move(files));
        }, FailWith(cb));
    }

    void GetHaveChange(Callback<int> cb) override {
        Enqueue([this, cb] {
            std::string err;
            if (!EnsureConnected(err)) { Deliver(cb, ErrorResult(err), 0); return; }
            CmdOutput out = RunCmd("changes", {"-m", "1", "-s", "submitted", ClientScope() + "#have"}, true);
            int n = 0;
            for (auto& d : out.stats)
                if (Has(d, "change")) n = ToChangelist(d).number;
            Deliver(cb, ToResult(out), n);
        }, FailWith(cb));
    }

    void GetPendingChanges(Callback<std::vector<Changelist>> cb) override {
        Enqueue([this, cb] {
            std::vector<Changelist> list;
            std::string err;
            if (!EnsureConnected(err)) { Deliver(cb, ErrorResult(err), list); return; }
            CmdOutput out = RunCmd("changes", {"-l", "-s", "pending", "-c", info_.client}, true);
            for (auto& d : out.stats)
                if (Has(d, "change")) list.push_back(ToChangelist(d));
            Deliver(cb, ToResult(out), std::move(list));
        }, FailWith(cb));
    }

    void Describe(int change, Callback<ChangeDetail> cb) override {
        Enqueue([this, change, cb] {
            CmdOutput out = RunCmd("describe", {"-s", std::to_string(change)}, true);
            Deliver(cb, ToResult(out), ParseDescribe(out));
        }, FailWith(cb));
    }

    void DescribeShelved(int change, Callback<ChangeDetail> cb) override {
        Enqueue([this, change, cb] {
            if (change <= 0) { Deliver(cb, ErrorResult("Invalid changelist."), ChangeDetail{}); return; }
            // P4API-CHECK: `describe -S -s` lists the shelved files as depotFile<n>/action<n>
            // (same keys as a normal describe); a change without a shelf has no depotFile0.
            CmdOutput out = RunCmd("describe", {"-S", "-s", std::to_string(change)}, true);
            Deliver(cb, ToResult(out), ParseDescribe(out));
        }, FailWith(cb));
    }

    void PrintHave(const std::string& path, Callback<std::string> cb) override {
        Enqueue([this, path, cb] {
            // P4API-CHECK: in tagged mode print sends a stat record + OutputText/OutputBinary
            // chunks; text arrives with LF line endings and (unicode files) translated to UTF-8.
            CmdOutput out = RunCmd("print", {"-q", EscapeLocalPath(path) + "#have"}, true);
            // No have revision (pending add, not synced, outside the view) -> "" + ok.
            auto benign = [](const std::string& m) {
                std::string l = ToLower(m);
                return Contains(l, "no file(s) at that revision") || Contains(l, "not on client") ||
                       Contains(l, "no such file") || Contains(l, "not in client view");
            };
            if (out.data.empty() && !out.connectionFailed) {
                auto rm = [&](std::vector<std::string>& v) {
                    v.erase(std::remove_if(v.begin(), v.end(), benign), v.end());
                };
                rm(out.errors);
                rm(out.warnings);
            }
            Deliver(cb, ToResult(out), std::move(out.data));
        }, FailWith(cb));
    }

    void PrintRev(const std::string& depotPath, int rev, Callback<std::string> cb) override {
        Enqueue([this, depotPath, rev, cb] {
            CmdOutput out = RunCmd("print", {"-q", EscapeLocalPath(depotPath) + "#" + std::to_string(rev)}, true);
            Deliver(cb, ToResult(out), std::move(out.data));
        }, FailWith(cb));
    }

    // ---- writes -------------------------------------------------------------------
    void Edit(const std::vector<std::string>& paths, int change, DoneCallback cb) override {
        SimpleWrite("edit", ChangeArgs(change, false), paths, std::move(cb));
    }
    void Add(const std::vector<std::string>& paths, int change, DoneCallback cb) override {
        SimpleWrite("add", ChangeArgs(change, false), paths, std::move(cb));
    }
    void Delete(const std::vector<std::string>& paths, int change, DoneCallback cb) override {
        SimpleWrite("delete", ChangeArgs(change, false), paths, std::move(cb));
    }
    void Reconcile(const std::vector<std::string>& paths, int change, DoneCallback cb) override {
        SimpleWrite("reconcile", ChangeArgs(change, false), paths, std::move(cb));
    }
    void Reopen(const std::vector<std::string>& paths, int change, DoneCallback cb) override {
        SimpleWrite("reopen", ChangeArgs(change, true), paths, std::move(cb));
    }

    void RestoreHave(const std::vector<std::string>& paths, Callback<std::vector<std::string>> cb) override {
        Enqueue([this, paths, cb] {
            std::vector<std::string> restored;
            // SAFETY: only explicit files, each pinned to #have. Never a bare `p4 sync -f`
            // (that would force-sync the whole workspace and overwrite everything).
            if (paths.empty()) { Deliver(cb, ErrorResult("No files given for p4 sync -f"), restored); return; }
            CmdOutput all;
            for (size_t i = 0; i < paths.size(); i += kBatchSize) {
                std::vector<std::string> args = {"-f"};
                size_t end = std::min(paths.size(), i + kBatchSize);
                for (size_t j = i; j < end; ++j) args.push_back(EscapeLocalPath(paths[j]) + "#have");
                CmdOutput part = RunCmd("sync", args, true, nullptr, true);
                bool stop = part.connectionFailed;
                all.Append(std::move(part));
                if (stop) break;
            }
            EscalateWarnings(all);
            for (auto& d : all.stats)
                if (Has(d, "depotFile")) restored.push_back(Get(d, "depotFile"));
            Deliver(cb, ToResult(all), std::move(restored));
        }, FailWith(cb));
    }

    void Revert(const std::vector<std::string>& paths, int change, bool keepFiles,
                Callback<std::vector<std::string>> cb) override {
        Enqueue([this, paths, change, keepFiles, cb] {
            std::vector<std::string> reverted;
            // SAFETY: never without paths (a bare `p4 revert` would mean nothing, but `//...`
            // would mean everything - neither is ever wanted here).
            if (paths.empty()) { Deliver(cb, ErrorResult("No files given for p4 revert"), reverted); return; }
            std::vector<std::string> args;
            if (keepFiles) args.push_back("-k");
            if (change > 0) { args.push_back("-c"); args.push_back(std::to_string(change)); }
            CmdOutput out = RunBatched("revert", args, paths, true /*idempotent*/, true);
            EscalateWarnings(out);
            // P4API-CHECK: tagged revert sends one record per reverted file with depotFile.
            for (auto& d : out.stats)
                if (Has(d, "depotFile")) reverted.push_back(Get(d, "depotFile"));
            Deliver(cb, ToResult(out), std::move(reverted));
        }, FailWith(cb));
    }

    void RevertUnchanged(const std::vector<std::string>& paths, Callback<std::vector<std::string>> cb) override {
        Enqueue([this, paths, cb] {
            std::vector<std::string> reverted;
            // SAFETY: only ever for explicit paths (see Revert), and -a never touches a file whose
            // content differs from the have revision.
            if (paths.empty()) { Deliver(cb, Result{}, reverted); return; }
            CmdOutput out = RunBatched("revert", {"-a"}, paths, true /*idempotent*/, true);
            // "file(s) not opened" / "not opened for edit" warnings are expected here: not errors.
            for (auto& d : out.stats)
                if (Has(d, "depotFile")) reverted.push_back(Get(d, "depotFile"));
            Deliver(cb, ToResult(out), std::move(reverted));
        }, FailWith(cb));
    }

    void CreateChange(const std::string& description, Callback<int> cb) override {
        Enqueue([this, description, cb] {
            if (Trim(description).empty()) { Deliver(cb, ErrorResult("A changelist description is required."), 0); return; }
            CmdOutput o = RunCmd("change", {"-o"}, true);
            if (!o.errors.empty() || o.ordered.empty()) {
                Result r = ToResult(o);
                if (r.ok) r = ErrorResult("`p4 change -o` returned no spec");
                Deliver(cb, r, 0);
                return;
            }
            // New change: keep the server's template, replace Description, drop the files
            // that happen to be in the default changelist (they must stay there) and the jobs
            // the server's JobView pre-filled (a submit would otherwise fix those jobs).
            std::string form = BuildSpecForm(o.ordered.front(), {{"Description", description}}, {"Files", "Jobs"});
            CmdOutput in = RunCmd("change", {"-i"}, false, &form);
            Result r = ToResult(in);
            int num = 0;
            static const std::regex re(R"(Change (\d+) created)");
            for (auto& line : in.infos) {
                std::smatch m;
                if (std::regex_search(line, m, re)) num = ToInt(m[1]);
            }
            for (auto& d : in.stats)
                if (!num && Has(d, "change")) num = ToInt(Get(d, "change"));
            if (r.ok && num == 0) { r.ok = false; r.error = "Could not read the new changelist number."; }
            Deliver(cb, r, num);
        }, FailWith(cb));
    }

    void Submit(int change, const std::string& description, const std::vector<std::string>& expectedDepotFiles,
                Callback<int> cb) override {
        Enqueue([this, change, description, expectedDepotFiles, cb] {
            if (change <= 0) { Deliver(cb, ErrorResult("Cannot submit the default changelist; move files to a numbered changelist first."), 0); return; }
            if (Trim(description).empty()) { Deliver(cb, ErrorResult("A changelist description is required."), 0); return; }
            if (expectedDepotFiles.empty()) { Deliver(cb, ErrorResult("No files to commit."), 0); return; }
            const std::string n = std::to_string(change);
            // 1) read the change and check it holds exactly what the user confirmed
            CmdOutput o = RunCmd("change", {"-o", n}, true);
            if (!o.errors.empty() || o.ordered.empty()) {
                Result r = ToResult(o);
                if (r.ok) r = ErrorResult("`p4 change -o` returned no spec");
                Deliver(cb, r, 0);
                return;
            }
            const Dict& spec = o.stats.front();
            if (Get(spec, "Status") != "pending") {
                Deliver(cb, ErrorResult("Change " + n + " is not pending."), 0);
                return;
            }
            std::set<std::string> actual, expected(expectedDepotFiles.begin(), expectedDepotFiles.end());
            for (int i = 0;; ++i) {
                auto it = spec.find("Files" + std::to_string(i));
                if (it == spec.end()) break;
                std::string f = StripFilesComment(it->second);
                if (!f.empty()) actual.insert(f);
            }
            std::vector<std::string> missing, extra;
            for (auto& f : expected) if (!actual.count(f)) missing.push_back(f);
            for (auto& f : actual) if (!expected.count(f)) extra.push_back(f);
            if (!missing.empty() || !extra.empty()) {
                std::string e = "Change " + n + " on the server does not contain exactly the files you confirmed. "
                                "Nothing was submitted - check Staged and try again.";
                for (size_t i = 0; i < extra.size() && i < 20; ++i) e += "\n  also in the change: " + extra[i];
                for (size_t i = 0; i < missing.size() && i < 20; ++i) e += "\n  not in the change: " + missing[i];
                Deliver(cb, ErrorResult(e), 0);
                return;
            }
            const std::string originalDescription = Get(spec, "Description");

            // 2) update the description
            std::string form = BuildSpecForm(o.ordered.front(), {{"Description", description}}, {});
            CmdOutput in = RunCmd("change", {"-i"}, false, &form);
            Result r1 = ToResult(in);
            if (!r1.ok) { Deliver(cb, r1, 0); return; }

            // 3) submit
            CmdOutput s = RunCmd("submit", {"-c", n}, false, nullptr, true);
            Result r = ToResult(s);
            r.warnings.insert(r.warnings.begin(), r1.warnings.begin(), r1.warnings.end());
            int submitted = 0;
            // P4API-CHECK: tagged submit reports {submittedChange}; text fallback below.
            for (auto& d : s.stats)
                if (Has(d, "submittedChange")) submitted = ToInt(Get(d, "submittedChange"));
            if (!submitted) {
                static const std::regex re1(R"(renamed change (\d+) and submitted)");
                static const std::regex re2(R"(Change (\d+) submitted)");
                for (auto& line : s.infos) {
                    std::smatch m;
                    if (std::regex_search(line, m, re1) || std::regex_search(line, m, re2)) submitted = ToInt(m[1]);
                }
            }
            if (r.ok && !submitted) { r.ok = false; r.error = "Submit finished but no submitted change number was reported."; }
            if (!r.ok && !submitted) {
                // 4) failed: put the original ("[GitP4 staging] ...") description back so the
                // change is still recognised as the staging changelist.
                bool restored = false;
                CmdOutput o2 = RunCmd("change", {"-o", n}, true);
                if (o2.errors.empty() && !o2.ordered.empty() && Get(o2.stats.front(), "Status") == "pending") {
                    std::string form2 = BuildSpecForm(o2.ordered.front(), {{"Description", originalDescription}}, {});
                    CmdOutput in2 = RunCmd("change", {"-i"}, false, &form2);
                    restored = ToResult(in2).ok;
                }
                r.error += "\n(The changelist stays pending; files may remain locked until the submit succeeds or they are reverted.)";
                if (!restored) r.warnings.push_back("Could not restore the description of change " + n + ".");
            }
            Deliver(cb, r, submitted);
        }, FailWith(cb));
    }

    void SyncPreviewAt(int change, Callback<std::vector<SyncEntry>> cb) override {
        Enqueue([this, change, cb] {
            if (change <= 0) { Deliver(cb, ErrorResult("No change number given"), std::vector<SyncEntry>{}); return; }
            CmdOutput out = RunCmd("sync", {"-n", "@" + std::to_string(change)}, true);
            Deliver(cb, ToResult(out), ToSyncEntries(out));
        }, FailWith(cb));
    }
    void SyncAt(int change, Callback<std::vector<SyncEntry>> cb) override {
        Enqueue([this, change, cb] {
            // SAFETY: always a concrete change number; "@0" or a bare "@" must never reach the server.
            if (change <= 0) { Deliver(cb, ErrorResult("No change number given"), std::vector<SyncEntry>{}); return; }
            CmdOutput out = RunCmd("sync", {"@" + std::to_string(change)}, false, nullptr, false);
            Deliver(cb, ToResult(out), ToSyncEntries(out));
        }, FailWith(cb));
    }
    void Sync(Callback<std::vector<SyncEntry>> cb) override {
        Enqueue([this, cb] {
            CmdOutput out = RunCmd("sync", {}, false, nullptr, false);  // whole client
            Deliver(cb, ToResult(out), ToSyncEntries(out));
        }, FailWith(cb));
    }

    void Shelve(int change, DoneCallback cb) override {
        Enqueue([this, change, cb] {
            if (change <= 0) { DeliverDone(cb, ErrorResult("Cannot shelve the default changelist.")); return; }
            // No -r / -f: if a shelf already exists Perforce refuses instead of replacing it.
            CmdOutput out = RunCmd("shelve", {"-c", std::to_string(change)}, false, nullptr, true);
            EscalateWarnings(out);
            DeliverDone(cb, ToResult(out));
        }, FailWithDone(cb));
    }

    void Unshelve(int change, DoneCallback cb) override {
        Enqueue([this, change, cb] {
            if (change <= 0) { DeliverDone(cb, ErrorResult("Invalid changelist.")); return; }
            std::string n = std::to_string(change);
            CmdOutput out = RunCmd("unshelve", {"-s", n, "-c", n}, false, nullptr, true);
            EscalateWarnings(out);
            DeliverDone(cb, ToResult(out));
        }, FailWithDone(cb));
    }

    void DeleteShelf(int change, DoneCallback cb) override {
        Enqueue([this, change, cb] {
            if (change <= 0) { DeliverDone(cb, ErrorResult("Invalid changelist.")); return; }
            CmdOutput out = RunCmd("shelve", {"-d", "-c", std::to_string(change)}, false, nullptr, true);
            EscalateWarnings(out);
            DeliverDone(cb, ToResult(out));
        }, FailWithDone(cb));
    }

    void SetWorkspaceAllWrite(bool allWrite, DoneCallback cb) override {
        Enqueue([this, allWrite, cb] {
            CmdOutput o = RunCmd("client", {"-o"}, true);
            if (!o.errors.empty() || o.ordered.empty()) {
                Result r = ToResult(o);
                if (r.ok) r = ErrorResult("`p4 client -o` returned no spec");
                DeliverDone(cb, r);
                return;
            }
            const Dict& spec = o.stats.front();
            if (!info_.client.empty() && Get(spec, "Client") != info_.client) {
                DeliverDone(cb, ErrorResult("Unexpected client spec '" + Get(spec, "Client") + "'"));
                return;
            }
            std::istringstream ss(Get(spec, "Options"));
            std::vector<std::string> opts;
            std::string tok;
            bool changed = false;
            while (ss >> tok) {
                if (tok == "allwrite" || tok == "noallwrite") {
                    std::string want = allWrite ? "allwrite" : "noallwrite";
                    changed = changed || tok != want;
                    tok = want;
                }
                opts.push_back(tok);
            }
            if (!changed) {
                info_.clientOptions = Join(opts, " ");
                Result r;
                r.warnings.push_back(std::string("Workspace already has ") + (allWrite ? "allwrite" : "noallwrite"));
                DeliverDone(cb, r);
                return;
            }
            // P4API-CHECK: tagged View<n> values are passed back verbatim; verify view lines
            // containing spaces come back quoted (else `client -i` rejects the form - no damage).
            std::string form = BuildSpecForm(o.ordered.front(), {{"Options", Join(opts, " ")}}, {});
            CmdOutput in = RunCmd("client", {"-i"}, false, &form);
            Result r = ToResult(in);
            if (r.ok) info_.clientOptions = Join(opts, " ");
            DeliverDone(cb, r);
        }, FailWithDone(cb));
    }

    // ---- pump ---------------------------------------------------------------------
    void Pump() override {
        std::vector<OutItem> items;
        {
            std::lock_guard<std::mutex> lock(outMutex_);
            items.swap(outbox_);
        }
        for (auto& it : items) {
            if (it.fn) {
                it.fn();
            } else if (logSink_) {
                logSink_(it.line);
            }
        }
    }

    // Busy until every result has been handed to the UI: a callback still waiting in the
    // outbox may queue the next step of a chain (reopen -> shelve -> revert).
    bool Busy() const override {
        if (pending_.load() > 0) return true;
        std::lock_guard<std::mutex> lock(outMutex_);
        for (auto& it : outbox_)
            if (it.fn) return true;
        return false;
    }

private:
    struct OutItem {
        LogLine line;               // used when fn is empty
        std::function<void()> fn;   // callback invocation
    };
    using FailFn = std::function<void(const std::string&)>;
    struct Job {
        std::function<void()> run;
        FailFn fail;  // delivers an error Result to the job's callback if run() throws
    };

    // ======================= queue / outbox (any thread) ==============================
    void Enqueue(std::function<void()> job, FailFn fail) {
        ++pending_;
        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            jobs_.push_back(Job{std::move(job), std::move(fail)});
        }
        queueCv_.notify_one();
    }

    template <typename T>
    FailFn FailWith(const Callback<T>& cb) {
        return [this, cb](const std::string& msg) { Deliver(cb, ErrorResult(msg), T{}); };
    }
    FailFn FailWithDone(const DoneCallback& cb) {
        return [this, cb](const std::string& msg) { DeliverDone(cb, ErrorResult(msg)); };
    }

    void PostLog(LogLine::Kind kind, std::string text) {
        OutItem it;
        it.line.kind = kind;
        it.line.text = std::move(text);
        std::lock_guard<std::mutex> lock(outMutex_);
        outbox_.push_back(std::move(it));
    }

    void PostFn(std::function<void()> fn) {
        OutItem it;
        it.fn = std::move(fn);
        std::lock_guard<std::mutex> lock(outMutex_);
        outbox_.push_back(std::move(it));
    }

    template <typename T>
    void Deliver(const Callback<T>& cb, Result r, T value) {
        if (!cb) return;
        auto shared = std::make_shared<T>(std::move(value));
        PostFn([cb, r, shared]() { cb(r, std::move(*shared)); });
    }

    void DeliverDone(const DoneCallback& cb, Result r) {
        if (!cb) return;
        PostFn([cb, r]() { cb(r); });
    }

    static Result ErrorResult(const std::string& msg) {
        Result r;
        r.ok = false;
        r.error = msg;
        return r;
    }

    // ============================== worker thread =====================================
    void WorkerMain() {
        {
            Error e;
            P4Libraries::InitializeThread(P4LIBRARIES_INIT_ALL, &e);
        }
        for (;;) {
            Job job;
            {
                std::unique_lock<std::mutex> lock(queueMutex_);
                queueCv_.wait(lock, [this] { return stop_ || !jobs_.empty(); });
                if (stop_) break;
                job = std::move(jobs_.front());
                jobs_.pop_front();
            }
            // Any exception still delivers an error to the callback, so UI flags such as
            // "committing" or "writes in flight" are always cleared.
            std::string failure;
            try {
                job.run();
            } catch (const std::exception& ex) {
                failure = std::string("GitP4 internal error: ") + ex.what();
            } catch (...) {
                failure = "GitP4 internal error (unknown exception)";
            }
            if (!failure.empty()) {
                PostLog(LogLine::Kind::Error, failure);
                if (job.fail) {
                    try { job.fail(failure); } catch (...) {}
                }
            }
            --pending_;
        }
        Disconnect();
        Error e;
        P4Libraries::ShutdownThread(P4LIBRARIES_INIT_ALL, &e);
    }

    void Disconnect() {
        if (!client_) return;
        Error e;
        client_->Final(&e);  // errors on close are irrelevant
        client_.reset();
    }

    static std::string FmtError(const Error& e) {
        StrBuf buf;
        e.Fmt(buf, EF_PLAIN);
        return Trim(std::string(buf.Text(), (size_t)buf.Length()));
    }

    // Lazily (re)connects. On a fresh connection also runs `p4 info` once (logged) to learn
    // client name/root and whether the server is unicode, then configures the charset.
    bool EnsureConnected(std::string& err) {
        if (client_ && client_->Dropped()) {
            PostLog(LogLine::Kind::Warning, "Connection to the Perforce server was dropped; reconnecting.");
            Disconnect();
        }
        if (!client_) {
            auto c = std::make_unique<ClientApi>();
            c->SetProtocol("tag", "");  // tagged output for every command (must be before Init)
            std::string ovPort, ovClient;
            {
                std::lock_guard<std::mutex> lock(overrideMutex_);
                ovPort = overridePort_;
                ovClient = overrideClient_;
            }
            // Settings override the P4 environment. SetPort has to come before Init.
            if (!ovPort.empty()) c->SetPort(ovPort.c_str());
            if (!ovClient.empty()) c->SetClient(ovClient.c_str());
            Error e;
            c->Init(&e);
            if (e.Test()) {
                err = FmtError(e);
                std::string l = ToLower(err);
                if (Contains(l, "authenticity") || Contains(l, "trust"))
                    err += "\nThe server's SSL fingerprint is not trusted yet: connect once with P4V or run `p4 trust`.";
                else if (Contains(l, "connect to server failed"))
                    err += "\nCheck P4PORT (`p4 set P4PORT=ssl:host:port`) or your P4CONFIG file.";
                PostLog(LogLine::Kind::Error, err);
                return false;
            }
            c->SetProg("GitP4");        // after Init per clientapi.h
            c->SetVersion(GITP4_VERSION);
            client_ = std::move(c);
            if (infoKnown_ && info_.unicode) ApplyCharset();
        }
        if (!infoKnown_) {
            CmdOutput out;
            PostLog(LogLine::Kind::Command, "p4 info");
            RawRun("info", {}, nullptr, out);
            LogMessages(out);
            if (out.connectionFailed || out.stats.empty()) {
                err = out.errors.empty() ? "`p4 info` returned nothing" : Join(out.errors, "\n");
                Disconnect();
                return false;
            }
            const Dict& d = out.stats.front();
            ConnectionInfo ci;
            ci.user = Get(d, "userName");
            ci.client = Get(d, "clientName");
            ci.clientRoot = Get(d, "clientRoot");
            ci.serverAddress = std::string(client_->GetPort().Text());
            if (ci.serverAddress.empty()) ci.serverAddress = Get(d, "serverAddress");
            ci.serverVersion = Get(d, "serverVersion");
            // P4API-CHECK: confirm info keys on the real server (unicode=enabled, clientRoot).
            ci.unicode = Get(d, "unicode") == "enabled";
            if (ci.client.empty()) ci.client = std::string(client_->GetClient().Text());
            if (ci.user.empty()) ci.user = std::string(client_->GetUser().Text());
            clientValid_ = !ci.clientRoot.empty() && ci.client != "*unknown*" && !Has(d, "clientUnknown");
            ci.ignoreFile = std::string(client_->GetIgnoreFile().Text());
            info_ = ci;
            infoKnown_ = true;
            if (info_.unicode) ApplyCharset();
        }
        return true;
    }

    // Unicode server: strings we receive/send are UTF-8 (ImGui needs UTF-8); file content
    // and local file names use P4CHARSET if the user configured one, else utf8.
    void ApplyCharset() {
        std::string name = std::string(client_->GetCharset().Text());
        std::string lname = ToLower(name);
        if (lname.empty() || lname == "none" || lname == "auto") name = "utf8";
        CharSetApi::CharSet cs = CharSetApi::Lookup(name.c_str());
        if ((int)cs < 0) {
            PostLog(LogLine::Kind::Warning, "Unknown P4CHARSET '" + name + "', using utf8");
            name = "utf8";
            cs = CharSetApi::UTF_8;
        }
        // P4API-CHECK: order SetCharset -> SetTrans (P4Python does the same). Output and
        // dialog (spec forms) are forced to UTF-8; content/fnames follow P4CHARSET.
        client_->SetCharset(name.c_str());
        client_->SetTrans(CharSetApi::UTF_8, cs, cs, CharSetApi::UTF_8);
    }

    // Runs one command on the current connection without logging the command line.
    void RawRun(const std::string& cmd, const std::vector<std::string>& args, const std::string* input,
                CmdOutput& out) {
        CollectingUser ui(out, input);
        std::vector<char*> argv;
        argv.reserve(args.size());
        for (auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));  // SetArgv does not modify
        client_->SetArgv((int)argv.size(), argv.empty() ? nullptr : argv.data());
        client_->Run(cmd.c_str(), &ui);
        if (client_->Dropped()) out.connectionFailed = true;
    }

    std::string FormatCmd(const std::string& cmd, const std::vector<std::string>& args) const {
        std::string s = "p4 " + cmd;
        size_t shown = 0, hidden = 0;
        for (auto& a : args) {
            bool isPath = !a.empty() && a[0] != '-';
            if (isPath && shown >= kLogPathArgs) { ++hidden; continue; }
            if (isPath) ++shown;
            s += " " + QuoteArg(a);
        }
        if (hidden) s += " ... (+" + std::to_string(hidden) + " more)";
        return s;
    }

    void LogMessages(const CmdOutput& out, bool logRecords = false) {
        auto logAll = [this](const std::vector<std::string>& v, LogLine::Kind k) {
            size_t n = 0;
            for (auto& s : v) {
                if (n++ >= kLogMaxLines) {
                    PostLog(k, "... (" + std::to_string(v.size() - kLogMaxLines) + " more)");
                    break;
                }
                if (!s.empty()) PostLog(k, s);
            }
        };
        if (logRecords) {
            std::vector<std::string> lines;
            for (auto& d : out.stats) {
                std::string path = Get(d, "depotFile");
                if (path.empty()) continue;
                std::string rev = Get(d, "rev");
                std::string act = Get(d, "action");
                lines.push_back(path + (rev.empty() ? "" : "#" + rev) + (act.empty() ? "" : " - " + act));
            }
            logAll(lines, LogLine::Kind::Info);
        }
        logAll(out.infos, LogLine::Kind::Info);
        logAll(out.empties, LogLine::Kind::Info);
        logAll(out.warnings, LogLine::Kind::Warning);
        logAll(out.errors, LogLine::Kind::Error);
    }

    // Logs + runs a command. Retryable commands (read-only ones, and idempotent writes such as
    // edit/reopen/revert on explicit paths, where running them twice ends in the same state)
    // are retried once on a fresh connection if the connection turned out to be dead before
    // anything came back (typical after the server closed an idle connection).
    CmdOutput RunCmd(const std::string& cmd, const std::vector<std::string>& args, bool retryable,
                     const std::string* input = nullptr, bool logRecords = false) {
        std::string err;
        if (!EnsureConnected(err)) {
            PostLog(LogLine::Kind::Command, FormatCmd(cmd, args));
            LogFullPathList(args);
            CmdOutput out;
            out.errors.push_back(err);
            out.connectionFailed = true;
            PostLog(LogLine::Kind::Error, "(not run: no connection)");
            return out;
        }
        PostLog(LogLine::Kind::Command, FormatCmd(cmd, args));
        LogFullPathList(args);
        CmdOutput out;
        for (int attempt = 0; attempt < 2; ++attempt) {
            out = CmdOutput{};
            RawRun(cmd, args, input, out);
            if (!out.connectionFailed) break;
            Disconnect();
            bool nothing = out.stats.empty() && out.infos.empty() && out.warnings.empty() &&
                           out.errors.empty() && out.empties.empty() && out.data.empty();
            if (retryable && nothing && attempt == 0 && EnsureConnected(err)) {
                PostLog(LogLine::Kind::Warning, "Connection lost; retrying " + FormatCmd(cmd, args));
                continue;
            }
            if (out.errors.empty()) out.errors.push_back("Connection to the Perforce server was lost.");
            break;
        }
        LogMessages(out, logRecords);
        return out;
    }

    // The command line in the log shows the first kLogPathArgs paths; the full list follows as
    // Info lines so the log always says exactly which files a command touched.
    void LogFullPathList(const std::vector<std::string>& args) {
        std::vector<std::string> paths;
        for (size_t i = 0; i < args.size(); ++i) {
            const std::string& a = args[i];
            if (a.empty() || a[0] == '-') continue;
            if (i > 0 && (args[i - 1] == "-c" || args[i - 1] == "-s" || args[i - 1] == "-m")) continue;  // option values
            paths.push_back(a);
        }
        if (paths.size() <= kLogPathArgs) return;
        constexpr size_t kPerLine = 10;
        for (size_t i = 0; i < paths.size(); i += kPerLine) {
            std::string line = "  files " + std::to_string(i + 1) + "-" +
                               std::to_string(std::min(paths.size(), i + kPerLine)) + " of " +
                               std::to_string(paths.size()) + ":";
            for (size_t j = i; j < paths.size() && j < i + kPerLine; ++j) line += " " + QuoteArg(paths[j]);
            PostLog(LogLine::Kind::Info, line);
        }
    }

    // Splits huge path lists into several commands; aggregates the outputs. Local paths are
    // escaped here (see the PATH CONTRACT in IP4Backend.h).
    CmdOutput RunBatched(const std::string& cmd, const std::vector<std::string>& fixedArgs,
                         const std::vector<std::string>& paths, bool retryable, bool logRecords = false) {
        CmdOutput all;
        for (size_t i = 0; i < paths.size(); i += kBatchSize) {
            std::vector<std::string> args = fixedArgs;
            size_t end = std::min(paths.size(), i + kBatchSize);
            for (size_t j = i; j < end; ++j) args.push_back(EscapeLocalPath(paths[j]));
            CmdOutput part = RunCmd(cmd, args, retryable, nullptr, logRecords);
            bool stop = part.connectionFailed;
            all.Append(std::move(part));
            if (stop) break;
        }
        return all;
    }

    // edit/add/delete/reconcile/reopen on an explicit path list. All of them are idempotent
    // (running them again on the same files ends in the same state), so they may be retried
    // once after a dropped connection.
    void SimpleWrite(const char* cmd, std::vector<std::string> fixedArgs, const std::vector<std::string>& paths,
                     DoneCallback cb) {
        std::string c = cmd;
        Enqueue([this, c, fixedArgs, paths, cb] {
            // SAFETY: never run these without paths (e.g. bare `p4 reconcile` = whole workspace).
            if (paths.empty()) { DeliverDone(cb, ErrorResult("No files given for p4 " + c)); return; }
            CmdOutput out = RunBatched(c, fixedArgs, paths, true, true);
            EscalateWarnings(out);
            DeliverDone(cb, ToResult(out));
        }, FailWithDone(cb));
    }

    // Some per-file refusals arrive as warnings but mean "this file was NOT opened/changed",
    // e.g. "//x - can't edit exclusive file already opened", "//x - can't add existing file".
    // Plain notices such as "//x - also opened by bob@ws" / "... but locked by" stay warnings
    // (the open did happen).
    static void EscalateWarnings(CmdOutput& out) {
        std::vector<std::string> keep;
        for (auto& w : out.warnings) {
            std::string l = ToLower(w);
            bool fatal = Contains(l, " - can't ") || Contains(l, "exclusive file already opened");
            (fatal ? out.errors : keep).push_back(w);
        }
        out.warnings.swap(keep);
    }

    static Result ToResult(const CmdOutput& out) {
        Result r;
        r.ok = out.errors.empty() && !out.connectionFailed;
        r.error = Join(out.errors, "\n");
        if (!r.ok && r.error.empty()) r.error = "Perforce command failed.";
        r.warnings = out.warnings;
        return r;
    }

    // ================================ parsing =========================================
    std::string ClientScope() const { return "//" + info_.client + "/..."; }

    static std::vector<std::string> ChangeArgs(int change, bool defaultExplicit) {
        if (change > 0) return {"-c", std::to_string(change)};
        if (defaultExplicit) return {"-c", "default"};
        return {};
    }

    static int ParseChange(const std::string& s) { return s == "default" ? 0 : ToInt(s); }

    // //<client>/a/b.cpp -> <root>\a\b.cpp ; local paths are returned unchanged.
    std::string ToLocal(const std::string& p) const {
        std::string prefix = "//" + info_.client + "/";
        if (p.compare(0, 2, "//") != 0) return p;
        if (info_.client.empty() || info_.clientRoot.empty() || p.compare(0, prefix.size(), prefix) != 0) return {};
        std::string rel = UnescapeP4(p.substr(prefix.size()));
        std::string root = info_.clientRoot;
#ifdef _WIN32
        const char sep = '\\';
        std::replace(rel.begin(), rel.end(), '/', '\\');
#else
        const char sep = '/';
#endif
        if (!root.empty() && root.back() != '\\' && root.back() != '/') root += sep;
        return root + rel;
    }

    FileEntry FromFstat(const Dict& d) const {
        FileEntry f;
        f.depotPath = Get(d, "depotFile");
        f.localPath = ToLocal(Get(d, "clientFile"));
        if (f.localPath.empty()) f.localPath = ToLocal(Get(d, "path"));
        f.opened = Has(d, "action");
        if (f.opened) {
            f.action = FileActionFromP4(Get(d, "action"));
            f.change = ParseChange(Get(d, "change"));
        }
        const std::string& headType = Get(d, "headType");
        f.fileType = Has(d, "type") ? Get(d, "type") : headType;
        f.haveRev = ToInt(Get(d, "haveRev"));
        f.headRev = ToInt(Get(d, "headRev"));
        for (int i = 0;; ++i) {
            auto it = d.find("otherOpen" + std::to_string(i));
            if (it == d.end()) break;
            f.otherOpen.push_back(it->second);
        }
        f.exclusive = HasLockModifier(f.fileType) || HasLockModifier(headType);
        f.otherLock = Has(d, "otherLock") || Has(d, "otherLock0") || (f.exclusive && !f.otherOpen.empty());
        f.lockedByMe = Has(d, "ourLock") || (f.exclusive && f.opened);
        f.unresolved = Has(d, "unresolved");
        const std::string& headAction = Get(d, "headAction");
        bool headDeleted = headAction == "delete" || headAction == "move/delete";
        f.needsSync = f.headRev > f.haveRev && !(headDeleted && f.haveRev == 0);
        return f;
    }

    std::vector<SyncEntry> ToSyncEntries(const CmdOutput& out) const {
        std::vector<SyncEntry> v;
        for (auto& d : out.stats) {
            if (!Has(d, "depotFile")) continue;  // skip summary records
            SyncEntry e;
            e.depotPath = Get(d, "depotFile");
            e.localPath = ToLocal(Get(d, "clientFile"));
            e.rev = ToInt(Get(d, "rev"));
            e.action = Get(d, "action");
            v.push_back(std::move(e));
        }
        return v;
    }

    std::vector<FileEntry> ParseReconcile(const CmdOutput& out) const {
        std::vector<FileEntry> files;
        for (auto& d : out.stats) {
            if (!Has(d, "depotFile") && !Has(d, "clientFile")) continue;
            FileEntry f;
            f.depotPath = Get(d, "depotFile");
            f.localPath = ToLocal(Get(d, "clientFile"));
            f.action = FileActionFromP4(Get(d, "action"));
            f.fileType = Get(d, "type");
            f.haveRev = ToInt(Get(d, "workRev"), ToInt(Get(d, "haveRev")));
            f.exclusive = HasLockModifier(f.fileType);
            files.push_back(std::move(f));
        }
        // Fallback if a server reports untagged text lines instead of records:
        // "//depot/a.cpp#3 - opened for edit" / "... - reconcile to add".
        if (out.stats.empty()) {
            static const std::regex re(R"(^(//.+?)(?:#\d+)? - (?:opened for|reconcile to) (add|edit|delete)\b)");
            for (auto& line : out.infos) {
                std::smatch m;
                if (!std::regex_search(line, m, re)) continue;
                FileEntry f;
                f.depotPath = m[1];
                f.localPath = ToLocal(f.depotPath);
                f.action = FileActionFromP4(m[2]);
                files.push_back(std::move(f));
            }
        }
        return files;
    }

    static ChangeDetail ParseDescribe(const CmdOutput& out) {
        ChangeDetail cd;
        for (auto& d : out.stats) {
            if (!Has(d, "change")) continue;
            cd.change = ToChangelist(d);
            for (int i = 0;; ++i) {
                std::string n = std::to_string(i);
                auto it = d.find("depotFile" + n);
                if (it == d.end()) break;
                DescribedFile f;
                f.depotPath = it->second;
                f.rev = ToInt(Get(d, ("rev" + n).c_str()));
                f.action = FileActionFromP4(Get(d, ("action" + n).c_str()));
                f.fileType = Get(d, ("type" + n).c_str());
                cd.files.push_back(std::move(f));
            }
            break;
        }
        return cd;
    }

    static Changelist ToChangelist(const Dict& d) {
        Changelist c;
        c.number = ToInt(Get(d, "change"));
        c.user = Get(d, "user");
        c.client = Get(d, "client");
        c.description = Get(d, "desc");
        c.time = ToInt64(Get(d, "time"));
        c.status = Get(d, "status");
        return c;
    }

    // ================================== state =========================================
    // queue
    std::mutex queueMutex_;
    std::condition_variable queueCv_;
    std::deque<Job> jobs_;
    bool stop_ = false;
    std::atomic<int> pending_{0};
    std::thread worker_;

    // outbox (worker -> UI)
    mutable std::mutex outMutex_;
    std::vector<OutItem> outbox_;

    // UI thread only
    std::function<void(const LogLine&)> logSink_;
    std::mutex overrideMutex_;
    std::string overridePort_, overrideClient_;  // from Git4V settings; empty = P4 environment

    // worker thread only
    std::unique_ptr<ClientApi> client_;
    ConnectionInfo info_;
    bool infoKnown_ = false;
    bool clientValid_ = false;
};

}  // namespace

std::unique_ptr<IP4Backend> CreateP4Backend() { return std::make_unique<P4Backend>(); }

}  // namespace gitp4

// Fake Perforce server + workspace. Follows the IP4Backend threading contract: every call is
// queued to one worker thread (FIFO), callbacks and log lines are delivered from Pump().
#include "mock/MockBackend.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <deque>
#include <map>
#include <mutex>
#include <sstream>
#include <set>
#include <thread>

namespace gitp4 {

namespace {

const char* kDepotRoot = "//_262667/";
const char* kLocalRoot = "F:\\BUAS\\Perforce\\";
const char* kUser = "leon";
const char* kClient = "leon_DESKTOP_262667";

std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string NormLocal(const std::string& p) {
    std::string s = Lower(p);
    std::replace(s.begin(), s.end(), '/', '\\');
    return s;
}
std::string DepotToLocal(const std::string& depot) {
    std::string rel = depot.substr(std::string(kDepotRoot).size());
    std::replace(rel.begin(), rel.end(), '/', '\\');
    return kLocalRoot + rel;
}
std::string LocalToDepot(const std::string& local) {
    std::string root = kLocalRoot;
    if (NormLocal(local).rfind(NormLocal(root), 0) != 0) return "";
    std::string rel = local.substr(root.size());
    std::replace(rel.begin(), rel.end(), '\\', '/');
    return kDepotRoot + rel;
}
std::string BaseName(const std::string& p) {
    size_t s = p.find_last_of("/\\");
    std::string n = s == std::string::npos ? p : p.substr(s + 1);
    size_t d = n.find('.');
    return d == std::string::npos ? n : n.substr(0, d);
}
bool EndsWith(const std::string& s, const char* e) {
    std::string x(e);
    return s.size() >= x.size() && s.compare(s.size() - x.size(), x.size(), x) == 0;
}

// ---- fake file contents ------------------------------------------------------------------
std::string GenHeader(const std::string& name) {
    std::ostringstream o;
    o << "#pragma once\n#include <vector>\n#include \"Engine/Math.h\"\n\n";
    o << "// " << name << " - part of the Block B game project\n";
    o << "class " << name << "\n{\npublic:\n";
    o << "    " << name << "();\n    ~" << name << "();\n\n";
    o << "    void Update(float deltaTime);\n    void Draw() const;\n";
    o << "    void Reset();\n\n";
    o << "    const Vec2& GetPosition() const { return m_position; }\n";
    o << "    void SetPosition(const Vec2& p) { m_position = p; }\n\n";
    o << "private:\n";
    o << "    Vec2 m_position{0.0f, 0.0f};\n    Vec2 m_velocity{0.0f, 0.0f};\n";
    o << "    float m_speed = 3.0f;\n    int m_health = 100;\n    bool m_active = true;\n";
    o << "};\n";
    return o.str();
}

std::string GenSource(const std::string& name) {
    std::ostringstream o;
    o << "#include \"" << name << ".h\"\n#include \"Engine/Input.h\"\n#include \"Engine/Renderer.h\"\n\n";
    o << name << "::" << name << "()\n{\n    Reset();\n}\n\n";
    o << name << "::~" << name << "() = default;\n\n";
    o << "void " << name << "::Reset()\n{\n    m_position = {0.0f, 0.0f};\n    m_velocity = {0.0f, 0.0f};\n";
    o << "    m_health = 100;\n    m_active = true;\n}\n\n";
    o << "void " << name << "::Update(float deltaTime)\n{\n    if (!m_active)\n        return;\n\n";
    o << "    const float gravity = 9.81f;\n    m_velocity.y += gravity * deltaTime;\n";
    o << "    m_position += m_velocity * deltaTime * m_speed;\n\n";
    o << "    if (m_position.y > 720.0f)\n    {\n        m_position.y = 720.0f;\n        m_velocity.y = 0.0f;\n    }\n";
    for (int i = 0; i < 12; ++i) {
        o << "\n    // step " << i << ": keep " << Lower(name) << " inside the level bounds\n";
        o << "    if (m_position.x < " << i * 10 << ".0f) m_position.x += 0.5f;\n";
    }
    o << "}\n\nvoid " << name << "::Draw() const\n{\n    if (!m_active)\n        return;\n";
    o << "    Renderer::DrawSprite(\"" << Lower(name) << "\", m_position);\n}\n";
    return o.str();
}

std::string GenText(const std::string& path) {
    if (EndsWith(path, ".md"))
        return "# Block B - Metal Slug style shooter\n\nBuild with Visual Studio 2022 (x64, Debug/Release).\n\n"
               "## Controls\n- A/D: move\n- Space: jump\n- J: shoot\n\n## Team\nleon, jan, sanne, tim\n";
    if (EndsWith(path, ".ini"))
        return "[Window]\nWidth=1280\nHeight=720\nFullscreen=0\n\n[Audio]\nMaster=0.8\nMusic=0.5\nSfx=0.9\n";
    if (EndsWith(path, ".h")) return GenHeader(BaseName(path));
    return GenSource(BaseName(path));
}

std::string GenBinary(const std::string& path, int rev) {
    std::string s;
    if (EndsWith(path, ".png")) s = std::string("\x89PNG\r\n\x1a\n", 8);
    else if (EndsWith(path, ".fbx")) s = "Kaydara FBX Binary  ";
    else s = "UASSET";
    s.push_back('\0');
    for (int i = 0; i < 4000 + rev * 97; ++i) s.push_back(static_cast<char>((i * 31 + rev * 7) & 0xFF));
    return s;
}

// Deterministic edit of a text: changes a value, inserts and removes a few lines.
std::string Tweak(const std::string& text, int seed) {
    std::vector<std::string> lines;
    std::istringstream in(text);
    std::string l;
    while (std::getline(in, l)) lines.push_back(l);
    if (lines.size() < 6) {
        lines.push_back("; tweak " + std::to_string(seed));
    } else {
        size_t a = (static_cast<size_t>(seed) * 7) % (lines.size() / 2) + 2;
        lines[a] += "  // tuned (" + std::to_string(seed) + ")";
        size_t b = lines.size() / 2 + (static_cast<size_t>(seed) % 3);
        lines.insert(lines.begin() + static_cast<long>(b),
                     {"    // TODO(" + std::to_string(seed) + "): clean this up after the playtest",
                      "    m_speed = " + std::to_string(3 + seed % 4) + ".5f;"});
        size_t c = lines.size() * 3 / 4;
        if (c < lines.size() && lines[c].find('}') == std::string::npos) lines.erase(lines.begin() + static_cast<long>(c));
    }
    std::string out;
    for (auto& x : lines) out += x + "\n";
    return out;
}

struct MFile {
    std::string depot, local, type;
    bool exclusive = false;
    std::vector<std::string> revs;  // content of rev i+1
    bool headDeleted = false;
    int have = 0;
    bool onDisk = true;
    std::string disk;
    bool opened = false;
    FileAction action = FileAction::Unknown;
    int change = 0;
    bool unresolved = false;
    std::string moveFrom;  // MoveAdd: depot path of the move/delete half
    std::vector<std::string> otherOpen;
    bool otherLock = false;
    int head() const { return static_cast<int>(revs.size()); }
    bool binary() const { return type.find("binary") != std::string::npos; }
};

struct ShelvedFile {
    std::string depot;
    FileAction action;
    std::string content;
};

class MockBackend final : public IP4Backend {
public:
    explicit MockBackend(const MockOptions& o) : opts_(o), clientOptions_(o.clientOptions) {
        Seed();
        worker_ = std::thread([this] { WorkerLoop(); });
    }
    ~MockBackend() override {
        {
            std::lock_guard<std::mutex> lk(qm_);
            stop_ = true;
        }
        qcv_.notify_all();
        if (worker_.joinable()) worker_.join();
    }

    void SetLogSink(std::function<void(const LogLine&)> sink) override { sink_ = std::move(sink); }

    // ---- connection ------------------------------------------------------------------
    void SetConnectionOverride(const std::string& port, const std::string& client) override {
        overridePort_ = port;
        overrideClient_ = client;
    }

    void ListWorkspaces(Callback<std::vector<WorkspaceInfo>> cb) override {
        Enqueue(std::string("p4 clients -u ") + kUser, [cb, this]() {
            std::vector<WorkspaceInfo> v;
            v.push_back({kClient, "F:\\BUAS\\Perforce", "MOCK-PC"});
            v.push_back({"old_laptop_workspace", "D:\\work\\p4", "OLD-LAPTOP"});
            return Deliver(cb, Result{}, v);
        });
    }

    void Connect(Callback<ConnectionInfo> cb) override {
        Enqueue("p4 info (+ p4 client -o)", [this, cb]() {
            ConnectionInfo ci;
            Result r;
            if (opts_.firstRun && overridePort_.empty()) {
                r.ok = false;
                r.error = "Connect to server failed; check $P4PORT.\nP4PORT is not set.";
            } else if (opts_.firstRun && !firstRunLoggedIn_) {
                firstRunLoggedIn_ = true;  // "logs in" after the first Retry
                r.ok = false;
                r.error = "Not logged in - log in with P4V or run `p4 login`";
                ci.serverAddress = overridePort_;
                ci.user = kUser;
                ci.loggedIn = false;
            } else if (opts_.firstRun && overrideClient_ != kClient && overrideClient_ != "old_laptop_workspace") {
                r.ok = false;
                r.error = "Workspace '" + (overrideClient_.empty() ? std::string("*unknown*") : overrideClient_) +
                          "' is not known to the server.";
                ci.serverAddress = overridePort_;
                ci.user = kUser;
                ci.client = overrideClient_;
                ci.loggedIn = true;
                ci.clientValid = false;
            } else if (opts_.connectFails) {
                r.ok = false;
                r.error = "Connect to server failed; check $P4PORT.\nTCP connect to ssl:perforce.buas.nl:1666 failed.";
            } else {
                ci.user = kUser;
                ci.client = kClient;
                ci.clientRoot = "F:\\BUAS\\Perforce";
                ci.serverAddress = overridePort_.empty() ? "ssl:perforce.buas.nl:1666" : overridePort_;
                if (!overrideClient_.empty()) ci.client = overrideClient_;
                ci.serverVersion = "P4D/LINUX26X86_64/2024.2/2680123 (mock)";
                ci.unicode = true;
                ci.loggedIn = opts_.loggedIn;
                ci.ignoreFile = "p4ignore.txt";
                ci.clientOptions = clientOptions_;
            }
            return Deliver(cb, r, ci);
        });
    }

    // ---- read-only -------------------------------------------------------------------
    void GetOpened(Callback<std::vector<FileEntry>> cb) override {
        Enqueue("p4 opened -C " + std::string(kClient), [this, cb]() {
            std::vector<FileEntry> v;
            for (auto& kv : files_)
                if (kv.second.opened) v.push_back(Entry(kv.second));
            return Deliver(cb, Result{}, v);
        });
    }

    void ReconcilePreview(Callback<std::vector<FileEntry>> cb) override {
        Enqueue("p4 reconcile -n -m F:\\BUAS\\Perforce\\...", [this, cb]() {
            std::vector<FileEntry> v;
            for (auto& kv : files_) {
                FileEntry e;
                if (ReconcileOne(kv.second, e)) v.push_back(e);
            }
            for (auto& kv : untracked_) {
                FileEntry e;
                e.localPath = kv.second.first;
                e.depotPath = LocalToDepot(kv.second.first);
                e.action = FileAction::Add;
                v.push_back(e);
            }
            return Deliver(cb, Result{}, v);
        });
    }

    void ReconcilePreviewPaths(const std::vector<std::string>& paths, Callback<std::vector<FileEntry>> cb) override {
        Enqueue("p4 reconcile -n -m " + Join(paths), [this, paths, cb]() {
            std::vector<FileEntry> v;
            for (auto& p : paths) {
                MFile* f = Find(p);
                FileEntry e;
                if (f) {
                    if (ReconcileOne(*f, e)) v.push_back(e);
                    continue;
                }
                auto u = untracked_.find(NormLocal(p));
                if (u == untracked_.end()) continue;
                e.localPath = u->second.first;
                e.depotPath = LocalToDepot(u->second.first);
                e.action = FileAction::Add;
                v.push_back(e);
            }
            return Deliver(cb, Result{}, v);
        });
    }

    void DiffChanged(const std::vector<std::string>& paths, Callback<std::vector<FileEntry>> cb) override {
        Enqueue("p4 diff -se " + Join(paths), [this, paths, cb]() {
            std::vector<FileEntry> v;
            Result r;
            if (Dropped("diff", r)) return Deliver(cb, r, v);
            for (auto& p : paths) {
                MFile* f = Find(p);
                if (!f || f->opened || f->have <= 0 || !f->onDisk) continue;
                if (f->disk == f->revs[static_cast<size_t>(f->have - 1)]) continue;
                FileEntry e;
                e.depotPath = f->depot;
                e.localPath = f->local;
                e.haveRev = f->have;
                e.fileType = f->type;
                v.push_back(e);
            }
            return Deliver(cb, r, v);
        });
    }

    void Fstat(const std::vector<std::string>& paths, Callback<std::vector<FileEntry>> cb) override {
        Enqueue("p4 fstat " + Join(paths), [this, paths, cb]() {
            std::vector<FileEntry> v;
            Result r;
            for (auto& p : paths) {
                MFile* f = Find(p);
                if (f && f->head() > 0) v.push_back(Entry(*f));
                else r.warnings.push_back(p + " - no such file(s).");
            }
            return Deliver(cb, r, v);
        });
    }

    void SyncPreview(Callback<std::vector<SyncEntry>> cb) override {
        Enqueue("p4 sync -n", [this, cb]() { return Deliver(cb, Result{}, Incoming()); });
    }

    // Revision a file had at submitted change `change`: the newest revision named by a submitted
    // change <= it (0 = the file didn't exist yet / was deleted there).
    int RevAt(const MFile& f, int change) const {
        int best = 0, bestChange = -1;
        for (const auto& d : submitted_) {
            if (d.change.number > change) continue;
            for (const auto& df : d.files) {
                if (df.depotPath != f.depot || d.change.number < bestChange) continue;
                bestChange = d.change.number;
                best = df.action == FileAction::Delete ? 0 : std::min(df.rev, f.head());
            }
        }
        return best;
    }
    std::vector<std::pair<MFile*, int>> PlanSyncAt(int change, std::vector<SyncEntry>& entries) {
        std::vector<std::pair<MFile*, int>> plan;
        for (auto& kv : files_) {
            MFile& f = kv.second;
            if (f.head() == 0) continue;
            const int target = RevAt(f, change);
            if (target == f.have) continue;
            SyncEntry s;
            s.depotPath = f.depot;
            s.localPath = f.local;
            s.rev = target;
            s.action = target == 0 ? "deleted" : (f.have == 0 ? "added" : "updated");
            entries.push_back(s);
            plan.emplace_back(&f, target);
        }
        return plan;
    }
    void SyncPreviewAt(int change, Callback<std::vector<SyncEntry>> cb) override {
        Enqueue("p4 sync -n @" + std::to_string(change), [this, change, cb]() {
            std::vector<SyncEntry> entries;
            PlanSyncAt(change, entries);
            return Deliver(cb, Result{}, entries);
        });
    }
    void SyncAt(int change, Callback<std::vector<SyncEntry>> cb) override {
        Enqueue("p4 sync @" + std::to_string(change), [this, change, cb]() {
            std::vector<SyncEntry> entries;
            auto plan = PlanSyncAt(change, entries);
            Result r;
            std::vector<SyncEntry> done;
            for (size_t i = 0; i < plan.size(); ++i) {
                MFile* f = plan[i].first;
                const int target = plan[i].second;
                if (f->opened) {  // sync never replaces a file you have checked out
                    r.warnings.push_back(f->depot + " - is opened and not being changed");
                    continue;
                }
                const bool locallyChanged = f->have > 0 && f->onDisk && f->disk != f->revs[static_cast<size_t>(f->have - 1)];
                if (locallyChanged && !Clobber()) {
                    AddErr(r, "Can't clobber writable file " + f->local);
                    continue;
                }
                f->have = target;
                f->onDisk = target > 0;
                f->disk = target > 0 ? f->revs[static_cast<size_t>(target - 1)] : std::string();
                done.push_back(entries[i]);
            }
            return Deliver(cb, r, done);
        });
    }

    void GetSubmittedChanges(int max, Callback<std::vector<Changelist>> cb) override {
        Enqueue("p4 changes -l -s submitted -m " + std::to_string(max) + " //" + std::string(kClient) + "/...",
                [this, max, cb]() {
                    std::vector<Changelist> v;
                    for (auto& d : submitted_) {
                        if (static_cast<int>(v.size()) >= max) break;
                        v.push_back(d.change);
                    }
                    return Deliver(cb, Result{}, v);
                });
    }

    void GetHaveFiles(Callback<std::vector<FileEntry>> cb) override {
        Enqueue("p4 have //" + std::string(kClient) + "/...", [this, cb]() {
            std::vector<FileEntry> v;
            for (auto& kv : files_) {
                const MFile& f = kv.second;
                if (f.have <= 0 || !f.onDisk) continue;
                FileEntry e;
                e.depotPath = f.depot;
                e.localPath = f.local;
                e.haveRev = f.have;
                v.push_back(e);
            }
            return Deliver(cb, Result{}, v);
        });
    }

    void GetHaveChange(Callback<int> cb) override {
        Enqueue("p4 changes -m 1 //" + std::string(kClient) + "/...#have", [this, cb]() {
            int best = 0;
            for (const auto& d : submitted_)
                for (const auto& df : d.files) {
                    auto it = files_.find(df.depotPath);
                    if (it != files_.end() && it->second.have > 0 && df.rev == it->second.have) best = std::max(best, d.change.number);
                }
            return Deliver(cb, Result{}, best);
        });
    }

    void GetPendingChanges(Callback<std::vector<Changelist>> cb) override {
        Enqueue("p4 changes -l -s pending -c " + std::string(kClient), [this, cb]() {
            std::vector<Changelist> v;
            for (auto it = pending_.rbegin(); it != pending_.rend(); ++it) v.push_back(it->second);
            return Deliver(cb, Result{}, v);
        });
    }

    void Describe(int change, Callback<ChangeDetail> cb) override {
        Enqueue("p4 describe -s " + std::to_string(change), [this, change, cb]() {
            for (auto& d : submitted_)
                if (d.change.number == change) return Deliver(cb, Result{}, d);
            auto it = pending_.find(change);
            if (it != pending_.end()) {
                ChangeDetail d;
                d.change = it->second;
                for (auto& kv : files_)
                    if (kv.second.opened && kv.second.change == change)
                        d.files.push_back({kv.first, kv.second.have, kv.second.action, kv.second.type});
                return Deliver(cb, Result{}, d);
            }
            return Deliver(cb, Err("Change " + std::to_string(change) + " unknown."), ChangeDetail{});
        });
    }

    void DescribeShelved(int change, Callback<ChangeDetail> cb) override {
        Enqueue("p4 describe -S -s " + std::to_string(change), [this, change, cb]() {
            auto it = pending_.find(change);
            if (it == pending_.end())
                return Deliver(cb, Err("Change " + std::to_string(change) + " unknown."), ChangeDetail{});
            ChangeDetail d;
            d.change = it->second;
            auto sh = shelves_.find(change);
            if (sh != shelves_.end())
                for (auto& s : sh->second) d.files.push_back({s.depot, 1, s.action, "text"});
            return Deliver(cb, Result{}, d);
        });
    }

    void PrintHave(const std::string& path, Callback<std::string> cb) override {
        Enqueue("p4 print -q " + path + "#have", [this, path, cb]() {
            MFile* f = Find(path);
            if (!f) return Deliver(cb, Err(path + " - no such file(s)."), std::string());
            if (f->have <= 0) return Deliver(cb, Result{}, std::string());
            return Deliver(cb, Result{}, f->revs[static_cast<size_t>(f->have - 1)]);
        });
    }

    void PrintRev(const std::string& depotPath, int rev, Callback<std::string> cb) override {
        Enqueue("p4 print -q " + depotPath + "#" + std::to_string(rev), [this, depotPath, rev, cb]() {
            MFile* f = Find(depotPath);
            if (!f || rev < 1 || rev > f->head())
                return Deliver(cb, Err(depotPath + "#" + std::to_string(rev) + " - no such file(s)."), std::string());
            return Deliver(cb, Result{}, f->revs[static_cast<size_t>(rev - 1)]);
        });
    }

    void CheckIgnored(const std::vector<std::string>& localPaths,
                      Callback<std::vector<std::string>> cb) override {
        Enqueue("p4 ignores -i (" + std::to_string(localPaths.size()) + " paths)", [this, localPaths, cb]() {
            std::vector<std::string> ignored;
            for (const auto& p : localPaths)
                if (MockIgnored(p)) ignored.push_back(p);
            return Deliver(cb, Result{}, std::move(ignored));
        });
    }

    // ---- writes ----------------------------------------------------------------------
    void Edit(const std::vector<std::string>& paths, int change, DoneCallback cb) override {
        Enqueue("p4 edit -c " + ChangeArg(change) + " " + Join(paths), [this, paths, change, cb]() {
            Result r;
            if (!CheckChange(change, r)) return DeliverDone(cb, r);
            if (Dropped("edit", r)) return DeliverDone(cb, r);
            for (auto& p : paths) {
                if (Faulted("edit", p, r)) continue;
                MFile* f = Find(p);
                if (!f || f->head() == 0) { AddErr(r, p + " - file(s) not on client."); continue; }
                if (f->opened) { r.warnings.push_back(p + " - currently opened for " + ToString(f->action)); continue; }
                if (f->exclusive && f->otherLock) {
                    AddErr(r, f->depot + " - can't edit exclusive file already opened by " + Who(*f));
                    continue;
                }
                f->opened = true;
                f->action = FileAction::Edit;
                f->change = change;
            }
            return DeliverDone(cb, r);
        });
    }

    void Add(const std::vector<std::string>& paths, int change, DoneCallback cb) override {
        Enqueue("p4 add -c " + ChangeArg(change) + " " + Join(paths), [this, paths, change, cb]() {
            Result r;
            if (!CheckChange(change, r)) return DeliverDone(cb, r);
            for (auto& p : paths)
                if (!OpenAdd(p, change)) AddErr(r, p + " - can't add (already in depot or missing).");
            return DeliverDone(cb, r);
        });
    }

    void Delete(const std::vector<std::string>& paths, int change, DoneCallback cb) override {
        Enqueue("p4 delete -c " + ChangeArg(change) + " " + Join(paths), [this, paths, change, cb]() {
            Result r;
            if (!CheckChange(change, r)) return DeliverDone(cb, r);
            for (auto& p : paths) {
                MFile* f = Find(p);
                if (!f || f->head() == 0 || f->opened) { AddErr(r, p + " - can't delete."); continue; }
                f->opened = true;
                f->action = FileAction::Delete;
                f->change = change;
                f->onDisk = false;
            }
            return DeliverDone(cb, r);
        });
    }

    void Reconcile(const std::vector<std::string>& paths, int change, DoneCallback cb) override {
        Enqueue("p4 reconcile -c " + ChangeArg(change) + " " + Join(paths), [this, paths, change, cb]() {
            Result r;
            if (!CheckChange(change, r)) return DeliverDone(cb, r);
            for (auto& p : paths) {
                if (OpenAdd(p, change)) continue;
                MFile* f = Find(p);
                if (!f || f->opened) { r.warnings.push_back(p + " - no file(s) to reconcile."); continue; }
                if (f->exclusive && f->otherLock) {
                    AddErr(r, f->depot + " - can't edit exclusive file already opened by " + Who(*f));
                    continue;
                }
                if (!f->onDisk) {
                    f->opened = true; f->action = FileAction::Delete; f->change = change;
                } else if (f->disk != f->revs[static_cast<size_t>(f->have - 1)]) {
                    f->opened = true; f->action = FileAction::Edit; f->change = change;
                } else {
                    r.warnings.push_back(p + " - no file(s) to reconcile.");
                }
            }
            return DeliverDone(cb, r);
        });
    }

    void Revert(const std::vector<std::string>& paths, int change, bool keepFiles,
                Callback<std::vector<std::string>> cb) override {
        std::string cmd = std::string("p4 revert") + (keepFiles ? " -k" : "") +
                          (change > 0 ? " -c " + std::to_string(change) : std::string()) + " " + Join(paths);
        Enqueue(cmd, [this, paths, change, keepFiles, cb]() {
            Result r;
            std::vector<std::string> reverted;
            if (Dropped("revert", r)) return Deliver(cb, r, reverted);
            for (auto& p : paths) {
                if (Faulted("revert", p, r)) continue;
                MFile* f = Find(p);
                if (!f || !f->opened || (change > 0 && f->change != change)) {
                    r.warnings.push_back(p + " - file(s) not opened on this client.");
                    continue;
                }
                reverted.push_back(f->depot);
                if (f->action == FileAction::MoveAdd && !f->moveFrom.empty()) {
                    // reverting either half of a move reverts both
                    MFile* from = Find(f->moveFrom);
                    if (from) {
                        if (!keepFiles) { from->onDisk = true; from->disk = from->revs[static_cast<size_t>(from->have - 1)]; }
                        from->opened = false; from->action = FileAction::Unknown; from->change = 0;
                        reverted.push_back(from->depot);
                    }
                    if (keepFiles) {
                        untracked_[NormLocal(f->local)] = {f->local, f->disk};
                    }
                    files_.erase(f->depot);  // without -k the file at the new name is removed
                    continue;
                }
                RevertFile(*f, keepFiles);
            }
            // files that were opened for add and reverted are untracked again
            for (auto it = files_.begin(); it != files_.end();) {
                if (it->second.head() == 0 && !it->second.opened) {
                    untracked_[NormLocal(it->second.local)] = {it->second.local, it->second.disk};
                    it = files_.erase(it);
                } else {
                    ++it;
                }
            }
            return Deliver(cb, r, reverted);
        });
    }

    void RestoreHave(const std::vector<std::string>& paths, Callback<std::vector<std::string>> cb) override {
        Enqueue("p4 sync -f " + Join(paths), [this, paths, cb]() {
            Result r;
            std::vector<std::string> restored;
            if (Dropped("sync", r)) return Deliver(cb, r, restored);
            for (auto& p : paths) {
                if (Faulted("sync", p, r)) continue;
                MFile* f = Find(p);
                if (!f || f->opened || f->have <= 0) {
                    r.warnings.push_back(p + " - nothing to restore.");
                    continue;
                }
                f->disk = f->revs[static_cast<size_t>(f->have - 1)];
                f->onDisk = true;
                restored.push_back(f->depot);
            }
            return Deliver(cb, r, restored);
        });
    }

    void RevertUnchanged(const std::vector<std::string>& paths, Callback<std::vector<std::string>> cb) override {
        Enqueue("p4 revert -a " + Join(paths), [this, paths, cb]() {
            Result r;
            std::vector<std::string> reverted;
            if (Dropped("revert", r)) return Deliver(cb, r, reverted);
            for (auto& p : paths) {
                MFile* f = Find(p);
                if (!f || !f->opened || f->action != FileAction::Edit || f->have <= 0 || !f->onDisk) continue;
                if (f->disk != f->revs[static_cast<size_t>(f->have - 1)]) continue;  // really changed: keep
                reverted.push_back(f->depot);
                RevertFile(*f, false);
            }
            return Deliver(cb, r, reverted);
        });
    }

    void Reopen(const std::vector<std::string>& paths, int change, DoneCallback cb) override {
        Enqueue("p4 reopen -c " + ChangeArg(change) + " " + Join(paths), [this, paths, change, cb]() {
            Result r;
            if (!CheckChange(change, r)) return DeliverDone(cb, r);
            if (Dropped("reopen", r)) return DeliverDone(cb, r);
            for (auto& p : paths) {
                if (Faulted("reopen", p, r)) continue;
                MFile* f = Find(p);
                if (!f || !f->opened) { AddErr(r, p + " - file(s) not opened on this client."); continue; }
                f->change = change;
            }
            return DeliverDone(cb, r);
        });
    }

    void CreateChange(const std::string& description, Callback<int> cb) override {
        Enqueue("p4 change -i", [this, description, cb]() {
            Changelist c;
            c.number = nextChange_++;
            c.user = kUser;
            c.client = kClient;
            c.description = description;
            c.time = Now();
            c.status = "pending";
            pending_[c.number] = c;
            return Deliver(cb, Result{}, c.number);
        });
    }

    void Submit(int change, const std::string& description, const std::vector<std::string>& expected,
                Callback<int> cb) override {
        Enqueue("p4 change -o " + std::to_string(change) + " (check files) + p4 submit -c " + std::to_string(change),
                [this, change, description, expected, cb]() {
            auto pit = pending_.find(change);
            if (pit == pending_.end()) return Deliver(cb, Err("Change " + std::to_string(change) + " unknown."), 0);
            {
                std::set<std::string> want(expected.begin(), expected.end()), have;
                for (auto& kv : files_)
                    if (kv.second.opened && kv.second.change == change) have.insert(kv.first);
                if (want != have)
                    return Deliver(cb, Err("Change " + std::to_string(change) +
                                           " on the server does not contain exactly the files you confirmed. "
                                           "Nothing was submitted."), 0);
            }
            {
                Result r;
                if (Dropped("submit", r)) return Deliver(cb, r, 0);
            }
            if (shelves_.count(change) && !shelves_[change].empty())
                return Deliver(cb, Err("Change " + std::to_string(change) +
                                       " has shelved files associated with it and can't be submitted."), 0);
            std::vector<MFile*> in;
            for (auto& kv : files_)
                if (kv.second.opened && kv.second.change == change) in.push_back(&kv.second);
            if (in.empty()) return Deliver(cb, Err("No files to submit."), 0);
            for (MFile* f : in) {
                if (f->otherLock) return Deliver(cb, Err(f->depot + " - locked by " + Who(*f) + "\nSubmit aborted."), 0);
                if (f->unresolved || (f->action == FileAction::Edit && f->have < f->head()))
                    return Deliver(cb, Err("Merges still pending -- use 'resolve' to merge files.\n" + f->depot +
                                           " - must resolve before submitting"), 0);
            }
            ChangeDetail d;
            d.change = pit->second;
            d.change.number = nextChange_++;  // p4 renumbers on submit
            d.change.description = description;
            d.change.time = Now();
            d.change.status = "submitted";
            for (MFile* f : in) {
                if (f->action == FileAction::Delete) {
                    f->revs.push_back("");
                    f->headDeleted = true;
                } else {
                    f->revs.push_back(f->disk);
                    f->headDeleted = false;
                }
                f->have = f->head();
                d.files.push_back({f->depot, f->head(), f->action, f->type});
                f->opened = false;
                f->action = FileAction::Unknown;
                f->change = 0;
            }
            submitted_.insert(submitted_.begin(), d);
            pending_.erase(pit);
            return Deliver(cb, Result{}, d.change.number);
        });
    }

    void Sync(Callback<std::vector<SyncEntry>> cb) override {
        Enqueue("p4 sync", [this, cb]() {
            std::vector<SyncEntry> done = Incoming();
            Result r;
            for (auto& s : done) {
                MFile* f = Find(s.depotPath);
                if (!f) continue;
                if (f->opened) {
                    f->have = f->head();
                    f->unresolved = true;
                    r.warnings.push_back(f->depot + " - must resolve #" + std::to_string(f->head()) + " before submitting");
                    continue;
                }
                const bool locallyChanged = f->have > 0 && f->onDisk && f->disk != f->revs[static_cast<size_t>(f->have - 1)];
                if (locallyChanged && !Clobber()) {
                    AddErr(r, "Can't clobber writable file " + f->local);
                    continue;
                }
                f->have = f->head();
                f->disk = f->revs.back();
                f->onDisk = !f->headDeleted;
            }
            return Deliver(cb, r, done);
        });
    }

    void Shelve(int change, DoneCallback cb) override {
        Enqueue("p4 shelve -c " + std::to_string(change), [this, change, cb]() {
            Result r;
            if (Dropped("shelve", r)) return DeliverDone(cb, r);
            if (shelves_.count(change) && !shelves_[change].empty())
                return DeliverDone(cb, Err("Change " + std::to_string(change) +
                                           " files already shelved; use -f to overwrite."));
            std::vector<ShelvedFile> v;
            for (auto& kv : files_) {
                if (!kv.second.opened || kv.second.change != change) continue;
                if (Faulted("shelve", kv.first, r)) continue;
                v.push_back({kv.first, kv.second.action, kv.second.disk});
            }
            if (v.empty() && r.ok) return DeliverDone(cb, Err("No files to shelve."));
            if (!v.empty()) shelves_[change] = v;
            return DeliverDone(cb, r);
        });
    }

    void Unshelve(int change, DoneCallback cb) override {
        Enqueue("p4 unshelve -s " + std::to_string(change) + " -c " + std::to_string(change), [this, change, cb]() {
            Result r;
            if (Dropped("unshelve", r)) return DeliverDone(cb, r);
            auto it = shelves_.find(change);
            if (it == shelves_.end() || it->second.empty())
                return DeliverDone(cb, Err("Change " + std::to_string(change) + " - no shelved files."));
            for (auto& s : it->second) {
                if (Faulted("unshelve", s.depot, r)) continue;
                MFile* f = Find(s.depot);
                if (f && f->opened) { AddErr(r, s.depot + " - can't unshelve (already opened)"); continue; }
                if (f && f->exclusive && f->otherLock) {
                    AddErr(r, s.depot + " - can't unshelve exclusive file already opened by " + Who(*f));
                    continue;
                }
                if (f && f->have > 0 && f->onDisk && f->disk != f->revs[static_cast<size_t>(f->have - 1)] && !Clobber()) {
                    AddErr(r, "Can't clobber writable file " + f->local);
                    continue;
                }
                if (!f) {
                    OpenAdd(DepotToLocal(s.depot), change);
                    f = Find(s.depot);
                    if (!f) {
                        MFile nf;
                        nf.depot = s.depot;
                        nf.local = DepotToLocal(s.depot);
                        nf.type = "text";
                        files_[s.depot] = nf;
                        f = &files_[s.depot];
                    }
                }
                f->opened = true;
                f->action = s.action;
                f->change = change;
                f->disk = s.content;
                f->onDisk = s.action != FileAction::Delete;
            }
            return DeliverDone(cb, r);
        });
    }

    void DeleteShelf(int change, DoneCallback cb) override {
        Enqueue("p4 shelve -d -c " + std::to_string(change), [this, change, cb]() {
            Result r;
            if (Dropped("shelve -d", r)) return DeliverDone(cb, r);
            auto it = shelves_.find(change);
            if (it == shelves_.end() || it->second.empty())
                return DeliverDone(cb, Err("No shelved files in changelist to delete."));
            shelves_.erase(it);
            return DeliverDone(cb, r);
        });
    }

    void SetWorkspaceAllWrite(bool allWrite, DoneCallback cb) override {
        Enqueue(std::string("p4 client -o | (Options: ") + (allWrite ? "allwrite" : "noallwrite") + ") | p4 client -i",
                [this, allWrite, cb]() {
                    clientOptions_ = SetClientOption(clientOptions_, "allwrite", "noallwrite", allWrite);
                    return DeliverDone(cb, Result{});
                });
    }

    // ---- pump ------------------------------------------------------------------------
    void Pump() override {
        std::deque<std::function<void()>> ready;
        {
            std::lock_guard<std::mutex> lk(om_);
            ready.swap(out_);
        }
        for (auto& f : ready) f();
    }

    bool Busy() const override {
        std::lock_guard<std::mutex> lk(qm_);
        std::lock_guard<std::mutex> lk2(om_);
        return !jobs_.empty() || running_ || !out_.empty();
    }

    // ---- fake disk access (UI thread) ----------------------------------------------------
    bool ReadLocal(const std::string& path, std::string& out) {
        std::lock_guard<std::mutex> lk(sm_);
        auto u = untracked_.find(NormLocal(path));
        if (u != untracked_.end()) { out = u->second.second; return true; }
        MFile* f = Find(path);
        if (!f || !f->onDisk) return false;
        out = f->disk;
        return true;
    }
    void AddFault(const MockFault& f) {
        std::lock_guard<std::mutex> lk(sm_);
        faults_.push_back(f);
    }
    void ClearFaults() {
        std::lock_guard<std::mutex> lk(sm_);
        faults_.clear();
    }
    void OpenForMove(const std::string& fromDepot, const std::string& toLocal, int change) {
        std::lock_guard<std::mutex> lk(sm_);
        MFile* from = Find(fromDepot);
        if (!from) return;
        MFile to;
        to.local = toLocal;
        to.depot = LocalToDepot(toLocal);
        to.type = from->type;
        to.exclusive = from->exclusive;
        to.disk = from->disk;
        to.onDisk = true;
        to.opened = true;
        to.action = FileAction::MoveAdd;
        to.change = change;
        to.moveFrom = from->depot;
        from->opened = true;
        from->action = FileAction::MoveDelete;
        from->change = change;
        from->onDisk = false;
        files_[to.depot] = to;
    }
    void WriteLocal(const std::string& path, const std::string& content) {
        std::lock_guard<std::mutex> lk(sm_);
        MFile* f = Find(path);
        if (f) { f->disk = content; f->onDisk = true; return; }
        untracked_[NormLocal(path)] = {path, content};
    }

private:
    using Delivery = std::function<void()>;

    template <typename T>
    Delivery Deliver(const Callback<T>& cb, const Result& r, T value) {
        // Only commands are logged here; the UI reports errors/warnings with context.
        if (!cb) return {};
        return [cb, r, value]() { cb(r, value); };
    }
    Delivery DeliverDone(const DoneCallback& cb, const Result& r) {
        if (!cb) return {};
        return [cb, r]() { cb(r); };
    }

    void PostLog(LogLine::Kind kind, const std::string& text) {
        LogLine l;
        l.kind = kind;
        l.text = text;
        std::lock_guard<std::mutex> lk(om_);
        out_.push_back([this, l]() { if (sink_) sink_(l); });
    }

    void Enqueue(const std::string& cmd, std::function<Delivery()> job) {
        {
            std::lock_guard<std::mutex> lk(qm_);
            jobs_.push_back({cmd, std::move(job)});
        }
        qcv_.notify_one();
    }

    void WorkerLoop() {
        for (;;) {
            std::pair<std::string, std::function<Delivery()>> job;
            {
                std::unique_lock<std::mutex> lk(qm_);
                qcv_.wait(lk, [this] { return stop_ || !jobs_.empty(); });
                if (stop_) return;
                job = std::move(jobs_.front());
                jobs_.pop_front();
                running_ = true;
            }
            PostLog(LogLine::Kind::Command, job.first);
            if (opts_.delayMs > 0) std::this_thread::sleep_for(std::chrono::milliseconds(opts_.delayMs));
            Delivery d;
            {
                std::lock_guard<std::mutex> lk(sm_);
                d = job.second();
            }
            {
                std::lock_guard<std::mutex> lk(om_);
                if (d) out_.push_back(std::move(d));
            }
            {
                std::lock_guard<std::mutex> lk(qm_);
                running_ = false;
            }
        }
    }

    // ---- helpers (worker thread, sm_ held) -------------------------------------------
    static int64_t Now() { return static_cast<int64_t>(std::time(nullptr)); }
    static Result Err(const std::string& e) { Result r; r.ok = false; r.error = e; return r; }
    static void AddErr(Result& r, const std::string& e) {
        r.ok = false;
        r.error += (r.error.empty() ? "" : "\n") + e;
    }
    static std::string ChangeArg(int c) { return c == 0 ? std::string("default") : std::to_string(c); }
    static std::string Join(const std::vector<std::string>& v) {
        std::string s;
        for (size_t i = 0; i < v.size() && i < 6; ++i) s += (i ? " " : "") + v[i];
        if (v.size() > 6) s += " ... (" + std::to_string(v.size()) + " files)";
        return s;
    }
    static std::string Who(const MFile& f) { return f.otherOpen.empty() ? std::string("another user") : f.otherOpen[0]; }

    bool Clobber() const { return HasClientOption(clientOptions_, "clobber"); }

    // Whole-command connection drop. sm_ held.
    bool Dropped(const std::string& cmd, Result& r) {
        for (auto& f : faults_) {
            if (f.kind != MockFault::Kind::Drop || f.cmd != cmd || f.times == 0) continue;
            if (f.times > 0) --f.times;
            r = Err("Connection to the Perforce server was lost.");
            return true;
        }
        return false;
    }
    // Per-file refusal / silent skip. Returns true if the file must be skipped. sm_ held.
    bool Faulted(const std::string& cmd, const std::string& path, Result& r) {
        for (auto& f : faults_) {
            if (f.kind == MockFault::Kind::Drop || f.cmd != cmd || f.times == 0) continue;
            if (!f.pathContains.empty() && path.find(f.pathContains) == std::string::npos) continue;
            if (f.times > 0) --f.times;
            if (f.kind == MockFault::Kind::Refuse) AddErr(r, path + " - can't " + cmd + " (refused by the mock)");
            return true;
        }
        return false;
    }

    // reconcile -n for one depot file (not opened). sm_ held.
    bool ReconcileOne(const MFile& f, FileEntry& e) const {
        if (f.opened || f.have == 0 || f.headDeleted) return false;
        if (!f.onDisk) {
            e = Entry(f);
            e.action = FileAction::Delete;
            return true;
        }
        if (f.disk != f.revs[static_cast<size_t>(f.have - 1)]) {
            e = Entry(f);
            e.action = FileAction::Edit;
            return true;
        }
        return false;
    }

    bool CheckChange(int change, Result& r) {
        if (change == 0 || pending_.count(change)) return true;
        AddErr(r, "Change " + std::to_string(change) + " unknown.");
        return false;
    }

    MFile* Find(const std::string& path) {
        if (path.rfind("//", 0) == 0) {
            std::string lp = Lower(path);
            for (auto& kv : files_)
                if (Lower(kv.first) == lp) return &kv.second;
            return nullptr;
        }
        std::string n = NormLocal(path);
        for (auto& kv : files_)
            if (NormLocal(kv.second.local) == n) return &kv.second;
        return nullptr;
    }

    bool OpenAdd(const std::string& path, int change) {
        auto it = untracked_.find(NormLocal(path));
        if (it == untracked_.end()) {
            // depot syntax for an untracked file?
            if (path.rfind("//", 0) == 0) it = untracked_.find(NormLocal(DepotToLocal(path)));
            if (it == untracked_.end()) return false;
        }
        MFile f;
        f.local = it->second.first;
        f.depot = LocalToDepot(f.local);
        f.type = EndsWith(Lower(f.local), ".png") || EndsWith(Lower(f.local), ".fbx") ? "binary+l" : "text";
        f.exclusive = f.type.find("+l") != std::string::npos;
        f.disk = it->second.second;
        f.onDisk = true;
        f.opened = true;
        f.action = FileAction::Add;
        f.change = change;
        untracked_.erase(it);
        files_[f.depot] = f;
        return true;
    }

    void RevertFile(MFile& f, bool keepFiles) {
        if (f.action == FileAction::Add && f.head() == 0) {
            f.opened = false;  // stays on disk, becomes untracked (handled by caller)
        } else if (keepFiles) {
            f.opened = false;  // -k: the local file stays exactly as it is
        } else {
            f.disk = f.have > 0 ? f.revs[static_cast<size_t>(f.have - 1)] : std::string();
            f.onDisk = f.have > 0;
            f.opened = false;
        }
        f.action = FileAction::Unknown;
        f.change = 0;
        f.unresolved = false;
    }

    std::vector<SyncEntry> Incoming() {
        std::vector<SyncEntry> v;
        for (auto& kv : files_) {
            const MFile& f = kv.second;
            if (f.head() == 0 || f.have >= f.head()) continue;
            SyncEntry s;
            s.depotPath = f.depot;
            s.localPath = f.local;
            s.rev = f.head();
            s.action = f.headDeleted ? "deleted" : (f.have == 0 ? "added" : "updated");
            v.push_back(s);
        }
        return v;
    }

    FileEntry Entry(const MFile& f) const {
        FileEntry e;
        e.depotPath = f.depot;
        e.localPath = f.local;
        e.action = f.opened ? f.action : FileAction::Unknown;
        e.fileType = f.type;
        e.haveRev = f.have;
        e.headRev = f.head();
        e.change = f.opened ? f.change : 0;
        e.opened = f.opened;
        e.exclusive = f.exclusive;
        e.lockedByMe = f.opened && f.exclusive;
        e.otherLock = f.otherLock;
        e.otherOpen = f.otherOpen;
        e.unresolved = f.unresolved;
        e.needsSync = f.have < f.head();
        return e;
    }

    // ---- fake project --------------------------------------------------------------------
    void Seed() {
        struct Def { const char* path; const char* type; };
        const Def defs[] = {
            {"Game/src/Player.cpp", "text"},        {"Game/src/Player.h", "text"},
            {"Game/src/Enemy.cpp", "text"},         {"Game/src/Enemy.h", "text"},
            {"Game/src/Weapon.cpp", "text"},        {"Game/src/Weapon.h", "text"},
            {"Game/src/Camera.cpp", "text"},        {"Game/src/Camera.h", "text"},
            {"Game/src/GameState.h", "text"},       {"Game/src/Level.cpp", "text"},
            {"Game/src/main.cpp", "text"},          {"Game/src/Physics/Collision.cpp", "text"},
            {"Game/src/Physics/Collision.h", "text"}, {"Game/src/Physics/OldCollision.cpp", "text"},
            {"Engine/Renderer.cpp", "text"},        {"Engine/Renderer.h", "text"},
            {"Game/README.md", "text"},             {"Game/config/settings.ini", "text"},
            {"Game/Content/Characters/Hero.fbx", "binary+l"},
            {"Game/Content/Characters/Hero_Diffuse.png", "binary+l"},
            {"Game/Content/Characters/Enemy_Grunt.fbx", "binary+l"},
            {"Game/Content/Maps/Level1.umap", "binary+l"},
            {"Game/Content/UI/MainMenu.uasset", "binary+l"},
        };
        std::vector<std::string> order;
        for (const Def& d : defs) {
            MFile f;
            f.depot = std::string(kDepotRoot) + d.path;
            f.local = DepotToLocal(f.depot);
            f.type = d.type;
            f.exclusive = f.type.find("+l") != std::string::npos;
            files_[f.depot] = f;
            order.push_back(f.depot);
        }
        auto addRev = [this](MFile& f) {
            if (f.binary()) f.revs.push_back(GenBinary(f.depot, f.head() + 1));
            else if (f.revs.empty()) f.revs.push_back(GenText(f.depot));
            else f.revs.push_back(Tweak(f.revs.back(), f.head() * 13 + static_cast<int>(f.depot.size())));
        };

        const char* users[] = {"jan.devries", "sanne.bakker", "tim.vos", "leon"};
        const char* clients[] = {"JAN-LAPTOP", "SANNE-DESKTOP", "TIM-PC", kClient};
        const char* msgs[] = {
            "Player movement: add coyote time",          "Fix enemy getting stuck on slopes",
            "Weapon recoil + muzzle flash",              "Camera follows player with smoothing",
            "Hero model: fix UVs on the left arm",       "Level 1 blockout pass 2",
            "Collision: swept AABB for bullets",         "Main menu layout + button hover states",
            "Settings.ini: audio volumes",               "Refactor GameState into its own header",
            "Renderer: batch sprite draws",              "Grunt enemy idle/walk anims",
            "Remove debug prints",                       "README: build instructions",
            "Fix crash when restarting the level",       "Tune jump height after playtest",
        };
        const int total = 64;
        uint32_t rng = 12345;
        auto next = [&rng]() { rng = rng * 1103515245u + 12345u; return (rng >> 16) & 0x7FFF; };
        const int64_t now = Now();
        int number = 1001;
        for (int i = 0; i < total; ++i, ++number) {
            ChangeDetail d;
            d.change.number = number;
            int u = static_cast<int>(next() % 4);
            d.change.user = users[u];
            d.change.client = clients[u];
            d.change.status = "submitted";
            d.change.time = now - static_cast<int64_t>(total - i) * 9 * 3600 - static_cast<int64_t>(next() % 3000);
            std::vector<std::string> touched;
            if (i == 0) {
                d.change.description = "Initial project setup\n\nVisual Studio solution, engine skeleton and first assets.";
                touched = order;
            } else if (i >= total - 2) {
                // the newest two: teammates' changes this workspace doesn't have yet (Pull (3))
                d.change.user = i == total - 1 ? "jan.devries" : "sanne.bakker";
                d.change.client = i == total - 1 ? "JAN-LAPTOP" : "SANNE-DESKTOP";
                d.change.description = i == total - 1 ? "Level 1: new platforms + weapon balance pass"
                                                      : "README: add controls section";
                if (i == total - 1) touched = {std::string(kDepotRoot) + "Game/Content/Maps/Level1.umap",
                                               std::string(kDepotRoot) + "Game/src/Weapon.cpp"};
                else touched = {std::string(kDepotRoot) + "Game/README.md"};
            } else {
                d.change.description = msgs[next() % (sizeof(msgs) / sizeof(msgs[0]))];
                if (next() % 3 == 0) d.change.description += "\n\nTested in Debug and Release.";
                int n = 1 + static_cast<int>(next() % 3);
                for (int k = 0; k < n; ++k) {
                    const std::string& p = order[next() % order.size()];
                    if (std::find(touched.begin(), touched.end(), p) == touched.end()) touched.push_back(p);
                }
            }
            for (auto& p : touched) {
                MFile& f = files_[p];
                addRev(f);
                d.files.push_back({p, f.head(), f.head() == 1 ? FileAction::Add : FileAction::Edit, f.type});
            }
            if (i < total - 2) {
                for (auto& p : touched) files_[p].have = files_[p].head();
            }
            submitted_.insert(submitted_.begin(), d);
        }
        for (auto& kv : files_) {
            MFile& f = kv.second;
            if (f.have == 0) f.have = f.head();
            f.disk = f.revs[static_cast<size_t>(f.have - 1)];
        }
        nextChange_ = number + 10;

        auto F = [this](const char* rel) -> MFile& { return files_[std::string(kDepotRoot) + rel]; };
        auto open = [](MFile& f, FileAction a, int change) { f.opened = true; f.action = a; f.change = change; };

        // a "[GitP4 staging]" changelist left over from an earlier session + one made in P4V
        Changelist staging{number, kUser, kClient,
                           "[GitP4 staging] Files staged in GitP4. This description is replaced by your commit message.",
                           now - 3600, "pending"};
        Changelist p4v{number + 1, kUser, kClient, "WIP: camera shake tweaks\n\nNot ready yet.", now - 7200, "pending"};
        pending_[staging.number] = staging;
        pending_[p4v.number] = p4v;

        // opened in the default changelist
        open(F("Game/src/Player.cpp"), FileAction::Edit, 0);
        F("Game/src/Player.cpp").disk = Tweak(F("Game/src/Player.cpp").disk, 77);
        F("Game/src/Player.cpp").otherOpen = {"sanne.bakker@SANNE-DESKTOP"};
        open(F("Game/src/Player.h"), FileAction::Edit, 0);
        F("Game/src/Player.h").disk = Tweak(F("Game/src/Player.h").disk, 5);
        open(F("Game/src/Weapon.cpp"), FileAction::Edit, 0);  // also changed on the server (Pull overlap)
        F("Game/src/Weapon.cpp").disk = Tweak(F("Game/src/Weapon.cpp").disk, 41);
        open(F("Game/Content/UI/MainMenu.uasset"), FileAction::Edit, 0);
        F("Game/Content/UI/MainMenu.uasset").disk = GenBinary("x.uasset", 99);
        // staged
        open(F("Game/src/GameState.h"), FileAction::Edit, staging.number);
        F("Game/src/GameState.h").disk = Tweak(F("Game/src/GameState.h").disk, 3);
        // P4V changelist
        open(F("Game/src/Camera.cpp"), FileAction::Edit, p4v.number);
        F("Game/src/Camera.cpp").disk = Tweak(F("Game/src/Camera.cpp").disk, 19);

        // exclusive file a teammate has checked out
        F("Game/Content/Characters/Hero.fbx").otherOpen = {"jan.devries@JAN-LAPTOP"};
        F("Game/Content/Characters/Hero.fbx").otherLock = true;

        // changed on disk but not checked out (allwrite workflow)
        F("Game/src/Enemy.cpp").disk = Tweak(F("Game/src/Enemy.cpp").disk, 11);
        F("Game/Content/Characters/Enemy_Grunt.fbx").disk = GenBinary("x.fbx", 42);
        F("Game/src/Physics/OldCollision.cpp").onDisk = false;
        std::string shotgun = DepotToLocal(std::string(kDepotRoot) + "Game/src/Weapons/Shotgun.cpp");
        untracked_[NormLocal(shotgun)] = {shotgun, GenSource("Shotgun")};
        std::string shotgunH = DepotToLocal(std::string(kDepotRoot) + "Game/src/Weapons/Shotgun.h");
        untracked_[NormLocal(shotgunH)] = {shotgunH, GenHeader("Shotgun")};

        // marked for add earlier, but now matched by the ignore rules (stuck adds)
        for (const char* rel : {"Game/.vs/Game/v17/.suo", "Game/Saved/Logs/Game.log"}) {
            std::string local = DepotToLocal(std::string(kDepotRoot) + rel);
            untracked_[NormLocal(local)] = {local, "generated file\n"};
            OpenAdd(local, 0);
        }
    }

    static bool MockIgnored(const std::string& path) {
        std::string l = Lower(path);
        return l.find("\\.vs\\") != std::string::npos || l.find("\\saved\\") != std::string::npos ||
               EndsWith(l, ".log");
    }

    MockOptions opts_;
    std::function<void(const LogLine&)> sink_;

    std::thread worker_;
    mutable std::mutex qm_;
    std::condition_variable qcv_;
    std::deque<std::pair<std::string, std::function<Delivery()>>> jobs_;
    bool running_ = false;
    bool stop_ = false;

    mutable std::mutex om_;
    std::deque<std::function<void()>> out_;

    std::mutex sm_;  // guards everything below
    std::map<std::string, MFile> files_;                                   // by depot path
    std::map<std::string, std::pair<std::string, std::string>> untracked_; // norm local -> (local, content)
    std::map<int, Changelist> pending_;
    std::vector<ChangeDetail> submitted_;  // newest first
    std::map<int, std::vector<ShelvedFile>> shelves_;
    int nextChange_ = 2000;
    std::string clientOptions_;
    std::string overridePort_, overrideClient_;
    bool firstRunLoggedIn_ = false;
    std::vector<MockFault> faults_;
};

}  // namespace

std::unique_ptr<IP4Backend> CreateMockBackend() { return CreateMockBackendEx(MockOptions{}); }

std::unique_ptr<IP4Backend> CreateMockBackendEx(const MockOptions& opts) {
    return std::make_unique<MockBackend>(opts);
}

bool IsMockBackend(const IP4Backend* b) { return dynamic_cast<const MockBackend*>(b) != nullptr; }

bool MockReadLocalFile(IP4Backend* b, const std::string& localPath, std::string& out) {
    auto* m = dynamic_cast<MockBackend*>(b);
    return m && m->ReadLocal(localPath, out);
}

void MockWriteLocalFile(IP4Backend* b, const std::string& localPath, const std::string& content) {
    if (auto* m = dynamic_cast<MockBackend*>(b)) m->WriteLocal(localPath, content);
}

void MockAddFault(IP4Backend* b, const MockFault& f) {
    if (auto* m = dynamic_cast<MockBackend*>(b)) m->AddFault(f);
}

void MockClearFaults(IP4Backend* b) {
    if (auto* m = dynamic_cast<MockBackend*>(b)) m->ClearFaults();
}

void MockOpenForMove(IP4Backend* b, const std::string& fromDepot, const std::string& toLocal, int change) {
    if (auto* m = dynamic_cast<MockBackend*>(b)) m->OpenForMove(fromDepot, toLocal, change);
}

}  // namespace gitp4

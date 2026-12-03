// Read-only smoke test for the real backend: connects and runs only read commands.
#include <chrono>
#include <cstdio>
#include <thread>
#include "core/IP4Backend.h"

using namespace gitp4;

int main() {
    auto be = CreateP4Backend();
    be->SetLogSink([](const LogLine& l) { std::printf("[log] %s\n", l.text.c_str()); });
    int pending = 0;
    auto wait = [&] { while (pending > 0) { be->Pump(); std::this_thread::sleep_for(std::chrono::milliseconds(10)); } };
    auto err = [](const char* what, const Result& r) {
        std::printf("== %s: %s %s (%zu warnings)\n", what, r.ok ? "OK" : "FAIL", r.error.c_str(), r.warnings.size());
    };
    bool connected = false;
    ++pending;
    be->Connect([&](const Result& r, ConnectionInfo ci) {
        err("connect", r); --pending; connected = r.ok;
        std::printf("   ignoreFile=%s\n", ci.ignoreFile.c_str());
        std::printf("   user=%s client=%s root=%s server=%s unicode=%d loggedIn=%d\n", ci.user.c_str(),
                    ci.client.c_str(), ci.clientRoot.c_str(), ci.serverAddress.c_str(), ci.unicode, ci.loggedIn);
    });
    wait();
    if (!connected) return 1;
    ++pending;
    be->GetOpened([&](const Result& r, std::vector<FileEntry> v) {
        err("opened", r); --pending;
        std::vector<std::string> adds;
        for (auto& f : v) {
            std::printf("   %-10s cl=%d excl=%d other=%zu %s\n", ToString(f.action), f.change, f.exclusive,
                        f.otherOpen.size(), f.depotPath.c_str());
            if (f.action == FileAction::Add) adds.push_back(f.localPath);
        }
        ++pending;
        be->CheckIgnored(adds, [&, adds](const Result& r2, std::vector<std::string> ign) {
            err("ignores", r2); --pending;
            std::printf("   %zu of %zu opened adds are ignored\n", ign.size(), adds.size());
            for (auto& p : ign) std::printf("   ignored: %s\n", p.c_str());
        });
    });
    ++pending;
    be->GetPendingChanges([&](const Result& r, std::vector<Changelist> v) {
        err("pending", r); --pending;
        for (auto& c : v) std::printf("   %d %s\n", c.number, c.description.substr(0, 60).c_str());
    });
    ++pending;
    be->GetSubmittedChanges(5, [&](const Result& r, std::vector<Changelist> v) {
        err("submitted", r); --pending;
        for (auto& c : v) std::printf("   %d %s %s\n", c.number, c.user.c_str(), c.description.substr(0, 60).c_str());
        if (!v.empty()) {
            ++pending;
            be->Describe(v[0].number, [&](const Result& r2, ChangeDetail d) {
                err("describe", r2); --pending;
                for (auto& f : d.files) std::printf("   %s#%d %s %s\n", f.depotPath.c_str(), f.rev, ToString(f.action), f.fileType.c_str());
            });
        }
    });
    ++pending;
    be->SyncPreview([&](const Result& r, std::vector<SyncEntry> v) { err("sync -n", r); --pending; std::printf("   %zu files behind\n", v.size()); });
    auto t0 = std::chrono::steady_clock::now();
    ++pending;
    be->ReconcilePreview([&](const Result& r, std::vector<FileEntry> v) {
        err("reconcile -n", r); --pending;
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        std::printf("   %zu changed-not-opened files (%lld ms)\n", v.size(), (long long)ms);
        for (size_t i = 0; i < v.size() && i < 10; ++i) std::printf("   %s %s\n", ToString(v[i].action), v[i].localPath.c_str());
    });
    wait();
    return 0;
}

// Mock Perforce backend with fake data for a student game project. Used by `gitp4 --mock`,
// for UI work without a server, and by the headless UI test.
#pragma once
#include <memory>
#include <string>

#include "core/IP4Backend.h"

namespace gitp4 {

struct MockOptions {
    int delayMs = 20;        // simulated server latency per command (on the worker thread)
    bool loggedIn = true;    // false -> Connect reports loggedIn=false
    bool connectFails = false;
    // Demo of a fresh install: Connect fails until a server address is set, asks to log in once
    // (the first Connect after the address is set), then needs a known workspace name.
    bool firstRun = false;
    // Workspace Options reported by Connect (client spec). Tests flip "clobber" / "allwrite".
    std::string clientOptions = "noallwrite noclobber nocompress unlocked nomodtime normdir";
};

// Fault injection for tests: makes the mock behave like a real server that refuses files,
// silently skips them, or drops the connection.
struct MockFault {
    enum class Kind {
        Refuse,  // matching files are refused with a per-file error (command still runs for others)
        Silent,  // matching files are skipped without any message (e.g. shelve that missed a file)
        Drop,    // the whole command fails ("connection lost") and changes nothing
    } kind = Kind::Refuse;
    std::string cmd;            // "reopen", "shelve", "unshelve", "revert", "edit", "submit", ...
    std::string pathContains;   // empty = every file (Drop ignores it)
    int times = -1;             // how many commands it applies to; -1 = until cleared
};
void MockAddFault(IP4Backend* b, const MockFault& f);
void MockClearFaults(IP4Backend* b);
// Opens `fromDepot` for move/delete and a new file `toLocal` for move/add (like `p4 move`).
void MockOpenForMove(IP4Backend* b, const std::string& fromDepot, const std::string& toLocal, int change);

std::unique_ptr<IP4Backend> CreateMockBackendEx(const MockOptions& opts);

// True if `b` was created by CreateMockBackend / CreateMockBackendEx.
bool IsMockBackend(const IP4Backend* b);
// The mock's fake workspace disk (thread-safe). Returns false if the file doesn't "exist".
bool MockReadLocalFile(IP4Backend* b, const std::string& localPath, std::string& out);
// Simulates the user saving a file in an editor (creates it if needed). Thread-safe.
void MockWriteLocalFile(IP4Backend* b, const std::string& localPath, const std::string& content);

}  // namespace gitp4

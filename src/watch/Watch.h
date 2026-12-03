// "No manual checkout": watch the workspace, decide what to do with changed files.
#pragma once
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/Types.h"

namespace gitp4 {

// .p4ignore / P4IGNORE matcher (Perforce syntax: like .gitignore - '#' comments, '!' negation,
// '*', '**', '?', trailing '/' = directory, leading '/' = anchored to the ignore file's dir).
class P4Ignore {
public:
    // Loads every ignore file named `fileName` (default ".p4ignore") found from `root` downward.
    // Missing files are fine. Always ignores nothing by default except what files say.
    void Load(const std::string& root, const std::string& fileName = ".p4ignore");
    // Adds patterns as if they were in a file located in `baseDir`.
    void AddPatterns(const std::string& baseDir, const std::vector<std::string>& lines);
    // absPath: absolute native path under root.
    bool IsIgnored(const std::string& absPath, bool isDirectory = false) const;

private:
    struct Rule;
    std::vector<std::shared_ptr<Rule>> rules_;
};

// Recursive directory watcher. On Windows: ReadDirectoryChangesW on a background thread.
// On other platforms: a no-op implementation (Start returns false) so the code compiles.
class FileWatcher {
public:
    FileWatcher();
    ~FileWatcher();
    FileWatcher(const FileWatcher&) = delete;
    FileWatcher& operator=(const FileWatcher&) = delete;

    bool Start(const std::string& root);  // false if unsupported / failed
    void Stop();
    bool Running() const;
    // Returns absolute paths of files changed (created/modified/renamed/removed) since the last
    // call, de-duplicated, and only once they have been quiet for `debounceMs`
    // (editors write files in several steps). Directories are not reported.
    std::vector<std::string> PollChanges(int debounceMs = 400);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// What the app should do about one changed file.
struct CheckoutDecision {
    enum class Kind {
        Ignore,          // ignored by .p4ignore, outside root, or already opened by me
        AutoEdit,        // candidate for p4 edit (in the depot, not exclusive or nobody else has it).
                         // The caller must still confirm the content differs (p4 diff -se).
        AutoEditLocked,  // exclusive (+l) file nobody else has: p4 edit now to grab the lock
        Conflict,        // exclusive (+l) file someone else has opened, or that is out of date
                         // (needsSync: the edit can't be merged) -> warn the user loudly
        NewFile,         // not in depot -> show as unstaged "add" (never auto-add)
        Deleted,         // gone from disk but in depot -> show as unstaged "delete" (never auto-delete)
    } kind = Kind::Ignore;
    std::string path;
    std::string reason;  // human readable, e.g. "Opened exclusively by jan@JAN_PC"
};

// Pure decision logic (no I/O, unit-testable). `fstat` has one entry per path that exists in
// the depot (missing => not in depot). `existsOnDisk` tells if the local file still exists.
CheckoutDecision DecideCheckout(const std::string& path,
                                const FileEntry* fstat,
                                bool existsOnDisk,
                                const P4Ignore& ignore);

}  // namespace gitp4

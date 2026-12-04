// Shared data types. Owned by the integrator; agents must not change existing fields
// (adding new optional fields at the end of a struct is fine, note it in your report).
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace gitp4 {

enum class FileAction {
    Unknown,
    Edit,        // modified
    Add,         // new file
    Delete,      // deleted
    MoveAdd,     // renamed (new name)
    MoveDelete,  // renamed (old name)
    Integrate,
    Branch,
};

// One file as seen by the client. Fields are filled as far as the command provides them.
struct FileEntry {
    std::string depotPath;   // //_262667/Game/src/Player.cpp
    std::string localPath;   // F:\BUAS\Perforce\Game\src\Player.cpp (absolute, native separators)
    FileAction action = FileAction::Unknown;
    std::string fileType;    // e.g. "text", "binary+FlS5"
    int haveRev = 0;
    int headRev = 0;
    int change = 0;          // pending changelist the file is opened in; 0 = default
    bool opened = false;     // opened by me in this workspace
    bool exclusive = false;  // filetype has +l (only one person may open it)
    bool lockedByMe = false;
    bool otherLock = false;          // someone else holds the lock / exclusive open
    std::vector<std::string> otherOpen; // "user@client" of others who have it opened
    bool unresolved = false;
    bool needsSync = false;  // haveRev < headRev
};

struct Changelist {
    int number = 0;
    std::string user;
    std::string client;
    std::string description;  // full description
    int64_t time = 0;         // unix epoch seconds
    std::string status;       // "pending" | "submitted" | "shelved"
};

struct DescribedFile {
    std::string depotPath;
    int rev = 0;
    FileAction action = FileAction::Unknown;
    std::string fileType;
};

struct ChangeDetail {
    Changelist change;
    std::vector<DescribedFile> files;
};

struct ConnectionInfo {
    std::string user;
    std::string client;
    std::string clientRoot;
    std::string serverAddress;
    std::string serverVersion;
    bool unicode = false;
    bool loggedIn = false;
    bool clientValid = true;  // the workspace named by P4CLIENT exists on the server
    std::string ignoreFile;  // P4IGNORE value, e.g. ".p4ignore" or "p4ignore.txt;.gitignore" (';'-separated)
    // Workspace (client spec) Options field, read with `p4 client -o` at connect (read-only),
    // e.g. "noallwrite noclobber nocompress unlocked nomodtime normdir". Empty = unknown.
    std::string clientOptions;
};

// One workspace (client spec) of the user, from `p4 clients -u <user>`.
struct WorkspaceInfo {
    std::string name;
    std::string root;
    std::string host;  // the computer it was made for (empty = any)
};

struct SyncEntry {
    std::string depotPath;
    std::string localPath;
    int rev = 0;
    std::string action;  // "updated" | "added" | "deleted"
};

// Result of any backend call.
struct Result {
    bool ok = true;
    std::string error;                  // human readable, empty when ok
    std::vector<std::string> warnings;  // non-fatal server messages
};

template <typename T>
using Callback = std::function<void(const Result&, T)>;
using DoneCallback = std::function<void(const Result&)>;

// True if the space-separated client Options string contains exactly `option`
// (e.g. HasClientOption(opts, "clobber") is false for "noclobber").
bool HasClientOption(const std::string& options, const char* option);
// Replaces `off`/`on` token in options with the wanted one (e.g. "noallwrite" -> "allwrite").
std::string SetClientOption(const std::string& options, const char* on, const char* off, bool value);

const char* ToString(FileAction a);         // "edit", "add", ...
FileAction FileActionFromP4(const std::string& s);  // "edit" -> Edit, "move/add" -> MoveAdd ...

}  // namespace gitp4

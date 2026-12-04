// The only way the app talks to Perforce. Implemented by P4Backend (real, P4API) and
// MockBackend (fake data, for UI work and headless tests).
//
// THREADING CONTRACT
//  - Every call returns immediately. Work happens on a single background worker thread,
//    in FIFO order (so "reopen then submit" queued back to back runs in that order).
//  - Callbacks are NEVER invoked on the worker thread. They are queued and invoked from
//    Pump(), which the UI thread calls once per frame.
//  - Callbacks may be empty (std::function{}); the backend must tolerate that.
//
// SAFETY CONTRACT (this runs against a real school server with teammates' work)
//  - Nothing writes to the server or workspace unless the UI explicitly calls a write method.
//  - Write methods: Edit, Add, Delete, Revert, Reopen, CreateChange, Submit, Sync,
//    Reconcile, RestoreHave, Shelve, Unshelve, DeleteShelf, SetWorkspaceAllWrite. Everything else is read-only.
//  - A write that Perforce refuses for ANY of the given files (per-file "can't ..." messages)
//    reports ok=false, so callers never assume a step happened when it didn't.
//
// PATH CONTRACT
//  - Local paths are passed RAW (the real file name, e.g. F:\ws\icon@2x.png). The backend
//    escapes the Perforce wildcard characters @ # % * itself.
//  - Depot / client syntax paths ("//...") are passed exactly as Perforce reported them
//    (already escaped, e.g. //depot/icon%402x.png) and are never escaped or unescaped again.
//  - FileEntry::localPath values returned by the backend are real (unescaped) file names.
//  - Every command that runs is reported through the log sink (see SetLogSink), so the
//    user can always see exactly what was executed.
#pragma once
#include <memory>
#include <string>
#include <vector>

#include "core/Types.h"

namespace gitp4 {

struct LogLine {
    enum class Kind { Command, Info, Warning, Error } kind = Kind::Info;
    std::string text;  // for Command: "p4 reopen -c 123 //depot/a.cpp"
};

class IP4Backend {
public:
    virtual ~IP4Backend() = default;

    // Log sink is called on the UI thread (from Pump), like callbacks.
    virtual void SetLogSink(std::function<void(const LogLine&)> sink) = 0;

    // ---- connection ---------------------------------------------------------------
    // Uses the normal P4 environment (P4CONFIG / P4PORT / P4USER / P4CLIENT / registry
    // set by P4V or `p4 set`). Does not log in; reports loggedIn=false if no valid ticket.
    // Always drops the current connection first, so a Retry/Reconnect re-reads the
    // environment (P4PORT / P4CLIENT changed in P4V or with `p4 set`). Also reads the client
    // spec Options (`p4 client -o`, read-only) into ConnectionInfo::clientOptions.
    virtual void Connect(Callback<ConnectionInfo> cb) = 0;
    // Optional overrides for P4PORT (server address) and P4CLIENT (workspace name), taken from
    // Git4V's settings. Empty = use the normal P4 environment. Takes effect on the next Connect().
    virtual void SetConnectionOverride(const std::string& port, const std::string& client) = 0;

    // ---- read-only ----------------------------------------------------------------
    // p4 clients -u <user>: the user's workspaces (for the first-run setup). Needs a server
    // connection and a login, but not a valid workspace.
    virtual void ListWorkspaces(Callback<std::vector<WorkspaceInfo>> cb) = 0;
    // p4 opened (all changelists of this client) + fstat lock/other-open info.
    virtual void GetOpened(Callback<std::vector<FileEntry>> cb) = 0;
    // p4 reconcile -n -m on the whole client root: files changed on disk but NOT opened.
    // action = Edit/Add/Delete. Respects .p4ignore.
    virtual void ReconcilePreview(Callback<std::vector<FileEntry>> cb) = 0;
    // p4 fstat for specific local or depot paths (lock info, types, revs, otherOpen).
    virtual void Fstat(const std::vector<std::string>& paths, Callback<std::vector<FileEntry>> cb) = 0;
    // p4 reconcile -n -m <paths>: like ReconcilePreview, but only for these (local) paths.
    // Used for file-watcher events so one saved file doesn't rescan the whole workspace.
    virtual void ReconcilePreviewPaths(const std::vector<std::string>& paths,
                                       Callback<std::vector<FileEntry>> cb) = 0;
    // p4 diff -se <paths>: which of these files are NOT opened but differ from the have revision
    // on disk. Returns one entry (depotPath + localPath) per differing file. Read-only.
    virtual void DiffChanged(const std::vector<std::string>& paths, Callback<std::vector<FileEntry>> cb) = 0;
    // p4 sync -n: what Pull would bring in.
    virtual void SyncPreview(Callback<std::vector<SyncEntry>> cb) = 0;
    // p4 sync -n @change: what putting the whole workspace at that submitted changelist would do
    // (action "updated" = older version, "added" = file comes back, "deleted" = file didn't exist
    // yet). Read-only.
    virtual void SyncPreviewAt(int change, Callback<std::vector<SyncEntry>> cb) = 0;
    // p4 changes -l -s submitted -m max  //client/...   (newest first)
    virtual void GetSubmittedChanges(int max, Callback<std::vector<Changelist>> cb) = 0;
    // p4 changes -l -s pending -c <client>
    // Newest submitted change the workspace has files from (p4 changes -m1 ...#have); 0 = none.
    virtual void GetHaveChange(Callback<int> cb) = 0;
    // p4 have //client/...: every file the workspace has (depotPath, localPath, haveRev). Read-only.
    virtual void GetHaveFiles(Callback<std::vector<FileEntry>> cb) = 0;
    virtual void GetPendingChanges(Callback<std::vector<Changelist>> cb) = 0;
    // p4 describe -s <change>
    virtual void Describe(int change, Callback<ChangeDetail> cb) = 0;
    // p4 describe -S -s <change>: the SHELVED files of a pending change (files empty = no shelf).
    virtual void DescribeShelved(int change, Callback<ChangeDetail> cb) = 0;
    // p4 print -q <path>#have   (the version the local edit is based on). Empty + ok for adds.
    virtual void PrintHave(const std::string& path, Callback<std::string> cb) = 0;
    // p4 print -q <depotPath>#<rev>
    virtual void PrintRev(const std::string& depotPath, int rev, Callback<std::string> cb) = 0;
    // Like `p4 ignores -i`: which of these LOCAL paths match the P4IGNORE rules. Returns the
    // subset (same strings as passed in) that is ignored. Runs client-side, no server call.
    virtual void CheckIgnored(const std::vector<std::string>& localPaths,
                              Callback<std::vector<std::string>> cb) = 0;

    // ---- writes -------------------------------------------------------------------
    // change: 0 = default changelist.
    virtual void Edit(const std::vector<std::string>& paths, int change, DoneCallback cb) = 0;
    virtual void Add(const std::vector<std::string>& paths, int change, DoneCallback cb) = 0;
    virtual void Delete(const std::vector<std::string>& paths, int change, DoneCallback cb) = 0;
    // p4 reconcile -c change <paths> : opens exactly these files with the detected action.
    virtual void Reconcile(const std::vector<std::string>& paths, int change, DoneCallback cb) = 0;
    // p4 revert [-k] [-c change] <paths>. change 0 = whichever changelist the files are in;
    // change > 0 = only files opened in that changelist. keepFiles (-k) = leave the local files
    // exactly as they are (only the "opened" state goes away). The callback gets the depot paths
    // Perforce actually reverted (files that weren't opened are not in it).
    virtual void Revert(const std::vector<std::string>& paths, int change, bool keepFiles,
                        Callback<std::vector<std::string>> cb) = 0;
    // p4 revert -a <paths>: reverts only the files that are opened for edit but whose content is
    // identical to the have revision (nothing can be lost; locks are released). Files that really
    // changed, and files that aren't opened, are left alone silently. The callback gets the depot
    // paths that were reverted.
    virtual void RevertUnchanged(const std::vector<std::string>& paths,
                                 Callback<std::vector<std::string>> cb) = 0;
    // p4 sync -f <path>#have: puts files that are NOT opened back to the version the workspace has
    // (throws away local edits, brings back files deleted on disk). Only for explicit paths; the
    // UI asks the user first. The callback gets the depot paths that were restored.
    virtual void RestoreHave(const std::vector<std::string>& paths, Callback<std::vector<std::string>> cb) = 0;
    // p4 reopen -c change <paths>   (change 0 -> "default")
    virtual void Reopen(const std::vector<std::string>& paths, int change, DoneCallback cb) = 0;
    // Creates a new empty pending changelist (no files, no jobs), returns its number.
    virtual void CreateChange(const std::string& description, Callback<int> cb) = 0;
    // Checks that the changelist contains exactly `expectedDepotFiles` (p4 change -o; aborts
    // with an error and changes nothing otherwise), updates its description, then
    // p4 submit -c change. If the submit fails, the original description is put back.
    // Returns the submitted change number.
    virtual void Submit(int change, const std::string& description,
                        const std::vector<std::string>& expectedDepotFiles, Callback<int> cb) = 0;
    // p4 sync (whole client). Callback gets the synced entries.
    virtual void Sync(Callback<std::vector<SyncEntry>> cb) = 0;
    // p4 sync @change (whole client): the files go back to how they were at that changelist.
    // Opened files are never touched by sync. Callback gets the synced entries.
    virtual void SyncAt(int change, Callback<std::vector<SyncEntry>> cb) = 0;
    // p4 shelve -c change (never -r/-f: refuses to overwrite an existing shelf).
    // Verify what was shelved with DescribeShelved before reverting anything.
    virtual void Shelve(int change, DoneCallback cb) = 0;
    virtual void Unshelve(int change, DoneCallback cb) = 0;          // p4 unshelve -s change -c change
    virtual void DeleteShelf(int change, DoneCallback cb) = 0;       // p4 shelve -d -c change
    // Toggles the workspace "allwrite" option (client spec Options field).
    virtual void SetWorkspaceAllWrite(bool allWrite, DoneCallback cb) = 0;

    // ---- pump ---------------------------------------------------------------------
    virtual void Pump() = 0;          // UI thread, once per frame: deliver callbacks + log
    // true while the worker has queued/running jobs OR results not yet delivered by Pump().
    virtual bool Busy() const = 0;
};

std::unique_ptr<IP4Backend> CreateMockBackend();
#ifdef GITP4_WITH_P4API
std::unique_ptr<IP4Backend> CreateP4Backend();
#endif

}  // namespace gitp4

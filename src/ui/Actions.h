// Everything the UI can *do*. Panels call these; they talk to the backend.
// Write calls only happen in functions named after an explicit user action (Stage, Commit...)
// or in the opt-in auto-checkout tick.
#pragma once
#include <string>
#include <vector>

#include "ui/AppState.h"

namespace gitp4 {
namespace ui {

// ---- logging / feedback ----------------------------------------------------------------
void AddLog(AppState& st, LogLine::Kind kind, const std::string& text);
void ShowToast(AppState& st, const std::string& text, bool error = false);

// ---- connection / refresh (read-only) --------------------------------------------------
void Connect(AppState& st);
void LoadWorkspaces(AppState& st);              // read-only: p4 clients -u <user> (setup step 3)
void RequestRefresh(AppState& st, int flags);   // RefreshFlags
void RebuildRows(AppState& st);
void LoadHistory(AppState& st);                 // GetSubmittedChanges(historyMax)
void SelectHistoryChange(AppState& st, int change);
void SelectHistoryFile(AppState& st, int index);
void Tick(AppState& st);                        // per frame: timers, watcher, toasts

// ---- rows / selection ------------------------------------------------------------------
const UiFile* FindRow(const AppState& st, const std::string& key);
void SelectWorkspaceFile(AppState& st, const std::string& key);  // shows it in the diff
std::vector<std::string> StagedKeys(const AppState& st);
bool CanDiscard(const UiFile& row);
// What discarding a row does:
//  Unmark    - opened for add: p4 revert -k (file stays on disk)
//  Revert    - opened for edit/delete/...: p4 revert (back to the have revision)
//  DeleteNew - not opened, new file Perforce doesn't know yet: moved to the Recycle Bin
//  Restore   - not opened, changed/deleted on disk: p4 sync -f <file>#have
enum class DiscardKind { Unmark, Revert, DeleteNew, Restore };
DiscardKind DiscardKindOf(const UiFile& row);

// ---- explicit user actions (writes) ----------------------------------------------------
// Staging several files at once that include deleted files opens the StageDeletes modal first.
void Stage(AppState& st, const std::vector<std::string>& keys);
void StageConfirmed(AppState& st);   // StageDeletes modal: stage st.modalKeys
size_t CountStageDeletes(const AppState& st, const std::vector<std::string>& keys);
void Unstage(AppState& st, const std::vector<std::string>& keys);
void RequestDiscard(AppState& st, const std::vector<std::string>& keys);  // opens modal
void DoDiscard(AppState& st);
// Opens the discard modal for every opened add that matches P4IGNORE (files stay on disk).
void RequestUnmarkIgnoredAdds(AppState& st);
// ---- .p4ignore (right click on a new file) ----------------------------------------------
// Only new files can be ignored: ignoring has no effect on files that are already in the depot.
enum class IgnoreScope { File, Extension, Folder };
bool CanIgnore(const UiFile& row, IgnoreScope scope);
// Appends patterns to <client root>/<first P4IGNORE name> (".p4ignore" by default), reloads the
// rules and refreshes. Never touches Perforce itself.
void AddToIgnore(AppState& st, const std::vector<std::string>& keys, IgnoreScope scope);
bool IsAddAction(FileAction a);      // plain add only (move/add is half of a rename)
void RequestCommit(AppState& st);   // opens modal
void DoCommit(AppState& st);
void RequestPull(AppState& st);     // fresh preview (read-only), then the modal if anything incoming
void DoPull(AppState& st);
void RequestGoBack(AppState& st, int change);  // preview sync @change (read-only), then the modal
void DoGoBack(AppState& st);
void MakeWorkspaceReadOnly(AppState& st);  // unchanged, unopened files read-only again
void RequestStash(AppState& st);
void DoStash(AppState& st);
bool HasStash(const AppState& st);  // a "[GitP4 stash]" shelf exists (or isn't known yet)
void RequestUnstash(AppState& st);
void DoUnstash(AppState& st);
void DoSetAllWrite(AppState& st, bool allWrite);
void SetAutoCheckout(AppState& st, bool on);  // turning on goes through the info modal
void EnableAutoCheckoutConfirmed(AppState& st);

void OpenModal(AppState& st, ModalKind kind);

// ---- settings ---------------------------------------------------------------------------
std::string DefaultSettingsPath();   // %APPDATA%\GitP4\settings.txt on Windows
void LoadSettings(AppState& st);
void SaveSettings(const AppState& st);

// ---- AI commit summary (src/ui/AiCommit.cpp) -------------------------------------------
// Reads the staged files' diffs and asks Claude (Anthropic API, st.anthropicApiKey) for a
// short commit summary; fills st.summary when it replies. Requires a key (Settings) and at
// least one staged file; a no-op otherwise. TickAi must be called once per frame (App::Frame).
void RequestAiSummary(AppState& st);
void TickAi(AppState& st);
void CheckAiKey(AppState& st);  // tests the key with a tiny, free Gemini request; result in st.aiKey

// Updates: check GitHub for a newer release / download + verify + run its installer.
bool IsNewerVersion(const std::string& latest, const std::string& current);  // "v1.2.0" vs "1.1.9"
bool ParseLatestRelease(const std::string& json, ReleaseInfo& out);           // GitHub releases/latest
const char* CurrentVersion();
void CheckForUpdates(AppState& st, bool silent);
void InstallUpdate(AppState& st);  // only when st.update == Available
void TickUpdate(AppState& st);     // once per frame (App::Frame)

// ---- exit ------------------------------------------------------------------------------
// Stops new refreshes and pumps the backend until every queued command (and the follow-up
// steps their callbacks queue) has finished, or timeoutMs passed. Returns true if drained.
bool DrainBeforeExit(AppState& st, int timeoutMs);

// ---- diff ------------------------------------------------------------------------------
void UpdateDiff(AppState& st);   // (re)loads the diff for st.diff.target if needed
void SetDiffTarget(AppState& st, const DiffTarget& t);

// ---- platform ---------------------------------------------------------------------------
void OpenInExplorer(const std::string& localPath);

// ---- panels -----------------------------------------------------------------------------
void DrawToolbar(AppState& st);
void DrawStatusBar(AppState& st);
void DrawConflictBanner(AppState& st);
void DrawChangesPanel(AppState& st);
void DrawHistoryPanel(AppState& st);
void DrawDiffPanel(AppState& st);
void DrawLogPanel(AppState& st);
void DrawSettingsPanel(AppState& st);
void DrawModals(AppState& st);
void DrawToasts(AppState& st);
void DrawConnectionCard(AppState& st);

}  // namespace ui
}  // namespace gitp4

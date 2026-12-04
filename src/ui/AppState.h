// All UI state of GitP4 in one struct. Owned by App (src/app/App.cpp); drawn by the panels in
// src/ui/*.cpp; mutated only on the UI thread (backend callbacks arrive via Pump()).
#pragma once
#include <atomic>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "core/IP4Backend.h"
#include "core/Types.h"
#include "diff/Diff.h"
#include "watch/Watch.h"

struct ImFont;

namespace gitp4 {

enum class ConnState { Connecting, Connected, Failed };

// One row of the Changes panel.
struct UiFile {
    enum class Group { Staged, Changes, Other };
    FileEntry e;
    std::string key;    // depotPath, or localPath if not in depot
    std::string name;   // file name
    std::string dir;    // relative directory for display
    Group group = Group::Changes;
    bool notOpened = false;  // from ReconcilePreview: changed on disk, not checked out yet
    bool ignoredAdd = false; // opened for add, but now matched by the P4IGNORE rules
};

struct LogEntry {
    LogLine::Kind kind = LogLine::Kind::Info;
    std::string time;  // "14:03:12"
    std::string text;
};

struct Toast {
    std::string text;
    float timeLeft = 4.0f;
    bool error = false;
    float age = 0.0f;       // UI: seconds shown (fade-in)
    bool dismissed = false; // UI: closed with its x button (sticky errors)
};

struct ConflictBanner {
    std::string path;
    std::string reason;
};

// What the diff panel should show.
struct DiffTarget {
    enum class Kind { None, Workspace, History } kind = Kind::None;
    FileEntry file;           // Workspace: the row's entry (opened or reconcile)
    bool notOpened = false;   // Workspace
    std::string depotPath;    // History
    int rev = 0;              // History
    FileAction action = FileAction::Unknown;  // History
    std::string fileType;     // History
};

// A diff flattened into display rows (hunk headers + lines), ready for ImGuiListClipper.
struct DiffRow {
    enum class Kind : unsigned char { Hunk, Same, Added, Removed } kind = Kind::Same;
    int oldLine = 0, newLine = 0;
    std::string text;
    int hlBegin = -1, hlEnd = -1;  // UI: changed byte range for word-level highlight (-1 = none)
};

struct DiffDoc {
    std::string title;
    bool binary = false, tooLarge = false, identical = false;
    std::string cardType;      // file type shown on the binary card
    long long cardSize = -1;   // bytes, -1 unknown
    bool cardExclusive = false;
    std::string cardLockInfo;
    int added = 0, removed = 0;
    std::vector<DiffRow> rows;
    float maxTextWidth = -1.0f;  // computed lazily while drawing
    std::string error;
};

struct DiffState {
    DiffTarget target;
    std::string cacheKey;
    int requestId = 0;
    bool loading = false;
    std::shared_ptr<DiffDoc> doc;
    std::map<std::string, std::shared_ptr<DiffDoc>> cache;  // key: path + mtime + ...
    double lastMtimeCheck = 0.0;
};

enum class ThemeId {
    Dark, Light, Kanagawa,
    Dracula, Nord, GruvboxDark, SolarizedDark, SolarizedLight, TokyoNight,
    CatppuccinMocha, CatppuccinLatte, OneDark, RosePine
};

enum class ModalKind { None, Commit, Discard, Pull, Stash, Unstash, AutoCheckoutInfo, StageDeletes, GoBack };

// Real file system check used by auto-checkout: false if the file doesn't exist; `writable`
// tells whether the owner-write bit is set. (Defined in Actions.cpp.)
bool StatLocalFile(const std::string& utf8Path, bool& writable);
// Clears the read-only flag of every file under `rootUtf8` (what turning on allwrite does to the
// files that are already on disk). Returns how many files were changed. Runs on a worker thread.
int MakeAllWritable(const std::string& rootUtf8);

// A background "make everything writable" run (see DoSetAllWrite / Tick).
// Makes exactly these files read-only (never opened / locally changed ones: callers filter).
// Returns how many files were changed. Runs on a worker thread.
int MakeFilesReadOnly(const std::vector<std::string>& pathsUtf8);

struct WritableJob {
    bool readOnly = false;  // job direction (toast text)
    std::atomic<bool> done{false};
    std::atomic<int> changed{0};
};

// Updates (see Updater.cpp).
struct UpdateJob;
struct ReleaseInfo {
    std::string tag, url, sha256;
};
enum class AiKeyStatus { Unknown, Checking, Valid, Invalid, Error };
enum class UpdateStatus { Idle, Checking, UpToDate, Available, Downloading, Failed };

struct AppState {
    std::set<std::string> ignoredAdds;  // NormPath(localPath) of opened adds that match P4IGNORE
    // NormPath(depotPath) of files GitP4 has seen with real changes (shown as modified in Changes,
    // or checked out by auto-checkout). Only these are taken out of Changes again when their
    // content is back to the depot version - a file you checked out on purpose is never touched.
    std::set<std::string> knownChanged;
    bool revertingUnchanged = false;    // a `p4 revert -a` is in flight

    // ---- wiring ---------------------------------------------------------------------
    IP4Backend* backend = nullptr;
    // Reads a local workspace file (indirection so the mock / tests can fake the disk).
    std::function<bool(const std::string&, std::string&)> readLocalFile = ReadFileBytes;
    // Settings file. Empty = default: %APPDATA%\GitP4\settings.txt on Windows, else
    // ./gitp4_settings.txt (resolved by LoadSettings). Tests set their own path.
    std::string settingsPath;
    // Per-workspace settings of ALL workspaces ("<server>|<client>" -> key -> value), kept so
    // saving never drops another workspace's values.
    std::map<std::string, std::map<std::string, std::string>> workspaceSettings;
    // Indirection for tests: does a local file exist / is it writable.
    std::function<bool(const std::string&, bool&)> statLocalFile = StatLocalFile;
    // Indirection so the mock / tests never touch a real folder.
    std::function<int(const std::string&)> makeWritable = MakeAllWritable;
    std::function<int(const std::vector<std::string>&)> makeReadOnly = MakeFilesReadOnly;
    std::shared_ptr<WritableJob> writableJob;  // set while the files are being made writable
    bool shuttingDown = false;  // App is draining queued writes before exit: no new refreshes
    ImFont* monoFont = nullptr;
    ImFont* boldFont = nullptr;     // Inter SemiBold (+ icons); nullptr = use the default font
    float dpiScale = 1.0f;          // set by the platform main (monitor DPI), see ApplyTheme
    bool themeDirty = false;        // re-apply the theme at the start of the next frame
    bool wantsQuit = false;
    int epoch = 0;          // bumped on (re)connect; stale callbacks compare and bail out
    int frame = 0;

    // ---- connection -----------------------------------------------------------------
    ConnState conn = ConnState::Connecting;
    std::string connError;
    ConnectionInfo info;

    // ---- workspace data -------------------------------------------------------------
    std::vector<FileEntry> opened;      // GetOpened
    std::vector<FileEntry> reconcile;   // ReconcilePreview (not opened)
    std::vector<Changelist> pending;    // GetPendingChanges
    std::vector<SyncEntry> incoming;    // SyncPreview
    bool openedLoaded = false, reconcileLoaded = false, incomingLoaded = false;
    int refreshWanted = 0;              // RefreshFlags bits waiting to start
    int refreshInFlight = 0;            // RefreshFlags bits running
    double lastSyncPreview = -1.0;      // ImGui time

    int stagingChange = 0;              // "[GitP4 staging]" pending CL, 0 = none yet
    bool creatingStaging = false;
    std::vector<std::function<void(int)>> stagingWaiters;
    int rememberedStaging = 0;          // staging CL number saved for this server|client (settings)
    int stashChange = 0;                // "[GitP4 stash]" pending CL
    // What is shelved in the stash CL (p4 describe -S, refreshed with the opened files).
    // The shelf is the ONLY record of a stash: it is deleted only after an unstash was verified.
    std::vector<DescribedFile> stashShelved;
    bool stashShelfKnown = false;       // stashShelved reflects the server
    bool stashBusy = false;             // a stash / unstash sequence is running
    // Derived, never persisted: == stashChange when that CL exists but has no shelf (nothing
    // to unstash). Kept for panels that still read it.
    int stashAppliedChange = 0;
    // Pull: a fresh sync -n + reconcile -n runs before the modal opens.
    bool pullPreparing = false;
    std::vector<std::string> pullOverlapLocal;  // incoming files you changed without checkout
    std::string pullBlockedReason;              // non-empty: Pull is not allowed (modal shows why)
    // Go back to a submitted change (history right-click): preview first, then the modal.
    int goBackChange = 0;                       // target changelist of the open modal
    bool goBackPreparing = false;
    std::vector<SyncEntry> goBackFiles;         // sync -n @change
    std::vector<std::string> goBackOpened;      // checked-out files sync will leave alone
    std::vector<std::string> goBackOverlapLocal;  // changed without checkout
    std::string goBackBlockedReason;
    int workspaceAt = 0;                        // != 0: the workspace was put at that old change (this session)

    int writeOpsInFlight = 0;           // our own write commands running (watcher ignores disk events)
    double watchQuietUntil = 0.0;

    // ---- changes panel --------------------------------------------------------------
    std::vector<UiFile> rows;
    bool rowsDirty = true;
    std::set<std::string> selected;     // row keys
    std::string anchorKey;              // shift-click anchor
    std::string focusKey;               // the row shown in the diff
    std::string filter;
    std::set<int> collapsedOther;       // "Other changelists" groups collapsed by user

    // ---- commit box -----------------------------------------------------------------
    std::string summary;
    bool committing = false;

    // ---- AI commit summary (Anthropic API; opt-in, key supplied by the user) --------
    std::string anthropicApiKey;      // persisted encrypted (DPAPI) in the settings file
    // Connection overrides from Settings (empty = use the P4V / `p4 set` environment).
    std::string p4Port;               // server address, e.g. ssl:perforce.example.com:1666
    std::string p4Client;             // workspace name
    // First-run setup card (shown while the connection is failing).
    std::string setupPort, setupClient;      // text boxes
    bool setupInit = false;                  // boxes filled from the settings once
    bool setupTried = false;                 // the user pressed Connect in the setup card (show errors only then)
    std::vector<WorkspaceInfo> workspaces;   // the user's workspaces, for step 3
    bool workspacesLoading = false, workspacesLoaded = false;
    std::string workspacesError;
    bool aiBusy = false;
    AiKeyStatus aiKey = AiKeyStatus::Unknown;  // result of the last "test key" (not persisted)
    std::string aiKeyMessage;
    int aiRequestId = 0;              // bumped per request; a reply for an old id is ignored
    std::string aiError;              // last error, shown as a toast once

    // ---- history --------------------------------------------------------------------
    std::vector<Changelist> history;
    int historyMax = 50;
    bool historyLoading = false, historyLoaded = false, historyRequested = false;
    int selectedChange = 0;
    ChangeDetail detail;
    bool detailLoading = false;
    int selectedHistoryFile = -1;

    // ---- diff -----------------------------------------------------------------------
    DiffState diff;

    // ---- modals ---------------------------------------------------------------------
    ModalKind modal = ModalKind::None;      // currently open (or to be opened) modal
    bool modalJustRequested = false;
    std::vector<std::string> modalKeys;     // rows the modal acts on (discard)
    bool testConfirm = false;               // testhooks: press the modal's confirm button
    bool testCancel = false;

    // ---- log / toasts / banners -----------------------------------------------------
    std::deque<LogEntry> log;
    bool logAutoScroll = true;
    bool logScrollToBottom = false;
    std::vector<Toast> toasts;
    std::vector<ConflictBanner> conflicts;

    // ---- settings (persisted) -------------------------------------------------------
    bool autoCheckout = false;
    bool autoUpdate = true;       // check for updates at start (persisted)
    bool updatesEnabled = false;  // real build only (set by main); off for mock/tests
    UpdateStatus update = UpdateStatus::Idle;
    ReleaseInfo updateRelease;    // the newer release when update == Available
    std::string updateError;
    double lastUpdateCheck = -1.0;
    std::shared_ptr<UpdateJob> updateJob;
    bool allWriteKnown = false, allWrite = false;  // from the client spec Options (read at connect)
    ThemeId theme = ThemeId::Dark;
    float uiScale = 1.0f;
    std::string lastTab = "changes";
    std::string savedTab;                    // lastTab value last written to the settings file
    bool showSettings = false;
    bool focusTabPending = true;
    bool showLog = false;                    // Log panel visible (Ctrl+` / status bar toggles)
    size_t logErrorsSeen = 0;                // UI: error lines already noticed (auto-opens the log)
    bool focusFilter = false;                // UI: Ctrl+F focuses the filter box next frame
    bool listFocused = false;                // UI: the Changes file list has keyboard focus
    float commitBoxH = 0.0f;                 // UI: measured height of the commit box (last frame)

    // ---- no manual checkout ---------------------------------------------------------
    std::unique_ptr<FileWatcher> watcher;
    std::string watchRoot;                  // exactly the string passed to FileWatcher::Start
    bool watcherFailed = false;             // unsupported platform / Start failed
    double watcherRetryAt = 0.0;            // restart after the watcher died (rate-limited)
    double lastFallbackRefresh = 0.0;       // periodic refresh while the watcher is down
    P4Ignore ignore;
    std::set<std::string> watchPending;     // changed absolute paths waiting for a batch
    bool watchBatchInFlight = false;
    std::set<std::string> reconcilePaths;   // new/deleted files from the watcher: reconcile -n just these
    double reconcileDebounceAt = -1.0;
};

enum RefreshFlags { kRefreshOpened = 1, kRefreshReconcile = 2, kRefreshSync = 4, kRefreshAll = 7 };

// Hooks for the headless test (and debugging): drive actions without synthesising mouse input.
namespace testhooks {
// The AppState of the most recently constructed App (nullptr if none).
AppState* Current();
void SetCurrent(AppState* st);  // called by App's constructor / destructor
// Press the confirm / cancel button of the currently open modal on its next draw.
void ConfirmModal(AppState& st);
void CancelModal(AppState& st);
// Feed file-watcher events (absolute local paths) as if the watcher had reported them.
void InjectWatchEvents(AppState& st, const std::vector<std::string>& paths);
}  // namespace testhooks

}  // namespace gitp4

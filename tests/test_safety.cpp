// Data-safety regression tests (stash / unstash / discard / auto-checkout / commit / pull) on
// the mock backend, with injected server failures. Runs the real UI headless like
// test_ui_headless.cpp, but drives the actions directly.
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <thread>

#include "Test.h"
#include "app/App.h"
#include "imgui.h"
#include "mock/MockBackend.h"
#include "ui/Actions.h"
#include "ui/AppState.h"

using namespace gitp4;

namespace {

const char* kRoot = "F:\\BUAS\\Perforce\\";
const char* kDepot = "//_262667/";

struct Harness {
    ImGuiContext* ctx = nullptr;
    std::unique_ptr<App> app;
    AppState* st = nullptr;
    std::string settings;

    explicit Harness(const MockOptions& o, const char* name) {
        IMGUI_CHECKVERSION();
        ctx = ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
        io.IniFilename = nullptr;
        io.ConfigErrorRecoveryEnableAssert = true;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
        ImGui::StyleColorsDark();
        app = std::make_unique<App>(CreateMockBackendEx(o));
        st = testhooks::Current();
        settings = (std::filesystem::temp_directory_path() / name).string();
        std::error_code ec;
        std::filesystem::remove(settings, ec);
        st->settingsPath = settings;
        // The mock's disk: every mock file exists and is writable (allwrite-style workflow).
        IP4Backend* b = st->backend;
        st->statLocalFile = [b](const std::string& p, bool& writable) {
            std::string tmp;
            writable = true;
            return MockReadLocalFile(b, p, tmp);
        };
        app->Init();
    }
    ~Harness() {
        app->Shutdown();
        app.reset();
        ImGui::DestroyContext(ctx);
        std::error_code ec;
        std::filesystem::remove(settings, ec);
    }

    void Frame() {
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(1600, 900);
        io.DeltaTime = 1.0f / 60.0f;
        ImGui::NewFrame();
        app->Frame();
        ImGui::Render();
        ImDrawData* dd = ImGui::GetDrawData();
        if (dd && dd->Textures) {
            for (ImTextureData* tex : *dd->Textures) {
                if (tex->Status == ImTextureStatus_WantDestroy) {
                    tex->SetTexID(ImTextureID_Invalid);
                    tex->SetStatus(ImTextureStatus_Destroyed);
                } else if (tex->Status != ImTextureStatus_OK) {
                    tex->SetStatus(ImTextureStatus_OK);
                }
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    bool RunUntil(const std::function<bool()>& pred, int maxFrames = 2000) {
        for (int i = 0; i < maxFrames; ++i) {
            Frame();
            if (pred()) return true;
        }
        return false;
    }
    void Run(int n) {
        for (int i = 0; i < n; ++i) Frame();
    }
    bool Idle() const {
        return !st->backend->Busy() && st->refreshInFlight == 0 && st->refreshWanted == 0 && !st->stashBusy &&
               !st->pullPreparing && !st->committing;
    }
    bool WaitIdle(int maxFrames = 2000) { return RunUntil([this] { return Idle(); }, maxFrames); }
    bool Start() {
        return RunUntil([this] {
            return st->conn == ConnState::Connected && st->openedLoaded && st->reconcileLoaded && st->incomingLoaded &&
                   st->stashShelfKnown && Idle();
        });
    }
    void Refresh() {
        ui::RequestRefresh(*st, kRefreshAll);
        WaitIdle();
        Run(2);
    }
    void Confirm() {
        Run(3);
        testhooks::ConfirmModal(*st);
        Run(2);
    }

    const UiFile* Row(const std::string& name) const {
        for (const auto& r : st->rows)
            if (r.name == name) return &r;
        return nullptr;
    }
    bool Staged(const std::string& name) const {
        const UiFile* r = Row(name);
        return r && r->group == UiFile::Group::Staged;
    }
    bool Opened(const std::string& name) const {
        const UiFile* r = Row(name);
        return r && r->e.opened && !r->notOpened;
    }
    size_t LogCount(const std::string& prefix, const std::string& contains = std::string()) const {
        size_t n = 0;
        for (const auto& l : st->log)
            if (l.kind == LogLine::Kind::Command && l.text.rfind(prefix, 0) == 0 &&
                (contains.empty() || l.text.find(contains) != std::string::npos))
                ++n;
        return n;
    }
    bool Toast(const std::string& text) const {
        for (const auto& t : st->toasts)
            if (t.text.find(text) != std::string::npos) return true;
        return false;
    }
    std::string Disk(const std::string& rel) const {
        std::string out;
        MockReadLocalFile(st->backend, kRoot + rel, out);
        return out;
    }
};

std::string L(const char* rel) { return std::string(kRoot) + rel; }
std::string D(const char* rel) { return std::string(kDepot) + rel; }

// Stages Player.h (opened for edit in the default changelist) next to the already staged
// GameState.h.
void StagePlayerH(Harness& h) {
    const UiFile* p = h.Row("Player.h");
    CHECK(p != nullptr);
    if (p) ui::Stage(*h.st, {p->key});
    CHECK(h.RunUntil([&] { return h.Staged("Player.h") && h.Idle(); }));
    CHECK(h.Staged("GameState.h"));
}

void Stash(Harness& h) {
    ui::RequestStash(*h.st);
    CHECK(h.st->modal == ModalKind::Stash);
    h.Confirm();
    CHECK(h.WaitIdle());
    h.Run(3);
}

void Unstash(Harness& h) {
    ui::RequestUnstash(*h.st);
    CHECK(h.st->modal == ModalKind::Unstash);
    h.Confirm();
    CHECK(h.WaitIdle());
    h.Run(3);
}

}  // namespace

// C1: the connection drops while the files are moved to the stash changelist -> nothing may be
// shelved or reverted, the files stay as they are.
TEST(Safety_stash_reopen_fails_nothing_reverted) {
    Harness h(MockOptions{}, "gitp4_safety1.txt");
    CHECK(h.Start());
    StagePlayerH(h);
    const std::string playerBefore = h.Disk("Game\\src\\Player.h");
    const std::string stateBefore = h.Disk("Game\\src\\GameState.h");
    MockFault f;
    f.kind = MockFault::Kind::Drop;
    f.cmd = "reopen";
    f.times = 1;
    MockAddFault(h.st->backend, f);
    Stash(h);
    CHECK_EQ(h.LogCount("p4 shelve"), size_t(0));
    CHECK_EQ(h.LogCount("p4 revert"), size_t(0));
    CHECK(h.Opened("Player.h") && h.Opened("GameState.h"));
    CHECK(h.Staged("Player.h") && h.Staged("GameState.h"));
    CHECK(h.Disk("Game\\src\\Player.h") == playerBefore);
    CHECK(h.Disk("Game\\src\\GameState.h") == stateBefore);
    CHECK(!ui::HasStash(*h.st));
}

// C1: shelve "succeeds" but one file is missing from the shelf -> only the shelved file is
// reverted (and only in the stash changelist); the other one is kept and stays staged.
TEST(Safety_stash_only_reverts_shelved_files) {
    Harness h(MockOptions{}, "gitp4_safety2.txt");
    CHECK(h.Start());
    StagePlayerH(h);
    const std::string playerBefore = h.Disk("Game\\src\\Player.h");
    const std::string stateBefore = h.Disk("Game\\src\\GameState.h");
    MockFault f;
    f.kind = MockFault::Kind::Silent;
    f.cmd = "shelve";
    f.pathContains = "Player.h";
    MockAddFault(h.st->backend, f);
    Stash(h);
    MockClearFaults(h.st->backend);
    CHECK(h.st->stashChange > 0);
    CHECK_EQ(h.st->stashShelved.size(), size_t(1));
    CHECK(h.LogCount("p4 revert -c " + std::to_string(h.st->stashChange)) == 1);
    CHECK_EQ(h.LogCount("p4 revert", "Player.h"), size_t(0));
    CHECK(h.Opened("Player.h") && h.Staged("Player.h"));      // not shelved -> untouched
    CHECK(h.Disk("Game\\src\\Player.h") == playerBefore);
    CHECK(h.Row("GameState.h") == nullptr);                  // shelved -> reverted locally
    CHECK(ui::HasStash(*h.st));

    // and back: unstash restores it, verifies, and only then deletes the shelf
    Unstash(h);
    CHECK(h.Staged("GameState.h"));
    CHECK(h.Disk("Game\\src\\GameState.h") == stateBefore);
    CHECK_EQ(h.LogCount("p4 shelve -d"), size_t(1));
    CHECK(h.st->stashShelved.empty());
    CHECK(!ui::HasStash(*h.st));
    CHECK(h.st->stashAppliedChange == h.st->stashChange);  // derived: CL exists, no shelf
}

// H5: a stashed file changed on disk (no checkout) since stashing blocks the unshelve
// completely - nothing is overwritten and the stash is kept.
TEST(Safety_unstash_blocked_when_changed_since_stash) {
    Harness h(MockOptions{}, "gitp4_safety3.txt");
    CHECK(h.Start());
    StagePlayerH(h);
    Stash(h);
    CHECK_EQ(h.st->stashShelved.size(), size_t(2));
    CHECK(h.Row("Player.h") == nullptr && h.Row("GameState.h") == nullptr);
    const std::string edited = "// edited after stashing\n";
    MockWriteLocalFile(h.st->backend, L("Game\\src\\Player.h"), edited);
    Unstash(h);
    CHECK_EQ(h.LogCount("p4 unshelve"), size_t(0));
    CHECK_EQ(h.LogCount("p4 shelve -d"), size_t(0));
    CHECK(h.Disk("Game\\src\\Player.h") == edited);
    CHECK(ui::HasStash(*h.st));
    CHECK(h.Toast("Unstash"));
}

// C2: a partial unshelve (server refuses one file) keeps the shelf and is not marked applied.
TEST(Safety_unstash_refused_file_keeps_shelf) {
    Harness h(MockOptions{}, "gitp4_safety4.txt");
    CHECK(h.Start());
    StagePlayerH(h);
    Stash(h);
    const int stashCl = h.st->stashChange;
    CHECK_EQ(h.st->stashShelved.size(), size_t(2));
    MockFault f;
    f.kind = MockFault::Kind::Refuse;
    f.cmd = "unshelve";
    f.pathContains = "GameState.h";
    MockAddFault(h.st->backend, f);
    Unstash(h);
    MockClearFaults(h.st->backend);
    CHECK_EQ(h.LogCount("p4 unshelve"), size_t(1));
    CHECK_EQ(h.LogCount("p4 shelve -d"), size_t(0));       // shelf kept
    CHECK(ui::HasStash(*h.st));
    CHECK_EQ(h.st->stashShelved.size(), size_t(2));
    CHECK_EQ(h.st->stashAppliedChange, 0);                  // not "applied"
    CHECK(h.st->stashChange == stashCl);
    // the restored file is visible (opened in the stash changelist), the refused one is not
    const UiFile* p = h.Row("Player.h");
    CHECK(p && p->e.opened && p->e.change == stashCl);
    CHECK(h.Row("GameState.h") == nullptr);
    // a new stash is refused while the shelf exists (would otherwise risk the shelf)
    ui::RequestStash(*h.st);
    CHECK(h.st->modal != ModalKind::Stash);
}

// C3: "Unmark for add" uses revert -k; a move/add is never treated as an add.
TEST(Safety_unmark_add_uses_k_and_excludes_move) {
    CHECK(ui::IsAddAction(FileAction::Add));
    CHECK(!ui::IsAddAction(FileAction::MoveAdd));
    Harness h(MockOptions{}, "gitp4_safety5.txt");
    CHECK(h.Start());
    MockOpenForMove(h.st->backend, D("Game/src/Level.cpp"), L("Game\\src\\Level2.cpp"), 0);
    h.Refresh();
    const UiFile* mv = h.Row("Level2.cpp");
    CHECK(mv && mv->e.action == FileAction::MoveAdd);
    CHECK(h.RunUntil([&] { return h.st->ignoredAdds.size() == 2; }));
    ui::RequestUnmarkIgnoredAdds(*h.st);
    CHECK_EQ(h.st->modalKeys.size(), size_t(2));
    for (const auto& k : h.st->modalKeys) CHECK(k.find("Level2") == std::string::npos);
    h.Confirm();
    CHECK(h.WaitIdle());
    h.Run(2);
    CHECK_EQ(h.LogCount("p4 revert -k"), size_t(1));
    CHECK_EQ(h.LogCount("p4 revert -k", "Game.log"), size_t(1));
    CHECK(h.Opened("Level2.cpp"));
    std::string content;
    CHECK(MockReadLocalFile(h.st->backend, L("Game\\Saved\\Logs\\Game.log"), content));  // still on disk

    // discarding the move/add is a real revert (not -k), through the destructive discard modal
    mv = h.Row("Level2.cpp");
    if (mv) ui::RequestDiscard(*h.st, {mv->key});
    CHECK(h.st->modal == ModalKind::Discard);
    h.Confirm();
    CHECK(h.WaitIdle());
    h.Run(2);
    CHECK_EQ(h.LogCount("p4 revert -k", "Level2"), size_t(0));
    CHECK_EQ(h.LogCount("p4 revert ", "Level2"), size_t(1));
    CHECK(h.Row("Level2.cpp") == nullptr);
}

// C4/M5: auto-checkout only opens files whose content really differs from the have revision,
// and never locks an out-of-date exclusive file.
TEST(Safety_autocheckout_ignores_unchanged_files) {
    Harness h(MockOptions{}, "gitp4_safety6.txt");
    CHECK(h.Start());
    h.st->autoCheckout = true;  // the watcher itself is Windows-only: events are injected
    MockWriteLocalFile(h.st->backend, L("Engine\\Renderer.cpp"), "// really changed\n");
    MockWriteLocalFile(h.st->backend, L("Game\\Content\\Maps\\Level1.umap"), "changed binary");
    testhooks::InjectWatchEvents(*h.st, {L("Game\\src\\Enemy.h"), L("Game\\src\\Level.cpp"),
                                         L("Game\\Content\\Characters\\Hero_Diffuse.png"), L("Engine\\Renderer.cpp"),
                                         L("Game\\Content\\Maps\\Level1.umap")});
    CHECK(h.RunUntil([&] { return h.st->watchPending.empty() && !h.st->watchBatchInFlight && h.Idle(); }));
    h.Refresh();
    CHECK_EQ(h.LogCount("p4 diff -se"), size_t(1));
    CHECK(h.Opened("Renderer.cpp"));
    CHECK(!h.Opened("Enemy.h"));
    CHECK(!h.Opened("Level.cpp"));
    CHECK(!h.Opened("Hero_Diffuse.png"));   // +l and unchanged: no lock taken
    CHECK(!h.Opened("Level1.umap"));        // +l and out of date: conflict, no lock
    CHECK_EQ(h.LogCount("p4 edit", "Enemy.h"), size_t(0));
    bool staleBanner = false;
    for (const auto& c : h.st->conflicts)
        if (c.path.find("Level1.umap") != std::string::npos && c.reason.find("out of date") != std::string::npos)
            staleBanner = true;
    CHECK(staleBanner);
}

// H4: the commit aborts if the changelist on the server holds other files than confirmed;
// staging is refused while a commit runs.
TEST(Safety_commit_aborts_when_changelist_differs) {
    Harness h(MockOptions{}, "gitp4_safety7.txt");
    CHECK(h.Start());
    const int cl = h.st->stagingChange;
    CHECK(cl > 0);
    CHECK(h.Staged("GameState.h"));
    // A reopen that lands on the server before the submit (e.g. still queued) - the UI rows
    // (what the confirmation showed) don't have it.
    h.st->backend->Reopen({D("Game/src/Player.h")}, cl, {});
    h.st->summary = "Only GameState";
    ui::DoCommit(*h.st);
    CHECK(h.st->committing);
    const UiFile* playerCpp = h.Row("Player.cpp");
    if (playerCpp) ui::Stage(*h.st, {playerCpp->key});
    CHECK(h.Toast("wait until the commit"));
    CHECK(h.WaitIdle());
    h.Run(2);
    CHECK(!h.st->committing);
    CHECK(!h.Toast("Committed change"));
    CHECK(h.Toast("Commit failed"));
    CHECK_EQ(h.st->stagingChange, cl);
    CHECK_EQ(h.st->summary, std::string("Only GameState"));
    CHECK(h.Staged("GameState.h") && h.Staged("Player.h"));
    CHECK(!h.Staged("Player.cpp"));
}

// H1/H2: Pull always previews first; with "clobber" and a locally changed (not checked out)
// incoming file the sync is blocked.
TEST(Safety_pull_blocked_on_clobber_overlap) {
    MockOptions o;
    o.clientOptions = "noallwrite clobber nocompress unlocked nomodtime normdir";
    Harness h(o, "gitp4_safety8.txt");
    CHECK(h.Start());
    const std::string mine = "# my local notes, not checked out\n";
    MockWriteLocalFile(h.st->backend, L("Game\\README.md"), mine);
    const size_t previewsBefore = h.LogCount("p4 sync -n");
    ui::RequestPull(*h.st);
    CHECK(h.RunUntil([&] { return h.st->modal == ModalKind::Pull; }));
    CHECK(h.LogCount("p4 sync -n") == previewsBefore + 1);   // fresh preview
    CHECK(!h.st->pullBlockedReason.empty());
    bool listed = false;
    for (const auto& p : h.st->pullOverlapLocal) listed = listed || p.find("README.md") != std::string::npos;
    CHECK(listed);
    h.Confirm();  // the Pull button is disabled; a forced confirm must not sync either
    ui::DoPull(*h.st);
    CHECK(h.WaitIdle());
    for (const auto& l : h.st->log)
        if (l.kind == LogLine::Kind::Command) CHECK(!(l.text.rfind("p4 sync", 0) == 0 && l.text.rfind("p4 sync -n", 0) != 0));
    CHECK(h.Disk("Game\\README.md") == mine);
    testhooks::CancelModal(*h.st);
    h.Run(3);
}

TEST(Safety_pull_noclobber_allowed_and_up_to_date_needs_no_sync) {
    Harness h(MockOptions{}, "gitp4_safety9.txt");
    CHECK(h.Start());
    ui::RequestPull(*h.st);
    CHECK(h.RunUntil([&] { return h.st->modal == ModalKind::Pull; }));
    CHECK(h.st->pullBlockedReason.empty());
    h.Confirm();
    CHECK(h.RunUntil([&] { return h.Toast("Pulled") && h.Idle(); }));
    h.Refresh();
    CHECK(h.st->incoming.empty());
    // nothing incoming: no modal and no sync at all
    const size_t syncs = h.LogCount("p4 sync") - h.LogCount("p4 sync -n");
    ui::RequestPull(*h.st);
    CHECK(h.WaitIdle());
    h.Run(2);
    CHECK(h.st->modal != ModalKind::Pull);
    CHECK(h.Toast("Already up to date"));
    CHECK_EQ(h.LogCount("p4 sync") - h.LogCount("p4 sync -n"), syncs);
}

// Go back to an old submitted change (previewed first, nothing synced before confirming), then
// "Back to latest" (Pull) restores head.
TEST(Safety_go_back_to_change_and_return) {
    Harness h(MockOptions{}, "gitp4_safety_goback.txt");
    CHECK(h.Start());
    ui::LoadHistory(*h.st);
    CHECK(h.RunUntil([&] { return h.st->historyLoaded && h.st->history.size() >= 2; }));
    const int oldest = h.st->history.back().number;
    const size_t realSyncs = h.LogCount("p4 sync") - h.LogCount("p4 sync -n");
    ui::RequestGoBack(*h.st, oldest);
    CHECK(h.RunUntil([&] { return h.st->modal == ModalKind::GoBack || h.Toast("Already at change"); }));
    if (h.st->modal == ModalKind::GoBack) {
        CHECK_EQ(h.LogCount("p4 sync") - h.LogCount("p4 sync -n"), realSyncs);  // preview only
        CHECK(h.st->goBackBlockedReason.empty());
        h.Confirm();
        const bool okGo = h.RunUntil([&] { return h.Toast("Workspace is now at change") && h.Idle(); });
        if (!okGo) for (size_t i = h.st->log.size() > 8 ? h.st->log.size() - 8 : 0; i < h.st->log.size(); ++i) std::printf("LOG %s\n", h.st->log[i].text.c_str());
        CHECK(okGo);
        // and back to now
        ui::RequestPull(*h.st);
        CHECK(h.RunUntil([&] { return h.st->modal == ModalKind::Pull; }));
        h.Confirm();
        CHECK(h.RunUntil([&] { return h.st->workspaceAt == 0 && h.Idle(); }));
        h.Refresh();
        CHECK(h.st->incoming.empty());
    }
}

// L3: "Stage all" including files deleted on disk asks first.
TEST(Safety_stage_all_with_deletes_asks) {
    Harness h(MockOptions{}, "gitp4_safety10.txt");
    CHECK(h.Start());
    std::vector<std::string> keys;
    for (const auto& r : h.st->rows)
        if (r.group == UiFile::Group::Changes && r.notOpened) keys.push_back(r.key);
    CHECK(keys.size() > 1);
    CHECK(ui::CountStageDeletes(*h.st, keys) == 1);  // OldCollision.cpp
    ui::Stage(*h.st, keys);
    CHECK(h.st->modal == ModalKind::StageDeletes);
    CHECK(h.LogCount("p4 reconcile -c") == 0);
    h.Confirm();
    CHECK(h.WaitIdle());
    h.Run(2);
    CHECK(h.Staged("OldCollision.cpp"));
}

// H7: settings are written atomically and keyed per server|client; safety state isn't stored.
TEST(Safety_settings_per_workspace) {
    std::string path;
    {
        Harness h(MockOptions{}, "gitp4_safety11.txt");
        CHECK(h.Start());
        path = h.st->settingsPath;
        CHECK(h.st->rememberedStaging == h.st->stagingChange);
        ui::SaveSettings(*h.st);
        std::ifstream in(path);
        std::string all((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(all.find("ws.ssl:perforce.buas.nl:1666|leon_DESKTOP_262667.stagingChange=" +
                       std::to_string(h.st->stagingChange)) != std::string::npos);
        CHECK(all.find("stashApplied") == std::string::npos);
        CHECK(all.find("allWrite") == std::string::npos);
        CHECK(!std::filesystem::exists(path + ".tmp"));
    }
}

// A checked-out file whose content is back to the server version leaves Changes by itself; a file that
// really differs stays.
TEST(Safety_unchanged_again_leaves_changes) {
    Harness h(MockOptions{}, "gitp4_safety_unchanged.txt");
    CHECK(h.Start());
    const UiFile* e = h.Row("Enemy.cpp");  // modified on disk, not checked out: shown in Changes
    CHECK(e && e->notOpened);
    if (!e) return;
    const std::string changed = h.Disk("Game\\src\\Enemy.cpp");
    std::string have;
    bool got = false;
    h.st->backend->PrintHave(D("Game/src/Enemy.cpp"), [&](const Result&, std::string t) { have = std::move(t); got = true; });
    CHECK(h.RunUntil([&] { return got; }));
    CHECK(!have.empty() && have != changed);

    ui::Stage(*h.st, {e->key});
    CHECK(h.RunUntil([&] { return h.Staged("Enemy.cpp") && h.Idle(); }));
    h.Refresh();
    CHECK(h.Staged("Enemy.cpp"));                       // really changed: never reverted
    CHECK(h.Disk("Game\\src\\Enemy.cpp") == changed);

    MockWriteLocalFile(h.st->backend, L("Game\\src\\Enemy.cpp"), have);  // the user undoes the edit
    h.Refresh();
    CHECK(h.RunUntil([&] { return h.Row("Enemy.cpp") == nullptr && h.Idle(); }));
    CHECK(h.LogCount("p4 revert -a", "Enemy.cpp") >= 1);
    CHECK(h.Toast("back to the server version"));
    CHECK(h.Disk("Game\\src\\Enemy.cpp") == have);     // the file itself is untouched
}


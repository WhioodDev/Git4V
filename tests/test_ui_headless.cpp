// Runs the whole UI headless (no renderer, no platform window) on the mock backend for a few
// hundred frames and drives the main workflows. Any IM_ASSERT failure aborts the test binary.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <thread>

#include "Test.h"
#include "app/App.h"
#include "imgui.h"
#include "imgui_internal.h"  // window order / hovered id for the settings combo test
#include "mock/MockBackend.h"
#include "ui/Actions.h"
#include "ui/AppState.h"
#include "ui/UiCommon.h"

using namespace gitp4;

namespace {

struct Headless {
    ImGuiContext* ctx = nullptr;
    int frames = 0;
    std::function<void()> preFrame;  // runs after NewFrame, before App::Frame

    Headless() {
        IMGUI_CHECKVERSION();
        ctx = ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.ConfigFlags |= ImGuiConfigFlags_DockingEnable | ImGuiConfigFlags_NavEnableKeyboard;
        io.IniFilename = nullptr;
        io.ConfigErrorRecoveryEnableAssert = true;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
        ImGui::StyleColorsDark();
    }
    ~Headless() { ImGui::DestroyContext(ctx); }

    void Frame(App& app) {
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(1600, 900);
        io.DeltaTime = 1.0f / 60.0f;
        ImGui::NewFrame();
        if (preFrame) {
            preFrame();
            preFrame = nullptr;
        }
        app.Frame();
        ImGui::Render();
        // "null renderer" for the dynamic texture system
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
        ++frames;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    template <typename Pred>
    bool RunUntil(App& app, Pred pred, int maxFrames = 1500) {
        for (int i = 0; i < maxFrames; ++i) {
            Frame(app);
            if (pred()) return true;
        }
        return false;
    }
    void Run(App& app, int n) {
        for (int i = 0; i < n; ++i) Frame(app);
    }
};

const UiFile* RowByName(const AppState& st, const std::string& name) {
    for (const auto& r : st.rows)
        if (r.name == name) return &r;
    return nullptr;
}

bool IsStaged(const AppState& st, const std::string& name) {
    const UiFile* r = RowByName(st, name);
    return r && r->group == UiFile::Group::Staged;
}

size_t StagedCount(const AppState& st) { return ui::StagedKeys(st).size(); }

bool ToastContains(const AppState& st, const std::string& text) {
    for (const auto& t : st.toasts)
        if (t.text.find(text) != std::string::npos) return true;
    return false;
}

bool LogContains(const AppState& st, const std::string& text) {
    for (const auto& l : st.log)
        if (l.text.find(text) != std::string::npos) return true;
    return false;
}

bool Idle(const AppState& st) { return !st.backend->Busy() && st.refreshInFlight == 0 && st.refreshWanted == 0; }

std::string TempSettings(const char* name) {
    std::filesystem::path p = std::filesystem::temp_directory_path() / name;
    std::error_code ec;
    std::filesystem::remove(p, ec);
    return p.string();
}

}  // namespace

TEST(UI_headless_mock) {
    Headless h;
    App app(CreateMockBackend());
    AppState* stp = testhooks::Current();
    CHECK(stp != nullptr);
    if (!stp) return;
    AppState& st = *stp;
    st.settingsPath = TempSettings("gitp4_test_settings.txt");
    app.Init();

    // ---- startup: connect + refresh, read-only only -----------------------------------
    CHECK(h.RunUntil(app, [&] { return st.conn == ConnState::Connected && st.openedLoaded && st.reconcileLoaded &&
                                        st.incomingLoaded && Idle(st); }));
    CHECK(st.conn == ConnState::Connected);
    for (const auto& l : st.log) {
        if (l.kind != LogLine::Kind::Command) continue;
        const std::string& c = l.text;
        const bool readOnly = c.rfind("p4 info", 0) == 0 || c.rfind("p4 opened", 0) == 0 ||
                              c.rfind("p4 reconcile -n", 0) == 0 || c.rfind("p4 sync -n", 0) == 0 ||
                              c.rfind("p4 changes", 0) == 0 || c.rfind("p4 fstat", 0) == 0 ||
                              c.rfind("p4 ignores", 0) == 0;
        if (!readOnly) std::printf("  unexpected startup command: %s\n", c.c_str());
        CHECK(readOnly);
    }
    CHECK(st.stagingChange > 0);           // found the leftover "[GitP4 staging]" changelist

    // ---- adds that now match P4IGNORE: flagged, and "Unmark" reverts them (files stay) ---
    CHECK(h.RunUntil(app, [&] { return st.ignoredAdds.size() == 2; }));
    {
        const UiFile* suo = RowByName(st, ".suo");
        const UiFile* logf = RowByName(st, "Game.log");
        CHECK(suo && suo->ignoredAdd);
        CHECK(logf && logf->ignoredAdd);
        ui::RequestUnmarkIgnoredAdds(st);
        CHECK_EQ(st.modalKeys.size(), size_t(2));
        testhooks::ConfirmModal(st);
        CHECK(h.RunUntil(app, [&] { return Idle(st) && RowByName(st, "Game.log") == nullptr ? true :
                                     (RowByName(st, "Game.log") && !RowByName(st, "Game.log")->e.opened); }));
        const UiFile* after = RowByName(st, "Game.log");
        CHECK(after == nullptr || !after->e.opened);  // not opened any more
        CHECK(st.ignoredAdds.empty());
    }
    CHECK_EQ(st.incoming.size(), size_t(3));  // Pull (3)
    CHECK(IsStaged(st, "GameState.h"));
    const UiFile* enemy = RowByName(st, "Enemy.cpp");
    CHECK(enemy && enemy->notOpened && enemy->group == UiFile::Group::Changes);
    const UiFile* camera = RowByName(st, "Camera.cpp");
    CHECK(camera && camera->group == UiFile::Group::Other);
    CHECK(RowByName(st, "Shotgun.cpp") != nullptr);
    CHECK(RowByName(st, "OldCollision.cpp") != nullptr);
    const UiFile* menu = RowByName(st, "MainMenu.uasset");
    CHECK(menu && menu->e.exclusive);

    // ---- stage: one not-opened file (reconcile) + one opened file (reopen) -------------
    std::string enemyKey = enemy ? enemy->key : "";
    const UiFile* playerH = RowByName(st, "Player.h");
    CHECK(playerH != nullptr);
    std::string playerHKey = playerH ? playerH->key : "";
    ui::Stage(st, {enemyKey, playerHKey});
    CHECK(h.RunUntil(app, [&] { return IsStaged(st, "Enemy.cpp") && IsStaged(st, "Player.h") && Idle(st); }));
    CHECK(RowByName(st, "Enemy.cpp") && !RowByName(st, "Enemy.cpp")->notOpened);

    // unstage + restage
    ui::Unstage(st, {playerHKey});
    CHECK(h.RunUntil(app, [&] { return !IsStaged(st, "Player.h") && Idle(st); }));
    ui::Stage(st, {playerHKey});
    CHECK(h.RunUntil(app, [&] { return IsStaged(st, "Player.h") && Idle(st); }));

    // ---- diff of a workspace file ------------------------------------------------------
    ui::SelectWorkspaceFile(st, playerHKey);
    CHECK(h.RunUntil(app, [&] { return st.diff.doc && !st.diff.loading; }));
    CHECK(st.diff.doc && !st.diff.doc->rows.empty() && st.diff.doc->added > 0 && st.diff.doc->error.empty());
    // binary file -> card, no line diff
    if (menu) {
        ui::SelectWorkspaceFile(st, RowByName(st, "MainMenu.uasset")->key);
        CHECK(h.RunUntil(app, [&] { return st.diff.doc && !st.diff.loading; }, 100));
        CHECK(st.diff.doc && st.diff.doc->binary);
    }
    // new file (not in depot yet) -> "" vs local
    ui::SelectWorkspaceFile(st, RowByName(st, "Shotgun.cpp")->key);
    CHECK(h.RunUntil(app, [&] { return st.diff.doc && !st.diff.loading; }, 100));
    CHECK(st.diff.doc && st.diff.doc->removed == 0 && st.diff.doc->added > 10);

    // ---- commit through the confirmation modal ------------------------------------------
    const size_t staged = StagedCount(st);
    CHECK_EQ(staged, size_t(3));  // GameState.h, Enemy.cpp, Player.h
    ui::RequestCommit(st);
    CHECK(st.modal == ModalKind::None);  // summary empty -> no commit
    st.summary = "Enemy: fix slope bug";
    ui::RequestCommit(st);
    CHECK(st.modal == ModalKind::Commit);
    h.Run(app, 5);  // modal is drawn for a few frames
    CHECK(st.modal == ModalKind::Commit);
    testhooks::ConfirmModal(st);
    CHECK(h.RunUntil(app, [&] { return ToastContains(st, "Committed change") && Idle(st); }));
    CHECK_EQ(StagedCount(st), size_t(0));
    CHECK_EQ(st.stagingChange, 0);
    CHECK(st.summary.empty());
    CHECK(RowByName(st, "Enemy.cpp") == nullptr);

    // ---- discard (revert) through its modal ---------------------------------------------
    const UiFile* playerCpp = RowByName(st, "Player.cpp");
    CHECK(playerCpp != nullptr);
    if (playerCpp) {
        ui::RequestDiscard(st, {playerCpp->key});
        CHECK(st.modal == ModalKind::Discard);
        h.Run(app, 3);
        testhooks::ConfirmModal(st);
        CHECK(h.RunUntil(app, [&] { return RowByName(st, "Player.cpp") == nullptr && Idle(st); }));
    }
    // not-opened files can be discarded too (p4 sync -f <file>#have) once the user confirms
    const UiFile* oldColl = RowByName(st, "OldCollision.cpp");
    CHECK(oldColl && oldColl->notOpened && ui::CanDiscard(*oldColl));
    if (oldColl) {
        CHECK(ui::DiscardKindOf(*oldColl) == ui::DiscardKind::Restore || ui::DiscardKindOf(*oldColl) == ui::DiscardKind::DeleteNew);
        ui::RequestDiscard(st, {oldColl->key});
        CHECK(st.modal == ModalKind::Discard);
        h.Run(app, 3);
        testhooks::ConfirmModal(st);
        CHECK(h.RunUntil(app, [&] { return RowByName(st, "OldCollision.cpp") == nullptr && Idle(st); }));
    }

    // ---- pull through its modal ----------------------------------------------------------
    ui::RequestPull(st);  // previews first (sync -n + reconcile -n), then opens the modal
    CHECK(h.RunUntil(app, [&] { return st.modal == ModalKind::Pull; }));
    h.Run(app, 3);
    testhooks::ConfirmModal(st);
    CHECK(h.RunUntil(app, [&] { return ToastContains(st, "Pulled") && Idle(st) && st.incoming.empty(); }));

    // ---- history ----------------------------------------------------------------------------
    h.preFrame = [] { ImGui::SetWindowFocus("###History"); };
    CHECK(h.RunUntil(app, [&] { return st.historyLoaded && Idle(st); }));
    CHECK_EQ(st.history.size(), size_t(50));
    CHECK(!st.history.empty() && st.history[0].description.find("Enemy: fix slope bug") == 0);
    if (st.history.size() > 1) {
        ui::SelectHistoryChange(st, st.history[1].number);
        CHECK(h.RunUntil(app, [&] { return !st.detailLoading && st.diff.doc && !st.diff.loading && Idle(st); }));
        CHECK(!st.detail.files.empty());
        CHECK(st.diff.target.kind == DiffTarget::Kind::History);
        CHECK(st.diff.doc && st.diff.doc->error.empty());
    }
    ui::SelectHistoryChange(st, st.history[0].number);
    CHECK(h.RunUntil(app, [&] { return !st.detailLoading && st.diff.doc && !st.diff.loading && Idle(st); }));
    CHECK_EQ(st.detail.files.size(), size_t(3));
    CHECK(st.diff.doc && !st.diff.doc->rows.empty());
    st.historyMax += 50;
    ui::LoadHistory(st);
    CHECK(h.RunUntil(app, [&] { return !st.historyLoading && Idle(st); }));
    CHECK(st.history.size() > 50);
    CHECK_EQ(st.lastTab, std::string("history"));

    // ---- stash / unstash --------------------------------------------------------------------
    h.preFrame = [] { ImGui::SetWindowFocus("###Changes"); };
    MockWriteLocalFile(st.backend, "F:\\BUAS\\Perforce\\Game\\src\\Enemy.h", "#pragma once\n// changed in an editor\n");
    ui::RequestRefresh(st, kRefreshAll);
    CHECK(h.RunUntil(app, [&] { return RowByName(st, "Enemy.h") != nullptr && Idle(st); }));
    if (RowByName(st, "Enemy.h")) ui::Stage(st, {RowByName(st, "Enemy.h")->key});
    CHECK(h.RunUntil(app, [&] { return IsStaged(st, "Enemy.h") && Idle(st); }));
    ui::RequestStash(st);
    CHECK(st.modal == ModalKind::Stash);
    h.Run(app, 3);
    testhooks::ConfirmModal(st);
    CHECK(h.RunUntil(app, [&] { return ToastContains(st, "Stashed") && Idle(st); }));
    CHECK(st.stashChange > 0);
    CHECK(RowByName(st, "Enemy.h") == nullptr);  // reverted locally
    ui::RequestUnstash(st);
    CHECK(st.modal == ModalKind::Unstash);
    h.Run(app, 3);
    testhooks::ConfirmModal(st);
    CHECK(h.RunUntil(app, [&] { return IsStaged(st, "Enemy.h") && Idle(st); }));

    // cancel path of a modal
    st.summary = "will be cancelled";
    ui::RequestCommit(st);
    h.Run(app, 2);
    testhooks::CancelModal(st);
    h.Run(app, 3);
    CHECK(st.modal == ModalKind::None);
    CHECK(IsStaged(st, "Enemy.h"));

    // ---- settings: allwrite + no manual checkout ---------------------------------------------
    st.showSettings = true;
    auto writableCalls = std::make_shared<std::atomic<int>>(0);
    st.makeWritable = [writableCalls](const std::string&) { ++*writableCalls; return 3; };  // never touch a real folder
    ui::DoSetAllWrite(st, true);  // no confirmation any more
    CHECK(h.RunUntil(app, [&] { return st.allWriteKnown && st.allWrite && Idle(st); }));
    CHECK(h.RunUntil(app, [&] { return ToastContains(st, "Made 3 files writable"); }, 300));
    CHECK_EQ(writableCalls->load(), 1);  // the files already on disk are unlocked too
    ui::SetAutoCheckout(st, true);
    CHECK(st.modal == ModalKind::AutoCheckoutInfo);
    CHECK(!st.autoCheckout);
    h.Run(app, 3);
    testhooks::ConfirmModal(st);
    h.Run(app, 5);
    CHECK(st.autoCheckout);
    {
        std::ifstream in(st.settingsPath);
        std::string all((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(all.find("autoCheckout=1") != std::string::npos);
        CHECK(HasClientOption(st.info.clientOptions, "allwrite"));  // read from the server, not stored
    }
    ui::SetAutoCheckout(st, false);
    CHECK(!st.autoCheckout);

    // keep drawing to reach a decent frame count with everything visible
    if (h.frames < 300) h.Run(app, 300 - h.frames);
    CHECK(h.frames >= 300);
    CHECK(LogContains(st, "p4 submit"));
    app.Shutdown();
    std::error_code ec;
    std::filesystem::remove(st.settingsPath, ec);
}

TEST(UI_headless_not_logged_in) {
    Headless h;
    MockOptions o;
    o.loggedIn = false;
    App app(CreateMockBackendEx(o));
    AppState& st = *testhooks::Current();
    st.settingsPath = TempSettings("gitp4_test_settings2.txt");
    app.Init();
    CHECK(h.RunUntil(app, [&] { return st.conn == ConnState::Failed; }, 300));
    CHECK(st.connError.find("not logged in") != std::string::npos);
    h.Run(app, 10);  // draws the card
    // Retry goes back through Connect (still logged out in the mock).
    ui::Connect(st);
    CHECK(st.conn == ConnState::Connecting);
    CHECK(h.RunUntil(app, [&] { return st.conn == ConnState::Failed; }, 300));
    app.Shutdown();
}

// Regression: the "Interface size" dropdown in Settings did nothing. The sheet (and the dim layer)
// were raised to the front every frame, which put the dropdown's popup window behind them.
TEST(UI_settings_interface_size_dropdown) {
    Headless h;
    App app(CreateMockBackend());
    AppState& st = *testhooks::Current();
    st.settingsPath = TempSettings("gitp4_test_settings3.txt");
    app.Init();
    CHECK(h.RunUntil(app, [&] { return st.conn == ConnState::Connected && Idle(st); }));
    st.showSettings = true;
    h.Run(app, 5);

    ImGuiContext& g = *ImGui::GetCurrentContext();
    ImGuiWindow* sheet = ImGui::FindWindowByName("Settings###settings");
    CHECK(sheet != nullptr);
    if (!sheet) return;
    const ImGuiID comboId = sheet->GetID("##uiscale");

    // Find the combo by hovering: it sits in the "Appearance" row, right of the "Interface size" label.
    ImGuiIO& io = ImGui::GetIO();
    const float x = sheet->Pos.x + ui::Px(22 + 100 + 12 + 40);
    bool found = false;
    for (float y = sheet->Pos.y; y < sheet->Pos.y + sheet->Size.y && !found; y += 3.0f) {
        io.AddMousePosEvent(x, y);
        h.Frame(app);
        found = g.HoveredId == comboId;
    }
    CHECK(found);
    if (!found) return;

    io.AddMouseButtonEvent(0, true);
    h.Frame(app);
    io.AddMouseButtonEvent(0, false);
    h.Run(app, 3);

    CHECK(st.showSettings);  // opening the dropdown must not close the sheet
    CHECK(ImGui::IsPopupOpen(static_cast<ImGuiID>(0), ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel));
    int sheetOrder = -1, popupOrder = -1;
    for (int i = 0; i < g.Windows.Size; ++i) {
        if (g.Windows[i] == sheet) sheetOrder = i;
        if (g.Windows[i]->Flags & ImGuiWindowFlags_Popup) popupOrder = i;
    }
    CHECK(popupOrder >= 0);
    CHECK(popupOrder > sheetOrder);  // drawn on top of the sheet, not hidden behind it

    h.Run(app, 5);  // stays in front on later frames too
    sheetOrder = popupOrder = -1;
    for (int i = 0; i < g.Windows.Size; ++i) {
        if (g.Windows[i] == sheet) sheetOrder = i;
        if (g.Windows[i]->Flags & ImGuiWindowFlags_Popup) popupOrder = i;
    }
    CHECK(popupOrder > sheetOrder);
    app.Shutdown();
    std::error_code ec;
    std::filesystem::remove(st.settingsPath, ec);
}

// Themes: the palette really switches, and the choice survives a restart (settings file).
TEST(UI_theme_switch_and_persist) {
    const ImVec4 darkPanel = (ui::SetPalette(ThemeId::Dark), ui::pal::BgPanel);
    ui::SetPalette(ThemeId::Light);
    const ImVec4 lightPanel = ui::pal::BgPanel;
    ui::SetPalette(ThemeId::Kanagawa);
    const ImVec4 kanaPanel = ui::pal::BgPanel;
    CHECK(lightPanel.x > 0.9f && darkPanel.x < 0.2f);  // light is light, dark is dark
    CHECK(kanaPanel.x != darkPanel.x || kanaPanel.z != darkPanel.z);
    CHECK(ui::ThemeIsDark(ThemeId::Kanagawa) && !ui::ThemeIsDark(ThemeId::Light));
    ui::SetPalette(ThemeId::Dark);
    CHECK(ui::pal::BgPanel.x == darkPanel.x);          // and back again, exactly

    ThemeId t = ThemeId::Dark;
    CHECK(ui::ThemeFromKey("kanagawa", t) && t == ThemeId::Kanagawa);
    CHECK(!ui::ThemeFromKey("nonsense", t));

    const std::string path = TempSettings("gitp4_test_theme.txt");
    {
        AppState a;
        a.settingsPath = path;
        a.theme = ThemeId::Light;
        ui::SaveSettings(a);
    }
    {
        AppState b;
        b.settingsPath = path;
        ui::LoadSettings(b);
        CHECK(b.theme == ThemeId::Light);
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// allwrite unlocks the files that are already on disk (real function, temp folder).
TEST(UI_update_version_and_release_parsing) {
    CHECK(ui::IsNewerVersion("v1.2.0", "1.1.9"));
    CHECK(ui::IsNewerVersion("1.10.0", "1.9.5"));
    CHECK(ui::IsNewerVersion("v2.0", "1.9.9"));
    CHECK(!ui::IsNewerVersion("v1.0.0", "1.0.0"));
    CHECK(!ui::IsNewerVersion("1.0", "1.0.0"));
    CHECK(!ui::IsNewerVersion("v0.9.0", "1.0.0"));
    CHECK(!ui::IsNewerVersion("garbage", "1.0.0"));
    const std::string sha(64, 'a');
    const std::string json =
        "{\"tag_name\":\"v1.2.0\",\"name\":\"Git4V 1.2.0\",\"assets\":[{\"name\":\"notes.txt\",\"digest\":\"sha256:" +
        std::string(64, 'b') + "\",\"browser_download_url\":\"https://github.com/x/notes.txt\"},{\"name\":\"Git4V-Setup.exe\","
        "\"uploader\":{\"login\":\"u\"},\"digest\":\"sha256:" + sha +
        "\",\"browser_download_url\":\"https://github.com/WhioodDev/Git4V/releases/download/v1.2.0/Git4V-Setup.exe\"}]}";
    ReleaseInfo r;
    CHECK(ui::ParseLatestRelease(json, r));
    CHECK_EQ(r.tag, std::string("v1.2.0"));
    CHECK_EQ(r.sha256, sha);
    CHECK(r.url.find("Git4V-Setup.exe") != std::string::npos);
    // no digest -> refused; foreign host -> refused
    std::string noDigest = json;
    noDigest.replace(noDigest.find("\"digest\":\"sha256:" + sha), 8, "\"dgst\"");
    CHECK(!ui::ParseLatestRelease(noDigest, r));
    std::string evil = json;
    evil.replace(evil.find("https://github.com/WhioodDev"), 18, "https://evil.test/");
    CHECK(!ui::ParseLatestRelease(evil, r));
}

TEST(UI_all_themes_valid) {
    auto luma = [](const ImVec4& c) { return 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z; };
    CHECK(ui::AllThemes().size() >= 13);
    std::set<std::string> keys, names;
    for (ThemeId t : ui::AllThemes()) {
        ThemeId back = ThemeId::Dark;
        CHECK(ui::ThemeFromKey(ui::ThemeKey(t), back) && back == t);
        CHECK(keys.insert(ui::ThemeKey(t)).second && names.insert(ui::ThemeName(t)).second);
        ui::SetPalette(t);
        // readable: text clearly differs from the background, light themes really are light
        CHECK(std::fabs(luma(ui::pal::TextPrimary) - luma(ui::pal::BgPanel)) > 0.35f);
        CHECK((luma(ui::pal::BgPanel) < 0.5f) == ui::ThemeIsDark(t));
        CHECK(std::fabs(luma(ui::pal::Accent) - luma(ui::pal::OnAccent)) > 0.25f);
    }
    ui::SetPalette(ThemeId::Dark);
}

TEST(UI_make_files_read_only) {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "gitp4_test_readonly";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    const fs::path a = root / "a.txt", b = root / "b.txt";
    for (const auto& f : {a, b}) std::ofstream(f) << "x";
    auto writable = [&](const fs::path& f) {
        return (fs::status(f).permissions() & fs::perms::owner_write) != fs::perms::none;
    };
    CHECK_EQ(MakeFilesReadOnly({a.string(), (root / "missing.txt").string()}), 1);  // only the existing one
    CHECK(!writable(a) && writable(b));  // b was not listed: untouched
    CHECK_EQ(MakeFilesReadOnly({a.string()}), 0);  // already read-only
    MakeAllWritable(root.string());
    fs::remove_all(root, ec);
}

TEST(UI_make_all_writable) {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "gitp4_test_writable";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "sub" / "deeper", ec);
    const fs::perms kAllWrite = fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write;
    const fs::path a = root / "a.txt", b = root / "sub" / "deeper" / "b.txt", c = root / "sub" / "c.txt";
    for (const auto& f : {a, b, c}) std::ofstream(f) << "x";
    fs::permissions(a, kAllWrite, fs::perm_options::remove, ec);
    fs::permissions(b, kAllWrite, fs::perm_options::remove, ec);
    // (on Windows the READ-ONLY flag is "no write bit at all")
    auto writable = [&](const fs::path& f) {
        return (fs::status(f).permissions() & fs::perms::owner_write) != fs::perms::none;
    };
    CHECK(!writable(a) && !writable(b) && writable(c));
    CHECK_EQ(MakeAllWritable(root.string()), 2);   // only the two read-only ones count
    CHECK(writable(a) && writable(b) && writable(c));
    CHECK_EQ(MakeAllWritable(root.string()), 0);   // nothing left to do
    CHECK_EQ(MakeAllWritable((root / "missing").string()), 0);
    fs::remove_all(root, ec);
}


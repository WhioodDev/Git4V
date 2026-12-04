// Confirmation modals. Every destructive or server-changing action goes through one of these.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>

#include "imgui.h"
#include "imgui_internal.h"  // GetItemFlags
#include "ui/Actions.h"
#include "ui/UiCommon.h"

namespace gitp4 {
namespace ui {

static const char* PopupName(ModalKind k) {
    switch (k) {
        case ModalKind::Commit: return "Commit###m_commit";
        case ModalKind::Discard: return "Discard changes###m_discard";
        case ModalKind::Pull: return "Pull###m_pull";
        case ModalKind::GoBack: return "Go back###m_goback";
        case ModalKind::Stash: return "Stash###m_stash";
        case ModalKind::Unstash: return "Unstash###m_unstash";
        case ModalKind::AutoCheckoutInfo: return "Automatic checkout###m_autoco";
        case ModalKind::StageDeletes: return "Stage deleted files###m_stagedel";
        default: return nullptr;
    }
}

// Buttons sit right-aligned at the bottom: [Cancel] [Primary]. ConfirmButton() is called first by
// every modal, so it lays out both and remembers where CancelButton() goes.
static ImVec2 g_cancelPos;
static float g_cancelW = 0.0f;

// AlwaysAutoResize (used for every modal) sizes the popup to fit its content, capped at 90% of
// the viewport (see DrawModals) - but a long explanatory body (AutoCheckoutInfo) can
// still push Confirm/Cancel past the bottom of a short screen with no scrollbar to reach them
// again, leaving the modal effectively stuck. Capping the body's own height and scrolling it
// keeps the buttons below it always on screen, whatever the body's length or the monitor size.
static float ModalBodyMaxH() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    return std::min(Px(320), vp->WorkSize.y * 0.45f);
}

static bool IsDestructive(const AppState& st, const char* label) {
    if (st.modal == ModalKind::Discard) return std::string(label).rfind("Unmark", 0) != 0;
    return false;
}
// Destructive or server-option modals need a click; the others also confirm with Enter.
static bool EnterConfirms(const AppState& st) {
    return st.modal == ModalKind::Commit || st.modal == ModalKind::Pull || st.modal == ModalKind::Stash ||
           st.modal == ModalKind::Unstash || st.modal == ModalKind::AutoCheckoutInfo;
}

static bool ConfirmButton(AppState& st, const char* label, ImVec4 color) {
    (void)color;  // style comes from the modal kind (palette), see below
    ImGui::Dummy(ImVec2(0, Px(6)));
    const ImGuiStyle& style = ImGui::GetStyle();
    const float confirmW = std::max(ImGui::CalcTextSize(label, nullptr, true).x + style.FramePadding.x * 2.0f, Px(110));
    g_cancelW = std::max(ImGui::CalcTextSize("Cancel").x + style.FramePadding.x * 2.0f, Px(90));
    const float right = ImGui::GetWindowContentRegionMax().x;
    const float startX = std::max(ImGui::GetCursorPosX(), right - confirmW - style.ItemSpacing.x - g_cancelW);
    g_cancelPos = ImVec2(ImGui::GetWindowPos().x + startX - ImGui::GetScrollX(), ImGui::GetCursorScreenPos().y);
    ImGui::SetCursorPosX(startX + g_cancelW + style.ItemSpacing.x);
    const ImVec2 size(confirmW, ImGui::GetFrameHeight() + Px(4));
    bool clicked;
    const bool enter = EnterConfirms(st);
    if (IsDestructive(st, label)) {
        clicked = DangerButton(label, size);
    } else if (st.modal == ModalKind::StageDeletes) {
        ImGui::PushStyleColor(ImGuiCol_Button, pal::Warn);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Hex(0xE0AC3A));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, Hex(0xB8861C));
        ImGui::PushStyleColor(ImGuiCol_Text, pal::BgApp);
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
        clicked = ImGui::Button(label, size);
        ImGui::PopStyleColor(5);
    } else {
        clicked = PrimaryButton(label, size);
    }
    const bool disabled = (ImGui::GetItemFlags() & ImGuiItemFlags_Disabled) != 0;
    if (enter) {
        ImGui::SetItemDefaultFocus();
        const ImGuiIO& io = ImGui::GetIO();
        if (!disabled && !ImGui::IsWindowAppearing() && !io.KeyCtrl &&
            (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)))
            clicked = true;
        TooltipWithShortcut("Confirm", "Enter");
    }
    if (st.testConfirm) {
        st.testConfirm = false;
        clicked = true;
    }
    return clicked;
}

static bool CancelButton(AppState& st) {
    ImGui::SameLine();
    ImGui::SetCursorScreenPos(g_cancelPos);
    bool clicked = ImGui::Button("Cancel", ImVec2(g_cancelW, ImGui::GetFrameHeight() + Px(4)));
    if (!EnterConfirms(st)) ImGui::SetItemDefaultFocus();
    TooltipWithShortcut("Close without doing anything", "Esc");
    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) clicked = true;
    if (st.testCancel) {
        st.testCancel = false;
        clicked = true;
    }
    return clicked;
}

static void Close(AppState& st) {
    ImGui::CloseCurrentPopup();
    st.modal = ModalKind::None;
    st.testConfirm = st.testCancel = false;
}

static void Wrapped(const std::string& text, ImVec4 color = ImVec4(0, 0, 0, 0)) {
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 34.0f);
    if (color.w > 0.0f) ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextUnformatted(text.c_str());
    if (color.w > 0.0f) ImGui::PopStyleColor();
    ImGui::PopTextWrapPos();
}

// A bordered, scrolling list of files with status pills (incoming files: accent arrow).
static void FileList(const char* id, const std::vector<std::pair<FileAction, std::string>>& files) {
    const bool incoming = std::strcmp(id, "incoming") == 0;
    const float rowH = std::floor(ImGui::GetTextLineHeight() + Px(6));
    const float pad = Px(6);
    const float h = std::min(rowH * static_cast<float>(files.size()) + pad * 2.0f, rowH * 10.0f + pad * 2.0f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, pal::BgApp);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Px(8), pad));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    if (ImGui::BeginChild(id, ImVec2(ImGui::GetFontSize() * 34.0f, h), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float lineH = ImGui::GetTextLineHeight();
        const float pillH = std::floor(Px(16));
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(files.size()), rowH);
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const auto& f = files[static_cast<size_t>(i)];
                const ImVec2 p = ImGui::GetCursorScreenPos();
                float x = p.x;
                if (incoming) {
                    dl->AddText(ImVec2(x, p.y + (rowH - lineH) * 0.5f), ImGui::GetColorU32(pal::Accent), ICO_PULL);
                    x += pillH;
                } else {
                    StatusPill(dl, ImVec2(x, p.y + std::floor((rowH - pillH) * 0.5f)), pillH, f.first);
                    x += pillH;
                }
                const std::string& path = f.second;
                const size_t slash = path.find_last_of("/\\");
                const std::string dir = slash == std::string::npos ? std::string() : path.substr(0, slash + 1);
                const std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
                const float ty = p.y + std::floor((rowH - lineH) * 0.5f);
                x += Px(8);
                dl->AddText(ImVec2(x, ty), ImGui::GetColorU32(pal::TextMuted), dir.c_str());
                x += ImGui::CalcTextSize(dir.c_str()).x;
                dl->AddText(ImVec2(x, ty), ImGui::GetColorU32(pal::TextPrimary), name.c_str());
                ImGui::Dummy(ImVec2(x - p.x + ImGui::CalcTextSize(name.c_str()).x, rowH));
            }
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

static void CommitModal(AppState& st) {
    std::vector<std::pair<FileAction, std::string>> files;
    std::vector<std::string> warnings;
    for (const auto& r : st.rows) {
        if (r.group != UiFile::Group::Staged) continue;
        files.emplace_back(r.e.action, r.key);
        if (r.e.otherLock) warnings.push_back(r.name + " is locked by someone else - the commit will fail.");
        if (r.e.needsSync) warnings.push_back(r.name + " has a newer revision on the server - Pull and resolve first.");
        if (r.e.unresolved) warnings.push_back(r.name + " needs a resolve (use P4V) before it can be committed.");
    }
    ImGui::Text("Commit %s to %s as %s@%s?", Plural(files.size(), "file", "files").c_str(), st.info.serverAddress.c_str(),
                st.info.user.c_str(), st.info.client.c_str());
    Wrapped("Your teammates will get these changes on their next Pull. This is the same as Submit in P4V.", ColDim());
    ImGui::Spacing();
    ImGui::SeparatorText("Message");
    ImGui::TextUnformatted(Trim(st.summary).c_str());
    ImGui::SeparatorText("Files");
    FileList("files", files);
    for (const auto& w : warnings) Wrapped(w, ColWarn());
    ImGui::Spacing();
    if (ConfirmButton(st, "Commit", pal::Accent)) {
        Close(st);
        DoCommit(st);
        return;
    }
    if (CancelButton(st)) Close(st);
}

static void DiscardModal(AppState& st) {
    std::vector<std::pair<FileAction, std::string>> files;
    size_t unmarks = 0, reverts = 0, newFiles = 0, restores = 0;
    bool anyMove = false;
    for (const auto& k : st.modalKeys) {
        const UiFile* r = FindRow(st, k);
        if (!r) continue;
        files.emplace_back(r->e.action, k);
        switch (DiscardKindOf(*r)) {
            case DiscardKind::Unmark: ++unmarks; break;
            case DiscardKind::Revert: ++reverts; break;
            case DiscardKind::DeleteNew: ++newFiles; break;
            case DiscardKind::Restore: ++restores; break;
        }
        if (!r->notOpened && (r->e.action == FileAction::MoveAdd || r->e.action == FileAction::MoveDelete)) anyMove = true;
    }
    const bool allUnmark = !files.empty() && unmarks == files.size();
    if (allUnmark) {
        ImGui::TextUnformatted(("Stop adding " + Plural(files.size(), "file", "files") + " to Perforce?").c_str());
        Wrapped("The files stay on your disk exactly as they are. They're just no longer marked for add, "
                "so they won't be committed (p4 revert -k: the files on disk are not touched).", ColDim());
    } else {
        ImGui::TextColored(ColDeleted(), "This permanently throws away your local changes to %s.",
                           Plural(files.size(), "file", "files").c_str());
        if (reverts + restores > 0)
            Wrapped("Changed or deleted files go back to the version you last pulled (p4 revert for checked-out files, "
                    "p4 sync -f for the others). This can't be undone.", ColDim());
        if (newFiles > 0)
            Wrapped("New files that aren't in Perforce yet (A) are moved to the Recycle Bin.", ColWarn());
        if (unmarks > 0) Wrapped("New files already marked for add stay on disk, they just aren't marked for add any more (p4 revert -k).", ColDim());
        if (anyMove)
            Wrapped("Renamed/moved files are moved back: the file at the new name is DELETED from your disk and the "
                    "old name is restored, so changes you made after the rename are lost.", ColWarn());
    }
    ImGui::Spacing();
    FileList("files", files);
    ImGui::Spacing();
    std::string label = (allUnmark ? "Unmark " : "Discard ") + Plural(files.size(), "file", "files");
    if (ConfirmButton(st, label.c_str(), allUnmark ? ColAccentButton() : pal::DangerButton)) {
        Close(st);
        DoDiscard(st);
        return;
    }
    if (CancelButton(st)) {
        st.modalKeys.clear();
        Close(st);
    }
}

static void GoBackModal(AppState& st) {
    std::vector<std::pair<FileAction, std::string>> files;
    for (const auto& s : st.goBackFiles) {
        FileAction a = s.action == "added" ? FileAction::Add : s.action == "deleted" ? FileAction::Delete : FileAction::Edit;
        files.emplace_back(a, s.depotPath + (s.rev > 0 ? "#" + std::to_string(s.rev) : std::string()));
    }
    const bool blocked = !st.goBackBlockedReason.empty();
    ImGui::Text("Go back to change %d?", st.goBackChange);
    ImGui::TextColored(pal::TextMuted, "%s change", Plural(files.size(), "file", "files").c_str());
    ImGui::Spacing();
    FileList("incoming", files);
    if (!st.goBackOpened.empty()) {
        ImGui::Spacing();
        Wrapped("Staged files stay as they are:", ColWarn());
        for (const auto& p : st.goBackOpened) ImGui::BulletText("%s", p.c_str());
    }
    if (!st.goBackOverlapLocal.empty()) {
        ImGui::Spacing();
        Wrapped(blocked ? st.goBackBlockedReason : std::string("These changed files are skipped:"),
                blocked ? ColDeleted() : ColWarn());
        for (const auto& p : st.goBackOverlapLocal) ImGui::BulletText("%s", p.c_str());
    }
    ImGui::Spacing();
    ImGui::BeginDisabled(blocked);
    if (ConfirmButton(st, "Go back", pal::Accent) && !blocked) {
        Close(st);
        DoGoBack(st);
        ImGui::EndDisabled();
        return;
    }
    ImGui::EndDisabled();
    if (CancelButton(st)) Close(st);
}

static void PullModal(AppState& st) {
    std::set<std::string> opened, overlapLocalSet;
    for (const auto& e : st.opened) opened.insert(NormPath(e.depotPath));
    for (const auto& p : st.pullOverlapLocal) overlapLocalSet.insert(NormPath(p));
    std::vector<std::pair<FileAction, std::string>> files;
    std::vector<std::string> overlapOpened;
    for (const auto& s : st.incoming) {
        FileAction a = s.action == "added" ? FileAction::Add : s.action == "deleted" ? FileAction::Delete : FileAction::Edit;
        files.emplace_back(a, s.depotPath + "#" + std::to_string(s.rev));
        if (opened.count(NormPath(s.depotPath))) overlapOpened.push_back(s.depotPath);
    }
    const bool blocked = !st.pullBlockedReason.empty();
    ImGui::Text("Get %s from %s?", Plural(files.size(), "new file version", "new file versions").c_str(),
                st.info.serverAddress.c_str());
    ImGui::Spacing();
    FileList("incoming", files);
    if (!overlapOpened.empty()) {
        ImGui::Spacing();
        Wrapped("You have these files checked out and they also changed on the server. Pull doesn't touch your "
                "version; afterwards you have to resolve (merge) them in P4V before you can commit them:", ColWarn());
        for (const auto& p : overlapOpened) ImGui::BulletText("%s", p.c_str());
    }
    if (!st.pullOverlapLocal.empty()) {
        ImGui::Spacing();
        if (blocked) {
            Wrapped(st.pullBlockedReason + " Stage these files first (that checks them out, so Pull keeps your "
                    "version and you can merge), then Pull again:", ColDeleted());
        } else {
            Wrapped("You changed these files without checking them out. Your workspace has \"noclobber\", so Pull "
                    "skips them if they are writable (\"can't clobber writable file\") and they stay out of date. "
                    "A read-only file would be overwritten. Stage them first so your work is kept and can be merged:",
                    ColWarn());
        }
        for (const auto& p : st.pullOverlapLocal) ImGui::BulletText("%s", p.c_str());
    }
    ImGui::Spacing();
    ImGui::BeginDisabled(blocked);
    if (ConfirmButton(st, "Pull", pal::Accent) && !blocked) {
        Close(st);
        DoPull(st);
        ImGui::EndDisabled();
        return;
    }
    ImGui::EndDisabled();
    if (CancelButton(st)) Close(st);
}

static void StashModal(AppState& st) {
    std::vector<std::pair<FileAction, std::string>> files;
    for (const auto& r : st.rows)
        if (r.group == UiFile::Group::Staged) files.emplace_back(r.e.action, r.key);
    ImGui::Text("Stash %s?", Plural(files.size(), "staged file", "staged files").c_str());
    Wrapped("Git4V shelves them on the server (p4 shelve) in a \"[GitP4 stash]\" changelist and then reverts them "
            "locally, so your workspace is clean. Teammates can see shelved files in P4V. Use Unstash to get them back.",
            ColDim());
    Wrapped("The local revert only happens after the shelve succeeded, and only for files Git4V has checked are on "
            "the shelf; anything that wasn't shelved stays as it is. New files (A) stay on disk.", ColDim());
    ImGui::Spacing();
    FileList("files", files);
    ImGui::Spacing();
    if (ConfirmButton(st, "Stash", pal::Accent)) {
        Close(st);
        DoStash(st);
        return;
    }
    if (CancelButton(st)) Close(st);
}

static void UnstashModal(AppState& st) {
    ImGui::Text("Unstash shelved change %d?", st.stashChange);
    if (!st.stashShelved.empty()) {
        std::vector<std::pair<FileAction, std::string>> files;
        for (const auto& f : st.stashShelved) files.emplace_back(f.action, f.depotPath);
        FileList("files", files);
    }
    Wrapped("Git4V unshelves the files (p4 unshelve) and puts them in Staged. Before that it checks that none of "
            "them is checked out, changed on disk since stashing, or locked by a teammate - if one is, nothing is "
            "unshelved and you get the list. The stash (shelf) is only deleted after every file was restored.",
            ColDim());
    ImGui::Spacing();
    if (ConfirmButton(st, "Unstash", pal::Accent)) {
        Close(st);
        DoUnstash(st);
        return;
    }
    if (CancelButton(st)) Close(st);
}

static void StageDeletesModal(AppState& st) {
    std::vector<std::pair<FileAction, std::string>> deletes;
    for (const auto& k : st.modalKeys) {
        const UiFile* r = FindRow(st, k);
        if (r && r->notOpened && r->group != UiFile::Group::Staged && r->e.action == FileAction::Delete)
            deletes.emplace_back(r->e.action, k);
    }
    ImGui::TextColored(ColWarn(), "Stage %s that are deleted on your disk?", Plural(deletes.size(), "file", "files").c_str());
    Wrapped("These files are missing from your workspace. Staging opens them for delete (p4 reconcile); when you "
            "commit, they are deleted from the depot for the whole team. If they went missing by accident, "
            "cancel and restore them instead.", ColDim());
    ImGui::Spacing();
    FileList("deletes", deletes);
    ImGui::Spacing();
    if (ConfirmButton(st, "Stage all", pal::Warn)) {
        Close(st);
        StageConfirmed(st);
        return;
    }
    if (CancelButton(st)) {
        st.modalKeys.clear();
        Close(st);
    }
}

static void AutoCheckoutModal(AppState& st) {
    ImGui::TextUnformatted("Turn on No manual checkout?");
    ImGui::Spacing();
    ImGui::BeginChild("##acobody", ImVec2(0, ModalBodyMaxH()), ImGuiChildFlags_Borders);
    Wrapped("Git4V watches your workspace folder. When you save a file that's in Perforce but not checked out, "
            "Git4V runs `p4 edit` for you and it shows up under Changes - like git, you don't have to think about "
            "checking out.");
    ImGui::Spacing();
    Wrapped("- Only files whose content really changed are checked out (p4 diff -se), so a Pull or P4V \"Get "
            "Latest\" never checks anything out.");
    Wrapped("- Exclusive (+l) files (.uasset, .fbx, .png...) are checked out immediately so you get the lock before "
            "a teammate does. While you hold it nobody else can edit that file, so commit or discard soon. An "
            "exclusive file that is out of date is not locked: you get a warning to Pull first.");
    Wrapped("- If a teammate already has an exclusive file, Git4V can't check it out and shows a red banner: stop "
            "editing it and talk to them, because your changes can't be merged.");
    Wrapped("- New and deleted files are never added/deleted automatically; they just appear under Changes.");
    Wrapped("- Files listed in .p4ignore are skipped. Every command is shown in the Log.");
    ImGui::Spacing();
    Wrapped("Files that aren't checked out stay read-only on disk until Perforce knows you're editing them, so "
            "your editor may refuse to save until the checkout happens. Only available on Windows.",
            ColDim());
    ImGui::EndChild();
    ImGui::Spacing();
    if (ConfirmButton(st, "Turn on", pal::Accent)) {
        Close(st);
        EnableAutoCheckoutConfirmed(st);
        return;
    }
    if (CancelButton(st)) Close(st);
}

void DrawModals(AppState& st) {
    const char* name = PopupName(st.modal);
    if (!name) return;
    if (st.modalJustRequested) {
        ImGui::OpenPopup(name);
        st.modalJustRequested = false;
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    // Re-centred every frame: auto-resizing content (e.g. warnings) keeps it in the middle.
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.45f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(Px(460), 0), ImVec2(vp->WorkSize.x * 0.9f, vp->WorkSize.y * 0.9f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, Px(22, 18));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, Px(10));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, pal::BgElevated);
    ImGui::PushStyleColor(ImGuiCol_Border, pal::BorderStrong);
    const bool open = ImGui::BeginPopupModal(name, nullptr, ImGuiWindowFlags_AlwaysAutoResize |
                                                                ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoTitleBar);
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
    if (!open) {
        // Popup isn't open (e.g. closed externally): forget the request.
        if (!ImGui::IsPopupOpen(name)) st.modal = ModalKind::None;
        return;
    }
    {
        // Own header: semibold 16px title (the visible part of the popup name).
        const char* end = std::strstr(name, "###");
        const std::string title = end ? std::string(name, end) : std::string(name);
        PushBold(st, kFontTitle + 1.0f);
        ImGui::TextUnformatted(title.c_str());
        PopFont();
        ImGui::Dummy(ImVec2(0, Px(4)));
    }
    switch (st.modal) {
        case ModalKind::Commit: CommitModal(st); break;
        case ModalKind::Discard: DiscardModal(st); break;
        case ModalKind::Pull: PullModal(st); break;
        case ModalKind::GoBack: GoBackModal(st); break;
        case ModalKind::Stash: StashModal(st); break;
        case ModalKind::Unstash: UnstashModal(st); break;
        case ModalKind::AutoCheckoutInfo: AutoCheckoutModal(st); break;
        case ModalKind::StageDeletes: StageDeletesModal(st); break;
        default: Close(st); break;
    }
    ImGui::EndPopup();
}

}  // namespace ui
}  // namespace gitp4

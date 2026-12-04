// "Changes" panel = git status: Staged / Changes / Other changelists + commit box.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>

#include "imgui.h"
#include "misc/cpp/imgui_stdlib.h"
#include "ui/Actions.h"
#include "ui/UiCommon.h"

namespace gitp4 {
namespace ui {

static std::string RowTooltip(const UiFile& r) {
    std::string tip = r.key;
    if (!r.e.localPath.empty() && r.e.localPath != r.key) tip += "\n" + r.e.localPath;
    tip += "\nAction: " + std::string(ToString(r.e.action));
    if (!r.e.fileType.empty()) tip += "   Type: " + r.e.fileType;
    if (r.ignoredAdd) tip += "\n\nMarked for add, but it matches your ignore rules (P4IGNORE).";
    if (r.notOpened) tip += "\n\nnot checked out yet - staging it runs p4 reconcile to check it out";
    if (r.e.exclusive) tip += "\n\nExclusive (+l) file: only one person can have it checked out.";
    if (r.e.lockedByMe || (r.e.exclusive && r.e.opened)) tip += "\nYou hold the lock.";
    if (!r.e.otherOpen.empty()) {
        tip += r.e.otherLock ? "\n\nLocked by: " : "\n\nAlso opened by: ";
        for (size_t i = 0; i < r.e.otherOpen.size(); ++i) tip += (i ? ", " : "") + r.e.otherOpen[i];
    } else if (r.e.otherLock) {
        tip += "\n\nLocked by someone else.";
    }
    if (r.e.needsSync) tip += "\n\nA newer revision is on the server - Pull before committing.";
    if (r.e.unresolved) tip += "\n\nNeeds resolve (use P4V to resolve).";
    return tip;
}

struct PanelCtx {
    std::vector<std::string> visibleKeys;  // flattened draw order (for shift-click ranges / arrows)
    bool openContext = false;
    std::string scrollToKey;               // keyboard moved the focus row: keep it visible
};

static void HandleClick(AppState& st, const PanelCtx& ctx, const std::string& key) {
    const ImGuiIO& io = ImGui::GetIO();
    if (io.KeyCtrl) {
        if (st.selected.count(key)) st.selected.erase(key);
        else st.selected.insert(key);
        st.anchorKey = key;
    } else if (io.KeyShift && !st.anchorKey.empty()) {
        auto a = std::find(ctx.visibleKeys.begin(), ctx.visibleKeys.end(), st.anchorKey);
        auto b = std::find(ctx.visibleKeys.begin(), ctx.visibleKeys.end(), key);
        st.selected.clear();
        if (a != ctx.visibleKeys.end() && b != ctx.visibleKeys.end()) {
            if (a > b) std::swap(a, b);
            for (auto it = a; it <= b; ++it) st.selected.insert(*it);
        } else {
            st.selected.insert(key);
        }
    } else {
        st.selected.clear();
        st.selected.insert(key);
        st.anchorKey = key;
    }
    SelectWorkspaceFile(st, key);
}

// Draws text clipped to maxX with an ellipsis. Returns the x after the text.
static float DrawClippedText(ImDrawList* dl, ImFont* font, float size, ImVec2 pos, float maxX, ImU32 col,
                             const std::string& text) {
    const ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text.c_str());
    if (pos.x + ts.x <= maxX) {
        dl->AddText(font, size, pos, col, text.c_str());
        return pos.x + ts.x;
    }
    const char* ell = "...";
    const float ellW = font->CalcTextSizeA(size, FLT_MAX, 0.0f, ell).x;
    size_t n = text.size();
    while (n > 0 && pos.x + font->CalcTextSizeA(size, FLT_MAX, 0.0f, text.c_str(), text.c_str() + n).x + ellW > maxX) --n;
    std::string s = text.substr(0, n) + ell;
    if (n == 0 && pos.x + ellW > maxX) return pos.x;
    dl->AddText(font, size, pos, col, s.c_str());
    return pos.x + font->CalcTextSizeA(size, FLT_MAX, 0.0f, s.c_str()).x;
}

static void DrawRow(AppState& st, PanelCtx& ctx, const UiFile& r) {
    ImGui::PushID(r.key.c_str());
    const bool isSel = st.selected.count(r.key) > 0;
    const bool isFocus = st.focusKey == r.key;
    const float lineH = ImGui::GetTextLineHeight();
    const float rowH = std::floor(lineH + Px(6));
    const ImVec2 rowPos = ImGui::GetCursorScreenPos();

    // Full-width row first (so the selection covers the checkbox too), checkbox on top.
    ImGui::PushStyleColor(ImGuiCol_Header, st.listFocused ? pal::BgSelected : pal::BgSelectedUnfocused);
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, isSel ? pal::BgSelectedPressed : pal::BgHover);
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, pal::BgSelectedPressed);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, Px(4));
    if (ImGui::Selectable("##row", isSel, ImGuiSelectableFlags_AllowOverlap, ImVec2(0, rowH)))
        HandleClick(st, ctx, r.key);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(3);
    if (ctx.scrollToKey == r.key && !ImGui::IsItemVisible()) ImGui::SetScrollHereY(0.5f);
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        if (!st.selected.count(r.key)) {
            st.selected.clear();
            st.selected.insert(r.key);
            st.anchorKey = r.key;
            SelectWorkspaceFile(st, r.key);
        }
        ctx.openContext = true;
    }
    const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip);
    const float rowW = ImGui::GetItemRectSize().x;

    // checkbox (21px: FramePadding 3 around the 15px font)
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, Px(3, 3));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, Px(4));
    ImGui::PushStyleColor(ImGuiCol_Border, pal::BorderStrong);
    const float boxH = ImGui::GetFrameHeight();
    ImGui::SetCursorScreenPos(ImVec2(rowPos.x + Px(4), rowPos.y + std::floor((rowH - boxH) * 0.5f)));
    bool staged = r.group == UiFile::Group::Staged;
    const bool toggled = CheckboxAccent("##stage", &staged);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    if (toggled) {
        if (staged) Stage(st, {r.key});
        else Unstage(st, {r.key});
    }
    TooltipWithShortcut(staged ? "Unstage" : (r.notOpened ? "Stage (checks the file out)" : "Stage"), "Space");

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float alpha = r.notOpened ? 0.6f : 1.0f;
    const float ty = rowPos.y + std::floor((rowH - lineH) * 0.5f);
    float x = rowPos.x + Px(4) + boxH + Px(8);
    const float maxX = rowPos.x + rowW - Px(6);
    // status pill
    const float pillH = std::floor(Px(16));
    StatusPill(dl, ImVec2(x, rowPos.y + std::floor((rowH - pillH) * 0.5f)), pillH, r.e.action, alpha);
    x += pillH + Px(8);
    // lock / others markers
    ImFont* font = ImGui::GetFont();
    const float fs = ImGui::GetFontSize();
    auto icon = [&](const char* ic, ImVec4 col) {
        dl->AddText(font, fs, ImVec2(x, ty), ImGui::GetColorU32(WithAlpha(col, alpha)), ic);
        x += font->CalcTextSizeA(fs, FLT_MAX, 0.0f, ic).x + Px(4);
    };
    if (r.e.otherLock) icon(ICO_LOCK, pal::Danger);
    else if (r.e.lockedByMe || (r.e.exclusive && r.e.opened)) icon(ICO_LOCK_MINE, pal::Accent);
    else if (r.e.exclusive) icon(ICO_LOCK, pal::TextMuted);
    if (!r.e.otherOpen.empty() && !r.e.otherLock) icon(ICO_OTHERS, pal::Warn);
    if (r.notOpened) icon(ICO_NOT_OPENED, pal::TextMuted);
    // name (semibold when selected)
    ImFont* nameFont = (isSel || isFocus) && st.boldFont ? st.boldFont : font;
    x = DrawClippedText(dl, nameFont, fs, ImVec2(x, ty), maxX, ImGui::GetColorU32(WithAlpha(pal::TextPrimary, alpha)),
                        r.name) + Px(8);
    if (r.ignoredAdd && x < maxX) {
        PushSmall(12.0f);
        const char* badge = "ignored";
        const ImVec2 bs = ImGui::CalcTextSize(badge);
        const float bh = ImGui::GetFontSize() + Px(4);
        const float by = rowPos.y + std::floor((rowH - bh) * 0.5f);
        dl->AddRectFilled(ImVec2(x, by), ImVec2(x + bs.x + Px(10), by + bh), ImGui::GetColorU32(WithAlpha(pal::Warn, 0.16f)),
                          Px(4));
        dl->AddText(ImVec2(x + Px(5), by + (bh - bs.y) * 0.5f), ImGui::GetColorU32(pal::Warn), badge);
        x += bs.x + Px(10) + Px(8);
        PopFont();
    }
    if (!r.dir.empty() && x < maxX) {
        PushSmall();
        const float sy = rowPos.y + std::floor((rowH - ImGui::GetTextLineHeight()) * 0.5f);
        DrawClippedText(dl, ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(x, sy), maxX,
                        ImGui::GetColorU32(WithAlpha(pal::TextMuted, alpha)), r.dir);
        PopFont();
    }
    // Back to the row's layout (a Dummy, so the cursor never extends past submitted items).
    ImGui::SetCursorScreenPos(rowPos);
    ImGui::Dummy(ImVec2(1.0f, rowH));
    if (hovered && ImGui::BeginTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 40.0f);
        ImGui::TextUnformatted(RowTooltip(r).c_str());
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
    ImGui::PopID();
}

static bool PassesFilter(const AppState& st, const UiFile& r) {
    if (st.filter.empty()) return true;
    return ContainsNoCase(r.key, st.filter) || ContainsNoCase(r.e.localPath, st.filter);
}

// Section title (semibold, secondary) + count + optional right-aligned text button.
// `collapsed` (optional) turns the title into a chevron toggle.
static bool SectionHeader(const AppState& st, const char* id, const char* title, size_t count, const char* buttonLabel,
                          bool buttonEnabled, bool* collapsed = nullptr, const char* buttonTip = nullptr) {
    ImGui::PushID(id);
    ImGui::Dummy(ImVec2(0, Px(4)));
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const float frameH = ImGui::GetFrameHeight();
    if (collapsed) {
        ImGui::PushStyleColor(ImGuiCol_Text, pal::TextMuted);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(*collapsed ? ICON_LC_CHEVRON_RIGHT : ICON_LC_CHEVRON_DOWN);
        ImGui::PopStyleColor();
        ImGui::SameLine(0, Px(4));
    }
    ImGui::AlignTextToFramePadding();
    PushBold(st);
    ImGui::TextColored(pal::TextSecondary, "%s", title);
    PopFont();
    ImGui::SameLine(0, Px(8));
    CountBadge(static_cast<int>(count), pal::BgActive, pal::TextSecondary);
    if (collapsed) {
        // whole title area toggles
        const ImVec2 end(ImGui::GetItemRectMax().x, start.y + frameH);
        if (ImGui::IsMouseHoveringRect(start, end) && ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
            ImGui::IsWindowHovered())
            *collapsed = !*collapsed;
    }
    bool clicked = false;
    if (buttonLabel) {
        const float bw = ImGui::CalcTextSize(buttonLabel).x + ImGui::GetStyle().FramePadding.x * 2.0f;
        ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowContentRegionMax().x - bw));
        ImGui::BeginDisabled(!buttonEnabled);
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Text, pal::Accent);
        clicked = ImGui::Button(buttonLabel);
        ImGui::PopStyleColor(3);
        ImGui::EndDisabled();
        if (buttonTip) ImGui::SetItemTooltip("%s", buttonTip);
    }
    const ImVec2 lp = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddLine(ImVec2(lp.x, lp.y), ImVec2(lp.x + ImGui::GetContentRegionAvail().x, lp.y),
                                        ImGui::GetColorU32(pal::BorderSubtle));
    ImGui::Dummy(ImVec2(0, Px(2)));
    ImGui::PopID();
    return clicked;
}

static void HintRow(const char* icon, const char* text) {
    ImGui::Dummy(ImVec2(0, Px(2)));
    ImGui::Indent(Px(6));
    ImGui::PushStyleColor(ImGuiCol_Text, pal::TextMuted);
    ImGui::TextUnformatted(icon);
    ImGui::SameLine(0, Px(8));
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
    ImGui::Unindent(Px(6));
    ImGui::Dummy(ImVec2(0, Px(2)));
}

static std::string SelectedDepotPaths(const AppState& st) {
    std::string text;
    for (const auto& k : st.selected) {
        const UiFile* r = FindRow(st, k);
        if (!r) continue;
        if (!text.empty()) text += "\n";
        text += r->e.depotPath.empty() ? r->e.localPath : r->e.depotPath;
    }
    return text;
}

static void DrawContextMenu(AppState& st) {
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, Px(8, 6));
    if (!ImGui::BeginPopup("##filectx")) {
        ImGui::PopStyleVar();
        return;
    }
    std::vector<std::string> sel(st.selected.begin(), st.selected.end());
    bool anyUnstaged = false, anyStaged = false, anyDiscardable = false;
    bool allDiscardableAreUnmarks = true;
    bool anyIgnoreFile = false, anyIgnoreExt = false, anyIgnoreDir = false;
    for (const auto& k : sel) {
        const UiFile* r = FindRow(st, k);
        if (!r) continue;
        if (r->group == UiFile::Group::Staged) anyStaged = true;
        else anyUnstaged = true;
        if (CanDiscard(*r)) {
            anyDiscardable = true;
            if (DiscardKindOf(*r) != DiscardKind::Unmark) allDiscardableAreUnmarks = false;
        }
        anyIgnoreFile |= CanIgnore(*r, IgnoreScope::File);
        anyIgnoreExt |= CanIgnore(*r, IgnoreScope::Extension);
        anyIgnoreDir |= CanIgnore(*r, IgnoreScope::Folder);
    }
    ImGui::TextDisabled("%s selected", Plural(sel.size(), "file", "files").c_str());
    ImGui::Separator();
    if (ImGui::MenuItem(ICO_CHECK "  Stage", "Space", false, anyUnstaged)) Stage(st, sel);
    if (ImGui::MenuItem(ICO_CLOSE "  Unstage", "Space", false, anyStaged)) Unstage(st, sel);
    ImGui::Separator();
    const char* discardLabel = anyDiscardable && allDiscardableAreUnmarks ? ICO_DISCARD "  Unmark for add (keep files)..."
                                                                          : ICO_DISCARD "  Discard changes...";
    if (ImGui::MenuItem(discardLabel, "Del", false, anyDiscardable)) RequestDiscard(st, sel);
    const bool anyIgnorable = anyIgnoreFile || anyIgnoreExt || anyIgnoreDir;
    if (ImGui::BeginMenu(ICO_CLOSE "  Add to .p4ignore", anyIgnorable)) {
        if (ImGui::MenuItem("This file", nullptr, false, anyIgnoreFile)) AddToIgnore(st, sel, IgnoreScope::File);
        if (ImGui::MenuItem("All files with this extension", nullptr, false, anyIgnoreExt))
            AddToIgnore(st, sel, IgnoreScope::Extension);
        if (ImGui::MenuItem("This folder", nullptr, false, anyIgnoreDir)) AddToIgnore(st, sel, IgnoreScope::Folder);
        ImGui::EndMenu();
    }
    if (!anyIgnorable && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("Only new files (not in Perforce yet) can be ignored.\n"
                          "Files that are already in the depot aren't affected by .p4ignore.");
    }
    ImGui::Separator();
    const UiFile* focus = FindRow(st, st.focusKey);
#ifdef _WIN32
    if (ImGui::MenuItem(ICO_EXPLORER "  Open in Explorer", nullptr, false, focus && !focus->e.localPath.empty()))
        OpenInExplorer(focus->e.localPath);
#endif
    if (ImGui::MenuItem(ICO_COPY "  Copy depot path", nullptr, false, !sel.empty()))
        ImGui::SetClipboardText(SelectedDepotPaths(st).c_str());
    TooltipWithShortcut("Copy the depot path of the selected files", "Ctrl+Shift+C");
    (void)focus;
    ImGui::EndPopup();
    ImGui::PopStyleVar();
}

static void DrawCommitBox(AppState& st, size_t stagedCount) {
    const float startY = ImGui::GetCursorPosY();
    {
        const ImVec2 lp = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddLine(ImVec2(lp.x - ImGui::GetStyle().WindowPadding.x, lp.y),
                                            ImVec2(lp.x + ImGui::GetContentRegionAvail().x + ImGui::GetStyle().WindowPadding.x, lp.y),
                                            ImGui::GetColorU32(pal::BorderSubtle));
        ImGui::Dummy(ImVec2(0, Px(4)));
    }
    const float genW = ImGui::CalcTextSize(ICO_AI "  Generate").x + ImGui::GetStyle().FramePadding.x * 2.0f + Px(6);
    ImGui::SetNextItemWidth(-genW - ImGui::GetStyle().ItemSpacing.x);
    ImGui::InputTextWithHint("##summary", "Summary (required)", &st.summary);
    ImGui::SameLine();
    const bool canGenerate = stagedCount > 0 && !st.aiBusy;
    ImGui::BeginDisabled(!canGenerate);
    if (ImGui::Button(st.aiBusy ? ICO_AI "  Generating..." : ICO_AI "  Generate", ImVec2(genW, 0)))
        RequestAiSummary(st);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(st.anthropicApiKey.empty()
                              ? "Write a commit message from your staged diffs with Gemini.\nNeeds a (free) API key - set one in Settings."
                              : "Write a commit message from your staged diffs with Gemini.");
    }
    const bool canCommit = CanCommitNow(st);
    std::string label = st.committing ? std::string("Committing...")
                                      : ICO_COMMIT "  Commit " + Plural(stagedCount, "file", "files");
    ImGui::BeginDisabled(!canCommit);
    const bool pressed = PrimaryButton(label.c_str(), ImVec2(-FLT_MIN, ImGui::GetFrameHeight() + Px(4)));
    ImGui::EndDisabled();
    if (pressed) RequestCommit(st);
    if (!canCommit && !st.committing && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(stagedCount == 0 ? "Stage some files first (tick their checkbox)."
                                           : "Write a summary first.");
    } else if (canCommit) {
        char tip[200];
        std::snprintf(tip, sizeof(tip), "Commit to %s (opens a confirmation)", st.info.serverAddress.c_str());
        TooltipWithShortcut(tip, "Ctrl+Enter");
    }
    // Measured, not hand-computed: the list above reserves exactly this much next frame.
    st.commitBoxH = ImGui::GetCursorPosY() - startY;
}

// Space / arrows / Ctrl+A / Delete / Ctrl+Shift+C while the file list has focus.
static void HandleListKeys(AppState& st, PanelCtx& ctx) {
    if (!st.listFocused || ctx.visibleKeys.empty() || st.modal != ModalKind::None) return;
    if (ImGui::GetIO().WantTextInput) return;
    const ImGuiIO& io = ImGui::GetIO();
    auto selectedVisible = [&] {
        std::vector<std::string> v;
        for (const auto& k : ctx.visibleKeys)
            if (st.selected.count(k)) v.push_back(k);
        return v;
    };
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow) || ImGui::IsKeyPressed(ImGuiKey_UpArrow)) {
        const int dir = ImGui::IsKeyPressed(ImGuiKey_DownArrow) ? 1 : -1;
        auto it = std::find(ctx.visibleKeys.begin(), ctx.visibleKeys.end(), st.focusKey);
        int idx = it == ctx.visibleKeys.end() ? (dir > 0 ? -1 : static_cast<int>(ctx.visibleKeys.size()))
                                              : static_cast<int>(it - ctx.visibleKeys.begin());
        idx = std::clamp(idx + dir, 0, static_cast<int>(ctx.visibleKeys.size()) - 1);
        const std::string& key = ctx.visibleKeys[static_cast<size_t>(idx)];
        if (io.KeyShift && !st.anchorKey.empty()) {
            auto a = std::find(ctx.visibleKeys.begin(), ctx.visibleKeys.end(), st.anchorKey);
            auto b = ctx.visibleKeys.begin() + idx;
            st.selected.clear();
            if (a == ctx.visibleKeys.end()) a = b;
            if (a > b) std::swap(a, b);
            for (auto i = a; i <= b; ++i) st.selected.insert(*i);
        } else {
            st.selected = {key};
            st.anchorKey = key;
        }
        SelectWorkspaceFile(st, key);
        ctx.scrollToKey = key;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Space, false)) {
        std::vector<std::string> sel = selectedVisible();
        if (sel.empty() && !st.focusKey.empty()) sel.push_back(st.focusKey);
        std::vector<std::string> toStage, toUnstage;
        for (const auto& k : sel) {
            const UiFile* r = FindRow(st, k);
            if (!r) continue;
            (r->group == UiFile::Group::Staged ? toUnstage : toStage).push_back(k);
        }
        // Mixed selection: stage the rest first (like ticking the unticked ones).
        if (!toStage.empty()) Stage(st, toStage);
        else if (!toUnstage.empty()) Unstage(st, toUnstage);
    }
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_A)) {
        st.selected.clear();
        for (const auto& k : ctx.visibleKeys) st.selected.insert(k);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Delete, false)) {
        std::vector<std::string> sel = selectedVisible();
        bool any = false;
        for (const auto& k : sel)
            if (const UiFile* r = FindRow(st, k)) any |= CanDiscard(*r);
        if (any) RequestDiscard(st, sel);
    }
    if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiMod_Shift | ImGuiKey_C) && !st.selected.empty())
        ImGui::SetClipboardText(SelectedDepotPaths(st).c_str());
}

static void DrawCleanCard(AppState& st) {
    ImGui::Dummy(ImVec2(0, Px(6)));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, pal::BgElevated);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, Px(8));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, Px(14, 12));
    if (ImGui::BeginChild("##clean", ImVec2(0, 0), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_Borders |
                                                     ImGuiChildFlags_AlwaysUseWindowPadding)) {
        ImGui::TextColored(pal::Success, ICO_SUCCESS);
        ImGui::SameLine(0, Px(8));
        ImGui::BeginGroup();
        PushBold(st);
        ImGui::TextUnformatted("Workspace is clean");
        PopFont();
        TextMuted("No local changes. Edit files in your workspace and they show up here.");
        ImGui::Dummy(ImVec2(0, Px(2)));
        if (ImGui::Button(ICO_REFRESH "  Refresh")) RequestRefresh(st, kRefreshAll);
        TooltipWithShortcut("Scan the workspace again", "Ctrl+R / F5");
        ImGui::EndGroup();
    }
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

void DrawChangesPanel(AppState& st) {
    const bool visible = ImGui::Begin(GITP4_WIN_CHANGES);
    if (visible && !st.focusTabPending && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
        st.lastTab = "changes";
    if (!visible) {
        ImGui::End();
        return;
    }
    if (st.conn != ConnState::Connected) {
        if (st.conn == ConnState::Connecting) SkeletonRows(5);
        else EmptyState(st, ICO_DISCONNECTED, "Not connected", "Your changes show up here once Git4V can reach Perforce.");
        ImGui::End();
        return;
    }
    if (st.rowsDirty) RebuildRows(st);

    if (st.focusFilter) {
        ImGui::SetKeyboardFocusHere();
        st.focusFilter = false;
    }
    {
        // search icon drawn inside the input's left padding
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetStyle().FramePadding.x + Px(20),
                                                               ImGui::GetStyle().FramePadding.y));
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##filter", "Filter files", &st.filter);
        TooltipWithShortcut("Filter the list by file name", "Ctrl+F");
        ImGui::PopStyleVar();
        ImGui::GetWindowDrawList()->AddText(ImVec2(p.x + Px(9), p.y + ImGui::GetStyle().FramePadding.y),
                                            ImGui::GetColorU32(pal::TextMuted), ICO_SEARCH);
    }

    std::vector<const UiFile*> staged, changes;
    std::map<int, std::vector<const UiFile*>> others;
    for (const auto& r : st.rows) {
        if (!PassesFilter(st, r)) continue;
        if (r.group == UiFile::Group::Staged) staged.push_back(&r);
        else if (r.group == UiFile::Group::Changes) changes.push_back(&r);
        else others[r.e.change].push_back(&r);
    }
    size_t stagedTotal = 0;
    for (const auto& r : st.rows)
        if (r.group == UiFile::Group::Staged) ++stagedTotal;

    bool othersCollapsed = st.collapsedOther.count(-1) > 0;
    PanelCtx ctx;
    for (auto* r : staged) ctx.visibleKeys.push_back(r->key);
    for (auto* r : changes) ctx.visibleKeys.push_back(r->key);
    if (!othersCollapsed)
        for (auto& kv : others)
            if (!st.collapsedOther.count(kv.first))
                for (auto* r : kv.second) ctx.visibleKeys.push_back(r->key);
    HandleListKeys(st, ctx);

    // Reserve the commit box height measured last frame (first frame: a close estimate).
    float commitH = st.commitBoxH;
    if (commitH <= 0.0f)
        commitH = ImGui::GetFrameHeightWithSpacing() * 3.0f + ImGui::GetTextLineHeight() * 3.0f + Px(16);
    commitH += ImGui::GetStyle().ItemSpacing.y;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, Px(6, 2));
    const bool listsOpen = ImGui::BeginChild("lists", ImVec2(0, -commitH), ImGuiChildFlags_None, ImGuiWindowFlags_NoNavInputs);
    st.listFocused = ImGui::IsWindowFocused();
    if (listsOpen) {
        if (!st.openedLoaded) {
            SkeletonRows(4);
        } else {
            // With files selected in this section the button acts on just those.
            std::vector<std::string> selStaged;
            for (auto* r : staged)
                if (st.selected.count(r->key)) selStaged.push_back(r->key);
            const std::string unstageLabel =
                selStaged.empty() ? std::string("Unstage all") : "Unstage selected (" + std::to_string(selStaged.size()) + ")";
            if (SectionHeader(st, "staged", "Staged", staged.size(), unstageLabel.c_str(), !staged.empty())) {
                std::vector<std::string> keys = selStaged;
                if (keys.empty())
                    for (auto* r : staged) keys.push_back(r->key);
                Unstage(st, keys);
            }
            if (staged.empty()) HintRow(ICO_INFO, "Nothing staged. Tick a file below to stage it.");
            for (auto* r : staged) DrawRow(st, ctx, *r);
        }

        ImGui::Dummy(ImVec2(0, Px(6)));
        size_t ignoredAddCount = 0;
        for (const auto& r : st.rows)
            if (r.ignoredAdd) ++ignoredAddCount;
        if (ignoredAddCount > 0) {
            if (BeginBanner("##ignoredadds", pal::Warn, pal::WarnBannerBg, ICO_WARN)) {
                ImGui::PushTextWrapPos(0.0f);
                PushBold(st);
                ImGui::TextColored(pal::Warn, "%s marked for add but now ignored",
                                   Plural(ignoredAddCount, "file is", "files are").c_str());
                PopFont();
                ImGui::PushStyleColor(ImGuiCol_Text, pal::TextSecondary);
                ImGui::TextUnformatted(("They match your ignore rules (P4IGNORE=" + st.info.ignoreFile +
                                        "), so they probably shouldn't be committed.").c_str());
                ImGui::PopStyleColor();
                ImGui::PopTextWrapPos();
                ImGui::Dummy(ImVec2(0, Px(2)));
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, Px(8, 3));
                if (ImGui::Button(ICO_DISCARD "  Unmark them (keep files on disk)...")) RequestUnmarkIgnoredAdds(st);
                ImGui::PopStyleVar();
                ImGui::SetItemTooltip("Stops adding them to Perforce (p4 revert on an add). The files stay on your disk.");
            }
            EndBanner();
        }

        const bool scanning = !st.reconcileLoaded;
        if (st.openedLoaded && !scanning && staged.empty() && changes.empty() && others.empty() && st.filter.empty()) {
            DrawCleanCard(st);
        } else {
            // With files selected in this section the button acts on just those.
            std::vector<std::string> selChanges;
            for (auto* r : changes)
                if (st.selected.count(r->key)) selChanges.push_back(r->key);
            const std::string stageLabel =
                selChanges.empty() ? std::string("Stage all") : "Stage selected (" + std::to_string(selChanges.size()) + ")";
            if (SectionHeader(st, "changes", "Changes", changes.size(), stageLabel.c_str(), !changes.empty())) {
                std::vector<std::string> keys = selChanges;
                if (keys.empty())
                    for (auto* r : changes) keys.push_back(r->key);
                Stage(st, keys);
            }
            for (auto* r : changes) DrawRow(st, ctx, *r);
            if (scanning) {
                ImGui::Dummy(ImVec2(0, Px(2)));
                Spinner(ImGui::GetFontSize() * 0.4f, 2.0f);
                ImGui::SameLine(0, Px(8));
                TextMuted("Scanning workspace for changes...");
                if (changes.empty()) SkeletonRows(3);
            } else if (changes.empty()) {
                HintRow(ICO_INFO, st.filter.empty() ? "No local changes." : "No files match the filter.");
            }
        }

        if (!others.empty()) {
            size_t n = 0;
            for (auto& kv : others) n += kv.second.size();
            ImGui::Dummy(ImVec2(0, Px(6)));
            const bool was = othersCollapsed;
            SectionHeader(st, "others", "Other changelists", n, nullptr, false, &othersCollapsed);
            if (was != othersCollapsed) {
                if (othersCollapsed) st.collapsedOther.insert(-1);
                else st.collapsedOther.erase(-1);
            }
            if (!othersCollapsed) {
                for (auto& kv : others) {
                    std::string desc;
                    for (const auto& c : st.pending)
                        if (c.number == kv.first) desc = FirstLine(c.description);
                    if (kv.first == st.stashChange) desc = "Git4V stash (unshelved files)";
                    const bool clCollapsed = st.collapsedOther.count(kv.first) > 0;
                    ImGui::PushID(kv.first);
                    ImGui::Dummy(ImVec2(0, Px(2)));
                    const std::string label = std::string(clCollapsed ? ICON_LC_CHEVRON_RIGHT : ICON_LC_CHEVRON_DOWN) +
                                              "  Change " + std::to_string(kv.first) + (desc.empty() ? "" : "  " + desc);
                    ImGui::PushStyleColor(ImGuiCol_Text, pal::TextSecondary);
                    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0, 0, 0, 0));
                    if (ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_None)) {
                        if (clCollapsed) st.collapsedOther.erase(kv.first);
                        else st.collapsedOther.insert(kv.first);
                    }
                    ImGui::PopStyleColor(2);
                    ImGui::SetItemTooltip("Files you opened in this changelist (e.g. from P4V). Tick to move them to Staged.");
                    if (!clCollapsed)
                        for (auto* r : kv.second) DrawRow(st, ctx, *r);
                    ImGui::PopID();
                }
            }
        }
        if (ctx.openContext) ImGui::OpenPopup("##filectx");
        DrawContextMenu(st);
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    // A click anywhere outside the file list (other panels, toolbar, commit box, empty window
    // space) drops the selection. Not while a dialog or the settings sheet is open.
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !st.selected.empty() && st.modal == ModalKind::None &&
        !st.showSettings && !ImGui::IsMouseHoveringRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), false))
        st.selected.clear();
    DrawCommitBox(st, stagedTotal);
    ImGui::End();
}

}  // namespace ui
}  // namespace gitp4

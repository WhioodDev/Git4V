// Diff panel: loads old/new text for the selected workspace or history file, runs DiffTexts and
// renders a unified diff (line numbers, +/- colouring, hunk headers) with ImGuiListClipper.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>

#include "imgui.h"
#include "ui/Actions.h"
#include "ui/UiCommon.h"

namespace gitp4 {
namespace ui {

namespace fs = std::filesystem;

static const long long kMaxDiffBytes = 8LL * 1024 * 1024;

static bool IsExclusiveType(const std::string& type) {
    size_t plus = type.find('+');
    return plus != std::string::npos && type.find('l', plus) != std::string::npos;
}

static bool HasOld(FileAction a) {
    return a != FileAction::Add && a != FileAction::MoveAdd && a != FileAction::Branch;
}
static bool HasNew(FileAction a) { return a != FileAction::Delete && a != FileAction::MoveDelete; }

static std::string ExpandTabs(const std::string& s) {
    if (s.find('\t') == std::string::npos) return s;
    std::string out;
    out.reserve(s.size() + 16);
    for (char c : s) {
        if (c == '\t') {
            size_t spaces = 4 - (out.size() % 4);
            out.append(spaces, ' ');
        } else {
            out.push_back(c);
        }
    }
    return out;
}

static void StoreDoc(AppState& st, const std::string& key, std::shared_ptr<DiffDoc> doc) {
    if (st.diff.cache.size() > 32) st.diff.cache.clear();
    st.diff.cache[key] = doc;
    if (st.diff.cacheKey == key) {
        st.diff.doc = std::move(doc);
        st.diff.loading = false;
    }
}

static bool IsUtf8Cont(char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; }

// Word-level highlight: pair each run of removed lines with the run of added lines right after
// it (i-th with i-th) and mark what lies between their common prefix and common suffix.
static void MarkPair(DiffRow& a, DiffRow& b) {
    const std::string& x = a.text;
    const std::string& y = b.text;
    const size_t n = std::min(x.size(), y.size());
    size_t pre = 0;
    while (pre < n && x[pre] == y[pre]) ++pre;
    while (pre > 0 && pre < x.size() && IsUtf8Cont(x[pre])) --pre;
    size_t suf = 0;
    while (suf < n - pre && x[x.size() - 1 - suf] == y[y.size() - 1 - suf]) ++suf;
    while (suf > 0 && x.size() - suf < x.size() && IsUtf8Cont(x[x.size() - suf])) --suf;
    // Only when the lines are clearly related (shared text covers at least ~40% of the shorter one).
    const size_t shared = pre + suf;
    if (n == 0 || shared * 10 < n * 4) return;
    if (pre + suf >= x.size() && pre + suf >= y.size()) return;  // whitespace-only / identical
    a.hlBegin = static_cast<int>(pre);
    a.hlEnd = static_cast<int>(x.size() - suf);
    b.hlBegin = static_cast<int>(pre);
    b.hlEnd = static_cast<int>(y.size() - suf);
}

static void MarkWordChanges(std::vector<DiffRow>& rows) {
    size_t i = 0;
    while (i < rows.size()) {
        if (rows[i].kind != DiffRow::Kind::Removed) {
            ++i;
            continue;
        }
        size_t rs = i;
        while (i < rows.size() && rows[i].kind == DiffRow::Kind::Removed) ++i;
        size_t as = i;
        while (i < rows.size() && rows[i].kind == DiffRow::Kind::Added) ++i;
        const size_t pairs = std::min(as - rs, i - as);
        for (size_t k = 0; k < pairs; ++k) MarkPair(rows[rs + k], rows[as + k]);
    }
}

static void FinishDiff(AppState& st, int reqId, const std::string& key, std::shared_ptr<DiffDoc> doc,
                       const std::string& oldText, const std::string& newText) {
    if (reqId != st.diff.requestId) return;
    DiffResult res = DiffTexts(oldText, newText);
    doc->binary = res.binary;
    doc->tooLarge = res.tooLarge;
    doc->identical = res.identical;
    doc->added = res.added;
    doc->removed = res.removed;
    if (doc->tooLarge && doc->cardSize < 0)
        doc->cardSize = static_cast<long long>(std::max(oldText.size(), newText.size()));
    if (!res.binary && !res.tooLarge) {
        size_t n = 0;
        for (const auto& h : res.hunks) n += h.lines.size() + 1;
        doc->rows.reserve(n);
        for (const auto& h : res.hunks) {
            DiffRow hr;
            hr.kind = DiffRow::Kind::Hunk;
            char buf[96];
            std::snprintf(buf, sizeof(buf), "@@ -%d,%d +%d,%d @@", h.oldStart, h.oldCount, h.newStart, h.newCount);
            hr.text = buf;
            doc->rows.push_back(std::move(hr));
            for (const auto& l : h.lines) {
                DiffRow r;
                r.kind = l.kind == DiffLine::Kind::Added     ? DiffRow::Kind::Added
                         : l.kind == DiffLine::Kind::Removed ? DiffRow::Kind::Removed
                                                             : DiffRow::Kind::Same;
                r.oldLine = l.oldLine;
                r.newLine = l.newLine;
                r.text = ExpandTabs(l.text);
                doc->rows.push_back(std::move(r));
            }
        }
        MarkWordChanges(doc->rows);
    }
    StoreDoc(st, key, doc);
}

static void FailDiff(AppState& st, int reqId, const std::string& key, std::shared_ptr<DiffDoc> doc,
                     const std::string& error) {
    if (reqId != st.diff.requestId) return;
    doc->error = error;
    st.diff.doc = doc;
    st.diff.loading = false;
    (void)key;  // errors are not cached: a retry happens on the next selection
}

void SetDiffTarget(AppState& st, const DiffTarget& t) {
    st.diff.target = t;
    st.diff.cacheKey.clear();
    st.diff.lastMtimeCheck = -100.0;
    UpdateDiff(st);
}

static std::string LockInfo(const FileEntry& f) {
    if (f.otherLock || !f.otherOpen.empty()) {
        std::string who;
        for (const auto& o : f.otherOpen) who += (who.empty() ? "" : ", ") + o;
        if (f.otherLock) return "Locked by " + (who.empty() ? std::string("someone else") : who);
        return "Also opened by " + who;
    }
    if (f.lockedByMe || (f.opened && (f.exclusive || IsExclusiveType(f.fileType))))
        return "You have the exclusive lock - nobody else can check it out until you commit or discard.";
    if (f.exclusive || IsExclusiveType(f.fileType))
        return "Exclusive (+l): only one person can check it out at a time. Nobody has it right now.";
    return "";
}

void UpdateDiff(AppState& st) {
    DiffState& d = st.diff;
    const DiffTarget& t = d.target;
    if (t.kind == DiffTarget::Kind::None) {
        d.doc.reset();
        d.loading = false;
        return;
    }
    const double now = ImGui::GetTime();
    std::string key;
    long long size = -1;
    if (t.kind == DiffTarget::Kind::Workspace) {
        if (!d.cacheKey.empty() && now - d.lastMtimeCheck < 1.0) return;
        d.lastMtimeCheck = now;
        long long mtime = 0;
        if (!t.file.localPath.empty()) {
            std::error_code ec;
            fs::path p = fs::u8path(t.file.localPath);
            auto wt = fs::last_write_time(p, ec);
            if (!ec) mtime = static_cast<long long>(wt.time_since_epoch().count());
            auto sz = fs::file_size(p, ec);
            if (!ec) size = static_cast<long long>(sz);
        }
        // No size from the file system (mock backend, odd paths): ask the file reader, but only
        // for binaries, which are never read for a diff anyway.
        if (size < 0 && !t.file.localPath.empty() && st.readLocalFile &&
            LooksBinary(t.file.fileType, t.file.localPath)) {
            std::string bytes;
            if (st.readLocalFile(t.file.localPath, bytes)) size = static_cast<long long>(bytes.size());
        }
        key = "W|" + FileKey(t.file) + "|" + ToString(t.file.action) + "|" + std::to_string(t.file.haveRev) + "|" +
              std::to_string(mtime) + "|" + std::to_string(size) + (t.notOpened ? "|n" : "|o");
    } else {
        key = "H|" + t.depotPath + "#" + std::to_string(t.rev) + "|" + ToString(t.action);
    }
    if (key == d.cacheKey) return;
    d.cacheKey = key;
    auto hit = d.cache.find(key);
    if (hit != d.cache.end()) {
        d.doc = hit->second;
        d.loading = false;
        return;
    }

    const int reqId = ++d.requestId;
    auto doc = std::make_shared<DiffDoc>();
    AppState* s = &st;

    if (t.kind == DiffTarget::Kind::Workspace) {
        const FileEntry f = t.file;
        doc->title = f.depotPath.empty() ? f.localPath : f.depotPath;
        doc->cardType = f.fileType.empty() ? std::string("unknown (not in depot yet)") : f.fileType;
        doc->cardSize = size;
        doc->cardExclusive = f.exclusive || IsExclusiveType(f.fileType);
        doc->cardLockInfo = LockInfo(f);
        const std::string path = f.localPath.empty() ? f.depotPath : f.localPath;
        if (LooksBinary(f.fileType, path) || size > kMaxDiffBytes) {
            doc->binary = LooksBinary(f.fileType, path);
            doc->tooLarge = !doc->binary;
            StoreDoc(st, key, doc);
            return;
        }
        d.loading = true;
        d.doc = doc;
        const bool needNew = HasNew(f.action);
        auto readNew = [s, f, needNew](std::string& out, std::string& err) {
            if (!needNew) return true;
            if (!s->readLocalFile || !s->readLocalFile(f.localPath, out)) {
                err = "Can't read the local file " + f.localPath;
                return false;
            }
            return true;
        };
        if (HasOld(f.action)) {
            st.backend->PrintHave(f.depotPath.empty() ? f.localPath : f.depotPath,
                                  [s, reqId, key, doc, readNew](const Result& r, std::string oldText) {
                                      if (reqId != s->diff.requestId) return;
                                      if (!r.ok) {
                                          FailDiff(*s, reqId, key, doc, "p4 print failed: " + r.error);
                                          return;
                                      }
                                      std::string newText, err;
                                      if (!readNew(newText, err)) {
                                          FailDiff(*s, reqId, key, doc, err);
                                          return;
                                      }
                                      FinishDiff(*s, reqId, key, doc, oldText, newText);
                                  });
        } else {
            std::string newText, err;
            if (!readNew(newText, err)) FailDiff(st, reqId, key, doc, err);
            else FinishDiff(st, reqId, key, doc, std::string(), newText);
        }
        return;
    }

    // History: rev-1 vs rev
    doc->title = t.depotPath + "#" + std::to_string(t.rev);
    doc->cardType = t.fileType;
    doc->cardExclusive = IsExclusiveType(t.fileType);
    if (doc->cardExclusive) doc->cardLockInfo = "Exclusive (+l) file type";
    if (LooksBinary(t.fileType, t.depotPath)) {
        doc->binary = true;
        StoreDoc(st, key, doc);
        return;
    }
    d.loading = true;
    d.doc = doc;
    const bool needOld = t.rev > 1 && HasOld(t.action);
    const bool needNew = HasNew(t.action);
    const int oldRev = t.rev - 1;
    const std::string depot = t.depotPath;
    const int rev = t.rev;
    auto fetchNew = [s, reqId, key, doc, depot, rev, needNew](std::string oldText) {
        if (!needNew) {
            FinishDiff(*s, reqId, key, doc, oldText, std::string());
            return;
        }
        s->backend->PrintRev(depot, rev, [s, reqId, key, doc, oldText](const Result& r, std::string newText) {
            if (reqId != s->diff.requestId) return;
            if (!r.ok) FailDiff(*s, reqId, key, doc, "p4 print failed: " + r.error);
            else FinishDiff(*s, reqId, key, doc, oldText, newText);
        });
    };
    if (needOld) {
        st.backend->PrintRev(depot, oldRev,
                             [s, reqId, key, doc, fetchNew](const Result& r, std::string oldText) {
                                 if (reqId != s->diff.requestId) return;
                                 if (!r.ok) FailDiff(*s, reqId, key, doc, "p4 print failed: " + r.error);
                                 else fetchNew(oldText);
                             });
    } else {
        fetchNew(std::string());
    }
}

// ---------------------------------------------------------------------------------------
// drawing
// ---------------------------------------------------------------------------------------
static void DrawCard(const AppState& st, const DiffDoc& doc) {
    ImGui::Dummy(ImVec2(0, Px(8)));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, Px(8));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, Px(18, 16));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, pal::BgElevated);
    ImGui::PushStyleColor(ImGuiCol_Border, pal::BorderStrong);
    const float w = std::min(ImGui::GetContentRegionAvail().x, Px(520));
    if (ImGui::BeginChild("card", ImVec2(w, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY |
                                                  ImGuiChildFlags_AlwaysUseWindowPadding)) {
        const bool image = doc.binary && (ContainsNoCase(doc.title, ".png") || ContainsNoCase(doc.title, ".jpg") ||
                                          ContainsNoCase(doc.title, ".tga") || ContainsNoCase(doc.title, ".psd"));
        ImGui::PushFont(nullptr, 28.0f);
        ImGui::TextColored(pal::TextMuted, "%s", image ? ICO_IMAGE : ICO_BINARY);
        ImGui::PopFont();
        ImGui::SameLine(0, Px(12));
        ImGui::BeginGroup();
        PushBold(st, kFontTitle);
        ImGui::TextUnformatted(doc.binary ? "Binary file" : "File too large to diff");
        PopFont();
        TextMuted(doc.binary ? "Git4V doesn't show diffs of binary files." : "The file is bigger than 8 MB.");
        ImGui::EndGroup();
        ImGui::Dummy(ImVec2(0, Px(6)));
        if (ImGui::BeginTable("props", 2, ImGuiTableFlags_SizingFixedFit)) {
            ImGui::TableSetupColumn("k", ImGuiTableColumnFlags_WidthFixed, Px(70));
            ImGui::TableSetupColumn("v", ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            TextMuted("Type");
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(doc.cardType.empty() ? "unknown" : doc.cardType.c_str());
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            TextMuted("Size");
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(FormatBytes(doc.cardSize).c_str());
            ImGui::EndTable();
        }
        if (doc.cardExclusive || !doc.cardLockInfo.empty()) {
            ImGui::Dummy(ImVec2(0, Px(4)));
            const std::string& li = doc.cardLockInfo;
            const bool other = li.rfind("Locked by", 0) == 0;
            const bool mine = li.rfind("You have", 0) == 0;
            const bool also = li.rfind("Also opened", 0) == 0;
            const ImVec4 col = other ? pal::Danger : mine ? pal::Accent : also ? pal::Warn : pal::TextMuted;
            ImGui::TextColored(col, "%s", other ? ICO_LOCK : mine ? ICO_LOCK_MINE : also ? ICO_OTHERS : ICO_LOCK);
            ImGui::SameLine(0, Px(8));
            ImGui::PushTextWrapPos(0.0f);
            ImGui::PushStyleColor(ImGuiCol_Text, other ? pal::Danger : pal::TextSecondary);
            ImGui::TextUnformatted(li.empty() ? "Exclusive (+l) file" : li.c_str());
            ImGui::PopStyleColor();
            ImGui::PopTextWrapPos();
        }
        ImGui::Dummy(ImVec2(0, Px(4)));
        ImGui::PushTextWrapPos(0.0f);
        TextMuted(doc.binary ? "Open it in its editor to inspect it." : "Open it in an editor to compare versions.");
        ImGui::PopTextWrapPos();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(2);
}

static void DrawRows(AppState& st, DiffDoc& doc) {
    PushMono(st, kFontMono);  // explicit size: the mono font is 13.5px in the diff
    const float fontH = ImGui::GetFontSize();
    const float lineH = std::floor(fontH * 1.5f);
    const float textOffY = std::floor((lineH - fontH) * 0.5f);
    const float charW = ImGui::CalcTextSize("0").x;
    ImFont* font = ImGui::GetFont();
    int maxLine = 1;
    for (const auto& r : doc.rows) maxLine = std::max(maxLine, std::max(r.oldLine, r.newLine));
    int digits = 2;
    for (int v = maxLine; v >= 10; v /= 10) ++digits;
    digits = std::max(digits, 3);
    const float pad = std::floor(charW * 0.5f + Px(4));
    const float numW = charW * static_cast<float>(digits);
    const float gutterW = std::floor(pad + numW + pad + numW + pad);
    const float signX = gutterW + std::floor(charW * 0.6f);
    const float textX = signX + charW * 2.0f;
    if (doc.maxTextWidth < 0.0f) {
        float mw = 0.0f;
        for (const auto& r : doc.rows) mw = std::max(mw, static_cast<float>(r.text.size()) * charW);
        doc.maxTextWidth = mw;
    }

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, pal::BgApp);
    if (ImGui::BeginChild("diffscroll", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar)) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float fullW = std::max(ImGui::GetContentRegionAvail().x, textX + doc.maxTextWidth + charW * 4.0f);
        const ImU32 colAddBg = ImGui::GetColorU32(pal::DiffAddLine), colAddGut = ImGui::GetColorU32(pal::DiffAddGutter);
        const ImU32 colDelBg = ImGui::GetColorU32(pal::DiffDelLine), colDelGut = ImGui::GetColorU32(pal::DiffDelGutter);
        const ImU32 colAddWord = ImGui::GetColorU32(pal::DiffAddWord), colDelWord = ImGui::GetColorU32(pal::DiffDelWord);
        const ImU32 colHunkBg = ImGui::GetColorU32(pal::DiffHunkBg), colHunk = ImGui::GetColorU32(pal::DiffHunkText);
        const ImU32 colGut = ImGui::GetColorU32(pal::DiffGutterBg), colNum = ImGui::GetColorU32(pal::DiffLineNo);
        const ImU32 colText = ImGui::GetColorU32(pal::TextPrimary);
        const ImU32 colAdd = ImGui::GetColorU32(pal::Success), colDel = ImGui::GetColorU32(pal::Danger);
        const ImU32 colSep = ImGui::GetColorU32(pal::BorderSubtle);
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(doc.rows.size()), lineH);
        char num[16];
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const DiffRow& r = doc.rows[static_cast<size_t>(i)];
                const ImVec2 p = ImGui::GetCursorScreenPos();
                const float ty = p.y + textOffY;
                if (r.kind == DiffRow::Kind::Hunk) {
                    dl->AddRectFilled(p, ImVec2(p.x + fullW, p.y + lineH), colHunkBg);
                    dl->AddText(ImVec2(p.x + pad, ty), colHunk, r.text.c_str(), r.text.c_str() + r.text.size());
                    ImGui::Dummy(ImVec2(fullW, lineH));
                    continue;
                }
                ImU32 bg = 0, gut = colGut, signCol = 0, wordBg = 0;
                const char* sign = nullptr;
                if (r.kind == DiffRow::Kind::Added) { bg = colAddBg; gut = colAddGut; signCol = colAdd; sign = "+"; wordBg = colAddWord; }
                if (r.kind == DiffRow::Kind::Removed) { bg = colDelBg; gut = colDelGut; signCol = colDel; sign = "-"; wordBg = colDelWord; }
                if (bg) dl->AddRectFilled(ImVec2(p.x + gutterW, p.y), ImVec2(p.x + fullW, p.y + lineH), bg);
                dl->AddRectFilled(p, ImVec2(p.x + gutterW, p.y + lineH), gut);
                dl->AddLine(ImVec2(p.x + gutterW - 1.0f, p.y), ImVec2(p.x + gutterW - 1.0f, p.y + lineH), colSep);
                if (r.oldLine > 0) {
                    int n = std::snprintf(num, sizeof(num), "%*d", digits, r.oldLine);
                    dl->AddText(ImVec2(p.x + pad, ty), colNum, num, num + n);
                }
                if (r.newLine > 0) {
                    int n = std::snprintf(num, sizeof(num), "%*d", digits, r.newLine);
                    dl->AddText(ImVec2(p.x + pad + numW + pad, ty), colNum, num, num + n);
                }
                if (sign) dl->AddText(ImVec2(p.x + signX, ty), signCol, sign);
                if (!r.text.empty()) {
                    const char* t0 = r.text.c_str();
                    if (wordBg && r.hlBegin >= 0 && r.hlEnd > r.hlBegin) {
                        const float fs = ImGui::GetFontSize();
                        const float x0 = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, t0, t0 + r.hlBegin).x;
                        const float x1 = font->CalcTextSizeA(fs, FLT_MAX, 0.0f, t0, t0 + r.hlEnd).x;
                        dl->AddRectFilled(ImVec2(p.x + textX + x0, p.y + Px(1)), ImVec2(p.x + textX + x1, p.y + lineH - Px(1)),
                                          wordBg, Px(3));
                    }
                    dl->AddText(ImVec2(p.x + textX, ty), colText, t0, t0 + r.text.size());
                }
                ImGui::Dummy(ImVec2(fullW, lineH));
            }
        }
        clipper.End();
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    PopFont();
}

static std::string DirPart(const std::string& path) {
    size_t p = path.find_last_of("/\\");
    return p == std::string::npos ? std::string() : path.substr(0, p + 1);
}

// File header bar: status icon, bold file name, muted directory, +N / -N pills, actions.
static void DrawHeader(AppState& st, const DiffDoc* doc) {
    const DiffTarget& t = st.diff.target;
    std::string path, revSuffix;
    FileAction action = FileAction::Edit;
    if (t.kind == DiffTarget::Kind::Workspace) {
        path = t.file.depotPath.empty() ? t.file.localPath : t.file.depotPath;
        action = t.file.action;
    } else {
        path = t.depotPath;
        revSuffix = "#" + std::to_string(t.rev);
        action = t.action;
    }
    const ImVec2 wp = ImGui::GetWindowPos();
    const float lineY = ImGui::GetCursorPosY();
    const float frameH = ImGui::GetFrameHeight();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(StatusColor(action), "%s", StatusIcon(action));
    ImGui::SetItemTooltip("%s", StatusWord(action));
    ImGui::SameLine(0, Px(8));
    PushBold(st);
    ImGui::TextUnformatted((FileName(path) + revSuffix).c_str());
    PopFont();
    ImGui::SetItemTooltip("%s", path.c_str());
    ImGui::SameLine(0, Px(8));
    const std::string dir = DirPart(path);
    PushSmall();
    const float right = ImGui::GetWindowContentRegionMax().x;
    const bool pills = doc && !doc->binary && !doc->tooLarge && doc->error.empty() && !st.diff.loading;
    const float reserve = Px(150) + (pills ? Px(90) : 0.0f);
    std::string shownDir = dir;
    const float dirMax = right - ImGui::GetCursorPosX() - reserve;
    if (dirMax > Px(40) && ImGui::CalcTextSize(shownDir.c_str()).x > dirMax) {
        while (shownDir.size() > 4 && ImGui::CalcTextSize(("..." + shownDir).c_str()).x > dirMax) shownDir.erase(0, 1);
        shownDir = "..." + shownDir;
    }
    ImGui::SetCursorPosY(lineY + std::floor((frameH - ImGui::GetTextLineHeight()) * 0.5f));
    if (dirMax > Px(40)) TextMuted(shownDir.c_str());
    else ImGui::Dummy(ImVec2(1, 1));
    PopFont();
    if (t.kind == DiffTarget::Kind::Workspace && t.notOpened) {
        ImGui::SameLine(0, Px(8));
        ImGui::TextColored(pal::TextMuted, "%s  not checked out", ICO_NOT_OPENED);
    } else if (t.kind == DiffTarget::Kind::History) {
        ImGui::SameLine(0, Px(8));
        ImGui::TextColored(pal::TextMuted, "%s", ToString(t.action));
    }
    if (pills) {
        ImGui::SameLine(0, Px(12));
        DiffCountPills(doc->added, doc->removed);
    }
    if (st.diff.loading) {
        ImGui::SameLine(0, Px(10));
        ImGui::SetCursorPosY(lineY + (frameH - ImGui::GetFontSize() * 0.8f) * 0.5f);
        Spinner(ImGui::GetFontSize() * 0.4f, 2.0f);
    }
    // right-aligned actions
    const float bw = ImGui::GetFrameHeight();
#ifdef _WIN32
    const bool canExplore = t.kind == DiffTarget::Kind::Workspace && !t.file.localPath.empty();
    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), right - bw * 2.0f - Px(4)));
    if (IconButton("explore", ICO_EXPLORER, "Show in Explorer", canExplore)) OpenInExplorer(t.file.localPath);
    ImGui::SameLine(0, Px(4));
#else
    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), right - bw));
#endif
    if (IconButton("copypath", ICO_COPY, "Copy path")) ImGui::SetClipboardText((path + revSuffix).c_str());
    const float endY = ImGui::GetCursorScreenPos().y;
    ImGui::GetWindowDrawList()->AddLine(ImVec2(wp.x, endY - ImGui::GetStyle().ItemSpacing.y * 0.5f),
                                        ImVec2(wp.x + ImGui::GetWindowWidth(), endY - ImGui::GetStyle().ItemSpacing.y * 0.5f),
                                        ImGui::GetColorU32(pal::BorderSubtle));
}

void DrawDiffPanel(AppState& st) {
    if (!ImGui::Begin(GITP4_WIN_DIFF)) {
        ImGui::End();
        return;
    }
    UpdateDiff(st);
    const DiffTarget& t = st.diff.target;
    if (t.kind == DiffTarget::Kind::None) {
        EmptyState(st, ICO_CHANGES, "No file selected", "Pick a file on the left to see what changed.");
        ImGui::End();
        return;
    }
    std::shared_ptr<DiffDoc> doc = st.diff.doc;
    DrawHeader(st, doc.get());

    if (!doc || st.diff.loading) {
        SkeletonRows(6);
    } else if (!doc->error.empty()) {
        if (BeginBanner("##differr", pal::Danger, pal::DangerBannerBg, ICO_ERROR)) {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextUnformatted(doc->error.c_str());
            ImGui::PopTextWrapPos();
        }
        EndBanner();
    } else if (doc->binary || doc->tooLarge) {
        DrawCard(st, *doc);
    } else if (doc->identical) {
        EmptyState(st, ICO_SUCCESS, "No content changes", "This file's content is the same as the base revision.");
    } else if (doc->rows.empty()) {
        EmptyState(st, ICO_INFO, "Only whitespace changes", "Only line endings or whitespace differ.");
    } else {
        DrawRows(st, *doc);
    }
    ImGui::End();
}

}  // namespace ui
}  // namespace gitp4

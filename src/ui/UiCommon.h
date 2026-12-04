// Internal helpers shared by the UI panels (not part of any other module's API).
#pragma once
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string>
#include <vector>

#include "imgui.h"
#include "ui/AppState.h"
#include "ui/Icons.h"

namespace gitp4 {
namespace ui {

// Environment variable as a string (empty if unset); avoids the deprecated std::getenv.
inline std::string EnvVar(const char* name) {
    std::string out;
#ifdef _WIN32
    char* buf = nullptr;
    size_t len = 0;
    if (_dupenv_s(&buf, &len, name) == 0 && buf) {
        out = buf;
        std::free(buf);
    }
#else
    if (const char* v = std::getenv(name)) out = v;
#endif
    return out;
}

// ---- dock windows ---------------------------------------------------------------------
// Titles carry an icon; the part after ### is the stable ID (dock layout, SetWindowFocus).
#define GITP4_WIN_CHANGES ICO_CHANGES "  Changes###Changes"
#define GITP4_WIN_HISTORY ICO_HISTORY "  History###History"
#define GITP4_WIN_DIFF    ICO_CHANGES "  Diff###Diff"
#define GITP4_WIN_LOG     ICO_LOG "  Log###Log"

// ---- palette ----------------------------------------------------------------------------
// Every colour the UI draws comes from here (no ad-hoc ImVec4 literals). The values below are the
// Dark theme; SetPalette() overwrites them when another theme is picked (UI thread only).
inline ImVec4 Hex(uint32_t rgb, float a = 1.0f) {
    return ImVec4(static_cast<float>((rgb >> 16) & 0xFF) / 255.0f, static_cast<float>((rgb >> 8) & 0xFF) / 255.0f,
                  static_cast<float>(rgb & 0xFF) / 255.0f, a);
}
inline ImVec4 WithAlpha(ImVec4 c, float a) { return ImVec4(c.x, c.y, c.z, a); }

namespace pal {
// backgrounds
inline ImVec4 BgApp = Hex(0x16181D);
inline ImVec4 BgPanel = Hex(0x1B1E24);
inline ImVec4 BgElevated = Hex(0x23272F);
inline ImVec4 BgInput = Hex(0x121419);
inline ImVec4 BgInputHover = Hex(0x171A20);
inline ImVec4 BgHover = Hex(0x262A33);
inline ImVec4 BgActive = Hex(0x2D323C);
inline ImVec4 BgSelected = Hex(0x1F3354);
inline ImVec4 BgSelectedPressed = Hex(0x24395E);
inline ImVec4 BgSelectedUnfocused = Hex(0x262C38);
inline ImVec4 Skeleton = Hex(0x22262D);
// borders
inline ImVec4 BorderSubtle = Hex(0x262A31);
inline ImVec4 BorderStrong = Hex(0x343A44);
// text
inline ImVec4 TextPrimary = Hex(0xE6E8EB);
inline ImVec4 TextSecondary = Hex(0xA9AFB8);
inline ImVec4 TextMuted = Hex(0x6E7681);
inline ImVec4 TextDisabled = Hex(0x4E5560);
// accent
inline ImVec4 Accent = Hex(0x4C8DFF);
inline ImVec4 AccentHover = Hex(0x6AA1FF);
inline ImVec4 AccentPressed = Hex(0x3A78E6);
inline ImVec4 OnAccent = Hex(0xFFFFFF);
// semantic
inline ImVec4 Success = Hex(0x3FB950);  // Added
inline ImVec4 Warn = Hex(0xD29922);  // Modified
inline ImVec4 Danger = Hex(0xF85149);  // Deleted
inline ImVec4 Renamed = Hex(0xA371F7);
inline ImVec4 DangerButton = Hex(0xDA3633);
inline ImVec4 DangerButtonHover = Hex(0xF85149);
inline ImVec4 DangerBannerBg = Hex(0x2A1618);
inline ImVec4 WarnBannerBg = Hex(0x2A2214);
// neutral buttons
inline ImVec4 Button = Hex(0x2A2F38);
inline ImVec4 ButtonHover = Hex(0x343A45);
inline ImVec4 ButtonActive = Hex(0x3D4451);
// scrollbars
inline ImVec4 ScrollGrab = Hex(0x343A44);
inline ImVec4 ScrollGrabHover = Hex(0x444B57);
inline ImVec4 ScrollGrabActive = Hex(0x545C69);
// overlays
inline ImVec4 ModalDim = Hex(0x000000, 0.55f);
inline ImVec4 TextSelBg = Hex(0x4C8DFF, 0.30f);
// diff
inline ImVec4 DiffAddLine = Hex(0x1A2E22);
inline ImVec4 DiffAddGutter = Hex(0x1F3A28);
inline ImVec4 DiffAddWord = Hex(0x2A5C38);
inline ImVec4 DiffDelLine = Hex(0x33191B);
inline ImVec4 DiffDelGutter = Hex(0x45201F);
inline ImVec4 DiffDelWord = Hex(0x6E2A2A);
inline ImVec4 DiffHunkBg = Hex(0x1C2433);
inline ImVec4 DiffHunkText = Hex(0x8B9BB4);
inline ImVec4 DiffGutterBg = Hex(0x1A1D22);
inline ImVec4 DiffLineNo = Hex(0x5C6470);
}  // namespace pal

// Themes: SetPalette() loads one into pal::*. ThemeKey() is the settings-file spelling.
void SetPalette(ThemeId t);
const char* ThemeName(ThemeId t);
const char* ThemeKey(ThemeId t);
bool ThemeFromKey(const std::string& key, ThemeId& out);
bool ThemeIsDark(ThemeId t);
const std::vector<ThemeId>& AllThemes();  // in the order the picker shows them

// Older names, kept so call sites read naturally. All map onto the palette.
inline ImVec4 ColAdded()   { return pal::Success; }
inline ImVec4 ColModified(){ return pal::Warn; }
inline ImVec4 ColDeleted() { return pal::Danger; }
inline ImVec4 ColRenamed() { return pal::Renamed; }
inline ImVec4 ColDim()     { return pal::TextMuted; }
inline ImVec4 ColAccent()  { return pal::Accent; }
inline ImVec4 ColWarn()    { return pal::Warn; }
inline ImVec4 ColAccentButton() { return pal::Accent; }

char StatusLetter(FileAction a);
ImVec4 StatusColor(FileAction a);
const char* StatusIcon(FileAction a);
const char* StatusWord(FileAction a);  // "Added", "Modified"...

// ---- sizes ------------------------------------------------------------------------------
// Font sizes (unscaled, as passed to PushFont: global UI scale + DPI are applied on top).
constexpr float kFontBase = 15.0f;
constexpr float kFontSmall = 13.0f;
constexpr float kFontMono = 13.5f;
constexpr float kFontTitle = 16.0f;
// Total scale factor (DPI x UI scale). Multiply every hard-coded pixel value with it.
float Scale();
inline float Px(float v) { return v * Scale(); }
inline ImVec2 Px(float x, float y) { return ImVec2(x * Scale(), y * Scale()); }

// ---- strings / paths --------------------------------------------------------------------
std::string FileName(const std::string& path);           // after last '/' or '\'
std::string DisplayDir(const AppState& st, const FileEntry& e);  // relative directory
std::string NormPath(const std::string& p);              // lower case + '/' separators
std::string RelativeTime(int64_t unixTime);              // "5 minutes ago"
std::string FirstLine(const std::string& s);
std::string Trim(const std::string& s);
bool ContainsNoCase(const std::string& hay, const std::string& needle);
bool LooksBinary(const std::string& fileType, const std::string& path);
std::string FormatBytes(long long n);
std::string FileKey(const FileEntry& e);                 // depotPath or localPath
std::string Plural(size_t n, const char* one, const char* many);

// ---- theme / fonts ----------------------------------------------------------------------
// Rebuilds the whole style from scratch for st.dpiScale x st.uiScale. Safe to call again
// (UI scale change, WM_DPICHANGED).
void ApplyTheme(const AppState& st);
// Loads the embedded Inter / Inter SemiBold / JetBrains Mono fonts with Lucide icons merged in.
// Keeps fonts a platform main (or tool) already added.
void LoadFonts(AppState& st);

// Font scopes. PushBold/PushMono/PushSmall take an unscaled size (0 = keep current).
void PushBold(const AppState& st, float size = 0.0f);
void PushMono(const AppState& st, float size = kFontMono);
void PushSmall(float size = kFontSmall);
void PopFont();

// ---- widgets ----------------------------------------------------------------------------
void Spinner(float radius, float thickness, ImVec4 color = pal::Accent);
void HelpMarker(const char* text);
void TextDim(const char* text);
void TextMuted(const char* text);
// Icon in one colour followed by text in another, on one line.
void IconText(const char* icon, ImVec4 iconColor, const char* text, ImVec4 textColor = pal::TextPrimary);

// ImGui::Checkbox that stays accent-filled while hovered / pressed when it is checked (plain
// ImGui swaps the fill for the neutral hover colour, which looks like the box got unchecked).
bool CheckboxAccent(const char* label, bool* v);
bool PrimaryButton(const char* label, const ImVec2& size = ImVec2(0, 0));
bool DangerButton(const char* label, const ImVec2& size = ImVec2(0, 0));
// Square, frameless icon button with a tooltip.
bool IconButton(const char* id, const char* icon, const char* tooltip, bool enabled = true);
// Small rounded count badge drawn at the current cursor (no layout) or inline (layout).
void CountBadge(int n, ImVec4 bg, ImVec4 fg);
// 16x16 status pill with the status letter on a 15% tint. Draws at `pos`, returns its width.
float StatusPill(ImDrawList* dl, ImVec2 pos, float h, FileAction a, float alpha = 1.0f);
// "+3" / "-2" pills on one line (layout).
void DiffCountPills(int added, int removed);

// A coloured callout box: tinted background, 3px left stripe, leading icon.
// Returns true while open (draw contents, then EndBanner()).
bool BeginBanner(const char* id, ImVec4 accent, ImVec4 bg, const char* icon);
void EndBanner();

// Centered empty / placeholder state inside the remaining content region.
void EmptyState(const AppState& st, const char* icon, const char* title, const char* text);
// `n` skeleton rows (loading placeholder).
void SkeletonRows(int n);

// Full-viewport dim layer for modal-like windows (draw before the window it dims).
// Returns true when the dim area itself was clicked.
bool DimLayer(const char* id, bool bringToFront);

// Keyboard hint "Ctrl+Enter" appended to a tooltip / menu.
void TooltipWithShortcut(const char* text, const char* shortcut);

// ---- shortcuts (src/ui/Shortcuts.cpp) ---------------------------------------------------
void HandleGlobalShortcuts(AppState& st);
// Same rule as the Commit button: something staged, a summary, not already committing.
bool CanCommitNow(const AppState& st);

}  // namespace ui
}  // namespace gitp4

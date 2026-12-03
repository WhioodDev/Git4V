#include "ui/UiCommon.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <ctime>

#include "imgui_internal.h"  // BringWindowToDisplayFront

namespace gitp4 {
namespace ui {

char StatusLetter(FileAction a) {
    switch (a) {
        case FileAction::Add: case FileAction::Branch: return 'A';
        case FileAction::Delete: return 'D';
        case FileAction::MoveAdd: case FileAction::MoveDelete: return 'R';
        default: return 'M';
    }
}

ImVec4 StatusColor(FileAction a) {
    switch (StatusLetter(a)) {
        case 'A': return ColAdded();
        case 'D': return ColDeleted();
        case 'R': return ColRenamed();
        default: return ColModified();
    }
}

const char* StatusIcon(FileAction a) {
    switch (StatusLetter(a)) {
        case 'A': return ICO_ADDED;
        case 'D': return ICO_DELETED;
        case 'R': return ICO_MOVED;
        default: return ICO_MODIFIED;
    }
}

const char* StatusWord(FileAction a) {
    switch (StatusLetter(a)) {
        case 'A': return "Added";
        case 'D': return "Deleted";
        case 'R': return "Moved";
        default: return "Modified";
    }
}

std::string FileName(const std::string& path) {
    size_t p = path.find_last_of("/\\");
    return p == std::string::npos ? path : path.substr(p + 1);
}

static std::string DirOf(const std::string& path) {
    size_t p = path.find_last_of("/\\");
    return p == std::string::npos ? std::string() : path.substr(0, p);
}

std::string DisplayDir(const AppState& st, const FileEntry& e) {
    if (!e.depotPath.empty() && e.depotPath.rfind("//", 0) == 0) {
        // strip "//depot/" (first component)
        size_t p = e.depotPath.find('/', 2);
        std::string rel = p == std::string::npos ? e.depotPath : e.depotPath.substr(p + 1);
        return DirOf(rel);
    }
    std::string rel = e.localPath;
    const std::string& root = st.info.clientRoot;
    if (!root.empty() && NormPath(rel).rfind(NormPath(root), 0) == 0) {
        rel = rel.substr(root.size());
        while (!rel.empty() && (rel[0] == '\\' || rel[0] == '/')) rel.erase(0, 1);
    }
    std::string d = DirOf(rel);
    std::replace(d.begin(), d.end(), '\\', '/');
    return d;
}

std::string NormPath(const std::string& p) {
    std::string r = p;
    for (char& c : r) {
        if (c == '\\') c = '/';
        else c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    while (r.size() > 1 && r.back() == '/') r.pop_back();
    return r;
}

std::string RelativeTime(int64_t t) {
    if (t <= 0) return "";
    int64_t now = static_cast<int64_t>(std::time(nullptr));
    int64_t d = now - t;
    if (d < 0) d = 0;
    auto fmt = [](int64_t n, const char* unit) {
        return std::to_string(n) + " " + unit + (n == 1 ? "" : "s") + " ago";
    };
    if (d < 60) return "just now";
    if (d < 3600) return fmt(d / 60, "minute");
    if (d < 86400) return fmt(d / 3600, "hour");
    if (d < 86400 * 30) return fmt(d / 86400, "day");
    if (d < 86400 * 365) return fmt(d / (86400 * 30), "month");
    return fmt(d / (86400 * 365), "year");
}

std::string FirstLine(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && (s[start] == '\n' || s[start] == '\r' || s[start] == ' ' || s[start] == '\t')) ++start;
    size_t e = s.find_first_of("\r\n", start);
    return s.substr(start, e == std::string::npos ? std::string::npos : e - start);
}

std::string Trim(const std::string& s) {
    size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return "";
    size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

bool ContainsNoCase(const std::string& hay, const std::string& needle) {
    if (needle.empty()) return true;
    auto it = std::search(hay.begin(), hay.end(), needle.begin(), needle.end(), [](char a, char b) {
        return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
    });
    return it != hay.end();
}

bool LooksBinary(const std::string& fileType, const std::string& path) {
    if (!fileType.empty()) {
        if (fileType.find("binary") != std::string::npos) return true;  // binary, ubinary
        if (fileType.find("apple") != std::string::npos || fileType.find("resource") != std::string::npos) return true;
        if (fileType.find("text") != std::string::npos || fileType.find("unicode") != std::string::npos ||
            fileType.find("utf") != std::string::npos || fileType.find("symlink") != std::string::npos)
            return false;
    }
    static const char* kBin[] = {".png", ".jpg", ".jpeg", ".tga", ".psd", ".dds", ".bmp", ".gif", ".fbx",
                                 ".obj", ".blend", ".uasset", ".umap", ".wav", ".mp3", ".ogg", ".exe",
                                 ".dll", ".lib", ".pdb", ".zip", ".7z", ".ttf", ".otf", ".bank", ".mp4"};
    std::string lower = NormPath(path);
    for (const char* ext : kBin) {
        std::string e(ext);
        if (lower.size() >= e.size() && lower.compare(lower.size() - e.size(), e.size(), e) == 0) return true;
    }
    return false;
}

std::string FormatBytes(long long n) {
    if (n < 0) return "unknown size";
    char buf[64];
    if (n < 1024) std::snprintf(buf, sizeof(buf), "%lld bytes", n);
    else if (n < 1024LL * 1024) std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(n) / 1024.0);
    else if (n < 1024LL * 1024 * 1024) std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(n) / (1024.0 * 1024.0));
    else std::snprintf(buf, sizeof(buf), "%.2f GB", static_cast<double>(n) / (1024.0 * 1024.0 * 1024.0));
    return buf;
}

std::string FileKey(const FileEntry& e) { return e.depotPath.empty() ? e.localPath : e.depotPath; }

std::string Plural(size_t n, const char* one, const char* many) {
    return std::to_string(n) + " " + (n == 1 ? one : many);
}


// ---------------------------------------------------------------------------------------
// themes
// ---------------------------------------------------------------------------------------
namespace {
struct Palette {
    ImVec4 BgApp;
    ImVec4 BgPanel;
    ImVec4 BgElevated;
    ImVec4 BgInput;
    ImVec4 BgInputHover;
    ImVec4 BgHover;
    ImVec4 BgActive;
    ImVec4 BgSelected;
    ImVec4 BgSelectedPressed;
    ImVec4 BgSelectedUnfocused;
    ImVec4 Skeleton;
    ImVec4 BorderSubtle;
    ImVec4 BorderStrong;
    ImVec4 TextPrimary;
    ImVec4 TextSecondary;
    ImVec4 TextMuted;
    ImVec4 TextDisabled;
    ImVec4 Accent;
    ImVec4 AccentHover;
    ImVec4 AccentPressed;
    ImVec4 OnAccent;
    ImVec4 Success;
    ImVec4 Warn;
    ImVec4 Danger;
    ImVec4 Renamed;
    ImVec4 DangerButton;
    ImVec4 DangerButtonHover;
    ImVec4 DangerBannerBg;
    ImVec4 WarnBannerBg;
    ImVec4 Button;
    ImVec4 ButtonHover;
    ImVec4 ButtonActive;
    ImVec4 ScrollGrab;
    ImVec4 ScrollGrabHover;
    ImVec4 ScrollGrabActive;
    ImVec4 ModalDim;
    ImVec4 TextSelBg;
    ImVec4 DiffAddLine;
    ImVec4 DiffAddGutter;
    ImVec4 DiffAddWord;
    ImVec4 DiffDelLine;
    ImVec4 DiffDelGutter;
    ImVec4 DiffDelWord;
    ImVec4 DiffHunkBg;
    ImVec4 DiffHunkText;
    ImVec4 DiffGutterBg;
    ImVec4 DiffLineNo;
};
#define GITP4_PALETTE(X) X(BgApp) X(BgPanel) X(BgElevated) X(BgInput) X(BgInputHover) X(BgHover) X(BgActive) X(BgSelected) X(BgSelectedPressed) X(BgSelectedUnfocused) X(Skeleton) X(BorderSubtle) X(BorderStrong) X(TextPrimary) X(TextSecondary) X(TextMuted) X(TextDisabled) X(Accent) X(AccentHover) X(AccentPressed) X(OnAccent) X(Success) X(Warn) X(Danger) X(Renamed) X(DangerButton) X(DangerButtonHover) X(DangerBannerBg) X(WarnBannerBg) X(Button) X(ButtonHover) X(ButtonActive) X(ScrollGrab) X(ScrollGrabHover) X(ScrollGrabActive) X(ModalDim) X(TextSelBg) X(DiffAddLine) X(DiffAddGutter) X(DiffAddWord) X(DiffDelLine) X(DiffDelGutter) X(DiffDelWord) X(DiffHunkBg) X(DiffHunkText) X(DiffGutterBg) X(DiffLineNo)

const Palette kDark = {
    Hex(0x16181D),
    Hex(0x1B1E24),
    Hex(0x23272F),
    Hex(0x121419),
    Hex(0x171A20),
    Hex(0x262A33),
    Hex(0x2D323C),
    Hex(0x1F3354),
    Hex(0x24395E),
    Hex(0x262C38),
    Hex(0x22262D),
    Hex(0x262A31),
    Hex(0x343A44),
    Hex(0xE6E8EB),
    Hex(0xA9AFB8),
    Hex(0x6E7681),
    Hex(0x4E5560),
    Hex(0x4C8DFF),
    Hex(0x6AA1FF),
    Hex(0x3A78E6),
    Hex(0xFFFFFF),
    Hex(0x3FB950),
    Hex(0xD29922),
    Hex(0xF85149),
    Hex(0xA371F7),
    Hex(0xDA3633),
    Hex(0xF85149),
    Hex(0x2A1618),
    Hex(0x2A2214),
    Hex(0x2A2F38),
    Hex(0x343A45),
    Hex(0x3D4451),
    Hex(0x343A44),
    Hex(0x444B57),
    Hex(0x545C69),
    Hex(0x000000, 0.55f),
    Hex(0x4C8DFF, 0.30f),
    Hex(0x1A2E22),
    Hex(0x1F3A28),
    Hex(0x2A5C38),
    Hex(0x33191B),
    Hex(0x45201F),
    Hex(0x6E2A2A),
    Hex(0x1C2433),
    Hex(0x8B9BB4),
    Hex(0x1A1D22),
    Hex(0x5C6470)};

// "Light": GitHub-style light greys with a blue accent.
const Palette kLight = {
    Hex(0xF3F4F6),
    Hex(0xFFFFFF),
    Hex(0xFFFFFF),
    Hex(0xF6F8FA),
    Hex(0xEEF1F4),
    Hex(0xEBEEF2),
    Hex(0xE1E5EA),
    Hex(0xDCE9FF),
    Hex(0xCCDFFF),
    Hex(0xE9ECF0),
    Hex(0xE6E9ED),
    Hex(0xE1E4E8),
    Hex(0xCBD0D6),
    Hex(0x1F2328),
    Hex(0x57606A),
    Hex(0x7A838C),
    Hex(0xA8B0B8),
    Hex(0x0969DA),
    Hex(0x2B7FE8),
    Hex(0x0550AE),
    Hex(0xFFFFFF),
    Hex(0x1A7F37),
    Hex(0x9A6700),
    Hex(0xCF222E),
    Hex(0x8250DF),
    Hex(0xCF222E),
    Hex(0xA40E26),
    Hex(0xFFEBE9),
    Hex(0xFFF8C5),
    Hex(0xEEF1F4),
    Hex(0xE3E7EC),
    Hex(0xD6DBE1),
    Hex(0xC8CED5),
    Hex(0xAEB6BF),
    Hex(0x929BA6),
    Hex(0x1F2328, 0.35f),
    Hex(0x0969DA, 0.25f),
    Hex(0xE6FFEC),
    Hex(0xCCFFD8),
    Hex(0xABF2BC),
    Hex(0xFFEBE9),
    Hex(0xFFD7D5),
    Hex(0xFFC1BA),
    Hex(0xDDF4FF),
    Hex(0x57606A),
    Hex(0xF6F8FA),
    Hex(0x8C959F)};

// "Kanagawa": the Wave variant of the Neovim colour scheme (rebelot/kanagawa.nvim).
const Palette kKanagawa = {
    Hex(0x181820),
    Hex(0x1F1F28),
    Hex(0x2A2A37),
    Hex(0x1A1A22),
    Hex(0x202029),
    Hex(0x2A2A37),
    Hex(0x363646),
    Hex(0x223249),
    Hex(0x2D4F67),
    Hex(0x2A2F3F),
    Hex(0x2A2A37),
    Hex(0x2A2A37),
    Hex(0x363646),
    Hex(0xDCD7BA),
    Hex(0xC8C093),
    Hex(0x727169),
    Hex(0x54546D),
    Hex(0x7E9CD8),
    Hex(0x9AB1E3),
    Hex(0x6A88C4),
    Hex(0x1F1F28),
    Hex(0x98BB6C),
    Hex(0xE6C384),
    Hex(0xE46876),
    Hex(0x957FB8),
    Hex(0xC34043),
    Hex(0xE46876),
    Hex(0x43242B),
    Hex(0x49443C),
    Hex(0x363646),
    Hex(0x43435A),
    Hex(0x54546D),
    Hex(0x363646),
    Hex(0x54546D),
    Hex(0x6B6B88),
    Hex(0x16161D, 0.6f),
    Hex(0x7E9CD8, 0.3f),
    Hex(0x2B3328),
    Hex(0x324030),
    Hex(0x4A6A3C),
    Hex(0x43242B),
    Hex(0x52292F),
    Hex(0x7A3342),
    Hex(0x252535),
    Hex(0x9CABCA),
    Hex(0x1A1A22),
    Hex(0x54546D)};
// ---- generated themes -----------------------------------------------------------------
// The popular editor colour schemes below are described by a handful of base colours; the other
// ~35 palette entries (hovers, borders, diff tints, ...) are derived by mixing those, so every
// theme has the same structure as the hand-tuned ones above.
ImVec4 Mix(ImVec4 a, ImVec4 b, float t) {
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, 1.0f);
}
float Luma(ImVec4 c) { return 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z; }

struct Base {
    bool dark;
    uint32_t app, panel, elevated, text, accent, success, warn, danger, purple;
};

Palette MakePalette(const Base& b) {
    const ImVec4 black = Hex(0x000000), white = Hex(0xFFFFFF);
    const ImVec4 app = Hex(b.app), panel = Hex(b.panel), elev = Hex(b.elevated), text = Hex(b.text);
    const ImVec4 accent = Hex(b.accent), success = Hex(b.success), warn = Hex(b.warn), danger = Hex(b.danger);
    const float sel = b.dark ? 0.26f : 0.18f;
    Palette p{};
    p.BgApp = app;
    p.BgPanel = panel;
    p.BgElevated = elev;
    p.BgInput = b.dark ? Mix(app, black, 0.22f) : Mix(app, white, 0.6f);
    p.BgInputHover = Mix(p.BgInput, panel, 0.45f);
    p.BgHover = Mix(panel, text, 0.07f);
    p.BgActive = Mix(panel, text, 0.12f);
    p.BgSelected = Mix(panel, accent, sel);
    p.BgSelectedPressed = Mix(panel, accent, sel + 0.08f);
    p.BgSelectedUnfocused = Mix(panel, text, 0.09f);
    p.Skeleton = Mix(panel, text, 0.06f);
    p.BorderSubtle = Mix(panel, text, 0.08f);
    p.BorderStrong = Mix(panel, text, 0.16f);
    p.TextPrimary = text;
    p.TextSecondary = Mix(text, panel, 0.25f);
    p.TextMuted = Mix(text, panel, 0.52f);
    p.TextDisabled = Mix(text, panel, 0.70f);
    p.Accent = accent;
    p.AccentHover = Mix(accent, white, 0.16f);
    p.AccentPressed = Mix(accent, black, 0.2f);
    p.OnAccent = Luma(accent) > 0.5f ? app : white;
    p.Success = success;
    p.Warn = warn;
    p.Danger = danger;
    p.Renamed = Hex(b.purple);
    p.DangerButton = Mix(danger, black, 0.15f);
    p.DangerButtonHover = danger;
    p.DangerBannerBg = Mix(panel, danger, b.dark ? 0.14f : 0.10f);
    p.WarnBannerBg = Mix(panel, warn, b.dark ? 0.14f : 0.12f);
    p.Button = Mix(panel, text, 0.09f);
    p.ButtonHover = Mix(panel, text, 0.15f);
    p.ButtonActive = Mix(panel, text, 0.21f);
    p.ScrollGrab = Mix(panel, text, 0.18f);
    p.ScrollGrabHover = Mix(panel, text, 0.28f);
    p.ScrollGrabActive = Mix(panel, text, 0.38f);
    p.ModalDim = b.dark ? Hex(0x000000, 0.55f) : Hex(b.text, 0.35f);
    p.TextSelBg = Hex(b.accent, 0.30f);
    p.DiffAddLine = Mix(app, success, 0.10f);
    p.DiffAddGutter = Mix(app, success, 0.17f);
    p.DiffAddWord = Mix(app, success, 0.32f);
    p.DiffDelLine = Mix(app, danger, 0.10f);
    p.DiffDelGutter = Mix(app, danger, 0.17f);
    p.DiffDelWord = Mix(app, danger, 0.32f);
    p.DiffHunkBg = Mix(app, accent, 0.10f);
    p.DiffHunkText = p.TextSecondary;
    p.DiffGutterBg = Mix(app, panel, 0.6f);
    p.DiffLineNo = Mix(text, panel, 0.58f);
    return p;
}

//                          dark    app       panel     elevated  text      accent    success   warn      danger    purple
const Palette kDracula   = MakePalette({true,  0x21222C, 0x282A36, 0x343746, 0xF8F8F2, 0xBD93F9, 0x50FA7B, 0xFFB86C, 0xFF5555, 0xFF79C6});
const Palette kNord      = MakePalette({true,  0x292E39, 0x2E3440, 0x3B4252, 0xD8DEE9, 0x88C0D0, 0xA3BE8C, 0xEBCB8B, 0xBF616A, 0xB48EAD});
const Palette kGruvbox   = MakePalette({true,  0x1D2021, 0x282828, 0x3C3836, 0xEBDBB2, 0x83A598, 0xB8BB26, 0xFABD2F, 0xFB4934, 0xD3869B});
const Palette kSolarDark = MakePalette({true,  0x00212B, 0x002B36, 0x073642, 0x93A1A1, 0x268BD2, 0x859900, 0xB58900, 0xDC322F, 0x6C71C4});
const Palette kSolarLight= MakePalette({false, 0xEEE8D5, 0xFDF6E3, 0xFFFBEA, 0x586E75, 0x268BD2, 0x859900, 0xB58900, 0xDC322F, 0x6C71C4});
const Palette kTokyo     = MakePalette({true,  0x16161E, 0x1A1B26, 0x24283B, 0xC0CAF5, 0x7AA2F7, 0x9ECE6A, 0xE0AF68, 0xF7768E, 0xBB9AF7});
const Palette kMocha     = MakePalette({true,  0x181825, 0x1E1E2E, 0x313244, 0xCDD6F4, 0x89B4FA, 0xA6E3A1, 0xF9E2AF, 0xF38BA8, 0xCBA6F7});
const Palette kLatte     = MakePalette({false, 0xE6E9EF, 0xEFF1F5, 0xFCFCFD, 0x4C4F69, 0x1E66F5, 0x40A02B, 0xDF8E1D, 0xD20F39, 0x8839EF});
const Palette kOneDark   = MakePalette({true,  0x21252B, 0x282C34, 0x333842, 0xABB2BF, 0x61AFEF, 0x98C379, 0xE5C07B, 0xE06C75, 0xC678DD});
const Palette kRosePine  = MakePalette({true,  0x191724, 0x1F1D2E, 0x26233A, 0xE0DEF4, 0xC4A7E7, 0x9CCFD8, 0xF6C177, 0xEB6F92, 0x31748F});

struct ThemeInfo {
    ThemeId id;
    const char* name;
    const char* key;
    bool dark;
    const Palette* palette;
};
const ThemeInfo kThemes[] = {
    {ThemeId::Dark, "Dark", "dark", true, &kDark},
    {ThemeId::Light, "Light", "light", false, &kLight},
    {ThemeId::Kanagawa, "Kanagawa", "kanagawa", true, &kKanagawa},
    {ThemeId::Dracula, "Dracula", "dracula", true, &kDracula},
    {ThemeId::Nord, "Nord", "nord", true, &kNord},
    {ThemeId::GruvboxDark, "Gruvbox Dark", "gruvbox", true, &kGruvbox},
    {ThemeId::SolarizedDark, "Solarized Dark", "solarized-dark", true, &kSolarDark},
    {ThemeId::SolarizedLight, "Solarized Light", "solarized-light", false, &kSolarLight},
    {ThemeId::TokyoNight, "Tokyo Night", "tokyo-night", true, &kTokyo},
    {ThemeId::CatppuccinMocha, "Catppuccin Mocha", "catppuccin-mocha", true, &kMocha},
    {ThemeId::CatppuccinLatte, "Catppuccin Latte", "catppuccin-latte", false, &kLatte},
    {ThemeId::OneDark, "One Dark", "one-dark", true, &kOneDark},
    {ThemeId::RosePine, "Ros\xC3\xA9 Pine", "rose-pine", true, &kRosePine},
};
const ThemeInfo& Info(ThemeId t) {
    for (const auto& i : kThemes)
        if (i.id == t) return i;
    return kThemes[0];
}
}  // namespace

void SetPalette(ThemeId t) {
    const Palette& p = *Info(t).palette;
#define X(n) pal::n = p.n;
    GITP4_PALETTE(X)
#undef X
}

const char* ThemeName(ThemeId t) { return Info(t).name; }
const char* ThemeKey(ThemeId t) { return Info(t).key; }
bool ThemeFromKey(const std::string& key, ThemeId& out) {
    for (const auto& i : kThemes)
        if (key == i.key) { out = i.id; return true; }
    return false;
}
bool ThemeIsDark(ThemeId t) { return Info(t).dark; }
const std::vector<ThemeId>& AllThemes() {
    static const std::vector<ThemeId> all = [] {
        std::vector<ThemeId> v;
        for (const auto& i : kThemes) v.push_back(i.id);
        return v;
    }();
    return all;
}

// ---------------------------------------------------------------------------------------
// theme
// ---------------------------------------------------------------------------------------
static float g_scale = 1.0f;

float Scale() { return g_scale; }

void ApplyTheme(const AppState& st) {
    SetPalette(st.theme);
    ImGuiStyle& s = ImGui::GetStyle();
    const float dpi = st.dpiScale > 0.0f ? st.dpiScale : 1.0f;
    const float ui = st.uiScale > 0.0f ? st.uiScale : 1.0f;
    const float k = dpi * ui;
    g_scale = k;

    s = ImGuiStyle();  // start from defaults so re-applying never compounds scaling
    s.WindowPadding = ImVec2(12, 10);
    s.FramePadding = ImVec2(10, 5);
    s.CellPadding = ImVec2(8, 5);
    s.ItemSpacing = ImVec2(8, 6);
    s.ItemInnerSpacing = ImVec2(6, 4);
    s.IndentSpacing = 16;
    s.ScrollbarSize = 10;
    s.GrabMinSize = 10;
    s.WindowRounding = 8;
    s.ChildRounding = 6;
    s.FrameRounding = 6;
    s.PopupRounding = 8;
    s.ScrollbarRounding = 8;
    s.GrabRounding = 6;
    s.TabRounding = 6;
    s.SeparatorTextPadding = ImVec2(0, 4);
    s.WindowTitleAlign = ImVec2(0.0f, 0.5f);
    s.WindowMenuButtonPosition = ImGuiDir_None;
    s.ScaleAllSizes(k);
    // Borders stay crisp hairlines at any scale (ScaleAllSizes would truncate 0.9 to 0).
    const float hair = std::max(1.0f, std::floor(k));
    s.WindowBorderSize = hair;
    s.ChildBorderSize = hair;
    s.PopupBorderSize = hair;
    s.FrameBorderSize = hair;
    s.TabBorderSize = 0.0f;
    s.TabBarBorderSize = hair;
    s.TabBarOverlineSize = std::max(2.0f, std::floor(2.0f * k));
    s.DockingSeparatorSize = hair;
    s.SeparatorTextBorderSize = hair;
    s.FontSizeBase = kFontBase;
    s.FontScaleMain = ui;
    s.FontScaleDpi = dpi;

    ImVec4* c = s.Colors;
    const ImVec4 none(0, 0, 0, 0);
    c[ImGuiCol_Text] = pal::TextPrimary;
    c[ImGuiCol_TextDisabled] = pal::TextMuted;
    c[ImGuiCol_WindowBg] = pal::BgPanel;
    c[ImGuiCol_ChildBg] = none;
    c[ImGuiCol_PopupBg] = pal::BgElevated;
    c[ImGuiCol_Border] = pal::BorderSubtle;
    c[ImGuiCol_BorderShadow] = none;
    c[ImGuiCol_FrameBg] = pal::BgInput;
    c[ImGuiCol_FrameBgHovered] = pal::BgInputHover;
    c[ImGuiCol_FrameBgActive] = pal::BgInputHover;
    c[ImGuiCol_TitleBg] = pal::BgApp;
    c[ImGuiCol_TitleBgActive] = pal::BgApp;
    c[ImGuiCol_TitleBgCollapsed] = pal::BgApp;
    c[ImGuiCol_MenuBarBg] = pal::BgApp;
    c[ImGuiCol_ScrollbarBg] = none;
    c[ImGuiCol_ScrollbarGrab] = pal::ScrollGrab;
    c[ImGuiCol_ScrollbarGrabHovered] = pal::ScrollGrabHover;
    c[ImGuiCol_ScrollbarGrabActive] = pal::ScrollGrabActive;
    c[ImGuiCol_CheckMark] = pal::OnAccent;
    c[ImGuiCol_CheckboxSelectedBg] = pal::Accent;
    c[ImGuiCol_SliderGrab] = pal::Accent;
    c[ImGuiCol_SliderGrabActive] = pal::AccentPressed;
    c[ImGuiCol_Button] = pal::Button;
    c[ImGuiCol_ButtonHovered] = pal::ButtonHover;
    c[ImGuiCol_ButtonActive] = pal::ButtonActive;
    c[ImGuiCol_Header] = pal::BgSelected;
    c[ImGuiCol_HeaderHovered] = pal::BgHover;
    c[ImGuiCol_HeaderActive] = pal::BgSelectedPressed;
    c[ImGuiCol_Separator] = pal::BorderSubtle;
    c[ImGuiCol_SeparatorHovered] = pal::Accent;
    c[ImGuiCol_SeparatorActive] = pal::AccentPressed;
    c[ImGuiCol_ResizeGrip] = none;
    c[ImGuiCol_ResizeGripHovered] = WithAlpha(pal::Accent, 0.5f);
    c[ImGuiCol_ResizeGripActive] = pal::Accent;
    c[ImGuiCol_InputTextCursor] = pal::TextPrimary;
    c[ImGuiCol_Tab] = pal::BgApp;
    c[ImGuiCol_TabHovered] = pal::BgHover;
    c[ImGuiCol_TabSelected] = pal::BgPanel;
    c[ImGuiCol_TabSelectedOverline] = pal::Accent;
    c[ImGuiCol_TabDimmed] = pal::BgApp;
    c[ImGuiCol_TabDimmedSelected] = pal::BgPanel;
    c[ImGuiCol_TabDimmedSelectedOverline] = WithAlpha(pal::Accent, 0.55f);
    c[ImGuiCol_DockingPreview] = WithAlpha(pal::Accent, 0.4f);
    c[ImGuiCol_DockingEmptyBg] = pal::BgApp;
    c[ImGuiCol_PlotLines] = pal::TextSecondary;
    c[ImGuiCol_PlotLinesHovered] = pal::Accent;
    c[ImGuiCol_PlotHistogram] = pal::Accent;
    c[ImGuiCol_PlotHistogramHovered] = pal::AccentHover;
    c[ImGuiCol_TableHeaderBg] = pal::BgElevated;
    c[ImGuiCol_TableBorderStrong] = pal::BorderStrong;
    c[ImGuiCol_TableBorderLight] = pal::BorderSubtle;
    c[ImGuiCol_TableRowBg] = none;
    c[ImGuiCol_TableRowBgAlt] = none;
    c[ImGuiCol_TextLink] = pal::Accent;
    c[ImGuiCol_TextSelectedBg] = pal::TextSelBg;
    c[ImGuiCol_TreeLines] = pal::BorderSubtle;
    c[ImGuiCol_DragDropTarget] = pal::Accent;
    c[ImGuiCol_DragDropTargetBg] = WithAlpha(pal::Accent, 0.12f);
    c[ImGuiCol_UnsavedMarker] = pal::TextPrimary;
    c[ImGuiCol_NavCursor] = pal::Accent;
    c[ImGuiCol_NavWindowingHighlight] = WithAlpha(pal::TextPrimary, 0.7f);
    c[ImGuiCol_NavWindowingDimBg] = pal::ModalDim;
    c[ImGuiCol_ModalWindowDimBg] = pal::ModalDim;
}

// ---------------------------------------------------------------------------------------
// widgets
// ---------------------------------------------------------------------------------------
void Spinner(float radius, float thickness, ImVec4 color) {
    thickness = Px(thickness);
    ImVec2 pos = ImGui::GetCursorScreenPos();
    ImVec2 size(radius * 2.0f, radius * 2.0f);
    ImGui::Dummy(size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float t = static_cast<float>(ImGui::GetTime());
    const int segments = 24;
    const float start = t * 6.0f;
    ImVec2 c(pos.x + radius, pos.y + radius);
    dl->PathClear();
    for (int i = 0; i <= segments; ++i) {
        float a = start + (static_cast<float>(i) / segments) * 4.5f;
        dl->PathLineTo(ImVec2(c.x + std::cos(a) * (radius - thickness), c.y + std::sin(a) * (radius - thickness)));
    }
    dl->PathStroke(ImGui::GetColorU32(color), 0, thickness);
}

void HelpMarker(const char* text) {
    ImGui::SameLine();
    ImGui::TextDisabled(ICO_INFO);
    if (ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 32.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

void TextDim(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, pal::TextSecondary);
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
}

void TextMuted(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, pal::TextMuted);
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
}

void IconText(const char* icon, ImVec4 iconColor, const char* text, ImVec4 textColor) {
    ImGui::TextColored(iconColor, "%s", icon);
    ImGui::SameLine(0, Px(6));
    ImGui::TextColored(textColor, "%s", text);
}

static bool ColoredButton(const char* label, const ImVec2& size, ImVec4 bg, ImVec4 hover, ImVec4 active, ImVec4 text) {
    ImGui::PushStyleColor(ImGuiCol_Button, bg);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, active);
    ImGui::PushStyleColor(ImGuiCol_Text, text);
    ImGui::PushStyleColor(ImGuiCol_Border, WithAlpha(bg, 0.0f));
    const bool r = ImGui::Button(label, size);
    ImGui::PopStyleColor(5);
    return r;
}

bool CheckboxAccent(const char* label, bool* v) {
    const bool on = *v;
    if (on) {
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, pal::AccentHover);
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, pal::AccentPressed);
    }
    const bool changed = ImGui::Checkbox(label, v);
    if (on) ImGui::PopStyleColor(2);
    return changed;
}

bool PrimaryButton(const char* label, const ImVec2& size) {
    return ColoredButton(label, size, pal::Accent, pal::AccentHover, pal::AccentPressed, pal::OnAccent);
}

bool DangerButton(const char* label, const ImVec2& size) {
    return ColoredButton(label, size, pal::DangerButton, pal::DangerButtonHover, pal::DangerButton, pal::OnAccent);
}

bool IconButton(const char* id, const char* icon, const char* tooltip, bool enabled) {
    ImGui::PushID(id);
    ImGui::BeginDisabled(!enabled);
    const float sz = ImGui::GetFrameHeight();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool r = ImGui::InvisibleButton("##icon", ImVec2(sz, sz));
    const bool hovered = enabled && ImGui::IsItemHovered();
    const bool active = enabled && ImGui::IsItemActive();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (hovered || active)
        dl->AddRectFilled(p, ImVec2(p.x + sz, p.y + sz), ImGui::GetColorU32(active ? pal::BgActive : pal::BgHover),
                          ImGui::GetStyle().FrameRounding);
    // Drawn manually (not via ImGui::Button's own label) so it can be centered on the glyph's
    // own box: the icon font bakes in a +2px downward GlyphOffset to line icons up with
    // adjacent body text (see Fonts.cpp), which looks fine next to a label but leaves a lone
    // icon sitting visibly low in its own square button - undone here with the matching -2px.
    const ImVec2 ts = ImGui::CalcTextSize(icon);
    const ImVec2 textPos(p.x + (sz - ts.x) * 0.5f, p.y + (sz - ts.y) * 0.5f - 2.0f);
    dl->AddText(textPos, ImGui::GetColorU32(enabled ? ImGuiCol_Text : ImGuiCol_TextDisabled), icon);
    ImGui::EndDisabled();
    if (tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", tooltip);
    ImGui::PopID();
    return r;
}

void CountBadge(int n, ImVec4 bg, ImVec4 fg) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%d", n);
    PushSmall(12.0f);
    const ImVec2 ts = ImGui::CalcTextSize(buf);
    const float h = ImGui::GetFontSize() + Px(4);
    const float w = std::max(h, ts.x + Px(10));
    ImVec2 p = ImGui::GetCursorScreenPos();
    const float lineH = ImGui::GetFrameHeight();
    PopFont();
    ImGui::Dummy(ImVec2(w, lineH));
    p.y += (lineH - h) * 0.5f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), ImGui::GetColorU32(bg), h * 0.5f);
    PushSmall(12.0f);
    dl->AddText(ImVec2(p.x + (w - ts.x) * 0.5f, p.y + (h - ts.y) * 0.5f), ImGui::GetColorU32(fg), buf);
    PopFont();
}

float StatusPill(ImDrawList* dl, ImVec2 pos, float h, FileAction a, float alpha) {
    const ImVec4 col = StatusColor(a);
    dl->AddRectFilled(pos, ImVec2(pos.x + h, pos.y + h), ImGui::GetColorU32(WithAlpha(col, 0.15f * alpha)), Px(4));
    char letter[2] = {StatusLetter(a), 0};
    ImFont* f = ImGui::GetFont();
    const float fs = std::floor(h * 0.72f);
    const ImVec2 ts = f->CalcTextSizeA(fs, FLT_MAX, 0.0f, letter);
    dl->AddText(f, fs, ImVec2(std::floor(pos.x + (h - ts.x) * 0.5f), std::floor(pos.y + (h - ts.y) * 0.5f)),
                ImGui::GetColorU32(WithAlpha(col, alpha)), letter);
    return h;
}

static void Pill(const char* text, ImVec4 col) {
    PushSmall(12.5f);
    const ImVec2 ts = ImGui::CalcTextSize(text);
    const float h = ImGui::GetFontSize() + Px(4);
    const float w = ts.x + Px(10);
    const float lineH = ImGui::GetFrameHeight();
    ImVec2 p = ImGui::GetCursorScreenPos();
    p.y += std::floor((lineH - h) * 0.5f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), ImGui::GetColorU32(WithAlpha(col, 0.15f)), Px(4));
    dl->AddText(ImVec2(p.x + Px(5), p.y + (h - ts.y) * 0.5f), ImGui::GetColorU32(col), text);
    PopFont();
    ImGui::Dummy(ImVec2(w, lineH));
}

void DiffCountPills(int added, int removed) {
    char a[24], r[24];
    std::snprintf(a, sizeof(a), "+%d", added);
    std::snprintf(r, sizeof(r), "-%d", removed);
    Pill(a, pal::Success);
    ImGui::SameLine(0, Px(4));
    Pill(r, pal::Danger);
}

struct BannerStack {
    ImVec4 accent;
    bool open;
};
static std::vector<BannerStack> g_banners;

bool BeginBanner(const char* id, ImVec4 accent, ImVec4 bg, const char* icon) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, bg);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, Px(6));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, Px(14, 9));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.0f);
    const bool open = ImGui::BeginChild(id, ImVec2(0, 0), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding,
                                        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    g_banners.push_back({accent, open});
    if (open) {
        ImGui::TextColored(accent, "%s", icon);
        ImGui::SameLine(0, Px(8));
        ImGui::BeginGroup();
    }
    return open;
}

void EndBanner() {
    const BannerStack b = g_banners.empty() ? BannerStack{pal::Accent, false} : g_banners.back();
    if (!g_banners.empty()) g_banners.pop_back();
    const ImVec4 accent = b.accent;
    if (b.open) ImGui::EndGroup();
    const ImVec2 wp = ImGui::GetWindowPos();
    const ImVec2 ws = ImGui::GetWindowSize();
    ImGui::GetWindowDrawList()->AddRectFilled(wp, ImVec2(wp.x + Px(3), wp.y + ws.y), ImGui::GetColorU32(accent), Px(6),
                                              ImDrawFlags_RoundCornersLeft);
    ImGui::EndChild();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor();
}

void EmptyState(const AppState& st, const char* icon, const char* title, const char* text) {
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const ImVec2 start = ImGui::GetCursorPos();
    ImGui::PushFont(nullptr, 32.0f);
    const ImVec2 is = ImGui::CalcTextSize(icon);
    ImGui::PopFont();
    PushBold(st);
    const ImVec2 tsz = ImGui::CalcTextSize(title);
    PopFont();
    const ImVec2 xs = ImGui::CalcTextSize(text);
    const float gap = Px(8);
    const float total = is.y + gap + tsz.y + Px(4) + xs.y;
    float y = start.y + std::max(0.0f, (avail.y - total) * 0.42f);
    auto centerX = [&](float w) { return start.x + std::max(0.0f, (avail.x - w) * 0.5f); };
    ImGui::SetCursorPos(ImVec2(centerX(is.x), y));
    ImGui::PushFont(nullptr, 32.0f);
    ImGui::TextColored(pal::TextDisabled, "%s", icon);
    ImGui::PopFont();
    y += is.y + gap;
    ImGui::SetCursorPos(ImVec2(centerX(tsz.x), y));
    PushBold(st);
    ImGui::TextUnformatted(title);
    PopFont();
    y += tsz.y + Px(4);
    ImGui::SetCursorPos(ImVec2(centerX(xs.x), y));
    TextMuted(text);
}

void SkeletonRows(int n) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float w = ImGui::GetContentRegionAvail().x;
    const float h = ImGui::GetTextLineHeight() * 0.7f;
    const float rowH = ImGui::GetTextLineHeight() + Px(8);
    static const float kWidths[] = {0.62f, 0.45f, 0.71f, 0.38f, 0.55f};
    const float pulse = 0.75f + 0.25f * std::sin(static_cast<float>(ImGui::GetTime()) * 3.0f);
    for (int i = 0; i < n; ++i) {
        ImVec2 p = ImGui::GetCursorScreenPos();
        const float y = p.y + (rowH - h) * 0.5f;
        const ImU32 col = ImGui::GetColorU32(WithAlpha(pal::Skeleton, pulse));
        dl->AddRectFilled(ImVec2(p.x + Px(4), y), ImVec2(p.x + Px(4) + h, y + h), col, Px(3));
        dl->AddRectFilled(ImVec2(p.x + Px(12) + h, y), ImVec2(p.x + Px(12) + h + (w - h - Px(16)) * kWidths[i % 5], y + h),
                          col, Px(3));
        ImGui::Dummy(ImVec2(w, rowH));
    }
}

bool DimLayer(const char* id, bool bringToFront) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);
    ImGui::SetNextWindowViewport(vp->ID);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, pal::ModalDim);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove |
                                   ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus;
    ImGui::Begin(id, nullptr, flags);
    if (bringToFront) ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    const bool clicked = ImGui::IsWindowHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    ImGui::End();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    return clicked;
}

void TooltipWithShortcut(const char* text, const char* shortcut) {
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) return;
    if (!ImGui::BeginTooltip()) return;
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 30.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    if (shortcut && *shortcut) {
        ImGui::TextColored(pal::TextMuted, "%s", shortcut);
    }
    ImGui::EndTooltip();
}

}  // namespace ui
}  // namespace gitp4

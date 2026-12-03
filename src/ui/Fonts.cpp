// Embedded fonts: Inter Regular + SemiBold (UI), JetBrains Mono (diff / log), Lucide (icons,
// merged into both Inter fonts). Same fonts on every platform.
//
// Sources (see third_party/fonts/LICENSE-*.txt):
//   Inter 4.1            https://github.com/rsms/inter                (SIL OFL 1.1)
//   JetBrains Mono 2.304 https://github.com/JetBrains/JetBrainsMono   (SIL OFL 1.1)
//   Lucide 1.87.0        https://lucide.dev (npm lucide-static)       (ISC)
//   IconsLucide.h        https://github.com/juliettef/IconFontCppHeaders (zlib)
// The .h files were generated with third_party/imgui/misc/fonts/binary_to_compressed_c.cpp -u32.
// They are only included here, so the large arrays compile exactly once.
#include <cstdio>

#include "imgui.h"
#include "ui/UiCommon.h"

#include "../../third_party/fonts/InterRegular.h"
#include "../../third_party/fonts/InterSemiBold.h"
#include "../../third_party/fonts/JetBrainsMonoRegular.h"
#include "../../third_party/fonts/Lucide.h"

namespace gitp4 {
namespace ui {

// The Lucide font covers U+E038..U+E8D2 (newer than ICON_MAX_LC in the generated header).
static const ImWchar kIconRanges[] = {static_cast<ImWchar>(ICON_MIN_LC), static_cast<ImWchar>(0xE8D2), 0};

static void MergeIcons(ImFontAtlas* atlas) {
    ImFontConfig cfg;
    cfg.MergeMode = true;
    cfg.PixelSnapH = true;
    cfg.GlyphMinAdvanceX = 16.0f;   // icons line up in columns
    cfg.GlyphOffset = ImVec2(0.0f, 2.0f);
    cfg.ExtraSizeScale = 1.05f;
    cfg.FontDataOwnedByAtlas = true;
    std::snprintf(cfg.Name, sizeof(cfg.Name), "Lucide");
    atlas->AddFontFromMemoryCompressedTTF(Lucide_compressed_data, static_cast<int>(Lucide_compressed_size), kFontBase,
                                          &cfg, kIconRanges);
}

static ImFont* AddInter(ImFontAtlas* atlas, const unsigned int* data, unsigned int size, const char* name) {
    ImFontConfig cfg;
    std::snprintf(cfg.Name, sizeof(cfg.Name), "%s", name);
    cfg.GlyphExcludeRanges = kIconRanges;  // Inter has its own private-use glyphs there: icons win
    ImFont* f = atlas->AddFontFromMemoryCompressedTTF(data, static_cast<int>(size), kFontBase, &cfg);
    if (f) MergeIcons(atlas);
    return f;
}

void LoadFonts(AppState& st) {
    ImGuiIO& io = ImGui::GetIO();
    ImFontAtlas* atlas = io.Fonts;
    // A tool may have added its own fonts already: keep them, only fill what's missing.
    if (atlas->Fonts.empty()) AddInter(atlas, InterRegular_compressed_data, InterRegular_compressed_size, "Inter");
    if (!st.boldFont)
        st.boldFont = AddInter(atlas, InterSemiBold_compressed_data, InterSemiBold_compressed_size, "Inter SemiBold");
    if (!st.monoFont) {
        ImFontConfig cfg;
        std::snprintf(cfg.Name, sizeof(cfg.Name), "JetBrains Mono");
        st.monoFont = atlas->AddFontFromMemoryCompressedTTF(JetBrainsMonoRegular_compressed_data,
                                                            static_cast<int>(JetBrainsMonoRegular_compressed_size),
                                                            kFontMono, &cfg);
    }
    io.FontDefault = atlas->Fonts.empty() ? nullptr : atlas->Fonts[0];
}

void PushBold(const AppState& st, float size) {
    ImGui::PushFont(st.boldFont, size);  // nullptr font = keep current font
}

void PushMono(const AppState& st, float size) { ImGui::PushFont(st.monoFont, size); }

void PushSmall(float size) { ImGui::PushFont(nullptr, size); }

void PopFont() { ImGui::PopFont(); }

}  // namespace ui
}  // namespace gitp4

// Windows のタイトルバーをスキンに合わせる（仕様書 2.50）。Windows 11 では色も変える。Windows 10 では暗いか明るいかだけ。効かない版では何も起きない
#pragma once

#include <JuceHeader.h>

#if JUCE_WINDOWS
#include <windows.h>
#include <dwmapi.h>

#include "ui/Theme.h"

#pragma comment(lib, "dwmapi.lib")

namespace unleashing {

inline void tintTitleBar(juce::Component& window)
{
    auto* peer = window.getPeer();
    if (peer == nullptr)
        return;
    auto* hwnd = static_cast<HWND>(peer->getNativeHandle());
    if (hwnd == nullptr)
        return;
    constexpr DWORD kUseDarkMode = 20;     // DWMWA_USE_IMMERSIVE_DARK_MODE
    constexpr DWORD kCaptionColour = 35;   // DWMWA_CAPTION_COLOR
    constexpr DWORD kTextColour = 36;      // DWMWA_TEXT_COLOR
    constexpr COLORREF kDefault = 0xFFFFFFFF;
    const auto& style = ui::skinStyle();
    const BOOL dark = style.darkTitleBar ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, kUseDarkMode, &dark, sizeof(dark));
    const auto toRef = [](juce::Colour c) { return RGB(c.getRed(), c.getGreen(), c.getBlue()); };
    // クラシックは Windows のまま
    const COLORREF caption = style.gradientRing ? kDefault : toRef(ui::colour::window);
    const COLORREF text = style.gradientRing ? kDefault : toRef(ui::colour::text);
    DwmSetWindowAttribute(hwnd, kCaptionColour, &caption, sizeof(caption));
    DwmSetWindowAttribute(hwnd, kTextColour, &text, sizeof(text));
}

} // namespace unleashing
#else
namespace unleashing {
inline void tintTitleBar(juce::Component&) {}
}
#endif

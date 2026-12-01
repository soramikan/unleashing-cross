// 画面の配色と文字（仕様書 10.1・2.50）。寸法は承認された見本 mock.html の値に揃える。
// スキンは色の表と形の設定の組。増やすときは skinTable() に 1 行足して、色の関数を 1 つ書くだけでよい。
#pragma once

#include <JuceHeader.h>

#include "../Lang.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <unordered_map>
#include <vector>

namespace unleashing::ui {

// 色の名前。画面はこの名前だけを使う。決め打ちの色を書かない
#define UNLEASHING_SKIN_COLOURS(X) \
    X(outside) X(window) X(top) X(bottom) X(frame) X(sep) X(text) X(muted) X(off) X(onOff) X(track) X(meterTrack) \
    X(pointer) X(capTop) X(capBottom) X(capEdge) X(capFill) X(capLine) X(knobBottom) X(red) X(warnText) X(warnBg) X(warnBorder) \
    X(lampOn) X(lampOff) X(addText) X(addBg) X(addEdge) X(offRow) X(g1) X(g2) X(g3) X(m1) X(m2) X(m3) X(accent) X(onAccent) \
    X(box) X(boxEdge) X(buttonEdge) X(gapLine) X(monitorOn) X(monitorOnText) X(monitorBar) X(bullet) X(swatchNone) X(filterBg) X(filterEdge) \
    X(noteBg) X(noteEdge) X(scroll) X(rail) X(railEdge) X(thumbTop) X(thumbBottom) X(thumbEdge) X(thumbLine) X(barTop) X(barBottom) X(barEdge) \
    X(faderBoxTop) X(faderBoxBottom) X(faderBoxEdge) X(pill) X(popup) X(blockedBg) X(blockedText) X(scrim) X(berry) X(leaf) X(accentEdge) X(barBox) X(barBoxEdge) \
    X(addColumnBg) X(meter1) X(meter2) X(meter3) X(autoGainOn) X(autoGainOnText)

namespace colour {
#define X(name) inline juce::Colour name;
UNLEASHING_SKIN_COLOURS(X)
#undef X
} // namespace colour

// 色の表
struct SkinPalette {
#define X(name) std::uint32_t name = 0;
    UNLEASHING_SKIN_COLOURS(X)
#undef X
};

// 形の設定。色だけでは表せない違い
struct SkinStyle {
    enum class Cap { Classic, Bar, Heart };   // フェーダーのつまみ
    bool gradientRing = true;      // 窓とモニターの枠を 3 色のグラデーションにする
    bool gradientAccent = true;    // 押したボタンを 3 色のグラデーションにする
    bool flatRows = false;         // VST の行を箱にせず線で区切る
    bool segmentedMeters = true;   // メーターを点の並びにする
    bool roundThumb = false;       // モニターのつまみを丸にする
    bool heartSwatch = false;      // 名前の前の印をハートにする
    bool strawberries = false;     // いちごの飾り
    bool monoValues = false;       // 音量の数字を等幅にする
    bool valuePill = false;        // 音量の数字を丸い箱に入れる。false で monoValues なら箱なし
    bool faderBox = false;         // フェーダーとメーターを箱に入れる
    bool valueLine = false;        // 音量の数字の上に線を引く
    bool scaleTicks = false;       // 目盛りの線を描く
    bool monitorBar = false;       // モニターのボタンの左に細い棒を出す
    bool dashedAdd = true;         // ＋ のボタンを点線にする
    bool darkTitleBar = false;     // Windows のタイトルバーを暗くする
    bool accentVertical = false;   // 押したボタンを上から下へ m1 → m3 で塗る（gradientAccent が false のとき）
    bool valueBlack = false;       // 音量の数字を黒い箱（colour::pill）に白い字で出す
    bool paperGrain = false;       // 窓と列の背景に紙のような細かいざらつきを敷く
    float meterOn = 5.0f;          // 点の長さ
    float meterGap = 2.0f;         // 点の間
    float boxRound = 1.0f;         // 箱の角の丸みの倍率
    float panelRadius = 10.0f;
    Cap cap = Cap::Classic;
};

struct Skin {
    const char* id;     // 設定に残す名前。変えない
    const char* name;   // 画面の名前
    SkinPalette (*palette)();
    SkinStyle (*style)();
};

inline SkinPalette classicPalette()
{
    SkinPalette p;
    p.outside = 0xFFDDE2EA; p.window = 0xFFEEF1F6; p.top = 0xFFFBFCFE; p.bottom = 0xFFF0F2F6; p.frame = 0xFFD5DAE2; p.sep = 0xFFDDE1E8;
    p.text = 0xFF2B3340; p.muted = 0xFF6F7886; p.off = 0xFF5B6472; p.onOff = 0xFFFFFFFF; p.track = 0xFFE4E7EC; p.meterTrack = 0xFFE4E7EC;
    p.pointer = 0xFF2F3B52; p.capTop = 0xFFFFFFFF; p.capBottom = 0xFFDDE2E9; p.capEdge = 0xFFAEB6C2; p.capFill = 0xFFDDE2E9; p.capLine = 0xFF2F3B52; p.knobBottom = 0xFFE4E8EE;
    p.red = 0xFFE5484D; p.warnText = 0xFF9B2C31; p.warnBg = 0xFFFDECEC; p.warnBorder = 0xFFF3B9BB; p.lampOn = 0xFF2FBF71; p.lampOff = 0xFFAEB6C2;
    p.addText = 0xFF5C49B8; p.addBg = 0xFFFBFAFF; p.addEdge = 0xFFB79CF6; p.offRow = 0xFFF5F6F9;
    p.g1 = 0xFF74E0F4; p.g2 = 0xFFB79CF6; p.g3 = 0xFFF2A5EE; p.m1 = 0xFF55C6DE; p.m2 = 0xFF8E70E8; p.m3 = 0xFFD876D2; p.accent = 0xFF8E70E8; p.onAccent = 0xFFFFFFFF;
    p.box = 0xFFFFFFFF; p.boxEdge = 0xFFD5DAE2; p.buttonEdge = 0xFFD5DAE2; p.gapLine = 0xFFFFFFFF;
    p.monitorOn = 0xFF8E70E8; p.monitorOnText = 0xFFFFFFFF; p.monitorBar = 0x00000000; p.bullet = 0xFF8E70E8; p.swatchNone = 0xFFC5CBD5;
    p.filterBg = 0xFFF4F1FE; p.filterEdge = 0x8CB79CF6; p.noteBg = 0xFFF4F1FD; p.noteEdge = 0xFFDCD3F7; p.scroll = 0xFFAEB6C2;
    p.rail = 0xFFE4E7EC; p.railEdge = 0xFFD5DAE2; p.thumbTop = 0xFFFFFFFF; p.thumbBottom = 0xFFDDE2E9; p.thumbEdge = 0xFFAEB6C2; p.thumbLine = 0xFF2F3B52;
    p.barTop = 0xFFFBFCFE; p.barBottom = 0xFFF0F2F6; p.barEdge = 0xFFD5DAE2;
    p.faderBoxTop = 0x00000000; p.faderBoxBottom = 0x00000000; p.faderBoxEdge = 0x00000000; p.pill = 0xFFFFFFFF;
    p.popup = 0xFFFFFFFF; p.blockedBg = 0xFFE9ECF1; p.blockedText = 0xFFA4ABB6; p.scrim = 0x472B3340; p.berry = 0xFFE5909F; p.leaf = 0xFF7FAE86;
    p.accentEdge = 0x00000000; p.barBox = 0xFFFFFFFF; p.barBoxEdge = 0xFFD5DAE2;
    p.autoGainOn = 0xFFF6D34A; p.autoGainOnText = 0xFF2B2410;   // 音量の自動調整が ON の「設定」（仕様書 2.125）
    return p;
}

inline SkinStyle classicStyle() { return {}; }

// デフォルト：白と灰色に琥珀の 1 色。枠と影を減らした平らな形。
// v1.00 の後に前の「モダン」と入れ替えた（仕様書 2.135・2026-11-20）。設定に残る名前 default はこの見た目になる
inline SkinPalette defaultPalette()
{
    SkinPalette p = classicPalette();
    p.outside = 0xFFCFD1D0; p.window = 0xFFE8EBEA; p.top = 0xFFFEFEFE; p.bottom = 0xFFFEFEFE; p.frame = 0xFFF0F1F0; p.sep = 0xFFE8EAE9;
    p.text = 0xFF1F2626; p.muted = 0xFF636A69; p.off = 0xFF344146; p.track = 0xFFD9DEDC; p.meterTrack = 0xFFDFE2E1;
    p.pointer = 0xFF2B3033; p.capTop = 0xFFF8F9F9; p.capBottom = 0xFFD9DDDC; p.capEdge = 0xFF9DA4A4; p.capFill = 0xFF475253; p.capLine = 0xFFFFFFFF;
    p.red = 0xFFAF3C31; p.warnText = 0xFFA33A2E; p.warnBg = 0xFFFBEDEB; p.warnBorder = 0xFFEBC3BD; p.lampOn = 0xFF369C6C; p.lampOff = 0xFFADB3B2;
    p.addText = 0xFF4A5251; p.addBg = 0xFFF1F3F2; p.addEdge = 0x00000000; p.offRow = 0xFFF3F5F5;
    p.g1 = 0xFFC98A22; p.g2 = 0xFFDBA241; p.g3 = 0xFFE6B85F; p.m1 = 0xFFF6CB7F; p.m2 = 0xFFF6CB7F; p.m3 = 0xFFF6CB7F; p.accent = 0xFFF6CB7F; p.onAccent = 0xFF4A3412;
    p.box = 0xFFF3F5F5; p.boxEdge = 0x00000000; p.buttonEdge = 0x00000000; p.gapLine = 0xFFFEFEFE;
    p.monitorOn = 0xFFFFEDCE; p.monitorOnText = 0xFF4A3412; p.monitorBar = 0xFFA57629; p.bullet = 0xFFA97628; p.swatchNone = 0xFFA97628;
    p.filterBg = 0xFFF6F7F6; p.filterEdge = 0xFFEBCB94; p.noteBg = 0xFFFFF5E3; p.noteEdge = 0xFFF0DDBB; p.scroll = 0xFF5C676C;
    p.rail = 0xFFC8CFCD; p.railEdge = 0xFFC8CFCD; p.thumbTop = 0xFFB4BAB9; p.thumbBottom = 0xFF7F8786; p.thumbEdge = 0xFF6B7372; p.thumbLine = 0xFFF4F5F5;
    p.barTop = 0xFFF9F9F9; p.barBottom = 0xFFF9F9F9; p.barEdge = 0xFFE2E7E5;
    p.pill = 0xFFFEFEFE; p.popup = 0xFFFEFEFE; p.blockedBg = 0xFFECEEED; p.blockedText = 0xFFA3A9A8; p.scrim = 0x471F2626;
    p.barBox = 0xFFFEFEFE; p.barBoxEdge = 0xFFDBDDDC;
    p.autoGainOn = 0xFFF3CC3C;
    return p;
}

inline SkinStyle defaultStyle()
{
    SkinStyle s;
    s.gradientRing = false; s.gradientAccent = false; s.flatRows = true; s.monoValues = true; s.valueLine = true; s.scaleTicks = true; s.monitorBar = true; s.dashedAdd = false;
    s.cap = SkinStyle::Cap::Bar;
    s.meterOn = 4.0f; s.meterGap = 1.5f;
    return s;
}

// カワイイ：桃色といちご。丸い形
inline SkinPalette kawaiiPalette()
{
    SkinPalette p = classicPalette();
    p.outside = 0xFFE9BCC7; p.window = 0xFFFBDDE3; p.top = 0xFFFFFBFB; p.bottom = 0xFFFFF4F1; p.frame = 0xFFE7CBD0; p.sep = 0xFFF7DFE3;
    p.text = 0xFF4D3138; p.muted = 0xFF7E5D64; p.off = 0xFF985368; p.track = 0xFFF3D5D8; p.meterTrack = 0xFFEBD3DA;
    p.pointer = 0xFF792B3D; p.capTop = 0xFFFFF1F3; p.capBottom = 0xFFF7C6CF; p.capEdge = 0xFFD98DA0; p.capFill = 0xFFF0B3BF; p.capLine = 0xFFC4576F;
    p.red = 0xFFBD3E56; p.warnText = 0xFFA0344C; p.warnBg = 0xFFFDE6EA; p.warnBorder = 0xFFF2B8C4; p.lampOn = 0xFF508D69; p.lampOff = 0xFFCFB4BA;
    p.addText = 0xFF8F4A5C; p.addBg = 0xFFFAE7EC; p.addEdge = 0x00000000; p.offRow = 0xFFFFF4F1;
    p.g1 = 0xFFE17E94; p.g2 = 0xFFE68D93; p.g3 = 0xFFEB9D93; p.m1 = 0xFFF2A6B7; p.m2 = 0xFFF2A6B7; p.m3 = 0xFFF2A6B7; p.accent = 0xFFF2A6B7; p.onAccent = 0xFF652234;
    p.box = 0xFFFFF4F1; p.boxEdge = 0x00000000; p.buttonEdge = 0xFFEFC3CC; p.gapLine = 0xFFFFF0F2;
    p.monitorOn = 0xFFF5AEBD; p.monitorOnText = 0xFF652234; p.monitorBar = 0x00000000; p.bullet = 0xFFC76178; p.swatchNone = 0xFFC76178;
    p.filterBg = 0xFFFFF4F1; p.filterEdge = 0xFFEDB4C1; p.noteBg = 0xFFFFEEF1; p.noteEdge = 0xFFF5CBD4; p.scroll = 0xFFC7768A;
    p.rail = 0xFFD6ABB5; p.railEdge = 0xFFD6ABB5; p.thumbTop = 0xFFFDEFF2; p.thumbBottom = 0xFFF8B1C2; p.thumbEdge = 0xFFE59AAB; p.thumbLine = 0xFFE59AAB;
    p.barTop = 0xFFFFF0EF; p.barBottom = 0xFFFFE8E9; p.barEdge = 0xFFF4D3D7;
    p.faderBoxTop = 0xFFFFF1F2; p.faderBoxBottom = 0xFFF9DDE4; p.faderBoxEdge = 0xFFF0C8D1; p.pill = 0xFFFBE5E9;
    p.popup = 0xFFFFFBFB; p.blockedBg = 0xFFF8E7EA; p.blockedText = 0xFFC9A9B0; p.scrim = 0x474D3138; p.berry = 0xFFE9A0AE; p.leaf = 0xFF86AE86;
    p.accentEdge = 0xFFE48FA2; p.barBox = 0xFFFFFAF5; p.barBoxEdge = 0xFFE6CDD2;
    p.autoGainOn = 0xFFF7D564; p.autoGainOnText = 0xFF4D3138;
    return p;
}

inline SkinStyle kawaiiStyle()
{
    SkinStyle s;
    s.gradientRing = false; s.gradientAccent = false; s.flatRows = true; s.roundThumb = true; s.heartSwatch = true; s.strawberries = true; s.monoValues = true; s.valuePill = true;
    s.faderBox = true; s.scaleTicks = true; s.dashedAdd = false; s.boxRound = 1.6f; s.panelRadius = 13.0f;
    s.cap = SkinStyle::Cap::Heart;
    s.meterOn = 4.0f; s.meterGap = 1.5f;
    return s;
}

// ダーク：紺色に青緑。メーターは 1 本の棒
inline SkinPalette darkPalette()
{
    SkinPalette p = classicPalette();
    p.outside = 0xFF2F3E4E; p.window = 0xFF182334; p.top = 0xFF1F2F40; p.bottom = 0xFF1F2C3C; p.frame = 0xFF263546; p.sep = 0xFF2E3D4C;
    p.text = 0xFFC8D3DC; p.muted = 0xFF9AA9BB; p.off = 0xFF3C5060; p.onOff = 0xFFD6DCE0; p.track = 0xFF34475A; p.meterTrack = 0xFF3C515C;
    p.pointer = 0xFFD8E2E8; p.capTop = 0xFF72858F; p.capBottom = 0xFF5F7480; p.capEdge = 0xFF708A96; p.capFill = 0xFF647D89; p.capLine = 0xFFD8E2E8; p.knobBottom = 0xFF2A3A49;
    p.red = 0xFFC4616F; p.warnText = 0xFFE3A3AE; p.warnBg = 0xFF3A2A35; p.warnBorder = 0xFF6B4553; p.lampOn = 0xFF7DA699; p.lampOff = 0xFF5B6B78;
    p.addText = 0xFFB4C3CE; p.addBg = 0xFF253544; p.addEdge = 0x00000000; p.offRow = 0xFF253544;
    p.g1 = 0xFF84AAB0; p.g2 = 0xFF88AEB3; p.g3 = 0xFF8AB0B5; p.m1 = 0xFF2A4754; p.m2 = 0xFF2A4754; p.m3 = 0xFF2A4754; p.accent = 0xFF2A4754; p.onAccent = 0xFFB9D5DF;
    p.box = 0xFF2A3A49; p.boxEdge = 0x00000000; p.buttonEdge = 0x00000000; p.gapLine = 0x00000000;
    p.monitorOn = 0xFF2A4754; p.monitorOnText = 0xFFB9D5DF; p.monitorBar = 0xFF84A9B4; p.bullet = 0xFF83AAB4; p.swatchNone = 0xFF83AAB4;
    p.filterBg = 0xFF223241; p.filterEdge = 0xFF3F5668; p.noteBg = 0xFF263A4A; p.noteEdge = 0xFF3C5262; p.scroll = 0xFF6F8690;
    p.rail = 0xFF465B68; p.railEdge = 0xFF465B68; p.thumbTop = 0xFF5F7886; p.thumbBottom = 0xFF4A6270; p.thumbEdge = 0xFF708A96; p.thumbLine = 0xFFD8E2E8;
    p.barTop = 0xFF243443; p.barBottom = 0xFF233241; p.barEdge = 0xFF344453;
    p.faderBoxTop = 0xFF1B2937; p.faderBoxBottom = 0xFF1B2937; p.faderBoxEdge = 0x00000000; p.pill = 0xFF1F2C3C;
    p.popup = 0xFF223040; p.blockedBg = 0xFF263342; p.blockedText = 0xFF6C7C8A; p.scrim = 0x66000000;
    p.barBox = 0xFF2C3C4B; p.barBoxEdge = 0xFF40505F;
    p.autoGainOn = 0xFFD9B640; p.autoGainOnText = 0xFF1B1A12;
    return p;
}

inline SkinStyle darkStyle()
{
    SkinStyle s;
    s.gradientRing = false; s.gradientAccent = false; s.flatRows = true; s.segmentedMeters = false; s.monoValues = true; s.faderBox = true; s.valueLine = true; s.scaleTicks = true;
    s.monitorBar = true; s.dashedAdd = false; s.darkTitleBar = true;
    s.cap = SkinStyle::Cap::Bar;
    return s;
}

// モダン：ベージュの紙に琥珀色。メーターは緑（仕様書 2.60・ゆるいこの見本の画像の色）。
// v0.32 から v1.00 までの「デフォルト」。v1.00 の後に入れ替えた（仕様書 2.135）。設定に残る名前 modern はこの見た目になる
inline SkinPalette modernPalette()
{
    SkinPalette p = classicPalette();
    p.outside = 0xFFBDB8B2; p.window = 0xFFDCD6D2; p.top = 0xFFDCD6D2; p.bottom = 0xFFDCD6D2; p.frame = 0xFF9C9691; p.sep = 0xFFADAAA2;
    p.text = 0xFF191715; p.muted = 0xFF5A544F; p.off = 0xFF2B2B2B; p.onOff = 0xFFFFFFFF; p.track = 0xFFA6A39B; p.meterTrack = 0xFF827E79;
    p.pointer = 0xFF262422; p.capTop = 0xFFECE8E3; p.capBottom = 0xFFC7C4BC; p.capEdge = 0xFF625C57; p.capFill = 0xFFC7C4BC; p.capLine = 0xFF262422; p.knobBottom = 0xFFE5E1DC;
    p.red = 0xFFBB4A2B; p.warnText = 0xFFA33A21; p.warnBg = 0xFFF2DED6; p.warnBorder = 0xFFD9A795; p.lampOn = 0xFF5BB215; p.lampOff = 0xFFA6A39B;
    p.addText = 0xFF2B261E; p.addBg = 0xFFE9D0A6; p.addEdge = 0xFF8B7755; p.addColumnBg = 0xFFDCD8D3; p.offRow = 0xFFDDD9D4;
    p.g1 = 0xFFE8C186; p.g2 = 0xFFE6BC7B; p.g3 = 0xFFDFB679; p.m1 = 0xFFEECA8E; p.m2 = 0xFFE7BF81; p.m3 = 0xFFDFB679; p.accent = 0xFFE7BF81; p.onAccent = 0xFF1F1A12;
    p.meter1 = 0xFF5BAE1E; p.meter2 = 0xFF6AA634; p.meter3 = 0xFF6AA634;
    p.box = 0xFFE5E1DC; p.boxEdge = 0xFFA5A09A; p.buttonEdge = 0xFF8F8B85; p.gapLine = 0xFFDCD6D2;
    p.monitorOn = 0xFFE7BF81; p.monitorOnText = 0xFF1F1A12; p.monitorBar = 0x00000000; p.bullet = 0xFF716D67; p.swatchNone = 0xFF878380;
    p.filterBg = 0xFFE5E1DC; p.filterEdge = 0xFFA5A09A; p.noteBg = 0xFFE9DFCB; p.noteEdge = 0xFFCDBD9E; p.scroll = 0xFF8A8781;
    p.rail = 0xFF6E6A67; p.railEdge = 0xFF5D5954; p.thumbTop = 0xFFF2EEE9; p.thumbBottom = 0xFFDDD9D4; p.thumbEdge = 0xFF645E59; p.thumbLine = 0xFF262422;
    p.barTop = 0xFFDCD7D3; p.barBottom = 0xFFDCD7D3; p.barEdge = 0xFF98958F;
    p.pill = 0xFF1C1E1F; p.popup = 0xFFE9E5E0; p.blockedBg = 0xFFD9D6D0; p.blockedText = 0xFF6F6C66; p.scrim = 0x472B2620;
    p.accentEdge = 0xFF8F7247; p.barBox = 0xFFE5E1DC; p.barBoxEdge = 0xFFA5A09A;
    p.autoGainOn = 0xFFF2CF3A; p.autoGainOnText = 0xFF1F1A12;
    return p;
}

inline SkinStyle modernStyle()
{
    SkinStyle s;
    s.gradientRing = false; s.gradientAccent = false; s.accentVertical = true; s.valueBlack = true; s.paperGrain = true;
    s.panelRadius = 12.0f;
    return s;
}

// スキンの一覧（仕様書 2.50）。設定の欄はこの順に並ぶ。増やすときはここへ足す
inline const std::vector<Skin>& skinTable()
{
    static const std::vector<Skin> table = {
        {"default", "デフォルト", defaultPalette, defaultStyle},
        {"modern", "モダン", modernPalette, modernStyle},
        {"kawaii", "カワイイ", kawaiiPalette, kawaiiStyle},
        {"classic", "クラシック", classicPalette, classicStyle},
        {"dark", "ダーク", darkPalette, darkStyle},
    };
    return table;
}

// スキンパックの画像（仕様書 2.105・プレミアムスキンパック 2.106）。読み込んだスキンパックだけが持つ
struct SkinImage {
    juce::Image image;
    juce::Image image2x;           // 2 倍の絵（file2x・2.106）。表示の倍率が 1.5 以上のときに使う
    int slice[4] = {0, 0, 0, 0};   // 9 分割の左・上・右・下（100 % の px）。全部 0 なら全体を伸ばす
    int outset[4] = {0, 0, 0, 0};  // 部品より外へ描く幅（光と影・2.106）。上の帯・列・小窓だけが使う
    enum class Mode { Cover, Stretch, Tile };
    Mode mode = Mode::Cover;       // window だけが使う
    bool hasText = false;          // 部品の上の文字の色（2.106）
    juce::Colour text;
};

// 飾り（仕様書 2.106）。窓・上の帯・列・小窓の地の上、部品の後ろに置く絵
struct SkinDecor {
    SkinImage art;
    juce::String on;          // window・topBar・column・column.種類・popup
    int anchor = 0;           // 0 左上 1 上 2 右上 3 左 4 真ん中 5 右 6 左下 7 下 8 右下
    float x = 0.0f, y = 0.0f;
    float width = 0.0f, height = 0.0f;   // 0 なら画像の大きさ（片方だけなら縦横比を保つ）
    float opacity = 1.0f;
};

// 差し替えられる部品の名前（2.105 の 12 か所＋2.106）と戻り先。戻り先も絵がなければ色で描く
struct SkinPartName {
    const char* name;
    const char* fallback;   // nullptr なら戻り先なし
};

inline const std::vector<SkinPartName>& skinPartTable()
{
    static const std::vector<SkinPartName> table = {
        {"window", nullptr}, {"topBar", nullptr}, {"column", nullptr},
        {"column.voice", "column"}, {"column.send", "column"}, {"column.input", "column"}, {"column.pad", "column"},
        {"column.bgm", "column"}, {"column.pc", "column"}, {"column.master", "column"}, {"column.monitor", "column"},
        {"popup", nullptr}, {"menu", "popup"},
        {"box", nullptr}, {"boxOn", nullptr}, {"button", "box"}, {"buttonOn", "boxOn"}, {"barBox", "box"},
        {"tab", "button"}, {"tabOn", "buttonOn"}, {"fold", "box"}, {"chip", "button"}, {"chipOn", "buttonOn"},
        {"select", "box"}, {"valueBox", "box"}, {"textField", "box"},
        {"addVst", nullptr}, {"addColumn", nullptr}, {"vstRow", "box"}, {"filterRow", nullptr},
        {"padRow", "box"}, {"padRowOn", "boxOn"}, {"songRow", "box"}, {"songRowOn", "boxOn"}, {"transport", "button"}, {"transportOn", "buttonOn"},
        {"mute", nullptr}, {"muteOn", nullptr}, {"muteSmall", "mute"}, {"muteSmallOn", "muteOn"},
        {"switchOn", nullptr}, {"switchOff", nullptr},
        {"monitorOn", "buttonOn"}, {"monitorOff", "button"}, {"monitorBlocked", nullptr},
        {"faderRail", nullptr}, {"faderCap", nullptr}, {"sliderTrack", nullptr}, {"sliderFill", nullptr}, {"thumb", nullptr},
        {"lampOn", nullptr}, {"lampOff", nullptr}, {"checkOn", nullptr}, {"checkOff", nullptr}, {"roundButton", "button"},
    };
    return table;
}

// 差し替えられる名前の一覧
inline const juce::StringArray& skinImageParts()
{
    static const juce::StringArray list = [] {
        juce::StringArray names;
        for (const auto& p : skinPartTable())
            names.add(p.name);
        return names;
    }();
    return list;
}

inline const char* skinFallbackOf(const juce::String& name)
{
    for (const auto& p : skinPartTable())
        if (name == p.name)
            return p.fallback;
    return nullptr;
}

// 状態の名前（2.106）。「名前.hover」などを書ける
inline const juce::StringArray& skinStateNames()
{
    static const juce::StringArray list{"hover", "down", "disabled"};
    return list;
}

// images に書ける名前か。部品の名前か、部品の名前＋「.hover」「.down」「.disabled」
inline bool isSkinImageKey(const juce::String& key)
{
    if (skinImageParts().contains(key))
        return true;
    const auto state = key.fromLastOccurrenceOf(".", false, false);
    return key.containsChar('.') && skinStateNames().contains(state) && skinImageParts().contains(key.upToLastOccurrenceOf(".", false, false));
}

// 今のスキンの画像。applySkin で入れ替える。読み込んだ一覧を読み直しても消えないように写しを持つ
inline std::map<juce::String, SkinImage>& skinImages()
{
    static std::map<juce::String, SkinImage> images;
    return images;
}

inline std::vector<SkinDecor>& skinDecor()
{
    static std::vector<SkinDecor> list;
    return list;
}

// 今のスキンが変わるたびに増える数。覚えた地を描き直すかどうかに使う
inline int& skinGeneration()
{
    static int generation = 0;
    return generation;
}

// 試験用：スキンの画像の表か飾りの一覧をたどった回数（最終チェック 1 回目の F11。画面のスレッドだけで数える）
inline int& skinScansForTest()
{
    static int scans = 0;
    return scans;
}

// その名前の絵（戻り先は見ない）
inline const SkinImage* skinPart(const char* name)
{
    const auto& images = skinImages();
    if (images.empty())
        return nullptr;
    const auto it = images.find(juce::String(name));
    return it != images.end() && it->second.image.isValid() ? &it->second : nullptr;
}

// 部品の地図（--skin-preview の map.png・2.106）。描いた部品と名前を覚える
struct SkinMapRecord {
    juce::Component::SafePointer<juce::Component> component;
    juce::String name;
    juce::Rectangle<float> area;   // 部品の中の場所
};

inline bool& skinMapRecording()
{
    static bool on = false;
    return on;
}

inline std::vector<SkinMapRecord>& skinMapRecords()
{
    static std::vector<SkinMapRecord> list;
    return list;
}

inline void noteSkinPart(const juce::Component* c, const juce::String& name, juce::Rectangle<float> area)
{
    if (skinMapRecording() && c != nullptr)
        skinMapRecords().push_back({const_cast<juce::Component*>(c), name, area});
}

// 部品の今の状態（2.106）。押せない・押している・乗せている
inline juce::String skinStateOf(const juce::Component& c)
{
    if (!c.isEnabled())
        return "disabled";
    if (c.isMouseOver(true) && c.isMouseButtonDown(true))
        return "down";
    if (c.isMouseOver(true))
        return "hover";
    return {};
}

// 名前から使う絵を決める。なければ戻り先をたどる。状態の絵は、見つかった名前に付いていれば使う（2.106）
inline const SkinImage* skinResolve(const juce::String& name, const juce::Component* c = nullptr, juce::String* used = nullptr)
{
    const auto& images = skinImages();
    if (images.empty())
        return nullptr;
    const auto state = c != nullptr ? skinStateOf(*c) : juce::String();
    for (juce::String n = name; n.isNotEmpty();) {
        const auto it = images.find(n);
        if (it != images.end() && it->second.image.isValid()) {
            if (state.isNotEmpty()) {
                for (const auto& tryState : state == "down" ? juce::StringArray{"down", "hover"} : juce::StringArray{state}) {
                    const auto st = images.find(n + "." + tryState);
                    if (st != images.end() && st->second.image.isValid()) {
                        if (used != nullptr)
                            *used = n + "." + tryState;
                        return &st->second;
                    }
                }
            }
            if (used != nullptr)
                *used = n;
            return &it->second;
        }
        const char* next = skinFallbackOf(n);
        n = next != nullptr ? juce::String(next) : juce::String();
    }
    return nullptr;
}

// 状態の絵があるスキンか。あるときだけ、マウスを乗せた・離したで描き直す（答えは skinHasStateImages が覚える）
inline bool scanSkinStateImages()
{
    ++skinScansForTest();
    for (const auto& [key, part] : skinImages())
        if (key.endsWith(".hover") || key.endsWith(".down"))
            return true;
    return false;
}

// 小数の倍率で 9 分割を 1 枚に合成した絵の控え（仕様書 2.149）
struct SkinSliceComposite {
    juce::Image source, image;
    std::array<int, 8> src{}, dst{};
};

// 9 分割の 9 つを、物理の画素の整数の境目にそろえて透明な 1 枚の絵に合成する（仕様書 2.149）。
// 9 つを別々に伸ばして描くと、125 % などでは境目が画素の途中に来て、隣どうしの縁がそれぞれ半透明になり、背景が細い線に透けた。
// sx・sy は元の絵の境目、dx・dy は描く場所の境目（論理の座標）。scale は物理の画素の倍率。画面を描くスレッドだけから呼ぶ
inline juce::Image composeSkinSlices(const juce::Image& source, const float* sx, const float* sy, const float* dx, const float* dy, float scale)
{
    std::array<int, 8> src{}, dst{};
    for (size_t i = 0; i < 4; ++i) {
        src[i] = juce::roundToInt(sx[i]);
        src[i + 4] = juce::roundToInt(sy[i]);
        dst[i] = juce::roundToInt((dx[i] - dx[0]) * scale);
        dst[i + 4] = juce::roundToInt((dy[i] - dy[0]) * scale);
    }
    const int width = juce::jmax(1, dst[3]), height = juce::jmax(1, dst[7]);
    dst[3] = width;
    dst[7] = height;
    // 控えは 128 枚・16 MB まで。使った控えは後ろへ移し、前（長く使っていないもの）から捨てる。スキンを替えたら全部捨てる
    static std::vector<SkinSliceComposite> cache;
    static int generation = -1;
    static juce::int64 cachedBytes = 0;
    if (generation != skinGeneration()) {
        cache.clear();
        cachedBytes = 0;
        generation = skinGeneration();
    }
    for (auto it = cache.begin(); it != cache.end(); ++it)
        if (it->source == source && it->src == src && it->dst == dst) {
            std::rotate(it, it + 1, cache.end());
            return cache.back().image;
        }
    juce::Image composed(juce::Image::ARGB, width, height, true);
    {
        juce::Graphics cg(composed);
        cg.setImageResamplingQuality(juce::Graphics::highResamplingQuality);
        for (size_t x = 0; x < 3; ++x)
            for (size_t y = 0; y < 3; ++y) {
                const int sw = src[x + 1] - src[x], sh = src[y + 5] - src[y + 4];
                const int dw = dst[x + 1] - dst[x], dh = dst[y + 5] - dst[y + 4];
                if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0)
                    continue;
                juce::Graphics::ScopedSaveState save(cg);
                cg.reduceClipRegion({dst[x], dst[y + 4], dw, dh});
                cg.drawImage(source, dst[x], dst[y + 4], dw, dh, src[x], src[y + 4], sw, sh);
            }
    }
    constexpr juce::int64 maxBytes = 16 * 1024 * 1024;
    const auto bytes = static_cast<juce::int64>(width) * height * 4;
    if (bytes <= maxBytes) {
        while (!cache.empty() && (cache.size() >= 128 || cachedBytes + bytes > maxBytes)) {
            cachedBytes -= static_cast<juce::int64>(cache.front().image.getWidth()) * cache.front().image.getHeight() * 4;
            cache.erase(cache.begin());
        }
        cache.push_back({source, composed, src, dst});
        cachedBytes += bytes;
    }
    return composed;
}

// 9 分割で描く（仕様書 2.105）。角はそのまま、辺と真ん中は伸ばす。描く場所が角より小さければ角も縮める。
// 表示の倍率が 1.5 以上で 2 倍の絵があれば、そちらを使う（2.106）。倍率が整数でないときは 1 枚に合成してから描く（2.149）
inline void drawNineSlice(juce::Graphics& g, const SkinImage& part, juce::Rectangle<float> r)
{
    if (r.isEmpty() || !part.image.isValid())
        return;
    const bool use2x = part.image2x.isValid() && g.getInternalContext().getPhysicalPixelScaleFactor() >= 1.5f;
    const auto& image = use2x ? part.image2x : part.image;
    const float k = use2x ? static_cast<float>(part.image2x.getWidth()) / static_cast<float>(juce::jmax(1, part.image.getWidth())) : 1.0f;
    const float iw = static_cast<float>(image.getWidth()), ih = static_cast<float>(image.getHeight());
    // 9 分割の幅は 100 % の px。2 倍の絵では絵の中の幅を倍にして、描く幅はそのまま
    const float l = static_cast<float>(part.slice[0]), t = static_cast<float>(part.slice[1]), rr = static_cast<float>(part.slice[2]), b = static_cast<float>(part.slice[3]);
    if (l + rr <= 0.0f && t + b <= 0.0f) {
        g.drawImage(image, r, juce::RectanglePlacement::stretchToFit);
        return;
    }
    const float sx = juce::jmin(1.0f, r.getWidth() / juce::jmax(1.0f, l + rr));
    const float sy = juce::jmin(1.0f, r.getHeight() / juce::jmax(1.0f, t + b));
    const float srcX[4] = {0.0f, l * k, iw - rr * k, iw};
    const float srcY[4] = {0.0f, t * k, ih - b * k, ih};
    const float dstX[4] = {r.getX(), r.getX() + l * sx, r.getRight() - rr * sx, r.getRight()};
    const float dstY[4] = {r.getY(), r.getY() + t * sy, r.getBottom() - b * sy, r.getBottom()};
    // 倍率が整数（100 %・200 %）なら今までどおり 9 つを描く。画素も今までと同じ
    const float scale = g.getInternalContext().getPhysicalPixelScaleFactor();
    if (std::abs(scale - std::round(scale)) > 0.001f) {
        g.drawImage(composeSkinSlices(image, srcX, srcY, dstX, dstY, scale), r, juce::RectanglePlacement::stretchToFit);
        return;
    }
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            const int x0 = juce::roundToInt(srcX[i]), y0 = juce::roundToInt(srcY[j]);
            const int sw = juce::roundToInt(srcX[i + 1]) - x0, sh = juce::roundToInt(srcY[j + 1]) - y0;
            const float dw = dstX[i + 1] - dstX[i], dh = dstY[j + 1] - dstY[j];
            if (sw <= 0 || sh <= 0 || dw <= 0.0f || dh <= 0.0f)
                continue;
            const auto piece = image.getClippedImage({x0, y0, sw, sh});
            g.drawImageTransformed(piece, juce::AffineTransform::scale(dw / static_cast<float>(sw), dh / static_cast<float>(sh)).translated(dstX[i], dstY[j]));
        }
}

// 縦横比を保って枠の真ん中に収める（つまみとランプ）
inline void drawSkinImageFitted(juce::Graphics& g, const SkinImage& part, juce::Rectangle<float> r)
{
    const bool use2x = part.image2x.isValid() && g.getInternalContext().getPhysicalPixelScaleFactor() >= 1.5f;
    g.drawImage(use2x ? part.image2x : part.image, r, juce::RectanglePlacement::centred);
}

// 画像があれば描いて true。なければ何もしないで false（呼ぶ側が色で描く）。c を渡すと状態の絵と部品の地図に使う
inline bool drawSkinPart(juce::Graphics& g, const char* name, juce::Rectangle<float> r, const juce::Component* c = nullptr)
{
    noteSkinPart(c, name, r);
    if (const auto* part = skinResolve(name, c)) {
        drawNineSlice(g, *part, r);
        return true;
    }
    return false;
}

// つまみの画像。縦横比を保って枠に収める
inline bool drawSkinPartFitted(juce::Graphics& g, const char* name, juce::Rectangle<float> r, const juce::Component* c = nullptr)
{
    noteSkinPart(c, name, r);
    if (const auto* part = skinResolve(name, c)) {
        drawSkinImageFitted(g, *part, r);
        return true;
    }
    return false;
}

// 溝の絵（faderRail・sliderTrack・sliderFill・2.106）。溝の向きに伸ばし、太さは絵の太さ（場所より太ければ場所の太さ）
inline bool drawSkinRail(juce::Graphics& g, const char* name, juce::Rectangle<float> area, bool vertical, const juce::Component* c = nullptr)
{
    noteSkinPart(c, name, area);
    const auto* part = skinResolve(name, c);
    if (part == nullptr)
        return false;
    if (vertical)
        drawNineSlice(g, *part, area.withSizeKeepingCentre(juce::jmin(area.getWidth(), static_cast<float>(part->image.getWidth())), area.getHeight()));
    else
        drawNineSlice(g, *part, area.withSizeKeepingCentre(area.getWidth(), juce::jmin(area.getHeight(), static_cast<float>(part->image.getHeight()))));
    return true;
}

// 部品の上の文字の色（2.106）。絵に "text" があればその色、なければ渡した色
inline juce::Colour skinText(const char* name, juce::Colour fallback, const juce::Component* c = nullptr)
{
    if (const auto* part = skinResolve(name, c); part != nullptr && part->hasText)
        return part->text;
    return fallback;
}

// 飾りを描く（2.106）。on が同じ飾りを area の中に置いて、area の外は切る
inline void drawSkinDecor(juce::Graphics& g, const juce::String& on, juce::Rectangle<float> area)
{
    const auto& list = skinDecor();
    if (list.empty())
        return;
    for (const auto& d : list) {
        if (d.on != on || !d.art.image.isValid())
            continue;
        const float iw = static_cast<float>(d.art.image.getWidth()), ih = static_cast<float>(d.art.image.getHeight());
        float w = d.width, h = d.height;
        if (w <= 0.0f && h <= 0.0f) {
            w = iw;
            h = ih;
        } else if (w <= 0.0f) {
            w = h * iw / juce::jmax(1.0f, ih);
        } else if (h <= 0.0f) {
            h = w * ih / juce::jmax(1.0f, iw);
        }
        const int col = d.anchor % 3, row = d.anchor / 3;
        const float ax = col == 0 ? area.getX() : col == 1 ? area.getCentreX() - w * 0.5f : area.getRight() - w;
        const float ay = row == 0 ? area.getY() : row == 1 ? area.getCentreY() - h * 0.5f : area.getBottom() - h;
        juce::Graphics::ScopedSaveState save(g);
        g.reduceClipRegion(area.getSmallestIntegerContainer());
        g.setOpacity(juce::jlimit(0.0f, 1.0f, d.opacity));
        const bool use2x = d.art.image2x.isValid() && g.getInternalContext().getPhysicalPixelScaleFactor() >= 1.5f;
        g.drawImage(use2x ? d.art.image2x : d.art.image, {ax + d.x, ay + d.y, w, h}, juce::RectanglePlacement::stretchToFit);
    }
}

inline bool skinDecorOn(const juce::String& prefix)
{
    ++skinScansForTest();
    for (const auto& d : skinDecor())
        if (d.on == prefix || d.on.startsWith(prefix + "."))
            return true;
    return false;
}

// 列の地を親（窓）が描くスキンか（2.106）。列の絵か列の飾りがあるとき。光を列の外へ出すため
inline bool scanSkinOwnsColumns()
{
    ++skinScansForTest();
    for (const auto& [key, part] : skinImages())
        if (key == "column" || key.startsWith("column."))
            return true;
    return skinDecorOn("column");
}

// 今のスキンの答え。画像と飾りは applySkin でしか替わらず、替えると skinGeneration が増えるので、増えたときだけ求め直す。
// 前は窓・列・モニターを描くたびに画像の表と飾りの一覧をたどり直していた（最終チェック 1 回目の F11）
struct SkinAnswers {
    int generation = -1;
    bool ownsColumns = false, ownsTopBar = false, hasBackdrop = false, hasStateImages = false;
};
inline const SkinAnswers& skinAnswers()
{
    static SkinAnswers a;
    if (a.generation != skinGeneration()) {
        a.ownsColumns = scanSkinOwnsColumns();
        a.ownsTopBar = skinPart("topBar") != nullptr || skinDecorOn("topBar");
        a.hasBackdrop = skinPart("window") != nullptr || skinDecorOn("window") || a.ownsTopBar || a.ownsColumns;
        a.hasStateImages = scanSkinStateImages();
        a.generation = skinGeneration();
    }
    return a;
}

inline bool skinOwnsColumns() { return skinAnswers().ownsColumns; }

// 上の帯の地を親（窓）が描くスキンか（2.106）
inline bool skinOwnsTopBar() { return skinAnswers().ownsTopBar; }

// 窓の地を覚えて描くスキンか（2.106）。窓・上の帯・列のどれかに絵か飾りがあるとき
inline bool skinHasBackdrop() { return skinAnswers().hasBackdrop; }

// 状態の絵があるスキンか（2.106）
inline bool skinHasStateImages() { return skinAnswers().hasStateImages; }

// 読み込んだスキン（仕様書 2.69）。組み込みの後に並ぶ。設定に残す名前は "file:" で始まる
struct ImportedSkin {
    juce::String id;         // "file:" + name
    juce::String name;       // ボタンに出す名前
    juce::String author;     // 作った人。ボタンに触れたときに出す
    juce::String fileName;   // 設定のフォルダの skins の中のファイルの名前
    SkinPalette palette;
    SkinStyle style;
    std::map<juce::String, SkinImage> images;   // スキンパックの画像（仕様書 2.105）。色だけのスキンは空
    std::vector<SkinDecor> decor;               // 飾り（仕様書 2.106）
};

inline std::vector<ImportedSkin>& importedSkins()
{
    static std::vector<ImportedSkin> list;
    return list;
}

inline int builtInSkinCount() { return static_cast<int>(skinTable().size()); }
inline int skinCount() { return builtInSkinCount() + static_cast<int>(importedSkins().size()); }
inline bool isImportedSkin(int index) { return index >= builtInSkinCount() && index < skinCount(); }
inline const ImportedSkin* importedSkinAt(int index) { return isImportedSkin(index) ? &importedSkins()[static_cast<size_t>(index - builtInSkinCount())] : nullptr; }

inline juce::String skinId(int index)
{
    if (const auto* imported = importedSkinAt(index))
        return imported->id;
    return juce::isPositiveAndBelow(index, builtInSkinCount()) ? juce::String(skinTable()[static_cast<size_t>(index)].id) : juce::String("classic");
}

// 読み込んだスキンの名前が組み込みと同じときに付ける字（日本語のまま ID に入る。出すときに訳す・仕様書 2.146）
constexpr const char* kImportedSkinSuffix = "（読み込み）";

inline juce::String skinName(int index)
{
    if (const auto* imported = importedSkinAt(index)) {
        // 名前と ID は日本語の「（読み込み）」のまま持ち、出すときだけ訳す。
        // 英語と韓国語では、組み込みの訳と同じ字の名前（「Dark」など）にも付けて、同じ字のボタンが 2 つ並ばないようにする
        const auto suffix = juce::String::fromUTF8(kImportedSkinSuffix);
        if (imported->name.endsWith(suffix))
            return imported->name.dropLastCharacters(suffix.length()) + lang::tr(kImportedSkinSuffix);
        if (!lang::isJa())
            for (int i = 0; i < builtInSkinCount(); ++i)
                if (lang::tr(skinTable()[static_cast<size_t>(i)].name) == imported->name)
                    return imported->name + lang::tr(kImportedSkinSuffix);
        return imported->name;
    }
    return juce::isPositiveAndBelow(index, builtInSkinCount()) ? lang::tr(skinTable()[static_cast<size_t>(index)].name) : juce::String();
}

inline int skinIndexOf(const juce::String& id)
{
    const auto& table = skinTable();
    for (size_t i = 0; i < table.size(); ++i)
        if (id == table[i].id)
            return static_cast<int>(i);
    const auto& imported = importedSkins();
    for (size_t i = 0; i < imported.size(); ++i)
        if (id == imported[i].id)
            return builtInSkinCount() + static_cast<int>(i);
    // 2.145 の英語と韓国語の画面では、ID に訳した「（読み込み）」が入ることがあった。日本語の形に直して探し直す（仕様書 2.146）
    for (const char* translated : {" (Imported)", " (불러옴)"}) {
        const auto t = juce::String::fromUTF8(translated);
        if (id.startsWith("file:") && id.endsWith(t)) {
            const auto base = id.dropLastCharacters(t.length());
            for (const auto& candidate : {base + juce::String::fromUTF8(kImportedSkinSuffix), base})
                for (size_t i = 0; i < imported.size(); ++i)
                    if (candidate == imported[i].id)
                        return builtInSkinCount() + static_cast<int>(i);
        }
    }
    return skinIndexOf("classic");   // 知らない名前や前の版の設定は今までの見た目
}

// 文字と地の明るさの比（WCAG の式）。読めるかどうかを見る
inline float skinLuminance(juce::Colour c)
{
    const auto one = [](float v) { return v <= 0.03928f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); };
    return 0.2126f * one(c.getFloatRed()) + 0.7152f * one(c.getFloatGreen()) + 0.0722f * one(c.getFloatBlue());
}
inline float skinContrast(juce::Colour a, juce::Colour b)
{
    const float la = skinLuminance(a), lb = skinLuminance(b);
    return (juce::jmax(la, lb) + 0.05f) / (juce::jmin(la, lb) + 0.05f);
}

// 読めないスキンかどうか（仕様書 2.69）。test_ui のスキンの試験と同じ組と物差し。足りない組の名前を返す。なければ空
inline juce::String skinContrastProblem(const SkinPalette& p)
{
    const struct { const char* what; std::uint32_t fg, bg; float least; } pairs[] = {
        {"文字とトラック", p.text, p.top, 4.5f}, {"文字と箱", p.text, p.box, 4.5f}, {"文字とウィンドウ", p.text, p.window, 4.5f},
        {"小さな文字とトラック", p.muted, p.top, 3.0f}, {"小さな文字と箱", p.muted, p.box, 3.0f},
        {"押したボタン", p.onAccent, p.accent, 3.0f}, {"モニターのボタン", p.monitorOnText, p.monitorOn, 3.0f},
        {"ON の文字", p.onOff, p.off, 3.0f}, {"注意の文字", p.warnText, p.warnBg, 3.0f}, {"＋ のボタン", p.addText, p.addBg, 3.0f},
        {"ウィンドウの文字", p.text, p.popup, 4.5f}, {"上の帯の文字", p.text, p.barTop, 4.5f}, {"ミュートの文字", 0xFFFFFFFFu, p.red, 2.5f},
    };
    for (const auto& pair : pairs)
        if (skinContrast(juce::Colour(pair.fg), juce::Colour(pair.bg)) < pair.least)
            return lang::tr(pair.what);   // 知らせに出す名前なので訳す（仕様書 2.146）
    return {};
}

inline SkinStyle& skinStyle()
{
    static SkinStyle style;
    return style;
}

inline int& activeSkinIndex()
{
    static int index = -1;
    return index;
}

// 色と形を入れ替える。描き直しは呼ぶ側で。画面のスレッドから呼ぶ
inline void applySkin(int index)
{
    const auto& table = skinTable();
    SkinPalette palette;
    SkinStyle style;
    skinImages().clear();
    skinDecor().clear();
    ++skinGeneration();
    if (const auto* imported = importedSkinAt(index)) {
        // 読み込んだスキン（仕様書 2.69）。スキンパックなら画像と飾りも（2.105・2.106）
        palette = imported->palette;
        style = imported->style;
        skinImages() = imported->images;
        skinDecor() = imported->decor;
    } else {
        if (!juce::isPositiveAndBelow(index, static_cast<int>(table.size())))
            index = skinIndexOf("classic");
        palette = table[static_cast<size_t>(index)].palette();
        style = table[static_cast<size_t>(index)].style();
    }
#define X(name) colour::name = juce::Colour(palette.name);
    UNLEASHING_SKIN_COLOURS(X)
#undef X
    // ＋ 追加の列は分けないスキンでは ＋ VST と同じ色
    if (palette.addColumnBg == 0)
        colour::addColumnBg = colour::addBg;
    skinStyle() = style;
    activeSkinIndex() = index;
}

// 最初の 1 回。これより前に描くと色が全部透明になる
inline void ensureSkin()
{
    if (activeSkinIndex() < 0)
        applySkin(skinIndexOf("classic"));
}

// --- いちごとハート ------------------------------------------------------------------

inline juce::Path heartPath(juce::Rectangle<float> r)
{
    juce::Path p;
    const float x = r.getX(), y = r.getY(), w = r.getWidth(), h = r.getHeight();
    p.startNewSubPath(x + w * 0.5f, y + h);
    p.cubicTo(x + w * 0.5f, y + h, x, y + h * 0.62f, x, y + h * 0.30f);
    p.cubicTo(x, y + h * 0.10f, x + w * 0.16f, y, x + w * 0.30f, y);
    p.cubicTo(x + w * 0.40f, y, x + w * 0.47f, y + h * 0.07f, x + w * 0.5f, y + h * 0.16f);
    p.cubicTo(x + w * 0.53f, y + h * 0.07f, x + w * 0.60f, y, x + w * 0.70f, y);
    p.cubicTo(x + w * 0.84f, y, x + w, y + h * 0.10f, x + w, y + h * 0.30f);
    p.cubicTo(x + w, y + h * 0.62f, x + w * 0.5f, y + h, x + w * 0.5f, y + h);
    p.closeSubPath();
    return p;
}

inline void drawSparkle(juce::Graphics& g, juce::Point<float> c, float radius, juce::Colour fill)
{
    juce::Path p;
    const float pinch = radius * 0.22f;
    p.startNewSubPath(c.x, c.y - radius);
    p.quadraticTo(c.x + pinch, c.y - pinch, c.x + radius, c.y);
    p.quadraticTo(c.x + pinch, c.y + pinch, c.x, c.y + radius);
    p.quadraticTo(c.x - pinch, c.y + pinch, c.x - radius, c.y);
    p.quadraticTo(c.x - pinch, c.y - pinch, c.x, c.y - radius);
    p.closeSubPath();
    g.setColour(fill);
    g.fillPath(p);
}

// いちご。size は実の幅。c は実の真ん中
inline void drawStrawberry(juce::Graphics& g, juce::Point<float> c, float size, juce::Colour body, juce::Colour leaf)
{
    const float w = size;
    const float h = size * 1.12f;
    const float x = c.x - w * 0.5f;
    const float y = c.y - h * 0.5f;
    juce::Path fruit;
    fruit.startNewSubPath(c.x, y + h);
    fruit.cubicTo(x + w * 0.30f, y + h * 0.92f, x, y + h * 0.56f, x, y + h * 0.30f);
    fruit.cubicTo(x, y + h * 0.10f, x + w * 0.22f, y + h * 0.02f, c.x, y + h * 0.06f);
    fruit.cubicTo(x + w * 0.78f, y + h * 0.02f, x + w, y + h * 0.10f, x + w, y + h * 0.30f);
    fruit.cubicTo(x + w, y + h * 0.56f, x + w * 0.70f, y + h * 0.92f, c.x, y + h);
    fruit.closeSubPath();
    g.setColour(body);
    g.fillPath(fruit);
    // へた
    juce::Path cap;
    const float top = y + h * 0.04f;
    cap.startNewSubPath(c.x - w * 0.30f, top + h * 0.05f);
    cap.lineTo(c.x - w * 0.07f, top - h * 0.03f);
    cap.lineTo(c.x - w * 0.04f, top - h * 0.17f);
    cap.lineTo(c.x + w * 0.05f, top - h * 0.17f);
    cap.lineTo(c.x + w * 0.08f, top - h * 0.03f);
    cap.lineTo(c.x + w * 0.32f, top + h * 0.05f);
    cap.lineTo(c.x + w * 0.10f, top + h * 0.11f);
    cap.lineTo(c.x, top + h * 0.20f);
    cap.lineTo(c.x - w * 0.11f, top + h * 0.11f);
    cap.closeSubPath();
    g.setColour(leaf);
    g.fillPath(cap);
    // 種
    g.setColour(juce::Colours::white.withAlpha(0.85f));
    const float seed = juce::jmax(1.0f, size * 0.07f);
    for (const auto& at : {juce::Point<float>(-0.18f, 0.42f), juce::Point<float>(0.18f, 0.42f), juce::Point<float>(0.0f, 0.68f)})
        g.fillEllipse(c.x + w * at.x - seed * 0.5f, y + h * at.y - seed * 0.5f, seed, seed);
}

// 上の帯のギンガムチェックといちご（カワイイ）
inline void drawGinghamBand(juce::Graphics& g, juce::Rectangle<float> r)
{
    juce::Graphics::ScopedSaveState save(g);
    juce::Path clip;
    clip.addRoundedRectangle(r, 4.0f);
    g.reduceClipRegion(clip);
    g.setColour(colour::berry.withAlpha(0.06f));
    g.fillRect(r);
    g.setColour(colour::berry.withAlpha(0.09f));
    for (float x = r.getX() + 6.0f; x < r.getRight(); x += 15.5f)
        g.fillRect(x, r.getY(), 4.0f, r.getHeight());
    g.setColour(colour::berry.withAlpha(0.07f));
    g.fillRect(r.getX(), r.getCentreY() - 2.0f, r.getWidth(), 4.0f);
    g.fillRect(r.getX(), r.getBottom() - 7.0f, r.getWidth(), 3.0f);
    const float cy = r.getCentreY();
    const float w = r.getWidth();
    drawStrawberry(g, {r.getX() + w * 0.135f, cy}, 10.0f, colour::berry, colour::leaf);
    drawStrawberry(g, {r.getX() + w * 0.5f, cy}, 15.0f, colour::berry, colour::leaf);
    drawStrawberry(g, {r.getX() + w * 0.865f, cy}, 10.0f, colour::berry, colour::leaf);
    drawSparkle(g, {r.getX() + w * 0.30f, cy + 1.0f}, 4.5f, colour::leaf);
    drawSparkle(g, {r.getX() + w * 0.70f, cy + 1.0f}, 4.5f, colour::leaf);
    g.setColour(colour::berry.withAlpha(0.7f));
    g.fillEllipse(r.getX() + w * 0.335f, cy + 7.0f, 3.5f, 3.5f);
    g.fillEllipse(r.getX() + w * 0.73f, cy + 7.0f, 3.5f, 3.5f);
}

// 空いている所のいちご（カワイイ）
inline void drawBerryCluster(juce::Graphics& g, juce::Point<float> c)
{
    drawStrawberry(g, c, 20.0f, colour::berry, colour::leaf);
    drawStrawberry(g, c + juce::Point<float>(28.0f, -14.0f), 11.0f, colour::leaf, colour::berry);
    drawSparkle(g, c + juce::Point<float>(-29.0f, -10.0f), 4.5f, colour::leaf);
    drawSparkle(g, c + juce::Point<float>(30.0f, 15.0f), 3.5f, colour::berry);
}

// 列の色（仕様書 2.40）。番号で保存するので並びを変えない。−1 は色なし
inline juce::Colour trackColour(int index)
{
    static const juce::uint32 colours[] = {0xFFE5484D, 0xFFF2802E, 0xFFE8B400, 0xFF8FBF2A, 0xFF2FA866, 0xFF14A39A,
                                           0xFF3CB4E6, 0xFF3E63DD, 0xFF5746AF, 0xFF9B51C9, 0xFFE8549A, 0xFFA0704C};
    // 色なしは塗った灰色。枠を付けるとチェックボックスに見える。スキンの色なしの色を使う
    return juce::isPositiveAndBelow(index, static_cast<int>(std::size(colours))) ? juce::Colour(colours[index]) : colour::swatchNone;
}

inline juce::String trackColourName(int index)
{
    static const char* const names[] = {"赤", "橙", "黄", "黄緑", "緑", "青緑", "水色", "青", "藍", "紫", "桃", "茶"};
    return lang::tr(juce::isPositiveAndBelow(index, static_cast<int>(std::size(names))) ? names[index] : "色なし");
}

inline void drawTrackSwatch(juce::Graphics& g, juce::Rectangle<float> r, int index)
{
    g.setColour(trackColour(index));
    if (skinStyle().heartSwatch)
        g.fillPath(heartPath(r));
    else
        g.fillRoundedRectangle(r, 2.5f);
}

// トラックの上の端の色の帯（仕様書 2.141）。■ と同じ色で、トラックの角の丸みに沿って切る。
// 地（スキンパックでは窓が描く列の絵）の後に、トラックの部品より先に描く
inline constexpr float kTrackBandHeight = 3.0f;
inline void drawTrackBand(juce::Graphics& g, juce::Rectangle<float> r, int index, float radius = -1.0f)
{
    if (radius < 0.0f)
        radius = skinStyle().panelRadius;
    juce::Path shape;
    shape.addRoundedRectangle(r, radius);
    juce::Graphics::ScopedSaveState save(g);
    g.reduceClipRegion(shape);
    g.setColour(trackColour(index));
    g.fillRect(r.withHeight(kTrackBandHeight));
}

// Stream シリーズの 3 色のグラデーション
inline juce::ColourGradient gradient3(juce::Point<float> from, juce::Point<float> to)
{
    juce::ColourGradient g(colour::g1, from, colour::g3, to, false);
    g.addColour(0.5, colour::g2);
    return g;
}

// メーターの色。分けないスキンでは 3 色のグラデーション
inline juce::ColourGradient meterGradient(juce::Point<float> from, juce::Point<float> to)
{
    if (colour::meter1.isTransparent())
        return gradient3(from, to);
    juce::ColourGradient g(colour::meter1, from, colour::meter3, to, false);
    g.addColour(0.5, colour::meter2);
    return g;
}

// mock の font-size に揃える。JUCE の高さは行の高さなので、点の大きさで指定する
// 韓国語のときだけ、韓国語の字のために Malgun Gothic を先に引く（仕様書 2.145）。日本語と英語は今までと同じ
inline juce::Font uiFont(float size, bool bold = false)
{
    auto options = juce::FontOptions("Segoe UI", size, bold ? juce::Font::bold : juce::Font::plain)
                       .withPointHeight(size)
                       .withFallbacks(lang::current() == lang::Lang::Ko ? std::vector<juce::String>{"Malgun Gothic", "Yu Gothic UI", "Meiryo UI"}
                                                                         : std::vector<juce::String>{"Yu Gothic UI", "Meiryo UI"})
                       .withFallbackEnabled(true);
    return juce::Font(options);
}

// 音量の数字（等幅のスキン）
inline juce::Font valueFont(float size)
{
    if (!skinStyle().monoValues)
        return uiFont(size, true);
    return juce::Font(juce::FontOptions("Consolas", size + 0.5f, juce::Font::bold).withPointHeight(size + 0.5f).withFallbacks({"Segoe UI"}).withFallbackEnabled(true));
}

// 画面の字。日本語で書いて、今の言語の字にする（仕様書 2.145）。日本語のときは今までと同じ
inline juce::String ja(const char* utf8)
{
    return lang::tr(utf8);
}

// 同じ日本語でも場所で訳を分けるとき（表では「文#場所」）
inline juce::String jc(const char* utf8, const char* place)
{
    return lang::trIn(utf8, place);
}

// 保存して見比べる名前（日本語のまま持つ）を画面に出すときに訳す
inline juce::String tr(const juce::String& s)
{
    return lang::tr(s);
}

// 試験用：字の幅を測った回数（最終チェック 1 回目の F3。画面のスレッドだけで数える）
inline int& rawTextWidthCallsForTest()
{
    static int calls = 0;
    return calls;
}

inline float rawTextWidth(const juce::String& s, const juce::Font& f)
{
    ++rawTextWidthCallsForTest();
    return juce::GlyphArrangement::getStringWidth(f, s);
}

// 英語と韓国語で描くときの字の幅（覚えておく。画面の部品から呼ぶので、画面のスレッドだけで使う）。
// 同じ字と字体の幅は変わらないので、描くたびに測らない。4096 種類を超えたら捨てて測り直す
inline float fitTextWidth(const juce::String& s, const juce::Font& f)
{
    static std::unordered_map<juce::String, float> cache;
    const auto key = juce::String(f.getHeight(), 3) + (f.isBold() ? "b" : "r") + f.getTypefaceName() + juce::String::charToString(0x1f) + s;
    if (const auto it = cache.find(key); it != cache.end())
        return it->second;
    if (cache.size() > 4096)
        cache.clear();
    const float w = juce::GlyphArrangement::getStringWidth(f, s);
    cache.emplace(key, w);
    return w;
}

// 並びを決めるための字の幅。英語と韓国語のときは、訳した字なら日本語の字の幅で測る（並びを日本語と同じにする）
inline float textWidth(const juce::String& s, const juce::Font& f)
{
    if (!lang::isJa())
        if (const auto source = lang::sourceOf(s); source.isNotEmpty())
            return juce::GlyphArrangement::getStringWidth(f, source);
    return juce::GlyphArrangement::getStringWidth(f, s);
}

// ---------------------------------------------------------------- 枠に合わせて縮める描き方（仕様書 2.145）
// 日本語のときは g.drawText / g.drawFittedText をそのまま呼ぶ（今までと同じ）。
// 英語と韓国語のときは、枠に入らない字を 1 行のまま小さくする。小さくするのは元の大きさの 80 % まで。
// 環境変数 UNLEASHING_FIT_LOG にファイルを入れると、縮めた字を書き出す（訳を短くするため）
constexpr float kFitFloor = 0.8f;

// 縮めた字の数え（試験で読む）。overflow は 80 % でも入らなかった字
inline bool asciiOnly(const juce::String& s)
{
    for (auto p = s.getCharPointer(); !p.isEmpty(); ++p)
        if (*p >= 128)
            return false;
    return true;
}

struct FitStats {
    int shrunk = 0;
    int overflow = 0;          // 表の訳が 80 % でも入らなかった
    int otherOverflow = 0;     // 訳をつないだ字・名前を含む字が 80 % でも入らなかった（見て判断する）
    float minScale = 1.0f;
    juce::String worst;
    juce::String worstOther;
};
inline FitStats& fitStats()
{
    static FitStats stats;
    return stats;
}

inline void fitLog(const juce::String& text, float scale, float width, float boxWidth, bool overflow)
{
    auto& st = fitStats();
    ++st.shrunk;
    if (overflow) {
        if (lang::sourceOf(text).isNotEmpty()) {
            ++st.overflow;
            st.worst = text;
        } else {
            ++st.otherOverflow;
            st.worstOther = text;
        }
    }
    st.minScale = juce::jmin(st.minScale, scale);
    static const juce::String path = juce::SystemStats::getEnvironmentVariable("UNLEASHING_FIT_LOG", {});
    if (path.isEmpty())
        return;
    static const juce::String state = juce::SystemStats::getEnvironmentVariable("UNLEASHING_FIT_STATE", {});
    juce::File(path).appendText(state + "\t" + juce::String(scale, 3) + "\t" + juce::String(width, 1) + "\t" + juce::String(boxWidth, 1) + "\t"
                                    + (overflow ? "OVER" : "fit") + "\t" + text.replace("\n", "\\n") + "\n",
                                false, false, "\n");
}

// 入った字も書き出す（UNLEASHING_FIT_LOG_ALL=1 のとき）。訳を枠の余りに合わせて見直すため
inline void fitLogAll(const juce::String& text, float width, float boxWidth)
{
    static const bool all = juce::SystemStats::getEnvironmentVariable("UNLEASHING_FIT_LOG_ALL", {}) == "1";
    static const juce::String path = juce::SystemStats::getEnvironmentVariable("UNLEASHING_FIT_LOG", {});
    if (!all || path.isEmpty() || text.trim().isEmpty())
        return;
    static const juce::String state = juce::SystemStats::getEnvironmentVariable("UNLEASHING_FIT_STATE", {});
    juce::File(path).appendText(state + "\t" + juce::String(boxWidth / juce::jmax(width, 0.01f), 3) + "\t" + juce::String(width, 1) + "\t" + juce::String(boxWidth, 1) + "\tok\t"
                                    + text.replace("\n", "\\n") + "\n",
                                false, false, "\n");
}

// 1 行の字を枠の幅に入れる。入らなければ字を小さくする（下限 80 %）。下限でも入らなければ ellipsis の決まりのまま描く
inline void fitText(juce::Graphics& g, const juce::String& text, juce::Rectangle<float> area, juce::Justification just, bool ellipsis = true)
{
    if (lang::isJa() || text.isEmpty() || text.containsChar('\n')) {
        g.drawText(text, area, just, ellipsis);
        return;
    }
    const auto font = g.getCurrentFont();
    const float width = fitTextWidth(text, font);
    const float room = area.getWidth();
    if (width <= room || width <= 0.0f) {
        fitLogAll(text, width, room);
        g.drawText(text, area, just, ellipsis);
        return;
    }
    // 英数字だけで表の訳でない字（VST・機材・曲の名前など）はどの言語でも同じ字なので、日本語と同じ描き方にする
    if (asciiOnly(text)
        && lang::sourceOf(text).isEmpty()) {
        fitLogAll(text, width, room);
        g.drawText(text, area, just, ellipsis);
        return;
    }
    const float scale = juce::jmax(kFitFloor, room / width);
    fitLog(text, room / width, width, room, room / width < kFitFloor);
    g.setFont(font.withHeight(font.getHeight() * scale));
    g.drawText(text, area, just, ellipsis);
    g.setFont(font);
}
inline void fitText(juce::Graphics& g, const juce::String& text, juce::Rectangle<int> area, juce::Justification just, bool ellipsis = true)
{
    if (lang::isJa()) {
        g.drawText(text, area, just, ellipsis);
        return;
    }
    fitText(g, text, area.toFloat(), just, ellipsis);
}
inline void fitText(juce::Graphics& g, const juce::String& text, int x, int y, int w, int h, juce::Justification just, bool ellipsis = true)
{
    if (lang::isJa()) {
        g.drawText(text, x, y, w, h, just, ellipsis);
        return;
    }
    fitText(g, text, juce::Rectangle<float>(static_cast<float>(x), static_cast<float>(y), static_cast<float>(w), static_cast<float>(h)), just, ellipsis);
}

// 折り返しのある字。英語と韓国語のときは横に潰さず、決めた行数に入るまで字を小さくする（下限 80 %）
inline void fitFittedText(juce::Graphics& g, const juce::String& text, juce::Rectangle<int> area, juce::Justification just, int maxLines, float minScale = 0.0f)
{
    if (lang::isJa() || text.isEmpty()) {
        g.drawFittedText(text, area, just, maxLines, minScale);
        return;
    }
    const auto font = g.getCurrentFont();
    if (maxLines <= 1 && !text.containsChar('\n')) {
        fitText(g, text, area.toFloat(), just, true);
        return;
    }
    // JUCE の折り返しで決めた行数に入る大きさを探す（横には潰さない）
    const auto fitsAt = [&](float scale) {
        const auto f = font.withHeight(font.getHeight() * scale);
        juce::GlyphArrangement ga;
        ga.addJustifiedText(f, text, 0.0f, 0.0f, static_cast<float>(area.getWidth()), juce::Justification::left);
        const float h = ga.getBoundingBox(0, -1, true).getHeight();
        const int lines = juce::jmax(1, juce::roundToInt(h / f.getHeight()));
        return lines <= maxLines && h <= static_cast<float>(area.getHeight()) + 0.5f;
    };
    float scale = 1.0f;
    while (!fitsAt(scale) && scale > kFitFloor + 0.001f)
        scale = juce::jmax(kFitFloor, scale - 0.025f);
    if (scale < 1.0f)
        fitLog(text, scale, 0.0f, static_cast<float>(area.getWidth()), !fitsAt(scale));
    g.setFont(font.withHeight(font.getHeight() * scale));
    g.drawFittedText(text, area, just, maxLines, 1.0f);
    g.setFont(font);
}
inline void fitFittedText(juce::Graphics& g, const juce::String& text, int x, int y, int w, int h, juce::Justification just, int maxLines, float minScale = 0.0f)
{
    if (lang::isJa()) {
        g.drawFittedText(text, x, y, w, h, just, maxLines, minScale);
        return;
    }
    fitFittedText(g, text, juce::Rectangle<int>(x, y, w, h), just, maxLines, minScale);
}

// 紙のような細かいざらつき（仕様書 2.60）。1 枚作って並べる。塗るのは描き直す範囲だけなので重くならない
inline const juce::Image& paperGrainTile()
{
    static const juce::Image* tile = [] {
        constexpr int size = 256;
        constexpr int coarse = 32;
        auto* image = new juce::Image(juce::Image::ARGB, size, size, true);   // 終わりまで残す。描画の部品より後に壊さない
        juce::Random random(20261109);
        // 大きなむらと細かい粒を足す。見本の濃淡は ±4 ほど
        std::array<float, coarse * coarse> blotch{};
        for (auto& v : blotch)
            v = random.nextFloat() * 2.0f - 1.0f;
        juce::Image::BitmapData data(*image, juce::Image::BitmapData::writeOnly);
        for (int y = 0; y < size; ++y) {
            for (int x = 0; x < size; ++x) {
                const float fx = static_cast<float>(x) * coarse / size, fy = static_cast<float>(y) * coarse / size;
                const int x0 = static_cast<int>(fx), y0 = static_cast<int>(fy);
                const float sx = fx - static_cast<float>(x0), sy = fy - static_cast<float>(y0);
                const auto at = [&](int ix, int iy) { return blotch[static_cast<size_t>((iy % coarse) * coarse + (ix % coarse))]; };
                const float low = (at(x0, y0) * (1.0f - sx) + at(x0 + 1, y0) * sx) * (1.0f - sy) + (at(x0, y0 + 1) * (1.0f - sx) + at(x0 + 1, y0 + 1) * sx) * sy;
                const float v = 0.6f * low + 0.4f * (random.nextFloat() * 2.0f - 1.0f);
                data.setPixelColour(x, y, (v > 0.0f ? juce::Colours::white : juce::Colours::black).withAlpha(std::abs(v) * 0.022f));
            }
        }
        return image;
    }();
    return *tile;
}

inline void drawPaperGrain(juce::Graphics& g, juce::Rectangle<float> r, float radius)
{
    if (!skinStyle().paperGrain)
        return;
    juce::Graphics::ScopedSaveState save(g);
    g.setTiledImageFill(paperGrainTile(), 0, 0, 1.0f);
    g.fillRoundedRectangle(r, radius);
}

// 列の地を色で描く。プレミアムスキンパックでは窓が列の場所に描く（仕様書 2.106）
inline void drawPanelColours(juce::Graphics& g, juce::Rectangle<float> r, float radius = -1.0f)
{
    if (radius < 0.0f)
        radius = skinStyle().panelRadius;
    g.setGradientFill(juce::ColourGradient(colour::top, r.getTopLeft(), colour::bottom, r.getBottomLeft(), false));
    g.fillRoundedRectangle(r, radius);
    drawPaperGrain(g, r, radius);
    g.setColour(colour::frame);
    g.drawRoundedRectangle(r.reduced(0.5f), radius, 1.0f);
}

// 列の地。列の絵か飾りのあるスキンでは、光を列の外へ出すために窓が描くので、列は描かない（仕様書 2.106）
inline void drawPanelBackground(juce::Graphics& g, juce::Rectangle<float> r, float radius = -1.0f)
{
    if (skinOwnsColumns())
        return;
    drawPanelColours(g, r, radius);
}

// 上の帯を色で描く
inline void drawBarColours(juce::Graphics& g, juce::Rectangle<float> r)
{
    const float radius = skinStyle().panelRadius;
    g.setGradientFill(juce::ColourGradient(colour::barTop, r.getTopLeft(), colour::barBottom, r.getBottomLeft(), false));
    g.fillRoundedRectangle(r, radius);
    drawPaperGrain(g, r, radius);
    g.setColour(colour::barEdge);
    g.drawRoundedRectangle(r.reduced(0.5f), radius, 1.0f);
}

// 上の帯。絵か飾りのあるスキンでは窓が描く（仕様書 2.106）
inline void drawBarBackground(juce::Graphics& g, juce::Rectangle<float> r)
{
    if (skinOwnsTopBar())
        return;
    drawBarColours(g, r);
}

// 窓・上の帯・列の地を、光のはみ出し（outset）と飾りと一緒に描く（仕様書 2.106）。name は "topBar" や "column.voice"
inline void drawSkinArea(juce::Graphics& g, const juce::String& name, juce::Rectangle<float> r, const juce::Component* owner = nullptr)
{
    noteSkinPart(owner, name, r);
    if (const auto* part = skinResolve(name)) {
        const auto o = part->outset;
        drawNineSlice(g, *part, r.withTrimmedLeft(static_cast<float>(-o[0])).withTrimmedTop(static_cast<float>(-o[1])).withTrimmedRight(static_cast<float>(-o[2])).withTrimmedBottom(static_cast<float>(-o[3])));
    } else if (name == "topBar") {
        drawBarColours(g, r);
    } else {
        drawPanelColours(g, r);
    }
    if (name.startsWith("column.") && name != "column")
        drawSkinDecor(g, "column", r);
    drawSkinDecor(g, name, r);
}

// 箱の角の丸み。高さの半分より大きくしない
inline float boxRadius(juce::Rectangle<float> r, float radius)
{
    return juce::jmin(radius * skinStyle().boxRound, r.getHeight() * 0.5f, r.getWidth() * 0.5f);
}

// 白い箱（入力欄とボタン）。スキンでは色が変わる。枠の色を渡さなければスキンの枠
inline void drawWhiteBox(juce::Graphics& g, juce::Rectangle<float> r, float radius = 7.0f, juce::Colour border = juce::Colour(), float borderWidth = 1.0f)
{
    if (drawSkinPart(g, "box", r))   // スキンパック（仕様書 2.105）
        return;
    const float round = boxRadius(r, radius);
    g.setColour(colour::box);
    g.fillRoundedRectangle(r, round);
    const auto edge = border.isTransparent() ? colour::boxEdge : border;
    if (!edge.isTransparent()) {
        g.setColour(edge);
        g.drawRoundedRectangle(r.reduced(borderWidth * 0.5f), round, borderWidth);
    }
}

// 上の帯の箱。クラシックではほかの白い箱と同じ。プレミアムスキンパックの barBox（仕様書 2.106）
inline void drawBarBox(juce::Graphics& g, juce::Rectangle<float> r, float radius, const juce::Component* c = nullptr)
{
    if (drawSkinPart(g, "barBox", r, c))
        return;
    const float round = boxRadius(r, radius);
    g.setColour(colour::barBox);
    g.fillRoundedRectangle(r, round);
    g.setColour(colour::barBoxEdge);
    g.drawRoundedRectangle(r.reduced(0.5f), round, 1.0f);
}

// 押してあるボタンの塗り。文字は colour::onAccent
inline void fillAccent(juce::Graphics& g, juce::Rectangle<float> r, float radius, bool threeColours = true)
{
    if (drawSkinPart(g, "boxOn", r))   // スキンパック（仕様書 2.105）
        return;
    const float round = boxRadius(r, radius);
    if (!skinStyle().gradientAccent) {
        if (skinStyle().accentVertical)
            g.setGradientFill(juce::ColourGradient(colour::m1, r.getTopLeft(), colour::m3, r.getBottomLeft(), false));
        else
            g.setColour(colour::accent);
        g.fillRoundedRectangle(r, round);
        if (!colour::accentEdge.isTransparent()) {
            g.setColour(colour::accentEdge);
            g.drawRoundedRectangle(r.reduced(0.5f), round, 1.0f);
        }
        return;
    }
    juce::ColourGradient grad(colour::m1, r.getTopLeft(), colour::m3, r.getBottomRight(), false);
    if (threeColours)
        grad.addColour(0.6, colour::m2);
    g.setGradientFill(grad);
    g.fillRoundedRectangle(r, round);
}

// フェーダーとメーターの箱（カワイイとダーク）
inline void drawFaderBox(juce::Graphics& g, juce::Rectangle<float> r)
{
    if (!skinStyle().faderBox)
        return;
    const float round = skinStyle().strawberries ? 11.0f : 8.0f;
    g.setGradientFill(juce::ColourGradient(colour::faderBoxTop, r.getTopLeft(), colour::faderBoxBottom, r.getBottomLeft(), false));
    g.fillRoundedRectangle(r, round);
    if (!colour::faderBoxEdge.isTransparent()) {
        g.setColour(colour::faderBoxEdge);
        g.drawRoundedRectangle(r.reduced(0.5f), round, 1.0f);
    }
    if (skinStyle().strawberries)
        drawStrawberry(g, {r.getX() + 11.0f, r.getY() + 13.0f}, 10.0f, colour::berry, colour::leaf);
}

// 窓の枠
inline void drawWindowBackground(juce::Graphics& g, juce::Rectangle<float> r)
{
    g.fillAll(colour::outside);
    if (skinStyle().gradientRing)
        g.setGradientFill(gradient3(r.getTopLeft(), r.getBottomRight()));
    else
        g.setColour(colour::outside);
    g.fillRoundedRectangle(r, 14.0f);
    // スキンパックの窓の地（仕様書 2.105）。縦横比を保って覆う・伸ばす・並べる
    if (const auto* part = skinPart("window")) {
        juce::Graphics::ScopedSaveState save(g);
        juce::Path clip;
        clip.addRoundedRectangle(r.reduced(2.0f), 12.0f);
        g.reduceClipRegion(clip);
        const auto inner = r.reduced(2.0f);
        if (part->mode == SkinImage::Mode::Tile) {
            g.setTiledImageFill(part->image, juce::roundToInt(inner.getX()), juce::roundToInt(inner.getY()), 1.0f);
            g.fillRect(inner);
        } else {
            g.drawImage(part->image, inner, part->mode == SkinImage::Mode::Stretch ? juce::RectanglePlacement::stretchToFit : juce::RectanglePlacement::fillDestination);
        }
        drawSkinDecor(g, "window", inner);   // 飾り（仕様書 2.106）
        return;
    }
    g.setColour(colour::window);
    g.fillRoundedRectangle(r.reduced(2.0f), 12.0f);
    drawPaperGrain(g, r.reduced(2.0f), 12.0f);
    drawSkinDecor(g, "window", r.reduced(2.0f));
}

// 円錐のグラデーションの輪。JUCE にないので細かい扇を重ねる
inline void fillConicDisc(juce::Graphics& g, juce::Rectangle<float> r, juce::Colour dim = {})
{
    const auto c = r.getCentre();
    const float radius = r.getWidth() * 0.5f;
    constexpr int steps = 72;
    const auto colourAt = [](float t) {
        // #74E0F4 → #B79CF6 → #F2A5EE → #74E0F4 を一周
        const float x = t * 3.0f;
        if (x < 1.0f)
            return colour::g1.interpolatedWith(colour::g2, x);
        if (x < 2.0f)
            return colour::g2.interpolatedWith(colour::g3, x - 1.0f);
        return colour::g3.interpolatedWith(colour::g1, x - 2.0f);
    };
    juce::Graphics::ScopedSaveState save(g);
    juce::Path clip;
    clip.addEllipse(r);
    g.reduceClipRegion(clip);
    for (int i = 0; i < steps; ++i) {
        const float a0 = juce::MathConstants<float>::twoPi * static_cast<float>(i) / steps;
        const float a1 = juce::MathConstants<float>::twoPi * static_cast<float>(i + 1) / steps + 0.02f;
        juce::Path wedge;
        wedge.startNewSubPath(c);
        wedge.lineTo(c.x + std::sin(a0) * radius * 1.5f, c.y - std::cos(a0) * radius * 1.5f);
        wedge.lineTo(c.x + std::sin(a1) * radius * 1.5f, c.y - std::cos(a1) * radius * 1.5f);
        wedge.closeSubPath();
        g.setColour(dim.isTransparent() ? colourAt(static_cast<float>(i) / steps) : dim);
        g.fillPath(wedge);
    }
}

// 画面全体のスクロールバーとメニュー
class Look final : public juce::LookAndFeel_V4 {
public:
    Look()
    {
        setDefaultSansSerifTypefaceName("Segoe UI");
        ensureSkin();
        applyColours();
    }

    // スキンを変えたら呼ぶ。メニューと入力欄の色
    void applyColours()
    {
        setColour(juce::PopupMenu::backgroundColourId, colour::popup);
        setColour(juce::PopupMenu::textColourId, colour::text);
        setColour(juce::PopupMenu::highlightedBackgroundColourId, colour::accent.withAlpha(0.35f));
        setColour(juce::PopupMenu::highlightedTextColourId, colour::text);
        // 見出し。JUCE の既定は白で、白い背景では見えなかった（2026-11-07 ゆるいこ「ここになんか書いてないとわかんないでしょ！」）
        setColour(juce::PopupMenu::headerTextColourId, colour::accent);
        setColour(juce::TextEditor::backgroundColourId, colour::box);
        setColour(juce::TextEditor::textColourId, colour::text);
        setColour(juce::TextEditor::outlineColourId, colour::frame);
        setColour(juce::TextEditor::focusedOutlineColourId, colour::accent);
        setColour(juce::TextEditor::highlightColourId, colour::accent.withAlpha(0.35f));
        setColour(juce::CaretComponent::caretColourId, colour::text);
        setColour(juce::ListBox::backgroundColourId, juce::Colours::transparentWhite);
        setColour(juce::ScrollBar::thumbColourId, colour::scroll);
        setColour(juce::ScrollBar::trackColourId, juce::Colours::transparentWhite);
    }

    juce::Font getPopupMenuFont() override { return uiFont(13.0f); }

    // メニューの地（スキンパックの menu。なければ popup・仕様書 2.105・2.106）
    void drawPopupMenuBackground(juce::Graphics& g, int width, int height) override
    {
        if (!drawSkinPart(g, "menu", juce::Rectangle<float>(0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height))))
            juce::LookAndFeel_V4::drawPopupMenuBackground(g, width, height);
    }

    // 文字を打つ欄（プレミアムスキンパックの textField・仕様書 2.106）
    void fillTextEditorBackground(juce::Graphics& g, int width, int height, juce::TextEditor& editor) override
    {
        if (!drawSkinPart(g, "textField", juce::Rectangle<float>(0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height)), &editor))
            juce::LookAndFeel_V4::fillTextEditorBackground(g, width, height, editor);
    }
    void drawTextEditorOutline(juce::Graphics& g, int width, int height, juce::TextEditor& editor) override
    {
        if (skinResolve("textField", &editor) == nullptr)
            juce::LookAndFeel_V4::drawTextEditorOutline(g, width, height, editor);
    }

    int getDefaultScrollbarWidth() override { return 6; }

    void drawScrollbar(juce::Graphics& g, juce::ScrollBar&, int x, int y, int width, int height, bool vertical, int thumbStart, int thumbSize, bool, bool) override
    {
        auto thumb = vertical ? juce::Rectangle<int>(x, thumbStart, width, thumbSize) : juce::Rectangle<int>(thumbStart, y, thumbSize, height);
        g.setColour(colour::scroll);
        g.fillRoundedRectangle(thumb.toFloat().reduced(1.0f), 2.0f);
        juce::ignoreUnused(y, height);
    }

    juce::Font getLabelFont(juce::Label&) override { return uiFont(12.0f); }
};

} // namespace unleashing::ui

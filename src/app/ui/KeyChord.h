// ホットキーのキーの組（仕様書 2.101）。どのキーでも 1〜3 つ。Windows を呼ばないので試験で確かめられる
#pragma once

#include <JuceHeader.h>

#include "../Lang.h"   // キーの名前（仕様書 2.145）

#include <array>
#include <bitset>
#include <functional>
#include <vector>

namespace unleashing::ui {

// Windows のキーの番号（winuser.h と同じ値）。ここでは windows.h を読まない
namespace vk {
inline constexpr unsigned back = 0x08, tab = 0x09, clear = 0x0C, enter = 0x0D, shift = 0x10, control = 0x11, menu = 0x12, pause = 0x13, capital = 0x14;
inline constexpr unsigned kana = 0x15, convert = 0x1C, nonconvert = 0x1D, escape = 0x1B, space = 0x20;
inline constexpr unsigned prior = 0x21, next = 0x22, end = 0x23, home = 0x24, left = 0x25, up = 0x26, right = 0x27, down = 0x28;
inline constexpr unsigned snapshot = 0x2C, insert = 0x2D, del = 0x2E, lwin = 0x5B, rwin = 0x5C, apps = 0x5D;
inline constexpr unsigned numpad0 = 0x60, numpad9 = 0x69, multiply = 0x6A, add = 0x6B, separator = 0x6C, subtract = 0x6D, decimal = 0x6E, divide = 0x6F;
inline constexpr unsigned f1 = 0x70, f24 = 0x87, numlock = 0x90, scroll = 0x91;
inline constexpr unsigned lshift = 0xA0, rshift = 0xA1, lcontrol = 0xA2, rcontrol = 0xA3, lmenu = 0xA4, rmenu = 0xA5;
// 保存の Mods の印（RegisterHotKey の MOD_… と同じ値）。0.34 までのキーはこの形で残っている
inline constexpr unsigned modAlt = 0x1, modControl = 0x2, modShift = 0x4, modWin = 0x8;
} // namespace vk

inline constexpr int kMaxChordKeys = 3;   // 新しく入れるときの上限（2026-11-16 ゆるいこ「3つまで組み合わせ可能は今のままでいい」）

// 左右の Ctrl・Shift・Alt・Win を 1 つにまとめる
inline unsigned genericKey(unsigned k)
{
    switch (k) {
        case vk::lshift: case vk::rshift: return vk::shift;
        case vk::lcontrol: case vk::rcontrol: return vk::control;
        case vk::lmenu: case vk::rmenu: return vk::menu;
        case vk::rwin: return vk::lwin;
        default: return k & 0xFFu;
    }
}

inline bool isModifierKey(unsigned k)
{
    return k == vk::control || k == vk::menu || k == vk::shift || k == vk::lwin;
}

// キーの組。0.34 までの 4 つの組（Ctrl + Alt + Shift + F5）も入るように 4 つまで持つ
struct KeyChord {
    std::array<unsigned char, 4> keys{};
    int count = 0;

    bool empty() const { return count == 0; }
    bool has(unsigned k) const
    {
        for (int i = 0; i < count; ++i)
            if (keys[static_cast<size_t>(i)] == k)
                return true;
        return false;
    }
    // 同じキーは足さない。いっぱいなら false
    bool add(unsigned k)
    {
        k &= 0xFFu;
        if (k == 0 || has(k))
            return true;
        if (count >= static_cast<int>(keys.size()))
            return false;
        keys[static_cast<size_t>(count++)] = static_cast<unsigned char>(k);
        return true;
    }
};

// 保存の形（Mods と Code）から組にする。Code は最大 3 つのキーの番号を 1 バイトずつ詰めたもの（2.101）。
// 0.34 までは Mods に Ctrl などの印、Code に 1 つのキー
inline KeyChord chordOf(unsigned modifiers, unsigned key)
{
    KeyChord c;
    if (key == 0)
        return c;
    if ((modifiers & vk::modControl) != 0)
        c.add(vk::control);
    if ((modifiers & vk::modAlt) != 0)
        c.add(vk::menu);
    if ((modifiers & vk::modShift) != 0)
        c.add(vk::shift);
    if ((modifiers & vk::modWin) != 0)
        c.add(vk::lwin);
    for (int i = 0; i < kMaxChordKeys; ++i)
        if (const unsigned b = (key >> (8 * i)) & 0xFFu; b != 0)
            c.add(genericKey(b));
    return c;
}

// 新しく入れた組を Code の形にする（Mods は 0）。3 つを超えた分は入れない
inline unsigned packChord(const KeyChord& c)
{
    unsigned v = 0;
    for (int i = 0; i < juce::jmin(c.count, kMaxChordKeys); ++i)
        v |= static_cast<unsigned>(c.keys[static_cast<size_t>(i)]) << (8 * i);
    return v;
}

inline unsigned packKeys(std::initializer_list<unsigned> keys)
{
    KeyChord c;
    for (const auto k : keys)
        c.add(genericKey(k));
    return packChord(c);
}

// 読み込むときに受け取ってよい Code か。壊れた値でキーを奪わないように、1〜3 つのキーで間に 0 がないものだけ
inline bool validKeyCode(long long code)
{
    if (code <= 0 || code >= (1LL << (8 * kMaxChordKeys)))
        return false;
    bool ended = false;
    for (int i = 0; i < kMaxChordKeys; ++i) {
        const auto b = (code >> (8 * i)) & 0xFF;
        if (b == 0)
            ended = true;
        else if (ended)
            return false;
    }
    return true;
}

// outer に part のキーが全部入っているか（outer を押すと part の働きも一緒に動く）。
// small は Windows の見出しで char に置き換わるので使わない
inline bool chordContains(const KeyChord& outer, const KeyChord& part)
{
    if (part.empty())
        return false;
    for (int i = 0; i < part.count; ++i)
        if (!outer.has(part.keys[static_cast<size_t>(i)]))
            return false;
    return true;
}

inline bool sameChord(const KeyChord& a, const KeyChord& b) { return a.count == b.count && chordContains(a, b); }

// 鎖のマークを出す被り（2.101）。同じ組か、片方の組がもう片方に入っている
inline bool chordsLinked(const KeyChord& a, const KeyChord& b)
{
    return !a.empty() && !b.empty() && (chordContains(a, b) || chordContains(b, a));
}

// 1 つのキーの名前。記号はキー配列で変わるので、本体は Windows に聞く名前を先に使う
inline juce::String defaultKeyName(unsigned k)
{
    if ((k >= 'A' && k <= 'Z') || (k >= '0' && k <= '9'))
        return juce::String::charToString(static_cast<juce::juce_wchar>(k));
    if (k >= vk::f1 && k <= vk::f24)
        return "F" + juce::String(static_cast<int>(k - vk::f1 + 1));
    if (k >= vk::numpad0 && k <= vk::numpad9)
        return "Num " + juce::String(static_cast<int>(k - vk::numpad0));
    if (k >= vk::multiply && k <= vk::divide)
        return "Num " + juce::String::charToString(static_cast<juce::juce_wchar>("*+,-./"[k - vk::multiply]));
    switch (k) {
        case vk::control: return "Ctrl";
        case vk::menu: return "Alt";
        case vk::shift: return "Shift";
        case vk::lwin: return "Win";
        case vk::space: return "Space";
        case vk::enter: return "Enter";
        case vk::escape: return "Esc";
        case vk::tab: return "Tab";
        case vk::back: return "BackSpace";
        case vk::del: return "Delete";
        case vk::insert: return "Insert";
        case vk::home: return "Home";
        case vk::end: return "End";
        case vk::prior: return "PageUp";
        case vk::next: return "PageDown";
        case vk::left: return juce::String::fromUTF8("←");
        case vk::right: return juce::String::fromUTF8("→");
        case vk::up: return juce::String::fromUTF8("↑");
        case vk::down: return juce::String::fromUTF8("↓");
        case vk::pause: return "Pause";
        case vk::scroll: return "ScrollLock";
        case vk::capital: return "CapsLock";
        case vk::numlock: return "NumLock";
        case vk::snapshot: return "PrintScreen";
        case vk::apps: return "Menu";
        case vk::clear: return "Clear";
        case vk::convert: return lang::tr("変換");
        case vk::nonconvert: return lang::tr("無変換");
        case vk::kana: return lang::tr("かな");
        default: break;
    }
    return "Key " + juce::String::toHexString(static_cast<int>(k)).toUpperCase();
}

using KeyNamer = std::function<juce::String(unsigned)>;

// 組の名前。Ctrl・Alt・Shift・Win を先に、残りは入れた順（2.101）
inline juce::String chordName(const KeyChord& c, const KeyNamer& namer = {})
{
    juce::StringArray parts;
    const auto name = [&](unsigned k) { return namer ? namer(k) : defaultKeyName(k); };
    for (const unsigned m : {vk::control, vk::menu, vk::shift, vk::lwin})
        if (c.has(m))
            parts.add(name(m));
    for (int i = 0; i < c.count; ++i)
        if (const unsigned k = c.keys[static_cast<size_t>(i)]; !isModifierKey(k))
            parts.add(name(k));
    return parts.joinIntoString(" + ");
}

// 押されたキーと組を比べる（2.101）。押しているキーでそろった組は全部動く。押し続けても繰り返さない
class ChordMatcher {
public:
    void setBindings(std::vector<KeyChord> bindings) { bindings_ = std::move(bindings); }
    const std::vector<KeyChord>& bindings() const { return bindings_; }
    void clearHeld() { held_.reset(); }
    bool isHeld(unsigned k) const { return held_[genericKey(k)]; }

    // 押し下げ。stillDown は「このキーを押す前に、そのキーがまだ押されているか」を Windows に聞く。
    // 離しの知らせが届かずに残ったキー（ロック画面を挟んだときなど）を外す。押し続けの繰り返しは stillDown が true になる
    template <typename StillDown>
    std::vector<int> press(unsigned key, StillDown stillDown)
    {
        key = genericKey(key);
        std::vector<int> fired;
        if (key == 0)
            return fired;
        for (unsigned k = 1; k < 256; ++k)
            if (held_[k] && !stillDown(k))
                held_.reset(k);
        if (held_[key])
            return fired;   // 押し続け
        held_.set(key);
        for (size_t i = 0; i < bindings_.size(); ++i)
            if (bindings_[i].has(key) && allHeld(bindings_[i]))
                fired.push_back(static_cast<int>(i));
        return fired;
    }
    std::vector<int> press(unsigned key) { return press(key, [this](unsigned k) { return held_[k]; }); }

    void release(unsigned key) { held_.reset(genericKey(key)); }
    // 今押しているキー（press の後に読むと、その押しの瞬間の状態）
    const std::bitset<256>& heldKeys() const { return held_; }

private:
    bool allHeld(const KeyChord& c) const
    {
        for (int i = 0; i < c.count; ++i)
            if (!held_[c.keys[static_cast<size_t>(i)]])
                return false;
        return !c.empty();
    }

    std::vector<KeyChord> bindings_;
    std::bitset<256> held_;
};

// マイクのミュートの 3 つ（両方・配信だけ・配信以外）の間の重なり（仕様書 2.123）。2.101 の「そろった組は全部動く」の例外。
// 3 つのうち片方の組がもう片方に入っているときは、キーの多い組だけ動く。働きは 1 つずつ届くので、
// 届いた順に「前に動いた 3 つのうちの組が、この押しの瞬間にまだ全部押されているか」を見る。
// held は働きを動かしたキーを押した瞬間のキーの状態（キーの離しが先に届いても狂わない）。キーのスレッドだけが使う。
// press と key はその押しの番号（キーを押すたびに 1 つ増える）と押したキー。前に動いた組は「同じ押しで動いた」か
// 「押したキーがその組に入っていない（その組を押したまま別のキーを足した）」ときだけ生きているとみなす。
// 前の押しで動いて離した組のキーを押し直して大きい組と一緒にそろったときに、古い控えへ戻さないため
class MicMuteGate {
public:
    enum class Do {
        Run,              // 動かす。動かす前の状態を残しておく
        Skip,             // もっと大きい組がもう動いた。動かさない
        RestoreThenRun,   // 先に動いた小さい組を戻して（残しておいた状態に戻す）から動かす
    };

    Do press(const KeyChord& chord, const std::bitset<256>& held, unsigned long long press, unsigned key)
    {
        const bool alive = !last_.empty() && allIn(last_, held) && (lastPress_ == press || !last_.has(key));
        if (alive && chord.count > last_.count && chordContains(chord, last_)) {
            remember(chord, press);
            return Do::RestoreThenRun;
        }
        if (alive && last_.count > chord.count && chordContains(last_, chord))
            return Do::Skip;
        remember(chord, press);   // 数が同じ組（同じ組を 2 つに入れた）や重ならない組は 2.101 のまま動く
        return Do::Run;
    }

private:
    static bool allIn(const KeyChord& c, const std::bitset<256>& held)
    {
        for (int i = 0; i < c.count; ++i)
            if (!held[c.keys[static_cast<size_t>(i)]])
                return false;
        return !c.empty();
    }
    void remember(const KeyChord& chord, unsigned long long press)
    {
        last_ = chord;
        lastPress_ = press;
    }

    KeyChord last_;
    unsigned long long lastPress_ = 0;
};

// キーを入れるとき（2.101）。組みたいキーを全部押してから離す。全部離れたときに決まる
struct ChordCapture {
    enum Phase { Idle, Waiting, Holding, Done, TooMany, Cancelled };
    Phase phase = Idle;
    KeyChord chord;
    std::bitset<256> down;
    bool tooMany = false;

    void begin()
    {
        *this = {};
        phase = Waiting;
    }
    bool active() const { return phase == Waiting || phase == Holding; }

    void key(unsigned k, bool isDown)
    {
        if (!active())
            return;
        k = genericKey(k);
        if (k == 0)
            return;
        if (isDown) {
            if (!down[k]) {
                down.set(k);
                if (!chord.has(k)) {
                    if (chord.count >= kMaxChordKeys)
                        tooMany = true;
                    else
                        chord.add(k);
                }
            }
            phase = Holding;
            return;
        }
        // 入れ始める前から押していたキーの離しは数えない
        if (!down[k])
            return;
        down.reset(k);
        if (down.none())
            phase = tooMany ? TooMany : (chord.count == 1 && chord.keys[0] == vk::escape ? Cancelled : Done);
    }
};

// 画面がキーを入れている様子を聞く形
struct KeyCaptureView {
    int phase = ChordCapture::Idle;
    juce::String text;   // 押しているキーの名前（入れている途中の目印）
    unsigned key = 0;    // 決まったときの Code（Mods は 0）
};

} // namespace unleashing::ui

#pragma once

// 画面の言語（仕様書 2.145）。日本語・英語・韓国語
// 画面の字は日本語で書いてあり、言語の表（LangTable.h）を日本語の文で引いて今の言語の字にする。
// 言語は起動の最初に 1 回だけ決めて、終わるまで変えない（選び直しは次の起動から効く）。
// 日本語のときは表を引かない。今までと同じ字をそのまま返す

#include <JuceHeader.h>

#include <array>
#include <atomic>
#include <string>
#include <string_view>
#include <unordered_map>

namespace unleashing::lang {

enum class Lang { Ja = 0, En = 1, Ko = 2 };

struct Entry {
    const char* ja;
    const char* en;
    const char* ko;
};

}  // namespace unleashing::lang

#include "LangTable.h"

namespace unleashing::lang {

inline std::atomic<int>& currentStore()
{
    static std::atomic<int> value{0};
    return value;
}
inline Lang current() { return static_cast<Lang>(currentStore().load(std::memory_order_relaxed)); }
inline bool isJa() { return current() == Lang::Ja; }
inline void setCurrent(Lang l) { currentStore().store(static_cast<int>(l)); }

// 設定に書く名前
inline const char* codeOf(Lang l) { return l == Lang::En ? "en" : l == Lang::Ko ? "ko" : "ja"; }
inline bool parse(const juce::String& code, Lang& out)
{
    if (code == "ja") { out = Lang::Ja; return true; }
    if (code == "en") { out = Lang::En; return true; }
    if (code == "ko") { out = Lang::Ko; return true; }
    return false;
}

// 設定に言語がないときは Windows の表示言語で決める。日本語なら日本語・韓国語なら韓国語・ほかは英語
inline Lang fromWindows()
{
    const auto display = juce::SystemStats::getDisplayLanguage().toLowerCase();
    if (display.startsWith("ja"))
        return Lang::Ja;
    if (display.startsWith("ko"))
        return Lang::Ko;
    return Lang::En;
}

inline const std::unordered_map<std::string_view, const Entry*>& index()
{
    static const auto map = [] {
        std::unordered_map<std::string_view, const Entry*> m;
        m.reserve(std::size(kTable) * 2);
        for (const auto& e : kTable)
            m.emplace(e.ja, &e);
        return m;
    }();
    return map;
}

inline const char* pick(const Entry& e)
{
    const char* s = current() == Lang::En ? e.en : e.ko;
    return s != nullptr && *s != 0 ? s : e.ja;
}

// 今の言語の字（表にない文はそのまま）
inline const char* find(std::string_view ja)
{
    const auto& m = index();
    const auto it = m.find(ja);
    return it == m.end() ? nullptr : pick(*it->second);
}

inline juce::String tr(const char* utf8)
{
    if (isJa())
        return juce::String::fromUTF8(utf8);
    // 描くたびに引くと重いので、文の場所ごとに覚えておく（スレッドごと）。同じ場所でも中身が違えば引き直す
    struct Cached {
        Lang lang;
        std::string source;
        juce::String shown;
    };
    thread_local std::unordered_map<const char*, Cached> cache;
    if (const auto it = cache.find(utf8); it != cache.end() && it->second.lang == current() && it->second.source == utf8)
        return it->second.shown;
    if (cache.size() > 8192)
        cache.clear();
    const char* t = find(utf8);
    auto shown = juce::String::fromUTF8(t != nullptr ? t : utf8);
    cache[utf8] = {current(), utf8, shown};
    return shown;
}

// 保存して見比べる名前（日本語のまま持つ）を画面に出すとき。表にあれば訳す。
// 「文（中身）」の形は、文だけを訳して中身はそのまま残す（例：VST の調べの失敗の理由とコード）
inline juce::String tr(const juce::String& s)
{
    if (isJa() || s.isEmpty())
        return s;
    const auto utf8 = s.toStdString();
    if (const char* t = find(utf8))
        return juce::String::fromUTF8(t);
    const auto open = s.indexOf(juce::String::fromUTF8("（"));
    if (open > 0 && s.endsWith(juce::String::fromUTF8("）"))) {
        const auto inner = s.substring(open + 1, s.length() - 1);
        const auto head = s.substring(0, open).toStdString();
        if (const char* t = find(head))
            return juce::String::fromUTF8(t) + " (" + inner + ")";
        // 表に「文（」の形で入っているとき（VST の調べの失敗「調べている最中に落ちました（c0000005）」など・仕様書 2.146）
        if (const char* t = find(head + "（"))
            return juce::String::fromUTF8(t) + inner + tr("）");
    }
    return s;
}

// 同じ日本語でも場所で訳を分けるとき（例：設定ウィンドウの見出しの「設定」と、トラックの小さなボタンの「設定」）。
// 表では「文」＋区切り＋「場所」で引く。区切りは文に出てこない見えない字（U+001F）。前は # で、文の # とぶつかった（仕様書 2.146）。
// なければ文だけで引く。日本語のときは文のまま
constexpr char kPlaceSeparator = '\x1f';

inline juce::String trIn(const char* utf8, const char* place)
{
    if (isJa())
        return juce::String::fromUTF8(utf8);
    const auto key = std::string(utf8) + kPlaceSeparator + place;
    if (const char* t = find(key))
        return juce::String::fromUTF8(t);
    return tr(utf8);
}

// 今の言語の字 → 日本語の文。字の幅で並びを決める所は日本語の幅で決めるため（仕様書 2.145）。
// 見つからなければ空
inline juce::String sourceOf(const juce::String& shown)
{
    if (isJa())
        return {};
    // 言語ごとに作る（試験では言語を切り替えて描くため）
    static const auto maps = [] {
        std::array<std::unordered_map<juce::String, juce::String>, 3> all;
        for (int l = 1; l < 3; ++l) {
            auto& m = all[static_cast<size_t>(l)];
            m.reserve(std::size(kTable) * 2);
            for (const auto& e : kTable) {
                const char* s = l == 1 ? e.en : e.ko;
                if (s == nullptr || *s == 0)
                    continue;
                std::string ja = e.ja;
                if (const auto sep = ja.find(kPlaceSeparator); sep != std::string::npos)
                    ja.resize(sep);   // 「文＋区切り＋場所」は文だけ
                m.emplace(juce::String::fromUTF8(s), juce::String::fromUTF8(ja.c_str()));
            }
        }
        return all;
    }();
    const auto& map = maps[static_cast<size_t>(current())];
    const auto it = map.find(shown);
    return it == map.end() ? juce::String() : it->second;
}

// 言語のボタンの字。それぞれの言語の字で書く
inline juce::String nativeName(Lang l)
{
    return l == Lang::En ? juce::String("English") : l == Lang::Ko ? juce::String::fromUTF8("한국어") : juce::String::fromUTF8("日本語");
}

// 選び直したときの一言。選んだ言語の字で出す
inline juce::String restartNote(Lang l)
{
    return l == Lang::En ? juce::String("Applies after restart") : l == Lang::Ko ? juce::String::fromUTF8("재시작 후 적용됩니다") : juce::String::fromUTF8("再起動で切り替わります");
}

// 設定（settings.xml）に画面の言語を書く属性の名前。本体の保存と起動のときの決め方で同じものを使う（最終チェック 1 回目の H6）
constexpr const char* kSettingsAttribute = "language";

// 起動のときに画面の言語を決める（仕様書 2.145）。窓と字を作る前に 1 回だけ呼ぶ。
// --lang ja|en|ko があればそれ。写し（--snapshot・--skin-preview）は日本語。ほかは dataFolder の settings.xml の言語で、なければ Windows の表示言語。
// 前は Main.cpp の中にあって試験から呼べず、属性の名前や読む場所が本体とずれても気づけなかった（H6）
inline Lang chooseAtStart(const juce::StringArray& args, const juce::File& dataFolder)
{
    Lang l = Lang::Ja;
    if (const int at = args.indexOf("--lang"); at >= 0 && parse(args[at + 1], l))
        return l;
    if (args.contains("--snapshot") || args.contains("--skin-preview"))
        return Lang::Ja;
    if (auto xml = juce::XmlDocument::parse(dataFolder.getChildFile("settings.xml")))
        if (parse(xml->getStringAttribute(kSettingsAttribute), l))
            return l;
    return fromWindows();
}

}  // namespace unleashing::lang

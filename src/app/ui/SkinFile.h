// スキンのファイル（仕様書 2.69）。JSON の文字で、色と今ある形の切り替えだけを書ける。
// スキンパック（仕様書 2.105）は zip の中に同じ書き方の skin.json と画像を入れたもの。12 か所の見た目を画像で差し替える。字の形は入れられない。
// 書いていない色と形は、もとにするスキン（base）のまま。読んだスキンは設定のフォルダの skins に写して、組み込みの後に並べる
#pragma once

#include <JuceHeader.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <vector>

#include "Theme.h"

#ifndef UNLEASHING_VERSION
#define UNLEASHING_VERSION "0.0"
#endif

namespace unleashing::ui {

inline constexpr const char* kSkinExtension = ".unleashing-skin";
inline constexpr const char* kSkinPackExtension = ".unleashing-skinpack";   // 仕様書 2.105
inline constexpr juce::int64 kMaxSkinPackBytes = 40 * 1024 * 1024;          // パック全体の上限（2.106 で 20 MB から上げた）
inline constexpr juce::int64 kMaxSkinDecodedBytes = 128 * 1024 * 1024;      // 広げた画像の合計の上限（2.106）
inline constexpr int kMaxSkinImageSide = 4096;                               // 画像 1 枚の縦と横の上限
inline constexpr int kMaxSkinDecor = 64;                                     // 飾りの上限（2.106）
inline constexpr int kMaxSkinDecorTries = kMaxSkinDecor * 4;                 // 読めない飾りを含めて見る数の上限（v1.00 の検査 1 回目）
inline constexpr juce::int64 kMaxSkinJsonBytes = 1024 * 1024;               // スキンのファイルとパックの skin.json の上限
inline constexpr int kMaxSkinNoticeItems = 20;                               // 知らせに並べる名前の数の上限（v1.00 の検査 1 回目）
inline constexpr int kMaxImportedSkins = 100;                                // 読み込めるスキンの数の上限（最終チェック 1 回目の D6）
inline constexpr int kMaxSkinKeys = 3000;                                    // スキンの項目の全部の数の上限（最終チェック 1 回目の D7・2026-11-22 に全部で数える形へ）
inline constexpr const char* kAppVersion = UNLEASHING_VERSION;

inline bool isSkinFileName(const juce::String& name) { return name.endsWithIgnoreCase(kSkinExtension) || name.endsWithIgnoreCase(kSkinPackExtension); }
inline bool isSkinPackFile(const juce::File& file) { return file.getFileName().endsWithIgnoreCase(kSkinPackExtension); }

// 版の比べ方。「0.32」と「1.0」のように点で分けた数で比べる。a が b より新しければ正
inline int compareVersions(const juce::String& a, const juce::String& b)
{
    juce::StringArray pa, pb;
    pa.addTokens(a.trim(), ".", {});
    pb.addTokens(b.trim(), ".", {});
    for (int i = 0; i < juce::jmax(pa.size(), pb.size()); ++i) {
        const int x = i < pa.size() ? pa[i].getIntValue() : 0;
        const int y = i < pb.size() ? pb[i].getIntValue() : 0;
        if (x != y)
            return x > y ? 1 : -1;
    }
    return 0;
}

struct SkinColourName {
    const char* name;
    std::uint32_t SkinPalette::*member;
};

inline const std::vector<SkinColourName>& skinColourNames()
{
    static const std::vector<SkinColourName> list = {
#define X(n) {#n, &SkinPalette::n},
        UNLEASHING_SKIN_COLOURS(X)
#undef X
    };
    return list;
}

struct SkinFlagName {
    const char* name;
    bool SkinStyle::*member;
};

inline const std::vector<SkinFlagName>& skinFlagNames()
{
    static const std::vector<SkinFlagName> list = {
        {"gradientRing", &SkinStyle::gradientRing}, {"gradientAccent", &SkinStyle::gradientAccent}, {"flatRows", &SkinStyle::flatRows},
        {"segmentedMeters", &SkinStyle::segmentedMeters}, {"roundThumb", &SkinStyle::roundThumb}, {"heartSwatch", &SkinStyle::heartSwatch},
        {"strawberries", &SkinStyle::strawberries}, {"monoValues", &SkinStyle::monoValues}, {"valuePill", &SkinStyle::valuePill},
        {"faderBox", &SkinStyle::faderBox}, {"valueLine", &SkinStyle::valueLine}, {"scaleTicks", &SkinStyle::scaleTicks},
        {"monitorBar", &SkinStyle::monitorBar}, {"dashedAdd", &SkinStyle::dashedAdd}, {"darkTitleBar", &SkinStyle::darkTitleBar},
        {"accentVertical", &SkinStyle::accentVertical}, {"valueBlack", &SkinStyle::valueBlack}, {"paperGrain", &SkinStyle::paperGrain},
    };
    return list;
}

struct SkinNumberName {
    const char* name;
    float SkinStyle::*member;
    float lowest, highest;   // 読むときにこの範囲へ収める。壊れた数で描けなくならないように
};

inline const std::vector<SkinNumberName>& skinNumberNames()
{
    static const std::vector<SkinNumberName> list = {
        {"meterOn", &SkinStyle::meterOn, 1.0f, 20.0f}, {"meterGap", &SkinStyle::meterGap, 0.0f, 10.0f},
        {"boxRound", &SkinStyle::boxRound, 0.0f, 4.0f}, {"panelRadius", &SkinStyle::panelRadius, 0.0f, 30.0f},
    };
    return list;
}

inline const char* capName(SkinStyle::Cap cap)
{
    switch (cap) {
        case SkinStyle::Cap::Bar: return "bar";
        case SkinStyle::Cap::Heart: return "heart";
        case SkinStyle::Cap::Classic: break;
    }
    return "classic";
}

// #RRGGBB か #AARRGGBB
inline juce::String skinColourText(std::uint32_t argb)
{
    const auto hex = [](std::uint32_t v, int digits) { return juce::String::toHexString(static_cast<juce::int64>(v)).toUpperCase().paddedLeft('0', digits); };
    return (argb >> 24) == 0xFFu ? "#" + hex(argb & 0xFFFFFFu, 6) : "#" + hex(argb, 8);
}

inline bool parseSkinColour(const juce::String& text, std::uint32_t& out)
{
    const auto t = text.trim();
    if (!t.startsWithChar('#'))
        return false;
    const auto hex = t.substring(1);
    if ((hex.length() != 6 && hex.length() != 8) || !hex.containsOnly("0123456789abcdefABCDEF"))
        return false;
    const auto v = static_cast<std::uint32_t>(hex.getHexValue64());
    out = hex.length() == 6 ? (0xFF000000u | v) : v;
    return true;
}

struct SkinParse {
    bool ok = false;
    juce::String error;          // 読めなかった理由
    juce::StringArray unknown;   // 知らないので飛ばした項目
    bool newer = false;          // 今の版より新しい Unleashing で作ったファイル
    ImportedSkin skin;
};

// 組み込みのスキンと同じ名前なら、名前の後に「（読み込み）」を付ける（仕様書 2.69）。
// 名前は ID（設定に残す）にもなるので、画面の言語で変えない。組み込みの日本語の名前と比べて、日本語の「（読み込み）」を付ける。
// 英語と韓国語では出すときに訳す（skinName）（仕様書 2.146）
inline juce::String importedSkinName(const juce::String& name)
{
    for (int i = 0; i < builtInSkinCount(); ++i)
        if (juce::String::fromUTF8(skinTable()[static_cast<size_t>(i)].name) == name)
            return name + juce::String::fromUTF8(kImportedSkinSuffix);
    return name;
}

// スキンの項目（{ } の中の「名前: 値」の組）が全部で kMaxSkinKeys より多いか。文字（"…" と '…'）の中の記号は数えない。
// JUCE の JSON の読み手は項目を足すたびに前の全部と比べるので、違う名前の項目を十数万書いたスキンは
// 読むたびに（起動のたびにも）数十秒止まった。読む前に数えて、多すぎる文は読まない（最終チェック 1 回目の D7）。
// 初めは 1 つの { } ごとに 1000 個だった。2026-11-22 にゆるいこが全部で数える形を選んだ。仕様どおりの形の最大は約 2050 個
// （部品の絵 55 か所 × 4 つの状態 × 最大 6 項目と飾り 64 枚 × 9 項目）なので、それを断らない 3000 個にした
inline bool tooManySkinKeys(const juce::String& text)
{
    int depth = 0;   // 開いている { と [ の数。外の「:」は数えない（前と同じ）
    int keys = 0;
    juce::juce_wchar quote = 0;
    for (auto p = text.getCharPointer(); !p.isEmpty();) {
        const auto c = p.getAndAdvance();
        if (quote != 0) {
            if (c == '\\' && !p.isEmpty())
                p.getAndAdvance();   // 「\"」などは文字の続き
            else if (c == quote)
                quote = 0;
            continue;
        }
        if (c == '"' || c == '\'')
            quote = c;
        else if (c == '{' || c == '[')
            ++depth;
        else if ((c == '}' || c == ']') && depth > 0)
            --depth;
        else if (c == ':' && depth > 0 && ++keys > kMaxSkinKeys)
            return true;
    }
    return false;
}

inline SkinParse parseSkin(const juce::String& text, const juce::String& fallbackName)
{
    SkinParse r;
    if (tooManySkinKeys(text)) {
        r.error = ja("読み込めませんでした（項目が多すぎます。全部で 3000 個までです）");
        return r;
    }
    const auto json = juce::JSON::parse(text);
    auto* object = json.getDynamicObject();
    if (object == nullptr) {
        r.error = ja("読み込めませんでした（スキンのファイルの形ではありません）");
        return r;
    }
    static const juce::StringArray known{"format", "version", "name", "author", "base", "colors", "style", "images", "decor"};   // images と decor はスキンパックが読む（2.105・2.106）
    for (const auto& property : object->getProperties())
        if (!known.contains(property.name.toString()))
            r.unknown.add(property.name.toString());

    auto& skin = r.skin;
    skin.name = object->getProperty("name").toString().trim().substring(0, 40);
    if (skin.name.isEmpty())
        skin.name = fallbackName.substring(0, 40);
    skin.name = importedSkinName(skin.name);
    skin.id = "file:" + skin.name;
    skin.author = object->getProperty("author").toString().trim().substring(0, 60);
    const auto version = object->getProperty("version").toString();
    r.newer = version.isNotEmpty() && compareVersions(version, kAppVersion) > 0;

    // もとにするスキン。書いていなければデフォルト
    const auto base = object->hasProperty("base") ? object->getProperty("base").toString().trim() : juce::String("default");
    int baseIndex = -1;
    for (int i = 0; i < builtInSkinCount(); ++i)
        if (base == skinTable()[static_cast<size_t>(i)].id)
            baseIndex = i;
    if (baseIndex < 0) {
        r.error = ja("読み込めませんでした（知らないもとのスキン：") + base + ja("）");
        return r;
    }
    skin.palette = skinTable()[static_cast<size_t>(baseIndex)].palette();
    skin.style = skinTable()[static_cast<size_t>(baseIndex)].style();

    // 色
    if (auto* colours = object->getProperty("colors").getDynamicObject()) {
        for (const auto& property : colours->getProperties()) {
            const auto key = property.name.toString();
            const auto it = std::find_if(skinColourNames().begin(), skinColourNames().end(), [&](const SkinColourName& c) { return key == c.name; });
            if (it == skinColourNames().end()) {
                r.unknown.add("colors." + key);
                continue;
            }
            std::uint32_t value = 0;
            if (!parseSkinColour(property.value.toString(), value)) {
                r.error = ja("読み込めませんでした（色の書き方が違います：") + key + ja("。#RRGGBB か #AARRGGBB で書きます）");
                return r;
            }
            skin.palette.*(it->member) = value;
        }
    }

    // 形
    if (auto* style = object->getProperty("style").getDynamicObject()) {
        for (const auto& property : style->getProperties()) {
            const auto key = property.name.toString();
            const auto& v = property.value;
            if (key == "cap") {
                const auto t = v.toString().trim().toLowerCase();
                if (t == "classic" || t == "bar" || t == "heart")
                    skin.style.cap = t == "bar" ? SkinStyle::Cap::Bar : t == "heart" ? SkinStyle::Cap::Heart : SkinStyle::Cap::Classic;
                else
                    r.unknown.add("style.cap=" + t);
                continue;
            }
            const auto flag = std::find_if(skinFlagNames().begin(), skinFlagNames().end(), [&](const SkinFlagName& f) { return key == f.name; });
            if (flag != skinFlagNames().end() && v.isBool()) {
                skin.style.*(flag->member) = static_cast<bool>(v);
                continue;
            }
            const auto number = std::find_if(skinNumberNames().begin(), skinNumberNames().end(), [&](const SkinNumberName& n) { return key == n.name; });
            if (number != skinNumberNames().end() && (v.isDouble() || v.isInt() || v.isInt64())) {
                const auto value = static_cast<float>(static_cast<double>(v));
                if (std::isfinite(value)) {
                    skin.style.*(number->member) = juce::jlimit(number->lowest, number->highest, value);
                    continue;
                }
            }
            r.unknown.add("style." + key);
        }
    }

    // 文字と地の明るさの差が足りないスキンは断る。画面が読めず、元に戻せなくなるため
    if (const auto problem = skinContrastProblem(skin.palette); problem.isNotEmpty()) {
        r.error = ja("読み込めませんでした（") + problem + ja("の明るさの差が足りず、画面が読めなくなります）");
        return r;
    }
    r.ok = true;
    return r;
}

// 全部の色と形を書いたファイル（配布の zip の見本）
inline juce::String skinToJson(const juce::String& name, const juce::String& base, const juce::String& author, const SkinPalette& p, const SkinStyle& s)
{
    juce::String out;
    out << "{\n";
    out << "  \"format\": \"unleashing-skin\",\n";
    out << "  \"version\": \"" << kAppVersion << "\",\n";
    out << "  \"name\": " << juce::JSON::toString(name) << ",\n";
    out << "  \"author\": " << juce::JSON::toString(author) << ",\n";
    out << "  \"base\": " << juce::JSON::toString(base) << ",\n";
    out << "  \"colors\": {\n";
    const auto& colours = skinColourNames();
    for (size_t i = 0; i < colours.size(); ++i)
        out << "    \"" << colours[i].name << "\": \"" << skinColourText(p.*(colours[i].member)) << "\"" << (i + 1 < colours.size() ? "," : "") << "\n";
    out << "  },\n";
    out << "  \"style\": {\n";
    for (const auto& f : skinFlagNames())
        out << "    \"" << f.name << "\": " << (s.*(f.member) ? "true" : "false") << ",\n";
    for (const auto& n : skinNumberNames())
        out << "    \"" << n.name << "\": " << juce::String(s.*(n.member), 2) << ",\n";
    out << "    \"cap\": \"" << capName(s.cap) << "\"\n";
    out << "  }\n";
    out << "}\n";
    return out;
}

// --- スキンパック（仕様書 2.105）---------------------------------------------------

// 画像の縦と横をファイルの頭から読む（PNG と JPEG）。大きすぎる画像を開く前に断るため。読めなければ false
inline bool skinImageSize(const juce::MemoryBlock& data, int& width, int& height)
{
    const auto* b = static_cast<const juce::uint8*>(data.getData());
    const size_t n = data.getSize();
    const auto be16 = [b](size_t at) { return (static_cast<int>(b[at]) << 8) | b[at + 1]; };
    const auto be32 = [b](size_t at) { return static_cast<juce::int64>((static_cast<juce::uint32>(b[at]) << 24) | (static_cast<juce::uint32>(b[at + 1]) << 16) | (static_cast<juce::uint32>(b[at + 2]) << 8) | b[at + 3]); };
    static const juce::uint8 png[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    if (n >= 24 && std::memcmp(b, png, 8) == 0 && std::memcmp(b + 12, "IHDR", 4) == 0) {
        const auto w = be32(16), h = be32(20);
        if (w <= 0 || h <= 0 || w > 1000000 || h > 1000000)
            return false;
        width = static_cast<int>(w);
        height = static_cast<int>(h);
        return true;
    }
    if (n >= 4 && b[0] == 0xFF && b[1] == 0xD8) {
        size_t at = 2;
        while (at + 9 < n) {
            if (b[at] != 0xFF) {
                ++at;
                continue;
            }
            const int marker = b[at + 1];
            if (marker == 0xFF) {
                ++at;
                continue;
            }
            if (marker == 0xD8 || marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) {
                at += 2;
                continue;
            }
            const int length = be16(at + 2);
            const bool frame = marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC;
            if (frame) {
                height = be16(at + 5);
                width = be16(at + 7);
                return width > 0 && height > 0;
            }
            if (length < 2)
                return false;
            at += 2 + static_cast<size_t>(length);
        }
    }
    return false;
}

// スキンパックを読む。skin.json は今のスキンのファイルと同じ書き方で、images に画像を書く（2.105）。
// プレミアムスキンパック（2.106）：状態の絵・file2x・outset・text・decor。
// 読めない画像は飛ばして skipped に名前を入れる。skin.json が読めないパックと、広げると大きすぎるパックは断る
inline SkinParse parseSkinPack(const juce::File& file, juce::StringArray& skipped)
{
    SkinParse r;
    if (!file.existsAsFile()) {
        r.error = ja("読み込めませんでした（ファイルが見つかりません）");
        return r;
    }
    if (file.getSize() > kMaxSkinPackBytes) {
        r.error = ja("読み込めませんでした（スキンパックは 40 MB までです）");
        return r;
    }
    juce::ZipFile zip(file);
    // skin.json を探す。zip のいちばん上か、フォルダごと固めたときはそのフォルダの中
    int jsonAt = -1;
    int depth = 1 << 20;
    juce::String folder;
    juce::int64 total = 0;
    for (int i = 0; i < zip.getNumEntries(); ++i) {
        const auto* entry = zip.getEntry(i);
        total += entry->uncompressedSize;
        const auto name = entry->filename.replaceCharacter('\\', '/');
        if (name.equalsIgnoreCase("skin.json") || name.endsWithIgnoreCase("/skin.json")) {
            const int d = name.length() - name.removeCharacters("/").length();
            if (d < depth) {
                depth = d;
                jsonAt = i;
                folder = name.containsChar('/') ? name.upToLastOccurrenceOf("/", true, false) : juce::String();   // 見つからないと全部を返すので
            }
        }
    }
    if (jsonAt < 0) {
        r.error = ja("読み込めませんでした（スキンパックの中に skin.json がありません）");
        return r;
    }
    if (total > kMaxSkinPackBytes) {
        r.error = ja("読み込めませんでした（スキンパックは中身を広げて 40 MB までです）");
        return r;
    }
    // skin.json はスキンのファイルと同じく 1 MB まで。大きな JSON は読むのに時間がかかり、起動のたびに止まる（v1.00 の検査 1 回目）
    if (zip.getEntry(jsonAt)->uncompressedSize > kMaxSkinJsonBytes) {
        r.error = ja("読み込めませんでした（skin.json は 1 MB までです）");
        return r;
    }
    // 画像の名前から番号を引く表。区切りは「/」に揃えて、大文字と小文字は分けない。Windows の PowerShell 5.1 の
    // Compress-Archive は区切りを「\」で書くので、名前のままでは見つからず、画像を全部飛ばしていた（v1.00 の検査 1 回目）
    std::map<juce::String, int> entryIndex;
    for (int i = 0; i < zip.getNumEntries(); ++i)
        entryIndex.emplace(zip.getEntry(i)->filename.replaceCharacter('\\', '/').toLowerCase(), i);   // 同じ名前は先のもの（前と同じ）
    const auto readEntry = [&zip](int index, juce::MemoryBlock& out, juce::int64 limit) {
        std::unique_ptr<juce::InputStream> in(zip.createStreamForEntry(index));
        if (in == nullptr)
            return false;
        out.reset();
        in->readIntoMemoryBlock(out, limit);
        return out.getSize() > 0;
    };
    juce::MemoryBlock jsonData;
    // 目次に元の大きさを 0 と書いた skin.json は読まない（最終チェック 1 回目の D3。画像と同じ）
    if (zip.getEntry(jsonAt)->uncompressedSize <= 0 || !readEntry(jsonAt, jsonData, kMaxSkinJsonBytes + 1)) {
        r.error = ja("読み込めませんでした（skin.json を開けません）");
        return r;
    }
    // 圧縮しない形で、zip の目次に書いた大きさより大きな中身を入れたものも断る（v1.00 の検査 2 回目）
    if (static_cast<juce::int64>(jsonData.getSize()) > kMaxSkinJsonBytes) {
        r.error = ja("読み込めませんでした（skin.json は 1 MB までです）");
        return r;
    }
    // BOM 付きの UTF-8 や UTF-16 でも読む（スキンのファイルを読む loadFileAsString と同じ。前は BOM が残った）
    const auto text = juce::String::createStringFromData(jsonData.getData(), static_cast<int>(jsonData.getSize()));
    r = parseSkin(text, file.getFileNameWithoutExtension());
    if (!r.ok)
        return r;

    const auto json = juce::JSON::parse(text);
    auto* top = json.getDynamicObject();
    if (top == nullptr)
        return r;

    // 画像を 1 枚読む。開く前にファイルの頭で縦横を見て、広げた合計が 128 MB を超えないかを確かめる。
    // 同じ画像をいくつの部品で使っても、読んで広げるのは 1 回だけ（絵は共有する）。前は名前のたびに読み直して、
    // 同じ大きな画像を何百か所にも書いたパックで読み込み（と起動）が長く止まった（v1.00 の検査 1 回目）
    juce::int64 decoded = 0;
    bool tooBig = false;
    std::map<int, juce::Image> readImages;   // 読めた画像
    std::set<int> unreadable;                // 読めなかった画像
    const auto readImage = [&](const juce::String& name, juce::Image& out) {
        const auto fileName = name.trim().replaceCharacter('\\', '/');
        int index = -1;
        if (fileName.isNotEmpty() && !fileName.contains("..")) {
            const auto found = entryIndex.find((folder + fileName).toLowerCase());
            index = found != entryIndex.end() ? found->second : -1;
        }
        const auto lower = fileName.toLowerCase();
        const bool knownType = lower.endsWith(".png") || lower.endsWith(".jpg") || lower.endsWith(".jpeg");
        if (index < 0 || !knownType || unreadable.count(index) != 0)
            return false;
        if (const auto done = readImages.find(index); done != readImages.end()) {
            out = done->second;
            return true;
        }
        juce::MemoryBlock data;
        int w = 0, h = 0;
        // 目次に書いた元の大きさまでしか読まない。0 と書いた項目は読まない。目次の合計は上で 40 MB までにしたので、広げる量もその中に収まる。
        // 前は 1 項目ずつ 40 MB まで広げたので、目次に 0 と書いた項目を何百も入れたパックで、読み込みと起動のたびに長く固まった（最終チェック 1 回目の D3）
        const auto declared = zip.getEntry(index)->uncompressedSize;
        if (declared <= 0 || !readEntry(index, data, declared + 1) || static_cast<juce::int64>(data.getSize()) > declared || !skinImageSize(data, w, h)
            || w > kMaxSkinImageSide || h > kMaxSkinImageSide) {
            unreadable.insert(index);
            return false;
        }
        decoded += static_cast<juce::int64>(w) * h * 4;
        if (decoded > kMaxSkinDecodedBytes) {
            tooBig = true;
            return false;
        }
        out = juce::ImageFileFormat::loadFrom(data.getData(), data.getSize());
        if (!out.isValid() || out.getWidth() > kMaxSkinImageSide || out.getHeight() > kMaxSkinImageSide) {
            out = {};
            unreadable.insert(index);
            return false;
        }
        readImages.emplace(index, out);
        return true;
    };
    const auto readNumbers = [](const juce::var& v, int (&out)[4], int lowest, int highest) {
        auto* list = v.getArray();
        if (list == nullptr || list->size() != 4)
            return false;
        for (int i = 0; i < 4; ++i) {
            const auto& n = (*list)[i];
            const double value = n.isDouble() || n.isInt() || n.isInt64() ? static_cast<double>(n) : 0.0;
            out[i] = std::isfinite(value) ? juce::jlimit(lowest, highest, juce::roundToInt(value)) : 0;
        }
        return true;
    };

    if (auto* images = top->getProperty("images").getDynamicObject()) {
        for (const auto& property : images->getProperties()) {
            const auto key = property.name.toString();
            if (!isSkinImageKey(key)) {
                r.unknown.add("images." + key);
                continue;
            }
            // "box.png" か {"file": "box.png", "file2x": "box@2x.png", "slice": [6, 6, 6, 6], "outset": [8, 8, 8, 8], "mode": "cover", "text": "#101010"}
            juce::String fileName, file2x, mode;
            const juce::var* slice = nullptr;
            const juce::var* outset = nullptr;
            juce::String textColour;
            const auto& v = property.value;
            if (v.isString()) {
                fileName = v.toString();
            } else if (auto* o = v.getDynamicObject()) {
                fileName = o->getProperty("file").toString();
                file2x = o->getProperty("file2x").toString();
                if (o->hasProperty("slice"))
                    slice = &o->getProperty("slice");
                if (o->hasProperty("outset"))
                    outset = &o->getProperty("outset");
                mode = o->getProperty("mode").toString().trim().toLowerCase();
                textColour = o->getProperty("text").toString();
            }
            SkinImage part;
            if (!readImage(fileName, part.image)) {
                if (tooBig)
                    break;
                skipped.add(key);
                continue;
            }
            if (file2x.isNotEmpty() && !readImage(file2x, part.image2x)) {
                if (tooBig)
                    break;
                skipped.add(key + " (file2x)");
                part.image2x = {};
            }
            if (slice != nullptr) {
                if (readNumbers(*slice, part.slice, 0, juce::jmax(part.image.getWidth(), part.image.getHeight()))) {
                    part.slice[0] = juce::jmin(part.slice[0], part.image.getWidth());
                    part.slice[2] = juce::jmin(part.slice[2], part.image.getWidth());
                    part.slice[1] = juce::jmin(part.slice[1], part.image.getHeight());
                    part.slice[3] = juce::jmin(part.slice[3], part.image.getHeight());
                    // 左と右（上と下）で画像の幅を超えたら伸ばす所がない。全体を伸ばす
                    if (part.slice[0] + part.slice[2] >= part.image.getWidth() || part.slice[1] + part.slice[3] >= part.image.getHeight())
                        std::fill(std::begin(part.slice), std::end(part.slice), 0);
                } else {
                    r.unknown.add("images." + key + ".slice");
                }
            }
            const auto base = key.upToFirstOccurrenceOf(".", false, false);
            if (outset != nullptr) {
                const bool allowed = base == "topBar" || base == "column" || base == "popup";
                if (!allowed || !readNumbers(*outset, part.outset, 0, 64)) {
                    std::fill(std::begin(part.outset), std::end(part.outset), 0);
                    r.unknown.add("images." + key + ".outset");
                }
            }
            if (mode.isNotEmpty()) {
                if (key != "window" || (mode != "cover" && mode != "stretch" && mode != "tile"))
                    r.unknown.add("images." + key + ".mode=" + mode);
                else
                    part.mode = mode == "tile" ? SkinImage::Mode::Tile : mode == "stretch" ? SkinImage::Mode::Stretch : SkinImage::Mode::Cover;
            }
            if (textColour.isNotEmpty()) {
                std::uint32_t argb = 0;
                if (parseSkinColour(textColour, argb)) {
                    part.hasText = true;
                    part.text = juce::Colour(argb);
                } else {
                    r.unknown.add("images." + key + ".text");
                }
            }
            r.skin.images[key] = std::move(part);
        }
    }

    // 飾り（2.106）
    static const juce::StringArray anchors{"topLeft", "top", "topRight", "left", "center", "right", "bottomLeft", "bottom", "bottomRight"};
    if (!tooBig) {
        if (auto* list = top->getProperty("decor").getArray()) {
            for (int i = 0; i < list->size(); ++i) {
                const auto label = "decor[" + juce::String(i) + "]";
                // 読めない飾りも数える。前は読めた数だけを数えていて、読めない飾りを何百万も書いたパックで止まった（v1.00 の検査 1 回目）
                if (static_cast<int>(r.skin.decor.size()) >= kMaxSkinDecor || i >= kMaxSkinDecorTries) {
                    r.unknown.add(ja("飾りは 64 枚まで（") + juce::String(list->size()) + ja(" 枚あった）"));
                    break;
                }
                auto* o = (*list)[i].getDynamicObject();
                if (o == nullptr) {
                    r.unknown.add(label);
                    continue;
                }
                SkinDecor d;
                d.on = o->getProperty("on").toString().trim();
                const bool onOk = d.on == "window" || d.on == "topBar" || d.on == "popup" || d.on == "column" || (d.on.startsWith("column.") && skinImageParts().contains(d.on));
                if (!onOk) {
                    r.unknown.add(label + ".on=" + d.on);
                    continue;
                }
                if (!readImage(o->getProperty("file").toString(), d.art.image)) {
                    if (tooBig)
                        break;
                    skipped.add(label);
                    continue;
                }
                const auto file2x = o->getProperty("file2x").toString();
                if (file2x.isNotEmpty() && !readImage(file2x, d.art.image2x)) {
                    if (tooBig)
                        break;
                    skipped.add(label + " (file2x)");
                    d.art.image2x = {};
                }
                const auto anchor = o->getProperty("anchor").toString().trim();
                d.anchor = anchor.isEmpty() ? 0 : anchors.indexOf(anchor);
                if (d.anchor < 0) {
                    r.unknown.add(label + ".anchor=" + anchor);
                    d.anchor = 0;
                }
                const auto number = [&](const char* name, float fallback, float lowest, float highest) {
                    const auto& v = o->getProperty(name);
                    if (!(v.isDouble() || v.isInt() || v.isInt64()))
                        return fallback;
                    const auto value = static_cast<float>(static_cast<double>(v));
                    return std::isfinite(value) ? juce::jlimit(lowest, highest, value) : fallback;
                };
                d.x = number("x", 0.0f, -4096.0f, 4096.0f);
                d.y = number("y", 0.0f, -4096.0f, 4096.0f);
                d.width = number("width", 0.0f, 0.0f, 4096.0f);
                d.height = number("height", 0.0f, 0.0f, 4096.0f);
                d.opacity = number("opacity", 1.0f, 0.0f, 1.0f);
                r.skin.decor.push_back(std::move(d));
            }
        }
    }
    if (tooBig) {
        r.ok = false;
        r.error = ja("読み込めませんでした（画像を広げると 128 MB を超えます）");
        return r;
    }
    return r;
}

// 知らせに並べる名前。多いときは 20 個までにして「ほか n 個」を付ける（v1.00 の検査 1 回目。前は何百万でも全部つないだ）
inline juce::String skinNoticeList(const juce::StringArray& names)
{
    if (names.size() <= kMaxSkinNoticeItems)
        return names.joinIntoString(ja("・"));
    juce::StringArray head;
    for (int i = 0; i < kMaxSkinNoticeItems; ++i)
        head.add(names[i]);
    return head.joinIntoString(ja("・")) + ja("・ほか ") + juce::String(names.size() - kMaxSkinNoticeItems) + ja(" 個");
}

// 読めなかった画像の知らせ（仕様書 2.105）
inline juce::String skippedImagesText(const juce::StringArray& skipped)
{
    return skipped.isEmpty() ? juce::String() : ja("読めなかった画像を飛ばしました（") + skinNoticeList(skipped) + ja("）");
}

// 設定のフォルダの skins を読み直す。読めないファイルは飛ばす。スキンパックも読む（2.105）
inline void loadImportedSkins(const juce::File& folder)
{
    auto& list = importedSkins();
    list.clear();
    auto files = folder.findChildFiles(juce::File::findFiles, false, juce::String("*") + kSkinExtension + ";*" + kSkinPackExtension);
    files.sort();
    for (const auto& f : files) {
        // 読むのは 100 個まで。全部を起動のたびに読んで広げたまま持つので、数に上限がないと重くなる（最終チェック 1 回目の D6）
        if (static_cast<int>(list.size()) >= kMaxImportedSkins)
            break;
        const bool pack = isSkinPackFile(f);
        if (f.getSize() > (pack ? kMaxSkinPackBytes : kMaxSkinJsonBytes))
            continue;
        juce::StringArray skipped;
        auto r = pack ? parseSkinPack(f, skipped) : parseSkin(f.loadFileAsString(), f.getFileNameWithoutExtension());
        if (!r.ok)
            continue;
        if (std::any_of(list.begin(), list.end(), [&](const ImportedSkin& s) { return s.id == r.skin.id; }))
            continue;
        r.skin.fileName = f.getFileName();
        list.push_back(std::move(r.skin));
    }
}

struct SkinImport {
    juce::String error;    // 読めなかった理由。空なら読めた
    juce::String notice;   // 読めたけれど伝えること（知らない項目・新しい版）
    bool exists = false;   // 読んだスキンと同じ名前がある。上書きしてよいか聞く
    int index = -1;        // 読んだスキンの番号
    juce::String name;
};

inline SkinImport importSkinInto(const juce::File& folder, const juce::File& source, bool overwrite)
{
    SkinImport result;
    const bool pack = isSkinPackFile(source);
    if (!source.existsAsFile() || source.getSize() > (pack ? kMaxSkinPackBytes : kMaxSkinJsonBytes)) {
        result.error = pack ? ja("読み込めませんでした（ファイルが見つからないか、40 MB より大きいスキンパックです）") : ja("読み込めませんでした（ファイルが見つからないか、大きすぎます）");
        return result;
    }
    juce::StringArray skipped;
    const auto text = pack ? juce::String() : source.loadFileAsString();
    auto r = pack ? parseSkinPack(source, skipped) : parseSkin(text, source.getFileNameWithoutExtension());
    if (!r.ok) {
        result.error = r.error;
        return result;
    }
    const auto extension = pack ? kSkinPackExtension : kSkinExtension;
    result.name = r.skin.name;
    const auto& list = importedSkins();
    const auto same = std::find_if(list.begin(), list.end(), [&](const ImportedSkin& s) { return s.id == r.skin.id; });
    if (same != list.end() && !overwrite) {
        result.exists = true;
        return result;
    }
    // 読み込めるのは 100 個まで。同じ名前の上書きは数が増えないので断らない（最終チェック 1 回目の D6）
    if (same == list.end() && static_cast<int>(list.size()) >= kMaxImportedSkins) {
        result.error = ja("スキンは 100 個まで読み込めます");
        return result;
    }
    folder.createDirectory();
    // 同じ名前のスキンを上書きするとき、色だけのスキンとスキンパックの入れ替えなら拡張子も替える（2.105）
    const bool sameKind = same != list.end() && same->fileName.endsWithIgnoreCase(extension) && (pack || !same->fileName.endsWithIgnoreCase(kSkinPackExtension));
    const auto replaced = same != list.end() && !sameKind ? folder.getChildFile(same->fileName) : juce::File();
    const auto target = sameKind ? folder.getChildFile(same->fileName)
                                 : folder.getChildFile(juce::File::createLegalFileName(r.skin.name) + extension).getNonexistentSibling(false);
    // JUCE の置き換えは AppData が振り向けられた起動で必ず失敗する。そのときは直接書く（v0.34 の検査 1 回目）
    const auto writeDirect = [&] {
        juce::FileOutputStream out(target);
        if (!out.openedOk() || !out.setPosition(0) || out.truncate().failed())
            return false;
        if (pack) {
            juce::MemoryBlock data;
            return source.loadFileAsData(data) && out.write(data.getData(), data.getSize()) && (out.flush(), out.getStatus().wasOk());
        }
        return out.writeText(text.replace("\r\n", "\n"), false, false, nullptr) && (out.flush(), out.getStatus().wasOk());
    };
    const bool copied = target == source || (pack ? source.copyFileTo(target) : target.replaceWithText(text, false, false, "\n")) || writeDirect();
    if (!copied) {
        result.error = ja("読み込めませんでした（設定のフォルダに写せませんでした）");
        return result;
    }
    if (replaced != juce::File() && replaced != target)
        replaced.deleteFile();
    // 写すと元の読み取り専用の属性も付いてくる。付いたままだと後で外せない（最終チェック 1 回目の G3）
    target.setReadOnly(false);
    loadImportedSkins(folder);
    // 名前のないスキンは、写したファイルの名前が名前になる。元のファイルの名前と違う（記号を除いた・同じ名前があった）と見つからなかった（検査・2026-11-12）
    const auto& now = importedSkins();
    const auto written = std::find_if(now.begin(), now.end(), [&](const ImportedSkin& s) { return s.fileName == target.getFileName(); });
    if (written != now.end())
        result.name = written->name;
    result.index = skinIndexOf(written != now.end() ? written->id : r.skin.id);
    if (!isImportedSkin(result.index)) {
        result.error = ja("読み込めませんでした");
        result.index = -1;
        return result;
    }
    juce::StringArray notes;
    if (!r.unknown.isEmpty())
        notes.add(ja("知らない項目を飛ばしました（") + skinNoticeList(r.unknown) + ja("）"));
    if (r.newer)
        notes.add(ja("新しいバージョンで作ったスキンです。一部が出ないことがあります"));
    if (!skipped.isEmpty())
        notes.add(skippedImagesText(skipped));   // 仕様書 2.105
    result.notice = notes.joinIntoString(ja("。"));
    return result;
}

inline bool removeImportedSkin(const juce::File& folder, int index)
{
    const auto* skin = importedSkinAt(index);
    if (skin == nullptr)
        return false;
    // 消せたかを返す。前は結果を見ずに true を返したので、読み取り専用やほかのアプリがつかんでいるファイルで
    // 「外しました」と出ても一覧に残った（最終チェック 1 回目の G3）
    const auto file = folder.getChildFile(skin->fileName);
    file.setReadOnly(false);
    const bool removed = file.deleteFile();
    loadImportedSkins(folder);
    return removed;
}

} // namespace unleashing::ui

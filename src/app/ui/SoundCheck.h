// 配信前の音合わせの判定（仕様書 2.66）。決め方はゆるいこ（2026-11-10）。○△× は使わず、緑と赤の 2 つ。
// 配信に流れる音は下限だけを見る（−14 LUFS を超えてはダメという決まりはない）。数字は YouTube の広告の大きさ（−19 LUFS）から
#pragma once

#include <JuceHeader.h>

#include <cmath>

#include "MixerModel.h"
#include "Theme.h"

namespace unleashing::ui {

enum class CheckGenre { Talk = 0, Game = 1, Singing = 2, Asmr = 3 };

struct CheckLine {
    juce::String value;    // 数字の部分（「全体 −17.2 LUFS」）
    juce::String verdict;  // 言葉（「広告より大きな音です」）
    bool green = false;
    bool measured = true;  // false なら value は空で、verdict に測れなかった理由
};

struct CheckResult {
    CheckLine stream, voice;
};

struct SoundCheckRules {
    static constexpr double kSeconds = 10.0;           // 測る長さ
    static constexpr double kAdLufs = -19.0;           // YouTube の広告の大きさ。配信の平均がこれより小さくなければ広告のほうが大きくなりすぎない
    static constexpr double kAsmrLufs = -24.0;         // ASMR の下限（ゆるいこ「広告も−24LUFSで流れるものもあるから」）
    static constexpr double kVoiceGapDb = 6.0;         // 声とほかの音の差（雑談・ゲーム・ASMR）
    static constexpr double kSingingGapDb = 5.0;       // 歌枠（生歌 7 本の解析で、歌は MR より 5.3〜11.7 dB 大きかった）
    static constexpr double kVoicedSeconds = 3.0;      // 声がこれより短ければ声は測れない
};

inline bool hasLufs(double v) { return v > -900.0; }
inline double round1(double v) { return std::round(v * 10.0) / 10.0; }

// −17.2 のように 0.1 で丸めて書く。負は数学のマイナス
inline juce::String signedNumber(double v)
{
    const double r = round1(v);
    return (r < 0.0 ? juce::String::fromUTF8("−") : juce::String()) + juce::String(std::abs(r), 1);
}

// 配信の中の声。マスターの VST やリミッターで大きさが変わるので、「配信に流れる音の全体＋（声の全体−マスターの前の全体）」で出す
inline double voiceInStream(const SoundCheckView& v)
{
    if (!hasLufs(v.voiceIntegrated))
        return -999.0;
    if (!hasLufs(v.streamIntegrated) || !hasLufs(v.preIntegrated))
        return v.voiceIntegrated;
    return v.streamIntegrated + (v.voiceIntegrated - v.preIntegrated);
}

inline CheckResult judgeSoundCheck(CheckGenre genre, const SoundCheckView& v, bool voiceWasMuted)
{
    CheckResult r;
    // 配信に流れる音
    if (!hasLufs(v.streamIntegrated)) {
        r.stream.measured = false;
        r.stream.verdict = ja("音がありませんでした");
    } else {
        const double s = round1(v.streamIntegrated);
        r.stream.value = ja("全体 ") + signedNumber(s) + " LUFS";
        if (s >= SoundCheckRules::kAdLufs) {
            r.stream.green = true;
            r.stream.verdict = ja("広告より大きな音です");
        } else if (genre == CheckGenre::Asmr && s >= SoundCheckRules::kAsmrLufs) {
            r.stream.green = true;
            r.stream.verdict = ja("広告のほうが大きくなることがあります");
        } else {
            r.stream.verdict = ja("広告より小さな音です");
        }
    }

    // 声
    if (voiceWasMuted) {
        r.voice.measured = false;
        r.voice.verdict = ja("声がミュートされていました");
        return r;
    }
    if (v.voicedSeconds < SoundCheckRules::kVoicedSeconds || !hasLufs(v.voiceIntegrated)) {
        r.voice.measured = false;
        r.voice.verdict = ja("声が測れませんでした（10 秒のうち 3 秒以上喋ってください）");
        return r;
    }
    const double voice = round1(voiceInStream(v));
    const bool noOther = !hasLufs(v.otherIntegrated);
    const double gap = noOther ? 0.0 : round1(v.voiceIntegrated - v.otherIntegrated);
    const double lower = genre == CheckGenre::Asmr ? SoundCheckRules::kAsmrLufs : SoundCheckRules::kAdLufs;
    const double need = genre == CheckGenre::Singing ? SoundCheckRules::kSingingGapDb : SoundCheckRules::kVoiceGapDb;
    r.voice.value = signedNumber(voice) + " LUFS";
    if (noOther)
        r.voice.value += ja("・ほかの音なし");
    else if (gap >= 0.0)
        r.voice.value += ja("・ほかの音より ") + juce::String(gap, 1) + ja(" dB 大きい");
    else
        r.voice.value += ja("・ほかの音より ") + juce::String(-gap, 1) + ja(" dB 小さい");
    // どちらか片方だけ足りないときも赤（ゆるいこ「それでいい」2026-11-10）
    r.voice.green = voice >= lower && (noOther || gap >= need);
    r.voice.verdict = r.voice.green ? ja("大きな声で喋れています") : ja("小さな声か他の音に埋もれています");
    return r;
}

} // namespace unleashing::ui

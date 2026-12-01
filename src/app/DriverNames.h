#pragma once

// 設定とセーブデータに残す機材の名前（仕様書 2.146）。画面の字ではなく鍵なので、画面の言語で変えない（画面に出すときは ui::tr で訳す）。
// 本体（AppCore）・セーブデータの読み替え（MixerController）・画面の見本（DemoModel）で同じ字を使うため、ここにだけ書く

#include <JuceHeader.h>

namespace unleashing::drivernames {

// ASIO の代わりに WASAPI で開く「機材」の名前（仕様書 2.36）
inline juce::String wasapi() { return juce::String::fromUTF8("USB マイクの接続（WASAPI）"); }

// 2026-11-08 までの版で残した WASAPI の名前。読んだら今の名前に直す
inline juce::String oldWasapi() { return juce::String::fromUTF8("Windows の音（WASAPI）"); }

}  // namespace unleashing::drivernames

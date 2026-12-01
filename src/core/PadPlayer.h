// ポン出し（仕様書 5.10）。あらかじめ読み込んだ音を、押した瞬間に鳴らす。
// 音は読み込みの側でメモリへ展開してあるので、音のスレッドではファイルを読まない。確保もロックもしない。
// 鳴っている行をもう一度押すと止まる。短く絞るのでクリックが出ない。ほかの行とは重なる。
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace unleashing {

struct PadSound {
    std::vector<float> left, right;
    float matchGain = 1.0f;   // 大きさを揃える倍率（仕様書 2.65）。読み込みの側で測る
};

class PadPlayer {
public:
    static constexpr int kPads = 11;   // v0.23 で 10・v1.00 で 11（仕様書 2.110）
    static constexpr double kStopMs = 5.0;

    // --- 画面のスレッド ---------------------------------------------------------------

    // 入れ替えた古い音は、音のスレッドが手放すまで消さない。2 秒待てば十分（AppCore が持っている）
    // 入れ替えるたびに番号も進める。古い音を消した後に新しい音が同じ番地に来ても、鳴っていた古い音を続けない（検査・2026-11-12）
    void setSound(int pad, const PadSound* sound)
    {
        sounds_[index(pad)].store(sound, std::memory_order_release);
        serials_[index(pad)].fetch_add(1, std::memory_order_release);
    }
    void trigger(int pad) { triggers_[index(pad)].fetch_add(1, std::memory_order_relaxed); }
    void stop(int pad) { stops_[index(pad)].fetch_add(1, std::memory_order_relaxed); }
    bool playing(int pad) const { return playing_[index(pad)].load(std::memory_order_relaxed); }
    bool sounding(int pad) const { return sounding_[index(pad)].load(std::memory_order_relaxed); }   // 絞っている間も入る
    // 押したときの動き。鳴っていれば止めて、鳴っていなければ頭から鳴らす。キーのスレッドからも呼ぶ。
    // 「重ねて再生」（仕様書 2.126）のときは、鳴っていても止めずに頭から重ねて鳴らす
    void toggle(int pad)
    {
        if (overlap_.load(std::memory_order_relaxed) || !playing(pad))
            trigger(pad);
        else
            stop(pad);
    }

    // 再生中に同じ行を押したとき：false は「再生停止」、true は「重ねて再生」（仕様書 2.126）。画面のスレッドから
    void setOverlap(bool on) { overlap_.store(on, std::memory_order_relaxed); }
    bool overlap() const { return overlap_.load(std::memory_order_relaxed); }

    // --- 音のスレッド -----------------------------------------------------------------

    void prepare(double sampleRate)
    {
        fadeStep_ = static_cast<float>(1.0 / (kStopMs * 0.001 * sampleRate));
    }

    // 大きさを揃えるか（仕様書 2.65）。鳴らし始めに読むので、切り替えは次に鳴らす音から効く
    void setMatch(bool on) { match_ = on; }

    // 足して返す。呼ぶ側が先に 0 で埋めておく
    void pull(float* left, float* right, int n)
    {
        for (size_t p = 0; p < static_cast<size_t>(kPads); ++p) {
            auto& pad = voices_[p];
            auto& layers = (*layers_)[p];
            const uint32_t serial = serials_[p].load(std::memory_order_acquire);
            const PadSound* sound = sounds_[p].load(std::memory_order_acquire);
            // 入れ替えられた音にはもう触らない。列がポン出しでない間は呼ばれないので、番地だけでは見分けられない
            if (pad.main.sound != nullptr && (pad.main.sound != sound || pad.main.serial != serial))
                pad.main = {};
            if (pad.tail.sound != nullptr && (pad.tail.sound != sound || pad.tail.serial != serial))
                pad.tail = {};
            for (auto& layer : layers)
                if (layer.sound != nullptr && (layer.sound != sound || layer.serial != serial))
                    layer = {};
            const uint32_t stops = stops_[p].load(std::memory_order_relaxed);
            if (stops != seenStops_[p]) {
                seenStops_[p] = stops;
                // 絞っている間は tail と同じ扱い。main のまま絞り切る
                if (pad.main.sound != nullptr)
                    pad.main.stopping = true;
                for (auto& layer : layers)
                    if (layer.sound != nullptr)
                        layer.stopping = true;
            }
            const uint32_t trigger = triggers_[p].load(std::memory_order_relaxed);
            if (trigger != seenTriggers_[p]) {
                seenTriggers_[p] = trigger;
                if (sound != nullptr && !sound->left.empty()) {
                    const Voice fresh{sound, 0, 1.0f, false, match_ ? sound->matchGain : 1.0f, serial, ++started_};
                    if (overlap_.load(std::memory_order_relaxed))
                        startLayer(pad, layers, fresh);   // 重ねて再生（仕様書 2.126）。前の音はそのまま最後まで鳴らす
                    else {
                        if (pad.main.sound != nullptr) {
                            pad.tail = pad.main;
                            pad.tail.stopping = true;
                        }
                        pad.main = fresh;
                    }
                }
            }
            mix(pad.tail, left, right, n);
            mix(pad.main, left, right, n);
            bool layerPlaying = false, layerSounding = false;
            for (auto& layer : layers) {
                mix(layer, left, right, n);
                layerSounding = layerSounding || layer.sound != nullptr;
                layerPlaying = layerPlaying || (layer.sound != nullptr && !layer.stopping);
            }
            playing_[p].store((pad.main.sound != nullptr && !pad.main.stopping) || layerPlaying, std::memory_order_relaxed);
            sounding_[p].store(pad.main.sound != nullptr || pad.tail.sound != nullptr || layerSounding, std::memory_order_relaxed);
        }
    }

private:
    struct Voice {
        const PadSound* sound = nullptr;
        size_t position = 0;
        float gain = 1.0f;
        bool stopping = false;
        float level = 1.0f;   // 大きさを揃える倍率。鳴らし始めに決める
        uint32_t serial = 0;  // 鳴らし始めたときの音の番号
        uint64_t order = 0;   // 鳴らし始めた順（重ねて再生で一番前の音を選ぶ）
    };
    // 重ねて再生（仕様書 2.126）で 1 つの行が同時に鳴らす数
    static constexpr int kLayers = 8;
    struct Pad {
        Voice main, tail;
    };
    using Layers = std::array<Voice, kLayers>;   // 重ねて再生の音。「再生停止」の間は使わない

    static constexpr size_t index(int pad) { return static_cast<size_t>(pad); }

    // 重ねて鳴らす。空きがなければ、絞り終わる途中の音か、一番前に鳴らした音の置き場を使う。
    // 一番前の音は 5 ms で絞る分を残せないので、絞っている音（main・tail）へ移してから入れ替える
    void startLayer(Pad& pad, Layers& layers, const Voice& fresh)
    {
        Voice* free = nullptr;
        for (auto& layer : layers)
            if (layer.sound == nullptr) {
                free = &layer;
                break;
            }
        if (free == nullptr)
            for (auto& layer : layers)
                if (layer.stopping && (free == nullptr || layer.gain < free->gain))
                    free = &layer;
        if (free == nullptr) {
            Voice* oldest = &layers[0];
            for (auto& layer : layers)
                if (layer.order < oldest->order)
                    oldest = &layer;
            // 一番前の音は tail で絞りきる（tail に鳴っている音があれば、それはもう絞っている途中なので入れ替えてよい）
            pad.tail = *oldest;
            pad.tail.stopping = true;
            free = oldest;
        }
        *free = fresh;
        // 「再生停止」から切り替えた直後は main が鳴っていることがある。そのまま最後まで鳴らす（重ねて再生）
    }

    void mix(Voice& v, float* left, float* right, int n) const
    {
        if (v.sound == nullptr)
            return;
        const size_t length = v.sound->left.size();
        const float* l = v.sound->left.data();
        const float* r = v.sound->right.data();
        int i = 0;
        for (; i < n && v.position < length; ++i, ++v.position) {
            if (v.stopping) {
                v.gain -= fadeStep_;
                if (v.gain <= 0.0f) {
                    v = {};
                    return;
                }
            }
            left[i] += l[v.position] * v.gain * v.level;
            right[i] += r[v.position] * v.gain * v.level;
        }
        if (v.position >= length)
            v = {};
    }

    std::array<std::atomic<const PadSound*>, kPads> sounds_{};
    std::array<std::atomic<uint32_t>, kPads> triggers_{};
    std::array<std::atomic<bool>, kPads> playing_{};
    std::array<std::atomic<bool>, kPads> sounding_{};
    std::array<std::atomic<uint32_t>, kPads> stops_{};
    std::array<std::atomic<uint32_t>, kPads> serials_{};

    // 音のスレッドだけが触る
    std::array<Pad, kPads> voices_{};
    // 重ねて再生の音の置き場（行ごとに 8 つ）。大きいので本体の外に取る。本体を関数の中に置く試験の模型でスタックが足りなくなった。
    // 作るときに一度だけ取るので、音のスレッドでは確保しない
    std::unique_ptr<std::array<Layers, kPads>> layers_ = std::make_unique<std::array<Layers, kPads>>();
    std::array<uint32_t, kPads> seenTriggers_{};
    std::array<uint32_t, kPads> seenStops_{};
    float fadeStep_ = 1.0f / 240.0f;
    bool match_ = true;
    uint64_t started_ = 0;   // 鳴らし始めた数（音のスレッドだけ）
    std::atomic<bool> overlap_{false};   // 重ねて再生（仕様書 2.126）
};

} // namespace unleashing

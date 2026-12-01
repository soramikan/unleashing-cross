// ミュートのまま喋っているときの知らせ（仕様書 2.64）。声の列の入力のメーター（ミュートより前の音）を画面の側で見る。
// 決まった大きさでは見ない。部屋の雑音はマイクとゲインで変わるので、直近 10 秒の一番静かな大きさより 12 dB 以上大きい音を声とする
#pragma once

#include <algorithm>
#include <array>
#include <cmath>

namespace unleashing::ui {

class MuteTalkWatch {
public:
    static constexpr int kStrips = 2;
    static constexpr double kFloorSeconds = 10.0;      // 静かなときの大きさを覚える長さ
    static constexpr float kAboveFloorDb = 12.0f;      // これだけ大きければ声
    static constexpr float kMinDb = -50.0f;            // これより小さい音は声にしない
    static constexpr double kWindowSeconds = 1.5;      // この長さのうち
    static constexpr double kVoiceSeconds = 0.6;       // これだけ声なら知らせる。キーボードやクリックでは届かない
    static constexpr double kStopSeconds = 3.0;        // 声がこれだけ来なければ知らせを止める
    static constexpr double kChimeEverySeconds = 10.0; // 声が続いていれば、この間ごとにもう一度鳴らす
    static constexpr double kAcceptLoudSeconds = 60.0; // 声に見える音がこれだけ続いたら、雑音が大きくなったとして静かなときの大きさに入れる

    struct Result {
        bool alerting = false;     // 上の帯の札を点滅させている
        bool started = false;      // 今知らせ始めた
        bool chime = false;        // 今ヘッドホンの音を鳴らす
        bool muteCleared = false;  // ミュートを解いたか休憩にした。タスクバーの点滅とトレイの印も止める
    };

    // dt は前に呼んでからの秒。peak はメーターの値（1 が 0 dBFS）。muted はその列を配信ミュートしているか。
    // strips は今ある声の列の数（1 つなら 1、左右別なら 2）
    Result feed(double dt, const std::array<float, kStrips>& peak, const std::array<bool, kStrips>& muted, int strips, bool onBreak)
    {
        Result r;
        dt = std::clamp(dt, 0.0, 1.0);
        now_ += dt;
        bool anyMuted = false;
        bool voiceNow = false;
        bool voiceLong = false;
        for (int s = 0; s < kStrips; ++s) {
            auto& st = strips_[static_cast<size_t>(s)];
            const bool watched = s < strips && muted[static_cast<size_t>(s)];
            const float level = toDb(peak[static_cast<size_t>(s)]);
            const bool voice = level > kMinDb && level > st.floor() + kAboveFloorDb;
            // 静かなときの大きさは見ていない列でも覚え続ける。ミュートした直後から比べられるように。
            // 声の間は入れない。とぎれずに 10 秒喋ると声の大きさまで上がって、声を見失った
            st.loudRun = voice ? st.loudRun + dt : 0.0;
            st.addFloor(now_, level, !voice || st.loudRun >= kAcceptLoudSeconds);
            if (!watched) {
                st.clearWindow();
                continue;
            }
            anyMuted = true;
            st.addWindow(now_, voice ? dt : 0.0);
            voiceNow = voiceNow || voice;
            voiceLong = voiceLong || st.voiceInWindow(now_) >= kVoiceSeconds;
        }

        if (!anyMuted || onBreak) {
            if (alerting_ || attention_)
                r.muteCleared = true;
            alerting_ = false;
            attention_ = false;
            return r;
        }
        if (voiceNow)
            lastVoice_ = now_;
        if (!alerting_) {
            if (voiceLong) {
                alerting_ = true;
                attention_ = true;
                r.started = true;
                r.chime = true;
                lastChime_ = now_;
                lastVoice_ = now_;
            }
        } else {
            if (now_ - lastVoice_ >= kStopSeconds) {
                alerting_ = false;   // 札は戻す。タスクバーの点滅は気づくまで残す（2.64）
            } else if (voiceLong && now_ - lastChime_ >= kChimeEverySeconds) {
                r.chime = true;
                lastChime_ = now_;
            }
        }
        r.alerting = alerting_;
        return r;
    }

    bool alerting() const { return alerting_; }

private:
    static float toDb(float peak) { return peak > 1.0e-6f ? 20.0f * std::log10(peak) : -120.0f; }

    struct Strip {
        // 静かなときの大きさ。0.25 秒ごとの一番小さい値を 10 秒分並べて、その中の一番小さい値を使う
        static constexpr int kBuckets = 40;
        static constexpr double kBucketSeconds = kFloorSeconds / kBuckets;
        std::array<float, kBuckets> bucket{};
        int current = -1;
        double bucketStart = 0.0;
        int filled = 0;
        double loudRun = 0.0;   // 声に見える音が続いている秒

        // include が false（声）のときは入れない。新しい区切りは前の区切りの値を引き継ぐ
        void addFloor(double now, float level, bool include)
        {
            if (filled == 0)
                include = true;
            if (current < 0 || now - bucketStart >= kBucketSeconds) {
                const float carried = current >= 0 ? bucket[static_cast<size_t>(current)] : level;
                current = (current + 1) % kBuckets;
                bucket[static_cast<size_t>(current)] = include ? level : carried;
                bucketStart = now;
                filled = std::min(kBuckets, filled + 1);
            } else if (include) {
                bucket[static_cast<size_t>(current)] = std::min(bucket[static_cast<size_t>(current)], level);
            }
        }
        float floor() const
        {
            if (filled == 0)
                return -120.0f;
            float m = bucket[0];
            for (int i = 1; i < filled; ++i)
                m = std::min(m, bucket[static_cast<size_t>(i)]);
            return m;
        }

        // 直近 1.5 秒の声の時間。画面の更新ごとに 1 つずつ入れる
        static constexpr int kSlots = 256;
        std::array<double, kSlots> at{};
        std::array<double, kSlots> voiced{};
        int head = 0;
        int count = 0;

        void clearWindow() { count = 0; }
        void addWindow(double now, double voicedSeconds)
        {
            at[static_cast<size_t>(head)] = now;
            voiced[static_cast<size_t>(head)] = voicedSeconds;
            head = (head + 1) % kSlots;
            count = std::min(kSlots, count + 1);
        }
        double voiceInWindow(double now) const
        {
            double sum = 0.0;
            for (int i = 0; i < count; ++i) {
                const int k = (head - 1 - i + kSlots) % kSlots;
                if (now - at[static_cast<size_t>(k)] >= kWindowSeconds)
                    break;
                sum += voiced[static_cast<size_t>(k)];
            }
            return sum;
        }
    };

    std::array<Strip, kStrips> strips_{};
    double now_ = 0.0;
    double lastVoice_ = 0.0;
    double lastChime_ = 0.0;
    bool alerting_ = false;
    bool attention_ = false;   // 知らせ始めてから、ミュートを解くか休憩にするまで
};

} // namespace unleashing::ui

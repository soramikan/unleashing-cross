// PC の音の「アプリ毎の選択」（仕様書 2.55）。Windows の部品に触らないところだけをここに置く。
// PcAppBus：アプリごとに届く音を 1 本へ混ぜる。受け取りのスレッドだけが触る（音のスレッドは混ぜた後の PcInput を読む）。
// chooseAppTargets：選んだアプリから、実際に受け取るプロセスを決める。
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace unleashing {

// プロセスループバックの音は、どの流れも PC の時計で 10 ms ごとに届き、時刻はちょうど 10 ms ずつ進む（2026-11-09 の実測）。
// 流れどうしは同じ時計なので、リサンプラーを増やさなくても時刻の位置へ足すだけで揃う。
class PcAppBus {
public:
    // 流れごとの状態。流れを持つ側が持つ。
    // 立ち上げと絞りはサンプルの位置で決める。かたまりごとに動かすと、流れの届き方の差の分だけ
    // 張り替えの音量の足し算が 1 を超えた（10 ms の差で 1.33 倍・+2.5 dB。0.31 の検査）
    struct Stream {
        long long next = -1;          // 次に来るはずの位置
        long long fadeInAt = -1;      // ここから立ち上げる。−1 はまだ決めていない
        long long fadeOutAt = -1;     // ここから絞る。−1 は絞らない
        bool waitForCrossfade = false;  // 張り替えの新しい流れ。crossfade を呼ぶまで足さない
        bool closing = false;
        float volume = -1.0f;         // 今の音量（仕様書 2.56）。−1 は最初のかたまりの前。立ち上げと絞りとは別に掛ける
    };

    // 全部の流れが届くのを待つ時間。かたまりの先頭の時刻は届いた時刻の約 10 ms 前で、ふだんの揺れは 2 ms ほど
    static constexpr double kMarginSeconds = 0.015;
    static constexpr double kFadeSeconds = 0.030;

    void prepare(double rate)
    {
        rate_ = rate;
        fade_ = std::max<long long>(1, static_cast<long long>(std::llround(kFadeSeconds * rate)));
        left_.assign(kRing, 0.0f);
        right_.assign(kRing, 0.0f);
        reset();
    }

    // 流れが 1 本もなくなったときと開き直すとき
    void reset()
    {
        if (out_ >= 0) {
            std::fill(left_.begin(), left_.end(), 0.0f);
            std::fill(right_.begin(), right_.end(), 0.0f);
        }
        out_ = -1;
    }

    // data は左右が交互の float。nullptr は無音。stamp はかたまりの先頭に Windows が付けた時刻（秒）。
    // volume はこの流れの配信の音量の倍率（仕様書 2.56）。変わったらこのかたまりの中で移る。最初のかたまりは今の値から始める
    void add(Stream& s, const float* data, int frames, double stamp, double now, float volume = 1.0f)
    {
        if (frames <= 0)
            return;
        // 早く戻る道でも進める。後で進めると、次の音で古い値から動いて段差になる
        const float volumeFrom = s.volume < 0.0f ? volume : s.volume;
        s.volume = volume;
        const float volumeStep = (volume - volumeFrom) / static_cast<float>(frames);
        long long at = positionOf(s, stamp, now, frames);
        // 時刻を丸めた分だけのずれでは続きとして扱う。1 サンプルの隙間でもプチッと鳴る
        if (s.next >= 0 && std::abs(at - s.next) <= kSnapFrames)
            at = s.next;
        s.next = at + frames;
        if (out_ < 0)
            out_ = at;
        // 遠い先の時刻（PC が長く止まったなど）は今の音を出し切れないので、そこからやり直す
        if (at + frames - out_ > kRing) {
            ++jumps_;
            std::fill(left_.begin(), left_.end(), 0.0f);
            std::fill(right_.begin(), right_.end(), 0.0f);
            out_ = at;
        }
        if (s.fadeInAt < 0 && !s.waitForCrossfade)
            s.fadeInAt = at;
        const long long skip = std::max<long long>(0, out_ - at);
        if (skip >= frames) {
            ++late_;
            return;
        }
        if (skip > 0)
            ++late_;
        if (data == nullptr || s.fadeInAt < 0)
            return;
        for (int i = static_cast<int>(skip); i < frames; ++i) {
            const long long position = at + i;
            const float g = gainAt(s, position);
            if (g == 0.0f)
                continue;
            // 動いていないときは volumeStep が 0 で、値はそのまま。1 倍なら前と 1 ビットも変わらない
            const float v = g * (volumeStep == 0.0f ? volume : volumeFrom + volumeStep * static_cast<float>(i + 1));
            const size_t pos = static_cast<size_t>(position & (kRing - 1));
            left_[pos] += data[i * 2] * v;
            right_[pos] += data[i * 2 + 1] * v;
        }
    }

    // 新しい流れへ移す。前の流れがまだ足していない位置から同じ長さでつなぐので、音量の足し算はちょうど 1 になる
    void crossfade(Stream& fresh, Stream& old, double stamp, double now, int frames)
    {
        const long long from = std::max({positionOf(fresh, stamp, now, frames), old.next, out_});
        fresh.waitForCrossfade = false;
        fresh.fadeInAt = from;
        old.fadeOutAt = from;
        old.closing = true;
    }

    // 閉じる。次に足す位置から絞る
    void close(Stream& s)
    {
        if (s.closing)
            return;
        s.closing = true;
        s.fadeOutAt = std::max(s.next, out_);
    }

    bool closed(const Stream& s) const { return s.closing && (s.next < 0 || s.fadeOutAt < 0 || s.next >= s.fadeOutAt + fade_); }

    // 出してよい分を写して消す。返した数が 0 なら何もしない。firstStamp は先頭の時刻（秒）
    int take(float* left, float* right, int maxFrames, double now, double& firstStamp)
    {
        if (out_ < 0)
            return 0;
        const long long ready = static_cast<long long>(std::floor((now - kMarginSeconds) * rate_));
        if (ready - out_ > kRing) {
            // 長く止まっていた。残っている分は古いので捨てる
            ++jumps_;
            std::fill(left_.begin(), left_.end(), 0.0f);
            std::fill(right_.begin(), right_.end(), 0.0f);
            out_ = ready - kRing / 2;
        }
        const int n = static_cast<int>(std::clamp<long long>(ready - out_, 0, maxFrames));
        firstStamp = static_cast<double>(out_) / rate_;
        for (int i = 0; i < n; ++i) {
            const size_t pos = static_cast<size_t>((out_ + i) & (kRing - 1));
            left[i] = left_[pos];
            right[i] = right_[pos];
            left_[pos] = 0.0f;
            right_[pos] = 0.0f;
        }
        out_ += n;
        return n;
    }

    long long outPosition() const { return out_; }
    long long lateCount() const { return late_; }
    long long jumpCount() const { return jumps_; }

private:
    // 読めない時刻のときは前の続きへ置く
    long long positionOf(const Stream& s, double stamp, double now, int frames) const
    {
        const bool stampOk = stamp > 0.0 && std::abs(stamp - now) < kStampMaxOffsetSeconds;
        return stampOk ? static_cast<long long>(std::llround(stamp * rate_)) : s.next >= 0 ? s.next : static_cast<long long>(std::llround(now * rate_)) - frames;
    }

    float gainAt(const Stream& s, long long position) const
    {
        if (position < s.fadeInAt)
            return 0.0f;
        float g = 1.0f;
        if (position < s.fadeInAt + fade_)
            g = static_cast<float>(position - s.fadeInAt + 1) / static_cast<float>(fade_);
        if (s.fadeOutAt >= 0 && position >= s.fadeOutAt) {
            if (position >= s.fadeOutAt + fade_)
                return 0.0f;
            g *= 1.0f - static_cast<float>(position - s.fadeOutAt + 1) / static_cast<float>(fade_);
        }
        return g;
    }

    static constexpr long long kRing = 1 << 18;   // 48 kHz で約 5 秒。192 kHz でも約 1.4 秒
    static constexpr long long kSnapFrames = 3;
    static constexpr double kStampMaxOffsetSeconds = 0.5;

    double rate_ = 48000.0;
    long long fade_ = 1440;
    std::vector<float> left_, right_;
    long long out_ = -1;
    long long late_ = 0;
    long long jumps_ = 0;
};

// --- どのプロセスを受け取るか ---------------------------------------------------

struct AppProcess {
    unsigned long pid = 0;
    unsigned long parent = 0;
    unsigned long session = 0;
    unsigned long long created = 0;   // 作られた時刻。読めなければ 0
    std::wstring exe;   // 小文字のファイル名
};

// プロセスの番号は使い回されるので、親より先に作られたプロセスの「親」は別人。
// 見間違えると選んだアプリの音が「親の流れに入っている」扱いになって消える
inline bool isRealParent(const AppProcess& child, const AppProcess& parent)
{
    return child.parent == parent.pid && child.pid != parent.pid && (child.created == 0 || parent.created == 0 || parent.created <= child.created);
}

struct AppTarget {
    unsigned long pid = 0;
    size_t key = 0;     // keys の何番目か
};

// 受け取る流れ 1 本。volume はそのアプリの配信の音量の倍率（仕様書 2.56）。画面が書いて受け取りのスレッドが読む。
// 指す先は本体が終わるまで消えない。nullptr は 1 倍
struct AppStreamTarget {
    AppStreamTarget() = default;
    AppStreamTarget(unsigned long p, const std::atomic<float>* v = nullptr) : pid(p), volume(v) {}
    unsigned long pid = 0;
    const std::atomic<float>* volume = nullptr;
    bool operator==(const AppStreamTarget&) const = default;
};

// システム音の行の鍵。ファイル名に「*」は使えないので、アプリの鍵とは重ならない
inline const std::wstring& systemSoundKey()
{
    static const std::wstring key = L"*system";
    return key;
}

// Windows の通知音は ShellExperienceHost、エラー音などは taskhostw の中の PlaySound のサービスから出る（2026-11-09 に全プロセスを調べて確かめた）
inline bool isSystemSoundHost(const std::wstring& exe) { return exe == L"taskhostw.exe" || exe == L"shellexperiencehost.exe"; }

// 一覧に出さないもの。自分で音を出すアプリではない。explorer は下にほとんど全部のアプリがぶら下がるので、選ぶと全部の音が入ってしまう
inline bool isHiddenAppProcess(const std::wstring& exe)
{
    static const std::unordered_set<std::wstring> names{
        L"explorer.exe", L"applicationframehost.exe", L"systemsettings.exe", L"textinputhost.exe", L"shellexperiencehost.exe", L"searchhost.exe", L"searchapp.exe",
        L"startmenuexperiencehost.exe", L"lockapp.exe", L"dwm.exe", L"taskhostw.exe", L"svchost.exe", L"runtimebroker.exe", L"audiodg.exe", L"csrss.exe", L"winlogon.exe",
        L"sihost.exe", L"ctfmon.exe", L"fontdrvhost.exe", L"wmiprvse.exe", L"conhost.exe", L"dllhost.exe", L"smartscreen.exe", L"securityhealthsystray.exe", L"widgets.exe", L"widgetservice.exe"};
    return names.count(exe) != 0;
}

// 自分・自分の親たち・自分の子たち。親を選ぶと自分の音まで入ってループになる
inline std::unordered_set<unsigned long> relatedToSelf(const std::vector<AppProcess>& all, unsigned long self)
{
    std::unordered_map<unsigned long, const AppProcess*> byPid;
    for (const auto& p : all)
        byPid[p.pid] = &p;
    std::unordered_set<unsigned long> related{self};
    unsigned long at = self;
    for (int depth = 0; depth < 64; ++depth) {
        const auto found = byPid.find(at);
        if (found == byPid.end())
            break;
        const auto parent = byPid.find(found->second->parent);
        if (parent == byPid.end() || !isRealParent(*found->second, *parent->second) || related.count(parent->first) != 0)
            break;
        at = parent->first;
        related.insert(at);
    }
    // 子は親より後に並ぶとは限らないので、増えなくなるまで見る
    std::unordered_set<unsigned long> children{self};
    for (bool grew = true; grew;) {
        grew = false;
        for (const auto& p : all) {
            const auto parent = byPid.find(p.parent);
            if (parent != byPid.end() && children.count(p.parent) != 0 && isRealParent(p, *parent->second) && children.insert(p.pid).second) {
                related.insert(p.pid);
                grew = true;
            }
        }
    }
    return related;
}

// アプリのトラックのアプリ（columns）の親子（仕様書 2.122）。トラックのアプリのプロセス・その祖先（起動役）・その子孫の番号。
// Windows は「そのプロセスと子」をまとめて受け取るので、PC の音が子孫を開くと同じ音が 2 回乗り、祖先を開くとトラックの音がまた入る
inline std::unordered_set<unsigned long> familyOfColumns(const std::vector<AppProcess>& all, unsigned long self, unsigned long session, const std::vector<std::wstring>& columns)
{
    std::unordered_set<unsigned long> family;
    if (columns.empty())
        return family;
    std::unordered_map<unsigned long, const AppProcess*> byPid;
    for (const auto& p : all)
        byPid[p.pid] = &p;
    const auto related = relatedToSelf(all, self);
    std::vector<unsigned long> members;
    for (const auto& p : all)
        if (p.session == session && related.count(p.pid) == 0 && std::find(columns.begin(), columns.end(), p.exe) != columns.end())
            members.push_back(p.pid);
    // 祖先。親が循環していても、同じ所へ戻ったら止まる
    std::unordered_set<unsigned long> ancestors;
    for (const auto pid : members) {
        unsigned long at = pid;
        for (int depth = 0; depth < 64; ++depth) {
            const auto found = byPid.find(at);
            if (found == byPid.end())
                break;
            const auto parent = byPid.find(found->second->parent);
            if (parent == byPid.end() || !isRealParent(*found->second, *parent->second) || !ancestors.insert(parent->first).second)
                break;
            at = parent->first;
        }
    }
    // 子孫。子は親より後に並ぶとは限らないので、増えなくなるまで見る
    std::unordered_set<unsigned long> below(members.begin(), members.end());
    for (bool grew = true; grew;) {
        grew = false;
        for (const auto& p : all) {
            const auto parent = byPid.find(p.parent);
            if (parent != byPid.end() && below.count(p.parent) != 0 && isRealParent(p, *parent->second) && below.insert(p.pid).second)
                grew = true;
        }
    }
    family = std::move(below);
    family.insert(ancestors.begin(), ancestors.end());
    return family;
}

// 選んだアプリ（keys）ごとに、受け取るプロセスを決める。
// Windows が受け取るのは「そのプロセスと子」なので、同じ名前の親子は親だけを開く（Chrome の音は子のプロセスから出る）。
// 開くものの子孫が別の鍵で選ばれていても開かない。開くと同じ音が 2 回足されて 6 dB 大きくなる。
// insideOf を渡すと、全部のプロセスが別の鍵の流れに入っている鍵を返す（鍵の番号 → 入っている先の鍵の番号）。そのアプリのスライダーは効かない（仕様書 2.56）。
// columns を渡すと、アプリのトラックのアプリの親子のプロセスは開かない（仕様書 2.122）
inline std::vector<AppTarget> chooseAppTargets(const std::vector<AppProcess>& all, unsigned long self, unsigned long session, const std::vector<std::wstring>& keys, size_t limit, std::unordered_map<size_t, size_t>* insideOf = nullptr, const std::vector<std::wstring>* columns = nullptr)
{
    std::unordered_map<unsigned long, const AppProcess*> byPid;
    for (const auto& p : all)
        byPid[p.pid] = &p;
    const auto related = relatedToSelf(all, self);
    const auto family = columns != nullptr ? familyOfColumns(all, self, session, *columns) : std::unordered_set<unsigned long>{};
    std::vector<AppTarget> targets;
    for (size_t k = 0; k < keys.size(); ++k) {
        const bool system = keys[k] == systemSoundKey();
        for (const auto& p : all) {
            if (p.session != session || related.count(p.pid) != 0 || family.count(p.pid) != 0)
                continue;
            if (system ? !isSystemSoundHost(p.exe) : p.exe != keys[k])
                continue;
            const auto parent = byPid.find(p.parent);
            // 親と同じ名前の子は親の流れに入っている。親がアプリのトラックの起動役で開かないときは子を開く
            if (parent != byPid.end() && isRealParent(p, *parent->second) && parent->second->exe == p.exe && family.count(parent->first) == 0)
                continue;
            targets.push_back({p.pid, k});
        }
    }
    std::unordered_map<unsigned long, size_t> chosen;
    for (const auto& t : targets)
        chosen.emplace(t.pid, t.key);
    std::vector<AppTarget> out;
    std::unordered_map<size_t, size_t> inside;
    std::unordered_set<size_t> openKeys;
    for (const auto& t : targets) {
        bool insideAnother = false;
        unsigned long at = t.pid;
        for (int depth = 0; depth < 64 && !insideAnother; ++depth) {
            const auto found = byPid.find(at);
            if (found == byPid.end())
                break;
            const auto parent = byPid.find(found->second->parent);
            if (parent == byPid.end() || !isRealParent(*found->second, *parent->second) || parent->first == t.pid)
                break;
            at = parent->first;
            insideAnother = chosen.count(at) != 0;
        }
        if (insideAnother)
            inside.emplace(t.key, chosen.at(at));
        else
            openKeys.insert(t.key);
        if (!insideAnother && out.size() < limit)
            out.push_back(t);
    }
    if (insideOf != nullptr) {
        insideOf->clear();
        for (const auto& [key, owner] : inside)
            if (openKeys.count(key) == 0 && owner != key)
                insideOf->emplace(key, owner);
    }
    return out;
}

} // namespace unleashing

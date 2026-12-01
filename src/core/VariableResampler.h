// 可変リサンプラー。窓付き sinc の多相フィルターを、位相の間で線形補間して使う。
// 音のスレッドから呼ぶ。prepare() の後はメモリを確保せず、ロックも取らない。
//
// 使い方：
//   prepare(チャンネル数, タップ数, 位相数, 帯域, Kaiser β)
//   push() で入力を入れて、pull() で出力を取り出す。step は「出力 1 サンプルで進む入力のサンプル数」。
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace unleashing {

class VariableResampler {
public:
    struct Config {
        int channels = 2;
        int taps = 64;            // 偶数
        int phases = 512;
        double cutoff = 0.92;     // 1.0 が入力のナイキスト周波数
        double kaiserBeta = 10.0;
        int capacity = 1 << 16;   // 入力の履歴の容量（サンプル）
    };

    void prepare(const Config& cfg)
    {
        cfg_ = cfg;
        const int n = cfg_.taps;
        // 大きさは size_t で掛ける。int で掛けると、とても大きな比で溢れて vector の大きさが壊れた（最終チェック 1 回目の C7）
        table_.assign(static_cast<size_t>(cfg_.phases + 1) * static_cast<size_t>(n), 0.0f);
        for (int p = 0; p <= cfg_.phases; ++p) {
            const double frac = static_cast<double>(p) / cfg_.phases;
            double sum = 0.0;
            std::vector<double> row(static_cast<size_t>(n));
            for (int k = 0; k < n; ++k) {
                // k = n/2 - 1 が現在のサンプルの位置。frac だけ先の時刻を求める
                const double t = static_cast<double>(k - (n / 2 - 1)) - frac;
                const double w = kaiser(t / (n / 2.0), cfg_.kaiserBeta);
                const double h = cfg_.cutoff * sinc(cfg_.cutoff * t) * w;
                row[static_cast<size_t>(k)] = h;
                sum += h;
            }
            for (int k = 0; k < n; ++k)
                table_[static_cast<size_t>(p * n + k)] = static_cast<float>(row[static_cast<size_t>(k)] / sum);
        }
        coef_.assign(static_cast<size_t>(n * kBatch), 0.0f);
        // 読む位置の折り返しは & で計算する
        jassertCapacityIsPowerOfTwo();
        history_.assign(static_cast<size_t>(cfg_.channels), std::vector<float>(static_cast<size_t>(cfg_.capacity) * 2, 0.0f));
        reset();
    }

    void reset()
    {
        for (auto& h : history_)
            std::fill(h.begin(), h.end(), 0.0f);
        write_ = 0;
        readInt_ = 0;
        readFrac_ = 0.0;
    }

    // 入力側に残っているサンプル数（出力に使える分）
    double available() const
    {
        return static_cast<double>(write_ - readInt_) - readFrac_;
    }

    // このリサンプラー自身の遅れ（入力のサンプル数）
    double groupDelay() const { return cfg_.taps / 2.0 - 1.0; }

    void push(const float* const* in, int frames)
    {
        const size_t cap = static_cast<size_t>(cfg_.capacity);
        for (int c = 0; c < cfg_.channels; ++c) {
            float* h = history_[static_cast<size_t>(c)].data();
            size_t w = static_cast<size_t>(write_ % cfg_.capacity);
            const float* src = in[c];
            for (int i = 0; i < frames; ++i) {
                // 同じ値を 2 か所に書き、読むときは連続した領域として扱う
                h[w] = src[i];
                h[w + cap] = src[i];
                if (++w == cap)
                    w = 0;
            }
        }
        write_ += frames;
    }

    // 出力を最大 frames サンプル作る。入力が足りなければそこで止まる。作った数を返す
    int pull(float* const* out, int frames, double step)
    {
        if (cfg_.channels == 2)
            return pullStereo(out, frames, step);
        const int n = cfg_.taps;
        const int ahead = n / 2;   // 現在位置より先に必要な入力
        int made = 0;
        while (made < frames) {
            if (readInt_ + ahead >= write_)
                break;
            const double scaled = readFrac_ * cfg_.phases;
            const int i0 = static_cast<int>(scaled);
            const float f = static_cast<float>(scaled - i0);
            const float* t0 = &table_[static_cast<size_t>(i0 * n)];
            const float* t1 = t0 + n;
            float* c = coef_.data();
            for (int k = 0; k < n; ++k)
                c[k] = t0[k] + f * (t1[k] - t0[k]);

            // 履歴の先頭の位置。readInt_ - (n/2 - 1) から n サンプルを読む
            const long long first = readInt_ - (n / 2 - 1);
            // 容量は 2 の累乗なので、負の位置でも & で折り返せる
            const size_t base = static_cast<size_t>(first & (static_cast<long long>(cfg_.capacity) - 1));
            if (cfg_.channels == 2) {
                // 左右を 1 つのループで足す。足す順は左右それぞれ同じなので音は変わらない（0.31。負荷が約半分）
                const float* h0 = history_[0].data() + base;
                const float* h1 = history_[1].data() + base;
                float acc0 = 0.0f, acc1 = 0.0f;
                for (int k = 0; k < n; ++k) {
                    acc0 += c[k] * h0[k];
                    acc1 += c[k] * h1[k];
                }
                out[0][made] = acc0;
                out[1][made] = acc1;
            } else {
                for (int ch = 0; ch < cfg_.channels; ++ch) {
                    const float* h = history_[static_cast<size_t>(ch)].data() + base;
                    float acc = 0.0f;
                    for (int k = 0; k < n; ++k)
                        acc += c[k] * h[k];
                    out[ch][made] = acc;
                }
            }
            ++made;
            readFrac_ += step;
            // readFrac_ は 0 以上なので、切り捨ては floor と同じ
            const long long whole = static_cast<long long>(readFrac_);
            readInt_ += whole;
            readFrac_ -= static_cast<double>(whole);
        }
        return made;
    }

private:
    static constexpr int kBatch = 4;   // 一度に作る出力の数

    // 左右の形。続く kBatch 個の出力を 1 つのループで足す。足し算は左右・出力ごとに別の変数で、
    // 1 つずつ作るときと同じ順に足すので音は 1 ビットも変わらない。前は 1 つの和が前の足し算を待ち続けていた（最適化・2026-11-12）
    int pullStereo(float* const* out, int frames, double step)
    {
        const int n = cfg_.taps;
        const int ahead = n / 2;   // 現在位置より先に必要な入力
        const long long mask = static_cast<long long>(cfg_.capacity) - 1;
        const float* hist0 = history_[0].data();
        const float* hist1 = history_[1].data();
        float* o0 = out[0];
        float* o1 = out[1];
        int made = 0;
        while (made < frames) {
            // 1 つずつ作るときと同じ順で、入力が足りるかを見て、係数を作って、読む位置を進める
            size_t base[kBatch];
            int count = 0;
            while (count < kBatch && made + count < frames && readInt_ + ahead < write_) {
                const double scaled = readFrac_ * cfg_.phases;
                const int i0 = static_cast<int>(scaled);
                const float f = static_cast<float>(scaled - i0);
                const float* t0 = &table_[static_cast<size_t>(i0 * n)];
                const float* t1 = t0 + n;
                float* c = coef_.data() + static_cast<size_t>(count * n);
                for (int k = 0; k < n; ++k)
                    c[k] = t0[k] + f * (t1[k] - t0[k]);
                // 履歴の先頭の位置。readInt_ - (n/2 - 1) から n サンプルを読む。容量は 2 の累乗なので、負の位置でも & で折り返せる
                base[count] = static_cast<size_t>((readInt_ - (n / 2 - 1)) & mask);
                ++count;
                readFrac_ += step;
                // readFrac_ は 0 以上なので、切り捨ては floor と同じ
                const long long whole = static_cast<long long>(readFrac_);
                readInt_ += whole;
                readFrac_ -= static_cast<double>(whole);
            }
            if (count == 0)
                break;
            const float* c = coef_.data();
            if (count == kBatch) {
                const float *c0 = c, *c1 = c + n, *c2 = c + 2 * n, *c3 = c + 3 * n;
                const float *a0 = hist0 + base[0], *a1 = hist0 + base[1], *a2 = hist0 + base[2], *a3 = hist0 + base[3];
                const float *b0 = hist1 + base[0], *b1 = hist1 + base[1], *b2 = hist1 + base[2], *b3 = hist1 + base[3];
                float l0 = 0.0f, l1 = 0.0f, l2 = 0.0f, l3 = 0.0f, r0 = 0.0f, r1 = 0.0f, r2 = 0.0f, r3 = 0.0f;
                for (int k = 0; k < n; ++k) {
                    l0 += c0[k] * a0[k];
                    r0 += c0[k] * b0[k];
                    l1 += c1[k] * a1[k];
                    r1 += c1[k] * b1[k];
                    l2 += c2[k] * a2[k];
                    r2 += c2[k] * b2[k];
                    l3 += c3[k] * a3[k];
                    r3 += c3[k] * b3[k];
                }
                o0[made] = l0;
                o1[made] = r0;
                o0[made + 1] = l1;
                o1[made + 1] = r1;
                o0[made + 2] = l2;
                o1[made + 2] = r2;
                o0[made + 3] = l3;
                o1[made + 3] = r3;
            } else {
                for (int j = 0; j < count; ++j) {
                    const float* cj = c + static_cast<size_t>(j * n);
                    const float* h0 = hist0 + base[j];
                    const float* h1 = hist1 + base[j];
                    float acc0 = 0.0f, acc1 = 0.0f;
                    for (int k = 0; k < n; ++k) {
                        acc0 += cj[k] * h0[k];
                        acc1 += cj[k] * h1[k];
                    }
                    o0[made + j] = acc0;
                    o1[made + j] = acc1;
                }
            }
            made += count;
        }
        return made;
    }

    void jassertCapacityIsPowerOfTwo()
    {
        // 2 の累乗でない容量を渡されたら、次の 2 の累乗へ切り上げる
        int rounded = 1;
        while (rounded < cfg_.capacity)
            rounded *= 2;
        cfg_.capacity = rounded;
    }

    static double sinc(double x)
    {
        if (std::abs(x) < 1e-12)
            return 1.0;
        constexpr double pi = 3.14159265358979323846;
        return std::sin(pi * x) / (pi * x);
    }

    static double bessel0(double x)
    {
        double sum = 1.0, term = 1.0;
        const double q = x * x / 4.0;
        for (int k = 1; k < 64; ++k) {
            term *= q / (static_cast<double>(k) * k);
            sum += term;
            if (term < sum * 1e-16)
                break;
        }
        return sum;
    }

    static double kaiser(double x, double beta)
    {
        const double a = 1.0 - x * x;
        if (a <= 0.0)
            return 0.0;
        return bessel0(beta * std::sqrt(a)) / bessel0(beta);
    }

    Config cfg_;
    std::vector<float> table_;
    std::vector<float> coef_;
    std::vector<std::vector<float>> history_;
    long long write_ = 0;
    long long readInt_ = 0;
    double readFrac_ = 0.0;
};

} // namespace unleashing

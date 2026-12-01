// チャンネルストリップとリミッターとリサンプラーを、つまみ・レート・モノ/ステレオを変えながら通して、出力の FNV を出す。
// 古いソースと新しいソースで作って比べる
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

#include "core/MixerEngine.h"

using namespace unleashing;

namespace {
struct Hasher {
    uint64_t h = 14695981039346656037ull;
    void floats(const float* x, int n)
    {
        for (int i = 0; i < n; ++i) {
            uint32_t bits;
            std::memcpy(&bits, &x[i], 4);   // ±0 も区別する
            h = (h ^ bits) * 1099511628211ull;
        }
    }
};

struct Source {
    unsigned noise = 7u;
    long long pos = 0;
    double rate;
    explicit Source(double r) : rate(r) {}
    void fill(float* l, float* r, int n, int mode)
    {
        for (int i = 0; i < n; ++i, ++pos) {
            noise = noise * 1664525u + 1013904223u;
            const float nz = 0.03f * (static_cast<float>(noise >> 8) / 8388608.0f - 1.0f);
            const double t = static_cast<double>(pos) / rate;
            // 母音らしい音と、s らしい高い音と、無音に近い所を順に
            const int part = static_cast<int>(t * 3.0) % 4;
            float s = 0.0f;
            if (part == 0) s = static_cast<float>(0.4 * std::sin(2.0 * 3.14159265358979 * 220.0 * t) + 0.1 * std::sin(2.0 * 3.14159265358979 * 1800.0 * t));
            if (part == 1) s = 0.5f * nz / 0.03f * static_cast<float>(0.3 + 0.2 * std::sin(2.0 * 3.14159265358979 * 7000.0 * t));
            if (part == 2) s = static_cast<float>(0.9 * std::sin(2.0 * 3.14159265358979 * 440.0 * t)) + nz;
            if (part == 3) s = 0.001f * nz;
            l[i] = s;
            r[i] = mode == 0 ? s : mode == 1 ? 0.7f * s + nz : s;
        }
    }
};
} // namespace

int main()
{
    for (const double rate : {22050.0, 44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0}) {
        Hasher hash;
        const int block = rate > 100000.0 ? 512 : 128;
        std::vector<float> l(static_cast<size_t>(block)), r(static_cast<size_t>(block));
        float* io[2] = {l.data(), r.data()};
        // チャンネルストリップ
        for (const int mode : {0, 1, 2}) {
            auto strip = std::make_unique<ChannelStrip>();
            StripParams p;
            p.on.store(true);
            strip->prepare(rate, block);
            Source src(rate);
            const int blocks = static_cast<int>(12.0 * rate / block);
            for (int b = 0; b < blocks; ++b) {
                const double t = static_cast<double>(b) / blocks;
                p.deEssThresholdDb.store(static_cast<float>(-60.0 + 60.0 * std::fmod(t * 5.0, 1.0)));
                p.compReduction.store(static_cast<float>(100.0 * std::fmod(t * 3.0, 1.0)));
                p.compGainDb.store(static_cast<float>(10.0 * t));
                p.expanderRatio.store(static_cast<float>(1.0 + 10.0 * std::fmod(t * 2.0, 1.0)));
                p.highPassHz.store(static_cast<float>(150.0 * t));
                p.deEssOn.store(std::fmod(t * 7.0, 1.0) < 0.8);
                p.compOn.store(std::fmod(t * 9.0, 1.0) < 0.85);
                p.on.store(std::fmod(t * 4.0, 1.0) < 0.9);
                // mode 2：途中で左右が違う音になる（モノの省略が外れる）
                src.fill(l.data(), r.data(), block, mode == 2 && b > blocks / 2 ? 1 : mode);
                strip->process(io, block, p);
                hash.floats(l.data(), block);
                hash.floats(r.data(), block);
            }
        }
        // ディエッサーだけ（モニター・バイパス・範囲）
        for (const bool stereo : {false, true}) {
            auto de = std::make_unique<sd::DeEsserCore>();
            de->prepare(rate);
            Source src(rate);
            const int blocks = static_cast<int>(8.0 * rate / block);
            for (int b = 0; b < blocks; ++b) {
                const double t = static_cast<double>(b) / blocks;
                sd::PlainParams d;
                d.thresholdDb = -50.0 + 50.0 * t;
                d.rangeDb = -48.0 + 40.0 * std::fmod(t * 3.0, 1.0);
                d.monitor = std::fmod(t * 5.0, 1.0) > 0.8;
                d.bypass = std::fmod(t * 6.0, 1.0) > 0.9;
                de->setParams(d);
                if (b == blocks / 3)
                    de->reset();
                src.fill(l.data(), r.data(), block, stereo ? 1 : 0);
                de->process(l.data(), stereo ? static_cast<const float*>(r.data()) : nullptr, l.data(), stereo ? r.data() : nullptr, block);
                hash.floats(l.data(), block);
                if (stereo)
                    hash.floats(r.data(), block);
            }
        }
        // リミッター（マスターと列）
        {
            auto lim = std::make_unique<MasterLimiter>();
            lim->prepare(rate);
            auto strip = std::make_unique<StripLimiter>();
            strip->prepare(rate, block);
            Source src(rate);
            const int blocks = static_cast<int>(8.0 * rate / block);
            for (int b = 0; b < blocks; ++b) {
                src.fill(l.data(), r.data(), block, 1);
                for (int i = 0; i < block; ++i) {
                    l[static_cast<size_t>(i)] *= 2.5f;
                    r[static_cast<size_t>(i)] *= 2.0f;
                }
                lim->process(io, block, (b / 300) % 4 != 3);
                hash.floats(l.data(), block);
                hash.floats(r.data(), block);
                strip->process(io, block, (b / 200) % 3 != 2);
                hash.floats(l.data(), block);
                hash.floats(r.data(), block);
            }
        }
        // リサンプラー（いろいろな比）
        for (const double ratio : {44100.0 / rate, 1.0, 0.5, 1.000123, 2.0}) {
            VariableResampler rs;
            VariableResampler::Config c;
            rs.prepare(c);
            Source src(rate);
            std::vector<float> a(300), b2(300), oa(700), ob(700);
            const float* in[2] = {a.data(), b2.data()};
            float* out[2] = {oa.data(), ob.data()};
            for (int k = 0; k < 2000; ++k) {
                const int frames = 37 + (k * 13) % 250;
                src.fill(a.data(), b2.data(), frames, 1);
                rs.push(in, frames);
                const int want = 1 + (k * 7) % 600;
                const int made = rs.pull(out, want, ratio * (1.0 + 0.001 * std::sin(k * 0.01)));
                hash.floats(oa.data(), made);
                hash.floats(ob.data(), made);
            }
        }
        std::printf("%7.0f Hz  %016llx\n", rate, static_cast<unsigned long long>(hash.h));
    }
    return 0;
}

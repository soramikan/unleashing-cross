// 測る道具の相関に使う FFT。ずれを測る（DirectMeasure・仕様書 6.7）とアプリ毎の選択の揺れを測る（AppsLagMeter・2.83）が同じものを使う。
// 前は同じ形を 2 か所に写していた（最終チェック 1 回目の F8）。中身は前と同じなので、測る値は 1 ビットも変わらない
#pragma once

#include <cmath>
#include <complex>
#include <utility>
#include <vector>

namespace unleashing {

// 2 の累乗の長さの FFT。inverse なら 1/n も掛ける
inline void fftInPlace(std::vector<std::complex<double>>& a, bool inverse)
{
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j)
            std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const double angle = 2.0 * 3.14159265358979323846 / static_cast<double>(len) * (inverse ? 1.0 : -1.0);
        const std::complex<double> step(std::cos(angle), std::sin(angle));
        for (size_t i = 0; i < n; i += len) {
            std::complex<double> w(1.0, 0.0);
            for (size_t k = 0; k < len / 2; ++k) {
                const auto u = a[i + k];
                const auto v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= step;
            }
        }
    }
    if (inverse)
        for (auto& x : a)
            x /= static_cast<double>(n);
}

}   // namespace unleashing

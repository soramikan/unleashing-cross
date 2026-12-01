// 内蔵リバーブの試作を聴くための書き出し。本体と同じ src/core/VoiceReverb.h を使う（仕様書 5.11）。
// reverb_render <入力.wav> <出力.wav> <長さ 秒> <量 dB> [--wet] [--start 秒] [--length 秒]
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "../../src/core/VoiceReverb.h"

namespace {

struct Sound {
    int rate = 0;
    std::vector<float> left, right;
};

template <class T>
T take(const std::vector<char>& bytes, size_t at)
{
    T v{};
    std::memcpy(&v, bytes.data() + at, sizeof v);
    return v;
}

bool readWav(const char* path, Sound& out)
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
        return false;
    std::vector<char> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    if (bytes.size() < 44 || std::memcmp(bytes.data(), "RIFF", 4) != 0)
        return false;
    int channels = 0, bits = 0, format = 0;
    size_t at = 12;
    while (at + 8 <= bytes.size()) {
        const auto size = take<uint32_t>(bytes, at + 4);
        const size_t body = at + 8;
        if (std::memcmp(bytes.data() + at, "fmt ", 4) == 0) {
            format = take<uint16_t>(bytes, body);
            channels = take<uint16_t>(bytes, body + 2);
            out.rate = static_cast<int>(take<uint32_t>(bytes, body + 4));
            bits = take<uint16_t>(bytes, body + 14);
            if (format == 0xFFFE)
                format = take<uint16_t>(bytes, body + 24);
        } else if (std::memcmp(bytes.data() + at, "data", 4) == 0) {
            const size_t step = static_cast<size_t>(bits / 8);
            const size_t frames = std::min<size_t>(size, bytes.size() - body) / (step * static_cast<size_t>(channels));
            out.left.resize(frames);
            out.right.resize(frames);
            for (size_t i = 0; i < frames; ++i)
                for (int c = 0; c < 2; ++c) {
                    const size_t p = body + (i * static_cast<size_t>(channels) + static_cast<size_t>(std::min(c, channels - 1))) * step;
                    float v = 0.0f;
                    if (format == 3 && bits == 32)
                        v = take<float>(bytes, p);
                    else if (bits == 16)
                        v = static_cast<float>(take<int16_t>(bytes, p)) / 32768.0f;
                    else if (bits == 24) {
                        const auto* u = reinterpret_cast<const unsigned char*>(bytes.data() + p);
                        const int32_t raw = (static_cast<int32_t>(u[0]) << 8) | (static_cast<int32_t>(u[1]) << 16) | (static_cast<int32_t>(u[2]) << 24);
                        v = static_cast<float>(raw) / 2147483648.0f;
                    } else if (bits == 32)
                        v = static_cast<float>(take<int32_t>(bytes, p)) / 2147483648.0f;
                    (c == 0 ? out.left : out.right)[i] = v;
                }
            return true;
        }
        at = body + size + (size & 1u);
    }
    return false;
}

// 32 ビットの実数で書く。量を足しても頭が切れない
bool writeWav(const char* path, const Sound& s)
{
    std::ofstream file(path, std::ios::binary);
    if (!file)
        return false;
    const auto frames = static_cast<uint32_t>(s.left.size());
    const uint32_t dataSize = frames * 8;
    const auto u32 = [&](uint32_t v) { file.write(reinterpret_cast<const char*>(&v), 4); };
    const auto u16 = [&](uint16_t v) { file.write(reinterpret_cast<const char*>(&v), 2); };
    file.write("RIFF", 4);
    u32(36 + dataSize);
    file.write("WAVEfmt ", 8);
    u32(16);
    u16(3);
    u16(2);
    u32(static_cast<uint32_t>(s.rate));
    u32(static_cast<uint32_t>(s.rate) * 8);
    u16(8);
    u16(32);
    file.write("data", 4);
    u32(dataSize);
    for (uint32_t i = 0; i < frames; ++i) {
        file.write(reinterpret_cast<const char*>(&s.left[i]), 4);
        file.write(reinterpret_cast<const char*>(&s.right[i]), 4);
    }
    return true;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 5)
        return 2;
    Sound in;
    if (!readWav(argv[1], in)) {
        std::puts("could not read the input");
        return 1;
    }
    const float seconds = static_cast<float>(std::atof(argv[3]));
    const float amountDb = static_cast<float>(std::atof(argv[4]));
    bool wetOnly = false;
    double startAt = 0.0, keep = -1.0;
    for (int i = 5; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--wet")
            wetOnly = true;
        else if (a == "--start" && i + 1 < argc)
            startAt = std::atof(argv[++i]);
        else if (a == "--length" && i + 1 < argc)
            keep = std::atof(argv[++i]);
    }
    const auto first = static_cast<size_t>(startAt * in.rate);
    const size_t wanted = keep > 0.0 ? static_cast<size_t>(keep * in.rate) : in.left.size() - first;
    const size_t frames = std::min(wanted, in.left.size() - first);
    // 残響の終わりまで聞こえるように後ろへ足す
    const size_t tail = static_cast<size_t>((seconds + 0.5) * in.rate);
    Sound out;
    out.rate = in.rate;
    out.left.assign(frames + tail, 0.0f);
    out.right.assign(frames + tail, 0.0f);
    std::vector<float> dryL(frames + tail, 0.0f), dryR(frames + tail, 0.0f);
    std::copy_n(in.left.begin() + static_cast<std::ptrdiff_t>(first), frames, dryL.begin());
    std::copy_n(in.right.begin() + static_cast<std::ptrdiff_t>(first), frames, dryR.begin());

    unleashing::VoiceReverb reverb;
    reverb.prepare(in.rate);
    const float amount = std::pow(10.0f, amountDb / 20.0f);
    constexpr int kBlock = 128;
    const auto began = std::chrono::steady_clock::now();
    for (size_t at = 0; at < frames + tail; at += kBlock) {
        const int n = static_cast<int>(std::min<size_t>(kBlock, frames + tail - at));
        reverb.process(dryL.data() + at, dryR.data() + at, out.left.data() + at, out.right.data() + at, n, seconds, amount);
    }
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    const double soundSeconds = static_cast<double>(frames + tail) / in.rate;

    float peak = 0.0f;
    for (size_t i = 0; i < out.left.size(); ++i) {
        if (!wetOnly) {
            out.left[i] += dryL[i];
            out.right[i] += dryR[i];
        }
        peak = std::max({peak, std::abs(out.left[i]), std::abs(out.right[i])});
    }
    if (!writeWav(argv[2], out)) {
        std::puts("could not write the output");
        return 1;
    }
    std::printf("%s: %.1f s, peak %.1f dB, load %.3f %% of one core\n", argv[2], soundSeconds, 20.0 * std::log10(std::max(peak, 1e-9f)), took / soundSeconds * 100.0);
    return 0;
}

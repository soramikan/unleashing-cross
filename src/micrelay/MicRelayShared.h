// 「Windows のマイクとして送る」（仕様書 8.5）で、本体と部品（APO）とつなぐ係が揃える取り決め。
// 本体は Local\ に共有メモリを作って書き、部品は今使っている人のセッションのものだけを読む。
// 部品はこの中の数字を信じない（仕様書 8.5 の安全の決まり）。決まった大きさで開き、範囲の外の値は捨てる
#pragma once

#include <atomic>
#include <cstdint>

namespace micrelay {

inline constexpr uint32_t kMagic = 0x31524D55u;   // "UMR1"
inline constexpr uint32_t kVersion = 2;   // 0.31 で輪を 2 倍にした
inline constexpr const wchar_t* kMappingName = L"UnleashingMicRelay";

inline constexpr uint32_t kChannels = 2;
inline constexpr uint32_t kCapacity = 65536;   // フレーム。2 の累乗（読む位置は必ずこれで丸める）。16384 サンプルのブロックでも足りる長さ
inline constexpr uint32_t kMinRate = 8000;
inline constexpr uint32_t kMaxRate = 384000;
inline constexpr uint64_t kStaleMs = 300;      // 書き手の鼓動がこれより古ければ、書いていないとみなして元の音を通す
inline constexpr double kLagSeconds = 0.030;   // 書いた位置からこれだけ遅れたところを読む
inline constexpr float kSampleLimit = 4.0f;    // これを超える値・数でない値・無限は 0 にする

struct alignas(64) Shared {
    uint32_t magic;        // kMagic
    uint32_t version;      // kVersion
    uint32_t sampleRate;   // 書いたレート。本体は録音デバイスのレートに合わせて書く
    uint32_t channels;     // いつも kChannels
    alignas(64) std::atomic<uint64_t> writePos;   // 書いたフレームの通し番号（輪の外）
    alignas(64) std::atomic<uint64_t> beatMs;     // 最後に書いた時の GetTickCount64()
    std::atomic<uint32_t> active;                 // 1 なら書いている
    std::atomic<uint32_t> blockFrames;            // 1 回に書くフレーム数。0 は分からない（前の版の書き手）
    alignas(64) float data[kCapacity * kChannels];   // 左右を交互に
};

static_assert(std::atomic<uint64_t>::is_always_lock_free);
static_assert((kCapacity & (kCapacity - 1)) == 0);

// 部品の名前と置き場（仕様書 8.5 の「名前」）。試作（Unleashing Mic Bridge）とは別の番号にした
inline constexpr const wchar_t* kApoClsidText = L"{25905CA3-E3B3-4BB0-8711-DEDE5B8F83FA}";   // 古い形の LFX の欄
// 同じ部品を、置き場ごとに別の番号でも登録する。記録でどの置き場の部品が動いたかを見分けるため（仕様書 2.33）
inline constexpr const wchar_t* kApoClsidGfxText = L"{5D77AE7B-59EF-4A97-BCE7-741209C2E102}";
inline constexpr const wchar_t* kApoClsidSfxText = L"{3140255F-06F7-4E3F-8656-D4A9E69C0825}";
inline constexpr const wchar_t* kApoClsidMfxText = L"{F49D972C-DC9C-48CF-8BDE-AD638B9D26C4}";
inline constexpr const wchar_t* kApoClsidEfxText = L"{592D9E01-6EAF-47C4-BE70-DEB86EEF853D}";
inline constexpr int kApoSlotCount = 5;
inline constexpr const wchar_t* kApoClsidTexts[kApoSlotCount] = {kApoClsidText, kApoClsidGfxText, kApoClsidSfxText, kApoClsidMfxText, kApoClsidEfxText};
inline constexpr const wchar_t* kApoFriendlyName = L"Unleashing Mic Relay";
inline constexpr const wchar_t* kDllName = L"UnleashingMicRelay.dll";
inline constexpr const wchar_t* kInstallSubfolder = L"Unleashing\\MicRelay";   // Program Files の下
inline constexpr const wchar_t* kStateKey = L"SOFTWARE\\Unleashing\\MicRelay"; // HKLM。録音デバイスごとの元の値の控え
inline constexpr const wchar_t* kLogSubfolder = L"Unleashing\\MicRelay";       // ProgramData の下

// つなぐ係（UnleashingMicRelay.exe）の終わりのコード。本体はこれで結果を出し分ける
enum ExitCode : int {
    kOk = 0,
    kBadArguments = 1,
    kNotAdmin = 2,
    kEndpointNotFound = 3,
    kInstallFailed = 4,       // DLL を置けない・登録できない・中身の指紋が合わない
    kRegistryFailed = 5,      // 効果の値を書けない・控えを残せない
    kAudioRestartFailed = 6,  // Windows Audio を入れ直せない（値は書けている）
    kNothingToRestore = 7,    // 外そうとしたが控えがない
    kCancelled = 8,           // ダイアログで「いいえ」
    kAudioStopFailed = 9,
};

} // namespace micrelay

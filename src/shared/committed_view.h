// 共有メモリを写した後に、写した範囲が全部確保済み（MEM_COMMIT）かを見る（最終チェック 1 回目の D1）。
// 同じ利用者のほかのプログラムが、同じ名前の共有メモリを「予約だけ」（SEC_RESERVE）の形で先に作ると、
// 開けて写せても、確保していないページを読んだ所で例外になって落ちる。マイクの橋では Windows の音のプロセスごと落ちる。
// 予約だけの領域の確保は後から外せないので、写した直後に 1 回見れば足りる
#pragma once

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstddef>

namespace unleashing_shared {

inline bool viewIsCommitted(const void* view, std::size_t bytes)
{
    if (view == nullptr)
        return false;
    const auto* p = static_cast<const unsigned char*>(view);
    const auto* end = p + bytes;
    while (p < end) {
        MEMORY_BASIC_INFORMATION info{};
        if (VirtualQuery(p, &info, sizeof(info)) != sizeof(info))
            return false;
        if (info.State != MEM_COMMIT || (info.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0)
            return false;
        const auto* next = static_cast<const unsigned char*>(info.BaseAddress) + info.RegionSize;
        if (next <= p)
            return false;
        p = next;
    }
    return true;
}

} // namespace unleashing_shared

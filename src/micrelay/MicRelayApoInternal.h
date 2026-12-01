// 「Windows のマイクとして送る」の部品（APO）と、その試験が共通で使う中身。
// MicRelayShared.h の取り決めには触らず、ここに部品と試験だけが使う助けを足す。
// 安全の決まり（仕様書 8.5）の「持ち主と完全性の確認」はここに置いて、部品と試験の両方で同じ判定を使う。
#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>

#include "MicRelayShared.h"

namespace micrelay {

// 部品の CLSID。MicRelayShared.h の kApoClsidText と同じ値を、GUID としても持つ
// {25905CA3-E3B3-4BB0-8711-DEDE5B8F83FA}
inline constexpr GUID kApoClsid = {0x25905ca3, 0xe3b3, 0x4bb0, {0x87, 0x11, 0xde, 0xde, 0x5b, 0x8f, 0x83, 0xfa}};

// 置き場ごとの番号（MicRelayShared.h の kApoClsidTexts と同じ並び）。中身は同じ部品
inline constexpr GUID kApoClsids[kApoSlotCount] = {
    kApoClsid,
    {0x5d77ae7b, 0x59ef, 0x4a97, {0xbc, 0xe7, 0x74, 0x12, 0x09, 0xc2, 0xe1, 0x02}},   // GFX
    {0x3140255f, 0x06f7, 0x4e3f, {0x86, 0x56, 0xd4, 0xa9, 0xe6, 0x9c, 0x08, 0x25}},   // SFX
    {0xf49d972c, 0xdc9c, 0x48cf, {0x8b, 0xde, 0xad, 0x63, 0x8b, 0x9d, 0x26, 0xc4}},   // MFX
    {0x592d9e01, 0x6eaf, 0x47c4, {0xbe, 0x70, 0xde, 0xb8, 0x6e, 0xef, 0x85, 0x3d}},   // EFX
};
inline constexpr const char* kSlotNames[kApoSlotCount] = {"LFX", "GFX", "SFX", "MFX", "EFX"};

// 確認の結果。記録に理由を残すために分けておく
enum class SecurityCheck {
    kAccept = 0,
    kRejectIntegrity = 1,   // 完全性のレベルが中より低い
    kRejectOwner = 2,       // 持ち主が本人でも管理者でも SYSTEM でもない
    kError = 3,             // 権限を読めない
};

// 共有メモリの完全性のレベルが「中」以上か。ラベルがなければ「中」とみなす（仕様書 8.5）
inline bool integrityAtLeastMedium(PACL sacl)
{
    if (sacl == nullptr)
        return true;   // ラベルなし = 中
    for (WORD i = 0; i < sacl->AceCount; ++i) {
        void* ace = nullptr;
        if (!GetAce(sacl, i, &ace))
            continue;
        auto* header = static_cast<ACE_HEADER*>(ace);
        if (header->AceType != SYSTEM_MANDATORY_LABEL_ACE_TYPE)
            continue;
        auto* label = static_cast<SYSTEM_MANDATORY_LABEL_ACE*>(ace);
        PSID sid = &label->SidStart;
        const UCHAR count = *GetSidSubAuthorityCount(sid);
        if (count == 0)
            continue;
        const DWORD rid = *GetSidSubAuthority(sid, count - 1);
        return rid >= SECURITY_MANDATORY_MEDIUM_RID;
    }
    return true;   // ラベルの ACE がなければ中
}

// 持ち主が、今使っている人・管理者・SYSTEM のどれかか
inline bool ownerAcceptable(PSID owner, PSID sessionUser, bool userResolved)
{
    if (owner == nullptr || !IsValidSid(owner))
        return false;
    if (userResolved && sessionUser != nullptr && EqualSid(owner, sessionUser))
        return true;
    BYTE buffer[SECURITY_MAX_SID_SIZE];
    DWORD size = sizeof(buffer);
    if (CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, buffer, &size) && EqualSid(owner, buffer))
        return true;
    size = sizeof(buffer);
    if (CreateWellKnownSid(WinLocalSystemSid, nullptr, buffer, &size) && EqualSid(owner, buffer))
        return true;
    // 今使っている人を割り出せなかったときは、持ち主では弾かない（完全性のレベルで守る。仕様書 8.5）
    return !userResolved;
}

// 共有メモリのハンドルの持ち主と完全性を確かめる。開くときに必ず通す（仕様書 8.5）
inline SecurityCheck verifyMappingSecurity(HANDLE section, PSID sessionUser, bool userResolved)
{
    PSECURITY_DESCRIPTOR sd = nullptr;
    PSID owner = nullptr;
    PACL sacl = nullptr;
    const DWORD rc = GetSecurityInfo(section, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION | LABEL_SECURITY_INFORMATION, &owner, nullptr, nullptr, &sacl, &sd);
    if (rc != ERROR_SUCCESS)
        return SecurityCheck::kError;
    SecurityCheck result = SecurityCheck::kAccept;
    if (!integrityAtLeastMedium(sacl))
        result = SecurityCheck::kRejectIntegrity;
    else if (!ownerAcceptable(owner, sessionUser, userResolved))
        result = SecurityCheck::kRejectOwner;
    if (sd != nullptr)
        LocalFree(sd);
    return result;
}

}   // namespace micrelay

// The tests can keep their temp files in another folder, for a PC whose C: is short of room.
// Set UNLEASHING_WORK_TEMP to that folder. VST plugins loaded during a test leave files in the temp folder,
// and the scan processes inherit this setting. clean-temp.ps1 removes those files.
// When the variable is not set, or the folder does not exist, nothing changes.
#pragma once

#include <cstdlib>
#include <filesystem>
#include <system_error>

inline void useWorkTemp()
{
#ifdef _WIN32
    const wchar_t* const folder = _wgetenv(L"UNLEASHING_WORK_TEMP");
    if (folder == nullptr || *folder == L'\0')
        return;
    std::error_code error;
    if (std::filesystem::is_directory(folder, error)) {
        _wputenv_s(L"TEMP", folder);
        _wputenv_s(L"TMP", folder);
    }
#endif
}

// 記録の保存先を調べる部品。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)

#include "stuttometer/save_dir.hpp"

#include <string>
#include <system_error>

#include <windows.h>
#include <winternl.h> // cfapi.h が使う NTSTATUS
#include <cfapi.h>

namespace stuttometer {

namespace {

// dir か、dir の親のうち、実在する一番近いフォルダ(途中に同じ名前のファイルがあって、dir を作れない時は空)
std::filesystem::path nearest_existing(std::filesystem::path dir) {
    std::error_code ec;
    while (!dir.empty() && !std::filesystem::is_directory(dir, ec)) {
        if (std::filesystem::exists(dir, ec)) return {};
        std::filesystem::path parent = dir.parent_path();
        if (parent == dir) return {};
        dir = std::move(parent);
    }
    return dir;
}

} // namespace

bool can_write_to(const std::filesystem::path& dir) {
    const std::filesystem::path place = nearest_existing(dir);
    if (place.empty()) return false;

    // 「.tmp」のファイルは OneDrive の同期の対象にならない。閉じると消える。
    const std::wstring name = L"stutto_check_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount64()) + L".tmp";
    const HANDLE file = CreateFileW((place / name).c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_TEMPORARY | FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const char byte = 0;
    const bool ok = WriteFile(file, &byte, 1, &written, nullptr) && written == 1;
    CloseHandle(file);
    return ok;
}

std::filesystem::path choose_save_dir(const std::filesystem::path& wanted, const std::filesystem::path& spare) {
    const auto usable = [](const std::filesystem::path& dir) {
        if (dir.empty()) return false;
        std::error_code ec;
        const bool created = std::filesystem::create_directories(dir, ec);
        if (std::filesystem::is_directory(dir, ec) && can_write_to(dir)) return true;
        if (created) RemoveDirectoryW(dir.c_str()); // 作ったのに書き込めない時は、空のフォルダを残さない
        return false;
    };
    return (!usable(wanted) && usable(spare)) ? spare : wanted;
}

bool is_cloud_synced(const std::filesystem::path& dir) {
    const std::filesystem::path place = nearest_existing(dir);
    if (place.empty()) return false;

    // この部品が無い Windows でも起動できるように、使う時に読み込む
    const HMODULE library = LoadLibraryExW(L"cldapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!library) return false;
    bool synced = false;
    if (const auto get_info = reinterpret_cast<decltype(&CfGetSyncRootInfoByPath)>(
            reinterpret_cast<void*>(GetProcAddress(library, "CfGetSyncRootInfoByPath")))) {
        CF_SYNC_ROOT_BASIC_INFO info{};
        DWORD size = 0;
        synced = SUCCEEDED(get_info(place.c_str(), CF_SYNC_ROOT_INFO_BASIC, &info, sizeof(info), &size));
    }
    FreeLibrary(library);
    return synced;
}

} // namespace stuttometer

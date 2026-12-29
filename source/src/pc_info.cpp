// AI にカクつきの原因を分析させる時に使う、PC とゲームの設定の情報。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)

#include "stuttometer/pc_info.hpp"
#include "stuttometer/i18n.hpp"
#include "stuttometer/privilege_utils.hpp"
#include "stuttometer/version.hpp"

#include <winsock2.h> // iphlpapi.h が使う型だけのため(ws2_32 の関数は使わない)
#include <ws2ipdef.h>
#include <windows.h>
#include <iphlpapi.h>
#include <initguid.h>
#include <devguid.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <winioctl.h>
#include <powrprof.h>
#include <shlobj.h>
#include <knownfolders.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cwctype>
#include <fstream>
#include <iterator>
#include <map>
#include <system_error>

namespace stuttometer {

namespace {

std::wstring trimmed(std::wstring_view text) {
    const auto space = [](wchar_t c) { return c == L'\0' || std::iswspace(c) != 0; };
    while (!text.empty() && space(text.front())) text.remove_prefix(1);
    while (!text.empty() && space(text.back())) text.remove_suffix(1);
    return std::wstring(text);
}

std::wstring lower(std::wstring_view text) {
    std::wstring out(text);
    std::transform(out.begin(), out.end(), out.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return out;
}

std::wstring registry_text(const std::wstring& key, const wchar_t* name) {
    wchar_t value[512]{};
    DWORD size = sizeof(value) - sizeof(wchar_t);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), name, RRF_RT_REG_SZ, nullptr, value, &size) != ERROR_SUCCESS) return {};
    return trimmed(value);
}

uint64_t registry_number(const std::wstring& key, const wchar_t* name) {
    uint64_t value = 0;
    DWORD size = sizeof(value);
    const DWORD types = RRF_RT_REG_DWORD | RRF_RT_REG_QWORD | RRF_RT_REG_BINARY;
    return RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), name, types, nullptr, &value, &size) == ERROR_SUCCESS ? value : 0;
}

struct Handle {
    HANDLE value;
    explicit Handle(const std::wstring& name, DWORD access = 0) // ほかのアプリが同じ物を使うのを、じゃましない形で開く
        : value(CreateFileW(name.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr)) {}
    ~Handle() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    explicit operator bool() const { return value != INVALID_HANDLE_VALUE; }
};

// ここから下の read_… は、もう一度呼ぶと調べ直す。一時的に調べられない時は、前の値を残す

// ---- Windows・CPU・GPU・メモリ ----

void read_windows(PcInfo& info) {
    const std::wstring key = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    std::wstring name = registry_text(key, L"ProductName");
    const std::wstring build = registry_text(key, L"CurrentBuildNumber");
    // Windows 11 でも、ここには「Windows 10」と入っている(ビルド 22000 以上が Windows 11)
    if (_wtoi(build.c_str()) >= 22000 && name.starts_with(L"Windows 10")) name.replace(0, 10, L"Windows 11");
    const std::wstring version = registry_text(key, L"DisplayVersion");
    info.windows = trimmed(name + L" " + version);
    const uint64_t revision = registry_number(key, L"UBR");
    info.windows_build = revision == 0 ? build : build + L"." + std::to_wstring(revision);
}

void read_cpu(PcInfo& info) {
    info.cpu = registry_text(L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString");
    info.threads = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    info.cores = 0;

    DWORD size = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &size);
    std::vector<uint64_t> buffer((size + 7) / 8);
    auto* first = reinterpret_cast<std::byte*>(buffer.data());
    if (size == 0 || !GetLogicalProcessorInformationEx(
            RelationProcessorCore, reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(first), &size)) return;
    for (DWORD pos = 0; pos < size; ++info.cores) {
        const DWORD step = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(first + pos)->Size;
        if (step == 0) break;
        pos += step;
    }
}

// 「10-28-2026」を「2026-10-28」にする
std::wstring iso_date(const std::wstring& date) {
    unsigned month = 0, day = 0, year = 0;
    if (swscanf_s(date.c_str(), L"%u-%u-%u", &month, &day, &year) != 3) return date;
    wchar_t text[16]{};
    swprintf_s(text, L"%04u-%02u-%02u", year, month, day);
    return text;
}

void read_gpus(PcInfo& info) {
    const HDEVINFO devices = SetupDiGetClassDevsW(&GUID_DEVCLASS_DISPLAY, nullptr, nullptr, DIGCF_PRESENT);
    if (devices == INVALID_HANDLE_VALUE) return;
    info.gpus.clear();
    SP_DEVINFO_DATA device{};
    device.cbSize = sizeof(device);
    for (DWORD i = 0; SetupDiEnumDeviceInfo(devices, i, &device); ++i) {
        ULONG status = 0, problem = 0;
        if (CM_Get_DevNode_Status(&status, &problem, device.DevInst, 0) == CR_SUCCESS && (status & DN_HAS_PROBLEM)) continue; // 無効にしている物
        wchar_t driver[128]{};
        if (!SetupDiGetDeviceRegistryPropertyW(devices, &device, SPDRP_DRIVER, nullptr, reinterpret_cast<BYTE*>(driver),
                                               sizeof(driver) - sizeof(wchar_t), nullptr)) continue;
        const std::wstring key = std::wstring(L"SYSTEM\\CurrentControlSet\\Control\\Class\\") + driver;

        PcInfo::Gpu gpu;
        gpu.name = registry_text(key, L"DriverDesc");
        if (gpu.name.empty()) continue;
        gpu.memory_bytes = registry_number(key, L"HardwareInformation.qwMemorySize");
        gpu.driver_version = registry_text(key, L"DriverVersion");
        gpu.driver_date = iso_date(registry_text(key, L"DriverDate"));
        // 会社のページや画面に出ている番号も付ける(Windows の番号だけでは、どのドライバーかを調べにくい)
        std::wstring known_as = registry_text(key, L"RadeonSoftwareVersion");
        if (known_as.empty()) known_as = nvidia_driver_number(gpu.name, gpu.driver_version);
        if (!known_as.empty()) gpu.driver_version = known_as + L" / " + gpu.driver_version;
        info.gpus.push_back(std::move(gpu));
    }
    SetupDiDestroyDeviceInfoList(devices);
}

const wchar_t* memory_type_name(uint8_t type) {
    switch (type) { // SMBIOS の決まりの番号
        case 0x18: return L"DDR3";
        case 0x1A: return L"DDR4";
        case 0x1D: return L"LPDDR3";
        case 0x1E: return L"LPDDR4";
        case 0x22: return L"DDR5";
        case 0x23: return L"LPDDR5";
        default:   return L"";
    }
}

// メモリ1枚ごとの記録(SMBIOS の種類 17)を読む。製造番号は読まない。
std::vector<PcInfo::MemoryModule> read_memory_modules() {
    constexpr DWORD RAW_SMBIOS = 0x52534D42; // 'RSMB'
    constexpr size_t HEADER = 8;
    std::vector<uint8_t> raw(GetSystemFirmwareTable(RAW_SMBIOS, 0, nullptr, 0));
    if (raw.size() <= HEADER || GetSystemFirmwareTable(RAW_SMBIOS, 0, raw.data(), static_cast<DWORD>(raw.size())) != raw.size()) return {};

    std::vector<PcInfo::MemoryModule> modules;
    const auto word = [&raw](size_t at) { return static_cast<uint32_t>(raw[at] | (raw[at + 1] << 8)); };
    for (size_t at = HEADER; at + 4 <= raw.size(); ) {
        const uint8_t type = raw[at];
        const size_t length = raw[at + 1];
        if (length < 4 || at + length > raw.size() || type == 127) break;
        if (type == 17 && length >= 0x15) {
            PcInfo::MemoryModule module;
            const uint32_t size = word(at + 0x0C);
            if (size == 0x7FFF && length >= 0x20) {
                module.bytes = (static_cast<uint64_t>(word(at + 0x1C)) | (static_cast<uint64_t>(word(at + 0x1E) & 0x7FFF) << 16)) << 20;
            } else if (size != 0xFFFF) {
                module.bytes = static_cast<uint64_t>(size & 0x7FFF) << ((size & 0x8000) ? 10 : 20);
            }
            module.type = memory_type_name(raw[at + 0x12]);
            if (length >= 0x22) module.speed = word(at + 0x20); // 今動いている速さ
            if (module.speed == 0 && length >= 0x17) module.speed = word(at + 0x15);
            if (module.bytes != 0) modules.push_back(std::move(module));
        }
        // 決まった長さの部分の後に、文字が並ぶ(0 が2つ続いた所で終わる)
        at += length;
        while (at + 1 < raw.size() && (raw[at] != 0 || raw[at + 1] != 0)) ++at;
        at += 2;
    }
    return modules;
}

void read_memory(PcInfo& info) {
    ULONGLONG kilobytes = 0;
    if (GetPhysicallyInstalledSystemMemory(&kilobytes)) {
        info.memory_bytes = kilobytes * 1024;
    } else {
        MEMORYSTATUSEX status{};
        status.dwLength = sizeof(status);
        if (GlobalMemoryStatusEx(&status)) info.memory_bytes = status.ullTotalPhys;
    }
    info.memory_modules = read_memory_modules();
}

// ---- ディスク ----

const wchar_t* bus_name(STORAGE_BUS_TYPE bus) {
    switch (bus) {
        case BusTypeNvme: return L"NVMe";
        case BusTypeSata:
        case BusTypeAta:  return L"SATA";
        case BusTypeUsb:  return L"USB";
        case BusTypeSas:
        case BusTypeScsi: return L"SCSI";
        case BusTypeRAID: return L"RAID";
        case BusTypeSd:
        case BusTypeMmc:  return L"SD";
        default:          return L"";
    }
}

template <typename Out>
bool ask_storage(const Handle& disk, STORAGE_PROPERTY_ID property, Out* out, DWORD out_size) {
    STORAGE_PROPERTY_QUERY query{};
    query.PropertyId = property;
    query.QueryType = PropertyStandardQuery;
    DWORD got = 0;
    return DeviceIoControl(disk.value, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query), out, out_size, &got, nullptr) != 0;
}

wchar_t drive_letter(const std::filesystem::path& path) {
    const std::wstring root = path.root_name().wstring();
    return root.size() == 2 && root[1] == L':' ? static_cast<wchar_t>(std::towupper(root[0])) : L'\0';
}

void read_disks(PcInfo& info, const std::filesystem::path& game_exe) {
    DWORD old_mode = 0;
    SetThreadErrorMode(SEM_FAILCRITICALERRORS, &old_mode); // 空のカードリーダーなどで、Windows の知らせの画面を出さない

    std::map<DWORD, std::vector<PcInfo::Drive>> drives; // ディスクの番号 → 入っているドライブ
    const DWORD present = GetLogicalDrives();
    for (wchar_t letter = L'A'; letter <= L'Z'; ++letter) {
        const std::wstring root = std::wstring(1, letter) + L":\\";
        if (!(present & (1u << (letter - L'A'))) || GetDriveTypeW(root.c_str()) != DRIVE_FIXED) continue;
        const Handle volume(std::wstring(L"\\\\.\\") + letter + L":");
        STORAGE_DEVICE_NUMBER number{};
        DWORD got = 0;
        if (!volume || !DeviceIoControl(volume.value, IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0, &number, sizeof(number), &got, nullptr)) continue;
        ULARGE_INTEGER free_bytes{};
        GetDiskFreeSpaceExW(root.c_str(), nullptr, nullptr, &free_bytes);
        drives[number.DeviceNumber].push_back({ letter, free_bytes.QuadPart });
    }

    wchar_t windows_dir[MAX_PATH]{};
    GetWindowsDirectoryW(windows_dir, MAX_PATH);
    const wchar_t windows_letter = drive_letter(windows_dir);
    const wchar_t game_letter = drive_letter(game_exe);

    info.disks.clear();
    for (DWORD number = 0; number < 32; ++number) {
        const Handle device(L"\\\\.\\PhysicalDrive" + std::to_wstring(number));
        if (!device) continue;

        PcInfo::Disk disk;
        std::vector<uint64_t> buffer(256);
        auto* about = reinterpret_cast<STORAGE_DEVICE_DESCRIPTOR*>(buffer.data());
        const DWORD buffer_size = static_cast<DWORD>(buffer.size() * sizeof(uint64_t));
        STORAGE_BUS_TYPE bus = BusTypeUnknown;
        if (ask_storage(device, StorageDeviceProperty, about, buffer_size)) {
            const auto text = [&](DWORD offset) -> std::wstring {
                if (offset == 0 || offset >= buffer_size) return {};
                const char* start = reinterpret_cast<const char*>(buffer.data()) + offset;
                return trimmed(utf8_to_utf16(std::string_view(start, strnlen_s(start, buffer_size - offset))));
            };
            disk.name = trimmed(text(about->VendorIdOffset) + L" " + text(about->ProductIdOffset));
            bus = about->BusType;
            disk.bus = bus_name(bus);
        }
        DEVICE_SEEK_PENALTY_DESCRIPTOR seek{};
        if (ask_storage(device, StorageDeviceSeekPenaltyProperty, &seek, sizeof(seek))) {
            disk.kind = seek.IncursSeekPenalty ? L"HDD" : L"SSD";
        } else if (bus == BusTypeNvme) {
            disk.kind = L"SSD";
        }
        DISK_GEOMETRY_EX geometry{};
        DWORD got = 0;
        if (DeviceIoControl(device.value, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, nullptr, 0, &geometry, sizeof(geometry), &got, nullptr)) {
            disk.bytes = static_cast<uint64_t>(geometry.DiskSize.QuadPart);
        }
        if (disk.bytes == 0) continue; // カードが入っていないカードリーダーなど
        if (const auto it = drives.find(number); it != drives.end()) disk.drives = it->second;
        for (const PcInfo::Drive& drive : disk.drives) {
            disk.has_windows = disk.has_windows || drive.letter == windows_letter;
            disk.has_game = disk.has_game || drive.letter == game_letter;
        }
        info.disks.push_back(std::move(disk));
    }
    SetThreadErrorMode(old_mode, nullptr);
}

// ---- モニター・電源・ネットワーク ----

template <typename Request>
bool ask_display(Request& request, DISPLAYCONFIG_DEVICE_INFO_TYPE type, const DISPLAYCONFIG_PATH_TARGET_INFO& target) {
    request.header.type = type;
    request.header.size = sizeof(request);
    request.header.adapterId = target.adapterId;
    request.header.id = target.id;
    return DisplayConfigGetDeviceInfo(&request.header) == ERROR_SUCCESS;
}

std::optional<bool> hdr_enabled(const DISPLAYCONFIG_PATH_TARGET_INFO& target) {
    DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 now{}; // Windows 11 24H2 から。広い色と HDR を分けて答える
    if (ask_display(now, DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2, target)) {
        return now.activeColorMode == DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
    }
    DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO before{};
    if (ask_display(before, DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO, target)) return before.advancedColorEnabled != 0;
    return std::nullopt;
}

void read_monitors(PcInfo& info) {
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;
    UINT32 path_count = 0, mode_count = 0;
    LONG result = ERROR_INSUFFICIENT_BUFFER;
    for (int i = 0; i < 4 && result == ERROR_INSUFFICIENT_BUFFER; ++i) { // 調べている間に、画面が増える事がある
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) != ERROR_SUCCESS) return;
        paths.resize(path_count);
        modes.resize(mode_count);
        result = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(), &mode_count, modes.data(), nullptr);
    }
    if (result != ERROR_SUCCESS) return;
    paths.resize(path_count);
    modes.resize(mode_count);

    std::vector<PcInfo::Monitor> found;
    for (const DISPLAYCONFIG_PATH_INFO& path : paths) {
        PcInfo::Monitor monitor;
        const UINT32 source = path.sourceInfo.modeInfoIdx;
        if (source < modes.size() && modes[source].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) {
            const DISPLAYCONFIG_SOURCE_MODE& mode = modes[source].sourceMode;
            monitor.width = mode.width;
            monitor.height = mode.height;
            monitor.main = mode.position.x == 0 && mode.position.y == 0;
        }
        const DISPLAYCONFIG_RATIONAL& rate = path.targetInfo.refreshRate;
        if (rate.Denominator != 0) monitor.refresh_hz = static_cast<double>(rate.Numerator) / rate.Denominator;
        DISPLAYCONFIG_TARGET_DEVICE_NAME name{};
        if (ask_display(name, DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, path.targetInfo)) monitor.name = trimmed(name.monitorFriendlyDeviceName);
        monitor.hdr = hdr_enabled(path.targetInfo);
        found.push_back(std::move(monitor));
    }
    if (found.empty()) return; // 画面が全部消えている時
    std::stable_partition(found.begin(), found.end(), [](const PcInfo::Monitor& m) { return m.main; });
    info.monitors = std::move(found);
}

void read_power(PcInfo& info) {
    SYSTEM_POWER_STATUS status{};
    const bool known = GetSystemPowerStatus(&status) != 0;
    const bool on_battery = known && status.ACLineStatus == 0;
    constexpr BYTE NO_BATTERY = 128, UNKNOWN_BATTERY = 255;
    if (known && status.BatteryFlag != NO_BATTERY && status.BatteryFlag != UNKNOWN_BATTERY) info.on_battery = on_battery;

    GUID* scheme = nullptr;
    if (PowerGetActiveScheme(nullptr, &scheme) != ERROR_SUCCESS || !scheme) return;
    wchar_t name[256]{};
    DWORD size = sizeof(name) - sizeof(wchar_t);
    const bool named = PowerReadFriendlyName(nullptr, scheme, nullptr, nullptr, reinterpret_cast<UCHAR*>(name), &size) == ERROR_SUCCESS;
    info.power_plan = named ? trimmed(name) : std::wstring();
    info.power_mode = PcInfo::PowerMode::Unknown;
    wchar_t id[40]{};
    const bool balanced = StringFromGUID2(*scheme, id, static_cast<int>(std::size(id))) > 0 && lower(id) == L"{381b4222-f694-41f0-9685-ff5bb260df2e}";
    LocalFree(scheme);
    if (!balanced) return; // 「電源モード」は、電源プランが「バランス」の時だけ働く

    const std::wstring mode = lower(registry_text(L"SYSTEM\\CurrentControlSet\\Control\\Power\\User\\PowerSchemes",
                                                  on_battery ? L"ActiveOverlayDcPowerScheme" : L"ActiveOverlayAcPowerScheme"));
    info.power_mode = mode == L"961cc777-2547-4f9d-8174-7d86181b8a7a" ? PcInfo::PowerMode::Efficiency
                    : mode == L"3af9b8d9-7c97-431d-ad78-34a8bfea439f" ? PcInfo::PowerMode::Better
                    : mode == L"ded574b5-45a0-4f42-8737-46345c09c238" ? PcInfo::PowerMode::Best
                                                                      : PcInfo::PowerMode::Balanced;
}

void read_links(PcInfo& info) {
    const ULONG flags = GAA_FLAG_SKIP_UNICAST | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                        GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_SKIP_FRIENDLY_NAME | GAA_FLAG_INCLUDE_GATEWAYS;
    ULONG size = 32 * 1024;
    std::vector<uint64_t> buffer;
    ULONG result = ERROR_BUFFER_OVERFLOW;
    for (int i = 0; i < 4 && result == ERROR_BUFFER_OVERFLOW; ++i) {
        buffer.assign((size + 7) / 8, 0);
        result = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data()), &size);
    }
    if (result == ERROR_NO_DATA) info.links.clear(); // 機器が1つも無い
    if (result != ERROR_SUCCESS) return;

    std::vector<std::pair<ULONG, PcInfo::Link>> found; // 優先の順(小さい方を先に使う)
    for (const auto* a = reinterpret_cast<const IP_ADAPTER_ADDRESSES*>(buffer.data()); a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || !a->FirstGatewayAddress) continue; // インターネットへの出口が無い物
        PcInfo::Link link;
        link.kind = a->IfType == IF_TYPE_ETHERNET_CSMACD ? PcInfo::LinkKind::Wired
                  : a->IfType == IF_TYPE_IEEE80211       ? PcInfo::LinkKind::WiFi
                  : (a->IfType == IF_TYPE_WWANPP || a->IfType == IF_TYPE_WWANPP2) ? PcInfo::LinkKind::Mobile
                                                                                 : PcInfo::LinkKind::Other;
        constexpr ULONG64 UNKNOWN_SPEED = ~0ull;
        if (a->ReceiveLinkSpeed != UNKNOWN_SPEED) link.receive_bps = a->ReceiveLinkSpeed;
        if (a->TransmitLinkSpeed != UNKNOWN_SPEED) link.send_bps = a->TransmitLinkSpeed;
        found.emplace_back((std::min)(a->Ipv4Metric, a->Ipv6Metric), link);
    }
    std::stable_sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    info.links.clear();
    for (const auto& item : found) info.links.push_back(item.second);
}

// ---- Path of Exile の設定 ----

uint64_t ticks(FILETIME time) { return (static_cast<uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime; }

uint64_t ticks_now() {
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    return ticks(now);
}

std::wstring local_time_text(uint64_t utc, bool with_seconds = false) {
    const FILETIME time{ static_cast<DWORD>(utc), static_cast<DWORD>(utc >> 32) };
    SYSTEMTIME utc_parts{}, local{};
    if (utc == 0 || !FileTimeToSystemTime(&time, &utc_parts) || !SystemTimeToTzSpecificLocalTime(nullptr, &utc_parts, &local)) return {};
    wchar_t text[32]{};
    swprintf_s(text, L"%04u-%02u-%02u %02u:%02u", local.wYear, local.wMonth, local.wDay, local.wHour, local.wMinute);
    if (!with_seconds) return text;
    wchar_t seconds[8]{};
    swprintf_s(seconds, L":%02u", local.wSecond);
    return std::wstring(text) + seconds;
}

std::string read_whole_file(const std::filesystem::path& path) {
    constexpr LONGLONG TOO_LARGE = 4 * 1024 * 1024;
    const Handle file(path.wstring(), GENERIC_READ);
    LARGE_INTEGER size{};
    if (!file || !GetFileSizeEx(file.value, &size) || size.QuadPart > TOO_LARGE) return {};
    std::string bytes(static_cast<size_t>(size.QuadPart), '\0');
    DWORD got = 0;
    if (!ReadFile(file.value, bytes.data(), static_cast<DWORD>(bytes.size()), &got, nullptr)) return {};
    bytes.resize(got);
    if (bytes.starts_with("\xFF\xFE")) { // UTF-16
        std::wstring wide((bytes.size() - 2) / 2, L'\0');
        std::copy_n(bytes.data() + 2, wide.size() * 2, reinterpret_cast<char*>(wide.data()));
        return utf16_to_utf8(wide);
    }
    return bytes;
}

uint64_t saved_time(const std::filesystem::path& file) {
    WIN32_FILE_ATTRIBUTE_DATA about{};
    return GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &about) ? ticks(about.ftLastWriteTime) : 0;
}

// ゲームの設定を読む。ゲームが保存し直していない時は、ファイルを開かない
void read_game(PcInfo::GameSettings& settings) {
    constexpr uint64_t SECOND = 10'000'000;
    constexpr uint64_t MILLISECOND = 10'000;
    for (int i = 0; i < 3; ++i) {
        const uint64_t saved = saved_time(settings.file);
        if (saved == 0 || saved == settings.saved) return;
        // 保存したばかりの時は、まだ書いている途中かもしれないので、1秒たつまで待つ
        const uint64_t now = ticks_now();
        if (now >= saved && now - saved < SECOND) {
            Sleep(static_cast<DWORD>((SECOND - (now - saved)) / MILLISECOND) + 1);
            continue;
        }
        std::vector<std::string> lines = pick_poe_settings(read_whole_file(settings.file));
        if (saved_time(settings.file) != saved) continue; // 読んでいる間に、また保存した
        if (lines.empty()) return;
        settings.saved = saved;
        settings.lines = std::move(lines);
        return;
    }
}

void read_game_settings(PcInfo& info, PoeGame game) {
    PWSTR raw = nullptr;
    std::filesystem::path documents;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &raw)) && raw) documents = raw;
    CoTaskMemFree(raw);
    if (documents.empty()) return;

    struct Source { PoeGame game; const wchar_t* name; const wchar_t* file; };
    constexpr Source sources[] = {
        { PoeGame::Poe2, L"Path of Exile 2", L"poe2_production_Config.ini" },
        { PoeGame::Poe1, L"Path of Exile",   L"production_Config.ini" },
    };
    std::vector<PcInfo::GameSettings> found;
    for (const Source& source : sources) {
        if (game != PoeGame::Unsure && game != source.game) continue;
        const auto before = std::find_if(info.games.begin(), info.games.end(), [&](const auto& g) { return g.game == source.name; });
        PcInfo::GameSettings settings = before != info.games.end() ? *before : PcInfo::GameSettings{};
        settings.game = source.name;
        settings.file = documents / L"My Games" / source.name / source.file;
        read_game(settings);
        found.push_back(std::move(settings)); // ファイルがまだ無い時も残す(記録の途中でできた時に読む)
    }
    info.games = std::move(found);
}

void read_everything(PcInfo& info, const std::filesystem::path& game_exe) {
    read_windows(info);
    read_cpu(info);
    read_gpus(info);
    read_memory(info);
    read_disks(info, game_exe);
    read_monitors(info);
    read_power(info);
    read_links(info);
    read_game_settings(info, poe_game_from_exe(game_exe));
}

// ---- 文にする ----

// 小数の終わりの 0 を付けない(「144」「59.94」)
std::wstring short_number(double value, int decimals) {
    std::wstring text = i18n::number(value, decimals);
    if (text.find(L'.') == std::wstring::npos) return text;
    while (text.back() == L'0') text.pop_back();
    if (text.back() == L'.') text.pop_back();
    return text;
}

std::wstring disk_size(uint64_t bytes) { // 箱に書いてある数字と同じ数え方(1 GB = 1,000,000,000 バイト)
    const double gb = static_cast<double>(bytes) / 1e9;
    return gb >= 999.5 ? trf("pcinfo.tb", { { "count", short_number(gb / 1000.0, 1) } })
                       : trf("pcinfo.gb", { { "count", short_number(gb, 0) } });
}

std::wstring memory_size(uint64_t bytes) { // メモリは 1 GB = 1024 x 1024 x 1024 バイト
    return trf("pcinfo.gb", { { "count", short_number(static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0), 0) } });
}

std::wstring link_speed(uint64_t bps) {
    const double mbps = static_cast<double>(bps) / 1e6;
    return mbps >= 1000.0 ? trf("pcinfo.gbps", { { "count", short_number(mbps / 1000.0, 1) } })
                          : trf("pcinfo.mbps", { { "count", short_number(mbps, 0) } });
}

// 「値(くわしい事)」。分からなかった物は書かない
std::wstring with_details(const std::wstring& value, std::initializer_list<std::wstring> details) {
    std::wstring joined;
    for (const std::wstring& detail : details) {
        if (detail.empty()) continue;
        if (!joined.empty()) joined += i18n::current_language().list_separator;
        joined += detail;
    }
    if (value.empty() || joined.empty()) return value + joined;
    return trf("pcinfo.item_details", { { "value", value }, { "details", joined } });
}

std::wstring monitor_text(const PcInfo::Monitor& monitor, bool several) {
    return with_details(monitor.name, {
        monitor.width == 0 ? std::wstring() : trf("pcinfo.resolution", { { "width", monitor.width }, { "height", monitor.height } }),
        monitor.refresh_hz <= 0.0 ? std::wstring() : trf("pcinfo.hz", { { "count", short_number(monitor.refresh_hz, 2) } }),
        monitor.hdr.has_value() ? std::wstring(tr(*monitor.hdr ? "pcinfo.hdr_on" : "pcinfo.hdr_off")) : std::wstring(),
        monitor.main && several ? std::wstring(tr("pcinfo.main_monitor")) : std::wstring() });
}

std::wstring power_mode_text(PcInfo::PowerMode mode) {
    switch (mode) {
        case PcInfo::PowerMode::Efficiency: return tr("pcinfo.mode_efficiency");
        case PcInfo::PowerMode::Balanced:   return tr("pcinfo.mode_balanced");
        case PcInfo::PowerMode::Better:     return tr("pcinfo.mode_better");
        case PcInfo::PowerMode::Best:       return tr("pcinfo.mode_best");
        case PcInfo::PowerMode::Unknown:    break;
    }
    return {};
}

std::wstring power_source_text(std::optional<bool> on_battery) {
    return on_battery ? std::wstring(tr(*on_battery ? "pcinfo.battery" : "pcinfo.outlet")) : std::wstring();
}

std::wstring link_text(const PcInfo::Link& link) {
    const std::wstring kind = tr(link.kind == PcInfo::LinkKind::Wired  ? "pcinfo.wired"
                               : link.kind == PcInfo::LinkKind::WiFi   ? "pcinfo.wifi"
                               : link.kind == PcInfo::LinkKind::Mobile ? "pcinfo.mobile"
                                                                       : "pcinfo.other_link");
    if (link.receive_bps == link.send_bps) return with_details(kind, { link.receive_bps == 0 ? std::wstring() : link_speed(link.receive_bps) });
    return with_details(kind, {
        link.receive_bps == 0 ? std::wstring() : trf("pcinfo.receive", { { "speed", link_speed(link.receive_bps) } }),
        link.send_bps == 0 ? std::wstring() : trf("pcinfo.send", { { "speed", link_speed(link.send_bps) } }) });
}

// ---- 変わった設定 ----

// 比べる物と、変わった時に書く文
struct Compared {
    std::wstring key;
    std::wstring text;
};

std::vector<Compared> compared_monitors(const PcInfo& info, bool several) {
    std::vector<Compared> out;
    for (const PcInfo::Monitor& monitor : info.monitors) {
        const std::wstring text = monitor_text(monitor, several);
        out.push_back({ text, text });
    }
    return out;
}

std::vector<Compared> compared_links(const PcInfo& info) {
    std::vector<Compared> out;
    for (const PcInfo::Link& link : info.links) {
        const std::wstring text = link_text(link);
        // Wi-Fi などの速さは、使っている間に自然に変わるので、比べない
        out.push_back({ link.kind == PcInfo::LinkKind::Wired ? text : std::to_wstring(static_cast<int>(link.kind)), text });
    }
    return out;
}

} // namespace

std::wstring nvidia_driver_number(std::wstring_view gpu_name, std::wstring_view windows_version) {
    if (lower(gpu_name).find(L"nvidia") == std::wstring::npos) return {};
    std::wstring digits;
    for (const wchar_t c : windows_version) {
        if (c >= L'0' && c <= L'9') digits += c;
    }
    if (digits.size() < 5) return {};
    const std::wstring last = digits.substr(digits.size() - 5);
    return last.substr(0, 3) + L"." + last.substr(3);
}

PoeGame poe_game_from_exe(const std::filesystem::path& exe) {
    if (exe.empty()) return PoeGame::Unsure;
    if (!lower(exe.filename().wstring()).starts_with(L"pathofexile")) return PoeGame::NotPoe;
    // 実行ファイルの名前は 1 と 2 で同じなので、フォルダの名前で見分ける
    const std::wstring folder = lower(exe.parent_path().wstring());
    const auto has = [&folder](std::initializer_list<const wchar_t*> names) {
        return std::any_of(names.begin(), names.end(), [&folder](const wchar_t* name) { return folder.find(name) != std::wstring::npos; });
    };
    if (has({ L"path of exile 2", L"path of exile2", L"pathofexile2", L"poe2", L"poe 2" })) return PoeGame::Poe2;
    return has({ L"path of exile", L"pathofexile" }) ? PoeGame::Poe1 : PoeGame::Unsure;
}

std::vector<std::string> pick_poe_settings(std::string_view file_text) {
    constexpr size_t LONGEST_LINE = 200;
    std::vector<std::string> found;
    std::string_view section;
    while (!file_text.empty()) {
        const size_t end = file_text.find('\n');
        std::string_view line = file_text.substr(0, end);
        file_text.remove_prefix(end == std::string_view::npos ? file_text.size() : end + 1);
        if (line.starts_with("\xEF\xBB\xBF")) line.remove_prefix(3);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.remove_suffix(1);
        if (line.starts_with('[')) {
            section = line;
            continue;
        }
        const size_t equal = line.find('=');
        if (equal == std::string_view::npos || line.size() > LONGEST_LINE) continue;
        const std::string_view name = line.substr(0, equal);
        const bool wanted = section == "[DISPLAY]"    ? !name.ends_with("_uid") // 機器ごとに違う番号
                          : section == "[GENERAL]"    ? name == "engine_multithreading_mode"
                          : section == "[NETWORKING]" ? name == "networking_type"
                                                      : false;
        if (wanted) found.emplace_back(line);
    }
    std::sort(found.begin(), found.end()); // ファイルの中では順番がばらばらなので、関係のある項目が並ぶようにする
    return found;
}

std::filesystem::path process_exe_path(uint32_t pid) {
    if (pid == 0) return {};
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return {};
    std::wstring path(32768, L'\0');
    DWORD size = static_cast<DWORD>(path.size());
    const bool ok = QueryFullProcessImageNameW(process, 0, path.data(), &size) != 0;
    CloseHandle(process);
    path.resize(ok ? size : 0);
    return path;
}

PcInfo collect_pc_info(const std::filesystem::path& game_exe) {
    PcInfo info;
    read_everything(info, game_exe);
    return info;
}

void PcInfoHistory::read_all(const std::filesystem::path& game_exe) {
    PcInfo now = info_;
    read_everything(now, game_exe);
    update(std::move(now), ticks_now());
}

bool PcInfoHistory::read_changing(bool monitors_changed) {
    PcInfo now = info_;
    read_power(now);
    read_links(now);
    for (PcInfo::GameSettings& game : now.games) read_game(game);
    if (monitors_changed) read_monitors(now);
    return update(std::move(now), ticks_now());
}

void PcInfoHistory::read_last(bool monitors_changed) {
    read_changing(monitors_changed);
    if (monitors_changed) return;
    PcInfo now = info_;
    read_monitors(now);
    update(std::move(now), 0); // 知らせが来なかったので、いつ変わったか分からない
}

bool PcInfoHistory::update(PcInfo now, uint64_t time) {
    if (started_ == 0) { // 初めて調べた時は、比べる物が無い
        started_ = time;
        info_ = std::move(now);
        return false;
    }
    bool changed = false;
    const auto note = [&](std::wstring name, std::wstring before, std::wstring after, uint64_t at) {
        if (before == after) return;
        changed = true;
        changes_.push_back({ at, std::move(name), std::move(before), std::move(after) });
        if (changes_.size() > MAX_CHANGES) changes_.pop_front();
    };
    // 同じ物を除いた残りを、順に組にする。増えた物・無くなった物は、片方が空になる
    const auto note_list = [&](const char* label, std::vector<Compared> before, const std::vector<Compared>& after) {
        std::vector<Compared> added;
        for (const Compared& a : after) {
            const auto same = std::find_if(before.begin(), before.end(), [&a](const Compared& b) { return a.key == b.key; });
            if (same == before.end()) added.push_back(a);
            else before.erase(same);
        }
        for (size_t i = 0; i < (std::max)(before.size(), added.size()); ++i) {
            note(tr(label), i < before.size() ? before[i].text : std::wstring(), i < added.size() ? added[i].text : std::wstring(), time);
        }
    };

    for (const PcInfo::GameSettings& game : now.games) {
        const auto before = std::find_if(info_.games.begin(), info_.games.end(), [&game](const auto& g) { return g.game == game.game; });
        if (before == info_.games.end() || before->lines.empty() || game.lines.empty()) continue; // 初めて読めた時は、比べる物が無い
        std::map<std::string, std::array<std::wstring, 2>> values; // 項目名 → 前の値と、今の値
        const auto add = [&values](const std::vector<std::string>& lines, size_t side) {
            for (const std::string& line : lines) {
                const size_t equal = line.find('=');
                values[line.substr(0, equal)][side] = utf8_to_utf16(line.substr(equal + 1));
            }
        };
        add(before->lines, 0);
        add(game.lines, 1);
        // 変わった時刻は、ゲームが保存した時刻。古いファイルに入れ替えた時などは、調べた時刻にする
        const uint64_t at = game.saved >= started_ && game.saved <= time ? game.saved : time;
        for (const auto& [name, value] : values) note(game.game + L" " + utf8_to_utf16(name), value[0], value[1], at);
    }

    const bool several = info_.monitors.size() > 1 || now.monitors.size() > 1;
    note_list("pcinfo.monitor", compared_monitors(info_, several), compared_monitors(now, several));
    note(tr("pcinfo.power_plan"), info_.power_plan, now.power_plan, time);
    note(tr("pcinfo.power_mode"), power_mode_text(info_.power_mode), power_mode_text(now.power_mode), time);
    note(tr("pcinfo.power_source"), power_source_text(info_.on_battery), power_source_text(now.on_battery), time);
    note_list("pcinfo.network", compared_links(info_), compared_links(now));
    info_ = std::move(now);
    return changed;
}

std::wstring PcInfoHistory::text() const { return pc_info_text(info_, local_time_text(ticks_now()), changes_); }

std::wstring pc_info_text(const PcInfo& info, std::wstring_view time, const std::deque<PcInfoChange>& changes) {
    std::wstring out;
    const auto line = [&out](std::wstring_view text) {
        out += text;
        out += L'\n';
    };
    // 「見出し: 値(くわしい事)」の1行。分からなかった物は書かない
    const auto item = [&line](const char* label, const std::wstring& value, std::initializer_list<std::wstring> details = {}) {
        const std::wstring text = with_details(value, details);
        if (!text.empty()) line(trf("pcinfo.item", { { "label", tr(label) }, { "value", text } }));
    };
    const auto when = [](bool shown, const char* key) { return shown ? std::wstring(tr(key)) : std::wstring(); };

    line(trf("pcinfo.title", { { "time", time } }));
    line(tr("pcinfo.about"));
    line(L"");
    item("pcinfo.windows", info.windows, {
        info.windows_build.empty() ? std::wstring() : trf("pcinfo.build", { { "number", info.windows_build } }) });
    item("pcinfo.cpu", info.cpu, {
        info.cores == 0 ? std::wstring() : trf("pcinfo.cores", { { "count", info.cores } }),
        info.threads == 0 ? std::wstring() : trf("pcinfo.threads", { { "count", info.threads } }) });
    for (const PcInfo::Gpu& gpu : info.gpus) {
        item("pcinfo.gpu", gpu.name, {
            gpu.memory_bytes == 0 ? std::wstring() : trf("pcinfo.video_memory", { { "size", memory_size(gpu.memory_bytes) } }),
            gpu.driver_version.empty() ? std::wstring() : trf("pcinfo.driver", { { "version", gpu.driver_version } }),
            gpu.driver_date.empty() ? std::wstring() : trf("pcinfo.driver_date", { { "date", gpu.driver_date } }) });
    }
    if (info.memory_bytes != 0) {
        const auto& modules = info.memory_modules;
        const bool same = !modules.empty() && std::all_of(modules.begin(), modules.end(), [&](const auto& m) { return m == modules.front(); });
        std::wstring sizes;
        if (same) {
            sizes = trf("pcinfo.modules", { { "size", memory_size(modules.front().bytes) }, { "count", modules.size() } });
        } else {
            for (const auto& module : modules) sizes += (sizes.empty() ? L"" : L" + ") + memory_size(module.bytes);
        }
        item("pcinfo.memory", memory_size(info.memory_bytes), {
            sizes,
            modules.empty() ? std::wstring() : modules.front().type,
            modules.empty() || modules.front().speed == 0 ? std::wstring() : trf("pcinfo.mts", { { "count", modules.front().speed } }) });
    }
    for (const PcInfo::Disk& disk : info.disks) {
        std::wstring free_space;
        for (const PcInfo::Drive& drive : disk.drives) {
            if (!free_space.empty()) free_space += i18n::current_language().list_separator;
            free_space += trf("pcinfo.free", { { "drive", std::wstring(1, drive.letter) }, { "size", disk_size(drive.free_bytes) } });
        }
        item("pcinfo.disk", disk.name, { disk.kind, disk.bus, disk_size(disk.bytes), free_space,
                                         when(disk.has_windows, "pcinfo.disk_windows"), when(disk.has_game, "pcinfo.disk_game") });
    }
    for (const PcInfo::Monitor& monitor : info.monitors) item("pcinfo.monitor", monitor_text(monitor, info.monitors.size() > 1));
    item("pcinfo.power_plan", info.power_plan);
    item("pcinfo.power_mode", power_mode_text(info.power_mode));
    item("pcinfo.power_source", power_source_text(info.on_battery));
    for (const PcInfo::Link& link : info.links) item("pcinfo.network", link_text(link));
    if (!changes.empty()) { // AI が先に読むように、ゲームの設定の一覧より前に置く
        const auto shown = [](const std::wstring& value) { return value.empty() ? std::wstring(tr("pcinfo.none")) : value; };
        line(L"");
        line(tr("pcinfo.changes_heading"));
        line(tr("pcinfo.changes_note"));
        for (const PcInfoChange& change : changes) {
            line(trf("pcinfo.change", { { "time", change.time == 0 ? std::wstring(tr("pcinfo.time_unknown")) : local_time_text(change.time, true) },
                                        { "name", change.name }, { "before", shown(change.before) }, { "after", shown(change.after) } }));
        }
    }
    for (const PcInfo::GameSettings& settings : info.games) {
        if (settings.lines.empty()) continue;
        line(L"");
        line(trf("pcinfo.game_heading", { { "game", settings.game }, { "time", local_time_text(settings.saved) } }));
        line(tr("pcinfo.game_note"));
        for (const std::string& setting : settings.lines) line(utf8_to_utf16(setting));
    }
    return out;
}

std::wstring make_pc_info_text(const std::filesystem::path& game_exe) {
    PcInfoHistory now;
    now.read_all(game_exe);
    return now.text();
}

bool save_pc_info(const std::filesystem::path& dir, std::wstring_view text) {
    if (dir.empty()) return false;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    std::ofstream file(dir / PC_INFO_FILE_NAME, std::ios::binary | std::ios::trunc);
    if (!file.is_open()) return false;
    std::wstring windows_lines;
    for (const wchar_t c : text) {
        if (c == L'\n') windows_lines += L'\r';
        windows_lines += c;
    }
    file << "\xEF\xBB\xBF" << utf16_to_utf8(windows_lines); // 先頭の印は、どの道具で開いても日本語が読めるようにするため
    file.flush();
    return file.good();
}

std::wstring load_pc_info(const std::filesystem::path& dir) {
    constexpr std::size_t MAX_BYTES = 256 * 1024; // これより大きい時は、このアプリが作った物ではない
    if (dir.empty()) return {};
    std::ifstream file(dir / PC_INFO_FILE_NAME, std::ios::binary);
    if (!file.is_open()) return {};
    std::string bytes(MAX_BYTES + 1, '\0');
    file.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    bytes.resize(static_cast<std::size_t>(file.gcount()));
    if (bytes.size() > MAX_BYTES) return {};
    if (bytes.starts_with("\xEF\xBB\xBF")) bytes.erase(0, 3);
    std::erase(bytes, '\r');
    return utf8_to_utf16(bytes);
}

} // namespace stuttometer

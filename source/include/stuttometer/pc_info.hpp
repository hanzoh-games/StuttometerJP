#pragma once

// AI にカクつきの原因を分析させる時に使う、PC とゲームの設定の情報。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)
//
// 利用者が同意した時だけ、記録と同じフォルダに1つのファイルで保存する。
// アカウント名・Windows のユーザー名・PC 名・IP アドレス・Wi-Fi の名前・製造番号・ファイルの場所は、集めない。

#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace stuttometer {

inline constexpr wchar_t PC_INFO_FILE_NAME[] = L"stutto_pc_info.txt";

// 調べた結果。分からなかった物は、空か 0 のまま
struct PcInfo {
    struct Gpu {
        std::wstring name;
        uint64_t memory_bytes{0};
        std::wstring driver_version;
        std::wstring driver_date; // 2026-10-28
    };
    struct MemoryModule {
        uint64_t bytes{0};
        uint32_t speed{0}; // MT/s
        std::wstring type; // DDR5 など
        bool operator==(const MemoryModule&) const = default;
    };
    struct Drive {
        wchar_t letter{0};
        uint64_t free_bytes{0};
    };
    struct Disk {
        std::wstring name;
        std::wstring kind; // SSD・HDD
        std::wstring bus;  // NVMe・SATA・USB など
        uint64_t bytes{0};
        std::vector<Drive> drives;
        bool has_windows{false};
        bool has_game{false};
    };
    struct Monitor {
        std::wstring name;
        uint32_t width{0};
        uint32_t height{0};
        double refresh_hz{0.0};
        std::optional<bool> hdr;
        bool main{false};
    };
    enum class PowerMode : uint8_t { Unknown, Efficiency, Balanced, Better, Best };
    enum class LinkKind : uint8_t { Wired, WiFi, Mobile, Other };
    struct Link {
        LinkKind kind{LinkKind::Other};
        uint64_t receive_bps{0};
        uint64_t send_bps{0};
    };
    struct GameSettings {
        std::wstring game;
        std::filesystem::path file;     // 設定ファイル(文には書かない)
        uint64_t saved{0};              // ゲームが最後に保存した時刻(Windows の FILETIME。世界標準時)
        std::vector<std::string> lines; // 「項目名=値」。ゲームの設定ファイルのまま。まだ読めていない時は空
    };

    std::wstring windows;
    std::wstring windows_build;
    std::wstring cpu;
    uint32_t cores{0};
    uint32_t threads{0};
    std::vector<Gpu> gpus;
    uint64_t memory_bytes{0};
    std::vector<MemoryModule> memory_modules;
    std::vector<Disk> disks;
    std::vector<Monitor> monitors;
    std::wstring power_plan;
    PowerMode power_mode{PowerMode::Unknown};
    std::optional<bool> on_battery; // バッテリーが無い PC では空
    std::vector<Link> links;
    std::vector<GameSettings> games;
};

// この PC を調べる。game_exe は、記録しているゲームの実行ファイル(まだ分からない時は空)。
[[nodiscard]] PcInfo collect_pc_info(const std::filesystem::path& game_exe);

// 記録している間に変わった設定の1件
struct PcInfoChange {
    uint64_t time{0};    // 変わった時刻(FILETIME。分からない時は 0)
    std::wstring name;
    std::wstring before; // 無かった時は空
    std::wstring after;  // 無くなった時は空
};

// 選択中の言語の文にする(改行は「\n」)。time は、調べた時刻
[[nodiscard]] std::wstring pc_info_text(const PcInfo& info, std::wstring_view time, const std::deque<PcInfoChange>& changes = {});

// 1回の記録の間の、PC とゲームの設定。途中で変わった設定を、時刻と、変わる前後の値で残す
class PcInfoHistory {
public:
    static constexpr size_t MAX_CHANGES = 200; // これより多い時は、古い物から消す

    // 全部を調べる(記録を始めた時・ゲームが見つかった時)
    void read_all(const std::filesystem::path& game_exe);
    // 記録の途中で変わり得る物だけを調べる。変わった設定があれば true。
    // モニターは、何度も調べるとゲームの表示に影響する事があるので、変わったという知らせが来た時だけ調べる
    bool read_changing(bool monitors_changed);
    // 記録を停止した時の値を調べる(モニターも調べる)
    void read_last(bool monitors_changed);

    // 調べた結果を、前の結果と比べて残す。time は調べた時刻(いつ変わったか分からない時は 0)。変わった設定があれば true
    bool update(PcInfo now, uint64_t time);

    [[nodiscard]] const PcInfo& info() const noexcept { return info_; }
    [[nodiscard]] const std::deque<PcInfoChange>& changes() const noexcept { return changes_; }
    // 保存する文
    [[nodiscard]] std::wstring text() const;

private:
    PcInfo info_;
    std::deque<PcInfoChange> changes_;
    uint64_t started_{0}; // 初めに調べた時刻
};

// 調べて文にする(記録していない時に使う)
[[nodiscard]] std::wstring make_pc_info_text(const std::filesystem::path& game_exe);

// dir に PC_INFO_FILE_NAME で保存する。フォルダが無い時は作る。前の物は書き直す。
bool save_pc_info(const std::filesystem::path& dir, std::wstring_view text);

// dir に保存してある文を読む(改行は「\n」)。読めない時は空
[[nodiscard]] std::wstring load_pc_info(const std::filesystem::path& dir);

// 動いているアプリの実行ファイル(分からない時は空)
[[nodiscard]] std::filesystem::path process_exe_path(uint32_t pid);

// 実行ファイルの場所から分かる、Path of Exile の種類
enum class PoeGame : uint8_t { NotPoe, Unsure, Poe1, Poe2 };
[[nodiscard]] PoeGame poe_game_from_exe(const std::filesystem::path& exe);

// Path of Exile の設定ファイルの中身から、グラフィックスと通信の項目だけを取り出す。
// アカウント名がある [LOGIN] などは、読み飛ばす。
[[nodiscard]] std::vector<std::string> pick_poe_settings(std::string_view file_text);

// NVIDIA の会社が使うドライバーの番号(32.0.15.6094 → 560.94)。ほかの会社の物は空
[[nodiscard]] std::wstring nvidia_driver_number(std::wstring_view gpu_name, std::wstring_view windows_version);

} // namespace stuttometer

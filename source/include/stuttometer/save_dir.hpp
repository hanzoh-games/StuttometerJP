#pragma once

// 記録の保存先を調べる部品。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)

#include <filesystem>

namespace stuttometer {

// dir に新しいファイルを書き込めるか。すぐに消える小さなファイルを作って確かめる。
// dir がまだ無い時は、作らずに、dir を作る場所(実在する一番近い親フォルダ)で確かめる。
[[nodiscard]] bool can_write_to(const std::filesystem::path& dir);

// 記録を始める時の保存先を決める。wanted に書き込めれば wanted、書き込めない時は spare。
// フォルダが無い時は作る。どちらにも書き込めない時は wanted のまま返す(失敗した事は、後で開く時に分かる)。
[[nodiscard]] std::filesystem::path choose_save_dir(const std::filesystem::path& wanted, const std::filesystem::path& spare);

// OneDrive などと同期されるフォルダの中か(dir がまだ無い時は、dir を作る場所で調べる)。
[[nodiscard]] bool is_cloud_synced(const std::filesystem::path& dir);

} // namespace stuttometer

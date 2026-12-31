// テストを動かすだけの exe。テストの中身は DLL に入っていて、この exe が読み込んで動かす。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)
//
// アプリの共通の部分を直しても、新しくなるのは DLL だけで、この exe は変わらない。
// ウイルス対策ソフトには、中身が新しい exe が動くたびに検査する物があるので、直すたびに新しくなる exe を減らすため。
//
// 使い方: test_host <テストの DLL> [テストに渡す引数…]
// テストが失敗した時と、異常終了した時の終わり方は、テストが1つの exe だった時と同じになる(test_entry.cpp)。

#include <windows.h>
#include <werapi.h>

#include <cstdio>

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) {
        std::fputs("usage: test_host <test dll> [arguments]\n", stderr);
        return 2;
    }
    // 異常終了した時に、Windows がエラー報告用の写しを作らないようにする。写しが残ると DLL が使用中のままになり、組み立て直せない
    WerSetFlags(WER_FAULT_REPORTING_DISABLE_SNAPSHOT_CRASH);
    const HMODULE dll = LoadLibraryW(argv[1]);
    if (!dll) {
        std::fprintf(stderr, "[TEST HOST] The test DLL could not be loaded (error %lu)\n", GetLastError());
        return 3;
    }
    const auto run_test = reinterpret_cast<void (*)(int, wchar_t**)>(GetProcAddress(dll, "run_test"));
    if (!run_test) {
        std::fputs("[TEST HOST] The DLL has no run_test function\n", stderr);
        return 4;
    }
    run_test(argc - 1, argv + 1); // 中で exit を呼ぶので、ここには戻らない
    return 5;
}

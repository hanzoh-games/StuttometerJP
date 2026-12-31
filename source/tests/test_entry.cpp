// テストの main を、test_host から呼べる形で DLL の外に出す。テストのファイルは、書き換えずにそのまま使う。
// (Stuttometer（勝手に！）日本語版 で追加した部分。元の Stuttometer には無い)
//
// 呼び方と終わり方は、exe が始まる時と終わる時の処理(C のランタイム)と同じにする。
// main を呼び、返ってきた値で exit を呼ぶ。片付けの処理と、溜まっている出力は、exit がこの DLL の中で終わらせる。

#include <windows.h>

#include <cstdlib>
#include <string>
#include <vector>

#ifdef STUTTO_TEST_WMAIN
extern "C" int wmain(int argc, wchar_t** argv);
#else
extern "C" int main(int argc, char** argv);
#endif

extern "C" __declspec(dllexport) void run_test(int argc, wchar_t** argv) {
    _set_error_mode(_OUT_TO_STDERR); // 異常終了の知らせを、小さな画面にしない(DLL では、何もしないと画面になる)
#ifdef STUTTO_TEST_WMAIN
    std::exit(wmain(argc, argv));
#else
    std::vector<std::string> text(static_cast<size_t>(argc));
    std::vector<char*> args;
    for (int i = 0; i < argc; ++i) {
        const int size = WideCharToMultiByte(CP_ACP, 0, argv[i], -1, nullptr, 0, nullptr, nullptr);
        text[i].resize(static_cast<size_t>(size));
        WideCharToMultiByte(CP_ACP, 0, argv[i], -1, text[i].data(), size, nullptr, nullptr);
        args.push_back(text[i].data());
    }
    args.push_back(nullptr);
    std::exit(main(argc, args.data()));
#endif
}

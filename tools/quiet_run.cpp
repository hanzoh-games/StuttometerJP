// Runs a program on a separate, invisible desktop so that no window can take the
// focus away from what the user is doing. Output goes to a file.
//   quiet_run.exe <output file> <timeout seconds> <program> [arguments...]
#include <windows.h>
#include <cstdio>
#include <string>

static std::wstring quote(const std::wstring& a) {
    if (!a.empty() && a.find_first_of(L" \t\"") == std::wstring::npos) return a;
    std::wstring r = L"\"";
    size_t bs = 0;
    for (wchar_t c : a) {
        if (c == L'\\') { ++bs; continue; }
        if (c == L'"') { r.append(bs * 2 + 1, L'\\'); r += L'"'; bs = 0; continue; }
        r.append(bs, L'\\'); bs = 0; r += c;
    }
    r.append(bs * 2, L'\\');
    return r + L"\"";
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 4) { fwprintf(stderr, L"usage: quiet_run <output> <timeout> <program> [args]\n"); return 2; }
    SECURITY_ATTRIBUTES sa{ sizeof(sa), nullptr, TRUE };
    HANDLE out = CreateFileW(argv[1], GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) { fwprintf(stderr, L"cannot open output\n"); return 2; }
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);

    std::wstring desk = L"stutto_quiet_" + std::to_wstring(GetCurrentProcessId());
    HDESK hd = CreateDesktopW(desk.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    if (!hd) { fwprintf(stderr, L"cannot create desktop %lu\n", GetLastError()); return 2; }
    std::wstring full = L"WinSta0\\" + desk;

    std::wstring cmd;
    for (int i = 3; i < argc; ++i) { if (i > 3) cmd += L' '; cmd += quote(argv[i]); }

    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof(li));

    STARTUPINFOW si{}; si.cb = sizeof(si);
    si.lpDesktop = full.data();
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul; si.hStdOutput = out; si.hStdError = out;
    PROCESS_INFORMATION pi{};
    HWND fg0 = GetForegroundWindow();
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        fwprintf(stderr, L"cannot start: error %lu\n", GetLastError());
        return 2;
    }
    AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    DWORD ms = static_cast<DWORD>(_wtoi(argv[2])) * 1000;
    DWORD code = 0;
    if (WaitForSingleObject(pi.hProcess, ms) == WAIT_TIMEOUT) {
        TerminateJobObject(job, 124);
        WaitForSingleObject(pi.hProcess, 5000);
        code = 124;
        wprintf(L"TIMEOUT\n");
    } else {
        GetExitCodeProcess(pi.hProcess, &code);
    }
    wprintf(L"exit=%lu foreground_unchanged=%d\n", code, fg0 == GetForegroundWindow() ? 1 : 0);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess); CloseHandle(job); CloseHandle(out); CloseHandle(nul);
    CloseDesktop(hd);
    return static_cast<int>(code);
}

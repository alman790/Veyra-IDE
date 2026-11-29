#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

static std::wstring quote(const std::wstring& text) {
    std::wstring result = L"\"";
    size_t slashes = 0;
    for (wchar_t c : text) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        result.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        result += c;
        slashes = 0;
    }
    result.append(slashes * 2, L'\\');
    return result + L'"';
}

int wmain(int argc, wchar_t** argv) {
    try {
        std::vector<wchar_t> executable(32768);
        const DWORD length =
            GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
        if (!length || length >= executable.size())
            return 2;
        const auto root =
            std::filesystem::path(std::wstring(executable.data(), length)).parent_path().parent_path();
        std::wifstream versions(root / L"releases" / L"start_erl.data");
        std::wstring erts, version;
        versions >> erts >> version;
        if (erts.empty() || version.empty())
            return 2;
        if (argc == 2 && std::wstring(argv[1]) == L"version") {
            std::wcout << L"beamcore " << version << L'\n';
            return 0;
        }
        if (argc != 3 || std::wstring(argv[1]) != L"eval")
            return 2;
        const auto release = root / L"releases" / version;
        const auto runtime = root / (L"erts-" + erts) / L"bin";
        SetEnvironmentVariableW(L"RELEASE_ROOT", root.c_str());
        SetEnvironmentVariableW(L"RELEASE_VSN", version.c_str());
        SetEnvironmentVariableW(L"RELEASE_NAME", L"beamcore");
        SetEnvironmentVariableW(L"RELEASE_COMMAND", L"eval");
        SetEnvironmentVariableW(L"RELEASE_SYS_CONFIG", (release / L"sys").c_str());
        SetEnvironmentVariableW(L"ROOTDIR", root.c_str());
        SetEnvironmentVariableW(L"BINDIR", runtime.c_str());
        SetEnvironmentVariableW(L"EMU", L"beam");
        const DWORD pathSize = GetEnvironmentVariableW(L"PATH", nullptr, 0);
        std::vector<wchar_t> searchPath(pathSize + 1, 0);
        if (pathSize)
            GetEnvironmentVariableW(L"PATH", searchPath.data(), static_cast<DWORD>(searchPath.size()));
        const auto bundledPath =
            runtime.wstring() + L';' + root.parent_path().wstring() + L';' + searchPath.data();
        SetEnvironmentVariableW(L"PATH", bundledPath.c_str());
        const auto program = runtime / L"erl.exe";

        const std::vector<std::wstring> arguments{L"-noshell",
                                                  L"-boot",
                                                  (release / L"start_clean").wstring(),
                                                  L"-boot_var",
                                                  L"RELEASE_LIB",
                                                  (root / L"lib").wstring(),
                                                  L"-config",
                                                  (release / L"sys").wstring(),
                                                  L"-args_file",
                                                  (release / L"vm.args").wstring(),
                                                  L"-s",
                                                  L"elixir",
                                                  L"start_cli",
                                                  L"-extra",
                                                  L"--eval",
                                                  argv[2]};
        std::wstring command = quote(program.wstring());
        for (const auto& argument : arguments)
            command += L' ' + quote(argument);
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        if (!CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr,
                            &startup, &process))
            return 3;
        CloseHandle(process.hThread);
        WaitForSingleObject(process.hProcess, INFINITE);
        DWORD code = 0;
        GetExitCodeProcess(process.hProcess, &code);
        CloseHandle(process.hProcess);
        return static_cast<int>(code);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 2;
    }
}

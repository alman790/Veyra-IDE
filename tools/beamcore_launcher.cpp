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

static HANDLE inheritStream(DWORD stream) {
    HANDLE original = GetStdHandle(stream);
    HANDLE console = INVALID_HANDLE_VALUE;
    if (!original || original == INVALID_HANDLE_VALUE) {
        console =
            CreateFileW(stream == STD_INPUT_HANDLE ? L"CONIN$" : L"CONOUT$", GENERIC_READ | GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        original = console;
    }
    HANDLE inherited = nullptr;
    if (original && original != INVALID_HANDLE_VALUE)
        DuplicateHandle(GetCurrentProcess(), original, GetCurrentProcess(), &inherited, 0, TRUE,
                        DUPLICATE_SAME_ACCESS);
    if (console != INVALID_HANDLE_VALUE)
        CloseHandle(console);
    return inherited;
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
        versions.close();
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

        const bool terminal = GetEnvironmentVariableW(L"VEYRA_AGENT_TERMINAL", nullptr, 0) > 0;
        const std::vector<std::wstring> arguments{terminal ? L"-noinput" : L"-noshell",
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
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = inheritStream(STD_INPUT_HANDLE);
        startup.hStdOutput = inheritStream(STD_OUTPUT_HANDLE);
        startup.hStdError = inheritStream(STD_ERROR_HANDLE);
        PROCESS_INFORMATION process{};
        const DWORD flags = GetConsoleWindow() ? 0 : CREATE_NO_WINDOW;
        const bool created = CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, TRUE, flags,
                                            nullptr, nullptr, &startup, &process);
        const auto error = GetLastError();
        for (const auto handle : {startup.hStdInput, startup.hStdOutput, startup.hStdError})
            if (handle)
                CloseHandle(handle);
        if (!created) {
            std::cerr << "Could not start bundled Erlang runtime (" << error << ").\n";
            return 3;
        }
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

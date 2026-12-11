// ncguard-unpacker as a rundll32 module: rebuild the image in this process's memory and start the
// process from it, without writing the image to disk.
//
//   rundll32 ncguard-unpacker.dll,RunDllLaunch "<packed.exe>" [game arguments...]
//     The carrier process is created suspended, its image is replaced by the rebuilt one, and it
//     is resumed: the running process is the unpacked one.
//
//   rundll32 ncguard-unpacker.dll,RunDllUnpack "<packed.exe>" ["<outdir>"]
//     Writes the rebuilt PE instead of running it (diagnostic path).
//
// rundll32 resolves the literal name as an ANSI entry point and only falls back to the "...W"
// export with a wide command line when the plain name is missing, which is why the invocations
// above carry no suffix: non-ASCII paths survive. The W exports accept either encoding.
//
// The game's manifest requires administrator, so when this module is loaded into an ordinary user
// process it re-runs the same invocation through UAC before touching the carrier.

#include "runpe.h"
#include "unpacker.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {
    namespace fs = std::filesystem;

    HMODULE g_self = nullptr;

    fs::path module_path()
    {
        wchar_t buffer[MAX_PATH]{};
        const DWORD len = GetModuleFileNameW(g_self, buffer, MAX_PATH);
        return fs::path(std::wstring{ buffer, len });
    }

    fs::path module_dir()
    {
        return module_path().parent_path();
    }

    void write_log(const fs::path& dir, const ncg::Result& result, const wchar_t* name)
    {
        std::error_code ec;
        fs::create_directories(dir, ec);

        std::ofstream log(dir / name, std::ios::binary | std::ios::trunc);
        if (!log)
            return;

        log << (result.code == 0 ? "ok" : "failed") << '\n' << result.log;
    }

    // rundll32 hands an exported function the remainder of its command line, not an argv.
    std::vector<std::wstring> split_args(const wchar_t* cmd_line)
    {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(cmd_line ? cmd_line : L"", &argc);

        std::vector<std::wstring> args;
        if (!argv)
            return args;

        for (int i = 0; i < argc; ++i)
            args.emplace_back(argv[i]);

        LocalFree(argv);
        return args;
    }

    std::wstring from_ansi(const char* text)
    {
        std::wstring wide;
        if (!text)
            return wide;

        const int len = MultiByteToWideChar(CP_ACP, 0, text, -1, nullptr, 0);
        if (len <= 0)
            return wide;

        wide.resize(static_cast<std::size_t>(len));
        MultiByteToWideChar(CP_ACP, 0, text, -1, wide.data(), len);
        wide.resize(static_cast<std::size_t>(len) - 1);
        return wide;
    }

    // How long the launcher stays alive after resuming the child. The diagnostics log that reported
    // the child's fate is gone, so the default is to return at once; raise this when a longer-lived
    // parent process is wanted.
    constexpr int kLaunchWaitMs = 0;

    std::wstring quote(const std::wstring& value)
    {
        return L"\"" + value + L"\"";
    }

    bool is_elevated()
    {
        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
            return false;

        TOKEN_ELEVATION elevation{};
        DWORD size = sizeof(elevation);
        const bool ok = GetTokenInformation(token, TokenElevation, &elevation, size, &size) != 0;
        CloseHandle(token);
        return ok && elevation.TokenIsElevated != 0;
    }

    // Re-running the same invocation through rundll32 keeps the command line intact.
    bool relaunch_elevated(const std::vector<std::wstring>& args)
    {
        std::wstring parameters = quote(module_path().wstring()) + L",RunDllLaunch";
        for (const auto& arg : args)
            parameters += L" " + quote(arg);

        wchar_t windows[MAX_PATH]{};
        GetWindowsDirectoryW(windows, MAX_PATH);

        const std::wstring runner = std::wstring(windows) + L"\\System32\\rundll32.exe";

        SHELLEXECUTEINFOW info{};
        info.cbSize = sizeof(info);
        info.fMask = SEE_MASK_NOASYNC;
        info.lpVerb = L"runas";
        info.lpFile = runner.c_str();
        info.lpParameters = parameters.c_str();
        info.nShow = SW_SHOWNORMAL;

        return ShellExecuteExW(&info) != FALSE;
    }

    // Shared by the rundll32 entries.
    ncg::Result launch_target(const fs::path& target, std::vector<std::wstring> args, int wait_ms)
    {
        auto rebuilt = ncg::rebuild(target);

        ncg::Result result;
        result.code = rebuilt.code;
        result.log = std::move(rebuilt.log);

        if (result.code == 0) {
            ncg::LaunchOptions options;
            options.host = target;
            options.args = std::move(args);
            options.wait_ms = wait_ms;

            result.code = ncg::launch(options, rebuilt.pe, result.log);
        }

        return result;
    }

    using Entry = void (*)(const std::vector<std::wstring>&);

    void invoke(Entry entry, const wchar_t* cmd_line)
    {
        // Byte 1 of a wide buffer holding ASCII is 0; of an ANSI buffer it is the next character.
        const char* raw = reinterpret_cast<const char*>(cmd_line);
        const bool wide = !cmd_line || raw[0] == 0 || raw[1] == 0;

        if (wide) {
            entry(split_args(cmd_line));
            return;
        }

        entry(split_args(from_ansi(raw).c_str()));
    }

    void entry_unpack(const std::vector<std::wstring>& args)
    {
        if (args.empty()) {
            ncg::Result usage;
            usage.code = 2;
            usage.log = "Usage: rundll32 ncguard-unpacker.dll,RunDllUnpack \"<packed.exe>\" [outdir]\n";
            write_log(module_dir(), usage, L"ncguard-unpack.log");
            return;
        }

        const fs::path packed = args[0];
        const fs::path outdir = args.size() > 1 ? fs::path(args[1]) : packed.parent_path();

        // A throw here would otherwise unwind into rundll32.
        try {
            write_log(outdir, ncg::unpack(packed, outdir), L"ncguard-unpack.log");
        } catch (const std::exception& e) {
            ncg::Result failure;
            failure.code = 1;
            failure.log = std::string("unexpected exception: ") + e.what() + "\n";
            write_log(outdir, failure, L"ncguard-unpack.log");
        }
    }

    void entry_launch(const std::vector<std::wstring>& args)
    {
        if (args.empty())
            return;

        const fs::path packed = args.front();

        // Deliberately no log file: a launch leaves nothing behind next to the game. Failures go to
        // the debugger only. The exception guard keeps a throw from unwinding into rundll32.
        try {
            const std::vector<std::wstring> child_args(args.begin() + 1, args.end());

            if (!is_elevated()) {
                if (!relaunch_elevated(args))
                    OutputDebugStringA(("ncguard-unpacker: elevation failed (GetLastError=" + std::to_string(GetLastError()) + ")\n").c_str());
                return;
            }

            launch_target(packed, child_args, kLaunchWaitMs);
        } catch (const std::exception& e) {
            OutputDebugStringA(("ncguard-unpacker: " + std::string(e.what()) + "\n").c_str());
        }
    }
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = module;
        DisableThreadLibraryCalls(module);
    }

    return TRUE;
}

extern "C" __declspec(dllexport) void CALLBACK RunDllUnpackW(HWND, HINSTANCE, LPWSTR cmd_line, int)
{
    invoke(entry_unpack, cmd_line);
}

extern "C" __declspec(dllexport) void CALLBACK RunDllUnpackA(HWND, HINSTANCE, LPSTR cmd_line, int)
{
    entry_unpack(split_args(from_ansi(cmd_line).c_str()));
}

extern "C" __declspec(dllexport) void CALLBACK RunDllLaunchW(HWND, HINSTANCE, LPWSTR cmd_line, int)
{
    invoke(entry_launch, cmd_line);
}

extern "C" __declspec(dllexport) void CALLBACK RunDllLaunchA(HWND, HINSTANCE, LPSTR cmd_line, int)
{
    entry_launch(split_args(from_ansi(cmd_line).c_str()));
}

#include "runpe.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winternl.h>

#include <string>

namespace ncg {
    namespace {
        using pNtUnmapViewOfSection = NTSTATUS(NTAPI*)(HANDLE, PVOID);
        using pNtQueryInformationProcess = NTSTATUS(NTAPI*)(HANDLE, PROCESSINFOCLASS, PVOID, ULONG, PULONG);

        std::string win32_error(const char* what)
        {
            return std::string(what) + " failed (GetLastError=" + std::to_string(GetLastError()) + ")";
        }

        // Field offsets differ between the documented (partial) winternl.h structs and reality.
        constexpr std::size_t kPebImageBase = 0x10;
        constexpr std::size_t kPebLdr = 0x18;
        constexpr std::size_t kLdrInLoadOrder = 0x10;
        constexpr std::size_t kEntryDllBase = 0x30;
        constexpr std::size_t kEntryEntryPoint = 0x38;
        constexpr std::size_t kEntrySizeOfImage = 0x40;
    }

    int launch(const LaunchOptions& options, const Bytes& image, std::string& log)
    {
        if (image.size() < sizeof(IMAGE_DOS_HEADER)) {
            log += "image is too small to be a PE\n";
            return 1;
        }

        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image.data());
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
            log += "image has no MZ header\n";
            return 1;
        }

        if (static_cast<std::size_t>(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS64) > image.size()) {
            log += "image has a truncated NT header\n";
            return 1;
        }

        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(image.data() + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64) {
            log += "image is not an AMD64 PE\n";
            return 1;
        }

        if (!(nt->FileHeader.Characteristics & IMAGE_FILE_EXECUTABLE_IMAGE)) {
            log += "image is not an executable\n";
            return 1;
        }

        const auto& opt = nt->OptionalHeader;
        const auto* sections = IMAGE_FIRST_SECTION(nt);

        // The child is created from the carrier, so its command line and PEB carry the game's identity.
        std::wstring cmd = L"\"" + options.host.wstring() + L"\"";
        for (const auto& arg : options.args)
            cmd += L" \"" + arg + L"\"";

        std::vector<wchar_t> cmd_line(cmd.begin(), cmd.end());
        cmd_line.push_back(0);

        const fs::path workdir = options.working_dir.empty() ? options.host.parent_path() : options.working_dir;

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};

        // Inherited by the child: a crash reports through the exit code instead of a WER dialog.
        SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);

        if (!CreateProcessW(options.host.c_str(), cmd_line.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr,
                            workdir.empty() ? nullptr : workdir.c_str(), &si, &pi)) {
            log += win32_error("CreateProcessW") + "\n";
            return 1;
        }

        auto cleanup = [&pi] {
            if (pi.hThread)
                CloseHandle(pi.hThread);
            if (pi.hProcess)
                CloseHandle(pi.hProcess);
        };

        const auto ntdll = GetModuleHandleW(L"ntdll.dll");
        const auto unmap = reinterpret_cast<pNtUnmapViewOfSection>(GetProcAddress(ntdll, "NtUnmapViewOfSection"));
        const auto query = reinterpret_cast<pNtQueryInformationProcess>(GetProcAddress(ntdll, "NtQueryInformationProcess"));

        if (!unmap || !query) {
            TerminateProcess(pi.hProcess, 1);
            cleanup();
            log += "ntdll does not export the process helpers\n";
            return 1;
        }

        PROCESS_BASIC_INFORMATION pbi{};
        if (query(pi.hProcess, ProcessBasicInformation, &pbi, sizeof(pbi), nullptr) < 0) {
            TerminateProcess(pi.hProcess, 1);
            cleanup();
            log += "NtQueryInformationProcess failed\n";
            return 1;
        }

        PVOID peb = pbi.PebBaseAddress;
        PVOID host_base = nullptr;
        if (!ReadProcessMemory(pi.hProcess, static_cast<char*>(peb) + kPebImageBase, &host_base, sizeof(host_base), nullptr)) {
            TerminateProcess(pi.hProcess, 1);
            cleanup();
            log += win32_error("ReadProcessMemory(ImageBaseAddress)") + "\n";
            return 1;
        }

        // Replace the carrier image with the rebuilt one at the same base, so the loader's module
        // entry and the PEB stay consistent.
        if (unmap(pi.hProcess, host_base) < 0) {
            TerminateProcess(pi.hProcess, 1);
            cleanup();
            log += "NtUnmapViewOfSection failed\n";
            return 1;
        }

        // Preferred base first: in the freshly created process that range is still free, so the image
        // needs no relocation and there is no size limit to work around. Then the carrier's slot, then
        // anywhere.
        void* base = VirtualAllocEx(pi.hProcess, reinterpret_cast<void*>(opt.ImageBase), opt.SizeOfImage,
                                    MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);

        if (!base)
            base = VirtualAllocEx(pi.hProcess, host_base, opt.SizeOfImage, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);

        if (!base)
            base = VirtualAllocEx(pi.hProcess, nullptr, opt.SizeOfImage, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);

        if (base && base != host_base) {
            // The loader's idea of the main module has to follow the image.
            WriteProcessMemory(pi.hProcess, static_cast<char*>(peb) + kPebImageBase, &base, sizeof(base), nullptr);
        }

        if (!base) {
            TerminateProcess(pi.hProcess, 1);
            cleanup();
            log += win32_error("VirtualAllocEx") + "\n";
            return 1;
        }

        auto fail = [&](const char* what) {
            TerminateProcess(pi.hProcess, 1);
            cleanup();
            log += std::string(what) + "\n";
            return 1;
        };

        if (opt.SizeOfHeaders > image.size())
            return fail("the image headers extend past the end of the file");

        if (!WriteProcessMemory(pi.hProcess, base, image.data(), opt.SizeOfHeaders, nullptr))
            return fail("writing the image headers failed");

        for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
            const auto& s = sections[i];
            if (!s.SizeOfRawData)
                continue;

            if (static_cast<std::size_t>(s.PointerToRawData) + s.SizeOfRawData > image.size())
                return fail("a section extends past the end of the file");

            if (!WriteProcessMemory(pi.hProcess, static_cast<char*>(base) + s.VirtualAddress, image.data() + s.PointerToRawData,
                                    s.SizeOfRawData, nullptr))
                return fail("writing a section failed");
        }

        // The kernel relocated the carrier when it was mapped; the rebuilt image needs the same,
        // relative to wherever it landed. Doing it on one copy of the image costs two cross-process
        // calls in total instead of one per relocation entry.
        const auto delta = static_cast<std::int64_t>(reinterpret_cast<std::uintptr_t>(base) - opt.ImageBase);
        if (delta != 0) {
            const auto& reloc = opt.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];

            if (!reloc.Size) {
                log += "image needs rebasing but has no relocations; it will almost certainly crash\n";
            } else if (static_cast<std::size_t>(reloc.VirtualAddress) + reloc.Size > image.size()) {
                return fail("the relocation directory extends past the end of the file");
            } else {
                Bytes mapped(opt.SizeOfImage);

                if (!ReadProcessMemory(pi.hProcess, base, mapped.data(), mapped.size(), nullptr))
                    return fail("reading the mapped image back failed");

                std::size_t done = 0;
                auto* block = reinterpret_cast<const IMAGE_BASE_RELOCATION*>(mapped.data() + reloc.VirtualAddress);

                while (done < reloc.Size && block->SizeOfBlock >= sizeof(IMAGE_BASE_RELOCATION) &&
                       reloc.VirtualAddress + done + block->SizeOfBlock <= mapped.size()) {
                    const auto count = (block->SizeOfBlock - sizeof(IMAGE_BASE_RELOCATION)) / sizeof(WORD);
                    const auto* entries = reinterpret_cast<const WORD*>(block + 1);

                    for (std::size_t e = 0; e < count; ++e) {
                        const WORD type = entries[e] >> 12;
                        const WORD offset = entries[e] & 0xFFF;

                        if (type != IMAGE_REL_BASED_DIR64)
                            continue;

                        const std::size_t target = block->VirtualAddress + offset;

                        if (target + sizeof(ULONGLONG) > mapped.size())
                            return fail("a relocation entry points outside the image");

                        auto* value = reinterpret_cast<ULONGLONG*>(mapped.data() + target);
                        *value += static_cast<ULONGLONG>(delta);
                    }

                    done += block->SizeOfBlock;
                    block = reinterpret_cast<const IMAGE_BASE_RELOCATION*>(reinterpret_cast<const char*>(block) + block->SizeOfBlock);
                }

                if (!WriteProcessMemory(pi.hProcess, base, mapped.data(), mapped.size(), nullptr))
                    return fail("writing the relocated image failed");
            }
        }

        // Code was written from another process; make sure the CPU executes what is now there.
        FlushInstructionCache(pi.hProcess, base, opt.SizeOfImage);

        // Keep the loader's description of the main module in step with the new image.
        PVOID ldr = nullptr;
        ReadProcessMemory(pi.hProcess, static_cast<char*>(peb) + kPebLdr, &ldr, sizeof(ldr), nullptr);

        PVOID first = nullptr;
        if (ldr)
            ReadProcessMemory(pi.hProcess, static_cast<char*>(ldr) + kLdrInLoadOrder, &first, sizeof(first), nullptr);

        if (first) {
            const ULONG size_of_image = opt.SizeOfImage;
            PVOID entry = static_cast<char*>(base) + opt.AddressOfEntryPoint;
            PVOID mapped = base;

            WriteProcessMemory(pi.hProcess, static_cast<char*>(first) + kEntryDllBase, &mapped, sizeof(mapped), nullptr);
            WriteProcessMemory(pi.hProcess, static_cast<char*>(first) + kEntryEntryPoint, &entry, sizeof(entry), nullptr);
            WriteProcessMemory(pi.hProcess, static_cast<char*>(first) + kEntrySizeOfImage, &size_of_image, sizeof(size_of_image),
                               nullptr);
        }

        // On x64 the start routine reaches RtlUserThreadStart in RCX; the loader runs first and sets
        // the process up from the image now mapped at the base.
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_FULL;

        if (!GetThreadContext(pi.hThread, &ctx)) {
            TerminateProcess(pi.hProcess, 1);
            cleanup();
            log += win32_error("GetThreadContext") + "\n";
            return 1;
        }

        ctx.Rcx = reinterpret_cast<DWORD64>(static_cast<char*>(base) + opt.AddressOfEntryPoint);

        if (!SetThreadContext(pi.hThread, &ctx)) {
            TerminateProcess(pi.hProcess, 1);
            cleanup();
            log += win32_error("SetThreadContext") + "\n";
            return 1;
        }

        if (ResumeThread(pi.hThread) == static_cast<DWORD>(-1)) {
            TerminateProcess(pi.hProcess, 1);
            cleanup();
            log += win32_error("ResumeThread") + "\n";
            return 1;
        }

        log += "child " + std::to_string(pi.dwProcessId) + " running the rebuilt image at 0x" + hex(reinterpret_cast<U64>(base)) +
               ", entry 0x" + hex(reinterpret_cast<U64>(base) + opt.AddressOfEntryPoint) + "\n";

        // Diagnostics: stay around and record how the child ended.
        if (options.wait_ms > 0) {
            const DWORD state = WaitForSingleObject(pi.hProcess, static_cast<DWORD>(options.wait_ms));

            if (state == WAIT_TIMEOUT) {
                log += "child still running after " + std::to_string(options.wait_ms) + " ms\n";
            } else {
                DWORD code = 0;
                GetExitCodeProcess(pi.hProcess, &code);
                log += "child exited with 0x" + hex(code) + "\n";
            }
        }

        cleanup();
        return 0;
    }
}

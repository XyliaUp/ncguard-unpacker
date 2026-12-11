// Console entry point: ncguard-unpacker <packed.exe> [outdir]
//
// The same reconstruction is available in memory through ncguard-unpacker.dll (RunDllLaunch).

#include "unpacker.h"

#include <iostream>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <conio.h>

int main(int argc, char** argv)
{
    int rc;

    if (argc < 2 || argc > 3) {
        std::cout << "Usage: ncguard-unpacker <packed.exe> [outdir]\n"
                     "Default outdir: directory containing the unpacker executable.\n"
                     "The generation (legacy XOR/LZSS, ChaCha20/raw-DEFLATE g38 or 2026-12) is detected automatically.\n";
        rc = 2;
    } else {
        const ncg::fs::path packed = ncg::fs::absolute(argv[1]);
        const ncg::fs::path outdir = argc > 2 ? ncg::fs::absolute(argv[2]) : ncg::fs::absolute(argv[0]).parent_path();

        rc = ncg::unpack_streaming(packed, outdir);
    }

    // Launched from Explorer the console closes with the process; give the user a chance to read
    // the output. Started from an existing console there is nothing to wait for.
    if (rc != 0) {
        DWORD pids[2];
        if (GetConsoleProcessList(pids, 2) <= 1) {
            std::cerr << (rc == 2 ? "\nPress any key to close..." : "\nUnpacking failed. Press any key to close...");
            (void)_getch();
        }
    }

    return rc;
}

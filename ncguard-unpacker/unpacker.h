#pragma once

// Public entry point of the unpacker. The host may be a plugin inside the game, a rundll32
// invocation, or the standalone console tool; all of them go through ncg::unpack().
//
// Only the packed file is read. Nothing from it is executed, and the rebuilt PE is the only
// file written.

#include "common.h"

#include <filesystem>
#include <string>

namespace ncg {
    struct Result {
        int code{ 1 };                 // 0 = success
        std::filesystem::path output;  // rebuilt PE, empty on failure
        std::string log;               // everything the run printed
    };

    // Unpacks `packed` and writes <stem>_<version>.exe (or <stem>_unpacked.exe) into `outdir`,
    // which is created when missing. Exceptions are reported through Result::code/log.
    Result unpack(const std::filesystem::path& packed, const std::filesystem::path& outdir);

    // Same, but the progress goes straight to std::cout / std::cerr instead of being captured.
    // Returns 0 on success.
    int unpack_streaming(const std::filesystem::path& packed, const std::filesystem::path& outdir);

    struct Rebuilt {
        int code{ 1 };      // 0 = success
        Bytes pe;           // file-aligned image, ready to be mapped by launch()
        std::string version;
        std::string log;
    };

    // Same reconstruction as unpack(), but the image stays in memory.
    Rebuilt rebuild(const std::filesystem::path& packed);
}

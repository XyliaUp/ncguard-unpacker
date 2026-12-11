#pragma once

// Launches a rebuilt PE image as a process without writing it to disk.
//
// The process is created from the packed carrier (so it gets that name, command line and working
// directory), its original image is unmapped, the rebuilt image is mapped at the same base, and
// the process is resumed. The OS loader then initialises the process from the *new* headers, which
// is what resolves imports and runs TLS callbacks; the entry point is handed to RtlUserThreadStart
// through RCX.

#include "common.h"

#include <string>
#include <vector>

namespace ncg {
    struct LaunchOptions {
        fs::path host;                   // packed carrier: process identity, command line, image base
        std::vector<std::wstring> args;  // arguments passed to the child
        fs::path working_dir;            // empty: the host's folder
        int wait_ms{ 0 };                // > 0: stay around and record how the child ended (diagnostics)
    };

    // Returns 0 once the child is running. Diagnostics, including the failure reason, go to `log`.
    int launch(const LaunchOptions& options, const Bytes& image, std::string& log);
}

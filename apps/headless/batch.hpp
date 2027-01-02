#pragma once

#include <string>
#include <vector>

namespace kj {
class DeviceCatalog;
}

// Runs one versioned batch description: validates all of it, runs independent asset scripts and exports
// with bounded parallelism, and writes the manifest atomically. Returns the process exit status.
int batch_command(const std::vector<std::string>& args, const kj::DeviceCatalog& devices);

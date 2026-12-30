#pragma once

#include <kj/project.hpp>

#include <memory>

namespace kj {

// VARIANT-004 (ADR-131): one version of a song, ready to render beside others.
struct ExportVersion {
    std::uint64_t id{}; // Of the variant. Zero is Original.
    std::string name;
    std::shared_ptr<const Project> project;
};

} // namespace kj

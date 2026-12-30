#pragma once

#include <kj/script_project.hpp>

#include <cstdint>
#include <deque>
#include <memory>
#include <stop_token>

namespace kj {
struct ReferenceSignal;
}

// SCRIPT-001 S6 (ADR-132): a script hears its own candidate. Everything runs on the thread of the run.
namespace kj::script {

// The music as a render hears it.
using HeardProject = std::function<std::shared_ptr<const Project>()>;

class Listener {
public:
    Listener(const DeviceCatalog&, const Hooks&, Report&);
    ~Listener();
    Listener(const Listener&) = delete;
    Listener& operator=(const Listener&) = delete;

    List render(const HeardProject&, const Record& fields, const std::stop_token&);
    List analyze(const HeardProject&, const Record& fields, const std::stop_token&);
    List analyze_tracks(const HeardProject&, const Record& fields, const std::stop_token&);

private:
    struct Kept {
        std::int64_t id{};
        std::shared_ptr<const Project> project;
        std::unique_ptr<const ReferenceSignal> signal;
        std::uint64_t bytes{};
    };
    void admit(Listening) const;
    void count(); // Refuses a render above the limit of a run.
    const Kept& kept(std::int64_t id, const char* field) const;

    const DeviceCatalog& devices_;
    const Hooks& hooks_;
    Report& report_;
    std::deque<Kept> kept_; // The oldest first.
    std::int64_t last_{};
};

} // namespace kj::script

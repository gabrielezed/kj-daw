#pragma once

#include <kj/foundation.hpp>

#include <chrono>
#include <exception>
#include <functional>
#include <future>
#include <utility>

namespace kj::ui {

// ADR-080: one import or export of a preset file at a time. A hosted device can take seconds to answer, so it answers on
// a worker thread. The message thread polls and finishes the work.
class PresetWork {
public:
    bool busy() const noexcept { return task.valid(); }

    // `finish` runs on the message thread. It gets the error of `work`, or null.
    void start(std::function<void()> work, std::function<void(std::exception_ptr)> finish) {
        if (busy()) throw Error(ErrorCode::conflict, "Another preset file is being read or written. Wait for it to finish, then try again.");
        task = std::async(std::launch::async, std::move(work));
        finished = std::move(finish);
    }

    void poll() {
        if (!busy() || task.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        auto done = std::exchange(finished, {});
        std::exception_ptr error;
        try { task.get(); } catch (...) { error = std::current_exception(); }
        done(error);
    }

private:
    std::function<void(std::exception_ptr)> finished;
    std::future<void> task; // Destroyed first, which waits for the worker.
};

} // namespace kj::ui

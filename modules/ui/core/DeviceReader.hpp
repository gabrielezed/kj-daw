#pragma once

#include <kj/devices.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <exception>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace kj::ui {

// ADR-078: asks hosted devices what their values mean, on one worker thread. The caller polls: a null answer means that
// the device is still working. Answers belong to an exact device state, so an edit asks again. Failures are thrown once
// and then forgotten, so a later question starts a new device process.
class DeviceReader {
public:
    static constexpr std::size_t remembered_states = 6, remembered_texts = 256;
    static constexpr std::chrono::seconds idle_limit{20}; // How long an unused device process stays.

    DeviceReader() = default;
    ~DeviceReader() {
        {
            std::scoped_lock guard(lock);
            stopping = true;
        }
        wake.notify_all();
        if (worker.joinable()) worker.join();
    }

    // One caller thread. The answer stays valid until the next call.
    const std::vector<ParameterDisplay>* values(const InstrumentProvider& provider, const DeviceState& state) {
        std::scoped_lock guard(lock);
        auto& entry = find(provider, state);
        if (take(entry, entry.values)) return &shown_values;
        return nullptr;
    }
    const ParameterMatch* match(const InstrumentProvider& provider, const DeviceState& state, std::size_t parameter, std::string_view text) {
        std::scoped_lock guard(lock);
        auto& entry = find(provider, state);
        if (entry.matches.size() >= remembered_texts) std::erase_if(entry.matches, [](const auto& item) { return item.second.done; });
        if (take(entry, entry.matches[{parameter, std::string(text)}])) return &shown_match;
        return nullptr;
    }

private:
    template<class Result> struct Task {
        bool asked{}, done{};
        std::optional<Result> result{};
        std::exception_ptr error{};
    };
    using Text = std::pair<std::size_t, std::string>;
    struct Entry {
        const InstrumentProvider* provider; // Registrations live as long as the catalog, which outlives the reader.
        DeviceState state;
        Task<std::vector<ParameterDisplay>> values{};
        std::map<Text, Task<ParameterMatch>> matches{};

        bool working() const {
            const auto open = [](const auto& task) { return task.asked && !task.done; };
            return open(values) || std::ranges::any_of(matches, [&](const auto& item) { return open(item.second); });
        }
    };

    Entry& find(const InstrumentProvider& provider, const DeviceState& state) {
        const auto found = std::ranges::find_if(entries, [&](const Entry& entry) { return entry.provider == &provider && entry.state == state; });
        if (found != entries.end()) {
            entries.splice(entries.begin(), entries, found);
            return entries.front();
        }
        // The worker holds references to entries that it still works on.
        for (auto item = entries.end(); entries.size() >= remembered_states && item != entries.begin();) {
            --item;
            if (item->working()) continue;
            std::erase(queue, &*item);
            item = entries.erase(item);
        }
        if (entries.size() >= remembered_states) throw Error(ErrorCode::limit, "Too many devices are being read. Try again.");
        entries.push_front({&provider, state});
        return entries.front();
    }

    void show(const std::vector<ParameterDisplay>& result) { shown_values = result; }
    void show(const ParameterMatch& result) { shown_match = result; }

    // Copies a finished answer for the caller, or queues the question.
    template<class Result> bool take(Entry& entry, Task<Result>& task) {
        if (task.done) {
            if (task.error) {
                const auto error = task.error;
                task = {};
                std::rethrow_exception(error);
            }
            show(*task.result);
            return true;
        }
        if (!task.asked) {
            task.asked = true;
            queue.push_back(&entry);
            if (!worker.joinable()) worker = std::thread([this] { run(); });
            wake.notify_all();
        }
        return false;
    }

    // Runs one question without the lock. Entries and tasks that are being worked on keep their addresses.
    template<class Result, class Ask> void answer(std::unique_lock<std::mutex>& guard, Entry& entry, Task<Result>& task, Ask ask) {
        const auto* provider = entry.provider;
        const auto state = entry.state;
        guard.unlock();
        std::optional<Result> result;
        std::exception_ptr error;
        try {
            if (!inspector || inspected != std::pair(provider, state)) {
                inspector.reset();
                inspected = {provider, state};
                inspector = provider->create_inspector(state);
                if (!inspector) throw Error(ErrorCode::missing, "The device cannot be read");
            }
            result = ask(*inspector);
        } catch (const Error& failure) {
            error = std::current_exception();
            if (failure.code != ErrorCode::invalid) inspector.reset();
        } catch (...) {
            error = std::current_exception();
            inspector.reset();
        }
        guard.lock();
        task.result = std::move(result);
        task.error = error;
        task.done = true;
    }

    void run() {
        std::unique_lock guard(lock);
        while (!stopping) {
            if (queue.empty()) {
                if (!inspector) wake.wait(guard, [&] { return stopping || !queue.empty(); });
                else if (!wake.wait_for(guard, idle_limit, [&] { return stopping || !queue.empty(); })) {
                    auto unused = std::move(inspector);
                    guard.unlock();
                    unused.reset();
                    guard.lock();
                }
                continue;
            }
            auto& entry = *queue.front();
            queue.pop_front();
            if (entry.values.asked && !entry.values.done)
                answer(guard, entry, entry.values, [](DeviceInspector& device) { return device.read(); });
            for (;;) {
                const auto open = std::ranges::find_if(entry.matches, [](const auto& item) { return item.second.asked && !item.second.done; });
                if (stopping || open == entry.matches.end()) break;
                const auto text = open->first;
                answer(guard, entry, open->second, [&](DeviceInspector& device) { return device.match(text.first, text.second); });
            }
        }
        guard.unlock();
        inspector.reset();
    }

    std::mutex lock;
    std::condition_variable wake;
    std::list<Entry> entries; // Most recently used first.
    std::deque<Entry*> queue;
    bool stopping{};
    std::vector<ParameterDisplay> shown_values;
    ParameterMatch shown_match;
    // Worker thread only.
    std::unique_ptr<DeviceInspector> inspector;
    std::pair<const InstrumentProvider*, DeviceState> inspected{};
    std::thread worker;
};

} // namespace kj::ui

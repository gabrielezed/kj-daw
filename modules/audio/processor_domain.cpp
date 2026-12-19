#include <kj/processor_domain.hpp>
#include <kj/render.hpp>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace kj {
namespace {
void capture_state(ProcessorRelease& release) noexcept {
    auto receipt = std::move(release.capture);
    try {
        auto state = release.instance->capture();
        validate_device_state(state);
        receipt->state = std::make_shared<const DeviceState>(std::move(state));
    } catch (...) { /* completion without a state reports failure */ }
    receipt->complete.store(true);
}

bool needs_owner(const ProcessorRelease& release) noexcept {
    if (release.capture) return release.affinity.capture;
    if (release.active) return release.affinity.deactivate;
    return release.instance && release.affinity.destroy;
}

void advance(ProcessorRelease& release) noexcept {
    if (release.capture) capture_state(release);
    else if (release.active) {
        release.instance->deactivate();
        release.active = false;
    } else release.instance.reset();
}
}

struct ProcessorDomain::Impl {
    struct Call {
        std::function<void()> operation;
        std::stop_token token;
        std::exception_ptr failure{};
        bool claimed{}, finished{};
    };
    using Clock = std::chrono::steady_clock;
    const std::thread::id owner = std::this_thread::get_id();
    std::mutex mutex;
    std::condition_variable_any changed;
    std::vector<Call*> calls;
    std::vector<ProcessorRelease> local, background;
    std::size_t used{}, high{};
    std::uint64_t longest{}, retirement_us{};
    std::size_t retiring{}, peak_retiring{};
    bool closing{};
    std::thread worker;

    Impl() {
        calls.reserve(capacity);
        local.reserve(capacity);
        background.reserve(capacity);
        worker = std::thread([this] {
            std::unique_lock lock(mutex);
            for (;;) {
                changed.wait(lock, [&] { return closing || !background.empty(); });
                if (closing) return;
                step(background, lock);
            }
        });
    }

    void queue(ProcessorRelease release) noexcept {
        if (!release.instance) {
            --used;
            --retiring;
            const auto time = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - release.withdrawn);
            retirement_us = std::max(retirement_us, static_cast<std::uint64_t>(time.count()));
        } else (needs_owner(release) ? local : background).push_back(std::move(release));
        changed.notify_all();
    }

    void step(std::vector<ProcessorRelease>& queue_from, std::unique_lock<std::mutex>& lock) {
        auto release = std::move(queue_from.front());
        queue_from.erase(queue_from.begin());
        lock.unlock();
        advance(release);
        lock.lock();
        queue(std::move(release));
    }
};

ProcessorDomain::ProcessorDomain() : impl(std::make_unique<Impl>()) {}
ProcessorDomain::~ProcessorDomain() {
    // All producers must have exited first. Ordinary close drains asynchronously before this point.
    std::unique_lock lock(impl->mutex);
    while (impl->used) {
        if (!impl->local.empty()) impl->step(impl->local, lock);
        else impl->changed.wait(lock);
    }
    impl->closing = true;
    impl->changed.notify_all();
    lock.unlock();
    impl->worker.join();
}

void ProcessorDomain::reserve() {
    std::scoped_lock lock(impl->mutex);
    if (impl->used == capacity) throw Error(ErrorCode::limit, "Processor retirement capacity exhausted");
    impl->high = std::max(impl->high, ++impl->used);
}

void ProcessorDomain::invoke(std::stop_token stop, std::function<void()> operation) {
    check_audio_stop(stop);
    if (std::this_thread::get_id() == impl->owner) { operation(); return; }
    Impl::Call call{std::move(operation), stop};
    std::unique_lock lock(impl->mutex);
    if (impl->calls.size() == capacity) throw Error(ErrorCode::limit, "Owner queue full");
    impl->calls.push_back(&call);
    // Cancellation can unlink an unclaimed call. A claimed call owns its borrowed arguments until completion.
    if (!impl->changed.wait(lock, stop, [&] { return call.finished; })) {
        if (!call.claimed) {
            std::erase(impl->calls, &call);
            throw AudioCancelled{};
        }
        impl->changed.wait(lock, [&] { return call.finished; });
    }
    if (call.failure) std::rethrow_exception(call.failure);
}

void ProcessorDomain::service(unsigned budget) {
    if (std::this_thread::get_id() != impl->owner) throw Error(ErrorCode::invalid, "Wrong processor owner");
    std::unique_lock lock(impl->mutex);
    for (unsigned i = 0; i < budget; ++i) {
        const auto start = Impl::Clock::now();
        if (!impl->local.empty() && (impl->calls.empty() || i % 2 == 0)) impl->step(impl->local, lock);
        else if (!impl->calls.empty()) {
            auto* call = impl->calls.front();
            impl->calls.erase(impl->calls.begin());
            call->claimed = true;
            lock.unlock();
            try { check_audio_stop(call->token); call->operation(); } catch (...) { call->failure = std::current_exception(); }
            lock.lock();
            call->finished = true;
            impl->changed.notify_all();
        } else break;
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(Impl::Clock::now() - start);
        impl->longest = std::max(impl->longest, static_cast<std::uint64_t>(us.count()));
    }
}

void ProcessorDomain::retire(ProcessorRelease release) noexcept {
    std::scoped_lock lock(impl->mutex);
    release.withdrawn = Impl::Clock::now();
    impl->peak_retiring = std::max(impl->peak_retiring, ++impl->retiring);
    impl->queue(std::move(release));
}
std::uint64_t ProcessorDomain::longest_retirement_us() const {
    std::scoped_lock lock(impl->mutex);
    return impl->retirement_us;
}
std::size_t ProcessorDomain::peak_retiring() const { std::scoped_lock lock(impl->mutex); return impl->peak_retiring; }
std::size_t ProcessorDomain::outstanding() const { std::scoped_lock lock(impl->mutex); return impl->used; }
std::size_t ProcessorDomain::peak() const { std::scoped_lock lock(impl->mutex); return impl->high; }
std::size_t ProcessorDomain::waiting() const { std::scoped_lock lock(impl->mutex); return impl->calls.size(); }
std::uint64_t ProcessorDomain::longest_owner_us() const { std::scoped_lock lock(impl->mutex); return impl->longest; }

ProcessorTiming ProcessorLease::acquire(const InstrumentProvider& provider, const DeviceState& state,
                                        ProcessorSetup setup, ProcessorDomain* host, std::stop_token stop) {
    if (domain || instance || !provider.create_processor)
        throw Error(ErrorCode::invalid, "Invalid retained processor acquisition");
    affinity = provider.affinity;
    if (host) {
        host->reserve();
        domain = host;
    } else if (affinity.construct || affinity.activate || affinity.deactivate || affinity.destroy || affinity.capture || affinity.clear)
        throw Error(ErrorCode::missing, "Instrument requires owner-domain services");
    auto construct = [&] { instance = provider.create_processor(state, setup); };
    if (affinity.construct) domain->invoke(stop, construct);
    else construct();
    if (!instance) throw Error(ErrorCode::missing, "Processor preparation failed");
    check_audio_stop(stop);
    instance->prepare(stop);
    check_audio_stop(stop);
    ProcessorTiming timing{};
    auto activate = [&] { timing = instance->activate(); active = true; };
    if (affinity.activate) domain->invoke(stop, activate);
    else activate();
    check_audio_stop(stop);
    return timing;
}

void ProcessorLease::clear(std::stop_token stop) {
    if (!instance || !active) return;
    if (affinity.clear && domain) domain->invoke(stop, [this] { instance->clear(); });
    else instance->clear();
}

ProcessorLease::~ProcessorLease() {
    if (domain) domain->retire(std::move(static_cast<ProcessorRelease&>(*this)));
    else while (instance) advance(*this);
}
}

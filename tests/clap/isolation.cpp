#include "test_support.hpp"
#include "../../providers/common/locked_binary.hpp"
#include <kj/composition.hpp>
#include <chrono>
#include <memory>
#include <vector>

namespace {
using namespace kj;
using namespace kj::clap_test;

bool silent(std::span<const float> left, std::span<const float> right) {
    return std::ranges::all_of(left, [](float value) { return value == 0.f; }) &&
           std::ranges::all_of(right, [](float value) { return value == 0.f; });
}

ProcessorContext context(std::chrono::steady_clock::time_point deadline = {}) {
    ProcessorContext value{0, {0}, 120'000, 4, 4, false};
    value.deadline = deadline;
    return value;
}

std::unique_ptr<RetainedProcessor> effect_processor(const DeviceCatalog& devices, const InstrumentProvider& provider,
                                                     const std::string& type, bool online,
                                                     const DeviceState* state = nullptr) {
    auto processor = provider.create_processor(state ? *state : devices.effect_defaults(type),
                                              {48'000, 256, 2, !online});
    require(processor != nullptr, "Could not create a CLAP effect processor");
    return processor;
}
} // namespace

int verify_clap_isolation(const juce::File& instrument, const juce::File& effect, juce::File directory) {
    (void)instrument;
    directory = directory.getNonexistentChildFile("clap-isolation-run", "");
    if (directory.createDirectory().failed()) return 1;
    const auto report = [&](juce::String line) { directory.getChildFile("result.txt").appendText(line + "\n"); };
    try {
        const auto previous = juce::SystemStats::getEnvironmentVariable("KJ_TEST_CLAP_EVENT", {});
        const auto prefix = "Local\\KJ-Clap-" + juce::Uuid().toString().toStdString();
        const auto prefixText = juce::String(prefix);
        struct RestoreEnvironment {
            juce::String previous;
            ~RestoreEnvironment() {
                SetEnvironmentVariableW(L"KJ_TEST_CLAP_EVENT",
                                        previous.isEmpty() ? nullptr : previous.toWideCharPointer());
            }
        } restore{previous};
        require(SetEnvironmentVariableW(L"KJ_TEST_CLAP_EVENT", prefixText.toWideCharPointer()) != 0,
                "Cannot arm the CLAP fault events");
        const ::kj::hosting::Handle crash(CreateEventW(nullptr, FALSE, FALSE,
            juce::String(prefix + "Crash").toWideCharPointer()));
        const ::kj::hosting::Handle hang(CreateEventW(nullptr, FALSE, FALSE,
            juce::String(prefix + "Hang").toWideCharPointer()));
        require(crash.value && hang.value, "Cannot create the CLAP fault events");

        // A healthy effect keeps playing throughout.
        const auto healthyScan = clap::scan_isolated(effect, {});
        require(healthyScan.size() == 1 && !healthyScan.front().instrument, "Healthy effect fixture missing");
        auto healthyDevices = make_application_devices();
        clap::Host healthyHost(healthyDevices);
        const auto healthyType = healthyHost.admit(healthyScan.front());
        const auto* healthy = healthyDevices.processor_effect(healthyType);
        require(healthy != nullptr, "Healthy CLAP effect was not admitted");
        auto good = effect_processor(healthyDevices, *healthy, healthyType, true);
        const auto goodTiming = good->activate();
        require(goodTiming.latency == 0 && goodTiming.tail == 0, "Healthy CLAP effect timing changed");
        const auto check_good = [&] {
            std::array<float, 256> left{}, right{};
            left.fill(1.f);
            right.fill(1.f);
            good->process(context(std::chrono::steady_clock::now() + std::chrono::milliseconds(1000)), {}, left, right);
            require(!good->processing_failed() && left[0] == 0.5f && right[0] == 0.5f,
                    "A healthy CLAP processor stopped after a neighbor fault");
        };
        check_good();

        // Crash: the child exits during processing, the caller gets silence, faults latch and a replacement restarts.
        {
            const auto path = copy_variant(effect, directory, "kj-clap-fault-a.clap");
            const auto scan = clap::scan_isolated(path, {});
            require(scan.size() == 1, "Crash fixture did not scan");
            auto devices = make_application_devices();
            clap::Host host(devices);
            const auto type = host.admit(scan.front());
            const auto* provider = devices.processor_effect(type);
            require(provider != nullptr, "Crash fixture was not admitted");
            const auto gain = std::ranges::find(provider->parameters, "Gain", &ParameterDescriptor::label);
            require(gain != provider->parameters.end(), "Crash fixture gain parameter missing");
            auto committed = devices.effect_defaults(type);
            committed.parameters.push_back({std::string(gain->id), 0.25});
            auto processor = effect_processor(devices, *provider, type, true, &committed);
            require(processor->activate().latency == 0, "Crash fixture activation failed");
            require(SetEvent(crash.value) != 0, "Cannot trigger the crash event");
            std::array<float, 256> left{}, right{};
            left.fill(1.f);
            right.fill(1.f);
            processor->process(context(std::chrono::steady_clock::now() + std::chrono::milliseconds(1000)), {}, left, right);
            require(silent(left, right), "A crashed CLAP processor leaked audio");
            require(processor->processing_failed() && processor->health().fault == ProcessorFault::exited &&
                        processor->disconnected(), "CLAP crash was not reported as an exited fault");
            check_good();
            ResetEvent(crash.value);
            processor.reset();
            auto replacement = effect_processor(devices, *provider, type, true, &committed);
            require(replacement->activate().latency == 0, "Crash replacement activation failed");
            left.fill(1.f);
            right.fill(1.f);
            replacement->process(context(std::chrono::steady_clock::now() + std::chrono::milliseconds(1000)), {}, left, right);
            require(!replacement->processing_failed() && left[0] == 0.25f && right[0] == 0.25f,
                    "CLAP restart after crash did not restore committed settings");
            replacement->deactivate();
            report("CLAP crash isolation and restart passed.");
        }

        // Hang: repeated misses latch a hung child, other processors keep working and replacement restarts.
        {
            const auto path = copy_variant(effect, directory, "kj-clap-fault-b.clap");
            const auto scan = clap::scan_isolated(path, {});
            require(scan.size() == 1, "Hang fixture did not scan");
            auto devices = make_application_devices();
            clap::Host host(devices);
            const auto type = host.admit(scan.front());
            const auto* provider = devices.processor_effect(type);
            require(provider != nullptr, "Hang fixture was not admitted");
            const auto gain = std::ranges::find(provider->parameters, "Gain", &ParameterDescriptor::label);
            require(gain != provider->parameters.end(), "Hang fixture gain parameter missing");
            auto committed = devices.effect_defaults(type);
            committed.parameters.push_back({std::string(gain->id), 0.25});
            auto processor = effect_processor(devices, *provider, type, true, &committed);
            require(processor->activate().latency == 0, "Hang fixture activation failed");
            require(SetEvent(hang.value) != 0, "Cannot trigger the hang event");
            std::array<float, 256> left{}, right{};
            for (int i = 0; i < 5 && !processor->processing_failed(); ++i) {
                left.fill(1.f);
                right.fill(1.f);
                processor->process(context(), {}, left, right);
                require(silent(left, right), "A hung CLAP processor leaked audio");
            }
            require(processor->processing_failed() && processor->health().fault == ProcessorFault::timeout &&
                        !processor->disconnected(), "CLAP hang was not latched as a timeout fault");
            check_good();
            ResetEvent(hang.value);
            processor.reset();
            auto replacement = effect_processor(devices, *provider, type, true, &committed);
            require(replacement->activate().latency == 0, "Hang replacement activation failed");
            left.fill(1.f);
            right.fill(1.f);
            replacement->process(context(std::chrono::steady_clock::now() + std::chrono::milliseconds(1000)), {}, left, right);
            require(!replacement->processing_failed() && left[0] == 0.25f && right[0] == 0.25f,
                    "CLAP restart after hang did not restore committed settings");
            replacement->deactivate();
            report("CLAP hang isolation and restart passed.");
        }

        // Endless latency changes invalidate the timing without wedging the child or its neighbors.
        {
            const auto path = copy_variant(effect, directory, "kj-clap-endless-latency.clap");
            const auto scan = clap::scan_isolated(path, {});
            require(scan.size() == 1, "Endless-latency fixture did not scan");
            auto devices = make_application_devices();
            clap::Host host(devices);
            const auto type = host.admit(scan.front());
            const auto* provider = devices.processor_effect(type);
            require(provider != nullptr, "Endless-latency fixture was not admitted");
            auto processor = effect_processor(devices, *provider, type, true);
            const auto timing = processor->activate();
            require(timing.latency == 0 && timing.tail == 0, "Endless-latency fixture initial timing changed");
            std::array<float, 256> left{}, right{};
            left.fill(1.f);
            right.fill(1.f);
            processor->process(context(std::chrono::steady_clock::now() + std::chrono::milliseconds(1000)), {}, left, right);
            require(processor->timing_changed(), "CLAP endless latency change was not reported");
            require(silent(left, right), "A timing-invalid CLAP block was published");
            require(!processor->processing_failed() && processor->health().fault == ProcessorFault::none &&
                        !processor->disconnected(), "Endless latency change wedged the CLAP child");
            for (int i = 0; i < 20; ++i) {
                left.fill(1.f);
                right.fill(1.f);
                processor->process(context(std::chrono::steady_clock::now() + std::chrono::milliseconds(1000)), {}, left, right);
                require(silent(left, right), "Timing-invalid CLAP processor published audio");
            }
            check_good();
            processor->deactivate();
            report("CLAP endless latency-change isolation passed.");
        }
        good->deactivate();
        report("PASS CLAP isolation.");
        return 0;
    } catch (const std::exception& error) {
        report("FAIL " + juce::String(error.what()));
        return 1;
    }
}

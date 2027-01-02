#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "../../providers/clap/clap_library.hpp"
#include "../../providers/common/folders.hpp"
#include <kj/composition.hpp>
#include <kj/persistence.hpp>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace kj;
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
template<class Function>
void rejects(Function operation, ErrorCode expected, const char* message) {
    try { operation(); }
    catch (const Error& error) {
        require(error.code == expected, error.what());
        return;
    }
    throw std::runtime_error(message);
}
std::string error_text(const std::function<void()>& operation) {
    try { operation(); }
    catch (const Error& error) { return error.what(); }
    return {};
}
bool copy_exact(const juce::File& source, const juce::File& target) {
    juce::MemoryBlock bytes;
    return source.loadFileAsData(bytes) && bytes.getSize() > 0 &&
           target.replaceWithData(bytes.getData(), bytes.getSize());
}
bool move_exact(const juce::File& source, const juce::File& target) {
    return copy_exact(source, target) && source.deleteFile();
}
}

int verify_clap_scan(const juce::File& instrument, const juce::File& effect, juce::File directory) {
    directory = directory.getNonexistentChildFile("clap-scan-run", "");
    if (directory.createDirectory().failed()) return 1;
    const auto report = [&](juce::String line) { directory.getChildFile("result.txt").appendText(line + "\n"); };
    try {
        const auto scanInstrument = clap::scan_isolated(instrument, {});
        require(scanInstrument.size() == 1, "Expected one CLAP instrument");
        require(scanInstrument.front().instrument, "Instrument fixture classified as effect");
        const auto scanEffect = clap::scan_isolated(effect, {});
        require(scanEffect.size() == 1, "Expected one CLAP effect");
        require(!scanEffect.front().instrument, "Effect fixture classified as instrument");
        const auto& instrumentEntry = scanInstrument.front();
        const auto& effectEntry = scanEffect.front();
        require(valid_device_id(instrumentEntry.type) && instrumentEntry.type.starts_with("clap.") &&
                    instrumentEntry.type == clap::clap_device_type(instrumentEntry.plugin_id),
                "Invalid CLAP instrument identity");
        require(valid_device_id(effectEntry.type) && effectEntry.type.starts_with("clap.") &&
                    effectEntry.type == clap::clap_device_type(effectEntry.plugin_id),
                "Invalid CLAP effect identity");
        require(instrumentEntry.fingerprint.size() == 64 && effectEntry.fingerprint.size() == 64,
                "Missing CLAP fingerprint");
        require(valid_device_id(clap::clap_device_type("com.vendor.Plugin")), "Hashed CLAP identity invalid");
        require(clap::clap_device_type("com.vendor.Plugin") != clap::clap_device_type("com.vendor.plugin"),
                "CLAP identity aliases different ids");
        require(clap::clap_device_type("com.vendor.plugin") == "clap.com.vendor.plugin",
                "Readable CLAP identity changed");
        report("Discovery " + juce::String(instrumentEntry.type) + " / " + juce::String(instrumentEntry.name) +
               " / SHA-256 " + juce::String(instrumentEntry.fingerprint));
        report("Effect " + juce::String(effectEntry.type) + " / " + juce::String(effectEntry.name));

        {
            const auto previous = juce::SystemStats::getEnvironmentVariable("CLAP_PATH", {});
            const auto pathA = directory.getChildFile("clap-path-a").getFullPathName();
            const auto pathB = directory.getChildFile("clap-path-b").getFullPathName();
            const auto joined = pathA + ";" + pathB;
            require(_putenv_s("CLAP_PATH", joined.toRawUTF8()) == 0, "Cannot set CLAP_PATH");
            const auto locations = clap::default_locations();
            const auto common = juce::SystemStats::getEnvironmentVariable("CommonProgramFiles", {});
            const auto local = juce::SystemStats::getEnvironmentVariable("LOCALAPPDATA", {});
            if (common.isNotEmpty())
                require(locations.contains(juce::File(common + "\\CLAP")), "Standard common CLAP folder missing");
            if (local.isNotEmpty())
                require(locations.contains(juce::File(local + "\\Programs\\Common\\CLAP")),
                        "Standard local CLAP folder missing");
            require(locations.contains(juce::File(pathA)) && locations.contains(juce::File(pathB)),
                    "CLAP_PATH folders missing");
            _putenv_s("CLAP_PATH", previous.isEmpty() ? "" : previous.toRawUTF8());
        }
        report("Standard locations and CLAP_PATH passed.");

        const auto copy_as = [&](const juce::File& source, const char* name) {
            const auto target = directory.getChildFile(name);
            require(copy_exact(source, target), "Could not stage a CLAP scanner fault fixture");
            return target;
        };
        const auto crash = copy_as(instrument, "kj-clap-crash.clap");
        rejects([&] { clap::scan_isolated(crash, {}); }, ErrorCode::invalid, "Scanner crash did not fail");
        const auto malformed = copy_as(instrument, "kj-clap-malformed.clap");
        rejects([&] { clap::scan_isolated(malformed, {}); }, ErrorCode::format, "Malformed scanner response accepted");
        const auto hung = copy_as(instrument, "kj-clap-timeout.clap");
        std::stop_source cancellation;
        std::jthread canceller([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            cancellation.request_stop();
        });
        rejects([&] { clap::scan_isolated(hung, cancellation.get_token()); }, ErrorCode::conflict,
                "Scan cancellation failed");
        canceller.request_stop();
        if (canceller.joinable()) canceller.join();
        const auto slow = copy_as(instrument, "kj-clap-slow-start.clap");
        const auto slowStart = std::chrono::steady_clock::now();
        require(clap::scan_isolated(slow, {}).size() == 1, "Slow-starting module failed to scan");
        require(std::chrono::steady_clock::now() - slowStart >= std::chrono::milliseconds(500),
                "Slow-start fixture did not exercise a slow start");
        const auto mono = copy_as(instrument, "kj-clap-mono.clap");
        const auto monoError = error_text([&] { clap::scan_isolated(mono, {}); });
        require(monoError.find("stereo main output") != std::string::npos, "Mono CLAP module not rejected clearly");
        const auto hard = copy_as(instrument, "kj-clap-hard-realtime.clap");
        const auto hardError = error_text([&] { clap::scan_isolated(hard, {}); });
        require(hardError.find("hard real-time") != std::string::npos, "Hard real-time module not rejected clearly");
        report("Scanner crash, malformed output, cancellation, slow start and layout refusals passed.");

        {
            auto stale = instrumentEntry;
            stale.fingerprint.front() = stale.fingerprint.front() == '0' ? '1' : '0';
            auto staleCatalog = make_application_devices();
            clap::Host staleHost(staleCatalog);
            rejects([&] { staleHost.admit(stale); }, ErrorCode::conflict, "Changed fingerprint admitted");
        }
        auto catalog = make_application_devices();
        clap::Host host(catalog);
        const auto instrumentType = host.admit(instrumentEntry);
        const auto* instrumentProvider = catalog.find(instrumentType);
        require(instrumentProvider != nullptr, "CLAP instrument was not admitted");
        require(instrumentProvider->sparse_parameters && instrumentProvider->isolated_processing,
                "CLAP instrument admission flags are wrong");
        require(instrumentProvider->parameters.size() >= 4, "CLAP instrument parameters missing");
        const auto level = std::ranges::find(instrumentProvider->parameters, "Level", &ParameterDescriptor::label);
        require(level != instrumentProvider->parameters.end() && level->minimum == 0 && level->maximum == 1 &&
                    level->scale == ParameterScale::linear, "CLAP continuous bounds changed");
        const auto cutoff = std::ranges::find(instrumentProvider->parameters, "Cutoff", &ParameterDescriptor::label);
        require(cutoff != instrumentProvider->parameters.end() && cutoff->minimum == 20 && cutoff->maximum == 20000,
                "CLAP real-unit bounds missing");
        const auto mode = std::ranges::find(instrumentProvider->parameters, "Mode", &ParameterDescriptor::label);
        require(mode != instrumentProvider->parameters.end() && mode->kind == ParameterKind::choice &&
                    mode->choices.size() == 3, "CLAP enum mapping changed");
        const auto defaults = catalog.defaults(instrumentType);
        require(defaults.opaque.size() >= 120 && instrumentProvider->validate, "CLAP defaults missing");
        instrumentProvider->validate(defaults);
        for (const auto& corrupted : {0, 64}) {
            auto bad = defaults;
            auto bytes = std::vector<std::uint8_t>(bad.opaque.view().begin(), bad.opaque.view().end());
            bytes[static_cast<std::size_t>(corrupted)] ^= 1;
            bad.opaque = std::move(bytes);
            rejects([&] { instrumentProvider->validate(bad); },
                    corrupted == 0 ? ErrorCode::conflict : ErrorCode::format, "Corrupt CLAP state accepted");
        }
        {
            auto preset = defaults;
            auto bytes = std::vector<std::uint8_t>(preset.opaque.view().begin(), preset.opaque.view().end());
            bytes.front() = bytes.front() == '0' ? '1' : '0';
            preset.opaque = bytes;
            rejects([&] { instrumentProvider->validate(preset); }, ErrorCode::conflict,
                    "Accepted a state of another CLAP binary");
            require(instrumentProvider->adopt(preset) == defaults, "Did not adopt a CLAP preset of another build");
            bytes.resize(100);
            preset.opaque = bytes;
            rejects([&] { instrumentProvider->adopt(preset); }, ErrorCode::format, "Adopted a truncated CLAP preset");
        }
        report("Admission, parameter bounds, defaults and state provenance passed.");

        const auto many = copy_as(instrument, "kj-clap-many.clap");
        const auto scanMany = clap::scan_isolated(many, {});
        require(scanMany.size() == 1, "Many-parameter fixture did not scan");
        rejects([&] { host.admit(scanMany.front()); }, ErrorCode::limit, "Excessive CLAP parameter inventory admitted");
        const auto huge = copy_as(instrument, "kj-clap-huge.clap");
        const auto scanHuge = clap::scan_isolated(huge, {});
        require(scanHuge.size() == 1, "Huge-state fixture did not scan");
        rejects([&] { host.admit(scanHuge.front()); }, ErrorCode::limit, "Oversized CLAP state admitted");
        const auto refused = copy_as(instrument, "kj-clap-refused-state.clap");
        const auto scanRefused = clap::scan_isolated(refused, {});
        require(scanRefused.size() == 1, "Refused-state fixture did not scan");
        auto refusedCatalog = make_application_devices();
        clap::Host refusedHost(refusedCatalog);
        const auto refusedType = refusedHost.admit(scanRefused.front());
        require(refusedCatalog.find(refusedType) != nullptr, "Refused-state fixture did not admit its defaults");
        const auto wrong = copy_as(instrument, "kj-clap-wrong-size.clap");
        const auto scanWrong = clap::scan_isolated(wrong, {});
        require(scanWrong.size() == 1, "Wrong-size-state fixture did not scan");
        auto wrongCatalog = make_application_devices();
        clap::Host wrongHost(wrongCatalog);
        const auto wrongType = wrongHost.admit(scanWrong.front());
        require(wrongCatalog.find(wrongType) != nullptr, "Wrong-size-state fixture did not admit its defaults");
        report("Parameter and state limit refusals passed.");

        // The isolated scanner reports crash, hang and malformed modules without stopping the good ones.
        const auto modules = directory.getChildFile("modules");
        require(modules.createDirectory().wasOk(), "Cannot create the scanner folder");
        const auto goodInstrument = copy_as(instrument, "kj-clap-instrument.clap");
        const auto goodEffect = copy_as(effect, "kj-clap-effect.clap");
        require(move_exact(goodInstrument, modules.getChildFile("kj-clap-instrument.clap")) &&
                move_exact(goodEffect, modules.getChildFile("kj-clap-effect.clap")), "Cannot stage good modules");
        require(copy_exact(crash, modules.getChildFile("kj-clap-crash.clap")) &&
                copy_exact(hung, modules.getChildFile("kj-clap-timeout.clap")) &&
                copy_exact(malformed, modules.getChildFile("kj-clap-malformed.clap")),
                "Cannot stage rejected modules");
        const auto settings = directory.getChildFile("settings");
        require(settings.createDirectory().wasOk(), "Cannot create the CLAP settings folder");
        {
            clap::Library library(nullptr, nullptr, settings, juce::Array<juce::File>{modules});
            library.refresh(false);
            require(library.finish() == 5, "Expected five CLAP modules scanned");
            const auto offers = library.offers();
            require(offers.size() == 2, "Rejected modules stopped good CLAP modules");
            const auto text = library.report();
            require(text.contains("kj-clap-crash.clap") && text.contains("kj-clap-timeout.clap") &&
                        text.contains("kj-clap-malformed.clap") && text.contains("CLAP module(s)"),
                    "Scan report did not name rejected CLAP modules");
            require(text.contains("timed out") || text.contains("Scanner"), "Scan report did not explain the timeout");
        }
        {
            const auto cache = settings.getChildFile("clap-library-v1.xml");
            const auto cacheText = cache.loadFileAsString();
            require(cacheText.contains("kj-clap-library") && cacheText.contains(instrumentEntry.fingerprint) &&
                        cacheText.contains(effectEntry.fingerprint), "CLAP cache lacks path, timing or digest records");
            clap::Library cached(nullptr, nullptr, settings, juce::Array<juce::File>{modules});
            cached.refresh(false);
            require(cached.finish() == 0 && cached.offers().size() == 2 && cached.report().contains("kj-clap-crash.clap"),
                    "Unchanged CLAP modules were scanned again or lost their report");
            const auto effectFile = modules.getChildFile("kj-clap-effect.clap");
            require(effectFile.setLastModificationTime(juce::Time(juce::Time::currentTimeMillis() + 2000)),
                    "Cannot touch a CLAP module");
            clap::Library changed(nullptr, nullptr, settings, juce::Array<juce::File>{modules});
            changed.refresh(false);
            require(changed.finish() == 1 && changed.offers().size() == 2,
                    "A changed CLAP module was not scanned again");
        }
        report("Folder scan reported crash, timeout and malformed modules and kept both good fixtures.");
        report("CLAP cache reused unchanged modules and rescanned a changed one.");

        const auto hostFolder = directory.getChildFile("host-modules");
        const auto otherFolder = directory.getChildFile("other-modules");
        require(hostFolder.createDirectory().wasOk() && otherFolder.createDirectory().wasOk(), "Cannot stage host folders");
        require(move_exact(copy_as(instrument, "source-instrument.clap"), hostFolder.getChildFile("kj-clap-instrument.clap")) &&
                move_exact(copy_as(effect, "source-effect.clap"), hostFolder.getChildFile("kj-clap-effect.clap")),
                "Cannot stage host modules");
        const auto hostSettings = directory.getChildFile("host-settings");
        require(hostSettings.createDirectory().wasOk(), "Cannot create host settings");
        const auto foldersFile = hostSettings.getChildFile("plugin-folders.xml");
        const auto legacyVst3 = directory.getChildFile("LegacyVST3").getFullPathName();
        require(::kj::hosting::write_folder_list(foldersFile, "VST3", juce::StringArray{legacyVst3}),
                "Cannot seed a VST3 folder row");
        {
            auto hostCatalog = make_application_devices();
            clap::Host scope(hostCatalog, {}, false, hostSettings, juce::Array<juce::File>{hostFolder});
            std::vector<std::string> status;
            bool changed = false;
            scope.start_library([&](juce::String text, bool) { status.push_back(text.toStdString()); }, [&] { changed = true; });
            require(scope.finish_library() == 2, "Host library did not scan both CLAP fixtures");
            require(changed && !status.empty(), "Host library did not report its scan");
            const auto offers = scope.offers();
            require(offers.size() == 2, "Host did not offer both CLAP fixtures");
            const auto folders = scope.folders();
            require(folders.size() == 1 && folders.front().plugins == 2 && scope.report().contains("2 plug-in(s) found"),
                    "Host folder report is wrong");
            require(!hostCatalog.find(instrumentEntry.type) && !hostCatalog.processor_effect(effectEntry.type),
                    "Discovery loaded CLAP code into the catalog");
            auto load = scope.begin(instrumentEntry.type);
            require(load.work && load.finish, "Host did not begin loading the CLAP instrument");
            load.work();
            require(!hostCatalog.find(instrumentEntry.type), "CLAP admission ran on the message thread");
            load.finish();
            const auto* provider = hostCatalog.find(instrumentEntry.type);
            require(provider != nullptr && provider->fingerprint == instrumentEntry.fingerprint,
                    "CLAP instrument did not load on first use");
            scope.prepare(effectEntry.type);
            require(hostCatalog.processor_effect(effectEntry.type) != nullptr, "CLAP effect did not load on first use");
            scope.add_folder(otherFolder);
            scope.finish_library();
            const auto records = ::kj::hosting::read_folder_records(foldersFile);
            require(std::ranges::any_of(records, [&](const auto& row) { return row.format == "VST3" && row.path == legacyVst3; }),
                    "Saving CLAP folders lost the VST3 row");
            require(std::ranges::any_of(records, [&](const auto& row) { return row.format == "CLAP" && row.path == otherFolder.getFullPathName(); }),
                    "CLAP folder edit was not saved");
            scope.remove_folder(otherFolder.getFullPathName());
            scope.finish_library();
            const auto clapRows = ::kj::hosting::read_folder_list(foldersFile, "CLAP");
            const auto vst3Rows = ::kj::hosting::read_folder_list(foldersFile, "VST3");
            require(clapRows && clapRows->isEmpty() && vst3Rows && vst3Rows->size() == 1 &&
                        (*vst3Rows)[0] == legacyVst3, "Removing a CLAP folder damaged the shared folder list");
        }
        report("PASS CLAP scan, folders, offers, first-use admission and VST3 folder preservation.");
        return 0;
    } catch (const std::exception& error) {
        report("FAIL " + juce::String(error.what()));
        return 1;
    }
}

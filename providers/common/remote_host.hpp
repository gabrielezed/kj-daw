#pragma once

#include "child_peer.hpp"

namespace kj::hosting {
struct LocalPlugin {
    std::string type, name;
    bool editor{};
    std::shared_ptr<const void> owner;
    std::vector<ParameterDescriptor> parameters;
    DeviceState defaults;
    std::function<DeviceState(const DeviceState&)> effective;
    std::function<void(const DeviceState&)> validate;
    std::function<std::unique_ptr<RetainedProcessor>(const DeviceState&, ProcessorSetup)> create_processor;
    std::function<std::unique_ptr<DeviceInspector>(const DeviceState&)> create_inspector;
    // (start, state, shared view, main-window mapping, request event, reply event) -> exit code
    std::function<int(const Start&, const DeviceState&, Shared&, HANDLE, HANDLE, HANDLE)> run_window;
    std::function<bool(const DeviceState&)> probe_editor;
};
using LocalLoader = std::function<std::shared_ptr<LocalPlugin>(const Start&, const juce::File&, const LockedBinary&)>;
using BinaryResolver = std::function<juce::File(const juce::File&)>;

std::shared_ptr<LockedBinary> pin_binary(const PluginTarget&);
std::unique_ptr<Description> describe_remote(const PluginTarget&);
DeviceState read_preset(const Preset&, const std::string&, U64 sequence);
std::unique_ptr<RetainedProcessor> remote_processor(const PluginTarget&, const DeviceState&, ProcessorSetup,
                                                    std::span<const ParameterDescriptor>,
                                                    std::function<void(const DeviceState&)>);
std::unique_ptr<DeviceInspector> remote_inspector(const PluginTarget&, const DeviceState&,
                                                  std::span<const ParameterDescriptor>,
                                                  const std::function<void(const DeviceState&)>&);

// Runs the shared child protocol for one conformance-verified class.
int run_child_process(const juce::StringArray& args, const BinaryResolver& resolve_binary, const LocalLoader& loader) noexcept;
} // namespace kj::hosting

#pragma once

#include "clap_host.hpp"
#include "../common/remote_host.hpp"
#include <unordered_map>

namespace kj::clap {
struct ClapParam {
    std::string id, label, unit, group;
    clap_id clap_id{};
    ParameterKind kind{ParameterKind::continuous};
    double minimum{}, maximum{}, step{};
    ParameterScale scale{ParameterScale::normalized};
    ParameterValue initial{};
    std::vector<std::string> labels;
    std::vector<ParameterChoice> choices;
    void* cookie{};
    clap_param_info_flags flags{};
};

struct ClapOwner {
    std::string type, name, path, digest, plugin_id;
    bool instrument{};
    bool editor{};
    std::shared_ptr<ClapModule> module;
    HostContext context;
    ClapPlugin plugin;
    std::vector<ClapParam> params;
    std::vector<ParameterDescriptor> descriptors;
    std::unordered_map<std::string_view, std::size_t> index;
    DeviceState defaults;
    bool clap_notes{true};

    ~ClapOwner() = default;
};

ParameterValue native_value(const ClapParam&, double);
double plugin_value(const ClapParam&, const ParameterValue&);
double initial_plugin_value(const ClapParam&);
DeviceState capture_state(const ClapOwner&);
void validate_state(const ClapOwner&, const DeviceState&);
void restore_state(ClapOwner&, const DeviceState&);
void apply_parameter(ClapOwner&, std::string_view id, const ParameterValue&);
void build_parameters(ClapOwner&);
std::unique_ptr<RetainedProcessor> create_monitor_processor(std::shared_ptr<ClapOwner>, ProcessorSetup);
int run_editor_window(std::shared_ptr<ClapOwner>, const juce::String&, const DeviceState&,
                      const ::kj::hosting::Start&, ::kj::hosting::Shared&, HANDLE, HANDLE, HANDLE);
bool probe_clap_editor(ClapOwner&, const DeviceState&);
} // namespace kj::clap

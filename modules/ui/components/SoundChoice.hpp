#pragma once

#include "../theme/Theme.hpp"

#include <kj/devices.hpp>

#include <algorithm>
#include <vector>

namespace kj::ui {

// The operation of an instrument that loads one of its sounds, when it sorts them into groups. Null for other instruments.
inline const DeviceOperation* sound_operation(const InstrumentProvider& provider) {
    const auto found = std::ranges::find_if(provider.operations, [](const DeviceOperation& operation) {
        return operation.offered && !operation.reads_audio && operation.arguments.size() == 1 && !operation.arguments.front().choices.empty() &&
               std::ranges::none_of(operation.arguments.front().choices, &std::string_view::empty, &ParameterChoice::group);
    });
    return found == provider.operations.end() ? nullptr : &*found;
}

inline std::vector<std::string_view> choice_groups(const ParameterDescriptor& field) {
    std::vector<std::string_view> groups;
    for (const auto& choice : field.choices)
        if (std::ranges::find(groups, choice.group) == groups.end()) groups.push_back(choice.group);
    return groups;
}

// One item for each choice, numbered from `first`, with a menu for each group.
inline void add_choices(juce::PopupMenu& menu, const ParameterDescriptor& field, int first) {
    for (const auto group : choice_groups(field)) {
        juce::PopupMenu part;
        auto& target = group.empty() ? menu : part;
        for (std::size_t i = 0; i < field.choices.size(); ++i)
            if (field.choices[i].group == group) target.addItem(first + static_cast<int>(i), juce::String(std::string(field.choices[i].label)));
        if (!group.empty()) menu.addSubMenu(juce::String(std::string(group)), part);
    }
}

} // namespace kj::ui

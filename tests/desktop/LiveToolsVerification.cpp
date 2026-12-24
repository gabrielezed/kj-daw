// The tool descriptions that kj-mcp ships must be the ones this desktop publishes (ADR-071).
#include "core/LiveMethods.hpp"

#include <juce_core/juce_core.h>

#include <iostream>

namespace {
juce::var live_description() {
    using namespace kj::ui::live_methods;
    auto described = methods_for(~0u, 0, std::size(methods), true);
    auto history = juce::var(history_catalog(~0u));
    // What one connection was granted is not part of the description.
    for (auto* items : {&described, &history})
        for (auto& item : *items->getArray()) item.getDynamicObject()->removeProperty("granted");
    return object({{"methods", described}, {"history", history}, {"renderProfiles", render_profiles()}});
}

// One entry per line, so that a change reads well in a review.
juce::String lines(const juce::var& description) {
    const auto compact = juce::JSON::FormatOptions{}.withSpacing(juce::JSON::Spacing::singleLine);
    juce::String text = "{\n";
    const auto& groups = description.getDynamicObject()->getProperties();
    for (int i = 0; i < groups.size(); ++i) {
        text << juce::JSON::toString(groups.getName(i).toString()) << ": [\n";
        const auto& items = *groups.getValueAt(i).getArray();
        for (int j = 0; j < items.size(); ++j)
            text << juce::JSON::toString(items[j], compact) << (j + 1 < items.size() ? ",\n" : "\n");
        text << "]" << (i + 1 < groups.size() ? ",\n" : "\n");
    }
    return text + "}\n";
}
} // namespace

int verify_live_tools(const juce::File& shipped, bool write) {
    const auto text = lines(live_description());
    if (write) return shipped.replaceWithText(text, false, false, "\n") ? 0 : 1;
    if (shipped.loadFileAsString().replace("\r\n", "\n") == text) return 0;
    std::cerr << "The tools shipped with kj-mcp differ from this desktop. Run: KJ --write-live-tools "
              << shipped.getFullPathName() << '\n';
    return 1;
}

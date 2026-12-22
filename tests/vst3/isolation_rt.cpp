#include "../../providers/vst3/block_link.hpp"

// Keep the port opaque to the compiler. This object isolates the complete portable
// consumer, including error paths. CTest audits its external references before link.
namespace kj::vst3::isolation {
struct ProbePort {
    bool (*send)(const Request&) noexcept;
    Signal (*read)(Result&, Wait) noexcept;
};

bool run_block(BlockLink& link, ProbePort& port, ProcessorContext time, std::span<const ProcessorEvent> events,
               std::span<float> left, std::span<float> right, bool reset, bool exhausted) noexcept {
    if (reset) link.reset();
    return link.process(port, time, events, left, right, exhausted) && !link.timing_changed();
}
} // namespace kj::vst3::isolation

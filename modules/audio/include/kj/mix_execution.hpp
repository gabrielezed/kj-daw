#pragma once

#include <cstdint>
#include <vector>

namespace kj {

// ENGINE-001: immutable execution plan compiled with a MixPlan, off the audio thread.
// Nodes are tracks, groups and the master. `inputs` holds the exact order in which a sum adds
// the contribution of each predecessor, so parallel summing is bit-identical to serial mixing.
enum class MixNodeKind : std::uint8_t { track, group, master };

struct MixSumInput {
    std::uint32_t node{};  // Producer node index.
    std::uint16_t port{};  // Local output port of the producer: 0 main, 1 + index send.
    std::uint32_t slot{};  // Global contribution buffer index for this output port.
};

struct MixExecutionNode {
    MixNodeKind kind{};
    std::uint32_t index{};        // Channel index for a track, group index for a group, 0 for master.
    std::uint32_t first_port{};   // First global output contribution slot of this node.
    std::uint16_t port_count{};   // Track: 1 + sends, group: 1, master: 0.
    std::uint32_t predecessor_count{};
    std::vector<std::uint32_t> predecessors;
    std::vector<std::uint32_t> successors;
    // Ordered sum inputs. For a track this is its folder sum; for a group its bus; for the master its mix.
    std::vector<MixSumInput> inputs;
};

struct MixExecution {
    std::vector<MixExecutionNode> nodes;
    // Every node once, in the serial reference order, ending with the master.
    std::vector<std::uint32_t> serial_order;
    // Group indices in the serial reference order, for the mix.order-empty path.
    std::vector<std::uint32_t> group_order;
    std::uint32_t master_node{};
    std::uint32_t port_count{};
    std::uint32_t track_count{};
    std::uint32_t group_count{};
};

} // namespace kj

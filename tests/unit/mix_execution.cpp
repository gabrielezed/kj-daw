// ENGINE-001 phase 2 stage 1: compiled execution plan and bit-exact serial node split.
#include <kj/asset_media.hpp>
#include <kj/composition.hpp>
#include <kj/mix_execution.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace {
using namespace kj;
namespace fs = std::filesystem;

constexpr unsigned gen_rate = 8000;
constexpr Tick gen_length{480};

class DelayEffect final : public RetainedProcessor {
public:
    explicit DelayEffect(unsigned frames) : left(frames), right(frames) {}
    ProcessorTiming activate() override { return {static_cast<unsigned>(left.size()), 0}; }
    void reset() noexcept override {
        std::ranges::fill(left, 0.0f);
        std::ranges::fill(right, 0.0f);
        at = 0;
    }
    void clear() override { reset(); }
    void process(ProcessorContext, std::span<const ProcessorEvent>, std::span<float> l, std::span<float> r) noexcept override {
        if (left.empty()) return;
        for (std::size_t i = 0; i < l.size(); ++i) {
            const float in_l = l[i], in_r = r[i];
            const float out_l = left[at], out_r = right[at];
            left[at] = in_l;
            right[at] = in_r;
            l[i] = out_l * 0.875f + in_l * 0.125f;
            r[i] = out_r * 0.875f + in_r * 0.125f;
            if (++at == left.size()) at = 0;
        }
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }

private:
    std::vector<float> left, right;
    std::size_t at{};
};

class KeyedEffect final : public RetainedProcessor {
public:
    ProcessorTiming activate() override { return {11, 0}; }
    void reset() noexcept override {
        std::ranges::fill(left, 0.0f);
        std::ranges::fill(right, 0.0f);
        at = 0;
    }
    void clear() override { reset(); }
    void process(ProcessorContext context, std::span<const ProcessorEvent>, std::span<float> l, std::span<float> r) noexcept override {
        const bool keyed = context.key_left.size() == l.size() && context.key_right.size() == r.size();
        for (std::size_t i = 0; i < l.size(); ++i) {
            const float in_l = l[i], in_r = r[i];
            const float out_l = left[at], out_r = right[at];
            left[at] = in_l;
            right[at] = in_r;
            const float key_l = keyed ? context.key_left[i] : in_l;
            const float key_r = keyed ? context.key_right[i] : in_r;
            l[i] = out_l * 0.75f + in_l * 0.125f + key_l * 0.125f;
            r[i] = out_r * 0.75f + in_r * 0.125f + key_r * 0.125f;
            if (++at == left.size()) at = 0;
        }
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }

private:
    std::array<float, 11> left{}, right{};
    std::size_t at{};
};

class NotesEffect final : public RetainedProcessor {
public:
    ProcessorTiming activate() override { return {5, 0}; }
    void reset() noexcept override { held = 0; }
    void clear() override { held = 0; }
    void process(ProcessorContext context, std::span<const ProcessorEvent> events, std::span<float> l,
                 std::span<float> r) noexcept override {
        auto event = events.begin();
        if (context.history) {
            held = 0;
            for (; event != events.end() && event->age; ++event) held += event->on ? 1 : -1;
        }
        for (std::size_t i = 0; i < l.size(); ++i) {
            for (; event != events.end() && event->offset <= i; ++event) held += event->on ? 1 : -1;
            l[i] = l[i] * 0.625f + static_cast<float>(held) * 0.01f;
            r[i] = r[i] * 0.5f - static_cast<float>(held) * 0.005f;
        }
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }

private:
    int held{};
};

std::shared_ptr<const InstrumentProvider> effect_provider(
    std::string_view id, std::function<std::unique_ptr<RetainedProcessor>(const DeviceState&, ProcessorSetup)> create,
    bool key = false, bool notes = false) {
    auto provider = std::make_shared<InstrumentProvider>();
    provider->id = id;
    provider->name = id;
    provider->schema = 1;
    provider->create_processor = std::move(create);
    provider->key_input = key;
    provider->note_input = notes;
    return provider;
}

const DeviceCatalog& catalog() {
    static const DeviceCatalog devices = [] {
        auto result = make_application_devices();
        result.admit_effect(effect_provider("test.lat3", [](const DeviceState&, ProcessorSetup) { return std::make_unique<DelayEffect>(3); }));
        result.admit_effect(effect_provider("test.lat5", [](const DeviceState&, ProcessorSetup) { return std::make_unique<DelayEffect>(5); }));
        result.admit_effect(effect_provider("test.lat19", [](const DeviceState&, ProcessorSetup) { return std::make_unique<DelayEffect>(19); }));
        result.admit_effect(effect_provider("test.lat37", [](const DeviceState&, ProcessorSetup) { return std::make_unique<DelayEffect>(37); }));
        result.admit_effect(effect_provider("test.key", [](const DeviceState&, ProcessorSetup) { return std::make_unique<KeyedEffect>(); }, true));
        result.admit_effect(effect_provider("test.notes", [](const DeviceState&, ProcessorSetup) { return std::make_unique<NotesEffect>(); }, false, true));
        return result;
    }();
    return devices;
}

std::shared_ptr<const AudioAssetContent> hit_content() {
    static const auto content = [] {
        std::vector<float> samples(2000);
        for (std::size_t i = 0; i < samples.size(); ++i)
            samples[i] = 0.15f * std::sin(0.071f * static_cast<float>(i)) + ((i % 41) == 0 ? 0.6f : 0.0f);
        return AssetMedia::create(gen_rate, 1, samples);
    }();
    return content;
}

std::uint32_t bits(float value) noexcept { return std::bit_cast<std::uint32_t>(value); }

struct MixSide {
    PlaybackPlan plan;
    MixPlan mix;
    std::unique_ptr<MixScratch> scratch = std::make_unique<MixScratch>();
    std::vector<StereoBlock> outputs{}, sources{};
    std::vector<StereoLevel> peaks{};
};

MixSide prepare_side(const Project& project, bool offline, unsigned rate = gen_rate, std::optional<Tick> until = {}) {
    MixSide side{prepare_playback(project, rate, catalog(), {}, offline, nullptr, {}, until), {}};
    side.mix = prepare_mix(project, side.plan, true);
    side.outputs.resize(side.plan.tracks.size() + side.mix.groups.size() + 1);
    side.sources.resize(side.outputs.size());
    side.peaks.resize(side.outputs.size());
    return side;
}

void check_execution_plan(const MixExecution& execution, const MixPlan& mix, const PlaybackPlan& plan) {
    const auto nodes = mix.routes.size() + mix.groups.size() + 1;
    REQUIRE(execution.nodes.size() == nodes);
    REQUIRE(execution.master_node == nodes - 1);
    REQUIRE(execution.track_count == mix.routes.size());
    REQUIRE(execution.group_count == mix.groups.size());
    REQUIRE(execution.serial_order.size() == nodes);
    REQUIRE(execution.group_order.size() == mix.groups.size());
    std::vector<std::size_t> position(nodes, nodes);
    std::vector<std::uint8_t> seen(nodes, 0);
    for (std::size_t i = 0; i < execution.serial_order.size(); ++i) {
        const auto node = execution.serial_order[i];
        REQUIRE(node < nodes);
        CHECK_FALSE(seen[node]);
        seen[node] = 1;
        position[node] = i;
    }
    CHECK(execution.serial_order.back() == execution.master_node);
    for (const auto value : seen) CHECK(value == 1);
    std::vector<std::uint8_t> slots(execution.port_count, 0);
    for (std::size_t i = 0; i < execution.nodes.size(); ++i) {
        const auto& node = execution.nodes[i];
        CHECK(node.predecessor_count == node.predecessors.size());
        for (const auto predecessor : node.predecessors) {
            REQUIRE(predecessor < nodes);
            CHECK(position[predecessor] < position[i]);
            CHECK(std::ranges::find(execution.nodes[predecessor].successors, static_cast<std::uint32_t>(i)) !=
                  execution.nodes[predecessor].successors.end());
        }
        for (const auto successor : node.successors) {
            REQUIRE(successor < nodes);
            CHECK(position[i] < position[successor]);
            CHECK(std::ranges::find(execution.nodes[successor].predecessors, static_cast<std::uint32_t>(i)) !=
                  execution.nodes[successor].predecessors.end());
        }
        CHECK(static_cast<std::uint32_t>(node.first_port) + node.port_count <= execution.port_count);
        for (const auto& input : node.inputs) {
            REQUIRE(input.node < nodes);
            const auto& producer = execution.nodes[input.node];
            REQUIRE(input.port < producer.port_count);
            CHECK(input.slot == producer.first_port + input.port);
            REQUIRE(input.slot < execution.port_count);
            CHECK_FALSE(slots[input.slot]);
            slots[input.slot] = 1;
        }
    }
    CHECK(std::ranges::find(slots, 0) == slots.end());
    if (mix.order.empty()) {
        for (std::size_t i = 0; i < mix.routes.size(); ++i) CHECK(execution.serial_order[i] == i);
        for (std::size_t g = 0; g < mix.groups.size(); ++g) {
            CHECK(execution.serial_order[mix.routes.size() + g] == mix.routes.size() + g);
            CHECK(execution.group_order[g] == g);
        }
    }
    // The execution plan must match the prepared mix for every route.
    CHECK(execution.nodes.size() == plan.tracks.size() + mix.groups.size() + 1);
    for (std::size_t c = 0; c < mix.routes.size(); ++c) {
        CHECK(execution.nodes[c].kind == MixNodeKind::track);
        CHECK(execution.nodes[c].index == c);
        CHECK(execution.nodes[c].port_count == 1 + mix.routes[c].sends.size());
        if (mix.routes[c].parent != no_channel) {
            CHECK(std::ranges::find(execution.nodes[mix.routes[c].parent].predecessors, static_cast<std::uint32_t>(c)) !=
                  execution.nodes[mix.routes[c].parent].predecessors.end());
        }
    }
    for (std::size_t g = 0; g < mix.groups.size(); ++g) {
        const auto index = mix.routes.size() + g;
        CHECK(execution.nodes[index].kind == MixNodeKind::group);
        CHECK(execution.nodes[index].index == g);
        CHECK(execution.nodes[index].port_count == 1);
        CHECK(std::ranges::find(execution.nodes[index].successors, execution.master_node) !=
              execution.nodes[index].successors.end());
    }
    CHECK(execution.nodes[execution.master_node].kind == MixNodeKind::master);
    CHECK(execution.nodes[execution.master_node].port_count == 0);
}

struct Comparison {
    bool ok{true};
    std::string reason;
};

Comparison compare_block(MixSide& a, MixSide& b, std::uint64_t frame, std::size_t count,
                         const MixRamp& ramp = {}) {
    const auto size = static_cast<std::size_t>(count);
    std::array<float, playback_block> al{}, ar{}, bl{}, br{};
    std::ranges::fill(a.peaks, StereoLevel{});
    std::ranges::fill(b.peaks, StereoLevel{});
    auto& sa = *a.scratch;
    auto& sb = *b.scratch;
    sa.outputs = a.outputs;
    sa.sources = a.sources;
    sb.outputs = b.outputs;
    sb.sources = b.sources;
    const bool va = mix_stereo(a.plan, a.mix, frame, std::span(al).first(size), std::span(ar).first(size), sa, a.peaks, ramp);
    const bool vb = mix_stereo_reference(b.plan, b.mix, frame, std::span(bl).first(size), std::span(br).first(size), sb, b.peaks, ramp);
    if (va != vb) return {false, "timing validity differs"};
    if (std::memcmp(al.data(), bl.data(), size * sizeof(float)) != 0) return {false, "left output differs"};
    if (std::memcmp(ar.data(), br.data(), size * sizeof(float)) != 0) return {false, "right output differs"};
    for (std::size_t i = 0; i < a.peaks.size(); ++i) {
        if (bits(a.peaks[i].left) != bits(b.peaks[i].left) || bits(a.peaks[i].right) != bits(b.peaks[i].right))
            return {false, "peak differs at " + std::to_string(i)};
    }
    for (std::size_t i = 0; i < a.outputs.size(); ++i) {
        for (std::size_t j = 0; j < playback_block; ++j) {
            if (bits(a.outputs[i].left[j]) != bits(b.outputs[i].left[j]) ||
                bits(a.outputs[i].right[j]) != bits(b.outputs[i].right[j]))
                return {false, "captured output differs at " + std::to_string(i)};
            if (bits(a.sources[i].left[j]) != bits(b.sources[i].left[j]) ||
                bits(a.sources[i].right[j]) != bits(b.sources[i].right[j]))
                return {false, "captured source differs at " + std::to_string(i)};
        }
    }
    return {};
}

struct ParityHarness {
    MixSide reference;
    MixSide compiled;
    std::uint64_t first{};
    std::uint64_t end{};
    std::uint32_t callback{};

    ParityHarness(const Project& project, bool offline, std::uint64_t start = 0, unsigned rate = gen_rate,
                  std::optional<Tick> until = {})
        : reference(prepare_side(project, offline, rate, until)), compiled(prepare_side(project, offline, rate, until)) {
        reference.scratch->callback = compiled.scratch->callback = callback;
        first = start;
        end = reference.plan.frames + reference.mix.latency;
    }

    Comparison run(std::size_t block, std::uint64_t start) {
        if (start != first) {
            if (compiled.mix.compensation) compiled.mix.compensation->reset();
            if (reference.mix.compensation) reference.mix.compensation->reset();
            reference.scratch->callback = compiled.scratch->callback = ++callback;
            first = start;
        }
        const auto resume = first;
        for (auto frame = start; frame < end;) {
            const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(block, end - frame));
            const auto result = compare_block(compiled, reference, frame, count);
            if (!result.ok) return result;
            frame += count;
        }
        first = resume;
        return {};
    }
};

struct Ids {
    std::uint64_t next{1};
    std::uint64_t get() { return next++; }
};

// Deterministic random valid project generator. Fixed seed for reproducible failures.
Project generate_project(std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    const auto pick = [&](int low, int high) {
        return std::uniform_int_distribution<int>(low, high)(rng);
    };
    const auto chance = [&](int percent) { return pick(0, 99) < percent; };
    Ids ids;
    std::uint64_t next_source = 1;

    Project project{"MixGenerated", 120'000, 1, {}};
    project.master_gain = pick(-1'200, 600);
    project.master_effects_bypass = chance(15);
    const auto content = hit_content();
    AudioAsset asset;
    asset.id = AudioAssetId{1};
    asset.name = "Hit";
    asset.metadata = content->metadata();
    asset.content = content;
    asset.issue = AssetAvailability::available;
    project.assets.push_back(std::move(asset));
    project.next_asset_id = 2;

    const auto group_count = chance(75) ? pick(1, 3) : 0;
    std::vector<Group> groups;
    for (int g = 0; g < group_count; ++g) {
        Group group;
        group.id = GroupId{ids.get()};
        group.name = "Group " + std::to_string(g);
        group.gain = pick(-1'800, 600);
        group.effects_bypass = chance(20);
        groups.push_back(std::move(group));
    }
    const auto group_id = [&](int index) { return groups[static_cast<std::size_t>(index)].id; };

    std::vector<TrackId> midi_tracks;
    TrackId key_source{};
    const auto add_region = [&](Track& track) {
        AudioRegion region;
        region.id = AudioRegionId{ids.get()};
        region.asset = asset.id;
        region.start = Tick{pick(0, 300)};
        region.frames = static_cast<std::uint64_t>(pick(80, 1200));
        region.offset = static_cast<std::uint64_t>(pick(0, static_cast<int>(2000 - region.frames)));
        region.fade_in = static_cast<std::uint64_t>(pick(0, static_cast<int>(region.frames / 3)));
        region.fade_out = static_cast<std::uint64_t>(pick(0, static_cast<int>(region.frames / 3)));
        region.gain = pick(-2'400, 300);
        region.take_gain = 0;
        region.muted = chance(12);
        region.reversed = chance(30);
        track.regions.push_back(region);
    };
    const auto add_midi = [&](Track& track, const std::string& instrument) {
        track.instrument = catalog().defaults(instrument);
        MidiSource source;
        source.id = SourceId{next_source++};
        source.name = "Source";
        const auto length = pick(1, 4) == 1 ? 120 : (pick(1, 3) == 1 ? 240 : 480);
        source.length = Tick{length};
        const auto notes = pick(1, 3);
        for (int n = 0; n < notes; ++n) {
            const auto at = pick(0, length - 1);
            const auto duration = pick(1, std::min(120, length - at));
            Note note;
            note.id = NoteId{ids.get()};
            note.data = {Tick{at}, Tick{duration}, static_cast<unsigned>(pick(36, 84)), static_cast<unsigned>(pick(20, 127))};
            source.notes.push_back(note);
        }
        std::ranges::sort(source.notes, {}, [](const Note& note) { return std::tie(note.data.start.value, note.id.value); });
        const auto clip_start = pick(0, std::max(0, 480 - length));
        MidiClip clip;
        clip.id = ClipId{ids.get()};
        clip.name = "Clip";
        clip.start = Tick{clip_start};
        clip.length = Tick{length};
        clip.source = source.id;
        track.clips.push_back(clip);
        project.sources.push_back(std::move(source));
        midi_tracks.push_back(track.id);
    };
    std::function<void(std::optional<std::size_t>, int)> make_track;
    make_track = [&](std::optional<std::size_t> parent_index, int depth) -> void {
        Track track;
        track.id = TrackId{ids.get()};
        track.name = "Track " + std::to_string(track.id.value);
        track.mix.gain = pick(-1'200, 600);
        track.mix.pan = pick(-1'000, 1'000);
        track.mix.mute = chance(10);
        track.mix.inverted = chance(25);
        track.effects_bypass = chance(15);
        if (parent_index) {
            track.parent = project.tracks[*parent_index].id;
            if (chance(70)) track.output = GroupId{track.parent.value};
            else if (!groups.empty() && chance(50)) track.output = group_id(pick(0, group_count - 1));
        } else if (!groups.empty() && chance(55)) {
            track.output = group_id(pick(0, group_count - 1));
        }
        const bool is_key_source = !key_source.value && project.tracks.empty();
        if (is_key_source) {
            track.parent = {};
            track.output = {};
        }
        if (is_key_source || chance(60)) {
            const auto instrument = pick(0, 2) == 0 ? "kj.reference-sine" : "kj.poly-synth";
            add_midi(track, instrument);
        }
        if (is_key_source || chance(45)) add_region(track);
        project.tracks.push_back(std::move(track));
        if (is_key_source) key_source = project.tracks.back().id;
        const auto index = project.tracks.size() - 1;
        if (!is_key_source && depth < 2) {
            const auto children = chance(45) ? pick(1, 2) : 0;
            for (int c = 0; c < children && project.tracks.size() < 7; ++c) make_track(index, depth + 1);
        }
    };

    make_track(std::nullopt, 0);
    const auto roots = pick(1, 2);
    for (int r = 0; r < roots && project.tracks.size() < 7; ++r) make_track(std::nullopt, 0);

    for (auto& track : project.tracks) {
        if (track.id.value == key_source.value) continue;
        if (!groups.empty()) {
            std::vector<int> order(groups.size());
            for (std::size_t i = 0; i < order.size(); ++i) order[i] = static_cast<int>(i);
            std::shuffle(order.begin(), order.end(), rng);
            const auto count = std::min<int>(pick(0, 2), static_cast<int>(groups.size()));
            for (int k = 0; k < count; ++k) {
                Send send;
                send.id = SendId{ids.get()};
                send.destination = group_id(order[static_cast<std::size_t>(k)]);
                send.gain = pick(-3'000, 0);
                send.pre = chance(50);
                send.enabled = chance(85);
                track.sends.push_back(send);
            }
        }
        if (chance(45)) {
            Automation lane;
            lane.parameter = "gain";
            const auto count = pick(1, 3);
            for (int i = 0; i < count; ++i) lane.points.push_back({Tick{i == 0 ? 0 : pick(1, 1) + i * pick(1, 150)}, pick(-4'000, 600), 0});
            std::ranges::sort(lane.points, {}, [](const AutomationPoint& point) { return point.at.value; });
            for (std::size_t i = 1; i < lane.points.size(); ++i)
                if (lane.points[i].at.value <= lane.points[i - 1].at.value) lane.points[i].at = Tick{lane.points[i - 1].at.value + 1};
            track.automation.push_back(std::move(lane));
        }
        if (chance(30)) {
            Automation lane;
            lane.parameter = "pan";
            lane.points.push_back({{0}, pick(-1'000, 1'000), 0});
            if (chance(50)) lane.points.push_back({Tick{pick(100, 700)}, pick(-1'000, 1'000), 0});
            std::ranges::sort(lane.points, {}, [](const AutomationPoint& point) { return point.at.value; });
            track.automation.push_back(std::move(lane));
        }
    }

    const std::array<std::string_view, 10> insert_types{
        "kj.drive", "kj.compressor", "kj.gate", "kj.filter", "test.lat3", "test.lat5", "test.lat19", "test.lat37", "test.key", "test.notes"};
    const auto add_inserts = [&](std::vector<Insert>& chain, std::uint64_t owner, bool allow_key) {
        const auto count = pick(0, 2);
        for (int i = 0; i < count && chain.size() < max_chain; ++i) {
            const auto type = insert_types[static_cast<std::size_t>(pick(0, static_cast<int>(insert_types.size()) - 1))];
            Insert insert;
            insert.id = SlotId{ids.get()};
            insert.type = std::string(type);
            insert.bypass = chance(20);
            if (type == "kj.drive") {
                insert.value = pick(-2'000, 2'000);
                chain.push_back(std::move(insert));
                continue;
            }
            insert.state = catalog().effect_defaults(type);
            if (allow_key && type != "kj.drive" && chance(35)) insert.key = {key_source.value, chance(50)};
            if (type == "test.notes" && !midi_tracks.empty() && chance(75))
                insert.notes = midi_tracks[static_cast<std::size_t>(pick(0, static_cast<int>(midi_tracks.size()) - 1))];
            (void)owner;
            chain.push_back(std::move(insert));
        }
    };
    for (auto& track : project.tracks)
        add_inserts(track.inserts, track.id.value, track.id.value != key_source.value);
    for (auto& group : groups) add_inserts(group.inserts, group.id.value, true);
    add_inserts(project.master_inserts, 0, true);
    // A notes effect committed before the first MIDI track exists is not useful; assign one now when needed.
    const auto fix_notes = [&](Track& track) {
        for (auto& insert : track.inserts)
            if (insert.type == "test.notes" && !insert.notes.value && !midi_tracks.empty())
                insert.notes = midi_tracks.front();
    };
    for (auto& track : project.tracks) fix_notes(track);
    for (auto& group : groups)
        for (auto& insert : group.inserts)
            if (insert.type == "test.notes" && !insert.notes.value && !midi_tracks.empty()) insert.notes = midi_tracks.front();
    for (auto& insert : project.master_inserts)
        if (insert.type == "test.notes" && !insert.notes.value && !midi_tracks.empty()) insert.notes = midi_tracks.front();

    for (auto& group : groups) {
        if (chance(40)) {
            Automation lane;
            lane.parameter = "gain";
            lane.points.push_back({{0}, pick(-3'000, 600), 0});
            if (chance(50)) lane.points.push_back({Tick{pick(80, 500)}, pick(-3'000, 600), 0});
            group.automation.push_back(std::move(lane));
        }
    }
    if (chance(40)) {
        Automation lane;
        lane.parameter = "gain";
        lane.points.push_back({{0}, pick(-3'000, 600), 0});
        if (chance(50)) lane.points.push_back({Tick{pick(80, 500)}, pick(-3'000, 600), 0});
        project.master_automation.push_back(std::move(lane));
    }
    if (!project.tracks.empty() && chance(25)) {
        const auto solo = static_cast<std::size_t>(pick(0, static_cast<int>(project.tracks.size()) - 1));
        project.tracks[solo].mix.solo = true;
    }
    project.groups = std::move(groups);
    project.next_id = ids.next;
    project.next_source_id = next_source;
    project.next_asset_id = 2;
    validate(project);
    return project;
}

void compare_project(const Project& project, bool offline, std::size_t block, std::uint64_t start = 0) {
    REQUIRE(project.tracks.size() < playback_max_tracks);
    const auto plan = prepare_playback(project, gen_rate, catalog(), {}, offline);
    const auto mix = prepare_mix(project, plan, true);
    REQUIRE(mix.execution);
    check_execution_plan(*mix.execution, mix, plan);
    ParityHarness harness(project, offline, start);
    const auto result = harness.run(block, start);
    if (!result.ok)
        FAIL("Generated project mismatch: " << result.reason << " block " << block << " start " << start);
}

const std::vector<std::pair<std::string, Project>> fixture_cases() {
    std::vector<std::pair<std::string, Project>> cases;
    const auto dir = fs::path(KJ_FIXTURES_DIR);
    for (const auto& entry : fs::directory_iterator(dir)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".kj") continue;
        try { cases.emplace_back(entry.path().filename().string(), load_project(entry.path())); }
        catch (const Error&) {}
    }
    for (const auto& relative : {"after-hours/after-hours.kj", "yard-signal/yard-signal.kj"}) {
        const auto file = dir / relative;
        if (fs::exists(file)) {
            try { cases.emplace_back(relative, load_project(file)); }
            catch (const Error&) {}
        }
    }
    return cases;
}

} // namespace

TEST_CASE("Compiled execution plan holds nodes, dependencies, predecessors and ordered sum inputs", "[unit][audio]") {
    Project project{"Plan", 120'000, 8, {}};
    project.sources.push_back({{1}, "Pulse", {480}, {{{2}, {{0}, {240}, 60, 100}}}});
    project.groups.push_back({{3}, "Bus", 0});
    Track parent{{4}, "Parent", {}, catalog().defaults("kj.reference-sine")};
    Track child{{5}, "Child", {{{6}, "ChildClip", {0}, {480}, {1}}}, catalog().defaults("kj.reference-sine")};
    child.parent = parent.id;
    child.output = GroupId{parent.id.value};
    Track delayed{{7}, "Delayed", {{{8}, "DelayedClip", {0}, {480}, {1}}}, catalog().defaults("kj.reference-sine")};
    delayed.output = {3};
    delayed.sends.push_back({{9}, {3}, 0, false, true});
    delayed.inserts.push_back({{10}, "test.lat19", 0, false, catalog().effect_defaults("test.lat19")});
    Track other{{11}, "Other", {{{12}, "OtherClip", {0}, {480}, {1}}}, catalog().defaults("kj.reference-sine")};
    other.output = {3};
    other.inserts.push_back({{13}, "test.lat37", 0, false, catalog().effect_defaults("test.lat37")});
    project.tracks = {parent, child, delayed, other};
    project.next_id = 14;
    project.next_source_id = 2;
    validate(project);
    const auto plan = prepare_playback(project, gen_rate, catalog(), {}, true);
    const auto mix = prepare_mix(project, plan, true);
    REQUIRE(mix.execution);
    const auto& execution = *mix.execution;
    check_execution_plan(execution, mix, plan);
    // The delayed track's main and send both target group 3: serial order is send then main.
    const auto group = mix.routes.size();
    REQUIRE(group < execution.nodes.size());
    std::vector<std::uint32_t> group_order;
    for (const auto& input : execution.nodes[group].inputs) {
        if (input.node == 2) group_order.push_back(input.port);
    }
    REQUIRE(group_order.size() == 2);
    CHECK(group_order[0] == 1);
    CHECK(group_order[1] == 0);
    // The folder parent depends on its child and sums the child's main output.
    const auto parent_node = std::size_t{0};
    const auto child_node = std::size_t{1};
    CHECK(std::ranges::find(execution.nodes[parent_node].predecessors, static_cast<std::uint32_t>(child_node)) !=
          execution.nodes[parent_node].predecessors.end());
    REQUIRE_FALSE(execution.nodes[parent_node].inputs.empty());
    CHECK(execution.nodes[parent_node].inputs.front().node == child_node);
    CHECK(execution.nodes[parent_node].inputs.front().port == 0);
}

TEST_CASE("Compiled mix matches the serial reference on every fixture bit for bit", "[unit][audio][mix-execution]") {
    auto cases = fixture_cases();
    REQUIRE(cases.size() >= 7);
    for (const auto& [name, project] : cases) {
        INFO("Fixture " << name);
        const auto offline = true;
        constexpr std::size_t block = 64;
        constexpr unsigned rate = 8'000;
        constexpr Tick until{3840};
        const auto plan = prepare_playback(project, rate, catalog(), {}, offline, nullptr, {}, until);
        const auto mix = prepare_mix(project, plan, true);
        REQUIRE(mix.execution);
        check_execution_plan(*mix.execution, mix, plan);
        // Generated projects cover blocks 1, 7, 64 and 256; every fixture compares a short window bit for bit.
        ParityHarness harness(project, offline, 0, rate, until);
        const auto result = harness.run(block, 0);
        if (!result.ok) FAIL("Fixture mismatch: " << result.reason << " block " << block);
    }
}

TEST_CASE("One thousand generated projects match the serial reference bit for bit", "[unit][audio][mix-execution]") {
    constexpr int projects = 1000;
    // Block 1 is covered by the seek test below; the thousand-project sweep spends its samples on 7, 64 and 256.
    const std::array<std::size_t, 4> blocks{7, 64, 256, 256};
    for (int index = 0; index < projects; ++index) {
        const auto seed = 0x9e3779b97f4a7c15ULL ^ static_cast<std::uint64_t>(index * 2654435761ULL + 17);
        const auto project = generate_project(seed);
        const auto offline = (index % 2) == 0;
        const auto block = blocks[static_cast<std::size_t>(index) % blocks.size()];
        INFO("Generated project " << index << " seed " << seed << " block " << block << " offline " << offline);
        try {
            compare_project(project, offline, block);
        } catch (const Error& error) {
            FAIL("Generator or mix failed: " << error.what());
        }
    }
}

TEST_CASE("Generated projects stay identical across seeks and block sizes", "[unit][audio][mix-execution]") {
    for (int index = 0; index < 60; ++index) {
        const auto seed = 0x123456789abcdef0ULL + static_cast<std::uint64_t>(index);
        const auto project = generate_project(seed);
        const auto plan = prepare_playback(project, gen_rate, catalog(), {}, true);
        const auto end = plan.frames;
        const auto block = static_cast<std::size_t>(std::array{1, 7, 64, 256}[static_cast<std::size_t>(index) % 4]);
        const auto start = (index % 3 == 0) ? (end / 3) : std::uint64_t{0};
        INFO("Seek project " << index << " seed " << seed << " block " << block << " start " << start);
        compare_project(project, (index % 2) == 0, block, start);
    }
}

TEST_CASE("Compiled mix preserves effect taps bit for bit", "[unit][audio][mix-execution]") {
    const auto project = [] {
        Project p{"Tap", 120'000, 9, {}};
        p.sources.push_back({{1}, "Source", {480}, {{{2}, {{0}, {240}, 60, 100}}}});
        p.groups.push_back({{3}, "Bus", -200});
        Track a{{4}, "A", {{{5}, "Clip A", {0}, {480}, {1}}}, catalog().defaults("kj.reference-sine")};
        a.output = {3};
        a.inserts.push_back({{6}, "test.lat5", 0, false, catalog().effect_defaults("test.lat5")});
        Track b{{7}, "B", {{{8}, "Clip B", {0}, {480}, {1}}}, catalog().defaults("kj.poly-synth")};
        b.output = {3};
        p.tracks = {a, b};
        p.next_id = 9;
        p.next_source_id = 2;
        validate(p);
        return p;
    }();
    auto compiled = prepare_side(project, true);
    auto reference = prepare_side(project, true);
    REQUIRE(compiled.mix.routes.size() == 2);
    REQUIRE(compiled.mix.routes[0].chain.size() == 1);
    auto tap_compiled = std::make_unique<EffectTap>();
    auto tap_reference = std::make_unique<EffectTap>();
    tap_compiled->slot = tap_reference->slot = compiled.mix.routes[0].chain[0].slot.value;
    tap_compiled->channel = tap_reference->channel = compiled.plan.tracks[1].value;
    std::vector<float> tc_l, tc_r, tr_l, tr_r, oc_l, oc_r, or_l, or_r;
    const auto end = compiled.plan.frames + compiled.mix.latency;
    for (auto frame = std::uint64_t{0}; frame < end;) {
        const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(31, end - frame));
        std::array<float, playback_block> al{}, ar{}, bl{}, br{};
        std::ranges::fill(compiled.peaks, StereoLevel{});
        std::ranges::fill(reference.peaks, StereoLevel{});
        compiled.scratch->outputs = compiled.outputs;
        compiled.scratch->sources = compiled.sources;
        reference.scratch->outputs = reference.outputs;
        reference.scratch->sources = reference.sources;
        REQUIRE(mix_stereo(compiled.plan, compiled.mix, frame, std::span(al).first(count), std::span(ar).first(count),
                           *compiled.scratch, compiled.peaks, {}, tap_compiled.get()));
        REQUIRE(mix_stereo_reference(reference.plan, reference.mix, frame, std::span(bl).first(count),
                                     std::span(br).first(count), *reference.scratch, reference.peaks, {}, tap_reference.get()));
        CHECK(std::memcmp(al.data(), bl.data(), count * sizeof(float)) == 0);
        CHECK(std::memcmp(ar.data(), br.data(), count * sizeof(float)) == 0);
        const auto read_tap = [](EffectTap& tap, std::vector<float>& sl, std::vector<float>& sr, std::vector<float>& ol,
                                 std::vector<float>& or_) {
            const std::array<AudioTap*, 2> sources{static_cast<AudioTap*>(&tap), &tap.other};
            for (std::size_t index = 0; index < sources.size(); ++index) {
                auto* source = sources[index];
                std::array<float, 64> l{}, r{};
                for (;;) {
                    const auto got = source->read(l, r);
                    if (!got) break;
                    auto& dl = index == 0 ? sl : ol;
                    auto& dr = index == 0 ? sr : or_;
                    dl.insert(dl.end(), l.begin(), l.begin() + static_cast<std::ptrdiff_t>(got));
                    dr.insert(dr.end(), r.begin(), r.begin() + static_cast<std::ptrdiff_t>(got));
                }
            }
        };
        read_tap(*tap_compiled, tc_l, tc_r, oc_l, oc_r);
        read_tap(*tap_reference, tr_l, tr_r, or_l, or_r);
        frame += count;
    }
    CHECK(tc_l.size() == tr_l.size());
    CHECK(oc_l.size() == or_l.size());
    CHECK(std::memcmp(tc_l.data(), tr_l.data(), tc_l.size() * sizeof(float)) == 0);
    CHECK(std::memcmp(tc_r.data(), tr_r.data(), tc_r.size() * sizeof(float)) == 0);
    CHECK(std::memcmp(oc_l.data(), or_l.data(), oc_l.size() * sizeof(float)) == 0);
    CHECK(std::memcmp(oc_r.data(), or_r.data(), oc_r.size() * sizeof(float)) == 0);
}

TEST_CASE("Compiled mix interpolates ramps exactly like the reference", "[unit][audio][mix-execution]") {
    const auto project = generate_project(0x51a7e5ULL);
    auto compiled = prepare_side(project, true);
    auto reference = prepare_side(project, true);
    const auto channels = compiled.mix.routes.size();
    const auto groups = compiled.mix.groups.size();
    std::vector<StereoLevel> from(channels);
    std::vector<SendLevel> sends(channels * max_sends);
    std::vector<float> group_from(groups);
    std::vector<float> polarity(channels);
    std::vector<float> effects(channels + groups + 1);
    for (std::size_t i = 0; i < channels; ++i) {
        from[i] = {0.25f + 0.01f * static_cast<float>(i), 0.5f};
        polarity[i] = (i % 3) == 0 ? 1.0f : -0.5f;
    }
    for (std::size_t i = 0; i < sends.size(); ++i)
        sends[i] = {static_cast<float>(i % 3) * 0.25f, static_cast<float>(i % 2) * 0.125f};
    for (std::size_t i = 0; i < groups; ++i) group_from[i] = 0.25f + 0.05f * static_cast<float>(i);
    for (std::size_t i = 0; i < effects.size(); ++i) effects[i] = (i % 4) == 0 ? 0.0f : 1.0f;
    MixRamp ramp;
    ramp.from = from;
    ramp.master_from = 0.75f;
    ramp.elapsed = 0;
    ramp.duration = 128;
    ramp.sends_from = sends;
    ramp.groups_from = group_from;
    ramp.preview = {LevelPreview::Target::track_gain, 0, -600};
    ramp.polarity_from = polarity;
    ramp.effects_from = effects;
    if (!compiled.plan.regions.empty()) {
        const auto& item = compiled.plan.regions.front();
        ramp.item = {0, item.gain, item.gain};
    }
    const auto end = compiled.plan.frames + compiled.mix.latency;
    for (auto frame = std::uint64_t{0}; frame < end;) {
        const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(37, end - frame));
        const auto result = compare_block(compiled, reference, frame, count, ramp);
        if (!result.ok) FAIL("Ramp mismatch: " << result.reason << " frame " << frame);
        frame += count;
        ramp.elapsed = std::min(ramp.duration, ramp.elapsed + static_cast<unsigned>(count));
    }
}

TEST_CASE("Reference and compiled serial mix speed", "[.mix-speed]") {
    const auto project = generate_project(0x9e3779b97f4a7c15ULL);
    auto compiled = prepare_side(project, true);
    auto reference = prepare_side(project, true);
    const auto end = compiled.plan.frames + compiled.mix.latency;
    const auto play = [&](MixSide& side, bool use_reference) {
        std::array<float, playback_block> l{}, r{};
        for (auto frame = std::uint64_t{0}; frame < end;) {
            const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(playback_block, end - frame));
            side.scratch->outputs = side.outputs;
            side.scratch->sources = side.sources;
            std::ranges::fill(side.peaks, StereoLevel{});
            if (use_reference)
                mix_stereo_reference(side.plan, side.mix, frame, std::span(l).first(count), std::span(r).first(count),
                                     *side.scratch, side.peaks);
            else
                mix_stereo(side.plan, side.mix, frame, std::span(l).first(count), std::span(r).first(count),
                           *side.scratch, side.peaks);
            frame += count;
        }
    };
    for (int i = 0; i < 3; ++i) {
        play(compiled, false);
        play(reference, true);
    }
    const auto measure = [&](MixSide& side, bool use_reference) {
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < 20; ++i) play(side, use_reference);
        return std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
    };
    double compiled_best = 1e30, reference_best = 1e30;
    for (int round = 0; round < 5; ++round) {
        const auto a = measure(compiled, false);
        const auto b = measure(reference, true);
        compiled_best = std::min(compiled_best, a);
        reference_best = std::min(reference_best, b);
        std::printf("round %d compiled %.0f ns reference %.0f ns ratio %.4f\n", round, a, b, a / b);
    }
    std::printf("best compiled %.0f ns reference %.0f ns ratio %.4f\n", compiled_best, reference_best,
                compiled_best / reference_best);
    CHECK(compiled_best <= reference_best * 1.02);
}

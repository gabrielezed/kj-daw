// MIX-002 transport epochs with deterministic fakes (ADR-031 phase 1): owner-thread history
// clears, held silent output, compensated warm-up and no stale tails after a seek.
#include "transport/Transport.hpp"
#include <kj/asset_media.hpp>
#include <kj/session.hpp>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <thread>

namespace {
using namespace kj;
namespace fs = std::filesystem;

std::thread::id owner;
std::atomic<int> clears{}, foreign_clears{};
std::atomic<unsigned> reported{300}; // Latency the running plug-in reports now.

// A fixed delay whose history can only be cleared on the host owner, like a hosted VST3.
class OwnerDelay final : public RetainedProcessor {
public:
    explicit OwnerDelay(unsigned frames) : left(frames), right(frames) {}
    ProcessorTiming activate() override { return {static_cast<unsigned>(left.size()), 0}; }
    bool timing_changed() const noexcept override { return reported.load() != left.size(); }
    void reset() noexcept override {} // Notes only. Leaves the delay history in place.
    void clear() override {
        if (std::this_thread::get_id() != owner) ++foreign_clears;
        std::ranges::fill(left, 0.0f);
        std::ranges::fill(right, 0.0f);
        ++clears;
    }
    void process(ProcessorContext, std::span<const ProcessorEvent>, std::span<float> l, std::span<float> r) noexcept override {
        for (std::size_t i = 0; i < l.size(); ++i) {
            std::swap(l[i], left[position]);
            std::swap(r[i], right[position]);
            position = (position + 1) % left.size();
        }
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }

private:
    std::vector<float> left, right;
    std::size_t position{};
};

std::shared_ptr<const AudioAssetContent> impulse(std::uint32_t frames, std::uint32_t at, const fs::path& folder, bool hold = false) {
    const auto path = folder / ("compensation-" + std::to_string(std::random_device{}()) + ".wav");
    const std::uint32_t data = frames * 2;
    std::vector<std::uint8_t> bytes{'R','I','F','F'};
    const auto u32 = [&](std::uint32_t v) { for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<std::uint8_t>(v >> (8 * i))); };
    const auto u16 = [&](std::uint16_t v) { bytes.push_back(static_cast<std::uint8_t>(v)); bytes.push_back(static_cast<std::uint8_t>(v >> 8)); };
    u32(36 + data);
    for (char c : std::string("WAVEfmt ")) bytes.push_back(static_cast<std::uint8_t>(c));
    u32(16); u16(1); u16(1); u32(8000); u32(16000); u16(2); u16(16);
    for (char c : std::string("data")) bytes.push_back(static_cast<std::uint8_t>(c));
    u32(data);
    for (std::uint32_t n = 0; n < frames; ++n) u16(hold || n == at ? std::uint16_t{16384} : std::uint16_t{0});
    {
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    auto content = AssetMedia::import(path);
    std::error_code ignored;
    fs::remove(path, ignored);
    return content;
}

struct Failure { std::string what; };
void require(bool condition, const std::string& what) { if (!condition) throw Failure{what}; }


// #124: every dragged level is heard before it commits, also on automated channels.
void verify_level_preview() {
    DeviceCatalog catalog{std::span<const InstrumentProvider* const>{}, {}};
    Session session(Project{"Levels", 120'000, 1, {}}, catalog);
    auto state = session.commit(0, std::array<Command, 4>{
        AdmitAudioAsset{"Hold", impulse(16000, 0, fs::temp_directory_path(), true)}, AddTrack{"A"}, AddGroup{"Bus"}, AddGroup{"Send"}}).state;
    const auto track = state.project->tracks[0].id;
    const auto bus = state.project->groups[0].id, send = state.project->groups[1].id;
    state = session.commit(state.revision, std::array<Command, 5>{
        SetTrackAudio{track, {1}, {0}}, SetOutput{track, bus}, SetSend{track, send, silent_gain},
        SetAutomation{0, {}, "gain", {{{0}, -600}}}, SetAutomation{track.value, {}, "gain", {{{0}, -600}}}}).state;

    ui::Transport transport(catalog);
    transport.verify_device(8000, 64);
    transport.update(state.project);
    require(transport.plan_ready() && transport.start_playback() == TransportError::none, "The level preview plan did not start");
    std::array<float, 64> left{}, right{};
    float previous = 0;
    const auto settle = [&] {
        // The ramp takes 5 ms, less than one callback.
        for (int i = 0; i < 2; ++i) {
            transport.verify_callback(left, right);
            for (const auto sample : left) {
                require(std::abs(sample - previous) < 0.02f || previous == 0.0f, "A level change clicked");
                previous = sample;
            }
        }
        return std::pair{left.back(), right.back()};
    };
    const auto near = [](float a, float b) { return std::abs(a - b) < 1e-3f; };
    const auto base = settle().first;
    require(near(base, 0.5f * std::pow(10.0f, -0.6f)), "Automation did not reach the output");
    const auto half = std::pow(10.0f, -0.3f);
    const auto drag = [&](const Command& edit, float expected, const std::string& name) {
        transport.preview_level(edit);
        require(near(settle().first, expected), name + " drag was not heard");
        transport.end_level_preview();
        require(near(settle().first, base), name + " did not return after a cancelled drag");
    };
    drag(SetMasterGain{-600}, base * half, "Master");
    drag(SetGroupGain{bus, -600}, base * half, "Group");
    drag(SetTrackGain{track, -600}, base * half, "Track");
    drag(SetTrackPan{track, 500}, base * 0.5f, "Pan");
    drag(SetSendGain{state.project->tracks[0].sends.at(0).id, -600}, base * (1 + half), "Send");
    drag(SetMasterGain{silent_gain}, 0, "Silent master");
    const auto item = state.project->tracks[0].regions.at(0).id;
    drag(SetRegionProperties{item, -600, false, false, 0}, base * half, "Item gain");
    drag(SetRegionProperties{item, silent_gain, false, false, 0}, 0, "Silent item");

    // The committed value takes over from the preview without a jump back.
    const Command edit = SetMasterGain{-600};
    transport.preview_level(edit);
    settle();
    state = session.commit(state.revision, std::span(&edit, 1)).state;
    transport.update(state.project);
    transport.end_level_preview();
    for (int i = 0; i < 4; ++i) {
        transport.verify_callback(left, right);
        require(std::ranges::all_of(left, [&](float v) { return near(v, base * half); }), "Committing a drag moved the level");
    }
    const auto play_through = [&](std::initializer_list<Command> edits, const Command& moved, float expected, const std::string& name) {
        transport.preview_level(moved);
        settle();
        state = session.commit(state.revision, std::vector<Command>(edits)).state;
        transport.update(state.project);
        transport.end_level_preview();
        for (int i = 0; i < 4; ++i) settle();
        require(near(settle().first, expected), name);
    };
    const Command quieter = SetRegionProperties{item, -600, false, false, 0};
    play_through({quieter}, quieter, base * half * half, "The committed item gain is not heard");
    // The gain of the take stays in the preview, and a muted item stays silent.
    const Command unity = SetRegionProperties{item, 0, false, false, 0}, muted = SetRegionProperties{item, 0, true, false, 0};
    play_through({SetTakeGain{item, -600}, unity}, quieter, base * half * half, "The take gain is lost");
    transport.preview_level(quieter);
    require(near(settle().first, base * half * half * half), "The item preview ignored the take gain");
    transport.end_level_preview();
    settle();
    play_through({muted}, SetRegionProperties{item, silent_gain, false, false, 0}, 0, "A muted item is heard");
    transport.preview_level(unity);
    require(settle().first == 0.0f, "Dragging the gain of a muted item made it audible");
    transport.end_level_preview();
    play_through({SetTakeGain{item, 0}, unity}, unity, base * half, "The item did not return");
    transport.stop();

    // Auditions play through the master fader and follow the volume automation only on request.
    const auto& asset = state.project->assets.front();
    const auto audition = [&] {
        require(transport.audition_asset(asset), "The audition did not start");
        for (int i = 0; i < 8; ++i) transport.verify_callback(left, right);
        return left.back();
    };
    const auto heard = audition();
    require(heard > 0.05f, "The audition is silent");
    transport.follow_automation(true);
    require(near(audition(), heard * half), "The audition did not follow the master automation");
    transport.follow_automation(false);
    require(near(audition(), heard), "The audition kept following the automation");
    transport.preview_level(SetMasterGain{silent_gain});
    for (int i = 0; i < 2; ++i) transport.verify_callback(left, right);
    require(left.back() == 0.0f && right.back() == 0.0f, "The audition bypassed the master fader");
    transport.end_level_preview();
    transport.cancel_audition();
}

} // namespace

int verify_compensation() {
    using namespace kj;
    owner = std::this_thread::get_id();
    try {
        verify_level_preview();
        auto provider = std::make_shared<InstrumentProvider>();
        provider->id = "verify.owner-delay";
        provider->name = "Owner delay";
        provider->schema = 1;
        provider->affinity = {false, false, false, false, false, true};
        provider->create_processor = [](const DeviceState&, ProcessorSetup) { return std::make_unique<OwnerDelay>(reported.load()); };
        DeviceCatalog catalog{std::span<const InstrumentProvider* const>{}, {}};
        catalog.admit_effect(provider);

        // A and B play the same impulse at frame 10. A carries 300 frames of latency.
        Session session(Project{"Compensation", 120'000, 1, {}}, catalog);
        auto state = session.commit(0, std::array<Command, 3>{
            AdmitAudioAsset{"Hit", impulse(2000, 10, fs::temp_directory_path())}, AddTrack{"A"}, AddTrack{"B"}}).state;
        const auto a = state.project->tracks[0].id, b = state.project->tracks[1].id;
        state = session.commit(state.revision, std::array<Command, 3>{SetTrackAudio{a, {1}, {0}}, SetTrackAudio{b, {1}, {0}},
                                                                      AddInsert{a.value, "verify.owner-delay", 0}}).state;
        const auto project = state.project;

        ui::Transport transport(catalog);
        transport.verify_device(8000, 64);
        for (int i = 0; i < 400 && !transport.plan_ready(); ++i) {
            transport.update(project);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        require(transport.plan_ready(), "The compensated plan was not prepared");
        const auto report = transport.latency_report();
        require(report.available && report.latency == 300 && report.inserts.size() == 1 && report.inserts[0].latency == 300,
                "Latency report does not show 300 frames on the insert");
        require(report.tracks.size() == 2 && report.tracks[1].output_delay == 300 && report.tracks[0].output_delay == 0,
                "The dry track edge is not delayed by 300 frames");

        std::array<float, 64> left{}, right{};
        std::vector<float> stream;
        const auto run = [&](int callbacks) {
            for (int i = 0; i < callbacks; ++i) {
                transport.verify_callback(left, right);
                stream.insert(stream.end(), left.begin(), left.end());
            }
        };

        const auto hold = [&](int expected) {
            stream.clear();
            run(1);
            require(std::string(transport.latency_status().state) == "clearing", "A new epoch did not hold for the owner clear");
            require(std::ranges::all_of(stream, [](float v) { return v == 0.0f; }), "Held output was not silent");
            transport.update(project);
            require(clears == expected && foreign_clears == 0, "History was not cleared exactly once on the owner thread");
        };
        const TempoIndex timing{project->tempos, 8000};

        // Play: the first callback requests an owner clear and holds silent output and the cursor.
        require(transport.start_playback() == TransportError::none, "Playback did not start");
        hold(1);
        require(transport.position().value == 0, "The cursor moved while holding");

        // After 128 frames both impulses sit inside A's plug-in and B's delay line, not yet presented.
        // A seek must discard them: nothing is heard afterwards because the region has no later hit.
        run(2);
        require(std::string(transport.latency_status().state) == "warming", "Compensation warm-up is not reported");
        transport.seek(timing.tick({400}));
        hold(2);
        stream.clear();
        run(20);
        require(std::ranges::all_of(stream, [](float v) { return v == 0.0f; }), "A stale tail survived the seek");

        // Restart from zero: warm-up discards D frames, then both paths arrive together at frame 10.
        transport.seek({});
        hold(3);
        stream.clear();
        run(4);
        require(std::string(transport.latency_status().state) == "warming", "Compensation warm-up is not reported");
        run(4);
        require(std::string(transport.latency_status().state) == "presenting", "Compensated playback is not presenting");
        const auto first = std::ranges::find_if(stream, [](float v) { return std::abs(v) > 1e-6f; });
        require(first != stream.end() && first - stream.begin() == 310, "The aligned impulse did not arrive at D + 10");
        require(std::ranges::count_if(stream, [](float v) { return std::abs(v) > 1e-6f; }) == 1,
                "The compensated paths did not sum into a single impulse");
        require(transport.position().value > 0, "The presented cursor did not advance");

        // The plug-in changes its latency while playing: the block is suppressed, playback stops and the
        // plan is rebuilt from a fresh instance with the new delay.
        reported = 200;
        stream.clear();
        run(1);
        require(std::ranges::all_of(stream, [](float v) { return v == 0.0f; }), "The block with a stale delay was not suppressed");
        require(transport.latency_status().timing_faults == 1, "The timing change was not counted");
        for (int i = 0; i < 400 && (transport.observation().mode == TransportMode::playing || !transport.plan_ready() ||
                                    transport.latency_report().latency != 200); ++i) {
            transport.update(project);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        require(transport.observation().mode != TransportMode::playing, "Playback continued after a timing change");
        require(transport.latency_report().latency == 200, "The compensation was not rebuilt with the new latency");
        require(transport.error().contains("latency"), "The timing change was not reported");
        std::cout << "PASS compensation transport: D=300, owner clears " << clears.load() << ", aligned impulse at 310, timing change rebuilt D=200\n";
        transport.stop();
        transport.begin_shutdown();
        for (int i = 0; i < 400 && !transport.drained(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        return 0;
    } catch (const Failure& failure) {
        std::cerr << "FAIL compensation transport: " << failure.what << '\n';
    } catch (const std::exception& error) {
        std::cerr << "FAIL compensation transport: " << error.what() << '\n';
    }
    return 1;
}

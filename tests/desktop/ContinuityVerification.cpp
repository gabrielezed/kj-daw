// ADR-065: editing an instrument in place while the transport plays it. Runs the real transport without an audio device.
#include "transport/Transport.hpp"
#include <kj/asset_media.hpp>
#include <kj/composition.hpp>
#include <kj/mix_comparison.hpp>
#include <kj/session.hpp>

#include <cmath>
#include <functional>
#include <iostream>
#include <mutex>
#include <random>
#include <thread>

namespace {
using namespace kj;

struct Failure { std::string what; };
void require(bool condition, const std::string& what) { if (!condition) throw Failure{what}; }

constexpr unsigned rate = 48'000;
constexpr std::size_t block = 200; // Eight ticks at 120 BPM, so an edit can fall exactly on a tick.
constexpr TrackId track{1};
constexpr ClipId clip{2};
constexpr std::string_view instrument = "kj.wave-synth";
constexpr std::string_view remote = "test.isolated-synth"; // Wave Synth, hosted like a plug-in in a process of its own.

struct Live {
    const DeviceCatalog& catalog;
    Session session;
    Snapshot state;
    ui::Transport transport;
    std::array<float, block> left{}, right{};
    std::vector<float> stream;

    Live(const DeviceCatalog& devices, std::vector<Command> setup, std::string_view type = instrument)
        : catalog(devices),
          session(Project{"Continuity", 120'000, 4, {{{1}, "Synth", {{{2}, "Part", {}, {9'600}, {1}}}}}, {{{1}, "Part", {9'600}, {}}}, 2}, devices),
          transport(devices) {
        setup.insert(setup.begin(), AssignInstrument{track, std::string(type)});
        state = session.commit(0, setup).state;
        transport.verify_device(rate, block);
        settle();
        require(transport.start_playback() == TransportError::none, "Playback did not start");
    }
    ~Live() {
        transport.begin_shutdown();
        for (int i = 0; i < 2'000 && !transport.drained(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    void settle() {
        for (int i = 0; i < 20'000; ++i) {
            transport.update(state.project);
            if (transport.plan_ready()) return;
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
        throw Failure{"The plan was not prepared: " + transport.error().toStdString()};
    }
    void run(int blocks) {
        for (int i = 0; i < blocks; ++i) {
            transport.verify_callback(left, right);
            stream.insert(stream.end(), left.begin(), left.end());
        }
    }
    void edit(std::vector<Command> commands) {
        state = session.commit(state.revision, commands).state;
        settle();
    }
    void undo() {
        state = session.undo(state.revision);
        settle();
    }
    const std::vector<Note>& notes() const { return state.project->sources.front().notes; }
};

NoteData note(std::int64_t start, std::int64_t length, unsigned pitch) { return {{start}, {length}, pitch, 100}; }

using Setup = std::vector<Command>;
using Script = std::function<void(Live&)>;
std::vector<float> play(const DeviceCatalog& catalog, const Setup& setup, int blocks, int at = 0, const Script& script = {}) {
    Live live(catalog, setup);
    live.run(at);
    if (script) script(live);
    live.run(blocks - at);
    return std::move(live.stream);
}
void same(const std::vector<float>& a, const std::vector<float>& b, const std::string& what) {
    const auto [x, y] = std::ranges::mismatch(a, b);
    require(x == a.end() && y == b.end(), what + " (first difference at frame " + std::to_string(x - a.begin()) + ", " +
            std::to_string(x == a.end() ? 0 : *x) + " and " + std::to_string(y == b.end() ? 0 : *y) + ")");
}
float steepest(std::span<const float> samples) {
    float result = 0;
    for (std::size_t i = 1; i < samples.size(); ++i) result = std::max(result, std::abs(samples[i] - samples[i - 1]));
    return result;
}

// Every controller, LFO and envelope that can carry state across a schedule.
Setup lively() {
    return {SetDeviceParameter{track, "filter-type", std::int32_t{1}}, SetDeviceParameter{track, "filter-cutoff", 900.0},
            SetSourceControl{{1}, control_pitch_bend, {{{0}, 0}, {{4'000}, 3'000}}}, SetSourceControl{{1}, 1, {{{0}, 0}, {{4'000}, 127}}}};
}
Setup with(Setup setup, std::initializer_list<NoteData> notes) {
    for (const auto& data : notes) setup.push_back(AddNote{clip, data});
    return setup;
}

void verify_note_edits(const DeviceCatalog& catalog) {
    constexpr int blocks = 240, at = 100; // The edit falls at tick 800.
    const auto held = note(0, 1'600, 48), passing = note(400, 900, 55);
    const auto alone = play(catalog, with(lively(), {held}), blocks);
    require(std::ranges::any_of(alone, [](float v) { return std::abs(v) > 0.01f; }), "The held note is silent");

    same(alone, play(catalog, with(lively(), {held}), blocks, at, [](Live& live) { live.edit({AddNote{clip, note(6'000, 200, 72)}}); }),
         "Adding a later note changed a held one");
    same(play(catalog, with(lively(), {held, note(1'000, 300, 67)}), blocks),
         play(catalog, with(lively(), {held}), blocks, at, [](Live& live) { live.edit({AddNote{clip, note(1'000, 300, 67)}}); }),
         "A note added ahead of the playhead does not sound as if it had always been there");
    same(alone, play(catalog, with(lively(), {held, note(6'000, 200, 72)}), blocks, at, [](Live& live) {
        const auto& last = live.notes().back();
        live.edit({EditNote{last.id, note(7'000, 100, 60)}});
        live.edit({RemoveNote{live.notes().back().id}});
    }), "Moving or deleting a later note changed a held one");
    same(play(catalog, with(lively(), {held, note(400, 400, 55)}), blocks),
         play(catalog, with(lively(), {held, passing}), blocks, at, [](Live& live) { live.edit({RemoveNote{live.notes().back().id}}); }),
         "Deleting a sounding note did not end it like its own note-off");
    same(play(catalog, with(lively(), {held, note(400, 500, 55)}), blocks),
         play(catalog, with(lively(), {held, passing}), blocks, at, [](Live& live) {
             live.edit({EditNote{live.notes().back().id, note(400, 500, 55)}});
         }), "Shortening a sounding note did not move its end");

    // A seek is still a restart: the held note does not come back.
    const auto sought = play(catalog, with(lively(), {held}), blocks, at, [](Live& live) { live.transport.seek({840}); });
    require(std::ranges::all_of(std::span(sought).subspan(at * block + block), [](float v) { return v == 0.0f; }), "A seek kept a held note");
}

// HISTORY-006: other music takes the place of the open music while it plays.
void verify_song_switch(const DeviceCatalog& catalog) {
    constexpr int blocks = 240, at = 100;
    const auto held = note(0, 1'600, 48), added = note(1'000, 300, 67);
    const auto other = [&](std::initializer_list<NoteData> notes, unsigned milli_bpm) {
        Project base{"Continuity", milli_bpm, 4, {{{1}, "Synth", {{{2}, "Part", {}, {9'600}, {1}}}}}, {{{1}, "Part", {9'600}, {}}}, 2};
        Session session(std::move(base), catalog);
        auto setup = with(lively(), notes);
        setup.insert(setup.begin(), AssignInstrument{track, std::string(instrument)});
        return *session.commit(0, setup).state.project;
    };
    const auto change = [&](Live& live, Project music) {
        const auto position = live.transport.position();
        live.state = live.session.replace(live.state.revision, std::move(music), {"Main", {}, {}}, "Variant: Heavy").state;
        live.settle();
        require(live.transport.running() && live.transport.position() == position, "The switch moved or stopped playback");
    };
    same(play(catalog, with(lively(), {held, added}), blocks),
         play(catalog, with(lively(), {held}), blocks, at, [&](Live& live) { change(live, other({held, added}, 120'000)); }),
         "A switch changed a note that both versions hold");
    same(play(catalog, with(lively(), {held}), blocks),
         play(catalog, with(lively(), {held}), blocks, at, [&](Live& live) {
             change(live, other({held, added}, 120'000));
             live.undo();
         }), "Undoing the switch did not return to the first version");
    // A held note still falls silent when the tempo differs, but the next one plays.
    const auto faster = play(catalog, with(lively(), {held}), blocks, at, [&](Live& live) { change(live, other({held, added}, 140'000)); });
    require(std::ranges::any_of(std::span(faster).subspan(125 * block, 25 * block), // Tick 1,000 falls in block 122.
                                [](float v) { return std::abs(v) > 0.01f; }), "The other version does not play at its tempo");
}

// ADR-122: the other version takes over with the notes that already sound.
void verify_warm_switch(const DeviceCatalog& catalog) {
    constexpr int at = 100, blocks = 500; // The switch is asked for at tick 800.
    const auto held = note(0, 6'000, 48);
    const auto song = [&](std::string_view device, unsigned milli_bpm, Setup setup) {
        Project base{"Continuity", milli_bpm, 4, {{{1}, "Synth", {{{2}, "Part", {}, {9'600}, {1}}}}}, {{{1}, "Part", {9'600}, {}}}, 2};
        Session session(std::move(base), catalog);
        setup.insert(setup.begin(), AssignInstrument{track, std::string(device)});
        setup.push_back(AddNote{clip, held});
        return *session.commit(0, setup).state.project;
    };
    const auto change = [&](Live& live, Project music) {
        live.transport.expect_version();
        live.state = live.session.replace(live.state.revision, std::move(music), {"Main", {}, {}}, "Variant: Heavy").state;
        live.settle();
    };
    const auto check = [&](const std::string& what, const Project& other, float tolerance) {
        // The other version alone, from its start.
        std::vector<float> alone;
        {
            Live live(catalog, with(lively(), {held}));
            live.transport.stop();
            live.state = live.session.replace(live.state.revision, other, {}, "Alone").state;
            live.settle();
            require(live.transport.start_playback() == TransportError::none, "The other version did not start");
            live.run(blocks * 2);
            alone = std::move(live.stream);
        }
        std::int64_t shift = 0;
        const auto stream = play(catalog, with(lively(), {held}), blocks, at, [&](Live& live) {
            change(live, other);
            // Where the same tick is in both versions, behind the delay of each.
            live.run(120);
            require(live.transport.running(), what + ": playback stopped");
            const auto tick = live.transport.position();
            const auto heard = static_cast<std::int64_t>(TempoIndex(other.tempos, rate).frame(tick).value);
            shift = heard + static_cast<std::int64_t>(live.transport.latency_status().latency) - static_cast<std::int64_t>(live.stream.size());
        });
        // Nothing falls silent around the change, and nothing jumps.
        float quietest = 1;
        for (std::size_t i = at * block; i + 1'000 <= stream.size(); i += 1'000) {
            float peak = 0;
            for (const auto v : std::span(stream).subspan(i, 1'000)) peak = std::max(peak, std::abs(v));
            quietest = std::min(quietest, peak);
        }
        require(quietest > 0.01f, what + ": the held note fell silent (peak " + std::to_string(quietest) + ")");
        const auto usual = std::max(steepest(std::span(stream).first(at * block)), steepest(std::span(alone).subspan(at * block, 20'000)));
        require(steepest(std::span(stream).subspan(at * block)) < usual * 1.5f, what + ": the change clicks");
        // Afterwards it is the other version, as if it had always played.
        float worst = 2;
        for (std::int64_t slack = -40; slack <= 40; ++slack) { // A tick covers several frames.
            float error = 0;
            for (std::size_t i = (at + 120) * block; i < stream.size() && error < worst; ++i) {
                const auto j = static_cast<std::int64_t>(i) + shift + slack;
                if (j < 0 || j >= static_cast<std::int64_t>(alone.size())) { error = 2; break; }
                error = std::max(error, std::abs(stream[i] - alone[static_cast<std::size_t>(j)]));
            }
            worst = std::min(worst, error);
        }
        require(worst <= tolerance, what + ": the version sounds different after the change (" + std::to_string(worst) + ")");
    };
    check("same clock", song(instrument, 120'000, {SetDeviceParameter{track, "filter-type", std::int32_t{1}}}), 1e-4f);
    check("another tempo", song(instrument, 140'000, lively()), 1e-4f);
    check("another instrument", song("kj.poly-synth", 120'000, {}), 1e-4f);
    check("another delay", song(instrument, 120'000, {AddInsert{track.value, "kj.limiter", 0}}), 1e-4f);

    // Undo while the fade is still ahead, a seek and a pause leave the transport usable.
    const auto faster = song(instrument, 140'000, lively());
    Live live(catalog, with(lively(), {held}));
    live.run(at);
    change(live, faster);
    live.transport.seek({400});
    live.run(40);
    require(live.transport.running() && live.transport.position().value > 400, "A seek during the change was lost");
    live.transport.expect_version();
    live.undo();
    live.run(3);
    live.transport.pause();
    live.run(3);
    require(!live.transport.running(), "A pause during the change was lost");
    require(live.transport.start_playback() == TransportError::none, "Playback did not go on");
    live.run(200);
    require(live.transport.running(), "The version before does not play after an undo");
    change(live, faster);
    // An edit waits for the change, then follows it.
    live.state = live.session.commit(live.state.revision, std::array<Command, 1>{AddTrack{"Extra"}}).state;
    live.transport.update(live.state.project);
    require(!live.transport.plan_ready(), "An edit interrupted the change");
    live.run(200);
    live.settle();
    live.run(20);
    require(live.transport.running() && !live.transport.playback_failed(), "An edit during the change stopped playback");
}

// ADR-123: a plug-in keeps its held notes across an edit and across another version.
void verify_plugin_notes(const DeviceCatalog& native) {
    DeviceCatalog catalog(native);
    static int started;
    static bool slow;
    started = 0;
    slow = false;
    auto provider = std::make_shared<InstrumentProvider>(*native.find(instrument));
    provider->id = remote;
    provider->in_place_changes = provider->timed_parameters = false;
    provider->isolated_processing = provider->keeps_notes = provider->affinity.clear = true;
    provider->create_processor = [make = provider->create_processor](const DeviceState& state, ProcessorSetup setup) {
        ++started;
        if (slow) std::this_thread::sleep_for(std::chrono::milliseconds(2'100));
        return make(state, setup);
    };
    catalog.admit(provider);

    constexpr int at = 100, blocks = 500;
    const auto held = note(0, 6'000, 48);
    const auto quietest = [&](const std::vector<float>& stream) {
        float result = 1;
        for (std::size_t i = at * block; i + 1'000 <= stream.size(); i += 1'000) {
            float peak = 0;
            for (const auto v : std::span(stream).subspan(i, 1'000)) peak = std::max(peak, std::abs(v));
            result = std::min(result, peak);
        }
        return result;
    };
    const auto run = [&](const Script& script) {
        Live live(catalog, with({}, {held}), remote);
        live.run(1);
        live.settle(); // The owner clears a plug-in at the start.
        live.run(at - 1);
        script(live);
        live.run(blocks - at);
        require(live.transport.running() && !live.transport.playback_failed(), "Playback stopped");
        return std::move(live.stream);
    };
    const auto change = [&](Live& live, unsigned milli_bpm) {
        auto music = *live.state.project;
        music.tempos.front().milli_bpm = milli_bpm;
        music.sources.front().notes.push_back({{50}, note(9'000, 100, 60)});
        music.next_id = 100;
        live.transport.expect_version();
        live.state = live.session.replace(live.state.revision, std::move(music), {"Main", {}, {}}, "Variant: Heavy").state;
        live.settle();
    };
    const auto alone = run([](Live&) {});
    require(quietest(alone) > 0.01f && started == 1, "The hosted note is silent");
    same(alone, run([](Live& live) { live.edit({AddNote{clip, note(9'000, 100, 60)}}); }), "An edit cut the held note of a plug-in");
    same(alone, run([&](Live& live) { change(live, 120'000); }), "A version with the same clock cut the held note of a plug-in");
    require(started == 3, "The same clock started a second plug-in");
    require(quietest(run([&](Live& live) { change(live, 140'000); })) > 0.01f, "Another tempo cut the held note of a plug-in");
    require(started == 5, "Another tempo did not start the plug-in again");
    // A plug-in that starts slowly is not worth the wait. The version is there at once, without the held note.
    slow = true;
    require(run([&](Live& live) {
        const auto began = std::chrono::steady_clock::now();
        change(live, 140'000);
        require(std::chrono::steady_clock::now() - began < std::chrono::seconds(1), "A slow plug-in delayed the version");
        live.run(1);
        live.settle();
    }).size() == static_cast<std::size_t>(blocks + 1) * block && started == 6, "A slow plug-in was started again");
}

void verify_parameter_edits(const DeviceCatalog& catalog) {
    const Setup setup = with({SetDeviceParameter{track, "filter-type", std::int32_t{1}}, SetDeviceParameter{track, "filter-cutoff", 800.0}},
                             {note(0, 4'000, 48)});
    Live live(catalog, setup);
    live.run(100);
    const auto calm = steepest(std::span(live.stream).subspan(50 * block));
    const auto schedules = live.transport.schedule_count();
    const auto level = [&](std::size_t blocks) {
        float sum = 0;
        for (const auto sample : std::span(live.stream).last(blocks * block)) sum += sample * sample;
        return std::sqrt(sum / static_cast<float>(blocks * block));
    };
    const auto before = level(20);
    const auto unedited = play(catalog, setup, 200);

    live.edit({SetDeviceParameter{track, "filter-cutoff", 300.0}});
    live.run(30);
    const auto darker = level(20);
    require(darker < before * 0.9f, "A cutoff edit was not heard");
    live.undo();
    live.run(70);
    require(std::abs(level(20) - before) < before * 0.02f, "Undo did not bring the sound back");
    require(live.transport.schedule_count() == schedules, "A parameter edit prepared a new schedule");
    require(live.transport.domain().peak() == 1, "A parameter edit started another instrument");
    require(steepest(std::span(live.stream).subspan(50 * block)) < calm * 1.5f, "A cutoff edit clicked");
    // The oscillators never restarted, so the phase still matches a run without edits.
    float difference = 0;
    for (std::size_t i = 195 * block; i < 200 * block; ++i) difference = std::max(difference, std::abs(live.stream[i] - unedited[i]));
    require(difference < 1e-3f, "A parameter edit moved the phase of a held note");

    // A preview is heard at once, returns when it is cancelled, and is not a revision.
    require(live.transport.deliver(track, *live.state.project, "filter-cutoff", 300.0), "The preview was refused");
    live.run(30);
    require(live.transport.parameter_preview() && std::abs(level(20) - darker) < darker * 0.02f, "The preview was not heard");
    live.transport.deliver(track, *live.state.project, {}, false);
    live.run(30);
    require(!live.transport.parameter_preview() && std::abs(level(20) - before) < before * 0.02f, "A cancelled preview left its value behind");
    // The value that a preview leaves behind is the one that commits.
    live.transport.deliver(track, *live.state.project, "filter-cutoff", 450.0);
    live.transport.deliver(track, *live.state.project, "filter-cutoff", 300.0);
    live.edit({SetDeviceParameter{track, "filter-cutoff", 300.0}});
    live.run(30);
    require(std::abs(level(20) - darker) < darker * 0.02f && !live.transport.parameter_preview(), "Committing a preview changed its value");
    require(live.transport.schedule_count() == schedules && live.transport.domain().peak() == 1, "A preview restarted the instrument");

    // The reported tail cannot change in place, so this value needs a new instrument.
    require(!live.transport.deliver(track, *live.state.project, "amp-release", 900.0), "The release was previewed");
    live.edit({SetDeviceParameter{track, "amp-release", 900.0}, SetDeviceParameter{track, "filter-cutoff", 500.0}});
    require(live.transport.schedule_count() == schedules + 1 && live.transport.domain().peak() == 2, "A new release kept the old instrument");
    live.run(1);
}

// ADR-067: the same for an effect. A compressor with a long release shows any restart as a jump of the level.
void verify_effect_edits(const DeviceCatalog& catalog) {
    // The second note follows the change of latency, which ends held notes.
    Setup setup = with({SetDeviceParameter{track, "amp-sustain", 100.0}, AddInsert{track.value, "kj.compressor", 0}},
                       {note(0, 2'830, 48), note(2'840, 6'000, 48)});
    Live live(catalog, setup);
    const auto slot = live.state.project->tracks.front().inserts.front().id;
    const auto change = [&](std::string id, ParameterValue value) { return SetInsertParameter{track.value, slot, std::move(id), std::move(value)}; };
    live.edit({change("knee", 0.0), change("threshold", -40.0), change("release", 2'500.0), change("auto-release", false)});
    const auto schedules = live.transport.schedule_count();
    const auto devices = live.transport.domain().peak();
    const auto level = [&] {
        float sum = 0;
        for (const auto sample : std::span(live.stream).last(20 * block)) sum += sample * sample;
        return 10 * std::log10(sum / static_cast<float>(20 * block));
    };
    const auto reduction = [&] {
        for (const auto& lane : live.transport.effect_lanes())
            if (const auto values = ui::Transport::recent_readings(*lane)) return (*values)[2];
        return -1.0f;
    };
    live.run(150);
    const auto before = level(), reduced = reduction();
    require(reduced > 6, "The compressor reports no reduction");
    const auto click = steepest(std::span(live.stream).last(50 * block));

    live.edit({change("makeup", 6.0)});
    live.run(1);
    require(std::abs(reduction() - reduced) < .5f, "An edit reset the reduction");
    live.run(40);
    require(std::abs(level() - before - 6) < .2f, "A makeup edit was not heard");
    live.undo();
    live.run(40);
    require(std::abs(level() - before) < .2f, "Undo did not bring the level back");

    require(live.transport.deliver(track.value, slot, *live.state.project, "makeup", 6.0), "The preview was refused");
    live.run(40);
    require(live.transport.parameter_preview() && std::abs(level() - before - 6) < .2f, "The preview was not heard");
    live.transport.deliver(track.value, slot, *live.state.project, {}, false);
    live.run(40);
    require(!live.transport.parameter_preview() && std::abs(level() - before) < .2f, "A cancelled preview left its value behind");

    // Six decibels more makeup double every step.
    const auto edited = steepest(std::span(live.stream).subspan(100 * block));

    // Listening to the input changes no project and survives a new instance.
    const auto& provider = *catalog.processor_effect("kj.compressor");
    require(live.transport.listen(track.value, slot, provider.listening.front(), std::int32_t{3}), "The listening control was refused");
    live.run(40);
    const auto input = level();
    require(input > before + 5, "The input was not heard");
    require(live.transport.schedule_count() == schedules && live.transport.domain().peak() == devices, "An effect edit restarted a device");
    // The input is louder than the compressed sound, so its own steepest step is the limit.
    const auto loud = steepest(std::span(live.stream).last(30 * block));
    require(edited < click * 2.1f, "An effect edit clicked");
    require(steepest(std::span(live.stream).last(42 * block)) < loud * 1.1f, "Listening to the input clicked");

    require(!live.transport.deliver(track.value, slot, *live.state.project, "lookahead", std::int32_t{2}), "A new latency was previewed");
    live.edit({change("lookahead", std::int32_t{2})});
    require(live.transport.schedule_count() == schedules + 1, "A new latency kept the old effect");
    live.run(60);
    require(std::abs(level() - input) < .3f, "A new instance lost the listening control");
    live.transport.listen(track.value, slot, provider.listening.front(), std::int32_t{0});
    live.run(150);
    require(std::abs(level() - before) < .5f, "The compressed sound did not come back");
}

// ADR-104: the whole chain off and on again. The effects go on running, so nothing restarts and nothing moves in time.
void verify_chain_switch(const DeviceCatalog& catalog) {
    Setup setup = with({SetDeviceParameter{track, "amp-sustain", 100.0}, AddInsert{track.value, "kj.compressor", 0}}, {note(0, 9'000, 48)});
    const auto play_with = [&](int blocks, const Script& script) {
        Live live(catalog, setup);
        const auto slot = live.state.project->tracks.front().inserts.front().id;
        const auto change = [&](std::string id, ParameterValue value) { return SetInsertParameter{track.value, slot, std::move(id), std::move(value)}; };
        live.edit({change("threshold", -40.0), change("release", 2'500.0), change("auto-release", false), change("lookahead", std::int32_t{2})});
        live.transport.seek({0});
        live.stream.clear();
        live.run(100);
        script(live);
        live.run(blocks - static_cast<int>(live.stream.size() / block));
        return std::move(live.stream);
    };
    const auto wet = play_with(300, [](Live&) {});
    const auto heard = play_with(300, [&](Live& live) {
        const auto schedules = live.transport.schedule_count();
        const auto devices = live.transport.domain().peak();
        live.edit({BypassEffects{track.value, true}});
        live.run(100);
        live.undo();
        live.run(5);
        require(live.transport.schedule_count() == schedules && live.transport.domain().peak() == devices, "The switch restarted a device");
    });
    const auto part = [](const std::vector<float>& stream, std::size_t from, std::size_t count) { return std::span(stream).subspan(from * block, count * block); };
    const auto loudest = [](std::span<const float> audio) {
        float peak = 0;
        for (const auto value : audio) peak = std::max(peak, std::abs(value));
        return peak;
    };
    require(std::ranges::equal(part(heard, 0, 100), part(wet, 0, 100)), "The runs differ before the switch");
    require(loudest(part(heard, 110, 80)) > 1.5f * loudest(part(wet, 110, 80)), "The bypassed chain still plays");
    require(std::ranges::equal(part(heard, 205, 95), part(wet, 205, 95)), "The chain did not come back as if it had never been off");
    const auto limit = 1.1f * steepest(part(heard, 110, 80));
    require(steepest(part(heard, 98, 8)) < limit && steepest(part(heard, 198, 8)) < limit, "The switch clicked");
}

void verify_random_edits(const DeviceCatalog& catalog) {
    Live live(catalog, with({}, {note(0, 2'000, 40), note(100, 3'000, 47)}));
    std::minstd_rand random(64);
    const auto pick = [&](int low, int high) { return std::uniform_int_distribution(low, high)(random); };
    const auto began = std::chrono::steady_clock::now();
    for (int step = 0; step < 1'000; ++step) {
        const auto& notes = live.notes();
        const auto data = note(pick(0, 1'000) * 8, pick(1, 150) * 8, static_cast<unsigned>(pick(36, 84)));
        const auto chosen = notes.empty() ? NoteId{} : notes[static_cast<std::size_t>(pick(0, static_cast<int>(notes.size()) - 1))].id;
        switch (notes.size() < 4 ? 0 : notes.size() > 40 ? 2 : pick(0, 4)) {
        case 0: live.edit({AddNote{clip, data}}); break;
        case 1: live.edit({EditNote{chosen, data}}); break;
        case 2: live.edit({RemoveNote{chosen}}); break;
        case 3: live.edit({SetDeviceParameter{track, "filter-cutoff", static_cast<double>(pick(200, 8'000))}}); break;
        default: live.undo(); break;
        }
        live.run(pick(0, 2));
        if (live.transport.position().value > 8'800) live.transport.seek({pick(0, 800)});
    }
    require(live.transport.domain().peak() == 1, "Random edits started another instrument");
    std::vector<Command> clear;
    for (const auto& item : live.notes()) clear.push_back(RemoveNote{item.id});
    clear.push_back(AddNote{clip, note(9'500, 10, 60)});
    live.transport.seek({4'000});
    live.run(20);
    live.edit(clear);
    live.stream.clear();
    live.run(300);
    require(std::ranges::all_of(std::span(live.stream).last(50 * block), [](float v) { return v == 0.0f; }), "A note stayed on after random edits");
    require(live.transport.domain().outstanding() == 1, "Random edits leaked an instrument");
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
    std::cout << "1,000 random edits took " << took << " ms\n";
}

// Edits from the message thread while another thread renders, as in the application. No block may be lost.
void verify_concurrent_edits(const DeviceCatalog& catalog) {
    const auto setup = with({SetDeviceParameter{track, "filter-type", std::int32_t{0}}}, {note(0, 9'000, 48)});
    Live live(catalog, setup);
    live.run(20);
    live.stream.clear();
    std::atomic<bool> done{};
    int edits = 0;
    {
        std::jthread audio([&] {
            for (int i = 0; i < 900; ++i) {
                live.transport.verify_callback(live.left, live.right);
                live.stream.insert(live.stream.end(), live.left.begin(), live.left.end());
                std::this_thread::sleep_for(std::chrono::microseconds(300));
            }
            done = true;
        });
        while (!done) {
            live.edit({AddNote{clip, note(9'200 + edits % 40, 8, 60)}});
            live.edit({SetTrackGain{track, 0}, SetDeviceParameter{track, "lfo1-rate", 1.0 + edits % 7}});
            live.edit({RemoveNote{live.notes().back().id}});
            ++edits;
        }
    }
    const auto reference = play(catalog, setup, 920);
    same(std::vector(reference.begin() + 20 * block, reference.end()), live.stream, "An edit during a callback was heard");
    require(edits > 20, "Too few edits overlapped the callback");
    std::cout << edits * 3 << " edits overlapped 900 callbacks\n";
}

// The largest project: 64 instruments with an insert each, replaced as a whole.
void verify_capacity(const DeviceCatalog& catalog) {
    std::vector<Command> setup;
    for (std::uint64_t i = 0; i < playback_max_processor_tracks; ++i) setup.push_back(AddTrack{"Synth"});
    Session session(Project{"Capacity", 120'000, 4, {}}, catalog);
    auto state = session.commit(0, setup).state;
    const auto fill = [&](TrackId id, const std::string& effect) {
        state = session.commit(state.revision, std::array<Command, 3>{AssignInstrument{id, std::string(instrument)},
            AddClip{id, "Part", {}, {960}}, AddInsert{id.value, effect, 0}}).state;
        const auto& owner = *std::ranges::find(state.project->tracks, id, &Track::id);
        state = session.commit(state.revision, std::array<Command, 1>{AddNote{owner.clips.front().id, note(id.value % 60 * 8, 8, 60)}}).state;
    };
    const auto effects = catalog.processor_effects();
    require(!effects.empty(), "No native effect to test with");
    std::vector<TrackId> ids;
    for (const auto& item : state.project->tracks) ids.push_back(item.id);
    for (const auto id : ids) fill(id, std::string(effects.front()->id));

    ui::Transport transport(catalog);
    std::array<float, block> left{}, right{};
    const auto settle = [&] {
        for (int i = 0; i < 20'000; ++i) {
            transport.update(state.project);
            if (transport.plan_ready()) return;
            require(!transport.playback_failed(), "64 instrument tracks were refused: " + transport.error().toStdString());
            std::this_thread::sleep_for(std::chrono::microseconds(500));
        }
        throw Failure{"64 instrument tracks were not prepared"};
    };
    transport.verify_device(rate, block);
    settle();
    require(transport.start_playback() == TransportError::none, "64 instrument tracks did not play");
    transport.verify_callback(left, right);
    std::vector<Command> releases;
    for (const auto id : ids) releases.push_back(SetDeviceParameter{id, "amp-release", 700.0});
    state = session.commit(state.revision, releases).state;
    settle();
    transport.verify_callback(left, right);
    const auto peak = transport.domain().peak();
    std::cout << "64 instruments and 64 inserts, all instruments replaced: peak " << peak << " of " << ProcessorDomain::capacity << " devices\n";
    require(peak <= ProcessorDomain::capacity / 3 * 2, "A replacement needs more than two graphs");
    transport.begin_shutdown();
    for (int i = 0; i < 5'000 && !transport.drained(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    require(transport.domain().outstanding() == 0, "Instruments were not released");
}

// ADR-087: a pattern loops at the tempo where it is used, and another tempo for listening keeps its place.
void verify_loop_tempo(const DeviceCatalog& catalog) {
    Live live(catalog, {AddPattern{"Main", {3'840}}, AddTempoPoint{{3'840}, 140'000}, AddMeterPoint{{3'840}, {3, 4}}});
    auto& transport = live.transport;
    const auto pattern = live.state.project->patterns.front().id;
    live.edit({AddPatternLane{pattern, track, "Lead"}, PlacePattern{pattern, {3'840}}});
    const auto source = live.state.project->patterns.front().lanes.front().source;
    live.edit({AddSourceNote{source, note(0, 1'600, 48)}});
    const auto expect = [&](unsigned bpm, LoopTempoSource place, const std::string& what) {
        const auto& loop = transport.loop_tempo();
        const auto clock = transport.clock(TempoIndex::milliseconds(live.state.project->tempos), MeterIndex(live.state.project->meters));
        require(loop && loop->milli_bpm == bpm && loop->source == place && clock.milli_bpm == bpm && clock.location.meter == Meter{3, 4}, what);
    };
    const auto ticks = [&](int blocks) {
        const auto from = transport.position().value;
        live.run(blocks);
        return transport.position().value - from;
    };
    const auto near = [](std::int64_t value, std::int64_t wanted) { return std::abs(value - wanted) <= 2; };
    const auto before = live.state;

    require(transport.loop_pattern(pattern, live.state.project) == TransportError::none, "The loop was refused");
    live.settle();
    expect(140'000, LoopTempoSource::placement, "The loop does not take the tempo of its placement");
    require(transport.running() && near(ticks(120), 1'120), "The loop does not play at 140 BPM"); // Half a second.
    require(std::ranges::any_of(live.left, [](float v) { return v != 0; }), "The loop is silent");

    require(transport.loop_pattern(pattern, live.state.project, 70'000) == TransportError::none, "The chosen tempo was refused");
    live.settle();
    expect(70'000, LoopTempoSource::chosen, "The chosen tempo is not in use");
    require(transport.running() && near(transport.position().value, 1'120), "Another tempo lost the place in the loop");
    require(near(ticks(120), 560), "The loop does not play at the chosen tempo");

    require(transport.loop_pattern(pattern, live.state.project) == TransportError::none, "The restart was refused");
    live.settle();
    expect(70'000, LoopTempoSource::chosen, "A restart lost the chosen tempo");
    require(transport.position().value == 0, "A restart did not begin at the start");
    require(transport.loop_pattern(pattern, live.state.project, 0) == TransportError::none, "Following the song was refused");
    live.settle();
    expect(140'000, LoopTempoSource::placement, "The loop does not follow the song again");
    require(live.session.snapshot().revision == before.revision, "Listening changed the project");

    live.edit({AddTempoPoint{{1'920}, 100'000}, MovePatternPlacement{live.state.project->pattern_placements.front().id, {5'760}}});
    expect(140'000, LoopTempoSource::placement, "Moving the pattern lost its tempo");
    transport.stop();
    live.settle();
    require(!transport.loop_tempo(), "The loop tempo outlived the loop");
    transport.seek({6'000});
    require(transport.loop_pattern(pattern, live.state.project) == TransportError::none, "The loop at the playhead was refused");
    live.settle();
    expect(140'000, LoopTempoSource::playhead, "The loop does not follow the playhead");
}

// ADR-127: the clock of one output through the real transport, with callbacks at the pace of a device.
void verify_midi_clock(const DeviceCatalog& catalog) {
    using Clock = std::chrono::steady_clock;
    std::mutex lock;
    std::vector<MidiPacket> sent;
    Live live(catalog, {});
    auto& transport = live.transport;
    auto& outputs = transport.midi.outputs;
    transport.stop();
    outputs.verify_port("clock", [&](MidiPacket packet) { std::scoped_lock guard(lock); sent.push_back(packet); });
    outputs.sync(live.state.project);
    const auto run = [&](int blocks) {
        auto next = Clock::now();
        for (int i = 0; i < blocks; ++i) {
            transport.verify_callback(live.left, live.right);
            next += std::chrono::microseconds(1'000'000ull * block / rate);
            std::this_thread::sleep_until(next);
        }
    };
    const auto take = [&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        std::scoped_lock guard(lock);
        return std::exchange(sent, {});
    };
    const auto text = [](const std::vector<MidiPacket>& packets) {
        std::string result;
        for (const auto& packet : packets)
            result += " " + std::to_string(packet.status) + ":" + std::to_string(packet.first) + ":" + std::to_string(packet.second);
        return result;
    };
    const auto begins = [&](const std::vector<MidiPacket>& got, std::vector<MidiPacket> wanted, const std::string& what) {
        require(got.size() >= wanted.size() && std::equal(wanted.begin(), wanted.end(), got.begin()), what + ":" + text(got));
    };
    constexpr MidiPacket pulse{0xf8, 0, 0}, start{0xfa, 0, 0}, resume{0xfb, 0, 0}, halt{0xfc, 0, 0};

    run(4);
    require(take().empty(), "A stopped transport sent clock");
    live.settle();
    // No interface timer runs here. Every jump must join at its own place without one.
    require(transport.start_playback() == TransportError::none, "Playback did not start");
    run(20);
    begins(take(), {start, pulse}, "Playing from the start did not send Start");
    transport.seek({3'840});
    run(10);
    begins(take(), {halt, {0xf2, 16, 0}, resume, pulse}, "A seek to a bar line did not join there");
    transport.seek({});
    run(10);
    begins(take(), {halt, start, pulse}, "A seek to the start did not send Start");
    transport.pause();
    transport.start_playback();
    run(40);
    auto got = take();
    require(got.size() > 3 && got[0] == halt && got[1].status == 0xf2 && got[2] == resume && got[3] == pulse,
            "Playing after a pause did not continue:" + text(got));

    // Edits that keep the tempo, published while callbacks run.
    transport.seek({});
    run(10);
    take();
    {
        std::jthread device([&] { run(240); });
        for (int i = 0; i < 40; ++i) {
            live.edit({AddNote{clip, note(200 * i, 100, 60)}});
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    got = take();
    require(!got.empty() && std::ranges::all_of(got, [&](auto packet) { return packet == pulse; }),
            "An edit interrupted the clock:" + text(got));
    // From the last pulse before tick 80 to the one before the playhead.
    const auto pulses = static_cast<std::int64_t>(got.size()), expected = transport.position().value / 40 - 1;
    require(std::abs(pulses - expected) <= 1, "Edits changed the number of pulses: " + std::to_string(pulses) + " instead of " + std::to_string(expected));

    transport.seek({9'360});
    for (int i = 0; i < 1'000 && transport.running(); ++i) run(1);
    run(4);
    got = take();
    require(!transport.running() && got.size() > 2 && got.back() == halt && std::ranges::count(got, halt) == 2,
            "The song end did not send one Stop:" + text(got));
    require(transport.start_playback() == TransportError::none, "Playback did not start again");
    run(10);
    begins(take(), {start, pulse}, "Playing again after the song end did not send Start");
    transport.stop();
    got = take();
    require(got == std::vector{halt}, "Stop needed another callback:" + text(got));
}

// ADR-129: the other mix takes over at the same sample, and the change is a short fade with no gap and no click.
void verify_mix_comparison(const DeviceCatalog& catalog) {
    constexpr int blocks = 240, at = 100;
    const auto tone = [](double hertz, float peak) {
        std::vector<float> samples(rate * 2 * 2);
        for (std::size_t i = 0; i < samples.size(); ++i)
            samples[i] = peak * static_cast<float>(std::sin(2 * 3.141592653589793 * hertz * static_cast<double>(i / 2) / rate));
        return AssetMedia::create(rate, 2, std::move(samples));
    };
    const ComparedMixes mixes{ComparedMix{"A", tone(200, 0.2f), -20.0}, ComparedMix{"B", tone(300, 0.4f), -14.0}};
    const auto listen = [&](std::size_t first, std::optional<std::size_t> then, bool match) {
        Live live(catalog, {});
        const auto hear = [&](std::size_t side) {
            const auto music = listening_project(*live.state.project, {}, mixes, side, match);
            for (int i = 0; i < 20'000; ++i) {
                live.transport.update(music);
                if (live.transport.plan_ready()) return;
                std::this_thread::sleep_for(std::chrono::microseconds(200));
            }
            throw Failure{"The mix was not prepared: " + live.transport.error().toStdString()};
        };
        live.transport.stop();
        hear(first);
        require(live.transport.start_playback() == TransportError::none, "The comparison did not start");
        live.run(at);
        if (then) {
            const auto position = live.transport.position();
            hear(*then);
            require(live.transport.running() && live.transport.position() == position, "The change moved or stopped playback");
        }
        live.run(blocks - at);
        return std::move(live.stream);
    };
    for (const bool match : {false, true}) {
        const auto a = listen(0, {}, match), b = listen(1, {}, match), changed = listen(0, 1, match);
        require(std::ranges::any_of(a, [](float v) { return std::abs(v) > 0.05f; }), "The first mix is silent");
        constexpr std::size_t from = at * block, settled = from + 9'600;
        for (std::size_t i = 0; i < changed.size(); ++i) {
            if (i < from) require(changed[i] == a[i], "The first mix changed before the switch");
            if (i >= settled) require(std::abs(changed[i] - b[i]) < 1e-4f, "The second mix is not at the same place, frame " + std::to_string(i));
        }
        for (std::size_t i = from; i + 480 <= changed.size(); i += 480) { // Two cycles or more of either tone.
            float peak = 0;
            for (const auto v : std::span(changed).subspan(i, 480)) peak = std::max(peak, std::abs(v));
            require(peak > 0.05f, "The change left a gap at frame " + std::to_string(i) + " (peak " + std::to_string(peak) + ")");
        }
        require(steepest(std::span(changed).subspan(from - 1)) < (steepest(a) + steepest(b)) * 1.05f, "The change clicks");
    }
}
} // namespace

int verify_continuity() {
    const auto catalog = make_application_devices();
    int failed = 0;
    const auto check = [&](const char* name, auto verify) {
        try {
            verify(catalog);
            std::cout << "PASS " << name << '\n';
        } catch (const Failure& failure) {
            std::cerr << "FAIL " << name << ": " << failure.what << '\n';
            ++failed;
        } catch (const std::exception& error) {
            std::cerr << "FAIL " << name << ": " << error.what() << '\n';
            ++failed;
        }
    };
    check("note edits", verify_note_edits);
    check("song switch", verify_song_switch);
    check("warm song switch", verify_warm_switch);
    check("mix comparison", verify_mix_comparison);
    check("plug-in notes", verify_plugin_notes);
    check("parameter edits", verify_parameter_edits);
    check("effect edits", verify_effect_edits);
    check("chain switch", verify_chain_switch);
    check("random edits", verify_random_edits);
    check("concurrent edits", verify_concurrent_edits);
    check("capacity", verify_capacity);
    check("pattern loop tempo", verify_loop_tempo);
    check("midi clock", verify_midi_clock);
    return failed;
}

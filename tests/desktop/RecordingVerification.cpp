// AUDIO-005: recording, monitoring, the round trip measurement and what becomes of a take, through the whole workspace.
// A device without hardware joins its first output to its first input with a known delay, as a cable does.
#include "workspace/AudioSettings.hpp"
#include "workspace/Workspace.hpp"
#include "core/Paths.hpp"

#include <kj/asset_media.hpp>
#include <kj/memory_budget.hpp>
#include <juce_audio_formats/juce_audio_formats.h>
#include <thread>

namespace kj::ui {
namespace {

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

bool image(juce::Component& view, const juce::File& destination) {
    destination.deleteFile();
    const auto stream = destination.createOutputStream();
    const auto bitmap = view.createComponentSnapshot(view.getLocalBounds(), true, 2.0f);
    return stream && bitmap.isValid() && juce::PNGImageFormat().writeImageToStream(bitmap, *stream);
}

struct Cable {
    int delay{700};           // Frames from the first output to the first input.
    int reported{700};        // What the driver says about it.
    std::vector<float> second; // What the second input hears next.
    std::vector<float> heard; // The left output of the last blocks.
};

class LoopDevice final : public juce::AudioIODevice {
public:
    LoopDevice(const juce::String& name, const juce::String& type, Cable& wire) : AudioIODevice(name, type), cable(wire) {}
    juce::StringArray getOutputChannelNames() override { return {"Left", "Right"}; }
    juce::StringArray getInputChannelNames() override { return {"Guitar", "Microphone"}; }
    juce::Array<double> getAvailableSampleRates() override { return {48'000.0}; }
    juce::Array<int> getAvailableBufferSizes() override { return {128}; }
    int getDefaultBufferSize() override { return 128; }
    juce::String open(const juce::BigInteger& wanted, const juce::BigInteger& played, double, int) override {
        inputs = wanted;
        inputs.setRange(2, 1024, false);
        outputs = played;
        opened = true;
        return {};
    }
    void close() override { opened = false; }
    bool isOpen() override { return opened; }
    void start(juce::AudioIODeviceCallback* target) override { callback = target; if (callback) callback->audioDeviceAboutToStart(this); }
    void stop() override { if (auto* old = std::exchange(callback, nullptr)) old->audioDeviceStopped(); }
    bool isPlaying() override { return callback != nullptr; }
    juce::String getLastError() override { return {}; }
    int getCurrentBufferSizeSamples() override { return 128; }
    double getCurrentSampleRate() override { return 48'000; }
    int getCurrentBitDepth() override { return 24; }
    juce::BigInteger getActiveOutputChannels() const override { return outputs; }
    juce::BigInteger getActiveInputChannels() const override { return inputs; }
    int getOutputLatencyInSamples() override { return cable.reported / 2; }
    int getInputLatencyInSamples() override { return cable.reported - cable.reported / 2; }

    void step() {
        if (!callback) return;
        std::array<float, 128> left{}, right{}, first{}, second{};
        for (std::size_t i = 0; i < first.size(); ++i) {
            const auto at = static_cast<std::ptrdiff_t>(wire.size() + i) - cable.delay;
            first[i] = at >= 0 && at < static_cast<std::ptrdiff_t>(wire.size()) ? wire[static_cast<std::size_t>(at)] : 0.0f;
        }
        const auto count = std::min(second.size(), cable.second.size());
        std::copy_n(cable.second.begin(), count, second.begin());
        cable.second.erase(cable.second.begin(), cable.second.begin() + static_cast<std::ptrdiff_t>(count));
        const float* in[]{first.data(), second.data()};
        float* out[]{left.data(), right.data()};
        callback->audioDeviceIOCallbackWithContext(in, inputs.countNumberOfSetBits(), out, 2, 128, {});
        wire.insert(wire.end(), left.begin(), left.end());
        cable.heard.insert(cable.heard.end(), left.begin(), left.end());
    }

private:
    Cable& cable;
    std::vector<float> wire;
    juce::BigInteger inputs, outputs;
    juce::AudioIODeviceCallback* callback{};
    bool opened{};
};

class LoopSystem final : public juce::AudioIODeviceType {
public:
    explicit LoopSystem(Cable& wire) : AudioIODeviceType("Loop"), cable(wire) {}
    void scanForDevices() override {}
    juce::StringArray getDeviceNames(bool) const override { return {"Interface"}; }
    int getDefaultDeviceIndex(bool) const override { return 0; }
    int getIndexOfDevice(juce::AudioIODevice* device, bool) const override { return device ? 0 : -1; }
    bool hasSeparateInputsAndOutputs() const override { return true; }
    juce::AudioIODevice* createDevice(const juce::String& output, const juce::String& input) override {
        return output.isEmpty() && input.isEmpty() ? nullptr : new LoopDevice("Interface", getTypeName(), cable);
    }

private:
    Cable& cable;
};

// Single samples at known places, which any shift by one frame would betray.
std::shared_ptr<const AudioAssetContent> marks(const juce::File& file, std::initializer_list<int> places, int frames) {
    juce::AudioBuffer<float> audio(1, frames);
    audio.clear();
    for (const auto place : places) audio.setSample(0, place, 0.5f);
    std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
    auto writer = juce::WavAudioFormat().createWriterFor(stream, juce::AudioFormatWriterOptions{}.withSampleRate(48'000)
                                                                           .withNumChannels(1).withBitsPerSample(24));
    require(writer && writer->writeFromAudioSampleBuffer(audio, 0, frames), "Cannot write the marks");
    writer.reset(); // Closes the file, which Windows does not share with a writer.
    return AssetMedia::import(file_path(file));
}

} // namespace

int Workspace::verify_recording(const juce::File& directory) {
    const auto run = directory.getNonexistentChildFile("recording", "");
    try {
        require(run.createDirectory().wasOk(), "Cannot create the folder");
        const auto takes = run.getChildFile("Recordings");
        juce::PropertiesFile prefs(run.getChildFile("recording.settings"), juce::PropertiesFile::Options{});
        Cable cable;
        auto host = std::make_unique<Workspace>(state.devices, &prefs, false); // The cable needs the real output.
        host->setSize(1280, 800);
        host->set_recordings(file_path(takes));
        host->transport.manager.addAudioDeviceType(std::make_unique<LoopSystem>(cable));
        const auto step = [&](int blocks = 1) {
            for (int i = 0; i < blocks; ++i)
                if (auto* device = dynamic_cast<LoopDevice*>(host->transport.manager.getCurrentAudioDevice())) device->step();
        };
        const auto until = [&](const std::string& what, auto condition) {
            for (int i = 0; i < 4000; ++i) {
                step();
                host->timerCallback();
                if (condition()) return;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            throw std::runtime_error("Timed out: " + what + "  /  " + host->message.toStdString());
        };
        const auto recording = [&] { return host->transport.recording_state() == Transport::RecordingState::recording; };
        const auto files = [&] { return takes.findChildFiles(juce::File::findFiles, true, "*.wav").size(); };
        const auto record = [&](std::uint64_t frames) {
            host->dispatch(record_audio);
            require(host->transport.recording(), "Recording did not start: " + host->message.toStdString());
            until("the take starts", recording);
            until("the take grows", [&] { return host->transport.recorded_frames() >= frames; });
        };
        const auto finish = [&] {
            host->dispatch(record_audio);
            until("the take ends", [&] { return !host->transport.recording() && host->pending_takes.empty() && !host->take_job.joinable(); });
        };
        const auto guitar = [&]() -> const Track& { return host->state.view.project->tracks[1]; };
        // Where a mark of the take sounds in the arrangement.
        const auto sounds = [&](const AudioRegion& region) {
            const auto* asset = find_asset(*host->state.view.project, region.asset);
            const TempoIndex timing(host->state.view.project->tempos, 48'000);
            std::vector<std::int64_t> found;
            const auto samples = asset->content->samples();
            for (std::uint64_t i = region.offset; i < region.offset + region.frames; ++i)
                if (std::abs(samples[i]) > 0.1f) found.push_back(static_cast<std::int64_t>(timing.frame(region.start).value + i - region.offset));
            return found;
        };
        const auto text = [](const std::vector<std::int64_t>& values) {
            std::string result;
            for (const auto value : values) result += std::to_string(value) + " ";
            return result;
        };

        // A new project with an empty clip on an audio-only track, played from between two beats with the metronome on. Play opens
        // the device, and nothing sounds until the next beat.
        {
            juce::PropertiesFile fresh(run.getChildFile("fresh.settings"), juce::PropertiesFile::Options{});
            Cable silence;
            auto first = std::make_unique<Workspace>(state.devices, &fresh, false);
            first->transport.manager.addAudioDeviceType(std::make_unique<LoopSystem>(silence));
            const auto track = TrackId{first->state.commit({Command{AddTrack{"Track 1"}}}).front()};
            first->state.commit({Command{RemoveInstrument{track}}, Command{AddClip{track, "Clip", {}, {bar}}}});
            first->dispatch(metronome_click);
            first->arrangement.seek({ticks_per_quarter / 4});
            first->dispatch(play);
            for (int i = 0; i < 4000 && silence.heard.size() < 30'000; ++i) {
                if (auto* device = dynamic_cast<LoopDevice*>(first->transport.manager.getCurrentAudioDevice()); device && first->transport.running())
                    device->step();
                first->timerCallback();
            }
            const auto sound = std::ranges::find_if(silence.heard, [](float sample) { return std::abs(sample) > 0.01f; });
            const auto place = sound - silence.heard.begin();
            require(place > 18'000 && place < 18'010, "The metronome misses the next beat: " + std::to_string(place));
        }

        const auto click = marks(run.getChildFile("marks.wav"), {5000, 40'000, 60'000}, 96'000);
        host->state.commit({Command{AdmitAudioAsset{"Marks", click}}, Command{AddTrack{"Marks"}}, Command{AddTrack{"Guitar"}}, Command{AddTrack{"Voice"}}});
        const auto ids = [&] { std::vector<TrackId> all; for (const auto& t : host->state.view.project->tracks) all.push_back(t.id); return all; }();
        host->state.commit({Command{SetTrackAudio{ids[0], host->state.view.project->assets[0].id, {}}}});

        // Nothing opens an input before the musician asks for one, and nothing records without an armed track.
        host->dispatch(play);
        until("playback", [&] { return host->transport.running(); });
        require(host->transport.input_count() == 0, "Playback opened the inputs");
        host->dispatch(stop);
        host->dispatch(record_audio);
        require(!host->transport.recording() && host->warning, "KJ recorded without an armed track");
        host->set_input(ids[1], {1, 1, true, false});
        require(host->transport.input_count() == 2 && host->transport.round_trip() == 700, "Arming did not open the inputs");

        // What answers a mark lies exactly on it.
        record(50'000);
        require(host->transport.round_trip() == 700 && files() == 1, "The take has no file");
        host->arrangement.repaint();
        require(image(*host, run.getChildFile("recording.png")), "Cannot capture the recording");
        const auto revision = host->state.view.revision;
        finish();
        require(guitar().regions.size() == 1 && host->state.view.revision == revision + 1, "The take is not one undo step: " + host->message.toStdString());
        require(sounds(guitar().regions[0]) == std::vector<std::int64_t>{5000, 40'000}, "The take is not aligned: " + text(sounds(guitar().regions[0])));
        require(guitar().regions[0].start.value == 0 && !host->warning, "The take starts late: " + host->message.toStdString());

        // A driver that hides a part of the delay is corrected by the measurement.
        cable.reported = 300;
        host->transport.manager.closeAudioDevice();
        host->transport.manager.restartLastAudioDevice();
        host->timerCallback();
        require(host->transport.round_trip() == 300, "The new delay was not read");
        require(host->transport.measure_round_trip(1), "The measurement did not start");
        until("the measurement", [&] { return !host->transport.measuring(); });
        require(host->transport.round_trip() == 700, "The measurement is wrong: " + host->message.toStdString());
        host->transport.manager.closeAudioDevice();
        host->transport.manager.restartLastAudioDevice();
        host->timerCallback();
        require(host->transport.round_trip() == 700, "The measurement was not remembered");

        // A second take in the middle mutes what it covers and keeps it.
        const auto quarter = Tick{ticks_per_quarter};
        host->arrangement.seek(quarter);
        record(20'000);
        host->dispatch(undo); // An edit while the take runs. The take goes to the project as it is when it ends.
        require(guitar().regions.empty(), "Undo waited for the take");
        host->dispatch(redo);
        finish();
        const auto active = std::ranges::count_if(guitar().regions, [](const auto& region) { return !region.muted; });
        require(guitar().regions.size() == 4 && active == 3, "The covered part is wrong: " + std::to_string(guitar().regions.size()));
        const auto newest = std::ranges::find(guitar().regions, quarter, [](const auto& region) { return region.muted ? Tick{-1} : region.start; });
        require(newest != guitar().regions.end() && sounds(*newest) == std::vector<std::int64_t>{40'000}, "The second take is not aligned");
        host->dispatch(undo);
        require(guitar().regions.size() == 1 && !guitar().regions[0].muted, "Undo did not bring the first take back");
        host->dispatch(redo);
        require(image(*host, run.getChildFile("takes.png")), "Cannot capture the takes");

        // Monitoring: an input comes out in the same block that brought it, while the arrangement stands still.
        host->dispatch(stop);
        host->set_input(ids[1], {1, 1, false, false});
        host->set_input(ids[2], {2, 1, false, true});
        until("monitoring", [&] { return host->transport.monitoring(); });
        step(4);
        cable.heard.clear();
        cable.second.assign(128, 0.0f);
        cable.second[50] = 0.5f;
        step(2);
        const auto loud = std::ranges::find_if(cable.heard, [](float sample) { return std::abs(sample) > 0.1f; });
        require(loud - cable.heard.begin() == 50, "Monitoring adds a delay: " + std::to_string(loud - cable.heard.begin()));

        // The metronome sounds while the arrangement plays and leaves no trace in the project.
        host->set_input(ids[2], {2, 1, false, false});
        const auto before = host->state.view.project;
        host->dispatch(metronome_click);
        host->arrangement.seek({});
        host->dispatch(play);
        until("playback with the metronome", [&] { return host->transport.running(); });
        cable.heard.clear();
        step(4);
        require(std::ranges::any_of(cable.heard, [](float sample) { return std::abs(sample) > 0.05f; }), "The metronome is silent");
        require(host->state.view.project == before && prefs.getBoolValue("metronome"), "The metronome changed the project");
        host->dispatch(metronome_click);
        host->dispatch(stop);

        // A saved project holds its takes, so their files go.
        require(files() == 2, "A take lost its file before the project was saved");
        host->state.save(file_path(run.getChildFile("Song.kj")));
        host->timerCallback();
        require(!host->state.dirty() && files() == 0, "The files of saved takes stayed: " + std::to_string(files()));

        // The device disappears in the middle. What was played stays.
        host->set_input(ids[1], {1, 1, true, false});
        const auto earlier = guitar().regions.size();
        host->arrangement.seek({ticks_per_quarter * 8});
        record(10'000);
        host->transport.manager.closeAudioDevice();
        until("the take without a device", [&] { return !host->transport.recording() && host->pending_takes.empty() && !host->take_job.joinable(); });
        require(guitar().regions.size() == earlier + 1, "A lost device lost the take: " + host->message.toStdString());

        // Closing the project ends the take first, and only then asks what to do with the changes.
        host->arrangement.seek({ticks_per_quarter * 12});
        record(10'000);
        host->cancelled_save_prompts = 0;
        host->request_close([] {});
        require(host->cancelled_save_prompts == 1u && !host->transport.recording() && guitar().regions.size() == earlier + 2, "Closing lost the take");
        host->cancelled_save_prompts.reset();

        // The settings page.
        host->dispatch(devices);
        auto& page = dynamic_cast<AudioSettings&>(host->settings_panel->current());
        page.sync();
        require(image(*host->settings_panel, run.getChildFile("settings-input.png")), "Cannot capture the input settings");
        page.restore();
        host->settings_window.reset();

        // A KJ that ended without closing leaves its files, and the next one offers them.
        const auto copy = run.getChildFile("kept.wav");
        const auto held = takes.findChildFiles(juce::File::findFiles, true, "*.wav");
        require(held.size() == 2 && held[0].copyFileTo(copy), "The unsaved takes have no files");
        host.reset();
        require(files() == 0, "A clean end left recordings behind");
        const auto lost = takes.getChildFile("0123456789abcdef0123456789abcdef");
        require(lost.createDirectory().wasOk() && copy.moveFileTo(lost.getChildFile("take.wav")), "Cannot prepare a lost take");
        host = std::make_unique<Workspace>(state.devices, &prefs, true);
        host->set_recordings(file_path(takes));
        require(host->recordings && host->recordings->recovered().size() == 1, "The lost take was not found");
        host->add_recovered_takes();
        until("the recovered take", [&] { return host->pending_takes.empty() && !host->take_job.joinable(); });
        require(host->state.view.project->assets.size() == 1 && host->state.view.project->tracks.empty(), "The lost take was not added");

        // ADR-117. A second in the middle is replaced. KJ plays one bar before it where there is one, and stops by itself.
        host.reset();
        juce::PropertiesFile ranges(run.getChildFile("ranges.settings"), juce::PropertiesFile::Options{});
        cable = {};
        host = std::make_unique<Workspace>(state.devices, &ranges, false);
        host->setSize(1280, 800);
        host->set_recordings(file_path(run.getChildFile("Ranges")));
        host->transport.manager.addAudioDeviceType(std::make_unique<LoopSystem>(cable));
        host->state.commit({Command{AdmitAudioAsset{"Marks", click}}, Command{AddTrack{"Marks"}}, Command{AddTrack{"Guitar"}}, Command{AddTrack{"Voice"}}});
        host->state.commit({Command{SetTrackAudio{ids[0], host->state.view.project->assets[0].id, {}}}});
        host->set_input(ids[1], {1, 1, true, false});
        record(90'000);
        finish();
        require(guitar().regions.size() == 1, "The take to replace is missing");
        // The recorded output holds the marks alone when the item that is being replaced is silent.
        const auto level = [&](const AudioRegion& region) {
            const auto samples = find_asset(*host->state.view.project, region.asset)->content->samples();
            float most{};
            for (auto at = region.offset; at < region.offset + region.frames; ++at) most = std::max(most, std::abs(samples[at]));
            return most;
        };
        const auto alone = level(guitar().regions[0]);
        const auto settled = [&] { return !host->transport.recording() && host->pending_takes.empty() && !host->take_job.joinable(); };
        const auto frame = [&](Tick at) { return static_cast<std::int64_t>(TempoIndex(host->state.view.project->tempos, 48'000).frame(at).value); };
        host->dispatch(punch_recording);
        host->arrangement.time_selection.reset();
        host->dispatch(record_audio);
        require(!host->transport.recording() && host->warning, "A punch started without a range");
        const Tick in{ticks_per_quarter}, out{ticks_per_quarter * 2};
        host->arrangement.time_selection = std::pair{in, out};
        host->transport.count_in = true;
        host->arrangement.seek({ticks_per_quarter * 3});
        const auto before_punch = host->state.view.revision;
        host->dispatch(record_audio);
        until("the count-in of the punch", [&] { return host->transport.counting(); });
        until("the punch", [&] { return host->transport.recorded_frames() > 60'000; });
        host->arrangement.repaint();
        require(image(*host, run.getChildFile("punch.png")), "Cannot capture the punch");
        until("the punch ends by itself", settled);
        host->transport.count_in = false;
        require(!host->transport.running() && host->transport.position() == Tick{}, "The playhead did not return to the start of the punch");
        require(host->state.view.revision == before_punch + 1, "The punch is not one undo step: " + host->message.toStdString());
        {
            const auto& items = guitar().regions;
            const auto punched = std::ranges::find_if(items, [&](const auto& item) { return !item.muted && item.start == in; });
            require(items.size() == 4 && punched != items.end(), "The punch is wrong: " + std::to_string(items.size()));
            require(punched->frames == static_cast<std::uint64_t>(frame(out) - frame(in)), "The punch does not fill its range");
            require(sounds(*punched) == std::vector<std::int64_t>{40'000}, "The punch is not aligned: " + text(sounds(*punched)));
            require(std::abs(level(*punched) - alone) < 0.001f, "The replaced item was heard during the punch");
            require(punched->offset >= 24'000 && find_asset(*host->state.view.project, punched->asset)->metadata.frames > punched->offset + punched->frames,
                    "The recording keeps nothing around the punch");
            const auto head = std::ranges::find_if(items, [](const auto& item) { return !item.muted && item.start == Tick{}; });
            require(head != items.end() && region_end(*host->state.view.project, *head) == in && head->fade_out == 48, "The item before the punch is wrong");
        }
        // Stopped before the punch begins, nothing changes.
        host->arrangement.time_selection = std::pair{Tick{ticks_per_quarter * 8}, Tick{ticks_per_quarter * 9}};
        host->arrangement.seek({});
        const auto unpunched = host->state.view.revision;
        host->dispatch(record_audio);
        until("the bar before the punch", [&] { return host->transport.running(); });
        step(4);
        host->dispatch(record_audio);
        until("the cancelled punch", settled);
        require(host->state.view.revision == unpunched, "A punch that never began changed the project");

        // Three passes and a part of the fourth in one item. The marks repeat in each of them. The old items are silent meanwhile.
        host->dispatch(loop_recording);
        host->arrangement.time_selection = std::pair{in, out};
        host->dispatch(record_audio);
        until("the fourth pass", [&] { return host->transport.recording_pass() == 4; });
        until("a part of it", [&] { return host->transport.recorded_frames() >= 3 * 24'000 + 700 + 18'000; });
        require(host->transport.position() >= in && host->transport.position() < out, "The loop left its range");
        host->arrangement.repaint();
        require(image(*host, run.getChildFile("loop.png")), "Cannot capture the loop");
        host->dispatch(record_audio);
        until("the loop ends", settled);
        require(host->state.view.revision == unpunched + 1, "The loop is not one undo step: " + host->message.toStdString());
        {
            const auto& items = guitar().regions;
            const auto looped = std::ranges::find_if(items, [&](const auto& item) { return !item.muted && item.start == in; });
            require(looped != items.end() && looped->takes.size() == 3 && looped->take == 2, "The loop made other takes: " + host->message.toStdString());
            const auto region = *looped;
            require(region.frames == 24'000 && region.offset == 700 + 2 * 24'000, "The chosen take is not the last whole one");
            for (std::uint32_t take = 0; take < 4; ++take) {
                host->state.commit({Command{SelectTake{region.id, take}}});
                const auto now = *std::ranges::find(guitar().regions, region.id, &AudioRegion::id);
                require(sounds(now) == std::vector<std::int64_t>{40'000}, "Take " + std::to_string(take + 1) + " is not aligned: " + text(sounds(now)));
                require(std::abs(level(now) - alone) < 0.001f, "The replaced item was heard in the loop");
            }
            for (int take = 0; take < 4; ++take) host->dispatch(undo);
        }
        require(image(*host, run.getChildFile("loop-takes.png")), "Cannot capture the takes of the loop");
        host->dispatch(undo);
        require(host->state.view.revision != unpunched && std::ranges::none_of(guitar().regions, [](const auto& item) { return !item.takes.empty(); }),
                "Undo kept the loop");
        // An effect that delays the music shifts neither the passes nor their marks.
        host->state.commit({Command{AddInsert{ids[0].value, "kj.limiter", 0}}});
        host->dispatch(record_audio);
        until("the third pass with a delay", [&] { return host->transport.recording_pass() == 3; });
        require(host->transport.latency_status().latency > 0, "The limiter has no delay");
        host->dispatch(record_audio);
        until("the delayed loop ends", settled);
        {
            const auto looped = std::ranges::find_if(guitar().regions, [&](const auto& item) { return !item.muted && item.start == in; });
            require(looped != guitar().regions.end() && looped->takes.size() == 1 && looped->take == 1, "The delayed loop made other takes");
            const auto first = AudioRegion{looped->id, looped->asset, in, looped->takes[0].offset, looped->frames};
            require(sounds(*looped) == std::vector<std::int64_t>{40'000} && sounds(first) == sounds(*looped),
                    "A delayed take is not aligned: " + text(sounds(first)) + "/ " + text(sounds(*looped)));
        }
        host->dispatch(undo);
        host->dispatch(undo);
        host->dispatch(loop_recording);
        require(host->transport.recording_mode == RecordingMode::free, "The loop mode did not turn off");
        host->arrangement.time_selection.reset();

        // Recording goes on where the arrangement ends.
        host->set_input(ids[2], {1, 1, true, false});
        host->set_input(ids[1], {1, 1, false, false});
        host->arrangement.seek(playback_extent(*host->state.view.project));
        const auto ending = host->transport.position();
        record(5000);
        finish();
        require(host->state.view.project->tracks[2].regions.at(0).start == ending, "A take from the end landed elsewhere");
        host->dispatch(undo);

        // ADR-130: a take that no longer fits in memory plays from the disk, from the first frame and after a jump.
        host->set_input(ids[2], {2, 1, true, false});
        host->arrangement.seek({});
        {
            struct SmallMemory {
                SmallMemory() {
                    // The smallest budget that still takes a recording, now that the project holds others. It goes to the disk.
                    std::vector<float> probe(480'000, 0.125f);
                    for (std::uint64_t budget = 1024 * 1024;; budget += 256 * 1024) {
                        override_audio_memory_budget(budget);
                        try {
                            require(AssetMedia::create(48'000, 1, probe)->on_disk(), "The probe stayed in memory");
                            return;
                        } catch (const Error&) {}
                    }
                }
                ~SmallMemory() { override_audio_memory_budget(0); }
            } small;
            cable.second.resize(550'000);
            for (std::size_t i = 0; i < cable.second.size(); ++i) cable.second[i] = static_cast<float>(i % 977 + 1) / 4000.0f;
            record(485'000);
            finish();
        }
        cable.second.clear();
        const auto streamed = host->state.view.project->tracks[2].regions.at(0);
        const auto content = find_asset(*host->state.view.project, streamed.asset)->content;
        require(content->on_disk(), "The long take stayed in memory");
        for (const auto place : {Tick{}, Tick{4 * ticks_per_quarter}}) {
            host->arrangement.seek(place);
            const auto began = static_cast<std::size_t>(TempoIndex(host->state.view.project->tempos, 48'000).frame(place).value);
            cable.heard.clear();
            host->dispatch(play);
            until("playback from the disk", [&] { return cable.heard.size() > 200'000; });
            host->dispatch(stop);
            // The other tracks are silent here except for single marks, so the ramp of the take is what the output holds.
            const auto samples = content->samples();
            const auto start = static_cast<std::size_t>(std::ranges::find_if(cable.heard, [](float value) { return value != 0.0f; }) - cable.heard.begin());
            std::size_t differ{};
            double level{};
            for (std::size_t i = 1000; i < 100'000; ++i) {
                const auto expected = samples[static_cast<std::size_t>(streamed.offset) + began + i];
                if (i == 1000) level = cable.heard[start + i] / expected;
                differ += std::abs(cable.heard[start + i] - level * expected) > 0.001;
            }
            require(level > 0.1 && differ < 10, "Playback from the disk differs in " + std::to_string(differ) + " samples, level " + std::to_string(level));
        }
        require(host->transport.take_disk_misses() == 0, "The disk was late");
        host->dispatch(undo);
        host.reset(); // Before the settings that it writes.
        run.getChildFile("recording.txt").replaceWithText("PASS\n");
        return 0;
    } catch (const std::exception& error) {
        run.getChildFile("recording.txt").replaceWithText(juce::String("FAIL: ") + error.what() + "\n");
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}

// The same with the default device of this computer and a cable, or a loopback, from output 1 to input 1. Not part of the test
// suite, because it needs hardware. It plays noise bursts.
int Workspace::verify_recording_device(const juce::File& directory) {
    juce::StringArray report;
    int result = 1;
    try {
        require(directory.createDirectory().wasOk(), "Cannot create the folder");
        juce::PropertiesFile prefs(directory.getChildFile("device.settings"), juce::PropertiesFile::Options{});
        auto host = std::make_unique<Workspace>(state.devices, &prefs, false);
        host->set_recordings(file_path(directory.getChildFile("Recordings")));
        const auto until = [&](const std::string& what, auto condition) {
            for (int i = 0; i < 1000; ++i) {
                host->timerCallback();
                if (condition()) return;
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            throw std::runtime_error("Timed out: " + what + "  /  " + host->message.toStdString());
        };
        auto& player = host->transport;
        require(player.open_inputs(), "The inputs did not open: " + player.error().toStdString());
        // A sound server offers any number of channels and leaves the ones that its source lacks silent.
        auto setup = player.manager.getAudioDeviceSetup();
        setup.inputChannels.clear();
        setup.inputChannels.setRange(0, 2, true);
        setup.sampleRate = 48'000;
        if (const auto size = juce::SystemStats::getEnvironmentVariable("KJ_VERIFY_BUFFER", {}).getIntValue()) setup.bufferSize = size;
        const auto failure = player.manager.setAudioDeviceSetup(setup, true);
        require(failure.isEmpty(), "The device refused two inputs at 48 kHz: " + failure.toStdString());
        host->timerCallback();
        report.add("Device: " + player.device_key());
        report.add("Reported round trip: " + juce::String(player.reported_round_trip()) + " frames");
        const auto rate = static_cast<int>(player.output_rate());
        for (int i = 0; i < 3; ++i) {
            require(player.measure_round_trip(1), "The measurement did not start");
            until("the measurement", [&] { return !player.measuring(); });
            report.add("Measurement: " + player.probe_message);
        }
        require(player.measured_round_trip.has_value(), "Nothing was measured");
        host->state.commit({Command{AdmitAudioAsset{"Marks", marks(directory.getChildFile("marks.wav"), {24'000, 48'000, 72'000}, 96'000)}},
                            Command{AddTrack{"Marks"}}, Command{AddTrack{"Take"}}});
        const auto tracks = host->state.view.project->tracks;
        host->state.commit({Command{SetTrackAudio{tracks[0].id, host->state.view.project->assets[0].id, {}}}, Command{SetTrackInput{tracks[1].id, {1, 1, true, false}}}});
        host->dispatch(record_audio);
        until("the take", [&] { return player.recorded_frames() > static_cast<std::uint64_t>(2 * rate); });
        host->dispatch(record_audio);
        until("the end of the take", [&] { return !player.recording() && host->pending_takes.empty() && !host->take_job.joinable(); });
        report.add("Take: " + host->message);
        const auto& region = host->state.view.project->tracks[1].regions.at(0);
        const auto samples = find_asset(*host->state.view.project, region.asset)->content->samples();
        bool aligned = true;
        for (const auto place : {0.5, 1.0, 1.5}) {
            // The largest sample within 100 ms of the mark. Resampling and converters may spread it.
            const auto expected = static_cast<std::int64_t>(place * rate) + static_cast<std::int64_t>(region.offset);
            std::int64_t best{};
            float level{};
            for (auto at = -rate / 10; at < rate / 10; ++at)
                if (const auto value = std::abs(samples[static_cast<std::size_t>(expected + at)]); value > level) { level = value; best = at; }
            report.add("Mark at " + juce::String(place, 1) + " s: " + juce::String(best) + " frames off, level " + juce::String(level, 3));
            aligned &= level > 0.05f && std::abs(best) <= 1;
        }
        require(aligned, "The take is not aligned");
        report.add("PASS");
        result = 0;
    } catch (const std::exception& error) {
        report.add(juce::String("FAIL: ") + error.what());
    }
    directory.getChildFile("recording-device.txt").replaceWithText(report.joinIntoString("\n") + "\n");
    std::cout << report.joinIntoString("\n") << '\n';
    return result;
}

} // namespace kj::ui

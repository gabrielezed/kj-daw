#include <kj/atomic_file.hpp>
#include <kj/composition.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/wave_export.hpp>

#include <algorithm>
#include <chrono>
#include <iostream>
#include <thread>

int main(int argc, char** argv) {
    using namespace kj;
    using namespace std::chrono_literals;
    try {
        if (argc != 4) return 2;
        const auto project = load_project(argv[2]);
        const auto devices = make_application_devices();
        const std::string_view mode = argv[1];
        if (mode == "retained") {
            save_wave(argv[3], render_signal(project, {48'000, {}, true}, devices).audio);
        } else if (mode == "playback") {
            const auto plan = prepare_playback(project, 48'000, devices);
            if (plan.voices.size() <= 8192 || !plan.unavailable.empty()) return 1;
            const auto mix = prepare_mix(project, plan, true);
            MixScratch scratch;
            std::array<float, playback_block> left{}, right{};
            const auto& last = plan.voices.back();
            for (auto block = last.begin; block < last.tail_end; block += playback_block) {
                mix_stereo(plan, mix, block, left, right, scratch);
                if (std::ranges::any_of(left, [](float sample) { return sample != 0; })) return 0;
            }
            return 1;
        } else if (mode == "atomic-faults") {
            const OutputDestination target(argv[3]);
            bool no_space{}, short_write{}, stream_failure{};
            try { AtomicFile file(target, true, ~std::uint64_t{}); }
            catch (const Error& e) { no_space = e.code == ErrorCode::io; }
            try {
                AtomicFile file(target, true, 44);
                file.stream() << "short";
                file.seal();
            } catch (const Error& e) { short_write = e.code == ErrorCode::io; }
            try {
                AtomicFile file(target, true, 44);
                file.stream().setstate(std::ios::badbit);
                file.seal();
            } catch (const Error& e) { stream_failure = e.code == ErrorCode::io; }
            return no_space && short_write && stream_failure ? 0 : 1;
        } else {
            ExportControl control;
            const auto target = select_wave_destination(argv[3]);
            const auto progress = [&](ExportProgress progress) {
                if (mode == "cancel-prepare" && progress.stage == ExportStage::preparing) control.cancel();
                if (mode == "cancel-finalize" && progress.stage == ExportStage::finalizing) control.cancel();
                if (mode == "destination-appeared" && progress.stage == ExportStage::finalizing) {
                    std::ofstream later(target.path(), std::ios::binary);
                    later << "new destination";
                }
                if (progress.stage != ExportStage::rendering || progress.completed_frames < 196'608) return;
                if (mode == "cancel-render") {
                    if (!control.cancel()) throw std::runtime_error("Cancellation lost before publication");
                } else if (mode == "park") {
                    std::cout << "staging" << std::endl;
                    std::this_thread::sleep_for(30s);
                    throw std::runtime_error("The parent did not terminate the staged writer");
                }
            };
            WaveExportResult result{};
            try {
                result = export_wave(project, {48'000, {}, true}, devices, target, true,
                    control, progress, mode == "odd-blocks" ? ExportBuffering{97, 4094} : ExportBuffering{});
            } catch (const Error& e) {
                if (mode == "destination-appeared" && e.code == ErrorCode::conflict) return 0;
                throw;
            }
            if (mode != "odd-blocks" || result.channels != 2 || control.cancel()) return 1;
        }
        return 0;
    } catch (const AudioCancelled&) {
        return std::string_view(argv[1]).starts_with("cancel-") ? 0 : 1;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}

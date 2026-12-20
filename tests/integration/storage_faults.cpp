#include "core/WorkspaceState.hpp"
#include "../test_devices.hpp"
#include <kj/asset_media.hpp>

#include <chrono>
#include <fstream>
#include <iostream>
#include <thread>

namespace {
std::string_view point;
std::filesystem::path checkpoint_file;
}

namespace kj {
void storage_checkpoint(std::string_view name) {
    if (point == "history-full" && name == "history-before-head")
        throw Error(ErrorCode::io, "Injected failure between checkpoint and head publication");
    if (point == "storage-full" && name == "partial-payload")
        throw Error(ErrorCode::io, "Injected storage write failure");
    if (point == "confirmation-error" && name == "after-publication")
        throw Error(ErrorCode::io, "Injected failure after the native move");
    if (name != point) return;
    std::ofstream(checkpoint_file) << name;
    auto resume = checkpoint_file;
    resume += ".resume";
    while (!std::filesystem::exists(resume))
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
}
} // namespace kj

int main(int argc, char** argv) {
    if (argc != 5) return 2;
    try {
        const auto mode = std::string_view(argv[1]);
        const auto path = std::filesystem::path(argv[2]);
        point = argv[3];
        checkpoint_file = argv[4];
        auto owner = std::make_shared<kj::ProjectStorage>(path);
        if (mode == "history-rollback") {
            const auto saved = owner->open().saved;
            if (!saved) return 2;
            const auto before = kj::ProjectStorage::history_token(owner->versions(), 0);
            auto changed = *saved;
            changed.name = "Unpublished";
            try {
                owner->checkpoint(changed, "Failed", "test");
                return 3;
            } catch (const kj::Error& error) {
                if (error.code != kj::ErrorCode::io || before != kj::ProjectStorage::history_token(owner->versions(), 0))
                    return 4;
            }
        } else if (mode == "asset-save") {
            kj::Session session(kj::Project{"Asset recovery", 120'000, 1, {}}, kj::test::devices());
            const kj::Command changes[]{kj::AdmitAudioAsset{"Pulse",
                kj::AssetMedia::import(path.parent_path() / "asset-input.wav")}};
            owner->save(*session.commit(0, changes).state.project);
        } else if (mode == "pattern-save") {
            auto opened = owner->open();
            if (!opened.saved || opened.saved->patterns.empty()) return 2;
            const auto pattern = opened.saved->patterns.front().id;
            kj::Session session(std::move(*opened.saved), kj::test::devices());
            const kj::Command changes[]{kj::RenamePattern{pattern, "Recovered Signal"}};
            owner->save(*session.commit(0, changes).state.project);
        } else if (mode == "save") {
            kj::Session session(kj::Project{"Newer", 137'000, 1, {}}, kj::test::devices());
            const kj::Command changes[]{kj::AddTempoPoint{{3840}, 158'125}, kj::AddMeterPoint{{3840}, {6, 8}},
                kj::AddTrack{"Recoverable Synth"}, kj::AssignInstrument{{1}, "kj.poly-synth"},
                kj::SetDeviceParameter{{1}, "waveform", std::int32_t{2}}, kj::SetTrackPan{{1}, 500},
                kj::SetMasterGain{-300}};
            owner->save(*session.commit(0, changes).state.project);
        } else if (mode == "recover") {
            (void)owner->publish_candidate();
        } else if (mode == "discard") {
            (void)owner->keep_saved();
        } else if (mode == "hold") {
            kj::storage_checkpoint("held");
        } else if (mode == "dirty") {
            auto opened = owner->open();
            if (!opened.saved) return 2;
            kj::ui::WorkspaceState workspace;
            workspace.replace(std::move(*opened.saved), owner->path(), owner);
            workspace.commit({kj::AddTrack{"Unsaved"}});
            kj::storage_checkpoint("dirty-ready");
            try {
                workspace.save(path);
                return 3;
            } catch (const std::exception&) {
                const auto& tracks = workspace.view.project->tracks;
                if (!workspace.dirty() || tracks.empty() || tracks.back().name != "Unsaved") return 4;
                std::cout << "Workspace edits retained\n";
            }
        } else {
            return 2;
        }
    } catch (const kj::Error& error) {
        std::cerr << kj::code_name(error.code) << ": " << error.what() << '\n';
        return 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

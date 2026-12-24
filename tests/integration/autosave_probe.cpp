// Writes recovery copies without a pause until its process is killed (PERSIST-002). Each copy holds one track more.
#include <kj/asset_media.hpp>
#include <kj/autosave.hpp>
#include <kj/session.hpp>

#include <iostream>

int main(int argc, char** argv) try {
    if (argc != 3) return 2;
    const std::filesystem::path root(argv[1]), project(argv[2]);
    kj::Session session(kj::Project{"Probe", 120'000, 1, {}});
    auto autosave = kj::AutosaveSession::create(root);
    for (unsigned i = 0;; ++i) {
        const auto audio = kj::AssetMedia::create(48'000, 1, std::vector<float>(20'000, static_cast<float>(i % 1000) / 1000.0f));
        const std::vector<kj::Command> commands{kj::AddTrack{"Track"}, kj::AdmitAudioAsset{"Audio", audio}};
        session.commit(session.snapshot().revision, commands);
        autosave.write(*session.snapshot().project, {"Probe", project});
        std::cout << i + 1 << std::endl; // This many copies are complete.
    }
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}

#pragma once

#include <kj/assets.hpp>

#include <filesystem>

namespace kj {

inline constexpr std::size_t retained_audio_asset_bytes = 256 * 1024 * 1024;
std::string sha256(std::span<const std::uint8_t>);

class AssetMedia {
public:
    // The local client obtains explicit file selection before calling import.
    // The resulting handle grants access only to these validated bytes.
    static std::shared_ptr<const AudioAssetContent> import(const std::filesystem::path&);
    static std::shared_ptr<const AudioAssetContent> load(const std::filesystem::path&,
                                                        const AudioAssetMetadata&);
private:
    static std::shared_ptr<const AudioAssetContent> read(const std::filesystem::path&,
                                                        const AudioAssetMetadata*);
};

} // namespace kj

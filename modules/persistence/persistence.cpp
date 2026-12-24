#include <kj/persistence.hpp>

#include <kj/records.hpp>
#include <kj/legacy_instruments.hpp>

#include <fstream>
#include <iomanip>
#include <utility>

namespace kj {
#ifdef KJ_PERSISTENCE_TEST
void storage_checkpoint(std::string_view);
#endif
namespace {

Record next(std::istream& stream) {
    std::string line;
    if (!read_record(stream, line)) throw Error(ErrorCode::format, "Truncated project");
    return Record(std::move(line));
}

bool flag(Record& record) {
    const auto value = record.integer<unsigned>();
    if (value > 1) throw Error(ErrorCode::format, "Expected a binary mixer flag");
    return value == 1;
}

AutomationPoint curve_point(Record& record, unsigned format) {
    AutomationPoint point{{record.integer<std::int64_t>()}, record.integer<int>()};
    if (format >= 19 && record.more()) {
        // Format 19 adds the segment curve. Straight segments keep two fields.
        point.curve = record.integer<int>();
        if (!point.curve) throw Error(ErrorCode::format, "Invalid automation curve");
    }
    return point;
}

constexpr std::size_t blob_chunk = 480;
constexpr std::string_view hex = "0123456789abcdef";

DeviceState read_device(Record& track, std::istream& stream, std::size_t& total) {
    DeviceState state{track.name(), track.integer<unsigned>()};
    const auto parameters = track.integer<std::size_t>(), bytes = track.integer<std::size_t>();
    if (parameters > device_max_parameters || bytes > device_max_opaque)
        throw Error(ErrorCode::limit, "Device state exceeds its limit");
    total += state.type.size() + bytes + parameters * device_parameter_weight;
    if (total > max_project_device_bytes) throw Error(ErrorCode::limit, "Project device state exceeds its limit");
    for (std::size_t i = 0; i < parameters; ++i) {
        auto record = next(stream);
        if (record.word() != "parameter") throw Error(ErrorCode::format, "Expected device parameter");
        auto id = record.word();
        total += id.size();
        if (total > max_project_device_bytes) throw Error(ErrorCode::limit, "Project device state exceeds its limit");
        state.parameters.push_back({std::move(id), decode_parameter(record.word())});
        record.end();
    }
    std::vector<std::uint8_t> opaque;
    opaque.reserve(bytes);
    for (std::size_t offset = 0; offset < bytes; offset += blob_chunk) {
        auto record = next(stream);
        if (record.word() != "device-blob") throw Error(ErrorCode::format, "Expected device state bytes");
        const auto token = record.word();
        if (token.size() != 2 * std::min(blob_chunk, bytes - offset))
            throw Error(ErrorCode::format, "Invalid device state byte count");
        for (std::size_t i = 0; i < token.size(); i += 2) {
            const auto upper = hex.find(token[i]), lower = hex.find(token[i + 1]);
            if (upper == hex.npos || lower == hex.npos) throw Error(ErrorCode::format, "Invalid device state hex");
            opaque.push_back(static_cast<std::uint8_t>(upper * 16 + lower));
        }
        record.end();
    }
    state.opaque = std::move(opaque);
    validate_device_state(state);
    return state;
}

} // namespace

namespace {

Project read_records(std::istream& stream, unsigned format) {
    auto metadata = next(stream);
    if (metadata.word() != "project") throw Error(ErrorCode::format, "Expected project metadata");
    Project project;
    project.name = metadata.name();
    if (format < 3) project.tempos.front().milli_bpm = metadata.integer<unsigned>();
    project.next_id = metadata.integer<std::uint64_t>();
    if (format >= 2) project.next_source_id = metadata.integer<std::uint64_t>();
    if (format >= 3) {
        project.next_timing_id = metadata.integer<std::uint64_t>();
        project.tempos.clear();
        project.meters.clear();
    }
    if (format >= 4) project.master_gain = metadata.integer<int>();
    metadata.end();
    if (format >= 6) {
        auto manifest = next(stream);
        if (manifest.word() != "assets") throw Error(ErrorCode::format, "Expected an asset manifest");
        if (manifest.integer<unsigned>() != 1) throw Error(ErrorCode::version, "Unsupported asset manifest");
        project.next_asset_id = manifest.integer<std::uint64_t>();
        const auto count = manifest.integer<std::size_t>();
        manifest.end();
        if (count > max_audio_assets) throw Error(ErrorCode::limit, "Too many audio assets");
        project.assets.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            auto asset = next(stream);
            if (asset.word() != "audio-asset") throw Error(ErrorCode::format, "Expected an audio asset");
            project.assets.push_back({
                {asset.integer<std::uint64_t>()}, asset.name(),
                {asset.word(), asset.word(), asset.integer<std::uint64_t>(), asset.integer<unsigned>(),
                 asset.integer<unsigned>(), asset.integer<std::uint64_t>()},
            });
            // Format 23 appends the confirmed tempo, if any.
            if (format >= 23 && asset.more())
                project.assets.back().tempo = AssetTempo{asset.integer<unsigned>(), asset.integer<std::uint64_t>(), asset.integer<unsigned>()};
            asset.end();
        }
    }

    Track* track = nullptr;
    Group* group = nullptr;
    bool routed = false, arranged = false, master = false;
    MidiSource* source = nullptr;
    Pattern* pattern = nullptr;
    bool pattern_section = false;
    std::size_t device_bytes{};
    const auto record_limit = (format == 1 ? max_entities : (format >= 10 ? 5 : format >= 9 ? 4 : format >= 8 ? 3 : 2) * max_entities + 2 * max_timing_points) +
        (format >= 11 ? max_automation_lanes + max_automation_points : 0) + (format >= 22 ? 2 * max_control_points : 0);
    Automation* lane = nullptr;
    ControlLane* control = nullptr;
    for (std::size_t count = 0;; ++count) {
        auto record = next(stream);
        const auto kind = record.word();
        if (kind == "end") {
            record.end();
            std::string trailing;
            if (read_record(stream, trailing)) throw Error(ErrorCode::format, "Data after project end");
            break;
        }
        if (count == record_limit) throw Error(ErrorCode::limit, "Too many project records");
        if (format >= 11 && kind == "automation" && (track || group || master) && !pattern_section) {
            // Formats 11+: an automation lane of the current track, group or master, followed by its points.
            auto& lanes = track ? track->automation : group ? group->automation : project.master_automation;
            if (lanes.size() >= max_automation_lanes) throw Error(ErrorCode::limit, "Too much automation");
            lanes.push_back({{record.integer<std::uint64_t>()}, record.name(), {}});
            lane = &lanes.back();
        } else if (format >= 11 && kind == "point" && lane) {
            if (lane->points.size() >= max_automation_points) throw Error(ErrorCode::limit, "Too much automation");
            lane->points.push_back(curve_point(record, format));
        } else if (format >= 22 && kind == "control" && source) {
            // Format 22 follows the notes of a source with its MIDI control lanes and their points.
            const auto id = decode_control(record.word());
            if (!id) throw Error(ErrorCode::format, "Unknown MIDI control");
            source->controls.push_back({*id, {}});
            control = &source->controls.back();
        } else if (kind == "point" && control) {
            control->points.push_back(curve_point(record, format));
        } else if (format >= 7 && kind == "pattern" && project.pattern_placements.empty()) {
            pattern_section = true;
            lane = nullptr;
            project.patterns.push_back({{record.integer<std::uint64_t>()}, record.name(),
                                        {record.integer<std::int64_t>()}, {}});
            pattern = &project.patterns.back();
        } else if (format >= 7 && kind == "pattern-lane" && pattern) {
            pattern->lanes.push_back({{record.integer<std::uint64_t>()}, record.name(),
                                      {record.integer<std::uint64_t>()}, {record.integer<std::uint64_t>()}});
        } else if (format >= 7 && kind == "pattern-placement") {
            pattern_section = true;
            pattern = nullptr;
            project.pattern_placements.push_back({{record.integer<std::uint64_t>()},
                                                  {record.integer<std::uint64_t>()},
                                                  {record.integer<std::int64_t>()}});
        } else if (pattern_section) {
            throw Error(ErrorCode::format, "Unexpected record in pattern section");
        } else if (format >= 8 && kind == "group") {
            if (project.groups.size() >= max_groups) throw Error(ErrorCode::limit, "Too many groups");
            project.groups.push_back({{record.integer<std::uint64_t>()}, record.name(), record.integer<int>()});
            group = &project.groups.back();
            track = nullptr;
            lane = nullptr;
        } else if (format >= 10 && kind == "master" && !master) {
            // Format 10 writes the master insert chain after the groups.
            master = true;
            track = nullptr;
            group = nullptr;
            lane = nullptr;
        } else if (format >= 8 && kind == "insert" && (track || group || master)) {
            auto& chain = track ? track->inserts : group ? group->inserts : project.master_inserts;
            if (chain.size() >= max_chain) throw Error(ErrorCode::limit, "Too many inserts");
            chain.push_back({{record.integer<std::uint64_t>()}, record.name(), record.integer<int>(), flag(record)});
            if (format >= 10) {
                // Format 10 appends the processor effect configuration to every insert record.
                const auto stateful = record.integer<unsigned>();
                if (stateful > 1) throw Error(ErrorCode::format, "Expected an insert state flag");
                if (format >= 20 && record.more()) {
                    // Format 20 adds the key channel and its tap. Effects that listen to themselves omit them.
                    chain.back().key.channel = record.integer<std::uint64_t>();
                    chain.back().key.pre = flag(record);
                    if (!chain.back().key.channel) throw Error(ErrorCode::format, "Expected an insert key channel");
                }
                if (stateful) {
                    record.end();
                    auto device = next(stream);
                    if (device.word() != "insert-device") throw Error(ErrorCode::format, "Expected insert device state");
                    chain.back().state = read_device(device, stream, device_bytes);
                    device.end();
                    continue;
                }
            }
        } else if (group || master) {
            throw Error(ErrorCode::format, "Unexpected record in group section");
        } else if (format >= 9 && kind == "lane" && track && !arranged) {
            arranged = true;
            track->parent = {record.integer<std::uint64_t>()};
            if (format == 9) {
                // Format 9 stored one whole-file placement per track. Map it to a region.
                const AudioAssetId asset{record.integer<std::uint64_t>()};
                const Tick start{record.integer<std::int64_t>()};
                if (asset.value) {
                    const auto* media = find_asset(project, asset);
                    if (!media) throw Error(ErrorCode::invalid, "Track audio is absent from the manifest");
                    if (project.next_id > max_entity_id) throw Error(ErrorCode::limit, "Entity ID space exhausted");
                    track->regions.push_back({{project.next_id++}, asset, start, 0, media->metadata.frames});
                } else if (start.value != 0) throw Error(ErrorCode::invalid, "Empty audio region has an offset");
            }
        } else if (format >= 10 && kind == "region" && track) {
            if (track->regions.size() >= max_audio_regions) throw Error(ErrorCode::limit, "Too many audio regions");
            track->regions.push_back({{record.integer<std::uint64_t>()}, {record.integer<std::uint64_t>()},
                                      {record.integer<std::int64_t>()}, record.integer<std::uint64_t>(),
                                      record.integer<std::uint64_t>()});
            if (format >= 12) {
                // Format 12 appends the fade-in and fade-out lengths in asset frames.
                track->regions.back().fade_in = record.integer<std::uint64_t>();
                track->regions.back().fade_out = record.integer<std::uint64_t>();
            }
            if (format >= 13) {
                // Format 13 appends gain, muted, reversed and colour.
                auto& item = track->regions.back();
                item.gain = record.integer<int>();
                item.muted = record.integer<int>() != 0;
                item.reversed = record.integer<int>() != 0;
                item.colour = record.integer<std::uint32_t>();
            }
            // Format 14 appends the item group.
            if (format >= 14) track->regions.back().group = record.integer<std::uint32_t>();
            // Format 15 appends the take gain.
            if (format >= 15) track->regions.back().take_gain = record.integer<int>();
            // Format 16 appends the active take position and the alternate takes as ASSET OFFSET GAIN triples.
            if (format >= 16) {
                auto& item = track->regions.back();
                item.take = record.integer<std::uint32_t>();
                const auto takes = record.integer<std::uint32_t>();
                if (takes >= max_audio_takes) throw Error(ErrorCode::limit, "Too many audio takes");
                for (std::uint32_t i = 0; i < takes; ++i)
                    item.takes.push_back({{record.integer<std::uint64_t>()}, record.integer<std::uint64_t>(), record.integer<int>()});
            }
            // Format 21 appends stretch and pitch. Regions that play their source unchanged omit them.
            if (format >= 21 && record.more()) {
                track->regions.back().stretch = record.integer<std::uint32_t>();
                track->regions.back().pitch = record.integer<int>();
            }
        } else if (format >= 8 && kind == "route" && track && !routed) {
            routed = true;
            track->output = {record.integer<std::uint64_t>()};
            if (format < 24) {
                // One unnamed send after the fader. A level without a destination was never heard.
                const GroupId destination{record.integer<std::uint64_t>()};
                const auto gain = record.integer<int>();
                if (destination.value) {
                    if (project.next_id > max_entity_id) throw Error(ErrorCode::limit, "Entity ID space exhausted");
                    track->sends.push_back({{project.next_id++}, destination, gain});
                }
            }
        } else if (format >= 24 && kind == "send" && track) {
            if (track->sends.size() >= max_sends) throw Error(ErrorCode::limit, "Too many sends");
            track->sends.push_back({{record.integer<std::uint64_t>()}, {record.integer<std::uint64_t>()},
                                    record.integer<int>(), flag(record), flag(record)});
        } else if (format >= 3 && kind == "tempo" && project.meters.empty() && !source && !track) {
            if (project.tempos.size() == max_timing_points) throw Error(ErrorCode::limit, "Too many tempo points");
            const TempoPointId id{record.integer<std::uint64_t>()};
            const Tick start{record.integer<std::int64_t>()};
            const auto milli_bpm = record.integer<unsigned>();
            bool ramp = false;
            if (format >= 17 && record.more()) {
                const auto value = record.integer<unsigned>();
                if (value > 1) throw Error(ErrorCode::format, "Expected a binary tempo ramp flag");
                ramp = value == 1;
            }
            project.tempos.push_back({id, start, milli_bpm, ramp});
        } else if (format >= 3 && kind == "meter" && !source && !track) {
            if (project.meters.size() == max_timing_points) throw Error(ErrorCode::limit, "Too many meter points");
            project.meters.push_back({{record.integer<std::uint64_t>()}, {record.integer<std::int64_t>()},
                                      {record.integer<unsigned>(), record.integer<unsigned>()}});
        } else if (format >= 18 && kind == "marker" && !source && !track) {
            // Format 18 writes named sections between the meter points and the sources.
            if (project.markers.size() == max_markers) throw Error(ErrorCode::limit, "Too many markers");
            project.markers.push_back({{record.integer<std::uint64_t>()}, record.name(),
                                       {record.integer<std::int64_t>()}, {record.integer<std::int64_t>()}});
        } else if (format >= 2 && kind == "source" && !track) {
            project.sources.push_back({{record.integer<std::uint64_t>()}, record.name(),
                                       {record.integer<std::int64_t>()}, {}});
            source = &project.sources.back();
            control = nullptr;
        } else if (kind == "track") {
            control = nullptr;
            project.tracks.push_back({{record.integer<std::uint64_t>()}, record.name(), {}});
            routed = arranged = false;
            track = &project.tracks.back();
            lane = nullptr;
            if (format >= 4) {
                track->mix = {record.integer<int>(), record.integer<int>(), flag(record), flag(record)};
            }
            if (format >= 5) track->instrument = read_device(record, stream, device_bytes);
            else if (format == 4) track->instrument = legacy::read_instrument(record);
            else track->instrument = {std::string(legacy::instrument_id(0)), 1};
            source = nullptr;
        } else if (format >= 6 && kind == "audio-binding" && track && track->clips.empty()) {
            auto& bindings = track->instrument.audio_bindings;
            if (bindings.size() == device_max_audio_bindings)
                throw Error(ErrorCode::limit, "Too many audio bindings on one device");
            auto id = record.word();
            device_bytes += id.size() + device_parameter_weight;
            if (device_bytes > max_project_device_bytes)
                throw Error(ErrorCode::limit, "Project device state exceeds its limit");
            bindings.push_back({std::move(id), {record.integer<std::uint64_t>()}});
        } else if (kind == "clip" && track) {
            MidiClip clip{{record.integer<std::uint64_t>()}, record.name(),
                          {record.integer<std::int64_t>()}, {record.integer<std::int64_t>()}, {}};
            if (format == 1) {
                clip.source = {project.next_source_id++};
                project.sources.push_back({clip.source, clip.name, clip.length, {}});
                source = &project.sources.back();
            } else {
                clip.source = {record.integer<std::uint64_t>()};
            }
            track->clips.push_back(std::move(clip));
        } else if (kind == "note" && source) {
            source->notes.push_back({{record.integer<std::uint64_t>()},
                                  {{record.integer<std::int64_t>()}, {record.integer<std::int64_t>()},
                                   record.integer<unsigned>(), record.integer<unsigned>()}});
        } else {
            throw Error(ErrorCode::format, "Unknown record or missing owner");
        }
        record.end();
    }
    validate(project);
    return project;
}

} // namespace

Project read_project(std::istream& stream, unsigned* format) {
    auto header = next(stream);
    if (header.word() != "KJ-PROJECT") throw Error(ErrorCode::format, "Unknown project signature");
    const auto version = header.integer<unsigned>();
    header.end();
    // Historical decoders map to the canonical model before a project can be used or saved.
    if (version < 1 || version > project_format_version)
        throw Error(ErrorCode::version, "Unsupported project format version");
    auto project = read_records(stream, version);
    if (format) *format = version;
    return project;
}

void write_project(std::ostream& stream, const Project& project) {
    validate(project);
    auto emit = [&](auto&& write) {
        std::ostringstream line;
        line.imbue(std::locale::classic());
        write(line);
        const auto text = std::move(line).str();
        stream.write(text.data(), static_cast<std::streamsize>(text.size()));
        if (!stream) throw Error(ErrorCode::io, "Project write failed");
    };
    emit([&](auto& line) {
        line << "KJ-PROJECT " << project_format_version << "\nproject "
             << std::quoted(project.name) << ' ' << project.next_id << ' ' << project.next_source_id
             << ' ' << project.next_timing_id << ' ' << project.master_gain << '\n';
    });
#ifdef KJ_PERSISTENCE_TEST
    stream.flush();
    storage_checkpoint("partial-payload");
#endif
    emit([&](auto& line) {
        line << "assets 1 " << project.next_asset_id << ' ' << project.assets.size() << '\n';
    });
    for (const auto& asset : project.assets) {
        const auto& media = asset.metadata;
        emit([&](auto& line) {
            line << "audio-asset " << asset.id.value << ' ' << std::quoted(asset.name) << ' '
                 << media.digest << ' ' << media.media_type << ' ' << media.bytes << ' '
                 << media.rate << ' ' << media.channels << ' ' << media.frames;
            if (const auto& tempo = asset.tempo)
                line << ' ' << tempo->milli_bpm << ' ' << tempo->first_beat << ' ' << tempo->beats_per_bar;
            line << '\n';
        });
    }
    for (const auto& point : project.tempos)
        emit([&](auto& line) {
            line << "tempo " << point.id.value << ' ' << point.start.value << ' ' << point.milli_bpm;
            if (point.ramp) line << " 1";
            line << '\n';
        });
    for (const auto& point : project.meters)
        emit([&](auto& line) {
            line << "meter " << point.id.value << ' ' << point.start.value << ' ' << point.meter.numerator
                 << ' ' << point.meter.denominator << '\n';
        });
    for (const auto& marker : project.markers)
        emit([&](auto& line) {
            line << "marker " << marker.id.value << ' ' << std::quoted(marker.name) << ' ' << marker.start.value
                 << ' ' << marker.length.value << '\n';
        });
    const auto curve_points = [&](const std::vector<AutomationPoint>& points) {
        for (const auto& point : points)
            emit([&](auto& line) {
                line << "point " << point.at.value << ' ' << point.value;
                if (point.curve) line << ' ' << point.curve;
                line << '\n';
            });
    };
    for (const auto& source : project.sources) {
        emit([&](auto& line) {
            line << "source " << source.id.value << ' ' << std::quoted(source.name) << ' ' << source.length.value << '\n';
        });
        for (const auto& [id, data] : source.notes) {
            emit([&](auto& line) {
                line << "note " << id.value << ' ' << data.start.value << ' ' << data.duration.value
                     << ' ' << data.pitch << ' ' << data.velocity << '\n';
            });
        }
        for (const auto& lane : source.controls) {
            emit([&](auto& line) { line << "control " << control_name(lane.control) << '\n'; });
            curve_points(lane.points);
        }
    }
    const auto device_body = [&](const DeviceState& device) {
        for (const auto& parameter : device.parameters)
            emit([&](auto& line) { line << "parameter " << parameter.id << ' ' << encode_parameter(parameter.value) << '\n'; });
        for (std::size_t offset = 0; offset < device.opaque.size(); offset += blob_chunk)
            emit([&](auto& line) {
                line << "device-blob ";
                for (const auto byte : device.opaque.view().subspan(offset, std::min(blob_chunk, device.opaque.size() - offset)))
                    line << hex[byte >> 4] << hex[byte & 15];
                line << '\n';
            });
    };
    const auto write_device = [&](std::string_view kind, const DeviceState& device) {
        emit([&](auto& line) {
            line << kind << ' ' << std::quoted(device.type) << ' ' << device.schema << ' ' << device.parameters.size()
                 << ' ' << device.opaque.size() << '\n';
        });
        device_body(device);
    };
    const auto inserts = [&](const std::vector<Insert>& slots) {
        for (const auto& slot : slots) {
            emit([&](auto& line) {
                line << "insert " << slot.id.value << ' ' << std::quoted(slot.type) << ' '
                     << slot.value << ' ' << slot.bypass << ' ' << !slot.state.type.empty();
                if (slot.key.channel) line << ' ' << slot.key.channel << ' ' << slot.key.pre;
                line << '\n';
            });
            if (!slot.state.type.empty()) write_device("insert-device", slot.state);
        }
    };
    const auto automation = [&](const std::vector<Automation>& lanes) {
        for (const auto& item : lanes) {
            emit([&](auto& line) { line << "automation " << item.slot.value << ' ' << std::quoted(item.parameter) << '\n'; });
            curve_points(item.points);
        }
    };
    for (const auto& track : project.tracks) {
        const auto& device = track.instrument;
        emit([&](auto& line) {
            line << "track " << track.id.value << ' ' << std::quoted(track.name)
                 << ' ' << track.mix.gain << ' ' << track.mix.pan << ' ' << track.mix.mute << ' ' << track.mix.solo
                 << ' ' << std::quoted(device.type) << ' ' << device.schema << ' ' << device.parameters.size()
                 << ' ' << device.opaque.size() << '\n';
        });
        device_body(device);
        for (const auto& binding : device.audio_bindings)
            emit([&](auto& line) { line << "audio-binding " << binding.id << ' ' << binding.asset.value << '\n'; });
        if (track.parent.value)
            emit([&](auto& line) { line << "lane " << track.parent.value << '\n'; });
        for (const auto& region : track.regions)
            emit([&](auto& line) {
                line << "region " << region.id.value << ' ' << region.asset.value << ' ' << region.start.value << ' '
                     << region.offset << ' ' << region.frames << ' ' << region.fade_in << ' ' << region.fade_out << ' '
                     << region.gain << ' ' << region.muted << ' ' << region.reversed << ' ' << region.colour << ' ' << region.group << ' ' << region.take_gain << ' ' << region.take << ' '
                     << region.takes.size();
                for (const auto& take : region.takes) line << ' ' << take.asset.value << ' ' << take.offset << ' ' << take.gain;
                if (region.stretch != unit_stretch || region.pitch) line << ' ' << region.stretch << ' ' << region.pitch;
                line << '\n';
            });
        if (track.output.value)
            emit([&](auto& line) { line << "route " << track.output.value << '\n'; });
        for (const auto& send : track.sends)
            emit([&](auto& line) {
                line << "send " << send.id.value << ' ' << send.destination.value << ' ' << send.gain << ' ' << send.pre
                     << ' ' << send.enabled << '\n';
            });
        inserts(track.inserts);
        for (const auto& clip : track.clips) {
            emit([&](auto& line) {
                line << "clip " << clip.id.value << ' ' << std::quoted(clip.name) << ' '
                     << clip.start.value << ' ' << clip.length.value << ' ' << clip.source.value << '\n';
            });
        }
        automation(track.automation);
    }
    for (const auto& group : project.groups) {
        emit([&](auto& line) {
            line << "group " << group.id.value << ' ' << std::quoted(group.name) << ' ' << group.gain << '\n';
        });
        inserts(group.inserts);
        automation(group.automation);
    }
    if (!project.master_inserts.empty() || !project.master_automation.empty()) {
        emit([](auto& line) { line << "master\n"; });
        inserts(project.master_inserts);
        automation(project.master_automation);
    }
    for (const auto& pattern : project.patterns) {
        emit([&](auto& line) {
            line << "pattern " << pattern.id.value << ' ' << std::quoted(pattern.name) << ' '
                 << pattern.length.value << '\n';
        });
        for (const auto& lane : pattern.lanes)
            emit([&](auto& line) {
                line << "pattern-lane " << lane.id.value << ' ' << std::quoted(lane.name) << ' '
                     << lane.track.value << ' ' << lane.source.value << '\n';
            });
    }
    for (const auto& placement : project.pattern_placements)
        emit([&](auto& line) {
            line << "pattern-placement " << placement.id.value << ' ' << placement.pattern.value
                 << ' ' << placement.start.value << '\n';
        });
    stream.write("end\n", 4);
    if (!stream) throw Error(ErrorCode::io, "Project write failed");
}

} // namespace kj

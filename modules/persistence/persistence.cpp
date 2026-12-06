#include <kj/persistence.hpp>

#include <kj/records.hpp>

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

    Track* track = nullptr;
    MidiSource* source = nullptr;
    const auto record_limit = format == 1 ? max_entities : 2 * max_entities + 2 * max_timing_points;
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
        if (format >= 3 && kind == "tempo" && project.meters.empty() && !source && !track) {
            if (project.tempos.size() == max_timing_points) throw Error(ErrorCode::limit, "Too many tempo points");
            project.tempos.push_back({{record.integer<std::uint64_t>()}, {record.integer<std::int64_t>()},
                                      record.integer<unsigned>()});
        } else if (format >= 3 && kind == "meter" && !source && !track) {
            if (project.meters.size() == max_timing_points) throw Error(ErrorCode::limit, "Too many meter points");
            project.meters.push_back({{record.integer<std::uint64_t>()}, {record.integer<std::int64_t>()},
                                      {record.integer<unsigned>(), record.integer<unsigned>()}});
        } else if (format >= 2 && kind == "source" && !track) {
            project.sources.push_back({{record.integer<std::uint64_t>()}, record.name(),
                                       {record.integer<std::int64_t>()}, {}});
            source = &project.sources.back();
        } else if (kind == "track") {
            project.tracks.push_back({{record.integer<std::uint64_t>()}, record.name(), {}});
            track = &project.tracks.back();
            if (format >= 4) {
                track->mix = {record.integer<int>(), record.integer<int>(), flag(record), flag(record)};
                track->instrument.type = static_cast<InstrumentType>(record.integer<unsigned>());
                if (track->instrument.type == InstrumentType::poly_synth)
                    for (const auto& parameter : synth_parameters)
                        track->instrument.synth.set(parameter.id, record.integer<int>());
            }
            source = nullptr;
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
    for (const auto& point : project.tempos)
        emit([&](auto& line) {
            line << "tempo " << point.id.value << ' ' << point.start.value << ' ' << point.milli_bpm << '\n';
        });
    for (const auto& point : project.meters)
        emit([&](auto& line) {
            line << "meter " << point.id.value << ' ' << point.start.value << ' ' << point.meter.numerator
                 << ' ' << point.meter.denominator << '\n';
        });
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
    }
    for (const auto& track : project.tracks) {
        emit([&](auto& line) {
            line << "track " << track.id.value << ' ' << std::quoted(track.name)
                 << ' ' << track.mix.gain << ' ' << track.mix.pan << ' ' << track.mix.mute << ' ' << track.mix.solo
                 << ' ' << static_cast<unsigned>(track.instrument.type);
            if (track.instrument.type == InstrumentType::poly_synth)
                for (const auto& parameter : synth_parameters)
                    line << ' ' << track.instrument.synth.get(parameter.id);
            line << '\n';
        });
        for (const auto& clip : track.clips) {
            emit([&](auto& line) {
                line << "clip " << clip.id.value << ' ' << std::quoted(clip.name) << ' '
                     << clip.start.value << ' ' << clip.length.value << ' ' << clip.source.value << '\n';
            });
        }
    }
    stream.write("end\n", 4);
    if (!stream) throw Error(ErrorCode::io, "Project write failed");
}

Project load_project(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) throw Error(ErrorCode::io, "Cannot open project");
    return read_project(stream);
}

} // namespace kj

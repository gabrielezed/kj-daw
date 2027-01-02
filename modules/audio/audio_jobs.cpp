#include <kj/audio_jobs.hpp>
#include <kj/playback.hpp>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <iomanip>
#include <locale>
#include <sstream>
#include <mutex>
#include <thread>

namespace kj {
namespace {

using Clock = AudioJobs::Clock;

struct Reservation {
    Reservation(std::atomic_uint64_t& total, std::uint64_t count) : total(total), bytes(count) { total += bytes; }
    ~Reservation() { total -= bytes; }
    void shrink(std::uint64_t count) {
        total -= bytes - count;
        bytes = count;
    }

    std::atomic_uint64_t& total;
    std::uint64_t bytes;
};

struct JobWork {
    std::function<void(JobWork&, std::stop_token)> process;
    std::shared_ptr<Reservation> reservation;
    std::shared_ptr<const ReferenceSignal> signal;
    std::optional<RenderDescription> render;
    std::shared_ptr<const SignalAnalysis> analysis;
    std::shared_ptr<const SignalAnalysis> right_analysis;
    std::shared_ptr<const std::string> listening;
    std::shared_ptr<const PhaseResult> phase;
    std::atomic<unsigned>* progress{};
    // The rendered project and its configuration, for bar segments and stems.
    std::shared_ptr<const Project> project;
    RenderConfig config{};
};

struct Job {
    std::string owner;
    AudioJobInfo info;
    std::stop_source stop;
    Clock::time_point admitted{Clock::now()}, expires{admitted + AudioJobs::lifetime};
    std::shared_ptr<std::atomic<unsigned>> progress{std::make_shared<std::atomic<unsigned>>(0)};
    JobWork work;

    void cancel() {
        stop.request_stop();
        work = {};
        info.analysis.reset();
        info.right_analysis.reset();
        info.listening.reset();
        info.phase.reset();
        info.render.reset();
    }
};

std::uint64_t elapsed(Clock::time_point begin, Clock::time_point end) {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(end - begin).count());
}

} // namespace

struct AudioJobs::Impl {
    using Jobs = std::vector<std::shared_ptr<Job>>;

    mutable std::mutex mutex;
    std::condition_variable ready;
    std::atomic_uint64_t pcm{};
    Jobs jobs;
    bool running{}, closing{};
    std::thread worker;

    Impl() : worker([this] { run(); }) {}
    ~Impl() {
        {
            std::scoped_lock lock(mutex);
            closing = true;
            for (const auto& job : jobs) job->cancel();
        }
        ready.notify_one();
        worker.join();
    }

    Jobs::const_iterator queued() const {
        return std::ranges::find_if(jobs, [](const auto& job) { return job->info.state == AudioJobState::queued; });
    }

    void check() const {
        const auto count = std::ranges::count_if(jobs, [](const auto& job) {
            return job->info.state == AudioJobState::queued;
        });
        const auto active = static_cast<std::size_t>(count) + running;
        if (jobs.size() >= entry_limit || active >= active_limit) throw AudioBusy{active, jobs.size()};
    }

    Jobs::iterator find(const std::string& owner, const std::string& id, AudioJobKind kind) {
        const auto found = std::ranges::find_if(jobs, [&](const auto& job) {
            return job->owner == owner && job->info.id == id && job->info.kind == kind;
        });
        if (found == jobs.end()) throw Error(ErrorCode::missing, "Audio job is unavailable");
        return found;
    }

    static Job make_job(std::string owner, std::string id, AudioJobKind kind) {
        Job job;
        job.owner = std::move(owner);
        job.info.id = std::move(id);
        job.info.kind = kind;
        return job;
    }

    AudioJobInfo enqueue(Job job) {
        const auto info = job.info;
        jobs.push_back(std::make_shared<Job>(std::move(job)));
        ready.notify_one();
        return info;
    }

    void run() {
        for (;;) {
            std::unique_lock lock(mutex);
            ready.wait(lock, [&] { return closing || queued() != jobs.end(); });
            if (closing) return;
            auto job = *queued();
            const auto start = Clock::now();
            job->info.state = AudioJobState::running;
            job->info.queue_us = elapsed(job->admitted, start);
            running = true;
            job->work.progress = job->progress.get();
            auto work = std::move(job->work);
            const auto stop = job->stop.get_token();
            lock.unlock();

            auto outcome = AudioJobState::completed;
            std::string error_code, error_message, limit, actual, maximum;
            std::optional<RenderLimitError::Fit> fits;
            try {
                check_audio_stop(stop);
                work.process(work, stop);
            } catch (const AudioCancelled&) {
                outcome = AudioJobState::cancelled;
            } catch (const RenderLimitError& error) {
                outcome = AudioJobState::failed;
                error_code = code_name(error.code);
                error_message = error.what();
                limit = error.limit;
                actual = error.actual;
                maximum = error.maximum;
                fits = error.fits;
            } catch (const Error& error) {
                outcome = AudioJobState::failed;
                error_code = code_name(error.code);
                error_message = error.what();
            } catch (...) {
                outcome = AudioJobState::failed;
                error_code = "internal";
                error_message = "The audio job failed unexpectedly";
            }
            work.process = {}; // Drop snapshots and analysis input before publishing.
            const auto end = Clock::now();
            lock.lock();
            const auto published = Clock::now();
            if (!stop.stop_requested() && published >= job->expires) {
                job->info.state = AudioJobState::expired;
                job->expires = published + expiry_notice;
            } else if (!stop.stop_requested()) {
                job->info.state = outcome;
                job->info.error = std::move(error_code);
                job->info.error_message = std::move(error_message);
                job->info.error_limit = std::move(limit);
                job->info.error_actual = std::move(actual);
                job->info.error_maximum = std::move(maximum);
                job->info.error_fits = fits;
                job->info.run_us = elapsed(start, end);
                if (outcome == AudioJobState::completed) {
                    if (work.render) job->info.render = std::move(work.render);
                    job->info.analysis = std::move(work.analysis);
                    job->info.right_analysis = std::move(work.right_analysis);
                    job->info.listening = std::move(work.listening);
                    job->info.phase = std::move(work.phase);
                    job->work.signal = std::move(work.signal);
                    job->work.project = std::move(work.project);
                    job->work.config = work.config;
                    job->work.reservation = std::move(work.reservation);
                    if (job->info.phase_job) job->progress->store(1000, std::memory_order_relaxed);
                }
                if (job->info.phase_job) {
                    if (outcome == AudioJobState::completed) job->info.progress_permille = 1000;
                    else job->info.progress_permille = job->progress->load(std::memory_order_relaxed);
                }
                job->expires = published + lifetime;
            }
            running = false;
        }
    }
};

std::shared_ptr<const AudioAssetContent> available_asset(const Project& project, AudioAssetId id) {
    const auto* asset = find_asset(project, id);
    if (!asset) throw Error(ErrorCode::missing, "Unknown audio asset");
    if (!asset->content) throw Error(ErrorCode::missing, "The audio of this asset is unavailable; restore it first");
    return asset->content;
}

AudioJobs::AudioJobs(const DeviceCatalog& devices) : devices_(devices), impl_(std::make_unique<Impl>()) {}
AudioJobs::~AudioJobs() = default;

void AudioJobs::check_capacity() const {
    std::scoped_lock lock(impl_->mutex);
    impl_->check();
}

AudioJobInfo AudioJobs::submit_render(std::string owner, std::string id, RenderSource source, RenderConfig config) {
    if (!source.project) throw Error(ErrorCode::invalid, "Invalid render source");
    const DeviceCatalog catalog(devices_);
    if (config.production_stereo &&
        std::ranges::any_of(source.project->tracks, [&catalog](const Track& track) {
            return !track.clips.empty() && !audio_only(track.instrument) && !catalog.resolve(track.instrument);
        })) throw Error(ErrorCode::missing, "Production render requires an unavailable instrument");
    const TempoIndex timing{source.project->tempos, config.sample_rate};
    const auto budget = [&] {
        try {
            return render_frame_budget(config, timing);
        } catch (const RenderLimitError&) {
            // The worker refuses it too, and can tell the longest range that fits.
            if (!config.production_stereo) throw;
            return std::uint64_t{config.sample_rate} * render_max_seconds;
        }
    }();
    std::vector<RenderTrack> chosen_tracks;
    for (std::size_t i = 0; i < config.tracks.size(); ++i) {
        const auto track_id = config.tracks[i];
        if (std::ranges::find(config.tracks.begin(), config.tracks.begin() + static_cast<std::ptrdiff_t>(i), track_id) !=
            config.tracks.begin() + static_cast<std::ptrdiff_t>(i))
            throw Error(ErrorCode::invalid, "Duplicate track");
        const auto found = std::ranges::find(source.project->tracks, track_id, &Track::id);
        if (found == source.project->tracks.end()) throw Error(ErrorCode::missing, "Unknown track");
        chosen_tracks.push_back({found->id, found->name});
    }
    const auto bytes = budget * sizeof(std::int16_t) * (config.production_stereo ? 2 : 1);
    if (config.range) require_render_extent(*config.range, *source.project, config.extent);
    std::scoped_lock lock(impl_->mutex);
    impl_->check();
    if (bytes > pcm_limit - impl_->pcm.load()) throw Error(ErrorCode::limit, "Audio result memory budget exhausted");
    auto job = Impl::make_job(std::move(owner), std::move(id), AudioJobKind::render);
    job.work.reservation = std::make_shared<Reservation>(impl_->pcm, bytes);
    job.work.process = [source = std::move(source), config, chosen_tracks = std::move(chosen_tracks), catalog](JobWork& work, std::stop_token stop) {
        auto signal = std::make_shared<ReferenceSignal>(render_signal(*source.project, config, catalog, stop));
        const auto frames = signal->audio.frame_count();
        const auto channels = signal->audio.channels();
        work.render = RenderDescription{source.session, source.candidate, source.base_revision,
            signal->ticks, signal->start_frame, frames, signal->scheduled_note_frames, signal->over_range_samples,
            signal->audio.sample_rate, tempo_at(source.project->tempos, signal->ticks.start),
            source.project->initial_tempo(), source.project->tempos.size() > 1,
            channels, signal->left_over_range, signal->right_over_range, signal->compensation_frames,
            signal->effect_tail_frames, signal->effect_tail_truncated, source.checkpoint, chosen_tracks};
        work.reservation->shrink(frames * sizeof(std::int16_t) * channels);
        work.signal = std::move(signal);
        work.project = source.project;
        work.config = config;
    };
    return impl_->enqueue(std::move(job));
}

AudioJobInfo AudioJobs::submit_analysis(std::string owner, std::string id, std::string render_id, AnalysisConfig config,
                                        ListeningRequest listening) {
    const DeviceCatalog catalog(devices_);
    std::scoped_lock lock(impl_->mutex);
    const auto& input = **impl_->find(owner, render_id, AudioJobKind::render);
    if (!input.work.signal) throw Error(ErrorCode::invalid, "Analysis requires a completed render");
    (void) analysis_range(input.work.signal->audio.frame_count(), config);
    if (listening.analyzers.empty() &&
        (listening.bars || listening.events || !listening.compare_render_id.empty() || !listening.stems.empty()))
        throw Error(ErrorCode::invalid, "Bars, events, comparison and stems need listening analyzers");
    if (!listening.analyzers.empty() && config.range)
        throw Error(ErrorCode::invalid, "Listening analyzers measure the whole render; choose the range when rendering");
    if (!listening.compare_render_id.empty() && !listening.stems.empty())
        throw Error(ErrorCode::invalid, "Choose a comparison or stems, not both");
    if (listening.stems.size() > listening_max_stems) throw Error(ErrorCode::limit, "Too many stems");
    for (const auto* analyzer : listening.analyzers)
        if (analyzer->needs_stereo && !input.work.signal->audio.is_stereo)
            throw Error(ErrorCode::invalid, "The " + std::string(analyzer->id) + " analyzer requires a production-stereo render");
    const Job* other{};
    if (!listening.compare_render_id.empty()) {
        other = impl_->find(owner, listening.compare_render_id, AudioJobKind::render)->get();
        if (!other->work.signal) throw Error(ErrorCode::invalid, "Comparison requires a completed render");
        if (other->work.signal->audio.frame_count() != input.work.signal->audio.frame_count() ||
            other->work.signal->audio.channels() != input.work.signal->audio.channels() ||
            other->work.signal->audio.sample_rate != input.work.signal->audio.sample_rate)
            throw Error(ErrorCode::invalid, "Compared renders need the same length, channels and sample rate");
    }
    // Stems render the source's tick range one at a time; reserve one such render up front.
    auto stem_config = input.work.config;
    stem_config.range = input.work.signal->ticks;
    stem_config.tracks.clear();
    std::shared_ptr<Reservation> stem_reservation;
    impl_->check();
    if (!listening.stems.empty()) {
        const TempoIndex timing{input.work.project->tempos, stem_config.sample_rate};
        const auto bytes = render_frame_budget(stem_config, timing) * sizeof(std::int16_t) *
                           (stem_config.production_stereo ? 2 : 1);
        if (bytes > pcm_limit - impl_->pcm.load()) throw Error(ErrorCode::limit, "Audio result memory budget exhausted");
        stem_reservation = std::make_shared<Reservation>(impl_->pcm, bytes);
        if (stem_config.production_stereo)
            for (const auto& stem : listening.stems)
                if (std::ranges::any_of(stem.project->tracks, [&catalog](const Track& track) {
                        return !track.clips.empty() && !audio_only(track.instrument) && !catalog.resolve(track.instrument);
                    })) throw Error(ErrorCode::missing, "Production render requires an unavailable instrument");
    }
    auto job = Impl::make_job(std::move(owner), std::move(id), AudioJobKind::analysis);
    job.info.render_id = std::move(render_id);
    job.info.render = input.info.render;
    job.info.requested_bins = config.bins;
    job.info.listening_key = other ? "comparison" : listening.stems.empty() ? "listening" : "stems";
    job.info.compare_render_id = listening.compare_render_id;
    job.work.process = [signal = input.work.signal, reservation = input.work.reservation, project = input.work.project,
                        other_signal = other ? other->work.signal : nullptr,
                        other_reservation = other ? other->work.reservation : nullptr,
                        other_project = other ? other->work.project : nullptr, config, stem_config, catalog,
                        stem_reservation, listening = std::move(listening)](JobWork& work, std::stop_token stop) {
        // The reservations account for this shared PCM even if the render handles are released.
        (void) reservation;
        (void) other_reservation;
        (void) stem_reservation;
        work.analysis = std::make_shared<SignalAnalysis>(analyze_signal(signal->audio, config, stop));
        if (signal->audio.is_stereo)
            work.right_analysis = std::make_shared<SignalAnalysis>(analyze_signal(signal->audio, config, stop, 1));
        if (listening.analyzers.empty()) return;
        const auto measure = [&](const ReferenceSignal& audio, const Project& source) {
            auto segments = listening.bars ? listening_bars(source, audio) : std::vector<ListeningSegment>{};
            auto result = listen(audio.audio, listening.analyzers, segments, stop);
            return std::pair{std::move(segments), std::move(result)};
        };
        try {
            const auto [segments, result] = measure(*signal, *project);
            const TempoIndex tempo{project->tempos, signal->audio.sample_rate};
            const ListeningEventTiming timing{&tempo, signal->start_frame};
            const auto* events = listening.events ? &timing : nullptr;
            std::ostringstream out;
            out.imbue(std::locale::classic());
            out << std::setprecision(10);
            if (other_signal) {
                const auto [other_segments, other_result] = measure(*other_signal, *other_project);
                const TempoIndex other_tempo{other_project->tempos, other_signal->audio.sample_rate};
                const ListeningEventTiming other_timing{&other_tempo, other_signal->start_frame};
                write_listening_comparison(out, result, segments, other_result, other_segments, events,
                                           events ? &other_timing : nullptr);
            } else if (!listening.stems.empty()) {
                std::vector<ListeningStem> stems;
                for (const auto& stem : listening.stems) {
                    const auto rendered = render_signal(*stem.project, stem_config, catalog, stop);
                    stems.push_back({stem.track, stem.name, measure(rendered, *stem.project).second});
                }
                write_listening_stems(out, result, stems, segments, events);
            } else {
                write_listening(out, result, segments, events);
            }
            work.listening = std::make_shared<const std::string>(out.str());
        } catch (const Error&) {
            check_audio_stop(stop);
            throw;
        }
    };
    return impl_->enqueue(std::move(job));
}

AudioJobInfo AudioJobs::submit_table(std::string owner, std::string id, RenderSource source, RenderConfig config,
                                     ListeningTableRequest request) {
    if (!source.project) throw Error(ErrorCode::invalid, "Invalid render source");
    if (request.analyzers.empty()) throw Error(ErrorCode::invalid, "A table needs listening analyzers");
    if (config.range) require_render_extent(*config.range, *source.project, config.extent);
    for (const auto track : request.tracks)
        if (std::ranges::find(source.project->tracks, track, &Track::id) == source.project->tracks.end())
            throw Error(ErrorCode::missing, "Unknown track");
    const DeviceCatalog catalog(devices_);
    std::scoped_lock lock(impl_->mutex);
    impl_->check();
    auto job = Impl::make_job(std::move(owner), std::move(id), AudioJobKind::analysis);
    job.info.listening_key = "table";
    job.expires = job.admitted + table_lifetime;
    job.work.process = [source = std::move(source), config, request = std::move(request), catalog](JobWork& work,
                                                                                                std::stop_token stop) {
        const auto table = listen_to_tracks(*source.project, config, catalog, request, stop);
        RenderDescription render{};
        render.session = source.session;
        render.candidate = source.candidate;
        render.base_revision = source.base_revision;
        render.ticks = table.ticks;
        render.start_frame = table.start_frame;
        render.frames = table.frames;
        render.sample_rate = table.sample_rate;
        render.milli_bpm = tempo_at(source.project->tempos, table.ticks.start);
        render.initial_milli_bpm = source.project->initial_tempo();
        render.variable_tempo = source.project->tempos.size() > 1;
        render.channels = 2;
        work.render = std::move(render);
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::setprecision(10);
        write_listening_table(out, table);
        work.listening = std::make_shared<const std::string>(out.str());
    };
    return impl_->enqueue(std::move(job));
}

AudioJobInfo AudioJobs::submit_sample(std::string owner, std::string id, const Project& project, SampleSource source,
                                      std::optional<FrameRange> range, std::optional<SamplePage> phrases,
                                      std::optional<SamplePage> cuts) {
    const auto content = available_asset(project, source.asset);
    const auto& media = content->metadata();
    const auto frames = range.value_or(FrameRange{0, media.frames});
    check_sample_range(frames, media.frames, media.rate);
    std::scoped_lock lock(impl_->mutex);
    impl_->check();
    auto job = Impl::make_job(std::move(owner), std::move(id), AudioJobKind::analysis);
    job.info.listening_key = "sample";
    job.info.sample = std::move(source);
    job.work.process = [content, frames, phrases, cuts, context = sample_context(*find_asset(project, job.info.sample->asset))](JobWork& work, std::stop_token stop) {
        const auto& audio = content->metadata();
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::setprecision(10);
        write_sample_analysis(out, analyze_sample({content->samples(), audio.rate, audio.channels, frames}, context, stop), phrases, cuts);
        work.listening = std::make_shared<const std::string>(out.str());
    };
    return impl_->enqueue(std::move(job));
}

AudioJobInfo AudioJobs::submit_fit(std::string owner, std::string id, std::shared_ptr<const Project> project, SampleSource source,
                                   FitRequest request, ProcessorDomain* domain) {
    if (!project) throw Error(ErrorCode::invalid, "Invalid comparison source");
    const auto* region = find_region(*project, request.region);
    if (!region) throw Error(ErrorCode::missing, "Audio item does not exist");
    (void) available_asset(*project, region->asset);
    source.asset = region->asset;
    source.region = request.region;
    const DeviceCatalog catalog(devices_);
    std::scoped_lock lock(impl_->mutex);
    impl_->check();
    auto job = Impl::make_job(std::move(owner), std::move(id), AudioJobKind::analysis);
    job.info.listening_key = "fit";
    job.info.sample = std::move(source);
    job.expires = job.admitted + table_lifetime;
    job.work.process = [project = std::move(project), request = std::move(request), catalog, domain](JobWork& work, std::stop_token stop) {
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::setprecision(10);
        write_fit(out, *project, fit_item(*project, request, catalog, domain, stop));
        work.listening = std::make_shared<const std::string>(out.str());
    };
    return impl_->enqueue(std::move(job));
}

AudioJobInfo AudioJobs::submit_fit_candidates(std::string owner, std::string id, std::shared_ptr<const Project> project, SampleSource source,
                                              FitCandidatesRequest request, ProcessorDomain* domain) {
    if (!project) throw Error(ErrorCode::invalid, "Invalid comparison source");
    if (request.assets.empty()) throw Error(ErrorCode::invalid, "Choose at least one recording to compare");
    if (request.assets.size() > fit_max_candidates)
        throw Error(ErrorCode::limit, "Compare at most " + std::to_string(fit_max_candidates) + " recordings at once");
    if (request.start.value < 0 || request.start.value >= max_tick)
        throw Error(ErrorCode::invalid, "Invalid start tick");
    if (request.milli_bpm && (request.milli_bpm < min_tempo || request.milli_bpm > max_tempo))
        throw Error(ErrorCode::invalid, "Tempo must lie between 10 and 999 BPM, or be 0 for the confirmed one");
    for (const auto track_id : request.base)
        if (std::ranges::find(project->tracks, track_id, &Track::id) == project->tracks.end())
            throw Error(ErrorCode::missing, "Unknown track");
    source.asset = {};
    source.region = {};
    const DeviceCatalog catalog(devices_);
    std::scoped_lock lock(impl_->mutex);
    impl_->check();
    auto job = Impl::make_job(std::move(owner), std::move(id), AudioJobKind::analysis);
    job.info.listening_key = "fitCandidates";
    job.info.sample = std::move(source);
    job.expires = job.admitted + table_lifetime;
    job.work.process = [project = std::move(project), request = std::move(request), catalog, domain](JobWork& work, std::stop_token stop) {
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::setprecision(10);
        write_fit_candidates(out, *project, fit_candidates(*project, request, catalog, domain, stop));
        work.listening = std::make_shared<const std::string>(out.str());
    };
    return impl_->enqueue(std::move(job));
}

AudioJobInfo AudioJobs::submit_phase(std::string owner, std::string id, std::shared_ptr<const Project> project,
                                    PhaseRequest request) {
    if (!project) throw Error(ErrorCode::invalid, "Invalid phase source");
    validate_phase_request(*project, request);
    std::scoped_lock lock(impl_->mutex);
    impl_->check();
    auto job = Impl::make_job(std::move(owner), std::move(id), AudioJobKind::analysis);
    job.info.phase_job = true;
    job.info.phase_revision = request.revision;
    job.work.project = project;
    job.work.process = [snapshot = std::move(project), request = std::move(request)](JobWork& work, std::stop_token stop) {
        const auto update = [&](double fraction) {
            if (work.progress)
                work.progress->store(static_cast<unsigned>(std::lround(std::clamp(fraction, 0.0, 1.0) * 1000.0)),
                                     std::memory_order_relaxed);
        };
        auto result = analyze_phase(*snapshot, request, stop, update);
        work.phase = std::make_shared<const PhaseResult>(std::move(result));
    };
    return impl_->enqueue(std::move(job));
}

std::shared_ptr<const Project> AudioJobs::render_project(const std::string& owner, const std::string& render_id) const {
    std::scoped_lock lock(impl_->mutex);
    const auto& input = **impl_->find(owner, render_id, AudioJobKind::render);
    if (!input.work.signal) throw Error(ErrorCode::invalid, "Analysis requires a completed render");
    return input.work.project;
}

AudioJobInfo AudioJobs::status(const std::string& owner, const std::string& id, AudioJobKind kind) const {
    std::scoped_lock lock(impl_->mutex);
    const auto& job = **impl_->find(owner, id, kind);
    auto info = job.info;
    if (info.phase_job && (info.state == AudioJobState::queued || info.state == AudioJobState::running))
        info.progress_permille = job.progress->load(std::memory_order_relaxed);
    return info;
}

std::vector<AudioJobInfo> AudioJobs::list(const std::string& owner, AudioJobKind kind) const {
    std::scoped_lock lock(impl_->mutex);
    std::vector<AudioJobInfo> result;
    for (const auto& job : impl_->jobs) {
        if (job->owner != owner || job->info.kind != kind) continue;
        auto info = job->info;
        if (info.phase_job && (info.state == AudioJobState::queued || info.state == AudioJobState::running))
            info.progress_permille = job->progress->load(std::memory_order_relaxed);
        result.push_back(std::move(info));
    }
    return result;
}

AudioJobInfo AudioJobs::cancel(const std::string& owner, const std::string& id, AudioJobKind kind) {
    std::scoped_lock lock(impl_->mutex);
    auto& job = **impl_->find(owner, id, kind);
    if (job.info.state == AudioJobState::queued || job.info.state == AudioJobState::running) {
        job.cancel();
        job.info.state = AudioJobState::cancelled;
        job.expires = Clock::now() + lifetime;
    }
    return job.info;
}

void AudioJobs::release(const std::string& owner, const std::string& id, AudioJobKind kind) {
    std::scoped_lock lock(impl_->mutex);
    const auto found = impl_->find(owner, id, kind);
    if ((*found)->info.state == AudioJobState::queued || (*found)->info.state == AudioJobState::running)
        throw Error(ErrorCode::invalid, "Cancel pending work before release");
    impl_->jobs.erase(found);
}

void AudioJobs::discard(const std::string& owner) {
    std::scoped_lock lock(impl_->mutex);
    std::erase_if(impl_->jobs, [&](const auto& job) {
        if (job->owner != owner) return false;
        job->cancel();
        return true;
    });
}

bool AudioJobs::idle() const {
    std::scoped_lock lock(impl_->mutex);
    return !impl_->running && impl_->queued() == impl_->jobs.end();
}

void AudioJobs::clear() {
    std::scoped_lock lock(impl_->mutex);
    for (const auto& job : impl_->jobs) job->cancel();
    impl_->jobs.clear();
}

void AudioJobs::sweep(Clock::time_point now) {
    std::scoped_lock lock(impl_->mutex);
    std::erase_if(impl_->jobs, [&](const auto& job) {
        if (now < job->expires) return false;
        if (job->info.state == AudioJobState::expired) return true;
        job->cancel();
        job->info.state = AudioJobState::expired;
        job->expires = now + expiry_notice;
        return false;
    });
}

} // namespace kj

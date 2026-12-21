// Included by the isolated provider desktop only.
class LifecycleRun final : private juce::Timer {
    using Clock = std::chrono::steady_clock;
    const DeviceCatalog catalog = make_test_catalog(true);
    WorkspaceState state{catalog};
    std::unique_ptr<Workspace> workspace;
    Transport transport{catalog, true};
    std::jthread verification_output;
    LiveSession live{state, transport};
    AudioJobs jobs{catalog};
    ExportControl export_control;
    std::future<WaveExportResult> wave;
    std::filesystem::path folder;
    std::ofstream log;
    juce::String mode;
    test::LifecycleTrace& t = test::trace;
    std::shared_ptr<const Project> source;
    std::shared_ptr<const ProcessorCapture> receipt;
    std::deque<std::pair<std::string, std::function<bool()>>> steps;
    Clock::time_point started = Clock::now(), last = started, since{}, shutdown{}, request{}, dense_start{};
    long long heartbeat{}, submit_us{}, prepare_us{}, cancellation_us{};
    unsigned count{}, rounds{}, sequence{}, measured{};
    std::uint64_t epoch{};
    Tick tick{};
    bool closing{}, failed{}, export_cancelled{}, freeze_service{};
    static long long us(Clock::time_point from) {
        return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - from).count();
    }

    Project material(unsigned lanes, unsigned notes, unsigned repeats) {
        Project project{"Lifecycle", 120'000, 1, {}};
        MidiSource midi{{1}, "Phrase", {3840}, {}};
        for (unsigned i = 0; i < notes; ++i) {
            const auto length = 3840 / notes;
            midi.notes.push_back({{project.next_id++}, {{i * length}, {length}, 60 + i % 12, 100}});
        }
        project.sources.push_back(midi);
        project.next_source_id = 2;
        Pattern pattern{{project.next_id++}, "Loop", {3840}, {}};
        for (unsigned i = 0; i <= lanes; ++i) {
            Track track{{project.next_id++}, "Lane", {}, catalog.defaults(i == lanes ? "test.pulse" : "test.affine")};
            pattern.lanes.push_back({{project.next_id++}, "Lane", track.id, {1}});
            project.tracks.push_back(track);
        }
        project.patterns.push_back(pattern);
        for (unsigned i = 0; i < repeats; ++i)
            project.pattern_placements.push_back({{project.next_id++}, pattern.id, {i * 3840}});
        return project;
    }

    void change(Project project) {
        source = std::make_shared<const Project>(std::move(project));
        request = Clock::now();
        transport.revision(++sequence);
        transport.update(source);
        submit_us = std::max(submit_us, us(request));
    }
    void play() {
        require(transport.control({TransportAction::play}, source) == TransportError::none, "Play rejected");
    }
    void close() {
        if (closing) return;
        closing = true;
        shutdown = Clock::now();
        log << "close waiting=" << transport.domain().waiting() << " leases=" << transport.domain().outstanding()
            << " held=" << t.held_calls << std::endl;
        live.stop();
        jobs.clear();
        export_control.cancel();
        if (verification_output.joinable()) {
            verification_output.request_stop();
            verification_output.join();
        }
        transport.begin_shutdown();
    }
    void offline(std::shared_ptr<const Project> project) {
        jobs.submit_render("test", "render", {project, "host", 0, "candidate"},
                           {48000, {}, true, &transport.domain()});
        wave = std::async(std::launch::async, [this, project] {
            return kj::export_wave(*project, {48000, {}, true, &transport.domain()}, catalog,
                               select_wave_destination(folder / "output.wav"), false, export_control);
        });
    }

    void finish() {
        if (!transport.drained() || !live.drained() || !jobs.idle()) return;
        if (wave.valid()) {
            if (wave.wait_for(0ms) != std::future_status::ready) return;
            try { wave.get(); } catch (const AudioCancelled&) { export_cancelled = true; }
        }
        if (transport.domain().outstanding()) return;
        stopTimer();
        log << "owner=" << std::hash<std::thread::id>{}(t.owner) << " prepare=" << t.prepare_thread
            << " process=" << t.process_thread << " release=" << t.release_thread << std::endl
            << "attempts=" << t.attempts << " acquired=" << t.acquired << " prepared=" << t.prepared
            << " activated=" << t.activated << " processed=" << t.processed << " capture=" << t.captured
            << " deactivate=" << t.deactivated << " destroy=" << t.destroyed << " cancelled=" << t.cancelled
            << " live=" << t.live << " offline=" << t.offline << " invalid=" << t.invalid << std::endl
            << "max heartbeat us=" << heartbeat << " submit us=" << submit_us << " prepare us=" << prepare_us
            << " cancellation us=" << cancellation_us << " peak leases=" << transport.domain().peak()
            << " retirement max us=" << transport.domain().longest_retirement_us()
            << " peak retiring=" << transport.domain().peak_retiring()
            << " owner max us=" << transport.domain().longest_owner_us() << " shutdown us=" << us(shutdown)
            << " rounds=" << rounds << std::endl << transport.profile().toStdString() << std::endl;
        if (t.invalid || t.processing || t.acquired != t.destroyed || t.activated != t.deactivated) failed = true;
        if (mode == "--owner-close" && (!export_cancelled || std::filesystem::exists(folder / "output.wav") ||
            !t.acquired || !t.destroyed || !t.cancelled)) failed = true;
        if (mode == "--dense" && (rounds < 20 || heartbeat > 250000 || submit_us > 100000 ||
            us(shutdown) > 2000000 || prepare_us > 500000 || cancellation_us > 250000 ||
            transport.domain().longest_retirement_us() > 500000 || transport.domain().longest_owner_us() > 10000 ||
            transport.profile().isEmpty() || transport.late_blocks())) failed = true;
        log << (failed ? "FAIL" : "PASS") << std::endl;
        juce::JUCEApplication::getInstance()->setApplicationReturnValue(failed ? 1 : 0);
        juce::JUCEApplication::getInstance()->quit();
    }
    void add(std::string name, std::function<bool()> step) {
        steps.emplace_back(std::move(name), std::move(step));
    }
    void matrix() {
        add("pending play", [this] {
            t.hold = true;
            change(material(1, 16, 20));
            play();
            play();
            return transport.pending_play() && !transport.plan_ready();
        });
        add("pause pending", [this] {
            if (!t.held_calls) return false;
            transport.pause();
            require(!transport.pending_play(), "Pause left intent armed");
            play();
            return true;
        });
        add("stop before completion", [this] {
            if (!t.held_calls) return false;
            transport.stop();
            t.hold = false;
            return !transport.pending_play();
        });
        add("pending pattern", [this] {
            if (!transport.plan_ready()) return false;
            require(!transport.running(), "Cancelled play started");
            t.hold = true;
            require(transport.loop_pattern(source->patterns.front().id, source) == TransportError::none, "Loop rejected");
            return transport.pending_play();
        });
        add("supersede pattern", [this] {
            if (!t.held_calls) return false;
            transport.stop();
            play();
            t.hold = false;
            return true;
        });
        add("auto play and pause", [this] {
            if (!transport.running() || !transport.observation().processed) return false;
            transport.pause();
            transport.seek({960});
            play();
            return transport.running();
        });
        add("loop intent", [this] {
            require(transport.loop_pattern(source->patterns.front().id, source) == TransportError::none, "Loop rejected");
            transport.seek({3800});
            return transport.pending_play();
        });
        add("loop wrap", [this] {
            if (!transport.running() || !transport.observation().processed || transport.position().value > 1900) return false;
            transport.stop();
            play();
            return true;
        });
        add("quiesce", [this] {
            if (!transport.running() || !transport.observation().processed) return false;
            receipt = transport.capture(source->tracks.front().id);
            return bool(receipt);
        });
        add("owner capture", [this] {
            if (!receipt->complete || !transport.plan_ready()) return false;
            require(transport.captured(*receipt) && *transport.captured(*receipt) == source->tracks.front().instrument,
                    "Invalid capture");
            play();
            count = t.acquired;
            t.intercept = true;
            return true;
        });
        add("mixer race", [this] {
            if (!t.intercepted) return false;
            auto next = *source;
            next.tracks.front().mix.pan = 200;
            tick = transport.position();
            change(std::move(next));
            t.intercepted = false;
            require(count == t.acquired && transport.plan_ready(), "Mix rebuilt DSP");
            return true;
        });
        add("stale block recovery", [this] {
            if (transport.position() <= tick) return false;
            require(!transport.captured(*receipt), "Stale capture accepted");
            t.intercept = true;
            return true;
        });
        add("stop and replay during processing", [this] {
            if (!t.intercepted) return false;
            transport.stop();
            play();
            t.intercepted = false;
            return true;
        });
        add("live audition", [this] {
            if (!transport.observation().processed) return false;
            require(transport.audition(69, 100, source->tracks.front().instrument, source.get()), "No audition");
            return true;
        });
        add("audition sound", [this] {
            if (!transport.observed_audition()) return false;
            transport.stop();
            t.hold = true;
            change(material(2, 32, 10));
            play();
            return true;
        });
        add("same rate restart", [this] {
            if (!t.held_calls) return false;
            epoch = transport.output_generation();
            const auto rate = transport.device_status().rate;
            transport.manager.closeAudioDevice();
            transport.manager.restartLastAudioDevice();
            require(transport.output_generation() != epoch && rate == transport.device_status().rate, "Restart failed");
            t.hold = false;
            return true;
        });
        add("replace pending workspace", [this] {
            if (!transport.plan_ready()) return false;
            require(!transport.running(), "Device restart rearmed Play");
            t.hold = true;
            change(material(1, 16, 10));
            play();
            return true;
        });
        add("native fallback by explicit edit", [this] {
            if (!t.held_calls) return false;
            transport.replace_workspace();
            change(material(0, 16, 10));
            t.hold = false;
            require(!transport.running() && transport.plan_ready(), "Invalid replacement");
            t.fail_activation = true;
            change(material(1, 32, 20));
            play();
            return true;
        });
        add("retry failed activation", [this] {
            if (!transport.playback_failed()) return false;
            require(!transport.pending_play() && !transport.running(), "Failed plan started");
            t.fail_activation = false;
            play();
            return true;
        });
        add("shutdown playing and auditioning", [this] {
            if (!transport.running() || !transport.observation().processed) return false;
            count = t.activated;
            transport.audition(60, 100, source->tracks.front().instrument);
            return true;
        });
        add("active release", [this] { return t.activated > count && transport.domain().outstanding() >= 2; });
    }
    void dense() {
        add("initial", [this] {
            t.release_ms = 8;
            change(material(2, 32, 32));
            play();
            return true;
        });
        add("concurrent render and export", [this] {
            if (!transport.running() || !transport.observation().processed) return false;
            offline(std::make_shared<const Project>(material(4, 32, 45)));
            dense_start = Clock::now();
            return true;
        });
        add("analysis", [this] {
            if (!jobs.idle()) return false;
            require(jobs.status("test", "render", AudioJobKind::render).state == AudioJobState::completed, "Render failed");
            jobs.submit_analysis("test", "analysis", "render", {});
            return true;
        });
        add("burst", [this] {
            if (!jobs.idle() || wave.wait_for(0ms) != std::future_status::ready) return false;
            require(jobs.status("test", "analysis", AudioJobKind::analysis).state == AudioJobState::completed, "Analysis failed");
            log << "export frames=" << wave.get().frames << std::endl;
            t.hold = true;
            tick = transport.position();
            change(material(4, 96, 128));
            log << "snapshot inline bytes=" << sizeof(Project) + source->tracks.capacity() * sizeof(Track)
                + source->pattern_placements.capacity() * sizeof(PatternPlacement)
                + source->sources.front().notes.capacity() * sizeof(Note) << " processor bytes=" << test::affine_size()
                << std::endl;
            return true;
        });
        add("cooperative supersession", [this] {
            if (!t.held_calls || transport.position() <= tick) return false;
            count = t.cancelled;
            for (int i = 0; i < 10; ++i) {
                auto next = *source;
                next.sources.front().notes.front().data.pitch = 65u + static_cast<unsigned>(i);
                next.tracks.front().mix.pan = i * 50;
                change(std::move(next));
            }
            return true;
        });
        add("cancellation", [this] {
            if (t.cancelled <= count) return false;
            t.hold = false;
            cancellation_us = us(request);
            t.delay_ms = 5;
            return true;
        });
        add("sustained publication", [this] {
            if (!transport.plan_ready()) return false;
            require(transport.running() && transport.active_generation() == transport.requested_generation(), "Obsolete plan");
            if (measured != sequence) { prepare_us = std::max(prepare_us, us(request)); measured = sequence; }
            if (Clock::now() - dense_start > 32s && rounds >= 20) return true;
            if (us(request) < 200000) return false;
            auto next = *source;
            next.sources.front().notes.front().data.pitch = 52 + rounds++ % 10;
            change(std::move(next));
            return false;
        });
    }

    bool marker(const char* name) { return std::filesystem::exists(folder / name); }
    void mark(const char* name) { std::ofstream(folder / name) << "ok"; }
    void serve_retained() {
        live.tick();
        if (auto pair = live.pending()) live.decide(pair->ticket, true, true);
        if (marker("release")) t.hold = false;
        if (marker("revoke-pending") && !marker("revoked-pending")) {
            live.revoke();
            require(!transport.pending_play(), "Revoked intent survived");
            mark("revoked-pending");
        }
        if (marker("block") && !t.block_offline) {
            t.block_offline = true;
            mark("blocked");
        }
        if (marker("block") && t.held_calls && !marker("held")) mark("held");
        if (marker("revoke") && !marker("revoked")) {
            live.revoke();
            mark("revoked");
        }
        if (marker("done")) close();
    }

    void timerCallback() override {
        const auto now = Clock::now();
        heartbeat = std::max(heartbeat, us(last));
        last = now;
        try {
            if (closing) { finish(); return; }
            if (now - started > 85s) throw std::runtime_error("Internal lifecycle deadline");
            if (mode == "--serve-retained") serve_retained();
            else if (!steps.empty()) {
                if (steps.front().second()) {
                    log << "step " << steps.front().first << " us=" << us(since) << std::endl;
                    steps.pop_front();
                    since = Clock::now();
                } else if (mode != "--dense" && mode != "--hang" && now - since > 8s)
                    throw std::runtime_error("Step deadline " + steps.front().first);
                if (steps.empty()) close();
            }
            if (!closing && !freeze_service) {
                transport.update(source);
                transport.collect();
                if (transport.playback_failed() && !t.fail_activation && !t.fail_create)
                    throw std::runtime_error(transport.error().toStdString());
            }
        } catch (const std::exception& e) {
            log << "FAIL " << e.what() << std::endl;
            failed = true;
            t.hold = false;
            t.intercepted = false;
            if (closing) {
                juce::JUCEApplication::getInstance()->setApplicationReturnValue(1);
                juce::JUCEApplication::getInstance()->quit();
            } else close();
        }
    }

public:
    LifecycleRun(juce::String action, const juce::File& dir)
        : folder(dir.getFullPathName().toWideCharPointer()), log(folder / "trace.txt"), mode(action) {
        t.owner = std::this_thread::get_id();
        t.release_ms = 20;
        source = std::make_shared<const Project>(material(1, 16, 20));
        if (mode == "--workspace-close") {
            t.hold = true;
            workspace = std::make_unique<Workspace>(catalog, nullptr, true);
            workspace->verify_export_close(*source, select_wave_destination(folder / "workspace.wav"));
            add("export started", [this] {
                if (!t.held_calls) return false;
                workspace->request_app_close([this] { mark("closed"); });
                return true;
            });
            add("workspace drained", [this] {
                if (!marker("closed")) return false;
                require(t.cancelled && t.destroyed && !std::filesystem::exists(folder / "workspace.wav"),
                        "Workspace published cancelled export or failed retirement");
                workspace.reset();
                return true;
            });
        } else if (mode == "--owner-close" || mode == "--hang") {
            t.hold = true;
            t.hang = mode == "--hang";
            jobs.submit_render("test", "owner", {source, "host", 0, {}}, {48000, {}, true, &transport.domain()});
            add("owner construction", [this] {
                if (!t.in_prepare) return false;
                if (t.hang) {
                    mark("hung");
                    close();
                    return true;
                }
                // The first worker is inside preparation. Leave another owner call queued at close.
                freeze_service = true;
                offline(source);
                return true;
            });
            add("owner service outstanding", [this] { return transport.domain().waiting() > 0; });
        } else {
            if (mode == "--serve-retained") {
                // Hosted runners have no output device. Keep processing off the owner thread.
                transport.verify_device(48000, 480);
                verification_output = std::jthread([this](std::stop_token stop) {
                    std::array<float, 480> left{}, right{};
                    while (!stop.stop_requested()) {
                        transport.verify_callback(left, right);
                        std::this_thread::sleep_for(10ms);
                    }
                });
                log << "Verification output, 48000 Hz, 480 frames" << std::endl;
            } else {
                require(transport.open(), "No audio endpoint");
                log << transport.device_text().toStdString() << std::endl;
            }
            if (mode == "--serve-retained") {
                t.hold = true;
                state.changed = [this] {
                    source = state.view.project;
                    transport.revision(state.view.revision);
                    transport.update(source);
                };
                state.replace(material(0, 16, 20));
                live.start();
                require(live.enabled(), "Missing pipe");
                mark("ready");
            } else if (mode == "--idle-close") {
                add("idle activated plan", [this] { return transport.plan_ready() && !transport.running() && t.activated; });
            } else if (mode == "--failed-close") {
                t.fail_create = true;
                add("failed preparation", [this] { return transport.playback_failed() && t.attempts && !t.acquired; });
            } else if (mode == "--queued-close") {
                change(material(2, 32, 16));
                freeze_service = true;
                add("pending live owner operation", [this] { return transport.domain().waiting() != 0; });
            } else if (mode == "--retire-close") {
                t.release_ms = 25;
                change(material(4, 32, 16));
                play();
                add("live plan", [this] {
                    if (!transport.running() || !transport.observation().processed) return false;
                    t.intercept = true;
                    return true;
                });
                add("withdraw during processing", [this] {
                    if (!t.intercepted) return false;
                    transport.replace_workspace();
                    change(material(0, 16, 16));
                    require(!t.destroyed && !t.deactivated && t.processing, "Hazard did not retain the active plan");
                    t.intercepted = false;
                    return true;
                });
                add("close during grouped retirement", [this] { return transport.domain().peak_retiring() >= 4; });
            } else if (mode == "--dense") dense();
            else matrix();
        }
        since = last = Clock::now();
        startTimer(4);
    }
};

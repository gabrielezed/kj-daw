#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <string>
#include <vector>

namespace kj {
constexpr int rate = 48000, bars = 4, steps = 16, lanes = 4;
constexpr std::array names{"Kick", "Snare", "Closed hat", "Clap"};
using Sequence = std::array<int, bars * steps>;
struct Track {
    Sequence velocity{};
    int gain = 80;
    bool mute = false;
};
struct Session {
    std::array<Track, lanes> tracks{};
    int bpm = 120;
    Session() {
        for (int i = 0; i < bars * steps; ++i) {
            tracks[0].velocity[i] = i % 8 == 0 ? 112 : 0;
            tracks[1].velocity[i] = i % 8 == 4 ? 98 : 0;
            tracks[2].velocity[i] = i % 2 == 0 ? (i % 4 == 0 ? 85 : 56) : 0;
            tracks[3].velocity[i] = i % 16 == 12 ? 66 : 0;
        }
    }
    int frame(int step) const { return int(std::llround(double(step) * rate * 15 / bpm)); }
    int length() const { return frame(bars * steps); }
    int stepAt(int pos) const {
        int step = std::min(bars * steps - 1, int(double(pos) * bpm / (rate * 15)));
        return step + (step + 1 < bars * steps && pos >= frame(step + 1));
    }
};
using Kit = std::array<std::vector<float>, lanes>;
inline Kit synthesize() {
    Kit kit;
    uint32_t seed = 59;
    for (int lane = 0; lane < lanes; ++lane) {
        auto& sound = kit[lane];
        sound.resize(rate / 2);
        double previous = 0;
        for (int i = 0; i < int(sound.size()); ++i) {
            const double t = double(i) / rate;
            seed = 1664525u * seed + 1013904223u;
            double noise = double(seed) / UINT32_MAX * 2 - 1;
            double high = (noise - previous) / 2;
            previous = noise;
            double value = 0;
            switch (lane) {
              case 0: value = std::sin(6.2831853 * (48*t + 1.65*(1-std::exp(-65*t)))) * std::exp(-11*t); break;
              case 1: value = (0.7*noise + 0.3*std::sin(6.2831853*185*t)) * std::exp(-22*t); break;
              case 2: value = high * std::exp(-60*t); break;
              case 3: value = high * std::exp(-21*t) * (t < 0.035 ? 0.25 + 0.75*std::abs(std::sin(t*290)) : 1); break;
            }
            sound[i] = float(value * std::min(1.0, t * 1600));
        }
    }
    return kit;
}
// Accumulate intersecting voices into a mono block, preserving tails across step boundaries.
inline void render(const Session& s, const Kit& kit, int start, float* out, int count) {
    std::fill_n(out, count, 0.f);
    for (int lane = 0; lane < lanes; ++lane) {
        const auto& track = s.tracks[lane];
        if (track.mute) continue;
        for (int step = 0; step < bars * steps; ++step) {
            const int v = track.velocity[step];
            if (!v) continue;
            const int offset = s.frame(step) - start;
            if (offset >= count) break;
            const auto& sound = kit[lane];
            const float amplitude = 0.5f * v / 127 * track.gain / 100;
            for (int i = std::max(0, offset); i < std::min(count, offset + int(sound.size())); ++i)
                out[i] += sound[i-offset] * amplitude;
        }
    }
    for (int i = 0; i < count; ++i) out[i] = std::clamp(out[i], -1.f, 1.f);
}
inline bool save(std::ostream& out, const Session& s) {
    out << "KJSESSION 1 " << s.bpm << '\n';
    for (const auto& track : s.tracks) {
        out << track.gain << ' ' << track.mute;
        for (int v : track.velocity) out << ' ' << v;
        out << '\n';
    }
    return bool(out);
}
inline bool load(std::istream& in, Session& target) {
    Session s;
    std::string tag;
    int version;
    if (!(in >> tag >> version >> s.bpm) || tag != "KJSESSION" || version != 1 || s.bpm < 40 || s.bpm > 240) return false;
    for (auto& track : s.tracks) {
        if (!(in >> track.gain >> track.mute) || track.gain < 0 || track.gain > 100) return false;
        for (auto& v : track.velocity) if (!(in >> v) || v < 0 || v > 127) return false;
    }
    in >> std::ws;
    if (!in.eof()) return false;
    target = s;
    return true;
}
inline bool wav(std::ostream& out, const Session& s, const Kit& kit) {
    auto number = [&](uint32_t n, int bytes) { while (bytes--) { out.put(char(n & 255)); n >>= 8; } };
    const int size = s.length() * 4;
    out.write("RIFF",4); number(36+size,4); out.write("WAVEfmt ",8); number(16,4);
    number(1,2); number(2,2); number(rate,4); number(rate*4,4); number(4,2); number(16,2);
    out.write("data",4); number(size,4);
    std::array<float,1024> block;
    for (int pos=0; pos<s.length(); pos+=block.size()) {
        int n=std::min(int(block.size()),s.length()-pos);
        render(s,kit,pos,block.data(),n);
        for(int i=0;i<n;++i) {
            auto sample=uint16_t(int16_t(std::lround(block[i]*32767)));
            number(sample,2); number(sample,2);
        }
    }
    return bool(out);
}
}

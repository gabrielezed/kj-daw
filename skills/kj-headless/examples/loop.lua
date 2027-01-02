-- A four-bar music loop written three times. Render the middle copy with --section Loop --tail cut.
-- 96 BPM makes four bars exactly 10 s, the longest render pre-roll, so each pass starts from one full preceding pass.
kj.project.set_tempo{ milliBpm = 96000 }
local bar = 4 * kj.ppq
local loop = 4 * bar
local cycles = 3
local total = cycles * loop

local function clip(track, name)
    return kj.clips.add{ track = track, name = name, start = 0, length = total }
end

local function wave(name, patch)
    local track = kj.tracks.add{ name = name }
    kj.devices.assign_instrument{ track = track, type = "kj.wave-synth" }
    kj.devices.invoke{ track = track, operation = "load-patch", arguments = "patch=i:" .. patch }
    return track, clip(track, name)
end

local function reverb(channel, mix, decay, damping)
    local slot = kj.inserts.add{ channel = channel, type = "kj.reverb", value = 0 }
    kj.inserts.set_parameter{ channel = channel, slot = slot, parameter = "mix", value = mix }
    kj.inserts.set_parameter{ channel = channel, slot = slot, parameter = "decay", value = decay }
    kj.inserts.set_parameter{ channel = channel, slot = slot, parameter = "damping", value = damping }
end

-- A tonal kick has no random noise; vary off keeps its three cycles identical.
local kick = kj.tracks.add{ name = "Kick" }
kj.devices.assign_instrument{ track = kick, type = "kj.drum" }
kj.devices.invoke{ track = kick, operation = "load-sound", arguments = "sound=i:200" }
kj.devices.set_parameter{ track = kick, parameter = "vary", value = 0 }
local kick_clip = clip(kick, "Kick")
local kick_notes = {}
for cycle = 0, cycles - 1 do
    for bar_index = 0, 3 do
        local origin = cycle * loop + bar_index * bar
        for step = 0, 12, 4 do
            kick_notes[#kick_notes + 1] = { origin + step * (bar // 16), 120, 60, 114 }
        end
    end
end
kj.midi.add_notes{ clip = kick_clip, notes = kick_notes }

local bass, bass_clip = wave("Bass", 0)
local roots = { 33, 29, 36, 31 }
local bass_notes = {}
for cycle = 0, cycles - 1 do
    for bar_index = 0, 3 do
        local root = roots[bar_index + 1]
        for step = 0, 7 do
            local pitch = root
            if step == 3 or step == 7 then pitch = root + 12 end
            bass_notes[#bass_notes + 1] = { cycle * loop + bar_index * bar + step * 480, 240, pitch, 102 }
        end
    end
end
kj.midi.add_notes{ clip = bass_clip, notes = bass_notes }

-- Fixed oscillator phases and no random/free LFO make the pad repeat exactly.
local pad, pad_clip = wave("Pad", 8)
kj.devices.set_parameter{ track = pad, parameter = "osc1-free", value = false }
kj.devices.set_parameter{ track = pad, parameter = "osc2-free", value = false }
kj.devices.set_parameter{ track = pad, parameter = "mod1-amount", value = 0 }
reverb(pad, 26, 60, 45)
local chords = { { 57, 60, 64, 69 }, { 53, 57, 60, 65 }, { 48, 52, 55, 60 }, { 55, 59, 62, 67 } }
local pad_notes = {}
for cycle = 0, cycles - 1 do
    for bar_index = 0, 3 do
        for _, pitch in ipairs(chords[bar_index + 1]) do
            pad_notes[#pad_notes + 1] = { cycle * loop + bar_index * bar, bar - 30, pitch, 80 }
        end
    end
end
kj.midi.add_notes{ clip = pad_clip, notes = pad_notes }

local arp, arp_clip = wave("Arp", 14)
kj.devices.set_parameter{ track = arp, parameter = "osc1-free", value = false }
kj.devices.set_parameter{ track = arp, parameter = "osc2-free", value = false }
kj.devices.set_parameter{ track = arp, parameter = "mod2-amount", value = 0 }
kj.devices.set_parameter{ track = arp, parameter = "amp-decay", value = 260 }
kj.devices.set_parameter{ track = arp, parameter = "amp-release", value = 110 }
reverb(arp, 20, 48, 55)
local arp_chords = {
    { 69, 72, 76, 81 }, { 65, 69, 72, 77 }, { 60, 64, 67, 72 }, { 62, 67, 71, 74 },
}
local arp_notes = {}
for cycle = 0, cycles - 1 do
    for bar_index = 0, 3 do
        local origin = cycle * loop + bar_index * bar
        for step = 0, 15 do
            local pitch = arp_chords[bar_index + 1][(step % 4) + 1]
            arp_notes[#arp_notes + 1] = { origin + step * (bar // 16), 180, pitch, 96 - (step % 4) * 4 }
        end
    end
end
kj.midi.add_notes{ clip = arp_clip, notes = arp_notes }

kj.markers.add{ name = "Loop", start = loop, length = loop }
return { loopTicks = loop, cycles = cycles }

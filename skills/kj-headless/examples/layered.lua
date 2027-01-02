-- A short layered cue with five named tracks. Export the mix and one file per layer.
local bar = 4 * kj.ppq
local length = 2 * bar

local function clip(track, name)
    return kj.clips.add{ track = track, name = name, start = 0, length = length }
end

local function drum(name, sound)
    local track = kj.tracks.add{ name = name }
    kj.devices.assign_instrument{ track = track, type = "kj.drum" }
    kj.devices.invoke{ track = track, operation = "load-sound", arguments = "sound=i:" .. sound }
    return track, clip(track, name)
end

local kick, kick_clip = drum("Kick", 200)
local hat, hat_clip = drum("Hats", 204)
local kick_notes, hat_notes = {}, {}
for bar_index = 0, 1 do
    local origin = bar_index * bar
    for step = 0, 12, 4 do
        kick_notes[#kick_notes + 1] = { origin + step * (bar // 16), 120, 60, 114 }
    end
    for step = 2, 14, 4 do
        hat_notes[#hat_notes + 1] = { origin + step * (bar // 16), 70, 60, 98 }
    end
end
kj.midi.add_notes{ clip = kick_clip, notes = kick_notes }
kj.midi.add_notes{ clip = hat_clip, notes = hat_notes }

local bass = kj.tracks.add{ name = "Bass" }
kj.devices.assign_instrument{ track = bass, type = "kj.wave-synth" }
kj.devices.invoke{ track = bass, operation = "load-patch", arguments = "patch=i:0" }
local bass_clip = clip(bass, "Bass")
local bass_notes = {}
local bass_roots = { 33, 29 }
local offsets = { 0, 0, 12, 0, 0, 7, 12, 7 }
for bar_index = 0, 1 do
    for step = 0, 7 do
        bass_notes[#bass_notes + 1] = {
            bar_index * bar + step * 480, 360, bass_roots[bar_index + 1] + offsets[step + 1], 102,
        }
    end
end
kj.midi.add_notes{ clip = bass_clip, notes = bass_notes }

local pad = kj.tracks.add{ name = "Chords" }
kj.devices.assign_instrument{ track = pad, type = "kj.wave-synth" }
kj.devices.invoke{ track = pad, operation = "load-patch", arguments = "patch=i:8" }
local pad_slot = kj.inserts.add{ channel = pad, type = "kj.reverb", value = 0 }
kj.inserts.set_parameter{ channel = pad, slot = pad_slot, parameter = "mix", value = 24 }
kj.inserts.set_parameter{ channel = pad, slot = pad_slot, parameter = "decay", value = 55 }
kj.inserts.set_parameter{ channel = pad, slot = pad_slot, parameter = "damping", value = 45 }
local pad_clip = clip(pad, "Chords")
local chords = { { 57, 60, 64, 69 }, { 53, 57, 60, 65 } }
local pad_notes = {}
for bar_index = 0, 1 do
    for _, pitch in ipairs(chords[bar_index + 1]) do
        pad_notes[#pad_notes + 1] = { bar_index * bar, bar - 30, pitch, 80 }
    end
end
kj.midi.add_notes{ clip = pad_clip, notes = pad_notes }

local arp = kj.tracks.add{ name = "Arp" }
kj.devices.assign_instrument{ track = arp, type = "kj.wave-synth" }
kj.devices.invoke{ track = arp, operation = "load-patch", arguments = "patch=i:14" }
local arp_slot = kj.inserts.add{ channel = arp, type = "kj.reverb", value = 0 }
kj.inserts.set_parameter{ channel = arp, slot = arp_slot, parameter = "mix", value = 20 }
kj.inserts.set_parameter{ channel = arp, slot = arp_slot, parameter = "decay", value = 48 }
kj.inserts.set_parameter{ channel = arp, slot = arp_slot, parameter = "damping", value = 55 }
local arp_clip = clip(arp, "Arp")
local arp_notes = {}
local arp_chords = { { 69, 72, 76, 81 }, { 65, 69, 72, 77 } }
for bar_index = 0, 1 do
    for step = 0, 15 do
        local pitch = arp_chords[bar_index + 1][(step % 4) + 1]
        arp_notes[#arp_notes + 1] = {
            bar_index * bar + step * (bar // 16), 180, pitch, 96 - (step % 4) * 4,
        }
    end
end
kj.midi.add_notes{ clip = arp_clip, notes = arp_notes }

return { lengthTicks = length, layers = 5 }

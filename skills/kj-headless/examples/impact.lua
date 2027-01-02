-- One impact with seeded variations. Run from the package root with --seed and optional --args '{"pitch":0}'.
local args = kj.args or {}
local semitones = math.random(-2, 2) + (args.pitch or 0)
local frequency = 55 * 2 ^ (semitones / 12)
local decay = 1200 + math.random(-200, 220)

local track = kj.tracks.add{ name = "Impact" }
kj.devices.assign_instrument{ track = track, type = "kj.drum" }
kj.devices.invoke{ track = track, operation = "load-sound", arguments = "sound=i:401" }
kj.devices.set_parameter{ track = track, parameter = "tone-pitch", value = frequency }
kj.devices.set_parameter{ track = track, parameter = "tone-decay", value = decay }
kj.devices.set_parameter{ track = track, parameter = "level", value = -10 }

local slot = kj.inserts.add{ channel = track, type = "kj.reverb", value = 0 }
kj.inserts.set_parameter{ channel = track, slot = slot, parameter = "mix", value = 24 + math.random(0, 10) }
kj.inserts.set_parameter{ channel = track, slot = slot, parameter = "decay", value = 60 + math.random(-3, 5) }
kj.inserts.set_parameter{ channel = track, slot = slot, parameter = "damping", value = 35 + math.random(0, 15) }

local clip = kj.clips.add{ track = track, name = "Impact", start = 0, length = kj.ppq }
kj.midi.add_note{ clip = clip, start = 0, duration = kj.ppq, pitch = 60, velocity = 124 }
return { track = track, seed = kj.seed, pitchHz = frequency, decayMs = decay }

-- One short two-note interface confirmation. Optional --args '{"transpose":0}' shifts both notes.
local args = kj.args or {}
local transpose = args.transpose or 0

local track = kj.tracks.add{ name = "Interface" }
kj.devices.assign_instrument{ track = track, type = "kj.wave-synth" }
kj.devices.invoke{ track = track, operation = "load-patch", arguments = "patch=i:14" }
kj.devices.set_parameter{ track = track, parameter = "amp-decay", value = 130 }
kj.devices.set_parameter{ track = track, parameter = "amp-sustain", value = 0 }
kj.devices.set_parameter{ track = track, parameter = "amp-release", value = 70 }
kj.devices.set_parameter{ track = track, parameter = "level", value = -2 }

local clip = kj.clips.add{ track = track, name = "Confirm", start = 0, length = 960 }
kj.midi.add_notes{ clip = clip, notes = {
    { 0, 150, 72 + transpose, 112 },
    { 105, 240, 79 + transpose, 112 },
} }
return { track = track, transpose = transpose }

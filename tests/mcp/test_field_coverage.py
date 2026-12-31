import unittest

from field_coverage import compare

RECORDS = """KJ-PROJECT 39
project "Song \\"A\\"" 40 5 3 -150
assets 1 3 1
audio-asset 1 "Kick" abc audio/wav 100 24000 1 40 92308 5 4
tempo 1 0 120000
meter 2 0 4 4
marker 14 "Drop A" 960 1920
relation 17 same-source 4 9 proposed agent "Close and far" 1 2 -350 1 910 640 0 40 1
script 40 "Hat maker" "Lua 5.5" 7 7 9 1 2
script-arguments "{\\"bars\\":2}"
script-source "local a = \\"x\\\\\\\\y\\"\\\\n"
script-source "return a"
source 1 "Phrase" 1920
note 3 0 480 60 100
control cc11
point 0 90
control pitch-bend
point 0 0 30
point 960 -8192
track 4 "Lead" -300 250 1 0 "kj.sampler" 2 1 0 1
parameter root i:57
parameter level f:-3.5
audio-binding sample 1
instrument-label "Felt piano" 11 12
instrument-preset "Soft \\"A\\"" 13 14
midi-input "" "" 7
role microphone
input 3 2 1 0
lane 9
region 5 1 0 2 30 10 20 -300 1 0 3368601 7 1450 1 2 1 0 0 1 1 -125 1500000 -300 7
route 8
send 15 8 -600 1 0
effects-bypass
insert 6 "kj.drive" 600 1 0
clip 7 "Phrase" 0 1920 1
automation 6 "drive"
point 0 100 -40
point 960 200
asleep "kj.poly-synth" "instrument:attack"
point 0 5
group 8 "Bus" -200
master
insert 10 "kj.drive" 300 0 0
insert 16 "kj.envelope" 0 0 1 0 0 4
insert-device "kj.envelope" 1 0 0
insert 18 "kj.convolver" 0 0 1
insert-device "kj.convolver" 1 0 0
insert-audio ir-a 1
insert-label "Small room" 0 0
insert-preset "Rooms" 15 16
pattern 11 "Beat" 3840
pattern-lane 12 "Kick" 4 1
pattern-placement 13 11 0
part-variant 20 "Heavy" 255 0
part 21 4 0 1920 20
part-version 0
source 2 "Old phrase" 1920
note 3 0 480 48 90
control cc11
point 0 64 10
region 5 1 0 2 30 0 0 0 0 0 0 0 0 0 0
clip 7 "Phrase" 0 1920 2
automation 0 "instrument:level"
point 0 -3000
sound 30 4 20
sound-version 0
sound-mixer -100 0 1 8
sound-instrument "kj.poly-synth" 1 1 0
parameter attack f:5
send 15 8 0 0 1
effects-bypass
same-insert 6 20
insert 31 "kj.convolver" 0 0 1
insert-device "kj.convolver" 1 0 0
insert-label "Hall" 1 2
automation 0 "gain"
point 0 -300
same-automation 6 "drive" 20
kept-audio 20 1 1798700000
end
"""


def reads():
    return {
        "status": {"storedName": 'Song "A"'},
        "assets": [{"id": "1", "name": "Kick", "digest": "abc", "mediaType": "audio/wav", "bytes": 100,
                    "sampleRateHz": 24000, "channels": 1, "frames": 40,
                    "tempo": {"milliBpm": 92308, "firstBeatFrame": 5, "beatsPerBar": 4},
                    "kept": [{"variant": "20", "time": 1798700000}]}],
        "tempos": [{"id": "1", "start": 0, "milliBpm": 120000, "ramp": False}],
        "meters": [{"id": "2", "start": 0, "numerator": 4, "denominator": 4}],
        "markers": [{"id": "14", "name": "Drop A", "start": 960, "length": 1920}],
        "relations": [{"id": "17", "kind": "same-source", "from": "4", "to": "9", "state": "proposed", "author": "agent",
                       "note": "Close and far", "measured": {"from": "1", "to": "2", "delayUs": -350, "inverted": True, "clear": True,
                                                                  "strength": 910, "clarity": 640, "start": "0", "frames": "40", "version": 1}}],
        "scripts": [{"id": "40", "name": "Hat maker", "runtime": "Lua 5.5", "seed": "7", "first": "7", "end": "9", "firstSource": "1", "endSource": "2"}],
        "script_text": {"40": [{"part": "arguments", "text": '{"bars":2}'}, {"part": "source", "text": 'local a = "x\\y"\n'}, {"part": "source", "text": "return a"}]},
        "sources": [{"id": "1", "name": "Phrase", "length": 1920, "controls": ["cc11", "pitch-bend"]}],
        "source_controls": {"1": [{"control": "cc11", "tick": 0, "value": 90, "curve": 0},
                                  {"control": "pitch-bend", "tick": 0, "value": 0, "curve": 30},
                                  {"control": "pitch-bend", "tick": 960, "value": -8192, "curve": 0}]},
        "source_notes": {"1": [{"id": "3", "start": 0, "duration": 480, "pitch": 60, "velocity": 100}]},
        "resources": [{"id": "4", "name": "Lead", "midiInput": "", "midiName": "", "midiChannel": 7, "role": "microphone", "recording": {"input": 3, "channels": 2, "armed": True, "monitor": False}, "mixer": {"gain": -300, "pan": 250, "mute": True, "solo": False, "inverted": True},
                       "instrument": {"deviceType": "kj.sampler", "schema": 2, "opaqueBytes": 0,
                                      "parameters": {"root": 57, "level": -3.5, "tune": 0},
                                      "audioBindings": {"sample": "1"},
                                      "label": {"text": "Felt piano", "current": True},
                                      "preset": {"name": 'Soft "A"', "current": False, "changed": "hidden"}}}],
        "routing": [
            {"kind": "track", "id": "4", "parent": "9", "output": "8", "send": "8", "sendGain": -600, "effectsBypass": True,
             "sends": [{"id": "15", "destination": "8", "gain": -600, "pre": True, "enabled": False}],
             "regions": [{"id": "5", "asset": "1", "start": 0, "offsetFrames": "2", "frames": "30", "fadeIn": 10,
                          "fadeOut": 20, "gain": -300, "muted": True, "reversed": False, "colour": 3368601,
                          "group": 7, "takeGain": 1450, "take": 1, "stretch": 1500000, "pitch": -300, "snapFrames": "7", "snap": 1,
                          "takes": [{"asset": "1", "offsetFrames": "0", "gain": 0},
                                    {"asset": "1", "offsetFrames": "1", "gain": -125}]}],
             "inserts": [{"id": "6", "type": "kj.drive", "value": 600, "bypass": True, "kind": "kernel"}]},
            {"kind": "group", "id": "8", "name": "Bus", "gain": -200, "effectsBypass": False, "inserts": []},
            {"kind": "master", "id": "0", "gain": -150, "effectsBypass": False,
             "inserts": [{"id": "10", "type": "kj.drive", "value": 300, "bypass": False, "kind": "kernel"},
                         {"id": "16", "type": "kj.envelope", "value": 0, "bypass": False, "kind": "processor", "notes": {"source": "4"},
                          "device": {"deviceType": "kj.envelope", "schema": 1, "opaqueBytes": 0, "parameters": {}}},
                         {"id": "18", "type": "kj.convolver", "value": 0, "bypass": False, "kind": "processor",
                          "device": {"deviceType": "kj.convolver", "schema": 1, "opaqueBytes": 0, "parameters": {},
                                     "audioBindings": {"ir-a": "1"}},
                          "label": {"text": "Small room", "current": False, "changed": "hidden"},
                          "preset": {"name": "Rooms", "current": True}}]}],
        "ordinary_clips": {"4": [{"id": "7", "name": "Phrase", "start": 0, "length": 1920, "sourceId": "1"}]},
        "automation": [{"channelId": "4", "slotId": "6", "parameter": "drive",
                        "points": [{"tick": "0", "value": 100, "curve": -40},
                                   {"tick": "960", "value": 200, "curve": 0}]},
                       {"channelId": "4", "slotId": "0", "parameter": "instrument:attack", "asleep": "kj.poly-synth",
                        "points": [{"tick": "0", "value": 5, "curve": 0}]}],
        "patterns": [{"id": "11", "name": "Beat", "length": 3840}],
        "pattern_lanes": {"11": [{"id": "12", "name": "Kick", "trackId": "4", "sourceId": "1"}]},
        "pattern_placements": [{"id": "13", "patternId": "11", "start": 0}],
        "variants": [{"id": "20", "name": "Heavy", "colour": 255, "away": False, "partCount": 1, "playingPartCount": 1}],
        "variant_parts": [{"id": "21", "trackId": "4", "start": 0, "length": 1920, "playing": "20",
                           "versions": [{"variant": "0", "name": "Original"}, {"variant": "20", "name": "Heavy"}]}],
        "variant_content": {"21": [
            {"variant": "0", "kind": "clip", "id": "7", "name": "Phrase", "start": 0, "length": 1920, "sourceId": "2"},
            {"variant": "0", "kind": "source", "id": "2", "name": "Old phrase", "length": 1920, "ofProject": False},
            {"variant": "0", "kind": "note", "id": "3", "start": 0, "duration": 480, "pitch": 48, "velocity": 90, "sourceId": "2"},
            {"variant": "0", "kind": "control", "sourceId": "2", "control": "cc11", "tick": 0, "value": 64, "curve": 10},
            {"variant": "0", "kind": "audioItem", "id": "5", "asset": "1", "start": 0, "offsetFrames": "2", "frames": "30", "fadeIn": 0,
             "fadeOut": 0, "gain": 0, "muted": False, "reversed": False, "colour": 0, "group": 0, "takeGain": 0, "take": 0,
             "stretch": 1000000, "pitch": 0, "snapFrames": "0", "takes": []},
            {"variant": "0", "kind": "automation", "parameter": "instrument:level", "tick": 0, "value": -3000, "curve": 0},
            {"variant": "20", "kind": "note", "id": "3", "start": 0, "duration": 480, "pitch": 60, "velocity": 100, "sourceId": "1"}]},
        "variant_sounds": [{"id": "30", "channelId": "4", "channelKind": "track", "playing": "20",
                            "versions": [{"variant": "0", "name": "Original"}, {"variant": "20", "name": "Heavy"}]}],
        "variant_sound_content": {"30": [
            {"variant": "0", "kind": "mixer", "gain": -100, "pan": 0, "inverted": True, "output": "8", "effectsBypass": True},
            {"variant": "0", "kind": "instrument", "device": {"deviceType": "kj.poly-synth", "schema": 1, "opaqueBytes": 0, "parameters": {"attack": 5}}},
            {"variant": "0", "kind": "send", "id": "15", "destination": "8", "gain": 0, "pre": False, "enabled": True},
            {"variant": "0", "kind": "insert", "id": "6", "type": "kj.drive", "effectKind": "kernel", "value": 600, "bypass": True},
            {"variant": "0", "kind": "insert", "id": "31", "type": "kj.convolver", "effectKind": "processor", "value": 0, "bypass": False,
             "device": {"deviceType": "kj.convolver", "schema": 1, "opaqueBytes": 0, "parameters": {}},
             "label": {"text": "Hall", "current": True}},
            {"variant": "0", "kind": "automation", "slotId": "0", "parameter": "gain", "tick": 0, "value": -300, "curve": 0},
            {"variant": "0", "kind": "automation", "slotId": "6", "parameter": "drive", "tick": 0, "value": 100, "curve": -40},
            {"variant": "20", "kind": "insert", "id": "6", "type": "kj.drive", "effectKind": "kernel", "value": 600, "bypass": True},
            {"variant": "20", "kind": "automation", "slotId": "6", "parameter": "drive", "tick": 0, "value": 100, "curve": -40}]},
    }


class FieldCoverageTests(unittest.TestCase):
    def test_matching_reads_pass(self):
        self.assertEqual(compare(RECORDS, reads()), [])

    def test_missing_or_different_reads_fail(self):
        changed = reads()
        changed["routing"][0]["regions"][0]["fadeOut"] = 21
        del changed["resources"][0]["instrument"]["audioBindings"]["sample"]
        changed["automation"][0]["points"].pop()
        changed["routing"][0]["sends"][0]["pre"] = False
        changed["routing"][2]["inserts"][2]["device"]["audioBindings"]["ir-a"] = "2"
        changed["routing"][2]["inserts"][2]["label"]["current"] = True
        del changed["resources"][0]["instrument"]["preset"]
        changed["routing"][0]["effectsBypass"] = False
        changed["routing"][1]["effectsBypass"] = True
        problems = compare(RECORDS, changed)
        self.assertEqual(len(problems), 10, problems)

    def test_saved_scripts_are_compared(self):
        changed = reads()
        changed["scripts"][0].update(seed="8", end="10")
        changed["script_text"]["40"][1]["text"] = "local a = 1"
        del changed["script_text"]["40"][0]
        self.assertEqual(len(compare(RECORDS, changed)), 4, compare(RECORDS, changed))

    def test_versions_that_wait_are_compared(self):
        changed = reads()
        content = changed["variant_content"]["21"]
        content[2]["pitch"] = 60
        content[4]["frames"] = "29"
        del content[5]
        changed["variants"][0]["colour"] = 0
        self.assertEqual(len(compare(RECORDS, changed)), 5, compare(RECORDS, changed))

    def test_sounds_that_wait_are_compared(self):
        changed = reads()
        content = changed["variant_sound_content"]["30"]
        content[0].update(gain=0, effectsBypass=False)
        content[1]["device"]["parameters"]["attack"] = 6
        content[2]["pre"] = True
        content[3]["value"] = 500
        content[5]["value"] = 0
        del content[8]
        del changed["automation"][1]["asleep"]
        changed["variant_sounds"][0]["playing"] = "0"
        problems = compare(RECORDS, changed)
        self.assertEqual(len(problems), 10, problems)

    def test_older_schemas_are_read_migrated(self):
        older = RECORDS.replace('"kj.sampler" 2 1 0', '"kj.sampler" 1 1 0').replace("parameter level f:-3.5",
                                                                                   "parameter level i:-35")
        self.assertEqual(compare(older, reads()), [])
        newer = RECORDS.replace('"kj.sampler" 2 1 0', '"kj.sampler" 3 1 0')
        self.assertEqual(compare(newer, reads()), ["track 4 schema: stored 3, read 2"])

    def test_tempo_ramp_is_read_back(self):
        ramped = RECORDS.replace("tempo 1 0 120000", "tempo 1 0 120000 1")
        self.assertEqual(compare(ramped, reads()), ["tempo 1 ramp: stored True, read False"])
        public = reads()
        public["tempos"][0]["ramp"] = True
        self.assertEqual(compare(ramped, public), [])
        self.assertEqual(compare(RECORDS, public), ["tempo 1 ramp: stored False, read True"])

    def test_unknown_records_and_new_fields_fail(self):
        problems = compare(RECORDS.replace("\nend\n", "\nscene 1 \"Intro\"\nend\n"), reads())
        self.assertEqual(problems, ["persistent record 'scene' has no public-read mapping"])
        problems = compare(RECORDS.replace("meter 2 0 4 4", "meter 2 0 4 4 1"), reads())
        self.assertEqual(problems, ["meter has 5 fields, the coverage table expects 4"])
        extra = reads()
        extra["patterns"].append({"id": "99", "name": "Ghost", "length": 1})
        self.assertEqual(compare(RECORDS, extra), ["1 pattern records but 2 public rows"])


if __name__ == "__main__":
    unittest.main()

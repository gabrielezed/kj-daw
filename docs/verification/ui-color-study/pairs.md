| Actual pair / location and source | Dark FG / composited BG | Ratio | Light FG / composited BG | Ratio | Target | Dark / light result |
| --- | --- | --- | --- | --- | --- | --- |
| Primary labels — Workspace.cpp:660,735,870; Theme.hpp:62 | #EFF4F5 / #101215 | 16.91 | #18272D / #D1D7DA | 10.57 | 4.5 | PASS / PASS |
| Panel text — SettingsPanel.hpp:453; LibraryPanel.hpp:120 | #EFF4F5 / #202428 | 14.08 | #18272D / #E6EBED | 12.78 | 4.5 | PASS / PASS |
| Recessed field/plot text — Theme.hpp:57; SourceMarkers.hpp:93 | #EFF4F5 / #14171A | 16.22 | #18272D / #FAFCFC | 14.92 | 4.5 | PASS / PASS |
| Parameter captions — DeviceControl.hpp:18; DeviceControl.hpp:228 | #EFF4F5 / #181C20 | 15.44 | #18272D / #F1F4F5 | 13.90 | 4.5 | PASS / PASS |
| Secondary panel labels — LibraryPanel.hpp:121 | #A6B2B8 / #202428 | 7.20 | #435962 / #E6EBED | 6.14 | 4.5 | PASS / PASS |
| Secondary field/plot labels — KeysLamp.hpp:54; equalizer_panel.cpp:518 | #A6B2B8 / #14171A | 8.29 | #435962 / #FAFCFC | 7.17 | 4.5 | PASS / PASS |
| Render summary secondary labels — RenderPanel.hpp:601; AudioRenderPanel.hpp:249 | #A6B2B8 / #101215 | 8.65 | #435962 / #D1D7DA | 5.08 | 4.5 | PASS / PASS |
| Position and instrument-mode note names — Workspace.cpp:666; KeysLamp.hpp:57 | #50E1C4 / #14171A | 11.06 | #006F64 / #FAFCFC | 5.90 | 4.5 | PASS / PASS |
| Library analysis progress text — LibraryPanel.hpp:126 | #50E1C4 / #202428 | 9.60 | #006F64 / #E6EBED | 5.05 | 4.5 | PASS / PASS |
| Render summary values — RenderPanel.hpp:590,602; AudioRenderPanel.hpp:241,250 | #50E1C4 / #101215 | 11.53 | #006F64 / #D1D7DA | 4.18 | 4.5 | PASS / FAIL |
| Render attention message — RenderPanel.hpp:612; AudioRenderPanel.hpp:256 | #FFC362 / #101215 | 11.82 | #905000 / #D1D7DA | 4.33 | 4.5 | PASS / FAIL |
| Render error message — RenderPanel.hpp:612; AudioRenderPanel.hpp:256 | #FF746D / #101215 | 7.12 | #A52A37 / #D1D7DA | 4.84 | 4.5 | PASS / PASS |
| Drum pitch / Multiband gain-reduction text — drum_panel.cpp:38,86; BandDisplay.hpp:291 | #FFC362 / #14171A | 11.34 | #905000 / #FAFCFC | 6.12 | 4.5 | PASS / PASS |
| Multiband positive gain text — BandDisplay.hpp:291 | #50E1C4 / #14171A | 11.06 | #006F64 / #FAFCFC | 5.90 | 4.5 | PASS / PASS |
| Selected menu text / on button text — Theme.hpp:50,73 | #14171A / #50E1C4 | 11.06 | #FAFCFC / #006F64 | 5.90 | 4.5 | PASS / PASS |
| Mute on button text — Theme.hpp:93; Theme.hpp:50 | #14171A / #FF746D | 6.83 | #FAFCFC / #A52A37 | 6.83 | 4.5 | PASS / PASS |
| Solo/Bypass on button text — Theme.hpp:94; Theme.hpp:50 | #14171A / #FFC362 | 11.34 | #FAFCFC / #905000 | 6.12 | 4.5 | PASS / PASS |
| Ordinary idle button text — Theme.hpp:47,49 | #EFF4F5 / #2A3035 | 12.04 | #18272D / #D5DFE2 | 11.33 | 4.5 | PASS / PASS |
| PanelFrame title text — PanelFrame.hpp:81,87 | #EFF4F5 / #2F3336 | 11.49 | #18272D / #D7DDDF | 11.19 | 4.5 | PASS / PASS |
| LampButton enabled caption — LampButton.hpp:17,30 | #EFF4F5 / #303438 | 11.31 | #18272D / #D6DCDE | 11.08 | 4.5 | PASS / PASS |
| LampButton disabled caption — LampButton.hpp:30 | #6B7378 / #303438 | 2.60 | #8C9AA0 / #D6DCDE | 2.09 | 4.5 | REVIEW (disabled) / REVIEW (disabled) |
| InsertRow disabled text — InsertRow.hpp:116; Theme.hpp:95 | #8A8F91 / #24292D | 4.49 | #7B868A / #DFE6E8 | 2.96 | 4.5 | REVIEW (disabled) / REVIEW (disabled) |
| InsertRow stale preset tag text — InsertRow.hpp:127 | #A0A6A8 / #2A3035 | 5.41 | #647175 / #D5DFE2 | 3.72 | 4.5 | PASS / FAIL |
| Library uncertain tag text — LibraryPanel.hpp:289 | #70797E / #202428 | 3.51 | #84939A / #E6EBED | 2.64 | 4.5 | FAIL / FAIL |
| Source phrase name on 28% amber band — SourceMarkers.hpp:150,152 | #EFF4F5 / #55472E | 8.13 | #18272D / #DCCCB6 | 9.77 | 4.5 | PASS / PASS |
| Source phrase name on 45% amber band — SourceMarkers.hpp:150,152 | #EFF4F5 / #7E653A | 4.97 | #18272D / #CAAE8A | 7.27 | 4.5 | PASS / PASS |
| LevelHistory scale text, quiet background — level_screens.hpp:89 | #B8BDBE / #14171A | 9.48 | #515C61 / #FAFCFC | 6.68 | 4.5 | PASS / PASS |
| LevelHistory scale text, overlapping fills — level_screens.hpp:76,80,89 | #CECFCB / #6A614F | 3.90 | #40494A / #B8B0A0 | 4.30 | 4.5 | FAIL / FAIL |
| Focused Send Changes secondary row text — SendChangesPanel.hpp:378,393 | #A6B2B8 / #4D4434 | 4.42 | #435962 / #D5CCBE | 4.64 | 4.5 | FAIL / PASS |
| Close-button X, idle — CloseButton.hpp:19,24 | #EFF4F5 / #303438 | 11.31 | #18272D / #D6DCDE | 11.08 | 3 | PASS / PASS |
| Close-button X, hover — CloseButton.hpp:19,24 | #EFF4F5 / #6E4040 | 7.66 | #18272D / #CFA8AD | 7.21 | 3 | PASS / PASS |
| Field/plot border against panel — Theme.hpp:54; TagButton.hpp:61; PanelFrame.hpp:76 | #41494E / #202428 | 1.70 | #B1BFC5 / #E6EBED | 1.57 | 3 | FAIL / FAIL |
| Field/plot border against well — SourceMarkers.hpp:93,96; level_screens.hpp:20 | #41494E / #14171A | 1.96 | #B1BFC5 / #FAFCFC | 1.83 | 3 | FAIL / FAIL |
| Lamp/control border against alternate — DeviceControl.hpp:18; LampButton.hpp:19 | #41494E / #181C20 | 1.87 | #B1BFC5 / #F1F4F5 | 1.71 | 3 | FAIL / FAIL |
| Readout border against backdrop — FolderList.hpp:219,222; AudioRenderPanel.hpp:241 | #41494E / #101215 | 2.04 | #B1BFC5 / #D1D7DA | 1.30 | 3 | FAIL / FAIL |
| Focus ring against panel — SettingsPanel.hpp:464 | #FFC362 / #202428 | 9.84 | #905000 / #E6EBED | 5.24 | 3 | PASS / PASS |
| Focus ring against well — Theme.hpp:60; SourceMarkers.hpp:158 | #FFC362 / #14171A | 11.34 | #905000 / #FAFCFC | 6.12 | 3 | PASS / PASS |
| Focus ring against alternate — DeviceControl.hpp:74 | #FFC362 / #181C20 | 10.80 | #905000 / #F1F4F5 | 5.70 | 3 | PASS / PASS |
| Callout / PanelFrame outer edge — Theme.hpp:243; PanelFrame.hpp:94 | #A6B2B8 / #202428 | 7.20 | #435962 / #E6EBED | 6.14 | 3 | PASS / PASS |
| Idle ordinary button fill boundary — Theme.hpp:47,95,98 (no idle outline) | #2A3035 / #202428 | 1.17 | #D5DFE2 / #E6EBED | 1.13 | 3 | FAIL / FAIL |
| Signal/activity indicator on MIDI panel — MidiSettings.hpp:101; SettingsPanel.hpp:73; DeviceControl.hpp:18 | #50D790 / #181C20 | 9.35 | #008556 / #F1F4F5 | 4.23 | 3 | PASS / PASS |
| Inactive MIDI indicator — MidiSettings.hpp:101 | #4A5055 / #181C20 | 2.10 | #B4BEC2 / #F1F4F5 | 1.71 | N/A | N/A / N/A |
| CPU active normal LED — LoadReadout.hpp:55 | #50D790 / #14171A | 9.82 | #008556 / #FAFCFC | 4.54 | 3 | PASS / PASS |
| CPU warning LED — LoadReadout.hpp:17,55 | #FFC362 / #14171A | 11.34 | #905000 / #FAFCFC | 6.12 | 3 | PASS / PASS |
| CPU overload LED — LoadReadout.hpp:17,55 | #FF746D / #14171A | 6.83 | #A52A37 / #FAFCFC | 6.83 | 3 | PASS / PASS |
| CPU unlit meter LED — LoadReadout.hpp:55 | #1E362D / #14171A | 1.39 | #D2E9E1 / #FAFCFC | 1.24 | N/A | N/A / N/A |
| CPU unlit focus LED — LoadReadout.hpp:55 | #3A3326 / #14171A | 1.44 | #E9E0D3 / #FAFCFC | 1.27 | N/A | N/A / N/A |
| CPU unlit danger LED — LoadReadout.hpp:55 | #3A2627 / #14171A | 1.27 | #ECDADC / #FAFCFC | 1.30 | N/A | N/A / N/A |
| Input signal lamp near threshold — AudioSettings.hpp:182 | #317153 / #181C20 | 2.95 | #83C2AD / #F1F4F5 | 1.85 | 3 | FAIL / FAIL |
| Output/accent plot trace — level_screens.hpp:78; WaveEditor.hpp:54 | #50E1C4 / #14171A | 11.06 | #006F64 / #FAFCFC | 5.90 | 3 | PASS / PASS |
| Reduction/focus plot trace — level_screens.hpp:82 | #FFC362 / #14171A | 11.34 | #905000 / #FAFCFC | 6.12 | 3 | PASS / PASS |
| Input history fill without an outline — level_screens.hpp:76 | #40464A / #14171A | 1.88 | #C3CBCD / #FAFCFC | 1.60 | 3 | FAIL / FAIL |
| Multiband spectrum trace — BandDisplay.hpp:248 | #388A61 / #14171A | 4.26 | #64B598 / #FAFCFC | 2.37 | 3 | PASS / FAIL |
| Multiband unselected band boundary — BandDisplay.hpp:278 | #5D6569 / #14171A | 3.03 | #9EAAAF / #FAFCFC | 2.31 | 3 | PASS / FAIL |
| Multiband selected band boundary — BandDisplay.hpp:278 | #979C9D / #14171A | 6.48 | #727C80 / #FAFCFC | 4.15 | 3 | PASS / PASS |
| Envelope current-level line — EnvelopeScreen.hpp:66 | #D0A154 / #14171A | 7.63 | #A57232 / #FAFCFC | 4.04 | 3 | PASS / PASS |
| LampButton active accent core — LampButton.hpp:24,27 | #78E7D1 / #3A6862 | 4.24 | #3A9087 / #95BBB9 | 1.83 | 3 | PASS / FAIL |
| LampButton inactive core — LampButton.hpp:27 | #101215 / #303438 | 1.50 | #D1D7DA / #D6DCDE | 1.05 | N/A | N/A / N/A |
| LED glow only — LampButton.hpp:24 | #3A6862 / #303438 | 1.99 | #95BBB9 / #D6DCDE | 1.50 | N/A | N/A / N/A |
| Rotary knob pointer upper tip — Theme.hpp:166–175 | #EFF4F5 / #4C5154 | 7.25 | #18272D / #BAC1C4 | 8.42 | 3 | PASS / PASS |
| Rotary knob pointer lower tip — Theme.hpp:166–175 | #EFF4F5 / #2D3135 | 11.81 | #18272D / #D9DEE1 | 11.33 | 3 | PASS / PASS |
| Transport Play icon, idle upper interior — Theme.hpp:83–86,109–113 | #50D790 / #44484B | 5.04 | #008556 / #CCD1D3 | 3.04 | 3 | PASS / PASS |
| Transport Play icon, idle lower interior — Theme.hpp:83–86,109–113 | #50D790 / #35393C | 6.36 | #008556 / #BBC0C1 | 2.54 | 3 | PASS / FAIL |
| Sample waveform — SourceMarkers.hpp:123 | #C7CCCD / #14171A | 11.09 | #414D52 / #FAFCFC | 8.47 | 3 | PASS / PASS |
| Grid line (not sole control edge) — TimeGrid.hpp:14; drum_panel.cpp:46 | #2A3035 / #14171A | 1.35 | #D5DFE2 / #FAFCFC | 1.32 | N/A | N/A / N/A |
| Restart/editor label after theme fix — RestartSwitch.hpp:28 | #EFF4F5 / #14171A | 16.22 | #18272D / #FAFCFC | 14.92 | 4.5 | PASS / PASS |
| Editor/restart accent LED after fix — RestartSwitch.hpp:19,24,44 | #50E1C4 / #14171A | 11.06 | #006F64 / #FAFCFC | 5.90 | 3 | PASS / PASS |
| Editor/restart focus LED after fix — RestartSwitch.hpp:19,24,44 | #FFC362 / #14171A | 11.34 | #905000 / #FAFCFC | 6.12 | 3 | PASS / PASS |
| Editor/restart danger LED after fix — RestartSwitch.hpp:19,24,44 | #FF746D / #14171A | 6.83 | #A52A37 / #FAFCFC | 6.83 | 3 | PASS / PASS |
| Restart LED white specular glint — RestartSwitch.hpp:25 | #FFE3E2 / #FF746D | 2.18 | #EDD4D7 / #A52A37 | 5.02 | N/A | N/A / N/A |
| EQ keyboard octave number — equalizer_panel.cpp:502,515 | #23282C / #D9DEE1 | 10.97 | #23282C / #D9DEE1 | 10.97 | 4.5 | PASS / PASS |
| External VST3 footer text — providers/vst3/host.cpp:489; editor_window.cpp:8 | #000000 / #D3D3D3 | 14.03 | #000000 / #D3D3D3 | 14.03 | 4.5 | PASS / PASS |
| Drum HIT text idle at face centre — drum_panel.cpp:121–127 | #EFF4F5 / #3A3D40 | 9.85 | #18272D / #BEC3C5 | 8.63 | 4.5 | PASS / PASS |
| Drum HIT text hover at face centre — drum_panel.cpp:121–127 | #EFF4F5 / #44474B | 8.42 | #18272D / #B4B9BB | 7.75 | 4.5 | PASS / PASS |
| Drum HIT text down at face centre — drum_panel.cpp:121–127 | #50E1C4 / #4E5255 | 4.85 | #006F64 / #AAAFB2 | 2.74 | 4.5 | PASS / FAIL |
| EQ active band 1 number — equalizer_panel.cpp:474; Theme.hpp:26 | #FFFFFF / #438EDE | 3.41 | #FFFFFF / #438EDE | 3.41 | 4.5 | FAIL / FAIL |
| EQ active band 2 number — equalizer_panel.cpp:474; Theme.hpp:26 | #FFFFFF / #1EB69E | 2.55 | #FFFFFF / #1EB69E | 2.55 | 4.5 | FAIL / FAIL |
| EQ active band 3 number — equalizer_panel.cpp:474; Theme.hpp:26 | #FFFFFF / #AB80DF | 3.05 | #FFFFFF / #AB80DF | 3.05 | 4.5 | FAIL / FAIL |
| EQ active band 4 number — equalizer_panel.cpp:474; Theme.hpp:26 | #FFFFFF / #E59A50 | 2.32 | #FFFFFF / #E59A50 | 2.32 | 4.5 | FAIL / FAIL |
| EQ active band 5 number — equalizer_panel.cpp:474; Theme.hpp:26 | #FFFFFF / #E16985 | 3.20 | #FFFFFF / #E16985 | 3.20 | 4.5 | FAIL / FAIL |
| EQ active band 6 number — equalizer_panel.cpp:474; Theme.hpp:26 | #FFFFFF / #6D92E1 | 3.07 | #FFFFFF / #6D92E1 | 3.07 | 4.5 | FAIL / FAIL |
| MIDI Clip 1 header idle — Arrangement.hpp:1762,1765,1775 | #EFF4F5 / #2B527C | 7.28 | #18272D / #9FC5ED | 8.55 | 4.5 | PASS / PASS |
| MIDI Clip 1 header hover — Arrangement.hpp:1762,1765,1775 | #EFF4F5 / #2E5885 | 6.64 | #18272D / #96C0EC | 8.08 | 4.5 | PASS / PASS |
| MIDI Clip 1 header selected — Arrangement.hpp:1762,1765,1775 | #EFF4F5 / #315F90 | 5.97 | #18272D / #8BB9EA | 7.48 | 4.5 | PASS / PASS |
| Audio Item 1 header idle — Arrangement.hpp:1643,1647,1663 | #EFF4F5 / #2C547F | 7.06 | #18272D / #9CC3EC | 8.36 | 4.5 | PASS / PASS |
| Missing Audio Item 1 header idle — Arrangement.hpp:1643,1647,1663 | #FF746D / #2C547F | 2.97 | #A52A37 / #9CC3EC | 3.83 | 4.5 | FAIL / FAIL |
| Audio Item 1 header selected — Arrangement.hpp:1643,1647,1663 | #EFF4F5 / #305E8E | 6.07 | #18272D / #8EBBEA | 7.64 | 4.5 | PASS / PASS |
| Missing Audio Item 1 header selected — Arrangement.hpp:1643,1647,1663 | #FF746D / #305E8E | 2.56 | #A52A37 / #8EBBEA | 3.50 | 4.5 | FAIL / FAIL |
| MIDI Clip 2 header idle — Arrangement.hpp:1762,1765,1775 | #EFF4F5 / #19665C | 6.11 | #18272D / #8CD9CD | 9.45 | 4.5 | PASS / PASS |
| MIDI Clip 2 header hover — Arrangement.hpp:1762,1765,1775 | #EFF4F5 / #196E62 | 5.49 | #18272D / #82D6C9 | 9.08 | 4.5 | PASS / PASS |
| MIDI Clip 2 header selected — Arrangement.hpp:1762,1765,1775 | #EFF4F5 / #1A776A | 4.87 | #18272D / #75D2C3 | 8.61 | 4.5 | PASS / PASS |
| Audio Item 2 header idle — Arrangement.hpp:1643,1647,1663 | #EFF4F5 / #19695E | 5.87 | #18272D / #89D8CB | 9.33 | 4.5 | PASS / PASS |
| Missing Audio Item 2 header idle — Arrangement.hpp:1643,1647,1663 | #FF746D / #19695E | 2.47 | #A52A37 / #89D8CB | 4.27 | 4.5 | FAIL / FAIL |
| Audio Item 2 header selected — Arrangement.hpp:1643,1647,1663 | #EFF4F5 / #1A7568 | 5.00 | #18272D / #78D3C4 | 8.72 | 4.5 | PASS / PASS |
| Missing Audio Item 2 header selected — Arrangement.hpp:1643,1647,1663 | #FF746D / #1A7568 | 2.10 | #A52A37 / #78D3C4 | 3.99 | 4.5 | FAIL / FAIL |
| MIDI Clip 3 header idle — Arrangement.hpp:1762,1765,1775 | #EFF4F5 / #5F4B7C | 6.80 | #18272D / #D3BEED | 9.04 | 4.5 | PASS / PASS |
| MIDI Clip 3 header hover — Arrangement.hpp:1762,1765,1775 | #EFF4F5 / #665185 | 6.14 | #18272D / #CFB9EC | 8.64 | 4.5 | PASS / PASS |
| MIDI Clip 3 header selected — Arrangement.hpp:1762,1765,1775 | #EFF4F5 / #6F5691 | 5.54 | #18272D / #CAB1EA | 8.04 | 4.5 | PASS / PASS |
| Audio Item 3 header idle — Arrangement.hpp:1643,1647,1663 | #EFF4F5 / #624D80 | 6.54 | #18272D / #D1BCED | 8.87 | 4.5 | PASS / PASS |
| Missing Audio Item 3 header idle — Arrangement.hpp:1643,1647,1663 | #FF746D / #624D80 | 2.76 | #A52A37 / #D1BCED | 4.06 | 4.5 | FAIL / FAIL |
| Audio Item 3 header selected — Arrangement.hpp:1643,1647,1663 | #EFF4F5 / #6E558E | 5.65 | #18272D / #CBB3EB | 8.18 | 4.5 | PASS / PASS |
| Missing Audio Item 3 header selected — Arrangement.hpp:1643,1647,1663 | #FF746D / #6E558E | 2.38 | #A52A37 / #CBB3EB | 3.75 | 4.5 | FAIL / FAIL |
| MIDI Clip 4 header idle — Arrangement.hpp:1762,1765,1775 | #EFF4F5 / #7C5835 | 5.73 | #18272D / #F0CBA6 | 10.09 | 4.5 | PASS / PASS |
| MIDI Clip 4 header hover — Arrangement.hpp:1762,1765,1775 | #EFF4F5 / #865F38 | 5.11 | #18272D / #EEC79E | 9.73 | 4.5 | PASS / PASS |
| MIDI Clip 4 header selected — Arrangement.hpp:1762,1765,1775 | #EFF4F5 / #93663B | 4.50 | #18272D / #EEC194 | 9.28 | 4.5 | PASS / PASS |
| Audio Item 4 header idle — Arrangement.hpp:1643,1647,1663 | #EFF4F5 / #805B36 | 5.46 | #18272D / #EFC9A3 | 9.92 | 4.5 | PASS / PASS |
| Missing Audio Item 4 header idle — Arrangement.hpp:1643,1647,1663 | #FF746D / #805B36 | 2.30 | #A52A37 / #EFC9A3 | 4.54 | 4.5 | FAIL / PASS |
| Audio Item 4 header selected — Arrangement.hpp:1643,1647,1663 | #EFF4F5 / #8F653A | 4.63 | #18272D / #EEC296 | 9.36 | 4.5 | PASS / PASS |
| Missing Audio Item 4 header selected — Arrangement.hpp:1643,1647,1663 | #FF746D / #8F653A | 1.95 | #A52A37 / #EEC296 | 4.28 | 4.5 | FAIL / FAIL |
| MIDI Clip 5 header idle — Arrangement.hpp:1762,1765,1775 | #EFF4F5 / #7A4050 | 7.07 | #18272D / #EEB3C1 | 8.67 | 4.5 | PASS / PASS |
| MIDI Clip 5 header hover — Arrangement.hpp:1762,1765,1775 | #EFF4F5 / #844354 | 6.50 | #18272D / #ECACBB | 8.18 | 4.5 | PASS / PASS |
| MIDI Clip 5 header selected — Arrangement.hpp:1762,1765,1775 | #EFF4F5 / #90495B | 5.75 | #18272D / #EBA3B4 | 7.63 | 4.5 | PASS / PASS |
| Audio Item 5 header idle — Arrangement.hpp:1643,1647,1663 | #EFF4F5 / #7E4151 | 6.85 | #18272D / #EDB0BF | 8.46 | 4.5 | PASS / PASS |
| Missing Audio Item 5 header idle — Arrangement.hpp:1643,1647,1663 | #FF746D / #7E4151 | 2.89 | #A52A37 / #EDB0BF | 3.87 | 4.5 | FAIL / FAIL |
| Audio Item 5 header selected — Arrangement.hpp:1643,1647,1663 | #EFF4F5 / #8D485A | 5.90 | #18272D / #EBA5B5 | 7.74 | 4.5 | PASS / PASS |
| Missing Audio Item 5 header selected — Arrangement.hpp:1643,1647,1663 | #FF746D / #8D485A | 2.49 | #A52A37 / #EBA5B5 | 3.54 | 4.5 | FAIL / FAIL |
| MIDI Clip 6 header idle — Arrangement.hpp:1762,1765,1775 | #EFF4F5 / #40547E | 6.79 | #18272D / #B3C7EF | 9.02 | 4.5 | PASS / PASS |
| MIDI Clip 6 header hover — Arrangement.hpp:1762,1765,1775 | #EFF4F5 / #455A87 | 6.18 | #18272D / #ADC2EE | 8.58 | 4.5 | PASS / PASS |
| MIDI Clip 6 header selected — Arrangement.hpp:1762,1765,1775 | #EFF4F5 / #4A6193 | 5.53 | #18272D / #A5BCEC | 8.05 | 4.5 | PASS / PASS |
| Audio Item 6 header idle — Arrangement.hpp:1643,1647,1663 | #EFF4F5 / #425781 | 6.50 | #18272D / #B1C5EE | 8.84 | 4.5 | PASS / PASS |
| Missing Audio Item 6 header idle — Arrangement.hpp:1643,1647,1663 | #FF746D / #425781 | 2.74 | #A52A37 / #B1C5EE | 4.05 | 4.5 | FAIL / FAIL |
| Audio Item 6 header selected — Arrangement.hpp:1643,1647,1663 | #EFF4F5 / #486090 | 5.65 | #18272D / #A7BDEC | 8.14 | 4.5 | PASS / PASS |
| Missing Audio Item 6 header selected — Arrangement.hpp:1643,1647,1663 | #FF746D / #486090 | 2.38 | #A52A37 / #A7BDEC | 3.73 | 4.5 | FAIL / FAIL |
| Piano Roll selected (v=1…127; white/black pitch rows; range, worst BG shown) — PianoRoll.hpp:765,775 | #FFFFFF / #4EDCBF | 1.71–4.30 | #FFFFFF / #70AEA8 | 2.53–5.74 | 4.5 | FAIL / FAIL |
| Piano Roll selected moving ghost (v=1…127; white/black pitch rows; range, worst BG shown) — PianoRoll.hpp:765,775 | #FFFFFF / #285550 | 8.38–12.54 | #FFFFFF / #D1E5E3 | 1.31–1.70 | 4.5 | PASS / FAIL |
| Piano Roll track 1 (v=1…127; white/black pitch rows; range, worst BG shown) — PianoRoll.hpp:765,775 | #FFFFFF / #428BD9 | 3.54–7.27 | #FFFFFF / #95BFEB | 1.92–3.29 | 4.5 | FAIL / FAIL |
| Piano Roll track 2 (v=1…127; white/black pitch rows; range, worst BG shown) — PianoRoll.hpp:765,775 | #FFFFFF / #1EB29B | 2.66–6.00 | #FFFFFF / #80D5C8 | 1.71–2.49 | 4.5 | FAIL / FAIL |
| Piano Roll track 3 (v=1…127; white/black pitch rows; range, worst BG shown) — PianoRoll.hpp:765,775 | #FFFFFF / #A77DDA | 3.19–6.77 | #FFFFFF / #CEB7EC | 1.81–2.96 | 4.5 | FAIL / FAIL |
| Piano Roll track 4 (v=1…127; white/black pitch rows; range, worst BG shown) — PianoRoll.hpp:765,775 | #FFFFFF / #DF974F | 2.42–5.61 | #FFFFFF / #EEC69D | 1.59–2.28 | 4.5 | FAIL / FAIL |
| Piano Roll track 5 (v=1…127; white/black pitch rows; range, worst BG shown) — PianoRoll.hpp:765,775 | #FFFFFF / #DB6782 | 3.35–7.11 | #FFFFFF / #ECABBA | 1.89–3.11 | 4.5 | FAIL / FAIL |
| Piano Roll track 6 (v=1…127; white/black pitch rows; range, worst BG shown) — PianoRoll.hpp:765,775 | #FFFFFF / #6B8FDC | 3.19–6.76 | #FFFFFF / #ACC1ED | 1.81–2.96 | 4.5 | FAIL / FAIL |

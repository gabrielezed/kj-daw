# Desktop audit · 17 December 2026

Windows x64 at integrated 66e72f275ca6f628cd2716549a686a475f75fb3f, clean application sources matching [e811f2a MSVC Release](../verification/windows-vst3-instruments.md). No owner images supplied with this brief. Matched both executable hashes in that record. Used only the verification build, SHA-256 5d8e10eb117707b988bc2e3201581373173129ce93f0bfb995fb72604e98c131. [Isolated entry](../../apps/desktop/main.cpp) loads the bundled example without opening an owner project.

```powershell
$dir = ".local/screenshots/wiki-" + [guid]::NewGuid()
Start-Process .local/build/closure-ms/kj-desktop_artefacts/Release/KJ.exe -ArgumentList "--capture",$dir -Wait -WindowStyle Hidden -PassThru
```

PASS offscreen capture, exit 0. Local run suffix ea104b94-ef31-4c73-bd81-47567cdcf87a. Reviewed these outputs. The two scaled images are synthetic renders at different logical sizes. NOT RUN native input, device or application regression suites, monitor transitions, assistive technology or listening. Owner review deferred.

| PNG stem | SHA-256 |
| --- | --- |
| empty-light-1280x800 | 14b2d08e992856528815b80cb483042af3a659121bc4bf54b41d38c652e183ad |
| workspace-light-1280x800 | c7ec5214cf5161df8766b3ce040576d133f7dd5738ead80d3cf53308e04b283f |
| workspace-dark-1920x1080 | dce308bce49bd8347b3042228f4d7ae6acc86c9ed69b0f86af909128c8814bdf |
| note-inspector-150pct | a3b68ba3807c91a940f33c57299b89c3debc9e4df74de66806f37298f5ed4469 |
| compact-dark-200pct | 69e7a54dc4976f52d1916539e7ac5043621449cdf708f324cbfda5c1b2b8a524 |

## Observed versus proposed

| Observation | Risk or inference | [Design response](../design/layouts.md) |
| --- | --- | --- |
| Empty light view uses roughly y438–774 for an untargeted Piano Roll. Two instructions compete. | The prompt to add a track is far from its action. | Collapse untargeted detail until explicitly opened. Put Add MIDI Track beside its instruction and retain the user's split once edited. |
| Six-track Evening Study fits six standard rows at 1280. In dark 1920 the short clip fills a small fraction of note width. At simulated 200% (960 × 640 logical) only two full arrangement rows plus part of a third remain. | A fixed split hides the musical overview in compact work. Blue clip borders, active pane and playhead compete. | Give each timeline independent fit and a named local scope. Retain one selection outline, cursor cap and focus ring. |
| [Workspace](../../modules/ui/workspace/Workspace.cpp) places fixed transport fields, then Audio at the far edge. Initial 108 and effective 120 coexist in the capture. The smallest labels and elapsed time recede beside menu text. | It is easy to edit the wrong tempo concept. Extra width becomes blank space. | Group clocks with effective tempo. Label the initial edit in its own disclosure. Use spare width for context and worker state. |
| [Arrangement](../../modules/ui/arrangement/Arrangement.hpp) and [Piano Roll](../../modules/ui/piano_roll/PianoRoll.hpp) use painted lanes. The [inspector](../../modules/ui/inspector/Inspector.hpp) obscures both at 150% (1280 × 800 logical). | Precise edits can hide their target. Dense chord navigation and accessible item discovery require testing. | Prefer an edge inspector with reveal-target scrolling and a focus return anchor. Keep velocity and selected pitch aligned. |
| [Pattern list](../../modules/ui/patterns/PatternLibrary.hpp), [asset search](../../modules/ui/workspace/AssetLibrary.hpp) and [instrument picker](../../modules/ui/inspector/InstrumentEditor.hpp) separate discovery. [Rack](../../modules/ui/patterns/ChannelRack.hpp) reserves 197 px headers and 32 px cells. | Two browsers plus editor compete for space. A source, placement and destination can look like one selection. | Single tabbed rail with independent filters. Show placement → source → destination and separate local admission from assignment. |
| [Mixer](../../modules/ui/workspace/Mixer.hpp) reserves 145 px per strip including pinned master, 205 px height in Workspace. Rack and export also subtract height. | At most seven complete tracks plus master at 1280 before other insets. Appending insert rows would crush the fader. | Taller resizable mixer, narrower strips, selected chain at side. Fold inactive detail before reducing hit sizes. |
| [Theme](../../modules/ui/theme/Theme.hpp) uses six cycling track colors, fitted type and amber focus. Actual light backdrop #E5EAF0 and dark #171B22 differ from [study](../design/workspace.md). Mixer L/R labels use size 10, browser rows and editor controls vary from 24 to 28. | Repeated colors cannot identify ownership. Small labels and selected text require independent checks per theme. | Role tokens, visible group names, stable units and minimum targets. Test actual focus and announced values in both themes. |

Only the empty, demo and inspector observations above are visual evidence. Rack, browser, mixer and picker findings come from source. Large multitrack behavior is a design exercise. The [interaction map](../design/interaction-model.md) remains the starting point for regression.

## Coordination pressure

Workspace.cpp (1,600 lines) combines dialogs, selection refresh, live dispatch, export progress, layout and device checkpoint coordination. [Transport.hpp](../../modules/ui/transport/Transport.hpp) (786 lines) combines endpoint callbacks, preview delivery, preparation, revision acknowledgement and retirement. Their shared checkpoint path couples a UI refresh to a potentially audible replacement. Line counts indicate review scope only.

For routing, extract a selected-channel presenter keyed by stable IDs and a pure pane sizing function when first needed. Keep Session publication singular. Later separate export progress presentation and editor checkpoint coordination from window layout. Split plan preparation and retirement from callback consumption only behind existing generation, owner and hazard tests. Never let a dock own an audio lease. Preserve the [lifecycle](../engineering/processor-lifecycle.md) through editor close, device change and cancellation.

## 18 December · UX-001

[Matched comparison](../verification/windows-workspace.md) replaces the fixed mixer and empty detail allocation. The initial candidate showed truncated bank edges and invalid arrow glyphs on Windows. The reviewed revision fits whole strips at the bank origin and uses explicit OUT labels.

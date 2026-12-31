from pathlib import Path
import re,math,json,csv
source=Path('modules/ui/theme/Theme.hpp').read_text();names='backdrop panel well alternate line grid ink muted accent focus danger meter'.split();values=re.findall(r'rgb\(0x([0-9a-f]{6})\)',source)[:24]
P={t:dict(zip(names,values[i*12:(i+1)*12])) for i,t in enumerate(['dark','light'])}
proposals={'dark':{'line':'6a7074'},'light':{'line':'6f787c','accent':'00685d','focus':'894c00','meter':'00593a'}}
def rgb(h):return tuple(int(h[i:i+2],16) for i in [0,2,4])
def hx(c):return '#'+''.join(f'{max(0,min(255,round(v))):02X}' for v in c)
def blend(f,b,a):
 a=math.floor(a*255+.5)/255
 return tuple(round(x*a+y*(1-a)) for x,y in zip(f,b))
def brighter(c,a):return tuple(int(255-(255-v)/(1+a)) for v in c)
def darker(c,a):return tuple(int(v/(1+a)) for v in c)
def lum(c):
 s=[v/255 for v in c];s=[v/12.92 if v<=.04045 else ((v+.055)/1.055)**2.4 for v in s];return sum(x*w for x,w in zip(s,[.2126,.7152,.0722]))
def ratio(f,b):a,z=sorted([lum(f),lum(b)]);return (z+.05)/(a+.05)
def resolve(e,p):
 if isinstance(e,str):return rgb(p.get(e,e.lstrip('#')))
 op,*v=e
 if op=='mix':return blend(resolve(v[0],p),resolve(v[2],p),v[1])
 if op=='bright':return brighter(resolve(v[0],p),v[1])
 if op=='dark':return darker(resolve(v[0],p),v[1])
 raise ValueError(e)
def mix(f,a,b):return ('mix',f,a,b)
def bright(f,a):return ('bright',f,a)
def dark(f,a):return ('dark',f,a)
rows=[]
def add(label,fg,bg,target,where,kind='normal'):
 rows.append(dict(label=label,fg=fg,bg=bg,target=target,where=where,kind=kind))
# Backgrounds below are taken from the cited paint methods, not a Cartesian product of tokens.
add('Primary labels','ink','backdrop',4.5,'Workspace.cpp:660,735,870; Theme.hpp:62')
add('Panel text','ink','panel',4.5,'SettingsPanel.hpp:453; LibraryPanel.hpp:120')
add('Recessed field/plot text','ink','well',4.5,'Theme.hpp:57; SourceMarkers.hpp:93')
add('Parameter captions','ink','alternate',4.5,'DeviceControl.hpp:18; DeviceControl.hpp:228')
add('Secondary panel labels','muted','panel',4.5,'LibraryPanel.hpp:121')
add('Secondary field/plot labels','muted','well',4.5,'KeysLamp.hpp:54; equalizer_panel.cpp:518')
add('Render summary secondary labels','muted','backdrop',4.5,'RenderPanel.hpp:601; AudioRenderPanel.hpp:249')
add('Position and instrument-mode note names','accent','well',4.5,'Workspace.cpp:666; KeysLamp.hpp:57')
add('Library analysis progress text','accent','panel',4.5,'LibraryPanel.hpp:126')
add('Render summary values','accent','backdrop',4.5,'RenderPanel.hpp:590,602; AudioRenderPanel.hpp:241,250')
add('Render attention message','focus','backdrop',4.5,'RenderPanel.hpp:612; AudioRenderPanel.hpp:256')
add('Render error message','danger','backdrop',4.5,'RenderPanel.hpp:612; AudioRenderPanel.hpp:256')
add('Drum pitch / Multiband gain-reduction text','focus','well',4.5,'drum_panel.cpp:38,86; BandDisplay.hpp:291')
add('Multiband positive gain text','accent','well',4.5,'BandDisplay.hpp:291')
add('Selected menu text / on button text','well','accent',4.5,'Theme.hpp:50,73')
add('Mute on button text','well','danger',4.5,'Theme.hpp:93; Theme.hpp:50')
add('Solo/Bypass on button text','well','focus',4.5,'Theme.hpp:94; Theme.hpp:50')
add('Ordinary idle button text','ink','grid',4.5,'Theme.hpp:47,49')
add('PanelFrame title text','ink',mix('ink',.07,'panel'),4.5,'PanelFrame.hpp:81,87')
add('LampButton enabled caption','ink',mix('ink',.08,'panel'),4.5,'LampButton.hpp:17,30')
add('LampButton disabled caption',mix('muted',.5,mix('ink',.08,'panel')),mix('ink',.08,'panel'),4.5,'LampButton.hpp:30','disabled')
add('InsertRow disabled text',mix('ink',.5,mix('grid',.42,'panel')),mix('grid',.42,'panel'),4.5,'InsertRow.hpp:116; Theme.hpp:95','disabled')
add('InsertRow stale preset tag text',mix('ink',.6,'grid'),'grid',4.5,'InsertRow.hpp:127')
add('Library uncertain tag text',mix('muted',.6,'panel'),'panel',4.5,'LibraryPanel.hpp:289')
add('Source phrase name on 28% amber band','ink',mix('focus',.28,'well'),4.5,'SourceMarkers.hpp:150,152')
add('Source phrase name on 45% amber band','ink',mix('focus',.45,'well'),4.5,'SourceMarkers.hpp:150,152')
add('LevelHistory scale text, quiet background',mix('ink',.75,'well'),'well',4.5,'level_screens.hpp:89')
add('LevelHistory scale text, overlapping fills',mix('ink',.75,mix('focus',.22,mix('muted',.3,'well'))),mix('focus',.22,mix('muted',.3,'well')),4.5,'level_screens.hpp:76,80,89')
add('Focused Send Changes secondary row text','muted',mix('focus',.2,'panel'),4.5,'SendChangesPanel.hpp:378,393')
add('Close-button X, idle','ink',mix('ink',.08,'panel'),3,'CloseButton.hpp:19,24')
add('Close-button X, hover','ink',mix('danger',.35,'panel'),3,'CloseButton.hpp:19,24')
add('Field/plot border against panel','line','panel',3,'Theme.hpp:54; TagButton.hpp:61; PanelFrame.hpp:76')
add('Field/plot border against well','line','well',3,'SourceMarkers.hpp:93,96; level_screens.hpp:20')
add('Lamp/control border against alternate','line','alternate',3,'DeviceControl.hpp:18; LampButton.hpp:19')
add('Readout border against backdrop','line','backdrop',3,'FolderList.hpp:219,222; AudioRenderPanel.hpp:241')
add('Focus ring against panel','focus','panel',3,'SettingsPanel.hpp:464')
add('Focus ring against well','focus','well',3,'Theme.hpp:60; SourceMarkers.hpp:158')
add('Focus ring against alternate','focus','alternate',3,'DeviceControl.hpp:74')
add('Callout / PanelFrame outer edge','muted','panel',3,'Theme.hpp:243; PanelFrame.hpp:94')
add('Idle ordinary button fill boundary','grid','panel',3,'Theme.hpp:47,95,98 (no idle outline)')
add('Signal/activity indicator on MIDI panel','meter','alternate',3,'MidiSettings.hpp:101; SettingsPanel.hpp:73; DeviceControl.hpp:18')
add('Inactive MIDI indicator',mix('muted',.35,'alternate'),'alternate',0,'MidiSettings.hpp:101','inactive')
add('CPU active normal LED','meter','well',3,'LoadReadout.hpp:55')
add('CPU warning LED','focus','well',3,'LoadReadout.hpp:17,55')
add('CPU overload LED','danger','well',3,'LoadReadout.hpp:17,55')
for role in ['meter','focus','danger']:
 add('CPU unlit '+role+' LED',mix(role,.16,'well'),'well',0,'LoadReadout.hpp:55','inactive')
add('Input signal lamp near threshold',mix('meter',.453,'alternate'),'alternate',3,'AudioSettings.hpp:182')
add('Output/accent plot trace','accent','well',3,'level_screens.hpp:78; WaveEditor.hpp:54')
add('Reduction/focus plot trace','focus','well',3,'level_screens.hpp:82')
add('Input history fill without an outline',mix('muted',.3,'well'),'well',3,'level_screens.hpp:76')
add('Multiband spectrum trace',mix('meter',.6,'well'),'well',3,'BandDisplay.hpp:248')
add('Multiband unselected band boundary',mix('muted',.5,'well'),'well',3,'BandDisplay.hpp:278')
add('Multiband selected band boundary',mix('ink',.6,'well'),'well',3,'BandDisplay.hpp:278')
add('Envelope current-level line',mix('focus',.8,'well'),'well',3,'EnvelopeScreen.hpp:66')
add('LampButton active accent core',bright('accent',.3),mix('accent',.3,mix('ink',.08,'panel')),3,'LampButton.hpp:24,27')
add('LampButton inactive core','backdrop',mix('ink',.08,'panel'),0,'LampButton.hpp:27','inactive')
add('LED glow only',mix('accent',.3,mix('ink',.08,'panel')),mix('ink',.08,'panel'),0,'LampButton.hpp:24','decoration')
# Pointer tip reaches 0.6r within the 1.3r face; evaluate actual possible vertical tip positions.
for name,t in [('upper tip',(.65-.6)/1.3),('lower tip',(.65+.6)/1.3)]:
 add('Rotary knob pointer '+name,'ink',mix(mix('ink',.06,'panel'),t,mix('ink',.22,'panel')),3,'Theme.hpp:166–175')
# Play triangle extends +/-9px within a 35px face; +/-8px is inside its painted area, unlike face endpoints.
for name,t in [('upper interior',(17.5-8)/35),('lower interior',(17.5+8)/35)]:
 add('Transport Play icon, idle '+name,'meter',mix(dark(mix('ink',.1,'panel'),.18),t,bright(mix('ink',.1,'panel'),.14)),3,'Theme.hpp:83–86,109–113')
add('Sample waveform',mix('ink',.82,'well'),'well',3,'SourceMarkers.hpp:123')
add('Grid line (not sole control edge)','grid','well',0,'TimeGrid.hpp:14; drum_panel.cpp:46','decoration')
add('Restart/editor label after theme fix','ink','well',4.5,'RestartSwitch.hpp:28')
for role in ['accent','focus','danger']:
 add('Editor/restart '+role+' LED after fix',role,'well',3,'RestartSwitch.hpp:19,24,44')
add('Restart LED white specular glint',mix('ffffff',.8,'danger'),'danger',0,'RestartSwitch.hpp:25','decoration')
add('EQ keyboard octave number','23282c','d9dee1',4.5,'equalizer_panel.cpp:502,515')
add('External VST3 footer text','000000','d3d3d3',4.5,'providers/vst3/host.cpp:489; editor_window.cpp:8')
for state,amount in [('idle',.10),('hover',.16),('down',.22)]:
 face=mix('ink',amount,'panel')
 add('Drum HIT text '+state+' at face centre','accent' if state=='down' else 'ink',mix(dark(face,.25),.5,bright(face,.12)),4.5,'drum_panel.cpp:121–127')
# Data identity colors and opacity-dependent note text are real paint paths, not theme-token pair guesses.
shades=['438ede','1eb69e','ab80df','e59a50','e16985','6d92e1']
for n,h in enumerate(shades,1):add(f'EQ active band {n} number','ffffff',h,4.5,'equalizer_panel.cpp:474; Theme.hpp:26')
for n,h in enumerate(shades,1):
 for state,a in [('idle',.24),('hover',.31),('selected',.40)]:
  add(f'MIDI Clip {n} header {state}','ink',mix(h,.34,mix(h,a,'well')),4.5,'Arrangement.hpp:1762,1765,1775')
 for state,a in [('idle',.22),('selected',.34)]:
  bg=mix(h,.38,mix(h,a,'well'))
  add(f'Audio Item {n} header {state}','ink',bg,4.5,'Arrangement.hpp:1643,1647,1663')
  add(f'Missing Audio Item {n} header {state}','danger',bg,4.5,'Arrangement.hpp:1643,1647,1663')
# Enumerate supported velocity and pitch-background states. Show the full range and worst case in Markdown.
notes=[]
for selection in ['selected']+[f'track {i+1}' for i in range(6)]:
 for dragging in ([False,True] if selection=='selected' else [False]):
  entries=[]
  for v in range(1,128):
   for surface in ['well','alternate']:
    a=(.55+v/300)*(.3 if dragging else 1)
    fill='accent' if selection=='selected' else shades[int(selection.split()[1])-1]
    entries.append((f'v={v}, {surface}',mix(fill,a,surface)))
  notes.append(dict(label=f'Piano Roll {selection}'+(' moving ghost' if dragging else ''),entries=entries,where='PianoRoll.hpp:765,775',target=4.5))
allcsv=[]; md=[]
def out(row,pal,theme):
 f=resolve(row['fg'],pal);b=resolve(row['bg'],pal);r=ratio(f,b);target=row['target'];status=('PASS' if r>=target else 'FAIL') if target else 'N/A'
 if row.get('kind')=='disabled' and status=='FAIL':status='REVIEW (disabled)'
 allcsv.append([row['label'],theme,hx(f),hx(b),f'{r:.6f}',target,status,row['where']])
 return hx(f)+' / '+hx(b),f'{r:.2f}',status
for row in rows:
 d=out(row,P['dark'],'dark');l=out(row,P['light'],'light');target=str(row['target']) if row['target'] else 'N/A'
 md.append(f"| {row['label']} — {row['where']} | {d[0]} | {d[1]} | {l[0]} | {l[1]} | {target} | {d[2]} / {l[2]} |")
for note in notes:
 shown=[]
 for theme,pal in P.items():
  cases=[]
  for state,bg in note['entries']:
   f=rgb('ffffff');b=resolve(bg,pal);r=ratio(f,b);cases.append((r,b,state));allcsv.append([note['label']+' '+state,theme,hx(f),hx(b),f'{r:.6f}',4.5,'PASS' if r>=4.5 else 'FAIL',note['where']])
  low,b,state=min(cases,key=lambda x:x[0]);high=max(x[0] for x in cases);shown.append((hx(rgb('ffffff'))+' / '+hx(b),f'{low:.2f}–{high:.2f}','PASS' if low>=4.5 else 'FAIL',state))
 d,l=shown;md.append(f"| {note['label']} (v=1…127; white/black pitch rows; range, worst BG shown) — {note['where']} | {d[0]} | {d[1]} | {l[0]} | {l[1]} | 4.5 | {d[2]} / {l[2]} |")
Path('.local/reports/colors/pairs.md').write_text('| Actual pair / location and source | Dark FG / composited BG | Ratio | Light FG / composited BG | Ratio | Target | Dark / light result |\n| --- | --- | --- | --- | --- | --- | --- |\n'+'\n'.join(md)+'\n')
with Path('.local/reports/colors/pairs.csv').open('w',newline='') as f:
 w=csv.writer(f,lineterminator="\n");w.writerow(['pair/state','theme','foreground','composited background','ratio','target','result','source']);w.writerows(allcsv)
Path('.local/reports/colors/palette.json').write_text(json.dumps({'current':P,'proposal_changes_only':proposals},indent=2))
print('Calculated source pairs, state ranges and enumerated CSV.')
print('\n'.join(x for x in md if 'FAIL' in x or 'REVIEW' in x))

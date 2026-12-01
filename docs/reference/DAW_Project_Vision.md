# Agent-Native DAW — Project Vision

**Dossier fondativo per la redazione della specifica tecnica**  
Versione 0.1 · 30 novembre 2026 · Nome del prodotto da definire

## 0. Finalità e criteri di lettura

Questo documento consolida la discussione progettuale tra l'ideatore e ChatGPT. È destinato a un coding agent (in particolare Codex) affinché ne ricavi una specifica tecnica organica del prodotto finale. Non costituisce ancora una specifica formale implementabile, né una roadmap, né un piano MVP.

La Parte I contiene integralmente i tre messaggi originali dell'ideatore che esprimono la project vision, in ordine cronologico, senza correzioni linguistiche, censura o riformulazioni. La Parte II riorganizza la discussione per dominio. Le indicazioni esplicite dell'ideatore prevalgono sulle proposte formulate dall'assistente; in particolare, il chiarimento finale sulla centralità del musicista prevale sulla precedente analogia con un IDE. Le soluzioni tecniche non approvate espressamente sono ipotesi o proposte da formalizzare, non decisioni già ratificate.

# Parte I — Fonte primaria: messaggi dell'ideatore

## V1 — Intuizione iniziale: DAW, MCP e multicore

> nella mia mente si sta delineando un software  pian piano per fare musica sfruttando l'ia. non uno stupido software come suno, che per quanto potente è generazione audio diretta. io vorrei una "semplice" daw con un server MCP ben integrato ovunque che mi permetta di fare richieste a un agente tipo: ok generami una sequenza ritmica di batteria, ora diversificala, aggiusta la dinamica agli accenti etc. ok fai un pre mix dei livelli. ok prova delle varianti di arpeggio usando le stesse note. etc. non sembra per niente impossibile sfruttando la potenza dei coding agent di oggi. suppongo una roba del genere debba essere scritta in c++. mi piacerebbe anche integrare una roba che daw storiche ancora non fanno o fanno a fatica: la gestione dei plugin vst in multithreading e distribuito in vari core. che ne pensi? mi dai qualche hints e mi aiuti a riorganizzare le idee?

## V2 — Programmabilità generale e visione finale senza compromessi

> Penso che alla fine bisogna delineare proprio un vero linguaggio di scripting, oltre che vabbè un API estensiva gigantesca per qualunque funzione, qualunque parametro. Perché ciò che vogliamo non è, come hai detto tu, una semplice possibilità di fare dei pattern, delle variazioni su dei pattern. Io voglio dare al modello capacità di dire, ok esistono questi comandi, io posso gestire tutto tramite questi comandi, questo linguaggio di scripting. Cioè il server MCP e posso io modello con la mia capacità di ragionamento dire, ok voglio fare un pattern che segua, che ne so, gli stilemi della trap. Quindi un pattern di batteria. Me lo immagino, faccio così eccetera. Poi faccio delle variazioni, delle rimodulazioni eccetera. Quindi non un semplice comando prescriptato che genera un pattern di batteria. Quello è completamente inutile, ma stupidaggine. Quello che sto dicendo io è molto più complesso, sì però si può fare. Ci vuole tempo, siamo d'accordo, però assolutamente con i coding agent moderni si può fare. E lo voglio fare così. Quindi io voglio iniziare a delineare una specifica tecnica di questo software concreta, reale, senza compromessi. La specifica deve essere la visione finale. Poi le difficoltà implementative si vedono in un altro momento. Adesso non ragioniamo in base a quelle. Non ci interessano. La cosa più bella che hai detto però tra l'altro è il flusso stile Git. Non dobbiamo costringere un ingegnere audio, un producer a imparare Git. Avremo la nostra variante, semplice, intuitiva, graficamente intuitiva appunto eccetera. Mi riordini un po' queste idee

## V3 — Chiarimento decisivo: il prodotto è per musicisti

> Allora, la mia visione di prodotto è che tutta sta roba deve essere sì, tutta sta roba di script deve essere sì ben organizzata e definita, di modo che gli agenti lavorino così su due piedi, effortless, a quelle cose. Però la do di AW non deve diventare un mostro, un qualcosa per chi non conosce niente di programmazione. Il target sono i musicisti, non musicisti e programmatori via di mezzo, musicisti. Le persone che usano FL Studio, le persone che usano Ableton Live devono poter aprire questo cazzo di programma e fare musica anche senza usare l'agente, senza scrivere una linea di codice. E se vogliono c'è lì la possibilità di integrare un agente o di dire a Codex che cazzo ne so, ho aperto programma X, ancora non so il nome che gli voglio dare. Ho aperto programma X, fammi un pattern di batteria sulla roba che sto facendo. Codex, Cursor, quello che cazzo è. Si connettono al server MCP, guardano un po' le API, possono scrivere codice e lo fanno. Ma questa roba deve accadere under the hood. L'utente finale non se ne deve preoccupare. Partiamo dal presupposto che sia stupido, che non ha mai visto un computer, che li ha solo usati per fare dei beats. Lui è un trap boy. Si fa le canne con gli amici, va in studio e fa i beat. Non ci interessa. Non deve essere esperto

# Parte II — Visione consolidata del prodotto

## 1. Identità e filosofia

Il prodotto è una Digital Audio Workstation professionale, autonoma, moderna e performante, destinata ai musicisti, ai beatmaker, ai producer, ai compositori e agli ingegneri audio. Deve essere utilizzabile pienamente attraverso l'interfaccia grafica anche senza AI e senza scrivere codice. L'infrastruttura interna, invece, è interamente programmabile e progettata per consentire ad agenti esterni o integrati di operare con la stessa profondità con cui un essere umano opera sul progetto musicale.

**Musician-first nell'esperienza; agent-native nell'architettura. Semplicità in superficie, programmabilità assoluta in profondità.**

Il modello non deve essere relegato al ruolo di selettore di preset o di orchestratore di pochi generatori musicali. Deve poter concepire strategie originali, implementarle mediante codice, applicarle al progetto e osservarne gli effetti. Il risultato rimane costituito da oggetti musicali editabili: note, clip, eventi, audio, automazioni, routing, strumenti ed effetti. Il produttore conserva il controllo delle scelte artistiche.

Non è richiesto un modello di generazione musicale proprietario. L'idea è sfruttare la capacità di ragionamento e programmazione dei modelli esistenti, con libertà di scelta del provider. Non si esclude l'uso di modelli audio specializzati, ma non è la generazione end-to-end del brano a definire il prodotto.

### 1.1 Requisiti espliciti derivati dai messaggi originali

- VISION-01 — DAW completa per musicisti, non per un pubblico ibrido di musicisti-programmatori. [V3]
- VISION-02 — Produzione manuale possibile senza agente, codice o competenze informatiche avanzate. [V3]
- VISION-03 — API estensiva per ogni funzione e parametro accessibile del sistema. [V2]
- VISION-04 — Linguaggio di scripting reale, capace di esprimere algoritmi musicali autonomi; nessuna dipendenza da generatori stilistici preconfezionati. [V2]
- VISION-05 — Server MCP integrato profondamente; agenti generici capaci di scoprire API, scrivere codice e operare sul progetto corrente. [V1, V3]
- VISION-06 — Scripting e infrastruttura agentica invisibili nel flusso di lavoro ordinario; onboarding dell'agente a basso attrito. [V3]
- VISION-07 — Editing iterativo di ritmo, accenti, dinamica, arpeggi e premix, preservando gli elementi che l'utente vuole mantenere. [V1, V2]
- VISION-08 — Versionamento ispirato a Git ma accessibile graficamente senza conoscere Git. [V2]
- VISION-09 — Motore audio con sfruttamento avanzato di più core per l'elaborazione dei plugin. C++ è un'ipotesi forte, non una scelta vincolante già deliberata. [V1]
- VISION-10 — La specifica descrive la visione finale senza riduzioni dettate da costi, tempi o difficoltà implementative; roadmap e fasi di sviluppo sono separate. [V2]

### 1.2 Anti-goals

- Non un generatore text-to-song in stile Suno, né un sistema che sostituisce l'intero processo produttivo.
- Non una collezione di funzioni come `generate_trap_pattern()` imposte quale meccanismo creativo fondamentale.
- Non una DAW tradizionale con un chatbot superficiale che simula click o interpreta screenshot come unico canale operativo.
- Non un IDE di programmazione musicale, né un ambiente di live coding obbligatorio. Un editor di script avanzato può esistere senza definire l'esperienza ordinaria.
- Non un prodotto che richiede AI, un particolare provider, Git, terminale, JSON o configurazioni tecniche per fare musica.
- Non una riduzione della qualità della DAW, del workflow o delle prestazioni per favorire l'AI.

## 2. Esperienza del produttore (UX)

Il riferimento è l'utente di FL Studio o Ableton Live che conosce il processo di produzione musicale ma non necessariamente la programmazione o l'informatica. Il software deve essere immediatamente riconoscibile e utile anche a chi non intende mai collegare un agente. La facilità d'uso non implica impoverimento delle funzioni professionali.

La superficie visibile comprende arrangement e timeline, pattern e step sequencer, piano roll, clip MIDI e audio, mixer, browser di sample/preset/plugin, strumenti ed effetti, registrazione, editing audio, automazioni, modulazioni, routing, esportazione, gestione delle varianti e cronologia. Questi elementi sono stati discussi come perimetro funzionale; il loro comportamento dettagliato resta da specificare.

L'AI può apparire in un pannello opzionale e richiudibile. L'utente esprime un'intenzione musicale in linguaggio naturale; vede oggetti musicali, modifiche, anteprime ascoltabili, varianti e controlli familiari. Non deve leggere lo script, apprendere la sintassi, gestire le chiamate MCP o comprendere il grafo computazionale. L'accesso avanzato a codice e diagnostica può essere separato dalla UX ordinaria.

L'agente esterno rappresenta un secondo ingresso equivalente: l'utente può chiedere a Codex, Cursor, Claude Code o altro client compatibile di operare sulla DAW aperta. Una connessione autorizzata e una procedura di collegamento semplice sono necessarie; la specifica deve definire discovery, associazione alla sessione e gestione di più progetti aperti. Non si presume che qualunque client possa collegarsi senza una configurazione compatibile.

## 3. Architettura di sistema proposta

La DAW è un sistema programmabile dotato di una GUI, non una GUI alla quale viene aggiunta un'API incompleta. La GUI e l'agente condividono la stessa semantica dei comandi e lo stesso modello canonico del progetto. Le interazioni grafiche possono avere percorsi ottimizzati senza divergere dal contratto funzionale dell'API.

```text
Producer --> GUI --------------------+
                                    |
Agente interno / esterno --> MCP     |
                             |      |
                      Script Runtime |
                             |      |
                             v      v
                     Universal DAW API
                             |
                Command / Query / Transaction
                             |
                    Project Object Model
                       |           |
               Version Engine    Asset Store
                             |
                  Runtime Graph / State Bridge
                             |
                  Real-Time Audio Engine
                             |
                DSP / VST3 / CLAP / AU / I/O

Rendering e analisi audio --> osservazione dell'agente
```

Il progetto persistente è distinto dallo stato operativo dell'engine, dalle selezioni UI e dalla telemetria transitoria. La fonte canonica dei dati editabili è il Project Object Model; il motore riceve stati e comandi preparati e validati. Una modalità headless, utile a test, automazione e rendering, è una proposta naturale di questa architettura.

### 3.1 Project Object Model

Il modello deve rappresentare almeno progetto, tempo map, indicazioni metriche, timeline, marker, regioni, tracce, gruppi, clip, pattern, note, eventi MIDI/CC/MPE, asset audio, strumenti, plugin, parametri, preset, automazioni, modulazioni, bus, send, return, sidechain, grafo di routing, script, revisioni e metadati artistici. Trasporto, selezione, workspace e telemetria sono interrogabili, ma occorre definire quali stati siano persistenti e versionabili.

Ogni entità significativa deve avere un ID stabile, indipendente dalla posizione in una lista o sullo schermo. L'API deve supportare riferimenti coerenti, query filtrate e relazioni esplicite. È proposta una rappresentazione musicale temporale esatta (ad esempio razionale) con tipi distinti per battute, beat, campioni, secondi e offset; conversioni governate da tempo map e metrica. Microtonalità e precisione temporale sono capacità da formalizzare.

### 3.2 Universal DAW API

Full API Coverage: ogni operazione nativa significativa sul progetto disponibile nella GUI deve avere un equivalente programmatico. L'API espone lettura, ricerca, introspezione, creazione, modifica, cancellazione e composizione delle operazioni. Deve essere tipizzata o dotata di schemi rigorosi, versionata, documentata e utilizzabile per modifiche in batch.

Namespace indicativi: `project`, `transport`, `timeline`, `tracks`, `clips`, `midi`, `audio`, `plugins`, `parameters`, `automation`, `modulation`, `mixer`, `routing`, `analysis`, `render`, `history`, `scripts`, `assets`, `engine`, `ui`, `agents`.

Esempi di query: `project.describe()`, `project.tracks.list()`, `track.plugins.list()`, `plugin.parameters.describe()`, `project.routing.get_graph()`, `api.describe("automation")`, `api.search("sidechain")`. Le firme sono illustrative, non API già implementate.

Per i plugin occorrono discovery e introspezione dinamica di parametri, unità, range, valori discreti, default, automabilità, modulazione, preset, stato e latenze ove esposti. Il controllo completo riguarda le funzionalità della DAW e le interfacce accessibili del plugin: l'host non può garantire accesso a strutture proprietarie non esposte. Adapter specifici possono ampliare la copertura.

Le modifiche complesse devono poter essere atomiche, validate e annullate. Un'operazione fallita non deve lasciare il progetto parzialmente mutato. Undo/redo, batch, eventi di cambiamento, gestione degli errori, revisioni di base e conflitti sono parti del contratto da definire. Le operazioni con effetti esterni irreversibili (ad esempio esportazioni) richiedono semantiche distinte dalle transazioni puramente progettuali.

## 4. Linguaggio di scripting: strumento dell'agente, non obbligo del musicista

Il linguaggio (nome provvisorio MusicScript) deve essere un vero ambiente computazionale, non un elenco di macro. L'agente può elaborare un algoritmo in funzione del contesto, scriverlo, eseguirlo e modificarlo. Non è stato deciso se creare una grammatica originale o utilizzare un linguaggio general purpose esistente con librerie e tipi musicali. La generalità è un requisito; la creazione di un nuovo linguaggio da zero non lo è ancora.

### 4.1 Capacità e astrazioni

- Variabili, tipi, strutture dati, funzioni, condizioni, cicli, ricorsione, collezioni, iteratori e funzioni di ordine superiore.
- Matematica, statistica, random controllabile mediante seed, moduli, import, estensioni, error handling, debugging e test.
- Esecuzione asincrona e parallela fuori dal dominio audio real-time, con cancellazione e limiti di risorse.
- Tipi e unità musicali: Note, Pitch, Interval, Chord, Scale, Beat, Duration, TimeSignature, Pattern, Clip, Track, AudioBuffer, Plugin, Parameter, AutomationCurve, SignalGraph, Project e Revision; Hertz, Decibels, Milliseconds, Samples.
- Accesso diretto e componibile all'API universale, alla teoria musicale, alle primitive DSP, al rendering e alle revisioni.

L'agente decide come usare tali strumenti. Può scegliere regole musicali, distribuzioni probabilistiche, catene di Markov, ritmi euclidei, algoritmi genetici, ottimizzazione numerica o qualsiasi altro procedimento. Le librerie di supporto possono esistere, ma non sostituiscono la capacità di scrivere algoritmi originali. La DAW non deve codificare preventivamente tutti gli stili musicali.

### 4.2 Esempio illustrativo: pattern trap

Richiesta: «Creami otto battute di batteria trap a 145 BPM, con hi-hat articolati, variazioni dinamiche e roll in terzine verso la fine».

Il modello analizza metrica, melodia e basso, immagina un ritmo, sceglie eventi, accenti e variazioni, poi scrive uno script. Il seguente pseudocodice sintetizza l'esempio discusso (non è una grammatica definitiva; assume 4/4 e un drum mapping verificato):

```python
rng = Random(seed=42)
with project.transaction("Trap drums"):
    project.tempo = 145
    drums = project.tracks.create_midi("Trap Drums")
    clip = drums.clips.create(start=0, length=bars(8))
    for bar in range(8):
        start = bars(bar)
        clip.note("D1", start + beats(2), velocity=115)
        kicks = [0, .75, 2.5, 3.25] if bar % 2 == 0 else [0, 1.25, 2.75, 3.5]
        for beat in kicks:
            clip.note("C1", start + beats(beat), velocity=rng.randint(100, 120))
        for step in range(8):
            v = (92 if step % 2 == 0 else 65) + rng.randint(-7, 7)
            clip.note("F#1", start + beats(step / 2), duration=beats(1/8), velocity=v)
        if bar in [3, 7]:
            clip.notes.remove(pitch="F#1", start=start+beats(3), end=start+beats(4))
            n = 6 if bar == 7 else 3
            for j in range(n):
                clip.note("F#1", start+beats(3+j/n), duration=beats(.75/n), velocity=75+j*6)
project.preview()
```

L'utente vede la clip nel piano roll e la ascolta, non vede il codice. Può chiedere al modello di modificare solo gli accenti, conservare le note, variare il microtiming o produrre alternative. Il modello non è vincolato a questo algoritmo: l'esempio illustra la libertà espressiva richiesta.

### 4.3 Script persistenti e composizione procedurale (proposta)

Gli script possono essere temporanei oppure diventare oggetti del progetto: sorgente, parametri, seed, dipendenze, versione del runtime e riferimento agli output materializzati. Un generatore può produrre MIDI, automazioni o altri oggetti editabili. L'utente può rigenerare il risultato, variarne i parametri attraverso controlli grafici o scollegarlo dal generatore per ottenere eventi indipendenti. Va definito come gestire modifiche manuali agli output, invalidazione e rigenerazione, senza sovrascritture inattese.

## 5. MCP e Agent Experience (AX)

MCP è il punto di ingresso standardizzato per gli agenti, non il luogo in cui risiede l'intelligenza musicale. L'interfaccia deve rendere accessibile l'intera API senza richiedere necessariamente migliaia di tool esposti contemporaneamente al modello. È proposta una superficie MCP relativamente compatta, affiancata da discovery e documentazione dinamica.

| Operazione indicativa | Responsabilità |
|---|---|
| `get_project_context` | Stato del progetto, selezione, trasporto e contesto musicale |
| `discover_api` | Ricerca delle capacità disponibili |
| `get_api_schema` | Firme, tipi, unità, esempi, errori e vincoli |
| `execute_script` | Esecuzione controllata di codice |
| `validate_script` | Validazione senza mutare il progetto |
| `inspect_project` | Query selettive su entità e stato |
| `render_and_analyze` | Rendering e osservazione del risultato sonoro |
| `get_changes` | Diff semantico delle modifiche |
| `manage_revision` | Checkpoint, varianti, confronto e integrazione |

Le denominazioni sono indicative. La specifica deve formalizzare tools, resources, eventuali prompts, paginazione, gestione degli errori, sessioni, eventi, cancellazione e autenticazione/consenso. Gli agenti interni e quelli esterni devono accedere alle medesime capacità, senza lock-in a un provider.

### 5.1 Onboarding autonomo dell'agente

Un modello generico appena connesso deve poter apprendere, senza istruzioni manuali del produttore: quick-start, riferimento del linguaggio, API e type definitions, esempi eseguibili, contesto del progetto e della selezione, mapping MIDI, descrittori dei plugin, limiti, feedback di esecuzione e diff semantici. La documentazione dovrebbe essere generata per quanto possibile dagli schemi canonici dell'API. Occorre evitare che documentazione, comportamento effettivo e runtime divergano.

L'AX è un requisito di prodotto verificabile: agenti diversi, partendo esclusivamente da una normale richiesta musicale e dall'accesso autorizzato al server, devono saper scoprire le operazioni, scrivere codice, eseguirlo, correggere gli errori e completare il lavoro. Il costo in chiamate, contesto e tempo di onboarding è una metrica progettuale, non un vincolo imposto al produttore.

### 5.2 Ciclo operativo a feedback chiuso

1. Osservare: interrogare struttura, note, clip, routing, strumenti, parametri, selezione e segnale audio.
2. Ragionare: formulare una strategia coerente con l'intenzione musicale e con gli elementi da preservare.
3. Implementare: scrivere codice o comporre operazioni originali, senza ricorrere necessariamente a procedure stilistiche predefinite.
4. Eseguire: applicare le modifiche attraverso transazioni o in una variante isolata.
5. Valutare: renderizzare, analizzare e, quando supportato dal modello, ascoltare il risultato.
6. Iterare: correggere, sperimentare, confrontare alternative e arrestarsi entro i limiti concordati.
7. Presentare: rendere disponibili oggetti musicali editabili, anteprime e differenze rispetto alla versione iniziale.

La chat, i log di esecuzione e il codice sono distinti dall'esperienza musicale. Il produttore deve poter osservare i cambiamenti, interrompere il lavoro, mantenere o scartare risultati, senza comprendere la procedura informatica. Agenti specializzati per composizione, arrangiamento, sound design o mixing e competenze riutilizzabili sono estensioni possibili, non una condizione necessaria all'utilizzo.

### 5.3 Contesto, vincoli e sicurezza

Prevedere contesto artistico persistente: riferimenti, intenzioni, genere, scelte musicali e vincoli. L'utente può proteggere tracce, note, progressioni, timbri o parametri dall'intervento dell'agente. Permessi per lettura, modifica, rendering, esportazione e accesso esterno devono essere separabili. L'infrastruttura deve impedire accessi arbitrari al sistema operativo e gestire limiti di memoria, CPU, tempo, cancellazione, errori e richieste concorrenti. Local-first è una proposta: il progetto e l'audio restano locali di default, con eventuali invii esterni esplicitamente autorizzati.

## 6. Osservabilità audio e autonomia di analisi

Un agente non può fare un premix affidandosi solamente a nomi di tracce e valori dei fader. Deve poter osservare il risultato effettivo: rendering di clip, tracce, stem, bus e master; buffer PCM; waveform; spettrogrammi e FFT/STFT; loudness LUFS, peak/true peak, RMS, crest factor, dinamica, transienti, spettro, fase, correlazione stereo e possibili fenomeni di masking.

Le primitive DSP devono essere componibili e accessibili agli script. L'agente può progettare una funzione obiettivo, sperimentare regolazioni, misurare risultati e ripetere il ciclo. Per esempio, può confrontare la sovrapposizione spettrale tra kick e basso, provare equalizzazione o sidechain, renderizzare e verificare. Può anche utilizzare modelli multimodali o specializzati se disponibili e autorizzati. Le metriche non equivalgono alla qualità artistica e non garantiscono un mix esteticamente riuscito.

L'analisi non deve limitarsi a funzioni ad alto livello come `balance_mix()`: queste possono esistere come utilità opzionali, ma l'agente deve poter definire in autonomia il procedimento, come per la composizione MIDI. È necessario specificare precisione, unità, scope, modalità di rendering, gestione dei plugin stateful, riproducibilità e formati di osservazione compatti per non sovraccaricare il contesto del modello.

## 7. Versionamento musicale semantico — Git senza Git

Il versionamento è una caratteristica centrale del prodotto, non un semplice backup o un accessorio dell'AI. Deve consentire sperimentazione non distruttiva, ramificazioni e confronto senza introdurre terminologia o procedure informatiche nell'esperienza del musicista. Il produttore non deve conoscere Git e non è obbligatorio implementare Git internamente.

### 7.1 Modello di interazione

Un produttore può creare un checkpoint, sperimentare una variante, ascoltare alternative, ripristinare una versione, combinare idee o annullare una sessione di lavoro dell'agente. L'undo/redo lineare per le operazioni quotidiane resta disponibile. Le varianti si presentano come alternative musicali, con nomi, anteprime e modifiche leggibili.

| Concetto tecnico | Terminologia orientata al musicista |
|---|---|
| Commit | Checkpoint / versione salvata |
| Branch | Variante |
| Checkout | Apri versione |
| Diff | Confronta modifiche |
| Merge | Combina versioni |
| Cherry-pick | Importa modifica |
| Revert | Ripristina |
| Conflict | Modifiche incompatibili |
| Tag | Milestone |
| Blame | Cronologia dell'elemento |

Esempio: dalla versione originale di un beat l'agente produce tre varianti (atmosferica, aggressiva, minimalista) senza mutare l'originale. Il produttore ascolta ciascuna e può importare soltanto la variazione degli hi-hat e del cutoff, mantenendo i livelli e il basso iniziali.

### 7.2 Diff semantico e granularità

Il diff deve operare su oggetti musicali, non sui byte di un file di progetto. Deve distinguere note aggiunte/rimosse/spostate, durata, pitch, velocity, parametri, automazioni, clip, asset, catene di effetti, routing e modifiche strutturali. La GUI deve rappresentare le differenze nel contesto appropriato: piano roll, timeline, mixer, curve, valori prima/dopo. Le modifiche devono poter essere accettate o rifiutate selettivamente, rispettando le dipendenze.

Il versionamento dovrebbe consentire varianti dell'intera sessione e di singoli elementi: traccia, clip, preset, catena di effetti, automazione, configurazione di mixing o script. Le operazioni di integrazione devono rilevare incompatibilità: ad esempio l'automazione di un parametro il cui plugin non esiste nella versione di destinazione. Occorrono regole per conflitti tra umano e agente e tra più agenti, senza perdita silenziosa del lavoro.

### 7.3 Modello interno proposto

Grafo delle revisioni con ID stabili, snapshot e/o log delle operazioni, asset audio immutabili o deduplicati, metadati di provenienza, autore, script, seed, parametri, versione delle dipendenze e motivazione dell'intervento. L'architettura deve definire revisioni immutabili, working state, commit atomici, relazioni di parentela, merge a tre vie quando applicabile, compatibilità, garbage collection, persistenza e recupero dopo crash.

Lo stato opaco di un plugin non è sempre semanticamente confrontabile e un rendering non è sempre riproducibile bit per bit. La specifica deve distinguere garanzie di ripristino dello stato, confronto musicale e riproducibilità audio, non promettere equivalenze impossibili. Gli asset esterni e i plugin mancanti richiedono politiche esplicite.

## 8. Motore audio nativo e multicore

Il motore audio è un pilastro indipendente dall'AI. Il requisito è sfruttare l'hardware multicore moderno senza penalizzare latenza, stabilità e compatibilità. Le DAW esistenti già adottano forme di parallelismo: il problema non è introdurre genericamente il multithreading, ma migliorare scheduling, distribuzione del carico e gestione del percorso critico.

### 8.1 Grafo del segnale e scheduling

Rappresentare strumenti, plugin, tracce, bus, send, return e routing come nodi e dipendenze di un grafo di elaborazione. Per ciascun blocco audio, lo scheduler individua i task eseguibili in parallelo e gestisce priorità, costo stimato, deadline e percorso critico. Il grafo può essere trattato come DAG dove possibile, con feedback esplicitamente ritardati o gestiti mediante una semantica dedicata. Sidechain e routing devono essere considerati nel calcolo delle dipendenze.

Due tracce indipendenti possono elaborare lo stesso blocco su core differenti. In una catena seriale (sintetizzatore → saturatore → compressore → riverbero) ciascun nodo necessita dell'output precedente: la semplice distribuzione dei plugin su quattro core non elimina tale dipendenza. A 48 kHz, un blocco di 128 campioni rappresenta circa 2,67 ms; il rispetto della deadline dipende dal percorso critico, non solo dalla CPU complessivamente utilizzata.

### 8.2 Capacità previste e proposte

- Scheduling dependency-aware con worker real-time e distribuzione del carico; profilazione per nodo, plugin, thread, percorso critico e dropout.
- Anticipative processing: separare il percorso live (monitoring, strumenti suonati in tempo reale) dai percorsi prevedibili elaborabili in anticipo, con invalidazione al mutare del progetto.
- Hosting VST3, CLAP e AU sulle piattaforme compatibili; gestione preset, stato, parametri, automazione, latenza e I/O multi-canale.
- Supporto alla collaborazione host/plugin nel parallelismo interno, per esempio CLAP thread pool quando disponibile; il parallelismo interno dei plugin non può essere imposto universalmente.
- Compensazione automatica delle latenze, modulazioni sample-accurate dove supportate, elaborazione floating point a 32/64 bit ove compatibile, rendering offline, freeze/bounce ed export.
- Isolamento dei plugin in processi separati opzionali, comunicazione IPC/memoria condivisa, rilevazione di crash e politiche di recupero. Sandboxing e parallelismo sono problemi distinti; l'isolamento ha costi e vincoli di latenza.
- Elaborazione distribuita su macchine remote come proposta separata e opzionale, non equivalente alla distribuzione sui core locali richiesta dall'ideatore. Le latenze di rete e i vincoli di compatibilità richiedono una specifica propria.

### 8.3 Separazione dei domini

| Dominio | Responsabilità |
|---|---|
| Real-time | Elaborazione audio con deadline rigorose |
| Control | Stato, command API, transazioni, aggiornamenti al grafo |
| Scripting | Esecuzione isolata degli algoritmi, query e DSP non real-time |
| Agent | MCP, ragionamento, orchestrazione e contesto |

Il thread audio non esegue script arbitrari, richieste MCP, accessi di rete o I/O bloccante; evita allocazioni dinamiche e lock potenzialmente contesi. Il control domain prepara e valida i nuovi stati, applicandoli in modo compatibile con il percorso audio. Un ciclo infinito o un errore dello script non deve bloccare la riproduzione. Eventuali strumenti DSP programmabili real-time richiedono un ambiente di esecuzione specifico con vincoli verificabili, distinto dallo scripting generale.

## 9. Estensibilità e proprietà del progetto

Proposte di ecosistema: librerie musicali e DSP, generatori procedurali, strumenti e sequencer programmabili, workflow riutilizzabili, competenze per agenti, SDK, package manager, interfacce personalizzabili e adapter per plugin. L'agente può scrivere una procedura nuova, usarla in una sessione e trasformarla in un modulo riutilizzabile. Ciò non deve imporre complessità alla GUI ordinaria.

La specifica deve definire portabilità di progetti e asset, dipendenze, versioni, permessi, fiducia nei pacchetti, import/export e compatibilità futura. Il progetto deve rimanere utilizzabile senza AI; in particolare l'assenza del provider non deve rendere inaccessibili le note e gli altri oggetti già materializzati.

## 10. Casi d'uso rappresentativi e criteri di verifica

I seguenti scenari consolidano gli esempi discussi e possono diventare acceptance test nella futura specifica. Non sono un elenco esaustivo di feature.

| Scenario | Risultato atteso |
|---|---|
| Beatmaker senza AI | Crea una sessione, importa sample, programma ritmi, scrive note, usa plugin, mixa ed esporta solo dalla GUI. |
| Agente appena connesso | Scopre sessione, API, linguaggio e mapping; crea un pattern contestuale senza istruzioni tecniche manuali. |
| Variazioni ritmiche | Rimodula accenti, velocity, microtiming e roll mantenendo gli elementi richiesti. |
| Varianti di arpeggio | Produce più articolazioni a partire dalle stesse note, conservando il vincolo di pitch richiesto. |
| Premix iterativo | Legge misure, formula una strategia, modifica livelli, renderizza e confronta il risultato. |
| Modifiche concorrenti | L'agente non sovrascrive silenziosamente una modifica manuale sullo stesso oggetto. |
| Sperimentazione ramificata | Crea varianti senza alterare l'originale; permette ascolto, confronto e integrazione selettiva. |
| Errore di script | Annulla la transazione fallita senza interrompere la riproduzione o corrompere il progetto. |
| Plugin di terze parti | Scopre i parametri esposti, gestisce un parametro non disponibile con errore leggibile. |
| Progetto multicore | Elabora nodi indipendenti in parallelo, rispetta le dipendenze e misura il percorso critico. |
| AI assente | La sessione continua a funzionare e tutti gli oggetti musicali già generati restano editabili. |

Per i test agentici è importante distinguere ciò che l'infrastruttura garantisce (accesso, esecuzione, osservabilità, sicurezza, reversibilità) da ciò che dipende dalla qualità del modello (creatività, interpretazione estetica, strategia musicale). I target numerici di latenza, carico, qualità e compatibilità non sono stati deliberati e vanno definiti con criteri verificabili.

# Parte III — Scelte tecniche e materiale di riferimento

## 11. Tecnologie discusse, non decisioni definitive

| Area | Ipotesi discussa |
|---|---|
| Core audio | C++20/23, CMake |
| Framework audio e UI | JUCE |
| Engine DAW riutilizzabile | Tracktion Engine, basato su JUCE |
| Hosting | VST3; CLAP; AU dove supportato |
| MCP | Python o TypeScript, eventualmente processo separato |
| Comunicazione interna | IPC, socket locali, memoria condivisa ove appropriato |
| Analisi e algoritmi | DSP C++, Python, NumPy, librosa |
| Agenti | Codex, Cursor, Claude Code, modelli/API locali o remoti compatibili |

C++ è stato suggerito dall'ideatore e discusso come scelta naturale per il core real-time; non impone che tutto lo stack sia C++. JUCE e Tracktion Engine sono opzioni per evitare di reinventare infrastrutture, ma non devono vincolare a priori la visione. La scelta richiede verifica di licenze, compatibilità, profondità dell'API, accesso al grafo, scheduler, portabilità, capacità di versionamento e controllo degli stati. Non è stato svolto un benchmark né un audit dei repository.

## 12. Progetti e riferimenti menzionati nella chat

- JUCE — https://juce.com/ — framework C++ audio e GUI.
- Tracktion Engine — https://github.com/Tracktion/tracktion_engine — motore DAW riutilizzabile.
- CLAP — https://www.cleveraudio.org/ — formato plugin e collaborazione host/plugin.
- MAGDA — https://github.com/Conceptual-Machines/magda-core/ ; https://magda.land/ — progetto agentico discusso come possibile riferimento architetturale.
- K.G.Studio — https://github.com/KGAudioLab/K.G.Studio — riferimento citato per DAW e operazioni musicali agentiche.
- daw-ai — https://github.com/hrubiian/daw-ai — progetto sperimentale citato per integrazione LLM/MCP.
- AbletonMCP — https://abletonmcp.com/ — esempio citato di integrazione agentica su una DAW esistente.
- FL Studio e Ableton Live — riferimenti per il pubblico e la familiarità del workflow; Bitwig e REAPER per modularità e architetture audio; SuperCollider per programmabilità; Cursor per collaborazione agente/utente; Git per versionamento.

Questi riferimenti sono riportati dalla conversazione come piste di studio, non come nuove verifiche indipendenti. Stato corrente, feature, licenze e disponibilità vanno verificati prima di una decisione tecnica. Le analogie con Cursor e SuperCollider riguardano il paradigma interno, non il target utente o la forma finale dell'interfaccia.

## 13. Confine tra visione e implementazione

Nella prima risposta era stata suggerita una possibile progressione: proof of concept headless con VST3 e MCP; sequencer agentico; mixing e analisi; versionamento avanzato; ottimizzazione dell'engine. Era stata anche proposta una struttura del repository con `engine/`, `core/`, `music/`, `mcp/`, `ui/`, `tests/`, `benchmarks/`, `docs/`. Queste sono idee implementative pregresse, riportate per completezza, non un piano approvato. La richiesta successiva dell'ideatore impone di non far dipendere la specifica finale dalle priorità o difficoltà di questa progressione.

La futura specifica deve separare requisiti di prodotto, invarianti architetturali, alternative tecnologiche, vincoli fisici, decisioni aperte e roadmap. Le difficoltà non sono motivo per ridurre unilateralmente la visione; i limiti causali del DSP, le interfacce effettivamente esposte dai plugin e le garanzie realistiche di riproducibilità devono comunque essere descritti correttamente.

## 14. Decisioni ancora aperte

- Nome del prodotto e del linguaggio; identità visiva, organizzazione della GUI e workflow dettagliati.
- Piattaforme supportate, distribuzione, modello di licenza, open source o proprietario.
- Linguaggio originale oppure runtime esistente con estensioni; grammatica, type system, semantica, ABI/API, standard library e sandbox.
- Schema canonico del progetto, formato di persistenza, conversione temporale, identificativi, gestione asset, migrazioni e compatibilità.
- Contratti dell'API, generazione della documentazione, discovery MCP, autorizzazioni e sessioni.
- Politiche di default per modifiche dirette, anteprime, approvazioni, varianti, transazioni e conflitti.
- Modello di revisioni, diff per tipo di oggetto, merge, stato opaco dei plugin, riproducibilità e recupero.
- Engine riutilizzato o proprietario, scheduling, compensazione, feedback, isolamento, driver, plugin supportati e benchmark.
- Modelli audio, formati di feedback all'agente, policy locali/remote, qualità dell'analisi e gestione dei costi esterni.
- Target quantitativi di prestazioni, accessibilità, robustezza, usabilità e capacità agentiche.

# Parte IV — Mandato per Codex

## 15. Istruzioni per la redazione della specifica

Usare questo dossier, in particolare i messaggi V1–V3, come fonte di product intent. Redigere una specifica tecnica concreta del prodotto finale, non una roadmap né un MVP. Risolvere le contraddizioni dando precedenza alla fonte primaria, soprattutto a V3. Non trasformare suggerimenti dell'assistente in decisioni approvate senza dichiararlo. Non semplificare il requisito di programmabilità in una collezione di generatori musicali. Non trasferire al produttore la complessità dell'architettura.

La specifica deve includere requisiti identificabili, responsabilità dei sottosistemi, confini e contratti, entità e invarianti, semantiche di operazione, errori, concorrenza, sicurezza, criteri di accettazione e decisioni da formalizzare. Può proporre scelte tecniche motivate, ma deve distinguere chiaramente ciò che deriva dalla visione da ciò che viene deciso in fase di progettazione. Non iniziare l'implementazione per il solo fatto che esiste una proposta di stack.

Organizzazione suggerita della specifica (un documento unico o moduli coordinati):

| Modulo | Contenuto |
|---|---|
| `01_PRODUCT_VISION` | Identità, utenti, principi, requisiti e anti-goals |
| `02_SYSTEM_ARCHITECTURE` | Componenti, confini, flussi, domini di esecuzione |
| `03_PROJECT_MODEL` | Entità, tipi, relazioni, stato e persistenza |
| `04_LANGUAGE_SPECIFICATION` | Sintassi, semantica, runtime, librerie, sicurezza |
| `05_UNIVERSAL_API` | Comandi, query, schemi, introspezione, transazioni |
| `06_AGENT_PROTOCOL` | MCP, AX, contesto, feedback, autorizzazioni |
| `07_VERSION_CONTROL` | Revisioni, varianti, diff, merge, conflitti, recupero |
| `08_AUDIO_ENGINE` | DSP, grafo, scheduler, I/O, plugin, performance |
| `09_USER_INTERFACE` | Workflow musicista-first, editing, AI opzionale, varianti |
| `10_EXTENSION_SDK` | Librerie, estensioni, adapter, interoperabilità |

**Principio conclusivo:** il software deve essere desiderabile anche per un produttore che non utilizzerà mai l'AI. L'agente deve poter operare con profondità computazionale, mentre il musicista continua semplicemente a fare musica.

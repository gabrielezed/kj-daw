# KJ · Specifica di prodotto e architettura

Bozza 0.1 · 30 novembre 2026. La visione deriva dai messaggi V1–V3 riportati nel dossier *DAW Project Vision*. Il nome KJ, la priorità a Codex e il rinvio dell'harness interno derivano dal mandato corrente. I contratti qui proposti danno una base verificabile al lavoro. L'ordine di consegna è nel [piano](docs/piano.md).

## Requisiti del prodotto finale

| ID | Capacità | Prova dal punto di vista del musicista |
| --- | --- | --- |
| KJ-01 | Produzione manuale completa | Con l'agente scollegato, importare un sample, registrare audio e MIDI, programmare un pattern, editare nel piano roll, arrangiare sulla timeline, automatizzare un effetto, mixare ed esportare. |
| KJ-02 | API comune a GUI, script e agenti | Spostare una nota dalla GUI e con l'API su due copie equivalenti produce lo stesso diff musicale e lo stesso undo. Ogni nuova operazione musicale espone schema, unità e comportamento. |
| KJ-03 | Programmazione musicale generale | Uno script con cicli, funzioni, condizioni e seed genera tre arpeggi a partire dalle note selezionate. Gli output restano note indipendentemente dalla disponibilità del runtime o del provider. |
| KJ-04 | Agenti esterni via MCP | Da una richiesta musicale, Codex scopre sessione, mapping e primitive, prepara una modifica, ne osserva il risultato e la corregge. Il produttore può interrompere l'intervento. |
| KJ-05 | Varianti ascoltabili e reversibili | Da un beat si aprono due alternative, si confrontano nel piano roll e all'ascolto, poi si importano solo gli accenti di una delle due. |
| KJ-06 | Mixer osservabile | Su kick e basso l'agente misura livelli e spettro, modifica gain o sidechain in una variante e ripete la misura sullo stesso intervallo. Il produttore sceglie il mix. |
| KJ-07 | Hosting e multicore | Due catene indipendenti possono lavorare in parallelo. Sul bus il risultato conserva ordine causale, allineamento e compensazione della latenza. |
| KJ-08 | Continuità della sessione | Con agente disconnesso si continua a suonare. Alla riapertura, asset e plugin mancanti sono identificabili e sostituibili conservando clip, routing e stato salvato. |

Nella DAW completa il producer opera da browser di sample, step sequencer, piano roll, arrangement, mixer e cronologia. La selezione indica all'agente l'oggetto suggerito. Tracce protette e perimetro autorizzato delimitano le scritture. L'interfaccia presenta «Ascolta variante», «Tieni», «Scarta» e differenze musicali comprensibili. Un pannello per un agente integrato resta un'evoluzione possibile.

## Modello canonico e persistenza

Il progetto contiene mappa di tempo e metrica, marker, tracce, pattern, istanze di clip, note, CC/MPE, asset audio, strumenti, effetti, parametri, automazioni, modulazioni, bus e collegamenti. Un'istanza di pattern condiviso distingue la modifica del pattern dalla creazione di una copia locale. Ogni oggetto ha un ID stabile. Il riordino delle tracce conserva i riferimenti di routing e automazione.

Proposta temporale: posizione e durata musicali in quarti razionali, offset audio in frame interi alla frequenza dichiarata. Gli intervalli includono l'inizio ed escludono la fine. Il motore converte attraverso la mappa di tempo con arrotondamento al frame più vicino al confine di rendering. Una variazione di BPM conserva le posizioni musicali MIDI. La politica di time-stretch delle clip audio deve essere esplicita per clip.

Il primo formato è una cartella con manifesto JSON versionato, snapshot di revisione e asset immutabili identificati da hash. Pubblicare gli asset e la revisione prima di sostituire atomicamente il riferimento corrente. Al riavvio si apre l'ultima revisione completa. Testare migrazione su copia, riferimenti mancanti e formato futuro con diagnosi leggibile. Selezione, playhead e meter hanno durata di sessione. Il materiale generato è salvato nel progetto; uno script persistente può conservare anche seed, versione e parametri. Rigenerare su una variante preserva gli interventi manuali.

## API, transazioni e cronologia

Un solo servizio di controllo possiede lo stato scrivibile. GUI, CLI di test e ponte MCP invocano lo stesso catalogo versionato di query e comandi. Ogni schema dichiara tipi, unità, range, permessi, esempi ed errori. Le query ampie accettano filtro, limite e cursore associato a una revisione.

Una transazione identifica sessione, variante, revisione di base e ID di richiesta. Il controllo verifica autorizzazione, revisione, riferimenti, unità e vincoli su tutto il batch. Un successo pubblica una sola revisione e un diff con ID e campi prima/dopo. Un errore scarta l'intero batch. Ripetere la medesima richiesta restituisce l'esito originale; riusare l'ID con contenuto diverso produce errore. Una base superata restituisce la revisione corrente e richiede una nuova lettura. Esempi di codici stabili: `stale_revision`, `protected_object`, `invalid_value`, `missing_asset`, `session_closed`. Un errore indica anche l'operazione interessata.

Undo e redo raggruppano il gesto o batch. Un checkpoint dà un nome a una revisione immutabile; una variante nasce da quel checkpoint. Integrare selettivamente significa confrontare base comune, sorgente e destinazione. Modifiche disgiunte possono unirsi; due valori cambiati diversamente sullo stesso campo richiedono una scelta. Per un parametro automatizzato occorre preservare anche il plugin di destinazione. Uno stato plugin opaco si ripristina come unità. Anteprime e file esportati riportano revisione, intervallo e impostazioni. L'export su disco è un job distinto dall'undo musicale.

## Collegamento con Codex e scripting

Codex avvia il ponte MCP via stdio. Il ponte si collega al servizio KJ locale già aperto tramite IPC per utente. Con due progetti aperti, KJ mostra nome e sessione da autorizzare. Il collegamento è revocabile e legato al progetto. Per default l'agente scrive in una variante; il musicista sceglie se integrarla. Il client esterno può inviare al proprio provider i dati ricevuti. Il collegamento esplicita quali dati vengono esposti; l'accesso a note e misure e la condivisione di audio sono consensi distinti.

| Tool MCP proposto | Contratto minimo |
| --- | --- |
| `session_context` | Restituisce sessione autorizzata, revisione, tempo, selezione, mapping e permessi. |
| `api_describe` | Cerca primitive per dominio e restituisce schema ed esempi alla versione negoziata. |
| `project_query` | Legge entità e relazioni alla revisione indicata con paginazione. |
| `script_run` | Esegue su snapshot in modalità prova o applicazione. La prova restituisce diff previsto; l'applicazione verifica ancora la base e registra un batch atomico. |
| `revision` | Crea o scarta una variante, confronta revisioni e applica modifiche selezionate nei limiti del consenso. |
| `render` | Avvia un job cancellabile su un intervallo e una revisione. Ritorna ID, stato, riferimento all'anteprima e misure con unità. |

Il runtime proposto è Lua con un modulo musicale KJ per query, note, durate, parametri, batch e random con seed. L'agente può scrivere un algoritmo nuovo per ogni richiesta. Un worker isolato riceve uno snapshot e restituisce operazioni al servizio di controllo. Esporre solo librerie autorizzate, escludere shell, rete, caricamento nativo e accesso diretto ai file; imporre limiti a istruzioni, memoria, tempo e dimensione del batch. Annullamento o crash prima del commit scartano le operazioni. I moduli DSP offline e le estensioni future dichiarano versione, capacità e dipendenze. Codex gestisce ragionamento, conversazione e credenziali del modello.

## Audio, osservazione e prestazioni

Il controllo compila il routing in un piano di esecuzione immutabile. Il motore lo adotta al confine di blocco, con rilascio delle vecchie risorse fuori dal callback. Buffer e worker sono preallocati. Accessi a disco, script, analisi pesante, rete e attese su lock contesi appartengono ad altri thread. Rendering offline e playback condividono il grafo DSP.

Per ogni blocco, strumenti, insert, send, bus e sidechain dichiarano dipendenze. Si parallelizzano i rami pronti; una catena seriale mantiene l'ordine. I cicli richiedono un ritardo esplicito. La latenza dichiarata dai plugin entra nella compensazione. Monitoraggio live e tracce prevedibili hanno budget distinti; freeze, bounce e calcolo anticipato sono disponibili dove lo stato è riproducibile. Un adapter VST3, CLAP o AU traduce eventi, parametri esposti, cambi di latenza e stato. L'isolamento dei plugin instabili va misurato rispetto al costo IPC.

L'agente può richiedere clip, stem, bus o master con intervallo e frequenza espliciti. Prima misura: sample peak e RMS in dBFS per canale, con convenzione dichiarata per il silenzio. In seguito aggiungere true peak, LUFS, transienti, FFT, fase e accesso a blocchi PCM autorizzati. I confronti registrano stato iniziale, preroll e coda. Per DSP nativo deterministico si confrontano campioni con tolleranza dichiarata; per plugin esterni si verificano ripristino e misure su fixture note.

A 48 kHz e 128 frame il budget nominale è circa 2,67 ms per blocco. Il benchmark riporta hardware, driver, buffer, grafo, costo per nodo, p99, massimo, underrun e percorso critico. Il target di prodotto per latenza e carico si decide dopo il confronto con l'esecutore seriale.

## Decisioni aperte

Confermare piattaforme di rilascio, variante GPL, backend audio professionali e requisiti di accessibilità. Validare risoluzione temporale e migrazioni su progetti reali, limiti del runtime, portabilità di plugin e policy per asset esterni. Multi-macchina, marketplace ed eventuale harness in abbonamento richiedono una decisione di prodotto dedicata.

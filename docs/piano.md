# Piano implementativo

Gli incrementi si chiudono con una prova musicale ripetibile. L'integrazione con Codex attraversa tutta la prima milestone. La prima finestra grafica arriva quando esistono già note da modificare e due interpretazioni da ascoltare.

## M1 · Codex modifica una sessione e restituisce un beat ascoltabile

1. Preparare una sessione di riferimento a 120 BPM, 4/4, con due battute, kick, snare e hi-hat, mapping esplicito e suoni sintetizzati distribuibili. Creare un target CMake headless e un test CTest che riapre la fixture preservando ID, posizioni e velocity.
2. Avviare il servizio di controllo con quella sessione. Implementare lettura della selezione, query di note, variante, modifica delle velocity e undo. Un batch con una nota inesistente deve fallire per intero. Un secondo client con una revisione obsoleta deve ricevere un conflitto.
3. Esporre contesto e discovery dal ponte stdio. Verificare subito con il client Codex reale che legga il mapping della sessione aperta. Su Windows il ponte usa una named pipe circoscritta all'utente. Il servizio richiede un'associazione esplicita alla sessione. Provare due sessioni e la revoca.
4. Collegare il worker Lua alle primitive di lettura/scrittura MIDI. Eseguire in prova, poi applicare a una variante. Interrompere uno script in ciclo e ripetere una richiesta già applicata: nessuna revisione aggiuntiva in entrambi i casi.
5. Renderizzare originale e variante in WAV stereo a 48 kHz con lo strumento nativo. Per la fixture con intervallo esatto e coda esclusa, entrambi devono avere 192.000 frame per canale. Verificare eventi invariati sui tamburi protetti e campioni diversi nelle finestre degli hi-hat modificati.
6. Eseguire la prova completa da Codex. Prompt di accettazione: «Nella seconda battuta rendi più deboli gli hi-hat in levare. Lascia intatti cassa, rullante e tempi. Fammi ascoltare la variante». Acquisire diff, anteprime e revisione di origine. Riaprire il progetto dopo aver chiuso Codex e verificare che la variante sia ancora editabile.

Il comando di configurazione previsto, una volta distribuito il ponte sul PATH, è `codex mcp add kj -- kj-mcp`. La sintassi è verificata con l'help della CLI locale. `kj-mcp` è il nome proposto per l'eseguibile da realizzare. Codex avvia il ponte; il servizio che possiede la sessione deve essere già in esecuzione. La prima prova automatica usa lo stesso protocollo con un client deterministico. La prova con Codex verifica separatamente discovery e completamento a partire dal solo prompt musicale.

## Incrementi successivi

| Fase | Lavoro in ordine di dipendenza | Criterio di uscita |
| --- | --- | --- |
| M2 · Suonare ed editare | Device di playback, trasporto, loop, import WAV, editing note e clip, prima vista raylib per play/stop, griglia, undo e A/B. | Con Codex chiuso un musicista crea un beat, ascolta in loop, corregge una nota e salva. Una variante ottenuta da Codex si apre nella stessa griglia. |
| M3 · Registrare e mixare | Cattura audio/MIDI, arrangement, mixer, automazione, bus, stem, peak/RMS e analisi offline. | Registrare una take, misurare due stem, far proporre una correzione di livello e confrontare le misure sullo stesso intervallo. |
| M4 · Ospitare plugin | VST3 strumento ed effetto, parametri esposti, preset, stato, latenza, riapertura senza plugin. Aggiungere CLAP e poi AU su macOS. | Sessione con strumento e insert richiamabile; parametro automatizzato ritrovato per ID; test a impulso per l'allineamento tra percorso diretto ed elaborato. |
| M5 · Combinare idee | Grafo di revisioni persistenti, diff per campo, merge a tre vie, dipendenze, recupero dopo interruzione e script riutilizzabili. | Importare solo gli accenti da una variante mentre una modifica manuale divergente viene presentata come scelta. Interrompere il salvataggio e riaprire una revisione integra. |
| M6 · Scalare il motore | Confronto seriale/parallelo, scheduler dei rami indipendenti, percorso live, anticipo, freeze, profilazione e recupero dei plugin isolati. | Su stesso hardware e progetto, documentare campioni in uscita, deadline mancate e massimo carico stabile per tracce parallele, catena seriale e grafo con sidechain. |
| M7 · Completare il workflow | Piano roll e arrangement completi, browser, editing audio, modulazione, accessibilità, distribuzione e SDK documentato. | Un producer completa un brano dalla registrazione all'export usando la GUI; un secondo client MCP completa una variazione a parità di API. |

Fin da M1 registrare durata dei blocchi offline e costo delle query su fixture versionate. In M2 iniziare le misure real-time; in M4 aggiungere casi plugin. Questi dati orientano M6. L'harness proprietario e l'eventuale abbonamento sono sviluppi di prodotto successivi, indipendenti dalla consegna di queste milestone.

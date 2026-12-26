<!-- =============================================================================
SYNWAVE-MUX
Copyright (C) JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
GPL-3.0-or-later - see LICENSE
============================================================================= -->

<p align="center">
  <img src="images/SYNWAVE_BANNER.svg" alt="SYNWAVE-MUX banner" width="100%">
</p>

# SYNWAVE-MUX

<p align="center">
  <a href="README.md">English</a> |
  <a href="README_spa.md">Español</a> |
  <a href="README_deu.md">Deutsch</a> |
  <a href="README_fra.md">Français</a> |
  <b>Italiano</b> |
  <a href="README_jpn.md">日本語</a> |
  <a href="README_zho.md">简体中文</a> |
  <a href="README_por.md">Português</a>
</p>

**Multiplazione secondo lo standard di diffusione, per FM e DAB.**

<p align="center">
  <img src="https://img.shields.io/badge/License-GPL%203.0--or--later-D90429.svg" alt="GPL-3.0-or-later">
  <img src="https://img.shields.io/badge/Language-C%2B%2B20-5E656E.svg" alt="Language: C++20">
  <img src="https://img.shields.io/badge/Version-0.1.2-D90429.svg" alt="Version: 0.1.2">
  <img src="https://img.shields.io/badge/Maturity-scaffolding-0B0B0D.svg" alt="Maturity: scaffolding">
</p>

---

**Stato reale:** Questo repository è in una fase iniziale. È implementato solo quanto elencato sotto e nulla è stato eseguito su hardware SYNWAVE reale.

---

## 📋 In breve

| | |
|---|---|
| Versione | `0.1.2` |
| Maturità | Fase iniziale |
| Tecnologie | C++20 |
| Destinazione | Linux sul modulo di calcolo |
| Licenza | GPL-3.0-or-later |
| Test | 38 (`ctest`) |

## 📡 Che cos'è

Multiplazione secondo lo standard di diffusione, per FM e DAB.

SYNWAVE è un progetto di trasmettitore ed eccitatore digitale FM (87-108 MHz) e DAB (174-230 MHz) con uscita RF a basso livello per amplificatori esterni. Sono obiettivi di progetto, non valori misurati.

## 🧩 Architettura

<p align="center">
  <img src="images/architecture.svg" alt="Architettura" width="100%">
</p>

Riceve le trame da SYNWAVE-ENCODER. SYNWAVE-MUX genera il composito FM e i dati RDS; l'OFDM del DAB sarà generato nella FPGA, non sul modulo di calcolo.

### Ambito del primo passo di laboratorio

Solo FM, una portante, nessun amplificatore di potenza. SYNWAVE-MUX costruisce il composito FM (MPX) e i dati RDS; SYNWAVE-ENCODER si limita a preparare l'audio e la segnalazione dei servizi. Tutto gira su un host con segnali sintetici; nulla è ancora stato eseguito su hardware SYNWAVE.

### Modello del composito

`MpxEncoder` produce un campione di composito per ogni coppia di campioni sinistro/destro: la somma mono, il segnale differenza a 38 kHz, il pilota a 19 kHz (circa il 9 %) e l'RDS a 57 kHz (tre volte il pilota, quindi agganciato a esso). Un campione di composito pari a 1,0 rappresenta la deviazione di riferimento (75 kHz al massimo). `rds.hpp` contiene la codifica dei blocchi RDS, il pianificatore dei gruppi e un decodificatore usato dai test. Tutte le impostazioni vengono da un testo di configurazione, vedi `docs/examples/mux.conf`.

### Motore di segnale FM

`synwave-signal-fm` trasforma un file WAV in blocchi di 5 ms di composito FM: un ricampionatore asincrono che segue l'orologio della sorgente, pre-enfasi, un limite a 15 kHz, il pilota e l'RDS. I blocchi passano per un'area di memoria condivisa a una FPGA **simulata** con orologio virtuale e finiscono in un file contrassegnato come simulato. Il processore multibanda di SYNWAVE-ENCODER può essere inserito nella catena (`audio_processor`, spento per impostazione predefinita). Non si trasmette nulla; vedi `docs/RUNNING.md`.

### Ingresso EDI

`include/synwave/edi.hpp` è il modello di un multiplex DAB+ che arriva come EDI da un encoder o multiplexer esterno, così che SYNWAVE possa trasmettere e monitorare un multiplex il cui audio è stato codificato altrove. Il lettore è rigoroso: una trama che non è esattamente ciò che le impostazioni consentono viene rifiutata con un motivo nominato (`Error`), e nulla viene riparato.

- Livello AF: la sincronizzazione `AF`, la lunghezza del payload, il numero di sequenza, il byte di versione (flag CRC, maggiore, minore) e il tipo di payload `T` (pacchetto TAG), seguiti da un CRC-16 (polinomio 0x1021, valore iniziale 0xFFFF, risultato invertito) su tutto ciò che precede. La lunghezza deve corrispondere esattamente ai byte ricevuti; un CRC mancante viene rifiutato finché `require_crc` è attivo.
- Elementi TAG: un nome di quattro caratteri, una lunghezza in bit (un numero intero di byte) e il valore. Il primo deve essere l'elemento di protocollo `*ptr` (`DETI`), è ammesso al massimo un elemento `deti`, gli elementi di sottocanale `est<n>` (n da 1 a `max_sub_channels`) non devono ripetersi, il riempimento `*dmy` è ammesso e qualsiasi altro nome viene rifiutato a meno che `allow_unknown_tags` sia attivo. Limiti sulla dimensione del payload e sul numero di elementi impediscono a una trama di crescere senza controllo.
- `StreamReader` verifica anche che i numeri di sequenza si susseguano modulo 65536 (`strict_sequence`); un salto costa un rifiuto.
- `include/synwave/edi_synth.hpp` genera trame sintetiche (valide a partire da pochi parametri, e i blocchi per romperle in un modo scelto) e un generatore casuale con seme per i test di tipo fuzz.
- Tutti i limiti vengono da un testo di configurazione, vedi `docs/examples/edi.conf`.

L'elemento DETI segue ETSI TS 102 693 (figura 6): flag e contatore delle trame (FCTH modulo 20, FCT modulo 250), STAT, MID, FP, MNSC, poi la marca temporale facoltativa (8 byte), il FIC (96 byte, 128 in modo III, come indica MID) e RFUD (3 byte). Gli elementi facoltativi `info`, `nasc` e `frpd` sono accettati e non usati. Nulla di tutto ciò ha visto una vera sorgente EDI né è stato eseguito su hardware SYNWAVE. Non interviene alcun codec audio: l'audio arriva già codificato.

### Canale di informazione veloce (FIC)

`include/synwave/fic.hpp` crea il FIC di un ensemble DAB nei modi di trasmissione da I a IV da un elenco di sottocanali e servizi (ETSI EN 300 401): 30 byte di FIG e un CRC in ogni FIB, tre FIB ogni 24 ms. `Carousel::next` dà i 96 byte del CIF successivo: FIG 0/0 per primo in uno ogni quattro, FIG 0/1 e FIG 0/2 per intero ogni 96 ms, e le etichette (FIG 1/0 e FIG 1/1) nello spazio che resta, ciascuna almeno una volta al secondo. Solo audio in modo stream con protezione dagli errori uguale degli insiemi A e B o, per l'audio DAB, protezione diseguale (`include/synwave/uep.hpp`, tabelle 8 e 15), e identificatori di servizio a 16 bit. Sono segnalati anche componenti a pacchetto con identificatori di servizio a 32 bit, collegamenti tra servizi, informazioni sulle frequenze ed etichette estese (FIG 2) (`docs/SIGNALLING.md`); i pacchetti veri e propri non vengono prodotti qui. Data e ora, paese, lingua, tipo di programma, annunci e segnalazione dello slideshow sono opzionali (vedi `docs/RUNNING.md`). Produce byte su un host.

### Multiplex e uscita ETI ed EDI

`include/synwave/multiplex.hpp` unisce il FIC al canale di servizio principale: ogni 24 ms `Multiplexer::next` dà una trama logica con i 96 byte di FIC e, per ogni sottocanale, i successivi bit rate per 3 byte dei dati inseriti (per il DAB+, le supertrame dell'encoder). Un sottocanale senza una trama intera invia zeri e conta uno svuotamento; la sua coda è limitata. `write_eti_ni` scrive la trama come ETI(NI) (ETSI ETS 300 799): parola di sincronismo, caratterizzazione della trama, caratterizzazione dei flussi, CRC dell'intestazione, flusso principale e il suo CRC, riempita fino a 6144 byte, con marca temporale quando la trama ha un orario. `read_eti_ni` controlla tutto ciò ed è usato dai test.

`include/synwave/edi_out.hpp` scrive la stessa trama come pacchetto AF con un elemento DETI e un elemento `est<n>` per ogni flusso (ETSI TS 102 693), che il lettore dell'ingresso EDI accetta. Sono scritti tutti e quattro i modi di trasmissione; le marche temporali non sono state provate in una rete isofrequenza.

### Livello PFT e UDP

`include/synwave/pft.hpp` taglia un pacchetto AF in frammenti PFT (ETSI TS 102 821, punto 7), con un CRC di intestazione e indirizzi di trasporto facoltativi, e li ricompone in qualsiasi ordine con memoria limitata. Con la FEC il pacchetto è protetto con Reed-Solomon RS(255,207) (`rs.hpp`, errori e cancellazioni) e interallacciato tra i frammenti, così che possono perdersi fino a 5 frammenti di ogni pacchetto, o alcuni byte possono essere errati. Un pacchetto viene consegnato solo se lunghezza AF e CRC sono corretti.

`include/synwave/udp.hpp` invia i datagrammi su UDP IPv4. **L'invio è disattivato per impostazione predefinita** (`udp_enabled`); le impostazioni sono in `docs/examples/edi_out.conf`. Esercitato solo sull'indirizzo di loopback: non è stato scambiato nulla con altri apparati EDI.

### Ingressi e uscite di rete

`synwave-muxd` prende un sottocanale da un codificatore che pubblica in **ZeroMQ**, come ODR-AudioEnc (DAB+ e DAB), o come EDI su TCP o UDP. Lo stesso EDI può andare a **16 destinazioni in più** (UDP con la propria protezione PFT e Reed-Solomon, o TCP), ognuna con il suo interruttore. Con `watch_multiplex` un cambio di etichette e informazioni di servizio viene preso **senza fermare**; un cambio dell'organizzazione è rifiutato. Il servizio della catena riceve queste impostazioni e il multiplex dallo stesso file di applicazione, le prova e torna indietro se non funzionano. Tutto è spento di fabbrica; gli ingressi non hanno autenticazione né cifratura.

### Stazioni in streaming

`synwave_stations.py` crea un multiplex DAB+ da radio in streaming, con ETI ed EDI come uscite, codificato da ODR-AudioEnc o da un comando proprio. Ogni stazione sceglie il modo dei canali (stereo, mono o stereo parametrico in DAB+; stereo, joint stereo, doppio mono o mono in DAB) oppure è alimentata da un codificatore esterno. Lo stereo parametrico si usa solo se scelto. È software su un computer: non si trasmette nulla e nessun ricevitore è stato provato. Vedi `docs/STATIONS.md`.

## 🔧 Cosa c'è oggi

Un controllo della frequenza prevista rispetto alle bande FM e DAB, il modello del segnale composito FM e il generatore RDS di base, il lettore dell'ingresso EDI, il generatore del FIC DAB, un multiplexer con uscite ETI ed EDI, lo strato PFT, il testo di configurazione del multiplex e un modello di riferimento della codifica di canale e dell'OFDM, in C++, con test su computer. Un servizio collega il multiplexer alle sorgenti via file o rete, con marche temporali e informazioni di servizio opzionali. Il multiplexer segnala componenti a pacchetto, collegamenti tra servizi e informazioni sulle frequenze; non produce i pacchetti veri e propri. Nulla è stato scambiato con altri apparati. L'EDI può anche passare per due percorsi di rete, riuniti in ingresso, con statistiche di perdita e iniezione di guasti per i test; provato solo su computer e sull'indirizzo di loopback. Sono simulati anche una rete isofrequenza e la perdita del riferimento di tempo, solo su computer; nulla viene emesso. I servizi DAB possono usare anche la protezione dagli errori diseguale o l'insieme B di quella uguale. Un inoltratore (`synwave-ediforward`) rinvia via UDP e TCP un flusso EDI ricevuto, e un motore di segnale FM scrive blocchi di composito per una FPGA simulata. Ogni uscita di rete è spenta per impostazione predefinita. Il servizio della catena può anche codificare audio reale (da un file, un flusso web, una scheda audio, AES67 o RTP) con i codificatori di SYNWAVE-ENCODER, e ha un programma di installazione per Debian; nessuna sorgente è attiva se non è scritta. Non si trasmette nulla.

Le stazioni in streaming sono livellate da un livellatore di volume leggero del progetto (loudnorm di ffmpeg resta come opzione), e la scrittura di ETI ed EDI su file è spenta di fabbrica; le uscite dal vivo su TCP e UDP restano.

## 📊 Stato del progetto

| Voce | Stato |
|---|---|
| Struttura, test e CI | 🟡 |
| Funzioni | 🟡 |
| Validazione su hardware reale | 🔴 |

🟡 avviato, 💡 previsto, 🔴 non fatto.

## 📂 Struttura del repository

```text
SYNWAVE-MUX/
├── .github/
│       # Flussi di lavoro e modelli
├── docs/
│       # Documentazione e sorgenti delle figure
├── images/
│       # Banner, icona e figure
├── include/
│       # Header pubblici
├── tests/
│       # Test
├── tools/
│       # Strumenti e validatore
├── README.md, README_deu.md, README_fra.md, README_ita.md
│   README_jpn.md, README_por.md, README_spa.md, README_zho.md
│       # Questo documento in otto lingue
├── CODE_OF_CONDUCT.md, CONTRIBUTING.md, SECURITY.md
│   SUPPORT.md
│       # Contributi, condotta, sicurezza e supporto
├── .gitattributes, .gitignore
│       # Impostazioni Git
├── CMakeLists.txt
│       # Configurazione di build
├── build-test.bat, build-test.sh, build.bat, build.sh
│   test.bat, test.sh
│       # Avviatori per compilare, provare ed eseguire
├── CHANGELOG.md
│       # Cronologia delle modifiche
├── LICENSE
│       # Testo della licenza
└── synwave.project.json
        # Manifesto del progetto
```

<p align="center">
  <img src="images/repository-structure.svg" alt="Struttura del repository" width="100%">
</p>

## 🚀 Primi passi

Controllate il repository, poi compilate e provate. Le compilazioni vengono eseguite anche su GitHub Actions.

```bash
python tools/synwave_ci_validate.py
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --config Debug
ctest --test-dir build -C Debug --output-on-failure
```

## 🛡️ Sicurezza

Nulla trasmette per impostazione predefinita. Armare è distinto dal configurare, l'inibizione RF hardware indipendente ha l'ultima parola e un dato scaduto o mancante è sconosciuto, mai valido. Trasmettere richiede una licenza nella maggior parte dei paesi.

## 🔗 Repository collegati

**SYNWAVE** è formato da repository indipendenti. Ognuno ha la sua versione, i suoi test e il suo README; questa è l'intera famiglia:

* **[SYNWAVE-CORE](https://github.com/JuanenRac/SYNWAVE-CORE)** - Il modello comune di SYNWAVE: i contratti e le definizioni su cui si basano gli altri repository.
* **[SYNWAVE-DOCS](https://github.com/JuanenRac/SYNWAVE-DOCS)** - La documentazione pubblica di SYNWAVE e gli strumenti che disegnano il marchio e scrivono i README di tutti i repository.
* **[SYNWAVE-SERVER](https://github.com/JuanenRac/SYNWAVE-SERVER)** - Il server di SYNWAVE: il punto unico con cui parlano i client per API, stato e orchestrazione.
* **[SYNWAVE-STUDIO](https://github.com/JuanenRac/SYNWAVE-STUDIO)** - L'applicazione web per configurare e usare SYNWAVE da un computer.
* **[SYNWAVE-HMI](https://github.com/JuanenRac/SYNWAVE-HMI)** - La console locale dell'apparato, su un display touch ESP32-P4.
* **[SYNWAVE-ANDROID](https://github.com/JuanenRac/SYNWAVE-ANDROID)** - L'app Android per supervisionare e controllare SYNWAVE da telefono o tablet.
* **[SYNWAVE-IOS](https://github.com/JuanenRac/SYNWAVE-IOS)** - L'app per iPhone per supervisionare e controllare SYNWAVE, adattamento di quella Android.
* **[SYNWAVE-WATCH-ANDROID](https://github.com/JuanenRac/SYNWAVE-WATCH-ANDROID)** - L'app Wear OS per avvisi e un breve riepilogo dello stato al polso.
* **[SYNWAVE-MEDIA](https://github.com/JuanenRac/SYNWAVE-MEDIA)** - Acquisizione dei contenuti: sorgenti, buffer, ricampionamento e metadati prima della codifica.
* **[SYNWAVE-ENCODER](https://github.com/JuanenRac/SYNWAVE-ENCODER)** - I motori di codifica di SYNWAVE, sviluppati dal progetto.
* **SYNWAVE-MUX** (questo repository) - Multiplazione secondo lo standard di diffusione, per FM e DAB.
* **[SYNWAVE-BROADCAST](https://github.com/JuanenRac/SYNWAVE-BROADCAST)** - Pianificazione e coordinamento dei servizi in onda: profili, continuità e failover.
* **[SYNWAVE-CONTROL](https://github.com/JuanenRac/SYNWAVE-CONTROL)** - Il confine tra i servizi e l'hardware: astrazione, driver e supervisione.
* **[SYNWAVE-FPGA](https://github.com/JuanenRac/SYNWAVE-FPGA)** - Il progetto FPGA: la parte in tempo reale del percorso del segnale e le sue protezioni hardware.
* **[SYNWAVE-RF](https://github.com/JuanenRac/SYNWAVE-RF)** - Controllo RF: profili, permesso di trasmissione, dati di calibrazione e telemetria.
* **[SYNWAVE-RF-ANALYZER](https://github.com/JuanenRac/SYNWAVE-RF-ANALYZER)** - Acquisizione e misura su un campione accoppiato del segnale in uscita.
* **[SYNWAVE-HARDWARE](https://github.com/JuanenRac/SYNWAVE-HARDWARE)** - I file di progetto della scheda carrier: convertitori, clock, RF a basso livello e interblocco.
* **[SYNWAVE-PA](https://github.com/JuanenRac/SYNWAVE-PA)** - Il progetto di stadi di potenza FM e DAB separati, con filtri e raffreddamento.
* **[SYNWAVE-POWER](https://github.com/JuanenRac/SYNWAVE-POWER)** - Il progetto di alimentatori, distribuzione in continua, protezioni e sequenza di accensione.
* **[SYNWAVE-FIRMWARE](https://github.com/JuanenRac/SYNWAVE-FIRMWARE)** - Il firmware dei controllori nei moduli: stadi di potenza, alimentatori e supervisore ausiliario.
* **[SYNWAVE-OS](https://github.com/JuanenRac/SYNWAVE-OS)** - L'immagine Linux del modulo di calcolo, con servizi, aggiornamenti e ripristino.
* **[SYNWAVE-INFRA](https://github.com/JuanenRac/SYNWAVE-INFRA)** - Distribuzione: pacchetti, firma, elenchi dei componenti, installazione e ripristino.
* **[SYNWAVE-TOOLS](https://github.com/JuanenRac/SYNWAVE-TOOLS)** - Strumenti di sviluppo: validatori, diagnostica, analisi dei log e ausili da laboratorio.
* **[SYNWAVE-TEST](https://github.com/JuanenRac/SYNWAVE-TEST)** - Simulatori, vettori di conformità e banchi di prova per tutto l'ecosistema.
* **[SYNWAVE-SDK](https://github.com/JuanenRac/SYNWAVE-SDK)** - Librerie client per i programmi che usano l'API pubblica di SYNWAVE.
* **[SYNWAVE-UPDATER](https://github.com/JuanenRac/SYNWAVE-UPDATER)** - Trova, installa e aggiorna i repository SYNWAVE su un computer, un progetto alla volta, da riga di comando o da una finestra in otto lingue.

## 👤 Autore

**JuanenRac (Electro Hobby 3D)** · electrohobby3d@gmail.com

## 📄 Licenza

Vedi [LICENSE](LICENSE) (GPL-3.0-or-later).

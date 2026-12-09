# Stick-Launcher (M5StickS3)

Kleiner App-Launcher für den **M5StickS3**: zeigt deine Apps, lädt sie per WLAN
direkt von GitHub, startet sie und hält sie aktuell. Neue Apps kommen über
[`apps.txt`](apps.txt) dazu – ohne den Launcher neu zu bauen.

Erste Apps: **TV-Remote** ([tv-makro-remote](https://github.com/Elitepole92/tv-makro-remote))
und **Delfino** ([Games/delfino](https://github.com/Elitepole92/Games/tree/main/delfino)).

## Speicheraufteilung (8 MB)

| Bereich | Größe | Inhalt |
|---|---|---|
| `factory` | 1,5 MB | der Launcher (bleibt immer drauf) |
| `app0` / `app1` | je 2,25 MB | zwei App-Plätze |
| `spiffs` | 1,9 MB | Daten der Apps (z. B. Makros der TV-Remote) |
| `nvs` | 20 KB | Einstellungen aller Apps (WLAN, Spielstände, …) |

Zwei Apps sind gleichzeitig installiert und starten sofort. Für eine dritte
ersetzt der Launcher (nach Nachfrage) die am längsten nicht benutzte.

## Erstes Flashen (einmalig per USB)

**Variante A – Arduino IDE**
1. Dieses Repo als ZIP laden (*Code → Download ZIP*) und entpacken.
2. Arduino IDE, Boardpaket **M5Stack**, Bibliothek **M5Unified**.
3. `launcher/launcher.ino` öffnen – **wichtig:** die Datei `partitions.csv` muss im selben Ordner liegen.
   Wer lieber kopiert: Code in einen neuen Sketch, dann *⋯ → Neuer Tab* mit dem Namen `partitions.csv`
   und dort den Inhalt von [`launcher/partitions.csv`](launcher/partitions.csv) einfügen.
4. Board **M5StickS3**, Port wählen, **Hochladen**.

**Variante B – im Browser (Chrome/Edge am Computer)**
1. Aus dem neuesten [Release](../../releases/latest) `launcher-komplett.bin` laden.
2. https://espressif.github.io/esptool-js/ öffnen, *Connect*, Stick wählen.
3. Adresse **0x0**, Datei `launcher-komplett.bin`, *Program*.

   **Achtung:** Das Komplettimage überschreibt den ganzen Speicher – auch Delfino-Spielstand
   und gespeichertes WLAN. Wer das behalten will, nimmt Variante A.

> Beim Umstieg ändert sich die Speicheraufteilung: aufgenommene TV-Makros müssen
> einmal neu aufgenommen werden. Delfino-Spielstand und WLAN bleiben erhalten.

## Bedienung

| Taste | kurz | lang |
|---|---|---|
| **A** | App starten (beim ersten Mal wird sie geladen) | Optionen: aktualisieren, entfernen |
| **B** | weiter | – |
| **Power** | aus | |

- **WLAN einrichten:** am Handy ins WLAN `Stick-Setup`, Seite öffnet sich, eigenes WLAN
  (z. B. iPhone-Hotspot mit *Maximale Kompatibilität*) eintragen. Delfino und Launcher
  teilen sich diese Einstellung.
- **Updates suchen:** holt die App-Liste und prüft alle Apps; Apps mit neuer Version zeigen „Update“.
- **Zurück in den Launcher:** in jeder App *Einstellungen → Apps*.
  Notfall: beim Einschalten **B gedrückt halten**.
- Nach 30 s ohne Bedienung schläft der Stick (A/B weckt).

## Apps in diesem Repo

### Companion-Taste (`apps/companion`)
Löst per Tastendruck Buttons in **Bitfocus Companion** aus – kabellos übers WLAN.

| Taste | Funktion |
|---|---|
| **A kurz** | Companion-Button 1 |
| **B kurz** | Companion-Button 2 |
| **A lang** | Companion-Button 3 |
| **B lang** | Menü: Einrichten, Verbindung testen, Apps, Ausschalten |

- Die Tasten wirken **auch bei ausgeschaltetem Display sofort**. Nach jedem Druck
  blitzt die Kachel grün (Companion hat angenommen) oder rot (Fehler, Grund unten).
- **Einrichten:** Menü → *Einrichten* → am Handy ins WLAN `Companion-Setup` → WLAN der
  Veranstaltung, IP des Companion-Rechners und die drei Buttons eintragen
  (Seite / Zeile / Spalte, wie in Companion am Button angezeigt, z. B. 1/0/3).
- **Protokoll:** HTTP (Port 8000, bei Companion normalerweise an) oder UDP
  (Port 51235, muss in Companion unter *Settings → Protocols* eingeschaltet werden).
  HTTP meldet zurück, ob es geklappt hat – UDP nicht, ist aber minimal schneller.
- Display aus nach 30 s, Tiefschlaf nach 30 min ohne Tastendruck (A/B weckt, danach
  verbindet er sich in ein paar Sekunden neu).

## Eigene App einbinden

1. Die App braucht ein GitHub-Release mit `firmware.bin` und `version.txt`
   (Zeile 1: Build-Nummer, muss mit jeder Version steigen; Zeile 2: Versionsname).
2. Zeile in [`apps.txt`](apps.txt) ergänzen: `id|Name|https://github.com/…/releases/latest/download/`
3. In der App einen Menüpunkt „Apps“, der zurückführt:
   ```cpp
   const esp_partition_t *f = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, nullptr);
   if (f && esp_ota_set_boot_partition(f) == ESP_OK) esp_restart();
   ```
   Erkennen, ob der Launcher da ist: `factory`-Bereich vorhanden und NVS `launcher/inst == 1`.
4. Wichtig: Apps dürfen sich nicht selbst per OTA aktualisieren, solange der Launcher da ist
   (das würde den anderen App-Platz überschreiben) – Updates macht der Launcher.
5. Daten nur in eigenen NVS-Namensräumen ablegen.

## Neue Launcher-Version

Version in `launcher/VERSION` erhöhen und pushen – GitHub baut und veröffentlicht sie.
Am Stick erscheint nach *Updates suchen* der Punkt **Launcher-Update**.

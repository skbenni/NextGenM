# Changelog

Alle wichtigen Änderungen an NextGenM. Format nach [Keep a Changelog](https://keepachangelog.com/de/1.1.0/), Versionen nach [Semantic Versioning](https://semver.org/lang/de/).
Änderungen am Netzwerkformat erhöhen zusätzlich die Protokollversion (siehe `docs/PROTOCOL.md`).

## [Unreleased]

### Hinzugefügt
- **PS5: Spielerposition aus GTA VI** (PPSA38500, nur Version 01.002.001): Der Payload liest die Position des lokalen Spielers (nur lesend) und sendet sie an den Server. Adressen stehen in `client/platforms/ps5/gta6_offsets.h`. Vor dem Lesen wird anhand eines bekannten Werts geprüft, ob genau diese Spielversion läuft; sonst wird nichts gelesen.
- Die an den Server gemeldete Spielversion kommt jetzt aus der erkannten Spielversion (`ps5_game_version()`, 0 solange das Spiel nicht läuft) statt aus einer Konstante beim Bauen.
- **Forschungs-Payload `ngm-probe`** (`client/platforms/ps5/probe/`, Port 9050): liest Spielspeicher nur lesend; Suche nach Werten, 16-Byte-ausgerichteten Positionsvektoren (Filter auf x/y) und Zeigern.
- **PC-Werkzeuge**: `tools/ngm_probe.py` (Payloads senden, Speicher lesen und sichern, Suchläufe) und `tools/ngm_ptrchain.py` (Suche nach Zeigerketten).
- **Analyse-Notizen** `docs/research/PPSA38500.md`.
- Analyse-Notizen: maßgebliche Spielerposition gefunden. Zeiger in `0x0E0DBCB0`, Position gepackt bei `+0x70` (Sektor × 32 + lokal), mit Schreibtest belegt.
- Analyse-Notizen: Objekt-Pool mit vtable `0x0A78A448` (Aufbau aus dem Code und live geprüft). Ob es Figuren sind, ist noch offen. Jede Angabe ist jetzt als [bewiesen] oder [Hypothese] markiert.
- **CI**: PS5-Payloads werden mit dem ps5-payload-sdk gebaut.
- **`ngm-probe` 2**: kann jetzt auch in den Spielspeicher schreiben (`write`, `writebin`), Speicherrechte ändern (`protect`), Funktionen im Spiel aufrufen (`call`, bis zu 12 Ganzzahl- und 8 Float-Argumente, Zeitlimit 10 s), Systemaufrufe im Spielprozess ausführen (`syscall`) und dort Speicher anlegen (`alloc`). Neu sind außerdem: Symbole auflösen (`dlsym`), Byte-Muster mit Platzhaltern suchen (`find`), Threads und Register anzeigen (`threads`, `regs`), Bildschirm-Meldungen (`notify`) und `help`. `tools/ngm_probe.py` hat dafür `upload` und `help` bekommen.

### Geändert
- `ngm-probe`: neuer Befehl `bp` (Haltepunkt). Er wartet, bis das Spiel eine Code-Adresse ausführt, und meldet dann Register, Aufrufkette und Stack dieses Threads. Danach stellt er den Code wieder her und lässt das Spiel weiterlaufen. Treffen mehrere Threads gleichzeitig auf den Haltepunkt, werden die Nachzügler zurückgesetzt und ihre Signale abgefangen. (Beim ersten Versuch ohne diesen Schutz ist das Spiel beim 5. Treffer beendet worden; die genaue Ursache ist nicht bewiesen.)
- `ngm-probe` bedient jede Verbindung in einem eigenen Thread mit Sende-Zeitlimit und ignoriert SIGPIPE. Eine abgebrochene oder hängende Verbindung blockiert den Payload nicht mehr.
- PS5-Build mit `-std=gnu99` und `-DNGM_PS5=1`; libm kommt aus der SDK-libc, eine SDK-Header-Warnung ist abgeschaltet.
- Shell-Skripte mit LF-Zeilenenden und Ausführungsrecht (`.gitattributes`); URLs zeigen auf `skbenni/NextGenM`.

### Getestet
- Live: Die PS5 ist dem Testserver beigetreten, der PC-Testclient (`ngm-sim`) sah sie an der richtigen Stelle.

### Bekannte Einschränkungen
- Im 3-Minuten-Mitschnitt änderte sich die Position nicht; ob die Adresse der Bewegung immer folgt (und nach einem Neustart des Spiels gleich bleibt), ist noch nicht bestätigt.
- Blickrichtung wird aus der Laufrichtung berechnet; die Figur im Speicher hat noch keine stabile Zeigerkette.
- Mitspieler-Figuren, Fahrzeuge und der Menüpunkt „Online Modus“ im Spiel fehlen weiterhin; verbunden wird per `autoconnect.txt`.

## [0.1.0] – 2026-12-13

Erstes Fundament: Server, Protokoll und Client-Kern.

### Hinzugefügt
- **Protokoll v1** (UDP, little-endian, max. 1200 Byte/Paket) mit Plattform-Feld (PS5, Xbox Series, PC) für späteres Crossplay; Spezifikation in `docs/PROTOCOL.md`.
- **Rust-Crate `ngm-protocol`**: Kodieren/Dekodieren aller Pakete, Grenzen, Namens- und Wertprüfung.
- **Server `ngm-server`**:
  - Beitreten mit Session-Token, Wiederholung verlorener WELCOME-Pakete, Ablehnung mit Grund (voll, Version, Plattform, Name).
  - Positionsabgleich mit einstellbarer Tickrate (Standard 20/s), aufgeteilt auf mehrere Pakete bei vielen Spielern.
  - Spielerliste (ROSTER) bei Beitritt und alle 2 s, Austritt/Timeout-Meldungen.
  - Serverlisten-Abfrage (QUERY/INFO): Name, Beschreibung, Spieler, Ping, Plattformen.
  - Schutz: Token + Adressbindung, Sequenznummern, Wertebereiche, Ratenbegrenzung unauthentifizierter Pakete.
  - TOML-Konfiguration mit Prüfung, sauberes Beenden (Spieler werden informiert), Logs ohne Farbcodes unter systemd.
- **Ubuntu-Installation** `deploy/install.sh` (Release-Download mit SHA-256-Prüfung oder Bau aus Quellcode), gehärteter systemd-Dienst, ufw-Regel; `Dockerfile`.
- **C-Client-Kern** (`client/core`, C99): Protokoll, nicht-blockierendes UDP (POSIX/Winsock, IPv4/IPv6, DNS), Sitzungs-Client mit Mitspieler-Verwaltung, Serverliste (IP oder Domain, speichern/laden, Status-Abfrage), Menü-Logik „Online Modus“.
- **Spiel-Schnittstelle** `ngm_game.h` – die einzige Stelle, die pro Plattform implementiert werden muss.
- **PS5-Payload-Gerüst** (`client/platforms/ps5`): Netzwerk-Thread, `/data/nextgenm/`-Konfiguration, Auto-Connect zum Testen; Spiel-Hooks als sichere Platzhalter.
- **Desktop-Simulator** `ngm-sim` (query/join/menu) als Testclient und Referenz-Implementierung.
- **Tests**: Rust-Unit- und UDP-Integrationstests, C-Unit-Tests, Interop-Test (Rust-Server + C-Clients mit PS5- und PC-Kennung).
- **CI** (GitHub Actions, Ubuntu): Format, Clippy, Tests, Interop, PS5-Syntaxprüfung, shellcheck. **Release-Workflow** für Linux x86_64 und ARM64.

### Bekannte Einschränkungen
- Die PS5-Spiel-Hooks (Menüeintrag, Spielerposition, Mitspieler-Figuren) fehlen noch – dafür werden Adressen der konkreten Spielversion benötigt.
- Der PS5-Payload wurde noch nicht mit dem SDK gebaut und nicht auf einer Konsole ausgeführt.
- Keine Verschlüsselung (geplant für Protokoll v2).

[Unreleased]: https://github.com/skbenni/NextGenM/compare/v0.1.0...HEAD
[0.1.0]: https://github.com/skbenni/NextGenM/releases/tag/v0.1.0

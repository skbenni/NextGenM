# NextGenM

**Eine offene Multiplayer-Plattform für GTA VI – im Stil von FiveM.**
Jeder kann einen eigenen Server (z. B. auf einem Ubuntu-VPS) betreiben; Spieler treten über „Online Modus“ im Hauptmenü bei und sind gemeinsam in derselben Welt.

> Inoffizielles Community-Projekt. Nicht mit Rockstar Games oder Take-Two Interactive verbunden.
> Es werden keine Spieldateien verbreitet. Du brauchst eine eigene, legal erworbene Kopie des Spiels.

## Stand (v0.1.0 – Fundament)

| Baustein | Status |
|---|---|
| Netzwerkprotokoll v1 (UDP, plattformneutral) | ✅ fertig, dokumentiert ([docs/PROTOCOL.md](docs/PROTOCOL.md)) |
| Server `ngm-server` (Rust) – Lobby, Positionsabgleich, Serverliste, Timeouts | ✅ fertig, getestet |
| Installation auf Ubuntu (systemd), Docker | ✅ |
| Client-Kern (C) – Verbinden, Mitspieler-Sync, Serverliste per IP/Domain, Menü „Online Modus“ | ✅ fertig, getestet |
| Desktop-Simulator (Testclient ohne Spiel) | ✅ |
| PS5-Payload – Netzwerk-Thread, Konfiguration, Auto-Connect | 🟡 geschrieben, noch nicht auf Konsole getestet |
| PS5-Spiel-Hooks – Menüeintrag, Spieler lesen, Mitspieler anzeigen | ❌ offen (braucht Reverse Engineering der Spielversion) |
| Xbox / PC | 🔜 vorbereitet (gleiches Protokoll, gleicher Client-Kern) |

Was im Spiel aktuell möglich sein soll: Server beitreten und die anderen Spieler sehen – noch keine weiteren Aktionen (bewusst, siehe Roadmap).

## Server installieren (Ubuntu / Debian)

```sh
curl -fsSL https://raw.githubusercontent.com/testaccount2109/NextGenM/main/deploy/install.sh | sudo bash
```

Das Skript installiert `ngm-server` nach `/opt/nextgenm`, legt `/etc/nextgenm/server.toml` an, richtet den systemd-Dienst `nextgenm` ein und öffnet UDP-Port **27450** in `ufw` (falls aktiv). Gibt es noch kein Release, baut es aus dem Quellcode.

```sh
sudo nano /etc/nextgenm/server.toml     # Name, Beschreibung, max. Spieler …
sudo systemctl restart nextgenm
journalctl -u nextgenm -f               # Logs
```

Läuft der Server zu Hause hinter einem Router: **UDP 27450** weiterleiten.

**Docker:**

```sh
docker build -t nextgenm .
docker run -d --name nextgenm -p 27450:27450/udp nextgenm
```

**Von Hand:**

```sh
cargo build --release -p ngm-server
./target/release/ngm-server --print-config > server.toml
./target/release/ngm-server --config server.toml
```

## Im Spiel (Ziel-Ablauf)

1. Hauptmenü → **Online Modus**
2. **+ Server hinzufügen** → IP oder Domain eingeben (`203.0.113.5`, `play.example.com:27450`, `[2001:db8::1]:27450`)
3. Die Liste zeigt Name, Spieler und Ping jedes Servers → Server wählen → beitreten
4. Im Pausemenü unter **Online Modus**: Mitspielerzahl, Ping, **Server verlassen**

Die Menülogik dafür ist fertig (`client/core/src/ngm_menu.c`) und lässt sich ohne Konsole ausprobieren:

```sh
cmake -S client -B client/build && cmake --build client/build
./client/build/ngm-sim menu 127.0.0.1 Tester            # Menü-Durchlauf
./client/build/ngm-sim join 127.0.0.1 Lucia --platform ps5
./client/build/ngm-sim query play.example.com
```

## Aufbau

```
protocol/            Rust: Protokoll (encode/decode)       ─┐ identisches Format,
client/core/         C: Protokoll, Client, Serverliste, Menü ─┘ in CI gegeneinander getestet
server/              Rust: ngm-server
client/platforms/
  ps5/               PS5-Payload (ps5-payload-sdk)
  desktop-sim/       Testclient / Referenz-Implementierung der Spiel-Schnittstelle
deploy/              install.sh, systemd-Dienst, Beispielkonfiguration
docs/                Protokoll, Architektur & Crossplay
```

Details und der Weg zu Xbox/PC-Crossplay: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## Entwicklung

```sh
cargo test --all                                   # Protokoll + Server
cmake -S client -B client/build && cmake --build client/build && ctest --test-dir client/build
scripts/interop-test.sh target/release/ngm-server client/build/ngm-sim   # Server + C-Clients
```

Alle Änderungen stehen in [CHANGELOG.md](CHANGELOG.md).

## Lizenz

MIT – siehe [LICENSE](LICENSE).

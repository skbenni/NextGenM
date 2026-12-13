# NextGenM Netzwerkprotokoll – Version 1

Transport: **UDP**, Standard-Port **27450**. Ein Datagramm = ein Paket.
Alle Ganzzahlen sind **little-endian**, Gleitkommazahlen sind IEEE-754 `f32` little-endian.
Pakete sollten 1200 Byte nicht überschreiten (sicher unter jeder üblichen MTU).

Die Referenz-Implementierungen sind:

- Rust: `protocol/src/lib.rs` (vom Server verwendet)
- C: `client/core/src/ngm_protocol.c` (vom Client verwendet, PS5/Xbox/PC)

Beide werden in CI gegeneinander getestet. Änderungen am Format **müssen** `PROTOCOL_VERSION` erhöhen.

## Grundtypen

| Typ | Größe | Beschreibung |
|---|---|---|
| `u8/u16/u32` | 1/2/4 | vorzeichenlos, LE |
| `f32` | 4 | IEEE-754, LE; muss endlich sein |
| `str` | 1 + n | `u8` Länge, dann `n` Byte UTF-8 |
| `PlayerState` | 29 | `f32 x, y, z, heading, vx, vy, vz` + `u8 flags` |

`PlayerState.flags`: Bit 0 = im Fahrzeug, Bit 1 = rennt, Bit 2 = springt, Rest reserviert (0).
Koordinaten sind Weltkoordinaten des Spiels. Da alle Plattformen dieselbe Spielwelt haben, sind sie plattformübergreifend gleich – das ist die Grundlage für Crossplay.

## Kopf (4 Byte, jedes Paket)

```
u8 'N'  u8 'G'  u8 version (=1)  u8 type
```

Pakete mit falscher Magie werden stillschweigend verworfen.

## Plattformen

| Wert | Plattform |
|---|---|
| 0 | unbekannt |
| 1 | PS5 |
| 2 | Xbox Series |
| 3 | PC |

`platform_mask` ist ein Bitfeld `1 << platform`.

## Pakettypen

| Typ | Richtung | Name | Inhalt |
|---|---|---|---|
| 0x01 | C→S | HELLO | `u8 platform, u32 game_version, u32 client_nonce, str name` |
| 0x02 | S→C | WELCOME | `u32 client_nonce, u16 player_id, u32 session_token, u16 tick_rate, u16 max_players, str server_name` |
| 0x03 | S→C | REJECT | `u32 client_nonce, u8 reason, str message` |
| 0x10 | C→S | STATE | `u32 session_token, u32 seq, PlayerState` |
| 0x11 | S→C | SNAPSHOT | `u32 server_tick, u8 count, count × (u16 player_id, PlayerState)` |
| 0x12 | S→C | ROSTER | `u8 count, count × (u16 player_id, u8 platform, str name)` |
| 0x13 | S→C | PLAYER_LEFT | `u16 player_id, u8 reason` |
| 0x20 | C→S | PING | `u32 session_token, u32 ping_id` |
| 0x21 | S→C | PONG | `u32 ping_id` |
| 0x30 | C→S | BYE | `u32 session_token` |
| 0x31 | S→C | KICK | `u8 reason, str message` |
| 0x40 | C→S | QUERY | `u32 nonce` |
| 0x41 | S→C | INFO | `u32 nonce, u16 players, u16 max_players, u32 game_version, u8 platform_mask, str name, str description` |

### Ablauf

1. **Serverliste:** Der Client schickt `QUERY` an jeden gespeicherten Server und zeigt `INFO` (Name, Spieler, Ping) an. Dafür ist keine Sitzung nötig.
2. **Beitreten:** Der Client schickt `HELLO` (wiederholt alle 500 ms, höchstens 10-mal), bis `WELCOME` oder `REJECT` mit derselben `client_nonce` kommt. Ein doppeltes `HELLO` von derselben Adresse mit derselben Nonce bekommt dasselbe `WELCOME` (falls das erste verloren ging).
3. **Im Spiel:** Der Client schickt `STATE` mit steigender `seq` (empfohlen 20/s). Der Server verwirft `STATE` mit falschem Token, mit `seq` ≤ der letzten `seq` oder mit ungültigen Werten.
   Der Server schickt jedem Client im Takt `tick_rate` ein `SNAPSHOT` mit allen **anderen** Spielern (bei vielen Spielern auf mehrere Pakete verteilt, max. 32 Einträge pro Paket).
4. **Spielerliste:** `ROSTER` wird bei jedem Beitritt sowie alle 2 s an alle geschickt (max. 16 Einträge pro Paket, mehrere Pakete möglich). Die Liste ist **additiv**; Spieler verschwinden nur durch `PLAYER_LEFT` oder wenn sie 5 s in keinem `SNAPSHOT` vorkamen. So schadet ein verlorenes Paket nicht dauerhaft.
5. **Verbindung halten:** Ein Client, von dem 10 s lang kein gültiges Paket kam, wird entfernt (`PLAYER_LEFT` mit Grund 1). `PING`/`PONG` dient zur Latenzmessung und als Lebenszeichen.
6. **Verlassen:** `BYE`. Der Server entfernt den Spieler und schickt `PLAYER_LEFT` (Grund 0).

### REJECT-Gründe

| Wert | Bedeutung |
|---|---|
| 1 | Server voll |
| 2 | Protokollversion passt nicht (Kopf-`version` enthält die Version des Servers) |
| 3 | Spielversion passt nicht |
| 4 | Plattform auf diesem Server nicht erlaubt |
| 5 | Ungültiger Name |

### PLAYER_LEFT / KICK-Gründe

| Wert | Bedeutung |
|---|---|
| 0 | Verlassen |
| 1 | Zeitüberschreitung |
| 2 | Vom Server entfernt |
| 3 | Server fährt herunter |

### Grenzen

- Name: 1–32 Byte UTF-8, keine Steuerzeichen.
- Koordinaten: |x|, |y|, |z| < 100 000; Geschwindigkeit |v| < 1 000.
- `game_version = 0` beim Server bedeutet „jede Spielversion erlaubt“.

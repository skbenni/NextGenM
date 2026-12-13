# NextGenM – PS5-Client (Payload)

Lädt NextGenM als Payload auf einer gejailbreakten PS5, während GTA VI läuft.

## Stand

| Teil | Status |
|---|---|
| Netzwerk, Serverliste, Menü-Logik (`client/core`) | fertig, getestet (Desktop + CI) |
| Payload-Start, Netzwerk-Thread, `autoconnect.txt` | geschrieben, **noch nicht auf Konsole getestet** |
| Spiel-Hooks (`game_ps5.c`) | **fehlen** – braucht Reverse Engineering der Spielversion |

Ohne Spiel-Hooks verbindet sich der Payload schon mit einem Server (über
`autoconnect.txt`), sendet aber keine Position und zeigt niemanden an. Die
Stubs fassen kein Spiel-Speicher an und sind daher ungefährlich.

## Bauen

Benötigt das [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk) (Linux).

```sh
export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
make
make test PS5_HOST=<ip-der-ps5>     # an den Payload-Loader (Port 9021) senden
```

## Dateien auf der Konsole

Unter `/data/nextgenm/`:

| Datei | Inhalt |
|---|---|
| `name.txt` | Spielername (1–32 Zeichen), sonst `PS5-Spieler` |
| `servers.txt` | gespeicherte Server, eine Adresse pro Zeile (wird vom Menü verwaltet) |
| `autoconnect.txt` | optional: beim Start direkt mit dieser Adresse verbinden (Test ohne Hooks) |

## Was für die fertige Mod noch fehlt

Alles in `game_ps5.c`, für **eine** bestimmte Spielversion (`NGM_PS5_GAME_VERSION`):

1. **Lokalen Spieler lesen**: Position, Blickrichtung, Geschwindigkeit, Flags.
2. **Mitspieler darstellen**: Figur (Ped) erzeugen, KI aus, pro Spieler-ID merken; bewegen (zwischen Updates interpolieren); löschen.
3. **Menü**: Eintrag „Online Modus“ im Hauptmenü, `ngm_menu_view` zeichnen, Tasten weiterleiten, Systemtastatur für die Adresse öffnen.
4. **Threading**: Spielfunktionen nur im Spiel-Thread aufrufen; der Netzwerk-Thread reicht Arbeit über eine Warteschlange weiter (`ps5_game_poll`).
5. **Benachrichtigungen**: `ps5_notify` → System-Toast (siehe SDK-Beispiel `samples/notify`).

Die Schnittstelle dafür ist `client/core/include/ngm_game.h`. Der Desktop-Simulator
(`client/platforms/desktop-sim`) zeigt eine vollständige Beispiel-Implementierung.

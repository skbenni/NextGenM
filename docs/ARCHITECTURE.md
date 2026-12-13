# Architektur

```
            ┌──────────────── Spielkonsole / PC ────────────────┐
            │  Spiel (GTA VI)                                   │
            │     ▲  Spiel-Hooks (pro Plattform & Spielversion) │
            │     │  ngm_game_api / ngm_menu_view               │
            │  ┌──┴───────────────────────────────┐             │
            │  │ client/core (C, plattformneutral) │             │
            │  │  Menü · Serverliste · Client      │             │
            │  │  Protokoll · UDP (ngm_net)        │             │
            │  └──────────────┬───────────────────┘             │
            └─────────────────┼─────────────────────────────────┘
                              │ UDP, Protokoll v1
                    ┌─────────┴─────────┐
                    │ ngm-server (Rust) │  ← läuft auf jedem Linux-Server
                    │  Lobby · Sync     │
                    └───────────────────┘
```

## Grundsätze

1. **Der Server kennt keine Plattform-Details.** Er verwaltet Spieler und leitet Zustände weiter. Ob ein Spieler auf PS5, Xbox oder PC spielt, ist nur ein Feld (`platform`) – für Anzeige und die Server-Einstellung `allowed_platforms`.
2. **Ein Client-Kern für alle Plattformen.** `client/core` ist portables C99 ohne Abhängigkeiten außer BSD-Sockets (bzw. Winsock). Es kompiliert mit dem PS5-Payload-SDK, mit MSVC/MinGW (PC, Xbox GDK) und mit gcc/clang (Linux, CI).
3. **Alles Spielabhängige liegt hinter einer schmalen Schnittstelle** (`client/core/include/ngm_game.h`): lokalen Spieler lesen, Mitspieler erzeugen/bewegen/löschen, Hinweis anzeigen. Das Menü liefert nur ein „View-Model“ (`ngm_menu_view`); zeichnen tut die Plattform.
4. **Ein Protokoll, versioniert.** Jedes Paket trägt die Protokollversion. Abweichende Clients bekommen eine klare Fehlermeldung statt eines kaputten Spiels.
5. **Gleiche Welt = gleiche Spielversion.** `game_version` im HELLO und in der Serverkonfiguration verhindert, dass Spieler mit unterschiedlichen Patches zusammenkommen.

## Crossplay – was später zu tun ist

Für eine neue Plattform (z. B. Xbox Series oder PC):

1. Ordner `client/platforms/<plattform>/` anlegen.
2. `ngm_game_api` für diese Plattform implementieren (Vorlage: `desktop-sim/main.c`, Gerüst: `ps5/game_ps5.c`).
3. Menü-Hooks: Eintrag „Online Modus“, `ngm_menu_view` zeichnen, Tasten an `ngm_menu_input` weitergeben.
4. `cfg.platform` auf `NGM_PLATFORM_XBOX_SERIES` bzw. `NGM_PLATFORM_PC` setzen.
5. Fertig – Server und Protokoll bleiben unverändert. Server-Betreiber steuern über `allowed_platforms`, ob gemischt gespielt wird.

Wichtig für echtes Crossplay: Alle Plattformen müssen **dieselbe Spielversion** (gleicher Inhalt, gleiche Koordinaten, gleiche Modelle) haben. Die Positionsdaten sind Weltkoordinaten und damit plattformunabhängig.

## Threading auf der Konsole

- **Netzwerk-Thread** (Payload `main.c`): `ngm_menu_update` alle 10 ms – UDP, Serverliste, Menü-Zustand.
- **Spiel-Thread** (Hooks): liest Tasten, zeichnet das Menü, erzeugt/bewegt Figuren.
- Übergabe zwischen beiden über eine Warteschlange (`ps5_game_poll`). Spielfunktionen dürfen nie aus dem Netzwerk-Thread aufgerufen werden.

## Sicherheit

- Server prüft jedes Paket: Länge, Magie, Version, Token (Sitzung an IP:Port gebunden), Sequenznummer, endliche Werte im erlaubten Bereich, Namen.
- Unauthentifizierte Pakete (QUERY/HELLO) sind pro IP begrenzt (10/s), damit der Server nicht als UDP-Verstärker missbraucht werden kann.
- Der Client verwirft Pakete, die nicht vom verbundenen Server stammen, und alle ungültigen Pakete.
- Die Session-Tokens schützen vor gefälschten Absendern, ersetzen aber keine Verschlüsselung. Für spätere Funktionen (Chat, Konten, Wirtschaft) ist eine verschlüsselte Sitzung vorgesehen (Protokoll v2).

## Roadmap

1. **Jetzt (v0.1):** Beitreten, gegenseitig sehen.
2. Spiel-Hooks PS5 für eine Spielversion; Interpolation der Mitspieler.
3. Fahrzeuge synchronisieren, Animationen/Zustände.
4. Server-Skripte (Lua-Ressourcen wie bei FiveM), Chat, Admin-Befehle (kick/ban).
5. Xbox- und PC-Port → Crossplay.
6. Verschlüsselte Sitzungen, Konten, Server-Browser (Master-Server).

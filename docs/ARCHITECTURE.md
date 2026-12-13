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

## Threading auf der PS5: Ist-Zustand und Ziel

### Ist-Zustand (Code in diesem Branch)

- `main.c` betreibt eine Payload-Hauptschleife. Sie ruft alle 10 ms `ps5_game_poll()` und `ngm_menu_update()` auf.
- `ngm_menu_update()` ruft synchron `ngm_client_update()` auf.
- Der Client verarbeitet UDP-Pakete und ruft dabei synchron die Funktionen aus `ngm_game_api` auf: `remote_spawn`, `remote_update`, `remote_despawn`, `get_local_state` und `notify`.
- Damit laufen Netzwerkverarbeitung und Game-API-Callbacks derzeit im selben Payload-Ausführungskontext. Es gibt im aktuellen PS5-Port weder einen separaten Netzwerkthread noch eine implementierte Übergabewarteschlange.
- `ps5_game_poll()` ist momentan nur ein Stub. Es ist kein Game-Thread-Hook und macht den Aufrufer nicht zum GTA-VI-Hauptthread.

Die frühere Beschreibung einer bereits vorhandenen Netzwerk-/Game-Thread-Trennung war falsch und wurde korrigiert. Die aktuellen Game-Callbacks sind Platzhalter; echte Spielobjekte dürfen noch nicht darüber manipuliert werden.

### Zielarchitektur vor echten In-Game-Objekten

1. Der Netzwerk-Worker übernimmt UDP, Protokoll, Timeouts und Serverzustand.
2. Der GTA-VI-Hauptthread wird über einen nachweislich dort ausgeführten Hook identifiziert.
3. Netzwerkereignisse werden über eine begrenzte, threadsichere Queue an den Game-Thread übergeben.
4. Der Game-Thread verarbeitet Spawn-, Update- und Despawn-Aufträge und liefert Ergebnisse/Status zurück.
5. Das Lesen des lokalen Spielerzustands erfolgt ebenfalls im Game-Thread oder über einen ausdrücklich threadsicheren Snapshot-Mechanismus.
6. Queue-Überlauf, veraltete Player-IDs, Disconnects und Spiel-Neustarts müssen definiert behandelt werden.

**Wichtig:** Diese Zielarchitektur ist noch nicht implementiert. Vor dem Einbau muss die Threading-API des PS5-Payload-SDKs und der tatsächliche Aufrufkontext des GTA-VI-Hooks geprüft werden. Keine Spiel-Funktion wird aus dem Netzwerkthread aufgerufen.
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

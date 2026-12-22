# omatranscribe: Idee und Plan

Stand: 22.12.2026. Status: Ideenaufnahme, noch nichts gebaut.

## Ziel

YouTube-Link einfügen (Video, Playlist oder Kanal), herunterladen und lokal transkribieren. Die Transkripte sind vor allem als Eingabe für KI-Modelle und Agenten gedacht.

## Anforderungen

### Eingabe und Download

- Ein Eingabefeld für Video-, Playlist- und Kanal-Links.
- Auswahl: nur Video, nur Audio, Video und Audio.
- Möglichst optimierte Formate.
- Optional Download mit den Cookies eines Browsers. Das Dropdown zeigt nur Browser mit YouTube-Anmeldung.

### Transkription

- Standardmäßig eingeschaltet, ausschließlich mit lokalen Modellen.
- Whisper und Parakeet V3 zur Auswahl, beide mit Sprechererkennung.
- Ist Transkribieren an, ist Audio automatisch angehakt und ausgegraut.

### Export

- Markdown, TXT und SRT, mehrere gleichzeitig möglich.
- Zeitstempel ein- und ausschaltbar.

## Bedienlogik

Drei Schalter statt einer Liste mit drei Modi:

| Transkript | Audio | Video | Ergebnis |
| --- | --- | --- | --- |
| an (Standard) | an, gesperrt | aus | Audiodatei und Transkript |
| an | an, gesperrt | an | Videodatei mit Ton und Transkript |
| aus | an | aus | nur Audio |
| aus | aus | an | nur Video, ohne Ton |
| aus | an | an | Videodatei mit Ton |
| aus | aus | aus | Start-Knopf gesperrt |

Wird Transkript ausgeschaltet, ist Audio wieder frei wählbar.

Bei eingeschaltetem Transkript gibt es zusätzlich "Audiodatei behalten" (Standard: an). Ausgeschaltet wird die Audiodatei nach erfolgreichem Transkribieren gelöscht. Schlägt das Transkribieren fehl, bleibt sie liegen.

## Technik (Vorschlag)

### App

Native Omarchy-App in C++ und Qt Quick, wie Omacut oder Monologue. Dazu eine Kommandozeile (`omatranscribe get <url> --json`), damit Agenten das Tool direkt aufrufen können.

### Download: yt-dlp

- Ist installiert (2026.12.12) und findet eine passende JavaScript-Laufzeit (Node 22), die YouTube-Downloads brauchen.
- Audio: Original-Opus-Spur ohne Neukodierung.
- Video: AV1, sonst VP9, sonst H.264, mit Opus in MKV, ohne Neukodierung. Standard bis 1080p, höher wählbar.
- Zusätzlich eine Option "Kompatibel": H.264 und AAC in MP4.
- Playlists und Kanäle: erst die Liste laden und anzeigen, dann auswählen und starten. Bereits Geladenes wird übersprungen, ein Abbruch lässt sich fortsetzen.

### Transkription: transcribe.cpp

Eine MIT-lizenzierte C/C++-Bibliothek, die Whisper, Parakeet, Sprechererkennung und Spracherkennungs-Vorfilter (VAD) abdeckt. Fertige Linux-Builds mit Vulkan gibt es, Python ist nicht nötig.

WhisperKit scheidet aus: Es baut auf Core ML auf und läuft nur auf Apple-Geräten. Die Whisper-Modelle selbst sind dieselben.

| Modell | Größe (Q8) | Fehlerrate Deutsch | Sprachen | Zeitstempel |
| --- | --- | --- | --- | --- |
| Parakeet V3 | 740 MB | 5,24 % | 25 | pro Token |
| Parakeet Ultra (nachtrainiertes V3) | 740 MB | 4,58 % | 25 | pro Token |
| Whisper large-v3-turbo | 886 MB | 4,54 % | 100 | pro Segment |
| Whisper large-v3 | 1,67 GB | 4,13 % | 100 | pro Segment |

Die Fehlerraten sind Herstellerangaben des Projekts (FLEURS). Auf einer AMD-Notebook-Grafik (Ryzen 4750U, Vulkan) misst das Projekt bei einem 35-Sekunden-Clip etwa 26-fache Echtzeit für Parakeet V3 und 3,7-fache für Whisper turbo. Für die RX 9060 XT liegen keine Messwerte vor.

Sprechererkennung: Nemotron 3 Diarization (109 MB), bis zu 8 Sprecher. Die Zuordnung ist mit Parakeet genauer, weil dort jedes Token einen Zeitstempel hat. Bei Whisper lässt sich nur ein ganzes Segment einem Sprecher zuordnen.

Vorschlag für den Standard: Parakeet, Whisper für andere Sprachen und schwierige Aufnahmen.

### Transkriptformat

Markdown ist das Hauptformat für KI:

```markdown
---
title: Titel des Videos
channel: Name des Kanals
url: https://youtu.be/VIDEO_ID
published: 2026-12-01
duration: "00:42:10"
language: de
model: parakeet-tdt-0.6b-v3
speakers: 2
---

## Einleitung

**Sprecher 1** [00:00:04]
Ein zusammenhängender Absatz pro Redebeitrag.

**Sprecher 2** [00:01:12]
Die Antwort als eigener Absatz.
```

- Überschriften kommen aus den YouTube-Kapiteln, falls vorhanden.
- Ein Zeitstempel pro Redebeitrag statt pro Zeile spart Tokens und bleibt zitierbar. Lange Beiträge werden in Absätze geteilt.
- TXT: derselbe Text ohne Markdown und ohne Metadaten-Block.
- SRT: immer mit Zeitstempeln, weil das Format sie verlangt. Der Schalter gilt nur für Markdown und TXT.
- Playlists und Kanäle: eine Datei pro Video und eine `index.md` mit Links.

### Browser-Cookies

- Erkennung: Die App prüft in den Cookie-Datenbanken nur, ob für youtube.com die Anmelde-Cookies existieren (`LOGIN_INFO` und eines der `SAPISID`-Cookies). Deren Werte liest sie dafür nicht.
- Cookie-Datenbanken gibt es auf diesem Rechner für Chromium, Brave (zwei Profile), Firefox und Zen. Welche davon bei YouTube angemeldet sind, wurde nicht geprüft.
- Zen ist in yt-dlp kein eigener Eintrag, sollte aber als Firefox-Profil per Pfad funktionieren.
- Standard im Dropdown: "Ohne Anmeldung".

Laut yt-dlp-Wiki liegt das Limit bei etwa 300 Videos pro Stunde ohne Konto und etwa 2000 mit Konto. Das Wiki warnt aber auch, dass das Konto vorübergehend oder dauerhaft gesperrt werden kann, und empfiehlt Pausen von 5 bis 10 Sekunden oder ein Zweitkonto. Die App sollte Pausen fest einbauen und den Hinweis beim Einschalten zeigen.

## Risiken

- transcribe.cpp ist jung (v0.6.0), die Schnittstelle kann sich ändern. Version festschreiben. Ausweichlösung: parakeet.cpp plus whisper.cpp.
- YouTube ändert regelmäßig etwas, yt-dlp muss aktuell bleiben. Deshalb das Systempaket nutzen und nicht selbst bündeln.
- Cookies aus Chromium und Brave können verschlüsselt im Schlüsselbund liegen. Dafür fehlt yt-dlp hier vermutlich `python-secretstorage`.
- YouTube tauscht Cookies in offenen Tabs regelmäßig aus, eine erkannte Anmeldung kann also trotzdem abgelaufen sein.

## Etappen

1. **Machbarkeit:** ein deutsches Video mit mehreren Sprechern über die Kommandozeile laden, mit Parakeet V3, Parakeet Ultra und Whisper turbo transkribieren, Tempo und Sprecherzuordnung auf der RX 9060 XT vergleichen. Cookies je Browser testen.
2. **Kern:** einzelnes Video, drei Schalter, Parakeet, Markdown-Export, Kommandozeile.
3. **Ausbau:** Whisper, Sprechererkennung, TXT und SRT, Zeitstempel-Schalter, Modellverwaltung.
4. **Mengen:** Playlists und Kanäle mit Auswahl, Warteschlange und Fortsetzen.
5. **Cookies:** Browser-Erkennung, Dropdown, Pausen.
6. **Feinschliff:** Theme, Sprachen, Tests, Paket.
7. **Lokale Dateien:** eigene Audio- und Videodateien transkribieren, per Dateiauswahl, Hineinziehen und Kommandozeile. Setzt nur Etappe 3 voraus und kann vorgezogen werden.

## Entscheidungen (22.12.2026)

1. Native Omarchy-App mit zusätzlicher Kommandozeile.
2. Die Audiodatei bleibt nach dem Transkribieren erhalten, abschaltbar.
3. Eigene lokale Dateien sollen später ebenfalls transkribiert werden können.
4. Name: `omatranscribe`, vorher `omawhisper`. "Omawhisper" (mohamedmansour) ist schon ein Diktier-Tool für Omarchy.

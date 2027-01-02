# omatranscribe: Idee und Plan

Stand: 1.1.2027. Status: Alle elf Etappen sind fertig.

## Ziel

YouTube-Link einfügen (Video, Playlist oder Kanal), herunterladen und lokal transkribieren. Die Transkripte sind vor allem als Eingabe für KI-Modelle und Agenten gedacht.

## Anforderungen

### Eingabe und Download

- Ein Eingabefeld für Video-, Playlist- und Kanal-Links.
- Auswahl: nur Video, nur Audio, Video und Audio.
- Möglichst optimierte Formate.
- Eigene Audio- und Videodateien, einzeln, mehrere oder ganze Ordner.
- Optional Download mit den Cookies eines Browsers. Das Dropdown zeigt nur Browser mit YouTube-Anmeldung.

### Transkription

- Standardmäßig eingeschaltet, ausschließlich mit lokalen Modellen.
- Whisper turbo (Standard) und Parakeet Ultra zur Auswahl, beide mit Sprechererkennung.
- Sprecher lassen sich umbenennen und zusammenführen.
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
- Audio: Original-Opus-Spur ohne Neukodierung, nicht die DRC-Variante mit angeglichener Lautstärke.
- Video: AV1, sonst VP9, sonst H.264, mit Opus in MKV, ohne Neukodierung. Auflösung wählbar von 720p bis zur besten, Standard ist 1080p.
- Option "Läuft auf jedem Gerät": H.264 und AAC in MP4, bei reinem Audio AAC in M4A. YouTube bietet H.264 nur bis 1080p an.
- Dasselbe Video in einer anderen Auflösung landet als eigene Datei daneben.
- Die eigene yt-dlp-Konfiguration wird nicht gelesen, weil sie Namen und Formate ändern könnte. Die JavaScript-Laufzeit gibt die App deshalb selbst an.
- Vorhandene Dateien werden wiederverwendet statt ersetzt. Ein neues Transkript bekommt einen Zähler, falls das alte bearbeitet wurde.
- Vorhandene Dateien erkennt die App an der ID im Namen, nicht am Titel: YouTube zeigt dasselbe Video mit wechselnden Titeln (beim Testen innerhalb von Minuten gesehen).

### Playlists und Kanäle

- Erst wird die Liste geladen, dann ausgewählt und gestartet. Die Liste füllt sich beim Laden: Ein Kanal mit 5.371 Videos (TED) braucht 55 s, die ersten 100 Videos sind nach 2 s da. "Stoppen" behält, was schon geladen ist.
- Ein Kanal besteht aus Videos, Live und Shorts. Angehakt sind zu Beginn nur die Videos, bei einer Playlist alle.
- Auswahl: einzeln, pro Bereich, nach Titel gefiltert, oder die ersten 10 bis 100. Kanäle beginnen mit dem neuesten Video.
- Jede Liste bekommt einen eigenen Ordner, z. B. `Blender Studio [@BlenderStudio]`, mit einer `index.md`. Er wird an der ID wiedererkannt, auch wenn die Playlist umbenannt wurde.
- Was gespeichert ist, steht nirgends extra: Der Ordner selbst ist die Liste. Fehlt etwas, wird genau das nachgeholt. Dadurch setzt ein neuer Start fort, und bei einem Kanal kommen nur neue Videos dazu.
- Ein Fehler bei einem Video hält die übrigen nicht auf. Das Video bleibt angehakt, für einen zweiten Versuch.
- Die Warteschlange hält an, wenn YouTube sperrt, das Netz fehlt, die Platte voll ist oder fünf Videos hintereinander scheitern.
- Fällt das Netz aus, nachdem schon ein Video fertig wurde, wartet sie bis zu 10 Minuten und versucht dasselbe Video alle 30 s noch einmal. War es nie da, sagt sie es nach rund 15 s.
- Pausen: Die ersten 20 Videos laufen ohne, danach beginnt höchstens alle 15 s eines (240 pro Stunde, das Limit liegt bei etwa 300).
- Während des Durchgangs zeigt das Fenster die Position in der Liste, den Anteil und die ungefähre Restzeit. Sie richtet sich nach Anzahl und Länge der übrigen Videos: Jedes zählt mit seiner Länge plus acht Minuten für Nachsehen und Herunterladen, die Geschwindigkeit ergibt sich aus den fertigen. Nachgerechnet an 49 echten Videos: Nach fünf hätte sie 27 Minuten gezeigt, gebraucht wurden 26.
- Fertige Videos bleiben an ihrem Platz, rücken ans Ende oder werden ausgeblendet. Die Wahl wird gemerkt.
- Laufende und angekündigte Livestreams sind in der Liste gesperrt. Videos nur für Mitglieder und private Videos lassen sich mit einer Anmeldung anhaken, sind es aber nicht von selbst: Eine Anmeldung ist noch keine Mitgliedschaft. Scheitern sie, zählen sie nicht zu den fünf Fehlern, nach denen die Warteschlange anhält.
- Ein Link wie `watch?v=…&list=…` meint das Video. Ein Haken macht daraus die ganze Playlist.
- In der Kommandozeile braucht eine Liste `--items 1-20` oder `--all`, damit niemand versehentlich Tausende Videos lädt. `omatranscribe list` zeigt sie vorher.

### Eigene Dateien

- Eine Datei steht überall dort, wo ein Link stehen kann. Ein Ordner verhält sich wie eine Playlist: eigene Liste, eigener Ausgabeordner, `index.md`, in der Kommandozeile `--items` oder `--all`. Unterordner gehören dazu, versteckte nicht.
- Das Original wird nur gelesen. Es gibt nur ein Transkript zu speichern, deshalb verschwinden die Schalter für Audio und Video, sobald eine Datei im Feld steht. Beim Hineinziehen meldet die App dem Dateimanager immer "kopieren", nie "verschieben".
- Transkripte landen im gewählten Ordner wie alle anderen, nicht neben der Datei.
- Wiedererkannt wird eine Datei an ihrem Inhalt: Größe und 16 über die Datei verteilte Stücke von 64 KB ergeben zehn Zeichen im Dateinamen. Umbenennen und Verschieben ändert daran nichts, und auch große Filme sind sofort geprüft.
- Der Titel ist der Dateiname, nicht der Titel aus den Metadaten: Der ist oft leer oder falsch. Kapitel (Hörbücher, Podcasts) werden zu Überschriften. Die Sprache wird erkannt, weil die Angabe in den Dateien häufig nur ein Vorgabewert ist.
- Pausen zwischen den Dateien gibt es nicht, und kaputte Dateien halten die Liste nicht an.
- Langer Test: Eine Aufnahme von 10 Stunden braucht mit Whisper und Sprechererkennung knapp 11 Minuten und höchstens 2,1 GB Arbeitsspeicher. Die Grafikkarte war dabei nicht frei, nebenher lief ein anderer Durchgang.
- Kein Eintrag als Programm für Audio- und Videodateien: Für manche Typen ist unter Omarchy keines festgelegt (`.opus`), dort würde die App sonst ungefragt zum Standard.

### Transkription: transcribe.cpp

Eine MIT-lizenzierte C/C++-Bibliothek, die Whisper, Parakeet, Sprechererkennung und Spracherkennungs-Vorfilter (VAD) abdeckt. Fertige Linux-Builds mit Vulkan gibt es, Python ist nicht nötig.

WhisperKit scheidet aus: Es baut auf Core ML auf und läuft nur auf Apple-Geräten. Die Whisper-Modelle selbst sind dieselben.

| Modell | Größe (Q8) | Fehlerrate Deutsch | Sprachen | Zeitstempel |
| --- | --- | --- | --- | --- |
| Parakeet V3 | 740 MB | 5,24 % | 25 | pro Token |
| Parakeet Ultra (nachtrainiertes V3) | 740 MB | 4,58 % | 25 | pro Token |
| Whisper large-v3-turbo | 886 MB | 4,54 % | 100 | pro Segment |
| Whisper large-v3 | 1,67 GB | 4,13 % | 100 | pro Segment |

Die Fehlerraten sind Angaben des Projekts (FLEURS, kurze vorgelesene Sätze).

Eigene Messung auf der RX 9060 XT mit einer deutschen Talkshow (21:42, drei Personen, viel Durcheinanderreden):

| Modell | Dauer | Zusätzlicher Grafikspeicher | Wörter | Ergebnis |
| --- | --- | --- | --- | --- |
| Whisper turbo | 16 s | 1,1 GB | 3.702 | am vollständigsten, am besten lesbar |
| Parakeet Ultra | 8 s | 1,3 GB | 3.585 | gut, lässt beim Durcheinanderreden mehr weg |
| Parakeet V3 | 5 s | 6,4 GB | 2.228 | unbrauchbar, rutscht ins Englische |

- Standard ist Whisper turbo, Parakeet Ultra ist die schnelle Alternative. Parakeet V3 entfällt.
- Der Fehler von V3 tritt auch auf der CPU und in 30-Sekunden-Stücken auf. Ob er am Modell oder an transcribe.cpp liegt, ist offen.
- Die Texte von Whisper turbo und Parakeet Ultra weichen in 8,6 % der Wörter voneinander ab, meist wenn mehrere gleichzeitig reden.
- Grenzen der Messung: ein Video, kein geprüftes Referenztranskript.

Sprechererkennung: Nemotron 3 Diarization (109 MB), bis zu 8 Sprecher.

- Dauer für dasselbe Gespräch: 2 s auf der Grafikkarte, 18 s auf der CPU.
- Whisper liefert Zeitstempel nur pro Segment, Parakeet pro Token. Bei 96 % der übereinstimmenden Wörter kommt trotzdem derselbe Sprecher heraus.
- Eine Person wurde auf zwei Sprecher aufgeteilt, vermutlich durch einen alten Einspieler mit anderem Klang. Deshalb braucht die App das Zusammenführen von Sprechern.
- Zuordnung: Ein Satz gehört einem Sprecher. Mitten im Satz wechselt er nur, wenn beide mindestens fünf Wörter und 1,5 Sekunden lang reden. Damit stimmen Whisper und Parakeet bei 99,0 % der gemeinsamen Wörter überein (Zuordnung pro Wort oder Segment: 96,6 %), und Beiträge aus ein oder zwei verirrten Wörtern verschwinden.
- Hört das Modell nur eine Stimme, bleibt das Transkript ohne Sprechernamen.
- Umbenennen und Zusammenführen ändert die fertigen Dateien direkt, ohne Zusatzdatei. So bleiben eigene Änderungen erhalten, und es geht auch später noch mit `omatranscribe speakers`. Gleicher Name heißt zusammengeführt.
- Bei Listen öffnet "Sprecher" neben jedem fertigen Video mit mehreren Stimmen dasselbe Formular, auch während des Durchgangs. Die Stimmen liest die App aus der Markdown-Datei.
- Der Name der Hauptstimme lässt sich auf Knopfdruck in alle fertigen Transkripte der Liste übernehmen (`omatranscribe speakers *.md --main NAME`). Hauptstimme ist, wer mindestens doppelt so viel sagt wie jeder andere. Wer schon einen Namen hat, behält ihn. Bei einem Kanal mit einem Gastgeber traf das auf 21 von 23 Transkripten mit mehreren Stimmen zu. Ob es wirklich dieselbe Person ist, prüft die App nicht.
- Langer Test: 2:10 Stunden Audio mit Parakeet und Sprechererkennung brauchen 76 s und 524 MB Arbeitsspeicher.

Die Engine meldet keinen Fortschritt. Die App teilt das Audio deshalb an leisen Stellen in Stücke von etwa drei Minuten. Die Qualität leidet nicht: Die Abweichung zu Parakeet Ultra ist mit 8,6 % dieselbe wie am Stück.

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
model: whisper-large-v3-turbo
speakers:
  - "Sprecher 1"
  - "Sprecher 2"
---

## Einleitung

**Sprecher 1** [00:00:04]
Ein zusammenhängender Absatz pro Redebeitrag.

**Sprecher 2** [00:01:12]
Die Antwort als eigener Absatz.
```

- Überschriften kommen aus den YouTube-Kapiteln, falls vorhanden.
- Ein Zeitstempel pro Redebeitrag statt pro Zeile spart Tokens und bleibt zitierbar. Lange Beiträge werden in Absätze geteilt, jeder mit eigenem Zeitstempel. Nach einer Überschrift wird der Sprecher erneut genannt.
- Ohne Sprechererkennung beginnt jeder Absatz mit seinem Zeitstempel. Absätze enden an Satzenden, nach Pausen oder ab etwa 400 Zeichen.
- TXT: derselbe Text ohne Markdown und ohne Metadaten-Block, Sprecher als `Sprecher 1: …`.
- SRT: höchstens 84 Zeichen und 7 Sekunden pro Untertitel, der Sprecher steht nur beim Wechsel davor. Immer mit Zeitstempeln, weil das Format sie verlangt. Der Schalter gilt nur für Markdown und TXT.
- Playlists und Kanäle: eine Datei pro Video und eine `index.md` mit Titel, Datum und Dauer in der Reihenfolge der Liste. Sie wird nach jedem Lauf neu geschrieben und enthält alle Transkripte im Ordner, auch die aus früheren Läufen.

### Aussehen und Sprachen

- Das Fenster folgt Theme, Ecken und Sprache von Omarchy, auch während es offen ist.
- Einige der 24 Themes haben Farben, die als Text kaum lesbar sind: Gelb auf Catppuccin Latte kommt auf ein Kontrastverhältnis von 2:1, Rot auf Miasma ebenso. Die App dunkelt solche Farben für Text ab oder hellt sie auf, gerade so weit, dass 4,5:1 erreicht sind.
- Übersetzt sind Englisch und Deutsch. Die übrigen 48 Sprachen von Omarchy brauchen je eine Datei mit rund 150 Texten. Die Anordnung von rechts nach links funktioniert.

### Paket

- Das Rezept liegt in `package/PKGBUILD`. Es baut das letzte Release und ist zugleich die Liste der Abhängigkeiten für die Tests auf GitHub.
- `bin/package` baut stattdessen den letzten Commit.
- Seit dem 25.12.2026 ist das Repo öffentlich, zuerst mit v0.8.0. Bei Omarchy ist das Paket als [omarchy-pkgs #6683](https://github.com/omacom/omarchy-pkgs/pull/6683) eingereicht. Nach der Aufnahme verfolgt Omarchy neue Releases selbst.
- transcribe.cpp wird als fertiger Build in `/usr/lib/omatranscribe` mitgeliefert, die Modelle nicht.

### Browser-Cookies

- Das Dropdown neben dem Link zeigt die Browser-Profile mit YouTube-Anmeldung. Standard ist "Ohne Anmeldung". Die Wahl wird nicht gemerkt, damit das Konto nie unbeabsichtigt benutzt wird.
- Gesucht wird erst, wenn das Dropdown aufgeht oder `--browser` benutzt wird. Die App prüft nur, ob die Anmelde-Cookies existieren und nicht abgelaufen sind (`LOGIN_INFO` und eines der `SAPISID`-Cookies). Deren Werte liest sie nicht.
- Unterstützt: Firefox, Zen, LibreWolf, Chromium, Chrome, Brave, Brave Origin, Edge und Vivaldi. Mit echter Anmeldung getestet sind Firefox und Brave, die übrigen nur mit nachgestellten Profilen.
- Beim Auswählen fragt die App YouTube einmal, ob die Anmeldung gilt (1 bis 2 s). Sie ruft dazu die Liste der positiv bewerteten Videos auf, ohne ein Video daraus anzufordern: Ohne gültige Anmeldung schlägt das fehl, der Exit-Code genügt also als Beweis.
- yt-dlp lädt ohne Anmeldung weiter, wenn es die Cookies nicht lesen kann oder YouTube sie nicht mehr annimmt, und warnt höchstens. Die App bricht dann ab und nennt den Grund.
- Scheitert etwas, das eine Anmeldung braucht, weist die App darauf hin. YouTube selbst behauptet bei privaten Listen, es gebe sie nicht.
- Die Cookies gehen nur an YouTube, bei Links zu anderen Seiten bleiben sie außen vor.
- Brave, Chromium und Verwandte verschlüsseln ihre Cookies mit einem Schlüssel aus dem Schlüsselbund. yt-dlp braucht dafür `python-secretstorage` und die ausdrückliche Angabe `brave+gnomekeyring:<Profilpfad>`, weil es den Schlüsselbund unter Hyprland nicht von selbst erkennt.
- yt-dlp kopiert die Cookie-Datenbank kurz nach `/tmp`. Mit SIGTERM gestoppt ließ es die Kopie in 17 von 60 Versuchen liegen, mit SIGINT in keinem. Die App stoppt deshalb mit SIGINT.
- Firefox schreibt neue Cookies verzögert in die Datenbank. Fehlt eine frische Anmeldung im Dropdown, hilft es, den Browser einmal zu beenden.
- Container in Firefox und Zen: Ist man außerhalb von Containern angemeldet, gilt diese Anmeldung. Gibt es Anmeldungen nur in mehreren Containern, vermischt yt-dlp sie.

Laut yt-dlp-Wiki liegt das Limit bei etwa 300 Videos pro Stunde ohne Konto und etwa 2000 mit Konto. Das Wiki warnt aber auch, dass das Konto vorübergehend oder dauerhaft gesperrt werden kann, und empfiehlt Pausen von 5 bis 10 Sekunden oder ein Zweitkonto. Mit Anmeldung beginnt deshalb vom ersten Video an höchstens alle 10 s eines, und der Hinweis steht nach dem Auswählen im Fenster.

## Risiken

- transcribe.cpp ist jung (v0.6.0), die Schnittstelle kann sich ändern. Version festschreiben. Ausweichlösung: parakeet.cpp plus whisper.cpp.
- YouTube ändert regelmäßig etwas, yt-dlp muss aktuell bleiben. Deshalb das Systempaket nutzen und nicht selbst bündeln.
- Die Sprechererkennung ist die größte Schwachstelle für die Qualität der Transkripte.
- Nennt YouTube die falsche Sprache, übersetzt Whisper schlecht, statt mitzuschreiben. Dann hilft es, die Sprache im Fenster oder mit `--language` selbst zu wählen. Gemerkt wird sie nicht, weil das nächste Video eine andere haben kann.
- Beginnt eine Aufnahme mitten im Satz, lässt Whisper streckenweise Satzzeichen weg. Den vorherigen Text als Kontext mitzugeben hilft nicht: Es erfindet dann Wörter (16 % statt 8,6 % Abweichung zu Parakeet).
- Stimmen werden nicht über mehrere Videos hinweg wiedererkannt. Die Übernahme der Hauptstimme ist eine Annahme und kann bei Gastauftritten falsch liegen.
- Von YouTube erfundene Mixe (`list=RD…`) kann yt-dlp nicht als Liste lesen, dort gibt es nur das einzelne Video.
- YouTube tauscht Cookies in offenen Tabs regelmäßig aus, eine erkannte Anmeldung kann also trotzdem abgelaufen sein.

## Etappen

1. **Machbarkeit:** erledigt am 22.12.2026, Ergebnisse stehen oben.
2. **Kern:** erledigt am 22.12.2026. Einzelnes Video, drei Schalter, Whisper turbo mit einmaligem Modell-Download, Markdown-Export, Kommandozeile. Das Testvideo (21:42) braucht vom Link bis zum Transkript 28 Sekunden.
3. **Ausbau:** erledigt am 22.12.2026. Parakeet Ultra, Sprechererkennung mit Umbenennen und Zusammenführen, TXT und SRT, Zeitstempel-Schalter, Modellverwaltung, Auflösung und "Läuft auf jedem Gerät". Das Testvideo (21:42) braucht mit Sprechern 31 s (Whisper) oder 22 s (Parakeet) ab Link.
4. **Mengen:** erledigt am 24.12.2026. Playlists und Kanäle mit Auswahl, Warteschlange, Fortsetzen, Pausen und Übersicht. Fünf Folgen einer echten Playlist (zusammen 62 Minuten) brauchen vom Link bis zu Transkripten mit Sprechern 86 s.
5. **Cookies:** erledigt am 24.12.2026. Dropdown mit den angemeldeten Browsern, Prüfung der Anmeldung, eigene Pausen, `--browser` und `omatranscribe browsers`. "Später ansehen", die Abos und ein altersbeschränktes Video funktionieren damit. `python-secretstorage` wird Paketabhängigkeit.
6. **Feinschliff:** erledigt am 24.12.2026. Gesamtfortschritt, Sortierung, Sprachwahl und Sprecher in Listen, lesbare Farben in allen Themes, Skill für Agenten (`omatranscribe skill install`) und ein pacman-Paket (`bin/package`).
7. **Lokale Dateien:** erledigt am 24.12.2026. Eigene Audio- und Videodateien und ganze Ordner, per Dateiauswahl, Hineinziehen, Einfügen und Kommandozeile.

8. **Große Sammlungen:** erledigt am 25.12.2026. Angefangene Listen nach einem Neustart fortsetzen, das nächste Video schon laden, alle Transkripte durchsuchen, ein ganzer Kanal in einer Datei.

9. **Gedächtnis:** erledigt am 26.12.2026. Die App merkt sich, was in welchem Format schon erledigt ist, und zeigt bei jedem Link auf einen Kanal alle Reiter zur Auswahl. Die Liste eines Kanals behält sie und fragt nur nach neuen Videos.

10. **Tempo:** erledigt am 26.12.2026. Eigene Ordner, bekannte Kanäle, Suche und lange Aufnahmen brauchen einen Bruchteil der Zeit oder des Speichers, und ein kurzer Netzausfall kostet keine Liste mehr.

11. **Mac, nur Kommandozeile:** erledigt am 1.1.2027. Auf Apple Silicon läuft die Kommandozeile mit Metal, ohne Fenster, auch als Hilfsprogramm einer anderen App.

12. **Mehrere auf einmal, nur Kommandozeile:** erledigt am 2.1.2027. `--at-once` transkribiert mehrere Videos einer Liste gleichzeitig und lädt fünf weitere voraus, `--faster` halbiert mit Anmeldung die Pause zwischen zwei Videos.

### Etappe 12 im Einzelnen

Gemessen auf einem Mac mini M4 mit 16 GB.

- **Gewinn:** Sechs Aufnahmen mit zusammen 33 Minuten brauchen mit Parakeet und Sprechern 30 statt 38 s, mit Whisper 111 statt 118 s. Drei auf einmal sind nicht schneller als zwei. Jedes lädt sein eigenes Modell, denn transcribe.cpp rechnet je Modell nur eine Sache zur Zeit.
- **Pausen zählen mehr:** Bei kurzen Videos wartet die Liste vor allem auf die nächste erlaubte Anfrage. Gerechnet für einen Kanal mit 3.000 Videos von sechs bis sieben Minuten, mit Anmeldung: 9 Stunden wie bisher, 8 mit zwei gleichzeitig, 5 dazu mit `--faster`. Ohne Anmeldung sind es 13 Stunden, egal wie viele gleichzeitig.
- **Warum 5 Sekunden:** Das Wiki von yt-dlp nennt rund 2.000 Videos je Stunde als Grenze für ein Konto und rät zu 5 bis 10 Sekunden Pause. Ohne Anmeldung sind es etwa 300 je Stunde, deshalb gibt es `--faster` nur mit einer. Der Standard bleibt bei 10 Sekunden.
- **Unverändert:** Die Seite sieht nie mehr Anfragen als erlaubt, denn alle teilen sich eine Pause. Sperrt sie, hört alles auf. Fehlt das Netz, warten alle. Was kein Transkript mehr braucht, kostet keine Anfrage.
- **Das Fenster** macht weiterhin eines nach dem anderen.

### Etappe 11 im Einzelnen

Gemessen auf einem Mac mini M4.

- **Ohne Fenster:** `OMATRANSCRIBE_GUI=OFF` braucht von Qt nur Core und Network. Unter Linux ändert sich nichts.
- **Für andere Programme:** `--models-dir` und `--progress json` gelten überall. Installiert sind `bin/` und `lib/` zusammen verschiebbar.
- **Anders als unter Linux:** Kein `pipe2` und kein `/proc`, die Bibliotheken von ffmpeg liegen bei Homebrew, und eine aus dem Dock gestartete App hat Homebrew nicht im `PATH`.
- **Zeiten:** ein Video von 19 s in 4 s, drei Videos einer Playlist mit je rund einer Minute in 22 s, jeweils ab Link mit Parakeet und Sprechererkennung.
- **Offen:** Die Anmeldung über einen Browser ist nur mit nachgestellten Profilen getestet.

### Etappe 10 im Einzelnen

Gemessen auf einem Ryzen 5900X, die großen Bestände sind künstlich.

- **Eigene Ordner:** Die App startete für jede Datei ein eigenes ffprobe, und fast die ganze Zeit ging für diese Starts drauf. Sie liest die Dateien jetzt selbst mit den Bibliotheken von ffmpeg: 1.000 Dateien in 0,09 statt 40 s. Das Paket hängt deshalb an der Hauptversion dieser Bibliotheken und muss neu gebaut werden, wenn ffmpeg sie anhebt.
- **Bekannte Kanäle auf der Kommandozeile:** 1.873 Videos in 1,9 statt 19 s, weil sie wie das Fenster nur nach Neuem fragt.
- **Lange Aufnahmen:** Der Ton wird gelesen, während er transkribiert wird. Vorher lag er ganz und doppelt im Speicher: Bei 10 Stunden waren das 2,3 GB, jetzt sind es 0,2 GB, und der erste Text kommt nach 1,4 statt 48 s.
- **Viele Transkripte:** Bei 20.000 dauert die Suche nach einem seltenen Wort 0,18 statt 3,2 s, und das Fenster erscheint nach 0,14 statt 3,8 s, wenn die Dateien nicht im Cache sind. Bei 5.000 ist die Übersicht nach `--items 1-20` in 0,34 statt 5,1 s geschrieben.
- **Abgerissene Listen** galten als vollständig, zum Beispiel 683 von 1.873 Videos. Jetzt sagen Fenster und Kommandozeile, dass etwas fehlt.
- **Videos in Stücken** (HLS, DASH) werden ganz gespeichert oder gar nicht. yt-dlp lässt sonst aus, was es nicht bekommt, und macht aus dem Rest eine Datei, der man es nicht ansieht.

### Etappe 9 im Einzelnen

- **Gedächtnis:** `~/.local/state/omatranscribe/history.jsonl` bekommt bei jedem Speichern eine Zeile mit Video, Datum und Dateien. Es liegt nicht in `~/.config`, weil es ständig wächst und verrät, was jemand ansieht, während Einstellungen oft in Dotfiles veröffentlicht werden. Fenster und Kommandozeile teilen es sich.
- **Was früher erledigt wurde** und nicht im Zielordner liegt, ist in Listen nicht angehakt, sagt aber wann und wo, und lässt sich einzeln oder über "Schon früher Erledigte" wieder anhaken. Ein Format, das es noch nicht gab, zählt als offen. Ein einzelner Link wird immer bearbeitet, das Fenster weist nur darauf hin.
- **Vorhandene Dateien:** Beim ersten Start liest die App den Zielordner und zwei Ebenen darunter ein, danach jeden Listenordner, den sie vergleicht. Das kostet bei 9.551 Einträgen und 10.000 gemerkten Videos rund 0,1 s.
- **Reiter eines Kanals:** Ein Schrägstrich am Ende des Links warf Videos und Shorts in einen Topf, und ein Link auf `/videos` zeigte nur diese. Das Fenster liest jetzt immer alle Reiter, den aus dem Link zuerst, und nur der ist angehakt. Auf der Kommandozeile heißt ein Link auf `/videos` weiterhin nur diese.
- **Gemerkte Kanäle:** Einen Kanal mit 9.551 Einträgen ganz zu lesen dauert 90 s, die 30 neuesten jedes Reiters 2 s. Das Fenster behält deshalb die Liste in `~/.cache/omatranscribe/lists` und führt sie mit den neuesten zusammen. Sind alle 30 neu, liest es den Kanal ganz, ebenso nach 7 Tagen und mit "Neu laden". Nur so fallen gelöschte Videos weiter unten auf und alte, die wieder öffentlich wurden. Nötig ist es auch, weil YouTube manchmal unvollständig antwortet: Bei einem Versuch fehlten auf einer Seite 44 von 60 Shorts, ohne Fehlermeldung. Playlists haben keine feste Reihenfolge und werden immer ganz gelesen. Die Kommandozeile teilt sich die Listen mit dem Fenster, `--reload` lädt neu. Ein Link auf einen einzelnen Reiter wird dort immer ganz gelesen.

### Etappe 8 im Einzelnen

- **Fortsetzen:** Jede gestartete Liste wird mit ihren Einstellungen in `~/.local/state/omatranscribe/unfinished` festgehalten, bis sie durch ist. Beim nächsten Öffnen bietet die App sie an. Welche Videos fertig sind, sagt weiterhin der Ordner. Die YouTube-Anmeldung wird nicht gespeichert, nur der Name des Browsers als Hinweis.
- **Vorausladen:** Gemessen an einem echten Kanal dauert das Laden 11 bis 16 s und das Transkribieren 14 bis 59 s je Video. Lädt das nächste währenddessen schon, spart das rund 30 %. Mehr als eines im Voraus bringt nichts, weil das Transkribieren länger dauert. Die Pausen für YouTube gelten unverändert.
- **Audio, das nicht bleiben soll,** landet nicht mehr im Zielordner, sondern im Cache. Vorher blieb es liegen, wenn der Rechner mitten im Transkribieren ausging.
- **Suche:** Sie liest die Dateien bei jeder Suche neu, ohne Index. Bei 241 Transkripten mit zusammen etwa 160 Stunden dauert das 0,15 s.
- **Eine Datei:** Für KI-Dienste, die nur wenige Dateien annehmen. 241 Transkripte sind etwa 3,4 Millionen Tokens, das passt in kein Modell auf einmal. Die App nennt deshalb die Größe vorher und teilt auf Wunsch auf. Für Agenten auf demselben Rechner bleibt der Ordner mit `index.md` der bessere Weg.

## Entscheidungen (22.12.2026)

1. Native Omarchy-App mit zusätzlicher Kommandozeile.
2. Die Audiodatei bleibt nach dem Transkribieren erhalten, abschaltbar.
3. Eigene lokale Dateien sollen später ebenfalls transkribiert werden können.
4. Name: `omatranscribe`, vorher `omawhisper`. "Omawhisper" (mohamedmansour) ist schon ein Diktier-Tool für Omarchy.
5. Whisper turbo ist der Standard, Parakeet Ultra ersetzt Parakeet V3.

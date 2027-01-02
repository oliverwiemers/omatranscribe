<img src="share/omatranscribe.svg" width="64" height="64" alt="">

# Omatranscribe

Paste the link of a video, a playlist or a channel, or drop files of your own, and get what is said in them as text, made on your own machine. Built for [Omarchy](https://omarchy.org), and for handing transcripts to language models and agents.

![A finished transcript in Omatranscribe](docs/screenshot.png)

![A channel being worked through, one video after the other](docs/list.png)

![Finding where something is said](docs/search.png)

- **Transcript, audio, video**, in any combination. A transcript needs the sound, so asking for one ticks the audio too.
- **Playlists and channels.** Pick the videos from a list, by section, by title or the newest few, and they are done one after the other, the next one loading while the one before it is transcribed. They get a folder of their own with an `index.md` that links every transcript, which is what to hand to an agent. While it runs, the window shows how far the list is and about how long the rest takes, and the finished videos can stay in place, go to the end or be hidden.
- **Channels are remembered.** The first time, a big one takes a minute or two to list. After that the app asks only for what is new, which takes seconds, and reads all of it again once a week, or when you press Reload or say `--reload`. An older video that was deleted or renamed shows only then.
- **Search what was said.** Ctrl+Shift+F looks through every transcript for a few words or an exact phrase, and a click opens the video at that moment.
- **All in one file**, for AI services that take only a few: the transcripts of a whole channel together, or in parts of a size you pick, with about how many tokens that is.
- **Your own files.** Drop audio and video files or whole folders into the window, choose them, or name them on the command line. Anything ffmpeg can read will do, and it is only read.
- **Local.** The speech models run through [transcribe.cpp](https://github.com/handy-computer/transcribe.cpp) on the GPU over Vulkan, or on the CPU without one: Whisper large-v3-turbo, the most complete, or Parakeet Ultra, twice as fast for 25 European languages.
- **Who says what.** Up to eight voices are told apart. Name them in the window or from the command line, and give two the same name to make them one. The names go straight into the files, whatever else you changed there. On a channel, the name of its main voice can go into all of its transcripts at once.
- **Made for language models.** Markdown with the video's details as front matter, its chapters as headings, and one timestamp per turn or paragraph instead of one per line. Plain text and SRT subtitles too, and timestamps can be left out.
- **Nothing encoded twice.** Audio stays the original Opus, video is AV1 where YouTube has it, up to the resolution you pick, in Matroska. Or pick H.264 and AAC in MP4, which play on any device.
- **Nothing replaced, nothing done twice.** Files that are already there are used again. A list skips the videos it has, so starting it again gets what is new on a channel. One that was cut off, by a shutdown say, is offered the next time the app opens and goes on where it stopped.
- **It remembers what was done**, and in which formats, also after you moved the transcripts, deleted them or picked another folder. Such videos say so in the list and aren't ticked, until you tick them yourself, and a link to one tells when it was done and opens what is still there.
- **Your YouTube login, if you want it.** Pick a browser that is signed in, and the app gets what YouTube shows only to you: private lists like "Watch later", members' videos, and those with an age limit.

How it came to be this way is in [the plan](docs/plan.md) (in German).

## Command line

```bash
omatranscribe get https://youtu.be/VIDEO            # transcript and audio
omatranscribe get https://youtu.be/VIDEO --discard-audio --json
omatranscribe get https://youtu.be/VIDEO --format md,srt --model parakeet
omatranscribe get https://youtu.be/VIDEO --video --no-transcript --max-resolution 2160

omatranscribe list https://www.youtube.com/@CHANNEL --items 1-20
omatranscribe get https://www.youtube.com/@CHANNEL --items 1-20 --json
omatranscribe get https://www.youtube.com/playlist?list=ID --all --discard-audio
omatranscribe get https://youtu.be/ONE https://youtu.be/TWO

omatranscribe get interview.m4a talk.mp4            # files of your own
omatranscribe list ~/Recordings
omatranscribe get ~/Recordings --all

omatranscribe browsers                              # which are signed in to YouTube
omatranscribe list "https://www.youtube.com/playlist?list=WL" --browser firefox
omatranscribe get "https://www.youtube.com/playlist?list=WL" --items 1-10 --browser firefox

omatranscribe speakers talk.md                      # who is in it
omatranscribe speakers talk.md talk.srt --name "Speaker 1=Ada" --name "Speaker 3=Ada"
omatranscribe speakers *.md *.srt --main Ada        # whoever talks most in each

omatranscribe search churn rate                     # where it is said, as links to the moment
omatranscribe search "churn rate" --in ~/Downloads/Omatranscribe/CHANNEL --json
omatranscribe join ~/Downloads/Omatranscribe/CHANNEL --max-tokens 100000

omatranscribe models                                # which are here, and how big
```

None of these need a display. `get` prints the path of each file it saved, or one JSON object with `--json`; progress and errors go to stderr. The exit code is 0 when all of it worked, 1 when something didn't, and 2 for a mistake in the command. `omatranscribe --help` lists every option.

A playlist or channel needs `--items` or `--all`, so nobody fetches five thousand videos by accident. With `--json` each of its videos has a `status`: `saved`, `present` when it was already there, `done_before` when it was done and its files are elsewhere or gone by now, `failed`, or `unavailable` for live streams and, without a login, members' videos. After the first 20 a new video starts every 15 seconds at most, because YouTube blocks who asks faster, and the run ends by itself when it is blocked. When the network goes away after the first video was saved, the run waits up to ten minutes for it. `--again` takes those done before as well.

`--at-once 2` transcribes two of a list at a time, each with a speech model of its own in memory, and loads up to five more in the meantime. On a Mac mini M4 six recordings took 30 s instead of 38 with Parakeet, and 111 s instead of 118 with Whisper; three at a time were no faster than two. From a site the pause between two videos is often what takes the time, and that stays as it is. The window does one at a time.

When the connection breaks off while a list is read, `list` and `get` go on with the videos that were found, but say so on stderr, end with 1, and with `--json` have `"ok": false` and `"incomplete": true`. The same command again gets the rest.

The command line shares the remembered channels with the window. `--reload` with `list` or `get` reads all of a channel again.

### For other programs

A program that runs `omatranscribe` and shows what it does in a window of its own has two more options:

- `--models-dir DIR`, or the variable `OMATRANSCRIBE_MODELS`, keeps the speech models in another folder, so that it can share them.
- `--progress json` with `get`, `list` and `models` turns stderr into one JSON object per line. stdout stays as it is.

| `event` | Keys beside it |
| --- | --- |
| `listing` | `count`, the videos found so far |
| `models` | `name` of the model being downloaded, and `progress` from 0 to 1 |
| `stage` | `index`, `total`, `id`, `title`, `stage` (`looking`, `downloading`, `transcribing`, `speakers` or `saving`) and `progress`, which is `null` while unknown |
| `video` | `index`, `total`, `id`, `title`, `status` as in `--json`, `error` and `files` |
| `note` | `message`, something worth knowing |
| `error` | `message`, what ended the run or was wrong with the command |

A single link or file counts as 1 of 1. With `--at-once` the `stage` events of several videos take turns, so go by `index`; each still gets one `video` event. A `note` about a video comes right before it. Ctrl+C or `SIGTERM` stop it cleanly, as ever: a single one then ends with a `video` and an `error`, a list with an `error` alone. It also stops when nobody reads stderr any more.

### For agents

```bash
omatranscribe skill install
```

This puts a short [skill](src/skill.md) into `~/.agents/skills`, and links it for Claude Code, so that a coding agent knows by itself how to use all of this. Run it again after an update.

The folder of a channel with its `index.md` is what an agent on the same machine gets along with best: it reads only what it needs, and `search` finds the rest. `join` is for services that can't read a folder.

An agent can read a transcript, work out from what is said who the speakers are, and put their names in with `speakers`. `--main` names whoever says at least twice as much as any other speaker of a transcript, unless they have a name already.

## Your own files

A file stands wherever a link can: in the field, dropped anywhere on the window, chosen with Ctrl+L, or copied in a file manager and pasted. Several of them, or a folder with those inside it, become a list to pick from.

- The file is never changed, moved or deleted. All there is to save is the transcript, so the choices for audio and video are gone while a file is in the field.
- Transcripts go to the same folder as all others, not beside the file. A folder gets one of its own there, with an `index.md`.
- Files are recognized by what is in them: the ten characters in brackets at the end of a transcript's name. One that was renamed or moved isn't transcribed again as part of a list.
- Chapters, as audiobooks and podcasts have them, become headings. A transcript is named after its file, and `file` in its front matter says where that was.
- The app doesn't put itself forward to open audio and video files, so what plays them stays what it is.

## All in one file

*One file…* above a list, or `omatranscribe join FOLDER`, puts all transcripts of the folder together, in the order of the list, each under its title with its link and date.

- Pick a size and it makes as many files as that takes. A transcript is only divided when it is too long for any of them, and never inside a paragraph.
- The number of tokens is an estimate, about four letters of English or German to each, and models count differently.
- `NAME - complete.md` is written anew each time, and parts from before are cleared away. Any other file is left alone.

## YouTube login

The dropdown beside the link lists the browser profiles that are signed in to YouTube: Firefox, Zen, LibreWolf, Chromium, Chrome, Brave, Brave Origin, Edge and Vivaldi. If one is missing though you just signed in, quit that browser once, so that it writes its cookies down.

- Browsers are looked at only when you open that list or use `--browser`. The app itself reads just the names of the cookies. What is in them goes from the browser to yt-dlp each time, isn't kept, and is sent to YouTube alone.
- Choosing a browser asks YouTube whether the login still holds. When it doesn't, the app says so instead of quietly going on without it.
- The choice isn't remembered. YouTube can suspend an account that downloads a lot, so a list starts a video every 10 seconds at most with one, from the first on. On the command line `--faster` makes that 5, at the risk of your account.
- Chromium and its relatives lock their cookies with a key from the keyring. yt-dlp needs `python-secretstorage` to get at it.

## Speech models

| Name | Model | Size | License |
| --- | --- | --- | --- |
| `whisper` | Whisper large-v3-turbo | 886 MB | MIT |
| `parakeet` | Parakeet Ultra | 740 MB | CC BY 4.0 |
| `speakers` | Nemotron 3 Diarization | 109 MB | OpenMDW 1.1 |

A transcript downloads those it needs from [Hugging Face](https://huggingface.co/handy-computer), once, and checks their hashes. Remove them again in the window (Ctrl+M) or with `omatranscribe models remove`.

The language comes from the video's details, or is detected. Where those are wrong, Whisper translates badly instead of writing down what is said, so the language can be chosen beside the model, or with `--language`.

## Shortcuts

| Key | Action |
| --- | --- |
| Enter | Start, or load the list; with an empty field, go on with the unfinished one |
| Esc | Stop |
| Ctrl+L | Choose files of your own |
| Ctrl+1, Ctrl+2, Ctrl+3 | Transcript, audio, video on or off |
| Ctrl+B | Use the YouTube login of a browser |
| Ctrl+D | Change the folder |
| Ctrl+M | Speech models |
| Ctrl+F | Filter the list |
| Ctrl+R | Reload the list |
| Ctrl+J | All transcripts of the list in one file |
| Ctrl+N | Name the speakers of the entry chosen in the list |
| Space | Tick an entry in the list |
| Ctrl+Shift+F | Search all transcripts |
| Ctrl+O | Open the transcript, or the overview of a list |
| Ctrl+Shift+C | Copy the transcript |
| Ctrl+Shift+O | Open the folder |
| F1 | Show the shortcuts |
| Ctrl+Q | Quit; a running job can go on in the background |

## Install

```bash
git clone https://github.com/oliverwiemers/omatranscribe
cd omatranscribe/package
makepkg -si
```

This builds the latest release, tests it and installs it with everything it needs; the speech models come later, by the app itself. `bin/package` makes a package of what is in the repository instead. If you tried the app from `~/.local` before, remove that copy with `xargs rm < build/install_manifest.txt`, or it hides the installed one.

The window follows the Omarchy theme and language. It speaks English and German; another language is one more file like [de.json](src/i18n/de.json).

## Build

Needs `cmake`, `pkgconf`, a C++ compiler, Qt 6 (base, declarative, svg, wayland), `sqlite`, `ffmpeg` with its headers, `yt-dlp`, and a JavaScript runtime for yt-dlp (`deno` or `nodejs`). For the login from Chromium and its relatives also `python-secretstorage`. The first build downloads transcribe.cpp 0.6.0 and checks its hash.

```bash
bin/build                               # into build/
bin/test                                # needs no network, model or GPU after that
cmake --install build --prefix ~/.local # into the launcher
```

Settings are in `~/.config/omatranscribe`, the models in `~/.local/share/omatranscribe`, the lists of channels in `~/.cache/omatranscribe`, and unfinished lists in `~/.local/state/omatranscribe`. There, `history.jsonl` is what it remembers: one line for each time something was saved, with the video, the date and the files. Delete it to have that forgotten; the transcripts in your folders are read into it again.

## On a Mac (command line only)

There is no window on a Mac, but the command line works on Apple Silicon, on the GPU over Metal. It needs the Command Line Tools (`xcode-select --install`) and from [Homebrew](https://brew.sh):

```bash
brew install cmake qtbase pkgconf ffmpeg yt-dlp deno
bin/build                                   # downloads transcribe.cpp and checks its hash
cmake --install build --prefix ~/.local     # or into another app's bundle
bin/test-mac                                # needs no network or model
```

The installed `bin` and `lib` belong together, and can be moved or copied anywhere as a pair. Qt, ffmpeg's libraries and the programs stay Homebrew's, so after `brew upgrade` moves one of them to a new major version, build it again. Homebrew's folder is searched even when `PATH` lacks it, as with anything an app starts.

Models are in `~/Library/Application Support/omatranscribe`, the lists of channels in `~/Library/Caches/omatranscribe`, and what was done before in `~/Library/Preferences/State/omatranscribe`.

`--browser` takes Firefox, Zen, LibreWolf, Chrome, Chromium, Brave, Edge and Vivaldi. For those made from Chromium macOS asks once whether their key may be read from the Keychain. This hasn't been tried with a real login yet.

## License

MIT, see [LICENSE](LICENSE). transcribe.cpp is MIT too; its license is in [third_party/transcribe](third_party/transcribe/LICENSE).

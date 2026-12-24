<img src="share/omatranscribe.svg" width="64" height="64" alt="">

# Omatranscribe

Paste the link of a video and get what is said in it as text, made on your own machine. Built for [Omarchy](https://omarchy.org), and for handing transcripts to language models and agents.

![A finished transcript in Omatranscribe](docs/screenshot.png)

- **Transcript, audio, video**, in any combination. A transcript needs the sound, so asking for one ticks the audio too.
- **Local.** The speech models run through [transcribe.cpp](https://github.com/handy-computer/transcribe.cpp) on the GPU over Vulkan, or on the CPU without one: Whisper large-v3-turbo, the most complete, or Parakeet Ultra, twice as fast for 25 European languages.
- **Who says what.** Up to eight voices are told apart. Name them in the window or from the command line, and give two the same name to make them one. The names go straight into the files, whatever else you changed there.
- **Made for language models.** Markdown with the video's details as front matter, its chapters as headings, and one timestamp per turn or paragraph instead of one per line. Plain text and SRT subtitles too, and timestamps can be left out.
- **Nothing encoded twice.** Audio stays the original Opus, video is AV1 where YouTube has it, up to the resolution you pick, in Matroska. Or pick H.264 and AAC in MP4, which play on any device.
- **Nothing replaced.** Files that are already there are used again, and a second transcript gets a number.

For now it takes one video at a time. Playlists, channels, signing in with a browser's cookies and local files are in [the plan](docs/plan.md) (in German).

## Command line

```bash
omatranscribe get https://youtu.be/VIDEO            # transcript and audio
omatranscribe get https://youtu.be/VIDEO --discard-audio --json
omatranscribe get https://youtu.be/VIDEO --format md,srt --model parakeet
omatranscribe get https://youtu.be/VIDEO --video --no-transcript --max-resolution 2160

omatranscribe speakers talk.md                      # who is in it
omatranscribe speakers talk.md talk.srt --name "Speaker 1=Ada" --name "Speaker 3=Ada"

omatranscribe models                                # which are here, and how big
```

None of these need a display. `get` prints the path of each file it saved, or one JSON object with `--json`; progress and errors go to stderr. The exit code is 0 when it worked, 1 when it didn't, and 2 for a mistake in the command. `omatranscribe --help` lists every option.

An agent can read a transcript, work out from what is said who the speakers are, and put their names in with `speakers`.

## Speech models

| Name | Model | Size | License |
| --- | --- | --- | --- |
| `whisper` | Whisper large-v3-turbo | 886 MB | MIT |
| `parakeet` | Parakeet Ultra | 740 MB | CC BY 4.0 |
| `speakers` | Nemotron 3 Diarization | 109 MB | OpenMDW 1.1 |

A transcript downloads those it needs from [Hugging Face](https://huggingface.co/handy-computer), once, and checks their hashes. Remove them again in the window (Ctrl+M) or with `omatranscribe models remove`.

## Shortcuts

| Key | Action |
| --- | --- |
| Enter | Start |
| Esc | Stop |
| Ctrl+1, Ctrl+2, Ctrl+3 | Transcript, audio, video on or off |
| Ctrl+D | Change the folder |
| Ctrl+M | Speech models |
| Ctrl+O | Open the transcript |
| Ctrl+Shift+C | Copy the transcript |
| Ctrl+Shift+O | Open the folder |
| F1 | Show the shortcuts |
| Ctrl+Q | Quit; a running job can go on in the background |

## Build

Needs `cmake`, a C++ compiler, Qt 6 (base, declarative, svg, wayland), `ffmpeg`, `yt-dlp`, and a JavaScript runtime for yt-dlp (`deno` or `nodejs`). The first build downloads transcribe.cpp 0.6.0 and checks its hash.

```bash
bin/build                               # into build/
bin/test                                # needs no network, model or GPU after that
cmake --install build --prefix ~/.local # into the launcher
```

Settings are in `~/.config/omatranscribe`, the models in `~/.local/share/omatranscribe`.

## License

MIT, see [LICENSE](LICENSE). transcribe.cpp is MIT too; its license is in [third_party/transcribe](third_party/transcribe/LICENSE).

<img src="share/omatranscribe.svg" width="64" height="64" alt="">

# Omatranscribe

Paste the link of a video and get what is said in it as text, made on your own machine. Built for [Omarchy](https://omarchy.org), and for handing transcripts to language models and agents.

![A finished transcript in Omatranscribe](docs/screenshot.png)

- **Transcript, audio, video**, in any combination. A transcript needs the sound, so asking for one ticks the audio too.
- **Local.** Whisper large-v3-turbo runs through [transcribe.cpp](https://github.com/handy-computer/transcribe.cpp) on the GPU over Vulkan, or on the CPU without one. The model (886 MB) is downloaded once, with the first transcript.
- **Made for language models.** Markdown with the video's details as front matter, its chapters as headings, and one timestamp per paragraph instead of one per line.
- **Nothing encoded twice.** Audio stays the original Opus, video is AV1 where YouTube has it, up to 1080p, in Matroska.
- **Nothing replaced.** Files that are already there are used again, and a second transcript gets a number.

For now it takes one video at a time. Playlists, channels, speakers, other formats and signing in with a browser's cookies are in [the plan](docs/plan.md) (in German).

## Command line

```bash
omatranscribe get https://youtu.be/VIDEO            # transcript and audio
omatranscribe get https://youtu.be/VIDEO --discard-audio --json
omatranscribe get https://youtu.be/VIDEO --video --no-transcript
```

`get` needs no display. It prints the path of each file it saved, or one JSON object with `--json`; progress and errors go to stderr. The exit code is 0 when it worked, 1 when it didn't, and 2 for a mistake in the command. `omatranscribe --help` lists every option.

## Shortcuts

| Key | Action |
| --- | --- |
| Enter | Start |
| Esc | Stop |
| Ctrl+1, Ctrl+2, Ctrl+3 | Transcript, audio, video on or off |
| Ctrl+D | Change the folder |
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

Settings are in `~/.config/omatranscribe`, the model in `~/.local/share/omatranscribe`.

## License

MIT, see [LICENSE](LICENSE). transcribe.cpp is MIT too; its license is in [third_party/transcribe](third_party/transcribe/LICENSE).

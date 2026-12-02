# Demo video tools

Two scripts for demo videos: film a screen with markers, then cut the footage by those markers with a voiced
commentary and burned-in subtitles.

| Script | What it does |
|:--|:--|
| `screenrecord.py` | `ScreenRecorder(display, video, size, offset, fps)`: films a macOS screen (`avf:Capture screen 1`) or an X11 display (`x11::99`) through ffmpeg, cropped to an area; `mark(name, note)` writes named moments to `<video stem>.markers.json` (seconds into the video). `screenrecord.py <display> <video> [seconds]` makes a test take. |
| `montage.py` | `montage.py project.yaml [--no-voice] [--out video.mp4]`: cuts clips from the raw video by markers (`from: take_full`, `to: take_full+30`, `speed: 2`), voices each clip's line through VoiceForge, holds the clip's last frame while a line runs longer, burns subtitles (sentence by sentence, timed by characters) and captions, writes `<output>.srt` and `<output>.cut.json`. |

Notes:

- Homebrew ffmpeg has neither libass nor drawtext: subtitles are Pillow PNGs overlaid in one filter graph.
- macOS needs the Screen Recording permission for the terminal that runs the recorder; when it drops, AVFoundation
  lists no screens and the recorder stops at once.
- The marker clock follows the video: the recorder shifts the markers so that `end` falls on the file's last frame
  (the encoder runs about a second behind the capture).
- VoiceForge lives outside this repo: set `VOICEFORGE_HOME` (its framework folder, the venv sits next to it) and, for
  the Gemini backend, `GOOGLE_CLOUD_PROJECT` with Vertex credentials. Rendered lines are cached, a re-cut
  with the same lines costs nothing. Each VoiceForge pass prints its spend (tokens and dollars, this run and the whole
  script) when the VoiceForge version reports it. `--no-voice` still measures the lines and keeps their timing, so the
  subtitled and voiced cuts match.

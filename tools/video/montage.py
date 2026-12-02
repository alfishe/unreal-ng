#!/usr/bin/env python3
"""Cuts a demo video from raw footage by markers: each clip is a stretch of the raw video (sped up if asked) with a
voiced commentary line, subtitles burned in (Pillow PNG overlays: Homebrew ffmpeg has no libass / drawtext) and an
optional caption. A line longer than its stretch holds the stretch's last frame until the line ends.

    montage.py project.yaml [--no-voice] [--out video.mp4]

Project (YAML, paths relative to it):
    raw: raw.mp4                    # with raw.markers.json next to it (screenrecord.py, or written by the footage builder)
    output: cut.mp4
    size: 1920x1080
    fps: 30
    voice: {backend: gemini, voices: {a: {gemini: {voice: Puck, style: ...}}}, backends: {...}, lead: 0.4, tail: 0.5}
    subtitles: {size: 38, max_chars: 70, bottom: 56, caption_size: 52, caption_time: 3.0}
    clips:
      - {from: take_full, to: take_full+30, speed: 2, caption: "...", role: a, say: "..."}

`from` / `to`: a marker name, a marker name +/- seconds, or seconds. Voices go through VoiceForge
(VOICEFORGE_HOME, its venv; Gemini needs GOOGLE_CLOUD_PROJECT and Vertex credentials); rendered lines are cached by
VoiceForge, so a re-cut costs nothing. --no-voice keeps the same timing (the lines are still measured) without the
audio track. Writes <output>.srt and <output>.cut.json; work files in <output>.build/.
"""
import argparse
import json
import os
import re
import subprocess
import sys

import yaml
from PIL import Image, ImageDraw, ImageFont

FONT = '/System/Library/Fonts/Supplemental/Arial Bold.ttf'
if not os.path.exists(FONT):
    FONT = '/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf'
VOICEFORGE_HOME = os.environ.get('VOICEFORGE_HOME', '')


def parse_time(spec, markers):
    if isinstance(spec, (int, float)):
        return float(spec)
    match = re.fullmatch(r'\s*([A-Za-z_][\w.]*)\s*(?:([+-])\s*([\d.]+))?\s*', str(spec))
    if not match:
        return float(spec)
    name, sign, delta = match.groups()
    if name not in markers:
        raise SystemExit(f'no marker "{name}" (have: {", ".join(markers)})')
    return markers[name] + (float(delta) * (1 if sign == '+' else -1) if sign else 0.0)


def sentences(text):
    parts = re.split(r'(?<=[.!?…])\s+', text.strip())
    return [p for p in parts if p]


def wrap(text, max_chars):
    lines, line = [], ''
    for word in text.split():
        if line and len(line) + 1 + len(word) > max_chars:
            lines.append(line)
            line = word
        else:
            line = f'{line} {word}'.strip()
    return lines + ([line] if line else [])


def text_png(path, text, size, max_chars):
    """White bold text with a dark outline and a soft shadow, centred lines, on a transparent PNG."""
    font = ImageFont.truetype(FONT, size)
    lines = wrap(text, max_chars)
    stroke = max(2, size // 12)
    probe = ImageDraw.Draw(Image.new('RGBA', (1, 1)))
    boxes = [probe.textbbox((0, 0), line, font=font, stroke_width=stroke) for line in lines]
    step = int(size * 1.25)
    width = max(b[2] - b[0] for b in boxes) + 2 * size // 3
    height = step * (len(lines) - 1) + (boxes[-1][3] - boxes[-1][1]) + 2 * size // 3
    image = Image.new('RGBA', (width, height), (0, 0, 0, 0))
    draw = ImageDraw.Draw(image)
    for i, (line, b) in enumerate(zip(lines, boxes)):
        x = (width - (b[2] - b[0])) // 2 - b[0]
        y = size // 3 + i * step - b[1]
        draw.text((x + stroke, y + stroke), line, font=font, fill=(0, 0, 0, 140), stroke_width=stroke,
                  stroke_fill=(0, 0, 0, 140))
        draw.text((x, y), line, font=font, fill=(255, 255, 255, 255), stroke_width=stroke,
                  stroke_fill=(0, 0, 0, 255))
    image.save(path)


def srt_time(t):
    ms = int(round(t * 1000))
    return f'{ms // 3600000:02}:{ms // 60000 % 60:02}:{ms // 1000 % 60:02},{ms % 1000:03}'


def voiceforge(script, config, out_dir, extra=()):
    # VoiceForge lives outside the repo: VOICEFORGE_HOME is its framework folder, the venv sits next to it
    if not VOICEFORGE_HOME:
        raise SystemExit('set VOICEFORGE_HOME (the VoiceForge framework folder; Gemini also needs GOOGLE_CLOUD_PROJECT)')
    command = os.path.join(os.path.dirname(VOICEFORGE_HOME), '.venv', 'bin', 'voiceforge')
    result = subprocess.run([command, 'render', script, '--config', config, '-o', out_dir, *extra],
                            capture_output=True, text=True)
    if result.returncode != 0:
        raise SystemExit(f'voiceforge failed:\n{result.stdout[-2000:]}\n{result.stderr[-3000:]}')
    name = os.path.splitext(os.path.basename(script))[0]
    # The spend report of a paid backend (tokens, dollars): this run and the whole script
    for line in result.stdout.splitlines():
        if ': this run ' in line or ': whole script ' in line or ': rate $' in line:
            print(f'{name}: {line}')
    return (json.load(open(os.path.join(out_dir, f'{name}.timeline.json'))),
            os.path.join(out_dir, f'{name}.flac'))


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('project')
    parser.add_argument('--no-voice', action='store_true', help='same timing, no audio track')
    parser.add_argument('--out', help='output video (default: the project output)')
    args = parser.parse_args()

    base = os.path.dirname(os.path.abspath(args.project))
    project = yaml.safe_load(open(args.project))
    raw = os.path.join(base, project['raw'])
    markers = {m['name']: float(m['t'])
               for m in json.load(open(os.path.splitext(raw)[0] + '.markers.json'))['markers']}
    output = os.path.abspath(args.out) if args.out else os.path.join(base, project['output'])
    width, height = (int(v) for v in project.get('size', '1920x1080').split('x'))
    fps = project.get('fps', 30)
    voice = project.get('voice', {})
    lead, tail = voice.get('lead', 0.4), voice.get('tail', 0.5)
    subs = {'size': 38, 'max_chars': 70, 'bottom': 56, 'caption_size': 52, 'caption_time': 3.0,
            **project.get('subtitles', {})}
    build = output + '.build'
    os.makedirs(build, exist_ok=True)

    clips = []
    for n, clip in enumerate(project['clips']):
        start, end = parse_time(clip['from'], markers), parse_time(clip['to'], markers)
        speed = float(clip.get('speed', 1))
        if end <= start:
            raise SystemExit(f'clip {n}: {clip["from"]} -> {clip["to"]} is empty ({start:.3f} .. {end:.3f})')
        clips.append({'n': n, 'id': f'c{n:02}', 'start': round(start, 3), 'end': round(end, 3), 'speed': speed,
                      'video': round((end - start) / speed, 3), 'caption': clip.get('caption'),
                      'say': clip.get('say'), 'role': clip.get('role', 'a')})

    # Measure every line alone, then lay the clips out: a clip lasts its video or its line, whichever is longer
    config = os.path.join(build, 'voiceforge.yaml')
    with open(config, 'w') as out:
        yaml.safe_dump({'backend': voice.get('backend', 'gemini'), 'voices': voice.get('voices', {}),
                        'render': {'gap': 0.2, 'fit': 'speed', 'max_speedup': 1.1, 'tail': 0.3},
                        'backends': voice.get('backends', {})}, out, allow_unicode=True, sort_keys=False)
    spoken = [c for c in clips if c['say']]
    durations = {}
    if spoken:
        with open(os.path.join(build, 'lines.vfs'), 'w') as out:
            out.write('---\ntitle: lines\n---\n')
            for c in spoken:
                out.write(f'{c["role"].upper()}#{c["id"]}: {c["say"]}\n')
        timeline, _ = voiceforge(os.path.join(build, 'lines.vfs'), config, os.path.join(build, 'lines'))
        durations = {line['id']: line['duration'] for line in timeline['lines']}
    at = 0.0
    for c in clips:
        needed = lead + durations[c['id']] + tail if c['id'] in durations else 0.0
        c['length'] = round(max(c['video'], needed), 3)
        c['hold'] = round(c['length'] - c['video'], 3)
        c['at'] = round(at, 3)
        at += c['length']
    total = round(at, 3)

    # Place the lines on the cut's timeline
    windows = {}
    audio = None
    if spoken:
        with open(os.path.join(build, 'voice.vfs'), 'w') as out:
            out.write(f'---\ntitle: voice\nlength: {total}\n---\n')
            for c in spoken:
                window = (c['at'] + lead, c['at'] + c['length'] - tail + 0.25)
                out.write(f'[{window[0]:.2f}-{window[1]:.2f}] {c["role"].upper()}#{c["id"]}: {c["say"]}\n')
        timeline, audio = voiceforge(os.path.join(build, 'voice.vfs'), config, os.path.join(build, 'voice'),
                                     ['--fit', 'speed'])
        windows = {line['id']: (line['start'], line['end']) for line in timeline['lines']}

    # Subtitles: the line's sentences, timed by their share of its characters
    overlays, srt = [], []
    for c in clips:
        if c['caption']:
            path = os.path.join(build, f'cap-{c["id"]}.png')
            text_png(path, c['caption'], subs['caption_size'], 60)
            overlays.append((path, 'H*0.14', c['at'] + 0.4, c['at'] + 0.4 + subs['caption_time']))
        if c['id'] not in windows:
            continue
        begin, finish = windows[c['id']]
        parts = sentences(c['say'])
        chars = sum(len(p) for p in parts)
        t = begin
        for i, part in enumerate(parts):
            span = (finish - begin) * len(part) / chars
            path = os.path.join(build, f'sub-{c["id"]}-{i}.png')
            text_png(path, part, subs['size'], subs['max_chars'])
            overlays.append((path, f'H-h-{subs["bottom"]}', t, t + span))
            srt.append((t, t + span, part))
            t += span
    with open(os.path.splitext(output)[0] + '.srt', 'w') as out:
        for i, (a, b, text) in enumerate(srt, 1):
            out.write(f'{i}\n{srt_time(a)} --> {srt_time(b)}\n{text}\n\n')

    # One ffmpeg graph: trimmed clips (sped up, padded to the size, held), concatenated, overlays, fades
    graph = []
    for c in clips:
        chain = f'[0:v]trim=start={c["start"]:.3f}:end={c["end"]:.3f},setpts=PTS-STARTPTS'
        if c['speed'] != 1:
            chain += f',setpts=PTS/{c["speed"]}'
        chain += (f',scale={width}:{height}:force_original_aspect_ratio=decrease:flags=lanczos,'
                  f'pad={width}:{height}:(ow-iw)/2:(oh-ih)/2:black,fps={fps},setsar=1')
        if c['hold'] > 0:
            chain += f',tpad=stop_mode=clone:stop_duration={c["hold"]:.3f}'
        graph.append(chain + f'[v{c["n"]}]')
    graph.append(''.join(f'[v{c["n"]}]' for c in clips) + f'concat=n={len(clips)}:v=1:a=0[o0]')
    inputs = ['-i', raw]
    for i, (path, y, a, b) in enumerate(overlays):
        inputs += ['-i', path]
        graph.append(f"[o{i}][{i + 1}:v]overlay=x=(W-w)/2:y={y}:enable='between(t,{a:.3f},{b:.3f})'[o{i + 1}]")
    graph.append(f'[o{len(overlays)}]fade=t=in:st=0:d=0.6,fade=t=out:st={total - 0.8:.3f}:d=0.8,'
                 f'format=yuv420p[vout]')
    maps = ['-map', '[vout]']
    if audio and not args.no_voice:
        inputs += ['-i', audio]
        graph.append(f'[{len(overlays) + 1}:a]apad,atrim=0:{total:.3f}[aout]')
        maps += ['-map', '[aout]', '-c:a', 'aac', '-b:a', '192k']
    with open(os.path.join(build, 'graph.txt'), 'w') as out:
        out.write(';\n'.join(graph))
    command = (['ffmpeg', '-hide_banner', '-loglevel', 'error', '-y'] + inputs +
               ['-/filter_complex', os.path.join(build, 'graph.txt')] + maps +
               ['-c:v', 'h264_videotoolbox' if sys.platform == 'darwin' else 'libx264', '-b:v', '8M',
                '-t', f'{total:.3f}', '-movflags', '+faststart', output])
    subprocess.run(command, check=True)
    with open(os.path.splitext(output)[0] + '.cut.json', 'w') as out:
        json.dump({'output': output, 'length': total, 'clips': clips}, out, ensure_ascii=False, indent=1)
    print(f'{output}: {total:.1f} s, {len(clips)} clips, {len(srt)} subtitles')


if __name__ == '__main__':
    main()

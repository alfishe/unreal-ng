#!/usr/bin/env python3
"""Screen recorder for demo videos: films a macOS screen (AVFoundation) or an X11 display through ffmpeg, cropped to
an area, with named markers written next to the video (take.mp4 -> take.markers.json) for montage.py.

    with ScreenRecorder('avf:Capture screen 1', 'take.mp4', size='2560x1408', offset='+0,40', fps=30) as rec:
        rec.mark('start', 'full')
        ...
        rec.mark('done', 'full')

Display: 'avf:<device name>' (a name from `ffmpeg -f avfoundation -list_devices true -i ""`) or 'x11:<display>'.
Marker times are seconds from the first captured frame. ffmpeg's log goes to <video>.ffmpeg.log.
"""
import json
import os
import re
import subprocess
import threading
import time


def avfoundation_index(name):
    listing = subprocess.run(['ffmpeg', '-hide_banner', '-f', 'avfoundation', '-list_devices', 'true', '-i', ''],
                             capture_output=True, text=True).stderr
    video = listing.split('audio devices')[0]
    for line in video.splitlines():
        match = re.search(r'\[(\d+)\] (.+?)\s*$', line)
        if match and match.group(2) == name:
            return match.group(1)
    raise SystemExit(f'no AVFoundation video device "{name}" (Screen Recording permission lost?):\n{video}')


class ScreenRecorder:
    def __init__(self, display, video, size, offset='+0,0', fps=30, bitrate='12M'):
        self.display, self.video, self.size, self.fps = display, video, size, fps
        width, height = (int(v) for v in size.split('x'))
        x, y = (int(v) for v in offset.lstrip('+').split(','))
        crop = f'crop={width}:{height}:{x}:{y}'
        if display.startswith('avf:'):
            source = ['-f', 'avfoundation', '-capture_cursor', '1', '-framerate', str(fps),
                      '-pixel_format', 'nv12', '-i', f'{avfoundation_index(display[4:])}:none']
            encoder = ['-c:v', 'h264_videotoolbox', '-b:v', bitrate]
        elif display.startswith('x11:'):
            source = ['-f', 'x11grab', '-framerate', str(fps), '-i', display[4:]]
            encoder = ['-c:v', 'libx264', '-preset', 'veryfast', '-crf', '20']
        else:
            raise ValueError(f'display {display}: avf:<name> or x11:<display>')
        self.command = (['ffmpeg', '-hide_banner', '-y'] + source +
                        ['-vf', f'{crop},fps={fps},format=yuv420p'] + encoder + ['-movflags', '+faststart', video])
        self.markers = []
        self.started = None
        self.process = None

    def _watch(self, log):
        # The first progress report pins marker time zero (progress lines end in \r, not \n)
        while True:
            chunk = self.process.stderr.read1(4096)
            if not chunk:
                break
            log.write(chunk)
            match = re.search(rb'time=(\d+):(\d+):([\d.]+)', chunk) if self.started is None else None
            if match:
                # The report comes a while after the first frame: subtract the video time it already has
                h, m, sec = match.groups()
                self.started = time.monotonic() - (int(h) * 3600 + int(m) * 60 + float(sec))
        log.close()

    def __enter__(self):
        log = open(self.video + '.ffmpeg.log', 'wb')
        self.process = subprocess.Popen(self.command, stdin=subprocess.PIPE, stderr=subprocess.PIPE)
        self.launched = time.monotonic()
        threading.Thread(target=self._watch, args=(log,), daemon=True).start()
        deadline = time.monotonic() + 15
        while self.started is None and self.process.poll() is None and time.monotonic() < deadline:
            time.sleep(0.05)
        if self.process.poll() is not None:
            raise SystemExit(f'ffmpeg exited at start, see {self.video}.ffmpeg.log')
        if self.started is None:
            self.started = self.launched
        return self

    def now(self):
        return round(time.monotonic() - self.started, 3)

    def mark(self, name, note=''):
        self.markers.append({'name': name, 't': self.now(), 'note': note})

    def __exit__(self, *exc):
        self.mark('end')
        try:
            self.process.stdin.write(b'q')
            self.process.stdin.close()
            self.process.wait(timeout=30)
        except (OSError, subprocess.TimeoutExpired):
            self.process.terminate()
            self.process.wait()
        # The progress clock runs behind the capture by the encoder's latency: the file ends at the 'end' marker
        probe = subprocess.run(['ffprobe', '-v', 'error', '-show_entries', 'format=duration', '-of', 'csv=p=0',
                                self.video], capture_output=True, text=True).stdout.strip()
        if probe:
            shift = float(probe) - self.markers[-1]['t']
            for marker in self.markers:
                marker['t'] = round(max(0.0, marker['t'] + shift), 3)
        with open(os.path.splitext(self.video)[0] + '.markers.json', 'w') as out:
            json.dump({'video': os.path.basename(self.video), 'display': self.display, 'size': self.size,
                       'fps': self.fps, 'markers': self.markers}, out, ensure_ascii=False, indent=1)
        return False


if __name__ == '__main__':
    import sys
    if len(sys.argv) < 3:
        raise SystemExit('screenrecord.py <display> <video> [seconds] [size] [offset]: a test take')
    seconds = float(sys.argv[3]) if len(sys.argv) > 3 else 3
    with ScreenRecorder(sys.argv[1], sys.argv[2], sys.argv[4] if len(sys.argv) > 4 else '2560x1408',
                        sys.argv[5] if len(sys.argv) > 5 else '+0,40') as rec:
        rec.mark('start')
        time.sleep(seconds)
    print(open(os.path.splitext(sys.argv[2])[0] + '.markers.json').read())

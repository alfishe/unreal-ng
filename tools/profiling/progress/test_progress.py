#!/usr/bin/env python3
"""progress.py's comparison on made-up recordings: python3 tools/profiling/progress/test_progress.py"""

import contextlib
import io
import json
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import progress  # noqa: E402


def recording(label, steps_per_frame, pictures_per_frame, frames=1000, every=10, start=100, frame_seconds=0.02048):
    rows = []
    for frame in range(0, frames + 1, every):
        steps = int(frame * steps_per_frame)
        pictures = int(frame * pictures_per_frame)
        rows.append([frame, (start + steps) % 65536, pictures % 256, steps, pictures])
    counters = {'steps': {'page': 9, 'offset': 0x3345, 'size': 2}, 'pictures': {'page': 8, 'offset': 0, 'size': 1}}
    return {'format': 'unreal-ng progress', 'label': label, 'frame_seconds': frame_seconds, 'counters': counters,
            'columns': ['frame', 'steps_raw', 'pictures_raw', 'steps', 'pictures'], 'rows': rows}


class ProgressTest(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory(dir=os.environ.get('TMPDIR'))

    def tearDown(self):
        self.folder.cleanup()

    def write(self, data):
        path = os.path.join(self.folder.name, data['label'] + '.json')
        with open(path, 'w') as f:
            json.dump(data, f)
        return path

    def compare(self, *paths, by=None):
        out = io.StringIO()
        argv = ['compare', *paths] + (['--by', by] if by else [])
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
            code = progress.main(argv)
        return code, out.getvalue()

    def test_counter_arguments(self):
        self.assertEqual(progress.parse_counter('steps=9:0x3345:2'), ('steps', 9, 0x3345, 2))
        self.assertEqual(progress.parse_counter('pics=8:#1234'), ('pics', 8, 0x1234, 1))
        for bad in ('steps', 'steps=9', 'steps=9:1:3', '=9:1', 'steps=-1:0'):
            with self.assertRaises(Exception, msg=bad):
                progress.parse_counter(bad)

    def test_faster_build_is_faster_over_the_same_steps(self):
        # b makes 25 % more steps per frame and the same pictures per step: +25 % steps/s and pictures/s
        a = self.write(recording('a', 2.0, 0.5))
        b = self.write(recording('b', 2.5, 0.625, frames=800))
        code, text = self.compare(a, b)
        self.assertEqual(code, 0, text)
        self.assertIn('steps 0..2000', text)  # b covers 0..2000, a 0..2000: the span both cover
        line_b = [l for l in text.splitlines() if l.strip().startswith('b:')][0]
        self.assertIn('(+25.0%)', line_b)
        self.assertEqual(line_b.count('(+25.0%)'), 2, line_b)
        # seconds from frame_seconds: 1000 frames of 71680 T at 3.5 MHz = 20.48 s for a
        line_a = [l for l in text.splitlines() if l.strip().startswith('a:')][0]
        self.assertIn('1000 frames 20.48 s', line_a)

    def test_a_counter_that_wraps_counts_on(self):
        # the raw step counter wraps at 65536; the totals keep going and the span is taken from them
        a = self.write(recording('a', 100.0, 1.0, start=60000))
        code, text = self.compare(a, a)
        self.assertEqual(code, 0, text)
        self.assertIn('steps 0..100000', text)

    def test_no_shared_progress_and_unknown_counter(self):
        a = self.write(recording('a', 0.0, 0.0))
        self.assertEqual(self.compare(a, a)[0], 1)
        b = self.write(recording('b', 1.0, 1.0))
        self.assertEqual(self.compare(b, b, by='lives')[0], 2)

    def test_interpolation_inside_a_sample(self):
        rows = [[0, 0, 0], [10, 0, 100], [20, 0, 300]]
        self.assertEqual(progress.frame_at(rows, 2, 200), 15.0)
        self.assertEqual(progress.frame_at(rows, 2, 0), 0.0)
        self.assertEqual(progress.value_at(rows, 2, 5), 50.0)
        self.assertEqual(progress.value_at(rows, 2, 99), 300.0)


if __name__ == '__main__':
    unittest.main()

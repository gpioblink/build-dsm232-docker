#!/usr/bin/env python3
"""Exercise the host converter with synthetic, video-only clips."""
import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

ffmpeg = os.environ.get('FFMPEG', 'ffmpeg')
tool = [sys.executable, str(Path(__file__).with_name('prepare-video.py').resolve())]


def run(*args, ok=True):
    result = subprocess.run(tool + list(args), capture_output=True, text=True)
    if not ok:
        assert result.returncode != 0
        return
    assert not result.returncode, result.stderr
    return json.loads(result.stdout)


def media(*args):
    return subprocess.check_output([ffmpeg, '-nostdin', '-hide_banner', '-loglevel', 'error', *args])


def check_fit(name, frame_size, sar, box):
    source, dest = name + ' input.mp4', name + ' output.mp4'
    media('-f', 'lavfi', '-i', f'color=white:s={frame_size}:r=60:d=0.25', '-vf', 'setsar=' + sar,
          '-c:v', 'libx264', '-pix_fmt', 'yuv420p', source)
    info = run(source, dest)
    assert not info['warnings']
    assert info['sps']['profile_idc'] == 77 and info['sps']['max_num_ref_frames'] == 1
    assert info['sps']['max_dec_frame_buffering'] <= 4
    assert info['sps']['max_num_reorder_frames'] == 0
    assert '1920x1080' in info['video'] and '30 fps' in info['video']
    assert run('--check', dest) == info
    raw = media('-i', dest, '-frames:v', '1', '-f', 'rawvideo', '-pix_fmt', 'gray', '-')
    assert len(raw) == 1920 * 1080
    row = raw[540*1920:541*1920]
    column = raw[960::1920]
    for line, goal in zip((row, column), box):
        assert abs(sum(x > 127 for x in line) - goal) <= 2
        assert abs(next(i for i, x in enumerate(line) if x > 127) - (len(line)-goal)/2) <= 2
    data = Path(dest).read_bytes()
    assert 0 < data.index(b'moov') < data.index(b'mdat')
    run(source, dest, ok=False)
    assert data == Path(dest).read_bytes()
    run(source, 'bad.ts', ok=False)


def main():
    with TemporaryDirectory() as work:
        old = os.getcwd()
        try:
            os.chdir(work)
            check_fit('anamorphic', '720x576', '16/15', (1440, 1080))
            check_fit('portrait', '360x640', '1', (606, 1080))
            check_fit('wide', '960x400', '1', (1920, 800))
            media('-f', 'lavfi', '-i', 'testsrc2=s=1920x1080:r=24:d=0.5', '-c:v', 'libx264',
                  '-refs', '7', '-level:v', '5.0', '-bf', '0', 'seven.mp4')
            media('-i', 'seven.mp4', '-c:v', 'copy', 'seven.ts')
            for file in ('seven.mp4', 'seven.ts'):
                report = run('--check', file)
                assert report['sps']['max_num_ref_frames'] == 7 and report['warnings']
            Path('invalid.ts').write_bytes(b'broken')
            run('--check', 'invalid.ts', ok=False)
            run('--check', 'missing.mp4', ok=False)
        finally:
            os.chdir(old)
    print('PASS: reference warnings, MP4/TS inspection, 1080p30 Main conversion, aspect ratio, faststart, no overwrite')


if __name__ == '__main__':
    main()

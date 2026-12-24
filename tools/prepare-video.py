#!/usr/bin/env python3
"""Inspect an AVC sequence header or prepare a local MP4 for the DSM-232 player."""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
from tempfile import TemporaryDirectory

FIELDS = {
    'profile_idc', 'level_idc', 'max_num_ref_frames', 'max_dec_frame_buffering',
    'max_num_reorder_frames', 'frame_mbs_only_flag', 'chroma_format_idc',
    'bit_depth_luma_minus8', 'bit_depth_chroma_minus8',
    'pic_width_in_mbs_minus1', 'pic_height_in_map_units_minus1',
    'frame_crop_top_offset', 'frame_crop_bottom_offset', 'frame_crop_left_offset', 'frame_crop_right_offset',
}
LIMIT = (1 << 32) - 1  # FAT32 file size limit


def video_prefix(path):
    """First video PES from an ordinary clear 188-byte TS. No timestamps are inferred."""
    packet_id = None
    data = bytearray()
    with path.open('rb') as f:
        for _ in range(20000):
            p = f.read(188)
            if len(p) != 188 or p[0] != 0x47:
                break
            if p[3] & 0xc0:
                raise ValueError('Scrambled TS is unsupported.')
            if not p[3] & 16 or p[1] & 128:
                continue
            pid = ((p[1] & 31) << 8) | p[2]
            off = 5 + p[4] if p[3] & 32 else 4
            if p[1] & 64:
                if p[off:off+3] != b'\0\0\1' or off + 9 > 188 or p[off+3] >> 4 != 14:
                    continue
                if packet_id is None:
                    packet_id = pid
                off += 9 + p[off+8]
            if pid == packet_id:
                data.extend(p[off:])
                if len(data) > 262144:
                    break
    return bytes(data)


def inspect_header(ffmpeg, source):
    """Use the actual SPS. The decoder's ffprobe refs value can differ."""
    data = None
    if source.suffix.lower() == '.ts':
        # An elementary stream also works with builds lacking a working TS demuxer.
        data = video_prefix(source)
        if not data:
            raise ValueError('No video prefix found in the first 20,000 TS packets.')
        reader = ['-f', 'h264', '-i', 'pipe:0']
    else:
        reader = ['-protocol_whitelist', 'file', '-i', str(source)]
    result = subprocess.run([
        ffmpeg, '-nostdin', '-hide_banner', '-loglevel', 'info', *reader,
        '-map', '0:V:0', '-c:v', 'copy', '-frames:v', '1',
        '-bsf:v', 'trace_headers', '-f', 'null', '-',
    ], input=data, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    trace = result.stderr.decode(errors='replace')
    if result.returncode and source.suffix.lower() not in ('.h264', '.264'):
        raise ValueError(f'FFmpeg header check failed ({result.returncode}). '
                         'Use an FFmpeg build with trace_headers support and a valid AVC file.')
    values = {}
    pattern = r'^\[trace_headers [^\]]+\]\s+\d+\s+(\w+)\s+[01]+\s*=\s*(\d+)\s*$'
    for key, value in re.findall(pattern, trace, re.M):
        if key == 'profile_idc' and key in values:
            break
        if key in FIELDS:
            values[key] = int(value)
    if values.get('profile_idc') not in (66, 77, 88, 100, 110, 122, 244) or 'max_num_ref_frames' not in values:
        raise ValueError('No supported AVC sequence parameter set in first video stream.')
    summary = next((line.strip() for line in trace.splitlines()
                    if 'Video: h264 ' in line and 'Stream #' in line), None)
    if summary and data:
        summary = re.sub(r', [0-9.]+ fps,.*', '', summary)
    warnings = []
    if result.returncode:
        warnings.append('SPS only. No complete video packet was verified.')
    # A standalone SPS may not provide a container summary. For 4:2:0 the
    # crop unit is 2 pixels horizontally and 2 pixels per field vertically.
    full_hd = False
    if values.get('chroma_format_idc', 1) == 1:
        width = 16 * (values.get('pic_width_in_mbs_minus1', -1) + 1)
        height = 16 * (values.get('pic_height_in_map_units_minus1', -1) + 1)
        width -= 2 * (values.get('frame_crop_left_offset', 0) + values.get('frame_crop_right_offset', 0))
        height -= 2 * (values.get('frame_crop_top_offset', 0) + values.get('frame_crop_bottom_offset', 0))
        height *= 2 - values.get('frame_mbs_only_flag', 1)
        full_hd = (width, height) == (1920, 1080)
        if width > 0 and height > 0 and (not summary or 'h264, none' in summary):
            summary = f'H.264 {width}x{height} (SPS)'
    for field in ('max_num_ref_frames', 'max_dec_frame_buffering'):
        if values.get(field, 0) > 4:
            if full_hd:
                warnings.append(f'{field} exceeds 4. Observed in failed 1080p samples.')
            else:
                warnings.append(f'{field} exceeds the 1080p target. '
                                'The limit depends on resolution. A 720p sample with 7 frames played.')
    if (values.get('bit_depth_luma_minus8', 0) or values.get('bit_depth_chroma_minus8', 0)
            or values.get('chroma_format_idc', 1) != 1):
        warnings.append('Outside the tested 8-bit 4:2:0 format.')
    if not values.get('frame_mbs_only_flag'):
        warnings.append('Field coding is outside the tested progressive format.')
    if values.get('pic_width_in_mbs_minus1', 0) >= 120 or values.get('pic_height_in_map_units_minus1', 0) >= 68:
        warnings.append('Coded dimensions exceed 1920x1088.')
    if source.stat().st_size > LIMIT:
        warnings.append('File exceeds the FAT32 size limit.')
    return {'video': summary, 'sps': values, 'warnings': warnings}


def check_output(report):
    sps = report['sps']
    required = {'profile_idc': 77, 'level_idc': 41, 'max_num_ref_frames': 1,
                'frame_mbs_only_flag': 1, 'pic_width_in_mbs_minus1': 119,
                'pic_height_in_map_units_minus1': 67}
    if (report['warnings'] or sps.get('max_dec_frame_buffering', 5) > 4
            or any(sps.get(key) != number for key, number in required.items())):
        raise ValueError('Output failed the 1080p Main reference-frame check.')


def encode(ffmpeg, source, target):
    # Preserve display aspect ratio, including anamorphic sources, with even dimensions.
    filters = ("yadif=deint=interlaced,fps=30,"
               "scale='if(gte(dar,16/9),1920,max(2,trunc(540*dar)*2))':"
               "'if(gte(dar,16/9),max(2,trunc(960/dar)*2),1080)',"
               "setsar=1,pad=1920:1080:(ow-iw)/2:(oh-ih)/2")
    subprocess.run([
        ffmpeg, '-nostdin', '-hide_banner', '-loglevel', 'warning', '-n',
        '-protocol_whitelist', 'file', '-i', str(source), '-map', '0:V:0', '-map', '0:a:0?',
        '-map_metadata', '-1', '-map_chapters', '-1', '-vf', filters,
        '-c:v', 'libx264', '-profile:v', 'main', '-level:v', '4.1', '-pix_fmt', 'yuv420p',
        '-refs', '1', '-bf', '0', '-g', '60', '-crf', '21', '-maxrate', '4M', '-bufsize', '8M',
        '-c:a', 'aac', '-profile:a', 'aac_low', '-ar', '48000', '-ac', '2', '-b:a', '128k',
        '-movflags', '+faststart', str(target),
    ], check=True)
    if target.stat().st_size > LIMIT:
        raise ValueError('Output exceeds the FAT32 file limit. Split the source into shorter clips.')


def convert(ffmpeg, source, target):
    if target.suffix.lower() != '.mp4' or target.exists() or target.is_symlink():
        raise ValueError('Choose a new .mp4 output path.')
    # Keep partial files out of the final path, even if the header check fails.
    with TemporaryDirectory(dir=target.parent) as work:
        temp = Path(work) / 'video.mp4'
        encode(ffmpeg, source, temp)
        report = inspect_header(ffmpeg, temp)
        check_output(report)
        with target.open('xb'):
            pass
        try:
            temp.replace(target)
        except OSError:
            target.unlink()
            raise
        return report


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--ffmpeg', default=os.environ.get('FFMPEG', 'ffmpeg'))
    p.add_argument('--check', action='store_true', help='print the first H.264 header without converting')
    p.add_argument('input', type=Path)
    p.add_argument('output', type=Path, nargs='?')
    args = p.parse_args()
    if args.check != (args.output is None):
        p.error('use --check INPUT or INPUT OUTPUT.mp4')
    source = args.input.resolve()
    if not source.is_file():
        p.error('input must be a local file')
    try:
        if args.check:
            report = inspect_header(args.ffmpeg, source)
        else:
            report = convert(args.ffmpeg, source, args.output.absolute())
        print(json.dumps(report, indent=2))
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        sys.exit(str(exc))


if __name__ == '__main__':
    main()

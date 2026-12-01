#!/usr/bin/env python3
import argparse
import array
import json
import statistics
import subprocess
from pathlib import Path


def run(*args):
    return subprocess.check_output(args)


def metadata(path, stream, entries):
    return json.loads(run('ffprobe', '-v', 'error', '-select_streams', stream,
                          '-show_frames', '-show_entries', 'frame=' + entries, '-of', 'json', path))['frames']


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("recording", type=Path)
    parser.add_argument("--max-offset-ms", type=float, default=45)
    parser.add_argument("--min-median-ms", type=float)
    args = parser.parse_args()
    path = args.recording
    video = run('ffmpeg', '-v', 'error', '-i', path, '-map', '0:v:0',
                '-vf', 'scale=1:1:flags=area,format=gray', '-fps_mode', 'passthrough',
                '-pix_fmt', 'gray', '-f', 'rawvideo', '-')
    video_pts = metadata(path, 'v:0', 'best_effort_timestamp_time')
    assert len(video) == len(video_pts), (len(video), len(video_pts))
    flashes = [float(frame['best_effort_timestamp_time']) for i, frame in enumerate(video_pts)
               if video[i] > 180 and (i == 0 or video[i - 1] <= 180)]

    pcm = array.array('f')
    pcm.frombytes(run('ffmpeg', '-v', 'error', '-i', path, '-map', '0:a:0',
                      '-ac', '1', '-f', 'f32le', '-'))
    audio_pts = metadata(path, 'a:0', 'best_effort_timestamp_time,nb_samples')
    assert len(pcm) == sum(int(frame['nb_samples']) for frame in audio_pts), (len(pcm), len(audio_pts))
    tone_times = []
    last_activity = -1.0
    cursor = 0
    for frame in audio_pts:
        pts = float(frame['best_effort_timestamp_time'])
        length = int(frame['nb_samples'])
        for idx, sample in enumerate(pcm[cursor:cursor + length]):
            if abs(sample) > .015:
                time = pts + idx / 48000
                if time - last_activity > .3:
                    tone_times.append(time)
                last_activity = time
        cursor += length

    matches = [min(range(len(flashes)), key=lambda index: abs(flashes[index] - time))
               for time in tone_times]
    offsets = [(time - flashes[index]) * 1000 for time, index in zip(tone_times, matches)]
    unmatched = sorted(set(range(len(flashes))) - set(matches))
    stable_offsets = [offset for time, offset in zip(tone_times, offsets) if time >= 15]
    stable_missing = [flashes[index] for index in unmatched if flashes[index] >= 15]
    beginning = stable_offsets[:60]
    end = stable_offsets[-60:]
    drift = statistics.median(end) - statistics.median(beginning) if beginning else None
    print(json.dumps({"file": str(path), "video_frames": len(video_pts), "audio_samples": len(pcm),
                      "flashes": flashes, "tone_onsets": tone_times,
                      "audio_minus_video_ms": [round(value, 2) for value in offsets],
                      "median_ms": round(statistics.median(offsets), 2),
                      "p95_absolute_ms": round(statistics.quantiles(list(map(abs, offsets)), n=20)[18], 2),
                      "stable_median_first_vs_last_minute_delta_ms": round(drift, 2) if drift is not None else None,
                      "unmatched_flashes": [flashes[index] for index in unmatched],
                      "unmatched_flashes_after_second_15": stable_missing,
                      "maximum_absolute_ms": round(max(map(abs, offsets)), 2)}, indent=2))
    assert len(flashes) >= 13 and len(tone_times) >= 9 and len(flashes) - len(tone_times) >= 2, (flashes, tone_times)
    assert len(matches) == len(set(matches)), matches
    assert not stable_missing, stable_missing
    assert max(map(abs, offsets)) < args.max_offset_ms, offsets
    if args.min_median_ms is not None:
        assert statistics.median(offsets) >= args.min_median_ms, offsets


if __name__ == '__main__':
    main()

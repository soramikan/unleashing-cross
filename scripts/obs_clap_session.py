# The hand clap check of spec chapter 13, in a separate portable copy of OBS, so the real settings are not touched.
#
# Records the camera, the mixer's master (track 1) and OBS's own microphone input (track 2) in one file, then finds each
# clap. Track 2 is a reference that does not depend on the camera. The frames around each clap are saved as a sheet.
#
#   obs_clap_session.py --mic 0 --seconds 45                 real run with Babyface
#   obs_clap_session.py --dry-run --seconds 15               no ASIO and no camera, a stand-in writes clicks
#   obs_clap_session.py --analyze <file.mkv>                 analysis only
import argparse
import glob
import json
import os
import re
import subprocess
import sys
import time

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from obs_gui_check import FFMPEG, SOURCE_KIND, Ws

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PORTABLE = os.path.join(ROOT, "build", "obs-portable-32.2.2")
RUNNER = os.path.join(ROOT, "build", "engine-runner", "engine_runner_artefacts", "Release", "engine_runner.exe")
WRITER = os.path.join(ROOT, "build", "obs", "test_obs.exe")
OUT = os.path.join(ROOT, "build", "clap")
RATE = 48000


def read_track(path, index):
    raw = subprocess.run(
        [FFMPEG, "-v", "error", "-copyts", "-i", path, "-map", f"0:a:{index}", "-af", "aresample=async=1:first_pts=0", "-ac", "1", "-ar", str(RATE), "-f", "f32le", "-"],
        capture_output=True,
    ).stdout
    return np.frombuffer(raw, dtype=np.float32)


def find_onsets(x, spacing=0.5):
    """Start of each loud, short sound."""
    if x.size == 0:
        return []
    envelope = np.abs(x)
    top = float(envelope.max())
    if top < 0.003:
        return []
    onsets = []
    i = 0
    n = x.size
    threshold = top * 0.25
    while i < n:
        if envelope[i] >= threshold:
            window = envelope[i: i + int(0.02 * RATE)]
            local = float(window.max())
            back = max(0, i - int(0.01 * RATE))
            head = envelope[back: i + 1]
            above = np.nonzero(head >= local * 0.1)[0]
            start = back + int(above[0]) if above.size else i
            onsets.append((start / RATE, local))
            i += int(spacing * RATE)
        else:
            i += 1
    return onsets


def lag_ms(a, b, center, reach=0.15):
    """How much later b is than a around center, by the best match of the two signals."""
    half = int(0.06 * RATE)
    c = int(center * RATE)
    if c - half < 0 or c + half >= a.size:
        return None, 0.0
    part = a[c - half: c + half]
    if part.size == 0 or float(np.abs(part).max()) == 0.0:
        return None, 0.0
    best = None
    best_score = -2.0
    limit = int(reach * RATE)
    for lag in range(-limit, limit + 1):
        start = c - half + lag
        end = c + half + lag
        if start < 0 or end >= b.size:
            continue
        other = b[start:end]
        denominator = float(np.sqrt(np.dot(part, part) * np.dot(other, other)))
        if denominator == 0.0:
            continue
        score = float(np.dot(part, other)) / denominator
        if score > best_score:
            best_score = score
            best = lag
    return (None, 0.0) if best is None else (best * 1000.0 / RATE, best_score)


def frame_sheet(path, center, name):
    """Frames from 200 ms before to 200 ms after center, with each frame's time on it."""
    a, b = center - 0.2, center + 0.2
    sheet = os.path.join(OUT, f"{name}.png")
    label = "drawtext=fontfile='C\\:/Windows/Fonts/arial.ttf':text='%{pts\\:flt}':x=4:y=4:fontsize=20:fontcolor=yellow:box=1:boxcolor=black"
    done = subprocess.run(
        [FFMPEG, "-v", "info", "-y", "-copyts", "-ss", f"{max(0.0, a - 1.0):.3f}", "-i", path, "-map", "0:v:0",
         "-vf", f"select='between(t,{a:.3f},{b:.3f})',showinfo,{label},scale=320:-1,tile=6x5", "-vsync", "0", "-frames:v", "1", sheet],
        capture_output=True, text=True, errors="replace",
    )
    times = [float(m) for m in re.findall(r"pts_time:([0-9.]+)", done.stderr)]
    return sheet if os.path.exists(sheet) else None, times


def analyze(path, seconds_label=""):
    os.makedirs(OUT, exist_ok=True)
    master = read_track(path, 0)
    native = read_track(path, 1)
    print(f"file: {path}{seconds_label}")
    print(f"track 1 (mixer) {master.size / RATE:.1f} s peak {np.abs(master).max() if master.size else 0:.3f}")
    print(f"track 2 (OBS mic) {native.size / RATE:.1f} s peak {np.abs(native).max() if native.size else 0:.3f}")
    onsets = find_onsets(master)
    print(f"sounds found on track 1: {len(onsets)}")
    report = {"file": path, "claps": []}
    for k, (t, level) in enumerate(onsets[:12], 1):
        lag, score = lag_ms(master, native, t)
        sheet, times = frame_sheet(path, t, f"clap{k}")
        report["claps"].append({"index": k, "timeSeconds": round(t, 4), "level": round(level, 3), "obsMicLaterThanMixerMs": None if lag is None else round(lag, 2), "matchScore": round(score, 3), "sheet": sheet, "frameTimes": times})
        lag_text = "none" if lag is None else f"{lag:+.2f} ms (match {score:.2f})"
        print(f"  clap {k}: {t:.3f} s level {level:.3f} OBS mic relative to mixer: {lag_text} frames {len(times)}")
    lags = [c["obsMicLaterThanMixerMs"] for c in report["claps"] if c["obsMicLaterThanMixerMs"] is not None and c["matchScore"] > 0.5]
    if lags:
        print(f"OBS mic relative to mixer: mean {np.mean(lags):+.2f} ms, range {min(lags):+.2f} to {max(lags):+.2f} ms ({len(lags)} claps)")
    with open(os.path.join(OUT, "clap-report.json"), "w", encoding="utf-8") as f:
        json.dump(report, f, ensure_ascii=False, indent=1)
    return report


def pick(ws, input_name, prop, wanted):
    items = ws.request("GetInputPropertiesListPropertyItems", inputName=input_name, propertyName=prop)["propertyItems"]
    for item in items:
        if wanted.lower() in item["itemName"].lower() and item.get("itemValue"):
            return item["itemValue"], item["itemName"]
    raise RuntimeError(f"{wanted} not found in {[i['itemName'] for i in items]}")


def session(args):
    subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", os.path.join(ROOT, "scripts", "setup-obs-portable.ps1"), "-Clap"], check=True, stdout=subprocess.DEVNULL)
    bin_dir = os.path.join(PORTABLE, "bin", "64bit")
    for old in glob.glob(os.path.join(PORTABLE, "recordings", "*")):
        os.remove(old)
    env = dict(os.environ)
    env["PATH"] = bin_dir + os.pathsep + env["PATH"]
    flags = ["--portable", "--multi", "--disable-updater", "--disable-missing-files-check", "--disable-shutdown-check", "--profile", "unl", "--collection", "unl"]
    if args.dry_run:
        flags.append("--minimize-to-tray")
    obs = subprocess.Popen([os.path.join(bin_dir, "obs64.exe")] + flags, cwd=bin_dir)
    mixer = None
    mixer_log = None
    try:
        ws = None
        for _ in range(120):
            try:
                ws = Ws(4466)
                break
            except OSError:
                time.sleep(0.5)
        ws.identify()
        for _ in range(60):
            try:
                ws.request("GetVersion")
                break
            except RuntimeError:
                time.sleep(0.5)

        # 手拍子の音は本体のマスターとして届く。OBS 標準のマイク入力は基準として別のトラックへ
        ws.request("CreateInput", sceneName="unl", inputName="Unleashing", inputKind=SOURCE_KIND, inputSettings={}, sceneItemEnabled=True)
        ws.request("SetInputAudioTracks", inputName="Unleashing", inputAudioTracks={"1": True, "2": False, "3": False, "4": False, "5": False, "6": False})
        ws.request("CreateInput", sceneName="unl", inputName="obs-mic", inputKind="wasapi_input_capture", inputSettings={}, sceneItemEnabled=True)
        device, device_name = pick(ws, "obs-mic", "device_id", args.wasapi)
        ws.request("SetInputSettings", inputName="obs-mic", inputSettings={"device_id": device})
        ws.request("SetInputAudioTracks", inputName="obs-mic", inputAudioTracks={"1": False, "2": True, "3": False, "4": False, "5": False, "6": False})
        print(f"OBS mic: {device_name}", flush=True)
        if not args.dry_run:
            # 止めた状態で作ったソースは、後から設定を変えても動き出さない。
            # 一覧は使い捨てのソースで調べて、カメラは最初から動く形で作る
            ws.request("CreateInput", sceneName="unl", inputName="camera-list", inputKind="dshow_input", inputSettings={"active": False}, sceneItemEnabled=False)
            camera, camera_name = pick(ws, "camera-list", "video_device_id", args.camera)
            ws.request("RemoveInput", inputName="camera-list")
            ws.request("CreateInput", sceneName="unl", inputName="camera", inputKind="dshow_input", inputSettings={"video_device_id": camera, "last_video_device_id": camera, "res_type": 1, "resolution": "1280x720", "fps_matching": True}, sceneItemEnabled=True)
            ws.request("SetInputMute", inputName="camera", inputMuted=True)
            print(f"camera: {camera_name}", flush=True)

        if args.dry_run:
            mixer = subprocess.Popen([WRITER, "writer", "-", "-", str(args.seconds + 12)], cwd=bin_dir, env=env, stdout=subprocess.DEVNULL)
        else:
            os.makedirs(os.path.dirname(args.runner_log), exist_ok=True)
            mixer_log = open(args.runner_log, "w", encoding="utf-8")
            mixer = subprocess.Popen(
                [RUNNER, "--driver", "ASIO Fireface USB", "--endpoint", "ADAT (3+4)", "--out", "10", "--rate", "48000", "--mic", str(args.mic), "--no-pc-click", "--seconds", str(args.seconds + 15)],
                cwd=ROOT, stdout=mixer_log, stderr=subprocess.STDOUT,
            )
        time.sleep(5.0)
        if mixer.poll() is not None:
            raise RuntimeError(f"the mixer stopped at once (exit {mixer.returncode})")

        ws.request("StartRecord")
        print(f"recording {args.seconds} s: clap now", flush=True)
        time.sleep(args.seconds)
        path = ws.request("StopRecord")["outputPath"]
        print(f"recorded: {path}", flush=True)
        time.sleep(1.0)
    finally:
        if mixer is not None:
            mixer.wait(timeout=40) if not args.dry_run and mixer.poll() is None else None
            if mixer.poll() is None:
                mixer.kill()
        if mixer_log:
            mixer_log.close()
        obs.terminate()
        try:
            obs.wait(timeout=15)
        except subprocess.TimeoutExpired:
            obs.kill()
    return analyze(path)


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    parser = argparse.ArgumentParser()
    parser.add_argument("--mic", type=int, default=0)
    parser.add_argument("--seconds", type=int, default=45)
    parser.add_argument("--camera", default="c922")
    parser.add_argument("--wasapi", default="")   # 空なら --mic の番号から決める
    parser.add_argument("--dry-run", action="store_true")
    parser.add_argument("--analyze")
    parser.add_argument("--runner-log", default=os.path.join(ROOT, "docs", "evidence", "phase3-clap-runner.txt"))
    args = parser.parse_args()
    if not args.wasapi:
        args.wasapi = "Analog (1+2)" if args.mic < 2 else "Analog (3+4)"
    if args.analyze:
        analyze(args.analyze)
    else:
        session(args)

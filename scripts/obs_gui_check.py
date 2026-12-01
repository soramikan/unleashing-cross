# Checks the plugin in a real OBS window, using a portable copy so the real OBS settings are not touched.
# It talks to OBS through obs-websocket and never moves the mouse. A stand-in for the mixer feeds a click every 0.25 s.
# Usage: obs_gui_check.py <portable folder> <test_obs.exe> <out file> [--keep-open]
import base64
import glob
import json
import os
import shutil
import socket
import struct
import subprocess
import sys
import time


def find_ffmpeg():
    """ffmpeg comes from UNL_FFMPEG, the imageio_ffmpeg package or the PATH, in that order."""
    path = os.environ.get("UNL_FFMPEG")
    if path:
        return path
    try:
        import imageio_ffmpeg

        return imageio_ffmpeg.get_ffmpeg_exe()
    except ImportError:
        return shutil.which("ffmpeg") or "ffmpeg"


FFMPEG = find_ffmpeg()
SOURCE_KIND = "unleashing_mixer_source"
HIGH_VOLUME_METERS = 1 << 16


class Ws:
    def __init__(self, port):
        self.s = socket.create_connection(("127.0.0.1", port), timeout=15)
        key = base64.b64encode(os.urandom(16)).decode()
        self.s.sendall(
            (
                f"GET / HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                f"Sec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Protocol: obswebsocket.json\r\n\r\n"
            ).encode()
        )
        data = b""
        while b"\r\n\r\n" not in data:
            data += self.s.recv(4096)
        self.buffer = data.split(b"\r\n\r\n", 1)[1]
        self.next_id = 0
        self.events = []

    def _read(self, n):
        while len(self.buffer) < n:
            chunk = self.s.recv(65536)
            if not chunk:
                raise ConnectionError("closed")
            self.buffer += chunk
        out, self.buffer = self.buffer[:n], self.buffer[n:]
        return out

    def _frame(self, opcode, payload):
        mask = os.urandom(4)
        n = len(payload)
        if n < 126:
            head = bytes([0x80 | opcode, 0x80 | n])
        elif n < 65536:
            head = bytes([0x80 | opcode, 0x80 | 126]) + struct.pack(">H", n)
        else:
            head = bytes([0x80 | opcode, 0x80 | 127]) + struct.pack(">Q", n)
        masked = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
        self.s.sendall(head + mask + masked)

    def send(self, obj):
        self._frame(1, json.dumps(obj).encode())

    def recv(self):
        while True:
            first, second = self._read(2)
            opcode = first & 15
            n = second & 127
            if n == 126:
                n = struct.unpack(">H", self._read(2))[0]
            elif n == 127:
                n = struct.unpack(">Q", self._read(8))[0]
            payload = self._read(n)
            if opcode == 9:
                self._frame(10, payload)
            elif opcode == 1:
                return json.loads(payload)
            elif opcode == 8:
                raise ConnectionError("closed by OBS")

    def identify(self):
        hello = self.recv()
        assert hello["op"] == 0, hello
        self.send({"op": 1, "d": {"rpcVersion": 1, "eventSubscriptions": HIGH_VOLUME_METERS}})
        identified = self.recv()
        assert identified["op"] == 2, identified

    def request(self, kind, **data):
        self.next_id += 1
        rid = str(self.next_id)
        self.send({"op": 6, "d": {"requestType": kind, "requestId": rid, "requestData": data}})
        while True:
            m = self.recv()
            if m["op"] == 7 and m["d"]["requestId"] == rid:
                status = m["d"]["requestStatus"]
                if not status["result"]:
                    raise RuntimeError(f"{kind}: {status}")
                return m["d"].get("responseData", {})
            if m["op"] == 5:
                self.events.append(m["d"])

    def meter_peak(self, name, seconds):
        # 読まずにいた間のメーターの知らせを先に流す
        self.request("GetVersion")
        self.events.clear()
        peak = 0.0
        end = time.time() + seconds
        self.s.settimeout(2.0)
        while time.time() < end:
            m = self.recv()
            if m["op"] == 5 and m["d"]["eventType"] == "InputVolumeMeters":
                for i in m["d"]["eventData"]["inputs"]:
                    if i["inputName"] == name:
                        for channel in i["inputLevelsMul"]:
                            if channel:
                                peak = max(peak, channel[1])
        self.s.settimeout(15)
        return peak


results = []


def check(ok, name, detail=""):
    line = f"  {'ok  ' if ok else 'FAIL'} {name} {detail}".rstrip()
    print(line, flush=True)
    results.append((ok, line))


def recording_clicks(path):
    raw = subprocess.run([FFMPEG, "-v", "error", "-i", path, "-map", "0:a:0", "-f", "f32le", "-ac", "1", "-ar", "48000", "-"], capture_output=True).stdout
    n = len(raw) // 4
    samples = struct.unpack(f"<{n}f", raw[: n * 4])
    peaks = []
    i = 0
    while i < n:
        if abs(samples[i]) > 0.03:
            peaks.append(i)
            i += 2400
        else:
            i += 1
    return n, peaks


def main():
    folder, test_exe, out_file = sys.argv[1:4]
    keep_open = "--keep-open" in sys.argv
    bin_dir = os.path.join(folder, "bin", "64bit")
    logs = os.path.join(folder, "config", "obs-studio", "logs")
    for old in glob.glob(os.path.join(logs, "*.txt")):
        os.remove(old)
    for old in glob.glob(os.path.join(folder, "recordings", "*")):
        os.remove(old)

    env = dict(os.environ)
    env["PATH"] = bin_dir + os.pathsep + env["PATH"]
    obs = subprocess.Popen(
        [os.path.join(bin_dir, "obs64.exe"), "--portable", "--multi", "--disable-updater", "--disable-missing-files-check", "--disable-shutdown-check", "--profile", "unl", "--collection", "unl", "--minimize-to-tray"],
        cwd=bin_dir,
    )
    ws = None
    for _ in range(120):
        try:
            ws = Ws(4466)
            break
        except OSError:
            time.sleep(0.5)
    check(ws is not None, "OBS が起動して obs-websocket につながる")
    if ws is None:
        obs.kill()
        return 1
    ws.identify()
    version = None
    for _ in range(60):
        try:
            version = ws.request("GetVersion")
            break
        except RuntimeError:
            time.sleep(0.5)   # 画面の準備がまだ終わっていない
    check(version is not None, "OBS の準備が終わる")
    print(f"  OBS {version['obsVersion']}", flush=True)
    loaded_from = subprocess.run(
        ["powershell", "-NoProfile", "-Command", f"(Get-Process -Id {obs.pid}).Modules | Where-Object {{ $_.ModuleName -eq 'unleashing-obs.dll' }} | ForEach-Object {{ $_.FileName }}"],
        capture_output=True, text=True,
    ).stdout.strip()
    print(f"  読み込んだ DLL: {loaded_from}", flush=True)
    if "--expect-installed" in sys.argv:
        check(loaded_from.lower().startswith(r"c:\programdata\obs-studio\plugins\unleashing-obs"), "実際の置き場所から読み込む", loaded_from)
    kinds = ws.request("GetInputKindList", unversioned=True)["inputKinds"]
    check(SOURCE_KIND in kinds, "「ソースを追加」の一覧に出る種類として登録されている")

    # 本体がまだ動いていない状態でソースを作る
    ws.request("CreateInput", sceneName="unl", inputName="Unleashing", inputKind=SOURCE_KIND, inputSettings={}, sceneItemEnabled=True)
    silent = ws.meter_peak("Unleashing", 2.0)
    check(silent < 0.001, "本体が動いていない間は無音で OBS は動く", f"peak {silent:.4f}")
    active = ws.request("GetSourceActive", sourceName="Unleashing")
    check(active["videoActive"], "シーンの中で有効になっている")

    writer = subprocess.Popen([test_exe, "writer", "-", "-", "22"], cwd=bin_dir, env=env, stdout=subprocess.DEVNULL)
    time.sleep(2.0)
    level = ws.meter_peak("Unleashing", 3.0)
    check(level > 0.005, "本体が動くと音量メーターが振れる（人の操作なし）", f"peak {level:.3f}")

    ws.request("StartRecord")
    time.sleep(6.0)
    stopped = ws.request("StopRecord")
    path = stopped["outputPath"]
    time.sleep(0.5)
    n, peaks = recording_clicks(path)
    spacing = [(b - a) / 48.0 for a, b in zip(peaks, peaks[1:])]
    check(n > 3 * 48000 and abs(len(peaks) - n / 12000) <= 2, "録画にクリックが入っている", f"{len(peaks)} 個・{n / 48000:.1f} 秒")
    if spacing:
        check(max(abs(s - 250.0) for s in spacing) < 1.0, "録画の中でクリックの間隔が 250 ms のまま", f"{min(spacing):.2f}〜{max(spacing):.2f} ms")

    # 隠して戻す
    item = ws.request("GetSceneItemId", sceneName="unl", sourceName="Unleashing")["sceneItemId"]
    ws.request("SetSceneItemEnabled", sceneName="unl", sceneItemId=item, sceneItemEnabled=False)
    time.sleep(0.5)
    hidden = ws.meter_peak("Unleashing", 1.5)
    ws.request("SetSceneItemEnabled", sceneName="unl", sceneItemId=item, sceneItemEnabled=True)
    windows = [ws.meter_peak("Unleashing", 0.5) for _ in range(8)]
    print("  戻した後の 0.5 秒ごとのピーク:", " ".join(f"{w:.3f}" for w in windows), flush=True)
    shown = min(windows[2:])
    check(hidden < 0.001, "目のアイコンで隠すと音が止まる", f"peak {hidden:.4f}")
    check(shown > 0.005, "戻すと音も戻って途切れない", f"最も小さいピーク {shown:.3f}")

    writer.wait(timeout=40)
    time.sleep(1.0)
    after = ws.meter_peak("Unleashing", 1.0)
    check(after < 0.001, "本体が止まると無音になり OBS は動き続ける", f"peak {after:.4f}")

    if keep_open:
        print("  OBS は開いたままにしました", flush=True)
        return 0

    obs.terminate()
    try:
        obs.wait(timeout=20)
    except subprocess.TimeoutExpired:
        obs.kill()

    log_files = sorted(glob.glob(os.path.join(logs, "*.txt")))
    text = open(log_files[-1], encoding="utf-8", errors="replace").read() if log_files else ""
    lines = [l for l in text.splitlines() if "unleashing" in l.lower()]
    for l in lines:
        print("   ", l, flush=True)
    check(any("version" in l and "loaded" in l for l in lines), "OBS のログにプラグインの読み込みが出る")
    check("found the mixer" in text and "the mixer is running" in text and "stopped sending audio" in text, "OBS のログに接続と切断が出る")
    bad = [l for l in text.splitlines() if "unleashing" in l.lower() and ("error" in l.lower() or "failed" in l.lower())]
    check(not bad, "プラグインの読み込みのエラーがない", "; ".join(bad))
    plugins = [l for l in text.splitlines() if "plugins\\" in l.lower() or "ProgramData" in l]
    print(f"  ProgramData plugins mentioned: {len(plugins)}", flush=True)
    return 0


if __name__ == "__main__":
    try:
        code = main()
    except Exception as error:
        check(False, "途中で止まった", repr(error))
        code = 1
        build = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "build")
        subprocess.run(["powershell", "-NoProfile", "-Command", "Get-Process obs64, test_obs -ErrorAction SilentlyContinue | Where-Object { $_.Path -like '" + build + "\\*' } | Stop-Process -Force"])
    failed = sum(1 for ok, _ in results if not ok)
    passed = len(results) - failed
    print(f"pass {passed} / fail {failed}", flush=True)
    with open(sys.argv[3], "w", encoding="utf-8") as f:
        f.write("\n".join(l for _, l in results) + f"\npass {passed} / fail {failed}\n")
    sys.exit(code or (1 if failed else 0))

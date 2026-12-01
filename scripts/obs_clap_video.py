import glob, os, subprocess, sys
import numpy as np
sys.stdout.reconfigure(encoding="utf-8")
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from obs_gui_check import FFMPEG
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
path = sorted(glob.glob(os.path.join(ROOT, "build", "obs-portable-32.2.2", "recordings", "*.mkv")))[-1]
W, H = 160, 90
raw = subprocess.run([FFMPEG, "-v", "error", "-copyts", "-i", path, "-map", "0:v:0", "-vf", f"scale={W}:{H},format=rgb24", "-vsync", "0", "-f", "rawvideo", "-"], capture_output=True).stdout
frames = np.frombuffer(raw, dtype=np.uint8).reshape(-1, H, W, 3).astype(np.int16)
print("frames", frames.shape[0], "duration", frames.shape[0] / 60)

# 同じ絵が続く間はカメラの新しいコマが来ていない
diff = np.abs(frames[1:] - frames[:-1]).mean(axis=(1, 2, 3))
new = np.nonzero(diff > 0.15)[0] + 1
gaps = np.diff(new) / 60 * 1000
print("camera new-frame interval ms: median", np.median(gaps), "p10", np.percentile(gaps, 10), "p90", np.percentile(gaps, 90))

# 手の幅：顔より下の帯で肌色の左右の広がりを見る
band = frames[:, int(H * 0.50):int(H * 0.72), :, :]
r, g, b = band[..., 0], band[..., 1], band[..., 2]
skin = (r > 90) & (r > g + 12) & (g > b) & (r - b > 35)
cols = skin.sum(axis=1) > 1
width = np.zeros(frames.shape[0])
for i in range(frames.shape[0]):
    x = np.nonzero(cols[i])[0]
    width[i] = (x[-1] - x[0]) if x.size else np.nan

# 音の立ち上がり
RATE = 48000
pcm = np.frombuffer(subprocess.run([FFMPEG, "-v", "error", "-copyts", "-i", path, "-map", "0:a:0", "-af", "aresample=async=1:first_pts=0", "-ac", "1", "-ar", str(RATE), "-f", "f32le", "-"], capture_output=True).stdout, dtype=np.float32)
env = np.abs(pcm)
onsets = []
i = 0
thr = 0.15
while i < pcm.size:
    if env[i] > thr:
        onsets.append(i / RATE)
        i += int(0.15 * RATE)
    else:
        i += 1
onsets = [t for t in onsets if t > 15]
print("onsets", len(onsets))
print(" ".join(f"{t:.3f}" for t in onsets))

# 音の後で手の幅が一番狭くなるコマ（カメラの新しいコマの中で）
offsets = []
for t in onsets:
    a = int(t * 60)
    b = a + 18  # 300 ms 先まで
    seg = width[a:b]
    if seg.size == 0 or np.all(np.isnan(seg)):
        continue
    k = int(np.nanargmin(seg))
    # 同じ幅が続く場合はその最初のコマ
    while k > 0 and seg[k - 1] == seg[k]:
        k -= 1
    offsets.append(((a + k) / 60 - t) * 1000)
offsets = np.array(offsets)
print("video narrowest minus sound (ms):", " ".join(f"{o:.0f}" for o in offsets))
print(f"median {np.median(offsets):.0f} ms mean {offsets.mean():.0f} ms p10 {np.percentile(offsets, 10):.0f} p90 {np.percentile(offsets, 90):.0f} (n={offsets.size})")
print("width around one clap:", " ".join(f"{w:.0f}" for w in width[int(onsets[len(onsets)//2]*60)-6:int(onsets[len(onsets)//2]*60)+24]))

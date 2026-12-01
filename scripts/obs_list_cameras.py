# Lists the video capture devices OBS can see, using the portable copy. The camera is not opened.
# Usage: obs_list_cameras.py <portable folder>
import os
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from obs_gui_check import Ws


def main():
    folder = sys.argv[1]
    bin_dir = os.path.join(folder, "bin", "64bit")
    obs = subprocess.Popen(
        [os.path.join(bin_dir, "obs64.exe"), "--portable", "--multi", "--disable-updater", "--disable-missing-files-check", "--disable-shutdown-check", "--profile", "unl", "--collection", "unl", "--minimize-to-tray"],
        cwd=bin_dir,
    )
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
        ws.request("CreateInput", sceneName="unl", inputName="camera-list", inputKind="dshow_input", inputSettings={"active": False}, sceneItemEnabled=False)
        items = ws.request("GetInputPropertiesListPropertyItems", inputName="camera-list", propertyName="video_device_id")["propertyItems"]
        for item in items:
            if item.get("itemValue"):
                print(item["itemName"])
        ws.request("RemoveInput", inputName="camera-list")
    finally:
        obs.kill()
        obs.wait(timeout=15)


if __name__ == "__main__":
    main()

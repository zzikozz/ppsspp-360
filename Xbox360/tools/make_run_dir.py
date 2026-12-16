import glob
import os
import shutil
import subprocess
import sys

# Xbox360/tools/make_run_dir.py [path-to-xex]
# Builds the run directory for xsdk_xenia under Xbox360/build/run-ui:
# the xex, boot.ini (debug flavor only; ignored by release), a junction to
# the repo assets, a fresh writable ppsspp/ memstick dir, and hardlinks to
# the game ISOs in Xbox360/games.

TOOLS_DIR = os.path.dirname(os.path.abspath(__file__))
XBOX360_DIR = os.path.dirname(TOOLS_DIR)
REPO_ROOT = os.path.dirname(XBOX360_DIR)
RUN = os.path.join(XBOX360_DIR, "build", "run-ui")
os.makedirs(RUN, exist_ok=True)

with open(os.path.join(RUN, "boot.ini"), "w", newline="\r\n") as f:
    f.write("# PPSSPP Xbox 360 boot.ini (debug flavor only)\r\n")
    f.write("# iso=game:/Daxter.iso\r\n")

# assets junction (read-only game assets)
link = os.path.join(RUN, "assets")
if not os.path.exists(link):
    subprocess.run(["cmd", "/c", "mklink", "/J", link, os.path.join(REPO_ROOT, "assets")], check=False)

# ppsspp/ is the memstick (SYSPROP_USER_DOCUMENTS_DIR = game:/ppsspp).
# Keep it a real, writable directory; a fresh one regenerates config.
os.makedirs(os.path.join(RUN, "ppsspp"), exist_ok=True)

# Game ISOs: hardlink into the run root (game:/) so the browser sees them.
for iso in glob.glob(os.path.join(XBOX360_DIR, "games", "*.iso")):
    dst = os.path.join(RUN, os.path.basename(iso))
    if not os.path.exists(dst):
        try:
            os.link(iso, dst)
        except OSError:
            shutil.copy2(iso, dst)

if len(sys.argv) > 1:
    src = os.path.abspath(sys.argv[1])
else:
    src = os.path.join(XBOX360_DIR, "build", "PPSSPPXbox360.xex")
dst = os.path.join(RUN, "PPSSPPXbox360.xex")
if not os.path.exists(src):
    print("missing xex:", src)
    sys.exit(1)
shutil.copy2(src, dst)
print("run dir ready:", sorted(os.listdir(RUN)))

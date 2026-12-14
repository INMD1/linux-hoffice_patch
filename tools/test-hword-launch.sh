#!/bin/bash
# Usage: bash tools/test-hword-launch.sh /path/to/staged/opt/hnc/hoffice11/Bin
set -euo pipefail
bin=$(realpath "${1:?supply the staged Bin directory}")
test -x "$bin/run-hword.sh"
test -f "$bin/lib/libhoffice-compat.so"

xvfb-run -a dbus-run-session -- python3 - "$bin" <<'PY'
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

bin_dir = Path(sys.argv[1])
template = bin_dir.parent / "Shared/HwordTemplate/Docx/ko-KR/Business/Company Envelope.hwdt"
with tempfile.TemporaryDirectory() as temp:
    work = Path(temp)
    runtime = work / "run"
    runtime.mkdir(mode=0o700)
    env = dict(os.environ, HOME=temp, XDG_CONFIG_HOME=temp + "/config",
               XDG_DATA_HOME=temp + "/data", XDG_CACHE_HOME=temp + "/cache",
               XDG_RUNTIME_DIR=str(runtime), QT_IM_MODULE="compose")
    first, second = work / "-회의 자료.docx", work / "second.docx"
    for file in (first, second):
        shutil.copyfile(template, file)
    # A relative operand after -- also checks that font setup's chdir does
    # not change which file is opened. The other operand is absolute.
    app = subprocess.Popen([bin_dir / "run-hword.sh", "--", first.name, second],
                           cwd=work, env=env, stdout=subprocess.DEVNULL)
    try:
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline and app.poll() is None:
            windows = subprocess.check_output(["xwininfo", "-root", "-tree"])
            if all(b'"' + file.name.encode() + b' [' in windows for file in (first, second)):
                print("hword: both documents opened")
                break
            time.sleep(0.2)
        else:
            raise SystemExit("Hword did not display both requested documents")
    finally:
        if app.poll() is None:
            app.terminate()
            try:
                app.wait(timeout=5)
            except subprocess.TimeoutExpired:
                app.kill()
                app.wait()
PY

#!/usr/bin/env bash
set -euo pipefail
app=com.github.ri0n.anykeep
adb shell wm dismiss-keyguard
adb install -r packages/AnyKeep-arm64-v8a.apk
adb logcat -c
trap 'adb logcat -d -v brief | grep -Ei "AndroidRuntime|anykeep|Qt[.: ]|linker|UnsatisfiedLink|dlopen|fatal signal|FATAL EXCEPTION" | tail -100 || true' EXIT
adb shell am start -W -n "$app/.AnyKeepActivity"
for attempt in {1..30}; do
    sleep 2
    adb shell dumpsys window > windows.txt
    if grep mCurrentFocus windows.txt | grep -F "$app/.AnyKeepActivity"; then
        # A splash window can gain focus even if QML fails to load.
        adb exec-out screencap -p > startup.png
        if python3 - <<'PY'
from PIL import Image
image = Image.open("startup.png").convert("L")
w, h = image.size
low, high = image.crop((0, h // 12, w, h // 3)).getextrema()
raise SystemExit(high - low < 60)
PY
        then
            sleep 3
            adb shell pidof "$app"
            adb shell dumpsys window > windows.txt
            grep mCurrentFocus windows.txt | grep -F "$app/.AnyKeepActivity"
            exit 0
        fi
    fi
done
exit 1

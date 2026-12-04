#!/usr/bin/env bash
# Create and (optionally) boot an ARM64 AVD. Requires Android command-line tools
# (sdkmanager/avdmanager) and the emulator package on PATH.
# Image name is (verify) against `sdkmanager --list` if this fails.
set -euo pipefail
NAME="${1:-inferno-arm64}"
IMG="system-images;android-34;google_apis;arm64-v8a"
yes | sdkmanager --licenses >/dev/null || true
sdkmanager "$IMG" "emulator" "platform-tools"
echo no | avdmanager create avd -n "$NAME" -k "$IMG" --force
echo "Created AVD '$NAME'. Boot with: emulator -avd $NAME -no-snapshot &"
echo "Then wait for boot:  adb wait-for-device shell 'while [ \"\$(getprop sys.boot_completed)\" != 1 ]; do sleep 1; done'"

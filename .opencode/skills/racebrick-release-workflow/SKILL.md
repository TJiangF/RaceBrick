---
name: racebrick-release-workflow
description: Use for every RaceBrick Android APK build/release and every Mac connection to the RaceBrick device WiFi AP. Enforces a monotonically increasing patch version and a delayed, condition-based return to the original internet WiFi.
---

# RaceBrick release and WiFi rules

## Android APK versioning

- Every APK build that is delivered to the user is a release; never reuse a version that was already given out.
- Before building, read `android/RaceBrickApp/app/build.gradle`:
  - `versionCode += 1`
  - bump the patch component of `versionName`: `1.0.9 -> 1.0.10` (not `1.0.10 -> 1.1.0`)
- Build with the local JDK 17 when the default `java` is unavailable:
  ```sh
  JAVA_HOME=/Users/tf/.jdks/jdk-17.0.21+9/Contents/Home \
    ./gradlew :app:assembleDebug
  ```
- Always report the new version, APK path, and SHA-256 to the user.
- Commit the version bump with the APK source changes and push to `origin main`.

## RaceBrick WiFi return

The RaceBrick AP has no internet. Never leave the Mac on it longer than required.

1. Before switching, record the original internet network and router. Do not assume `PH-Guest`; it may be `ZTE-102-5G` or another network.
2. Use `/Users/tf/racebrick_device_net.sh` with an explicit `RESTORE_WIFI` whenever known, or use a shell `trap`/Python `finally`.
3. Keep the AP connection only while the bounded device operation is running. Do not restore while an HTTP request, BLE operation, satellite upload, or sync is still active.
4. After the operation ends, wait at least **3 seconds** for the device/AP state to settle, then restore the original WiFi. If the operation is long, cap device access to 10–30 seconds and restore with a failure-safe path.
5. Restore only when:
   - no device operation is active;
   - the bounded command has exited or timed out;
   - the original network is known or can be selected.
6. Verify the restored network has internet:
   ```sh
   ipconfig getsummary en0 | grep -E 'Router|SSID'
   ifconfig en0
   curl -m 5 -sS https://racebrick.tfworks.cn/
   ```
7. If the SSID is hidden, use the original gateway/subnet plus an internet check instead of guessing.
8. Never delete saved networks or change the user's WiFi settings.

Known device AP: `RaceBrick-D0A9` / password `racebrick` / `http://192.168.4.1`.

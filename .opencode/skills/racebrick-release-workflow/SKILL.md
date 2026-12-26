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

## Prefer device STA + LAN (no Mac WiFi switch)

- The RaceBrick firmware runs APSTA: its SoftAP `RaceBrick-XXXX` stays up while it also connects as a STA to the router (e.g. `ZTE-...`). Configure the device's saved WiFi once via Settings → WIFI SETUP (or the AP portal `/save`) so it gets a router LAN IP (`http://<device_sta_ip>/...`). Then keep the Mac on the internet WiFi and talk to the device over the LAN — no internet loss.
- If the Mac must join the RaceBrick AP for a bounded operation, set a timer/trap that restores the original WiFi (e.g. `ZTE-...`) after at most 10–30s, wait ≥3s, and verify `IP` is not `192.168.4.x` and HTTPS to `racebrick.tfworks.cn` returns 200. Never split join/restore across tool calls.
- Tell every subagent this rule before any WiFi/device-HTTP work.

## HARD RULE

- Any command that joins the RaceBrick AP MUST restore the original WiFi in the **same shell/tool call**, even if the device command fails or times out.
- NEVER split “join AP” and “restore WiFi” across separate tool calls.
- NEVER finish a turn while `en0` has a `192.168.4.x` address.
- Do not trust a wrapper message such as `restored WiFi: 192.168.4.2`; that is a failed restore. Check the actual IP and internet yourself.

1. Before switching, record the original internet network, gateway, and IP. Do not assume `PH-Guest`; it may be `ZTE-102-5G`, the office network (`10.192.16.1`), or another network.
2. Use `/Users/tf/racebrick_device_net.sh` with an explicit `RESTORE_WIFI` whenever known, or use a shell `trap`/Python `finally`. Do the AP operation inside that guarded call; do not issue a standalone join and restore later.
3. Keep the AP connection only while the bounded device operation is running. Do not restore while an HTTP request, BLE operation, satellite upload, or sync is still active.
4. After the operation ends, wait at least **3 seconds** for the device/AP state to settle, then restore the original WiFi. If the operation is long, cap device access to 10–30 seconds and restore with a failure-safe path.
5. Restore only when:
   - no device operation is active;
   - the bounded command has exited or timed out;
   - the original network is known or can be selected.
6. Verify the restored network explicitly, not by trust:
   ```sh
   IP=$(ifconfig en0 | awk '/inet / {print $2; exit}')
   echo "IP=$IP"
   case "$IP" in 192.168.4.*|"") echo "STILL ON RACEBRICK AP"; exit 1;; esac
   curl -m 5 -sS -o /dev/null -w '%{http_code}\n' https://racebrick.tfworks.cn/
   ```
   The IP must not be `192.168.4.x`, and the HTTPS request must return 200.
7. If restore failed or the IP is still `192.168.4.x`:
   ```sh
   networksetup -setairportpower en0 off
   sleep 3
   networksetup -setairportpower en0 on
   sleep 12
   ```
   Re-check IP and internet. If still on the AP, stop and tell the user immediately; do not continue project work while the Mac is on the RaceBrick AP.
8. If the SSID is hidden, use the original gateway/subnet plus an internet check instead of guessing.
9. Never delete saved networks or change the user's WiFi settings.

Known device AP: `RaceBrick-D0A9` / password `racebrick` / `http://192.168.4.1`.

# Agent Instructions

- After every code change, build/verify the changed project, then commit and `git push` to `origin main`. Do not wait for the user to ask again.
- Keep `local.properties` and all secrets out of git.
- For Android changes, update the version code/name and produce a debug APK before pushing.
- For firmware changes, build before pushing; flash only when the user asks.
- Follow `.opencode/skills/racebrick-release-workflow/SKILL.md` for every APK release and every RaceBrick WiFi AP test. APK patch version must increase on every delivered build; always delay and verify the return to the original internet WiFi.
- WiFi: NEVER leave the Mac on the internet-less `RaceBrick-XXXX` AP (`192.168.4.x`). Any command joining the RaceBrick AP must restore the original internet WiFi (e.g. `ZTE-...`) in the same shell/tool call with a timeout+failure-safe restore and verify IP/internet afterward. Prefer keeping the Mac on the internet WiFi and using the RaceBrick device's STA (APSTA) LAN IP instead. Tell every subagent before it touches WiFi.
- Multi-agent (orchestrator) mode is documented in `docs/COLLABORATION.md`. In that mode, platform subagents never run `git commit`/`git push`; they edit only their owned directory, verify, and report to the orchestrator, which commits/pushes the main repo once after integration. The server repo `~/RaceBrick_Sat2Pixel` is a separate repo with possibly uncommitted user work: never reset/discard it, and do not commit/push it unless the user explicitly asks.
- Git commits must use the repo user identity `Tengfei Jiang <jiangtfcz99@gmail.com>` (configured in `.git/config`). Do not override author/committer with a bot/CI identity such as `RaceBrick <ci@tfworks.cn>`, so GitHub contributions are attributed to the account.

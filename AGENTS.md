# Agent Instructions

- After every code change, build/verify the changed project, then commit and `git push` to `origin main`. Do not wait for the user to ask again.
- Keep `local.properties` and all secrets out of git.
- For Android changes, update the version code/name and produce a debug APK before pushing.
- For firmware changes, build before pushing; flash only when the user asks.
- Follow `.opencode/skills/racebrick-release-workflow/SKILL.md` for every APK release and every RaceBrick WiFi AP test. APK patch version must increase on every delivered build; always delay and verify the return to the original internet WiFi.
- Multi-agent (orchestrator) mode is documented in `docs/COLLABORATION.md`. In that mode, platform subagents never run `git commit`/`git push`; they edit only their owned directory, verify, and report to the orchestrator, which commits/pushes the main repo once after integration. The server repo `~/RaceBrick_Sat2Pixel` is a separate repo with possibly uncommitted user work: never reset/discard it, and do not commit/push it unless the user explicitly asks.

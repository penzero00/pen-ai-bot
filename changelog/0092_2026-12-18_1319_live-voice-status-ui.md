# 0092 — 1.4.32 Live voice status in the web chat; lock tied to the conversation; desktop UI startup crashes fixed

- **Date/Time:** 2026-12-18 13:19 +08:00
- **AI model:** Claude Fable 5.2 (Claude Code)

## Realtime voice status
Before: the UI only got a coarse `voicePhase` inside the 20 Hz telemetry packet. Idle hearing, transcribing, the "yes" reply and typed-chat thinking/speaking never showed.

`firmware/src/main.cpp`:
- New Core 0 task `voiceLiveTask` samples the voice pipeline every 25 ms and pushes a small `{"voice":{...}}` WebSocket packet the moment the stage, lock or conversation state changes, plus 5 Hz for mic level and countdown. It idles when no client is connected.
- Stages: `listen`, `record`, `transcribe`, `think`, `voice` (fetching the voice clip), `speak`. `speak` is true only while the amp is really playing (`penbotAmpPlaying()`, the `POWER_SHED_AUDIO` flag).
- Packet fields: `stage`, `ms` (time in stage), `locked`, `convo`, `left` / `total` (silence timer), `mic`, `floor`, `voiced`, `micOk`.

`firmware/src/ai_voice.cpp`:
- `aiVoiceLive()` exposes the stage and the conversation timer.
- The typed/web chat path now sets THINKING / SPEAKING / LISTENING stages (it set none before).

`web-dashboard/desktop/index.html`, `web-dashboard/mobile/index.html`:
- New live strip at the top of the Chat card: current stage with a running timer, a five-step track (Listening → Recording → Transcribing → Thinking → Speaking), mic level bar ("no signal" when the mic line is dead), lock badge, and the silence countdown to unlock.
- Timers tick locally every 100 ms between packets. "Robot link lost" after 1.5 s without a packet.
- Voice packets take a fast path in `ws.onmessage` and skip the full telemetry pass.

## Wake lock
- The lock now follows the conversation: while it is open, the voice loop keeps the session marked, so wheels, neck and sensors stay off. Only the silence timer (`VOICE_SESSION_MS` = 5 s → `clearConvo()`) unlocks.
- While locked, idle actions are also switched off (`idleAction` reset, idle scheduler restarts after unlock).
- Unchanged from 1.4.27: a spoken drive order ("Chuwi go forward") still runs for its ≤2.5 s window with sensors on.

## Desktop UI startup crashes (pre-existing, in the last commit)
- `applyBotNameUpdate()` ran at top level before `const qrContainer` was declared → `ReferenceError` → the whole script aborted. Chat Send/Talk, AI key forms and everything after it were never wired up. The first call is now deferred with `setTimeout(…, 0)`.
- `document.getElementById('clearLogBtn').addEventListener(...)` threw because the button no longer exists; now guarded.
- Mobile had neither problem.

`PENBOT_FIRMWARE_VERSION` 1.4.31 → 1.4.32. No changes to pins, Wi-Fi, amp volume or pack power constants.

## Verification
- `python scripts/embed_web.py`, `python -m platformio run`, `python -m platformio run --target buildfs`: all SUCCESS; `firmware/data/` matches `web-dashboard/`.
- Browser check of both pages from disk with a mock packet: the strip renders the right stage, lock badge, mic text and countdown. Desktop loaded without the two startup errors after the first fix; the second fix was not re-checked in the browser (the preview closed).
- Not flashed. The mic hardware fault (constant-zero data line) is still open, so on the robot the strip will show "Mic: no signal" until that is fixed.

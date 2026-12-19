# 0088 — 1.4.28 Groq Whisper: stop rejecting a spoken "Chuwi" as noise

- **Date/Time:** 2026-12-18 12:40 +08:00
- **AI model:** Claude Opus 5.5 (Claude Code)

## Root cause
The provider split stays as designed (see 0079): **Groq Whisper does speech-to-text** and **Gemini writes the chat reply**. The wake name is decided from the Groq transcript.

The 1.4.6 Whisper noise filter (0067, `sttWhisperOnce`) rejects any clip whose best segment has `no_speech_prob > 0.60` or `avg_logprob < -1.00`. A lone made-up word like "Chuwi" (transcribed "Chewy." / "Chuwi.") almost always scores like that. So a correct transcript was thrown away as noise, and the only fallback was a Gemini STT attempt, which is often rate-limited. The mic-gate changes in 1.4.25–1.4.27 could not fix this.

## Changes (`firmware/src/ai_voice.cpp`)
- When the Whisper transcript contains the wake name (`mentionsBotName`), the confidence gate loosens to `no_speech_prob ≤ 0.90` / `avg_logprob ≥ -1.80`. Other transcripts keep 0.60 / -1.00.
- Hiss protection is unchanged downstream: clip RMS/ZCR gate, idle voiced-length gate, name-only weak-clip gate. The hint-echo filter is unchanged.
- The reject log now prints `name=0/1`.
- `PENBOT_FIRMWARE_VERSION` 1.4.27 → 1.4.28.

## Verification
- `python -m platformio run`: SUCCESS.
- Not tested on hardware (no board on USB serial). Say "Chuwi" and watch serial for `[CMD] STT confidence: … "Chewy."` followed by `[CMD] Name wake — yes`. If it is still missed, the `[CMD] STT rejected …` / `Wake ignored …` line shows which stage dropped it.

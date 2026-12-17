# Changelog 0083 — AI Chat Transcript UI

- **Date / Time:** 2026-12-18 02:05 +08:00
- **Model:** Cursor Grok 4.5
- **Version:** `PENBOT_FIRMWARE_VERSION` `1.4.22`

## Summary of Changes

1. **Removed** the AI voice test (speaker-only Speak) section from mobile and desktop dashboards.
2. **Replaced** AI Voice & Commands with a chatbot-style **Chat** transcript: user bubbles (typed or heard), bot reply bubbles, light sys status lines; compact composer.
3. Mirrored via `python scripts/embed_web.py`.

## Verification

- Cursor browser mobile AI tab — chat log + composer, no Speak test
- `python scripts/embed_web.py`

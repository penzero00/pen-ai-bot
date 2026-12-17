# Changelog 0082 — Mobile AI Per-Provider Save + Drop Status Tags/Telemetry

- **Date / Time:** 2026-12-18 01:58 +08:00
- **Model:** Cursor Grok 4.5
- **Version:** `PENBOT_FIRMWARE_VERSION` `1.4.21`

## Summary of Changes

1. **Per-provider Show/Save** on Gemini, Groq, and NexusLink (no shared footer buttons).
2. **Removed** status pills (`Gemini 0/5`, `Groq 0/5`, `Nexus Off`, `Slot 1/5`), `NOT CONFIGURED` badge, active-slot key highlights, and the provider telemetry / quota dashboard.
3. **Tightened** expanded provider body padding (`.ai-prov-body`) so the model field sits flush under the header — no dead empty gap.
4. Mirrored via `python scripts/embed_web.py`.

## Verification

- Cursor browser mobile AI tab
- `python scripts/embed_web.py`

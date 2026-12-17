# Changelog 0081 — Mobile AI Per-Provider Collapsibles

- **Date / Time:** 2026-12-18 01:55 +08:00
- **Model:** Cursor Grok 4.5
- **Version:** `PENBOT_FIRMWARE_VERSION` `1.4.20`

## Summary of Changes

1. **Mobile AI Providers (`web-dashboard/mobile/index.html`):** Gemini, Groq, and NexusLink are each independent collapsible sections inside **API Keys & Models**, with pinned chevrons and live key-count summaries (`N/5 keys` / Nexus Off|Saved).
2. Mirrored to `firmware/data/` via `python scripts/embed_web.py`.

## Verification

- Cursor browser mobile AI tab — expand outer panel, then toggle each provider section
- `python scripts/embed_web.py`

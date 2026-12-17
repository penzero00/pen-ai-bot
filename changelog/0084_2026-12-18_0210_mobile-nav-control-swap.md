# Changelog 0084 — Mobile Nav Swap + Face Touch Height

- **Date / Time:** 2026-12-18 02:10 +08:00
- **Model:** Cursor Grok 4.5
- **Version:** `PENBOT_FIRMWARE_VERSION` `1.4.24`

## Summary of Changes

1. Swapped bottom-nav order: **Face → Connect → Control → AI → System** (Control kept normal size like other tabs).
2. Face-tab **Touch** card no longer fills leftover height — compact `p-4` card matching Procedural Eyes rhythm.
3. Mirrored via `python scripts/embed_web.py`.

## Verification

- Cursor browser mobile viewport
- `python scripts/embed_web.py`

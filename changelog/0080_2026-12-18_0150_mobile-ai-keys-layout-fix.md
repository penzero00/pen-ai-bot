# Changelog 0080 — Mobile AI Keys Layout Fix

- **Date / Time:** 2026-12-18 01:50 +08:00
- **Model:** Cursor Grok 4.5
- **Version:** `PENBOT_FIRMWARE_VERSION` `1.4.19`

## Summary of Changes

1. **Root cause:** Collapsible “API Keys & Models” chevron used Tailwind `w-4 h-4`, but those utilities were missing from the compiled SoftAP `assets/app.css`, so the SVG blew up and dominated the mobile AI tab.
2. **Mobile AI Providers UI (`web-dashboard/mobile/index.html`):**
   - Pin chevron to 16×16 via attributes + CSS; rotate via inline transform (no missing `rotate-180`).
   - Flatten Gemini / Groq / NexusLink into compact sections (no nested cards).
   - Move “+ Add key” under each key list as a dashed full-width control; slim numbered key rows.
   - Tighter status pills (`Gemini 0/5`, `Slot 1/5`, `Nexus Off`).
3. **Desktop chevron pin** + rebuild `web-dashboard/assets/app.css` (now includes `w-4`/`h-4`/related utilities) + mirror via `python scripts/embed_web.py`.

## Verification

- Cursor browser mobile viewport (390×844) on AI tab — chevron normal size; expanded keys layout compact
- `npx tailwindcss -i ./input.css -o ./assets/app.css --minify`
- `python scripts/embed_web.py`

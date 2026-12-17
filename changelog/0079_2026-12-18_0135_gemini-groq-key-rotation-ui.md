# Changelog 0079 — Gemini & Groq 5-Key Rotation + Collapsible Multi-Key UI

- **Date / Time:** 2026-12-18 01:35 +08:00
- **Model:** Gemini 4 Neon
- **Version:** `PENBOT_FIRMWARE_VERSION` `1.4.18`

## Summary of Changes

1. **Firmware Provider Pruning (`firmware/include/ai_voice.h`, `firmware/src/ai_voice.cpp`, `firmware/src/main.cpp`):**
   - Restricted supported AI providers to **Google Gemini**, **Groq LPU**, and optional **NexusLink** (removed OpenAI, Azure Foundry, Copilot Relay, Anthropic, DeepSeek, Ollama, FreeLLMAPI, and Custom).
   - Both **Gemini** and **Groq** remain active simultaneously (Groq STT primary, Gemini chat primary when configured, with automatic failover between them and NexusLink fallback when offline/no cloud keys).
   - Added `aiNoteNexusLink` and updated `GET /api/ai/providers` and WebSocket save (`aiKeys`, `aiModels`, `nexuslink`) to store/restore up to 5 keys each for Gemini and Groq (`k_gemini`, `k_gemini1..4`, `k_groq`, `k_groq1..4`) plus optional NexusLink settings.

2. **Sequential 5-Key Rotation (`firmware/src/ai_voice.cpp`):**
   - Shared RAM key-slot pointer (`gAiKeySlot`, `0..4`) starts at Key 1 on boot/save and cycles `1 → 2 → 3 → 4 → 5 → 1` (skipping empty slots) immediately after each completed AI voice procedure (spoken chat reply, spoken chat error, local voice command, injected chat turn, or HTTP 429/401/403 STT error; name-only wake and ambient noise do not advance the slot).
   - Resets STT/TTS cooldown timers when advancing to a fresh slot.

3. **Mobile & Desktop Web Dashboards (`web-dashboard/mobile/index.html`, `web-dashboard/desktop/index.html`):**
   - Removed the provider selector dropdown and unsupported providers; added active status pills for Gemini (`X/5`), Groq (`X/5`), NexusLink (`Saved`/`Off`), and current cycle slot (`Key N/5`).
   - Added a collapsible **API Keys & Models** section (auto-expanded when no keys are saved, collapsed otherwise) with dynamic `+ Add Key` support up to 5 keys each for Gemini and Groq, optional NexusLink fields, a single **Show Keys / Hide Keys** button, and a single **Save** button.
   - Synced to `firmware/data/` via `python scripts/embed_web.py`.

## Verification

- `python scripts/embed_web.py`
- `python -m platformio run --target buildfs`
- `python -m platformio run`

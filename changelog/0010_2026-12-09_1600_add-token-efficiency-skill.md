# 0010 — Add PenBot AI token/credit efficiency agent skill

- **Date & Time:** 2026-12-09 16:00:00 +08:00
- **AI Model:** Beam 1.0 (Codebuff)

## Summary

- Added `.github/skills/penbot-token-efficiency/SKILL.md` with directives to minimize AI token/credit consumption (both agent-side reads/edits and PenBot's own LLM calls) while preserving correctness, safety, and performance.
- Referenced the new skill from `.github/agents/penbot-firmware.agent.md`.
- No firmware, dashboard, or relay code changed; no build required.

## Verification

- Skill file and agent file reviewed for format consistency with existing `.github/skills/penbot-esp32-firmware/SKILL.md`.

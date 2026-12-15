---
name: penbot-token-efficiency
description: Use when optimizing PenBot's bot-side LLM, STT, or Copilot-relay token usage (ai_voice.cpp, services/copilot-relay, recordAiUsage, prompts, history buffers, fallbacks) or when executing complex multi-step PenBot tasks requiring strict agent token/credit efficiency.
---

# PenBot AI Token & Credit Efficiency

Minimize AI token/credit burn — both for the coding agent and for PenBot's runtime LLM/STT/relay calls — without degrading correctness, safety, or user-visible quality.

## 1. Bot-Side AI Efficiency (`ai_voice.cpp` + `services/copilot-relay`)

- **Prompts:** Keep system prompts compact and task-focused. No duplicated instructions or long examples unless they measurably improve accuracy. The Copilot relay caps a request at **4 messages** and **1800 chars per message** — stay under with margin.
- **History:** `history_` is **1600 bytes** and trims oldest lines first. Do not enlarge it without measuring; prefer summarizing older turns over growing the buffer.
- **Output:** Request structured JSON with only needed keys (`reply`, `emotion`, `action`, `voice`). Cap `max_tokens` low (current **120**). Keep spoken replies under ~12 words.
- **Thinking:** Disable reasoning where supported (Gemini `thinkingBudget=0` for 2.5, `thinkingLevel=low` for 3.x/latest). Never enable high reasoning on free tiers.
- **Models:** Prefer cheap/fast defaults (`openai/gpt-oss-20b`, `gemini-2.5-flash`, `gemini-2.0-flash-lite`). Escalate to larger models only on explicit user request.
- **Fallbacks:** Try the saved model first, then a short candidate list (max 5), then the next saved provider. Classify `404`/`429`/`5xx` and stop early instead of cascading across every provider on transient errors.
- **STT & Cooldowns:** Skip Gemini STT while `geminiSttCooldownUntil` is hot; prefer LAN/whisper paths when available; do not send audio when no speech is detected. Honor `geminiSttCooldownUntil`, `lanSttFailUntil`, and quota headers (no immediate retry after 429).
- **Cache & Relay:** Reuse parsed provider profiles and normalized endpoints instead of re-scanning NVS or re-normalizing per turn. Keep relay JSON under **4 KiB**, one active completion, **45 s** deadline.
- **Measurement:** Record `prompt_tokens` / `completion_tokens` via `recordAiUsage` and expose them in `/api/bot/info`. Never claim a bot-side token reduction without measured `recordAiUsage` numbers (or build size).

## 2. Agent-Side Execution Efficiency

- **Targeted slices only:** Search for exact symbols first, then read only the needed line range. Never read 3,000–6,400 line monoliths (`main.cpp`, `ai_voice.cpp`, `web-dashboard/*/index.html`, `human_voice.h`) in full.
- **Avoid mirror bloat:** Search `web-dashboard/`, not `firmware/data/`, so UI matches are not doubled.
- **Batch & verify narrowly:** Group independent parallel reads/edits into one turn; put multiple edits to one file in one multi-edit call. Run the narrowest check (`python -m platformio run`, `buildfs` only when web assets changed, `npm test` in `services/copilot-relay`).
- **Zero-filler output:** Put root cause and exact diff/fix first. Omit preambles, unchanged boilerplate reprints, and closing summaries. Compress explanations into short bullets or tables.
- **No repeat/loop waste:** Never re-read an unchanged file or re-run a passing check. Keep static instructions stable for prompt caching.
- **Quality guardrail:** Never strip types, dependencies, safety checks, pin/power invariants, or structured-output fields (`reply`, `emotion`, `action`, `voice`) to save tokens — a hallucinated retry costs far more than 200 extra input tokens. When trimming bot prompts, verify JSON parsing and emotion/action triggers still pass.

## 3. Anti-Patterns to Avoid

- Re-running `pio run --target buildfs` when only C++ changed.
- Reading whole `ai_voice.cpp` or `main.cpp` to find one function.
- Disassembling `.elf` files or inspecting `.pio/` framework archives.
- Enabling verbose debug logging in release builds or cascading through all providers on every turn.

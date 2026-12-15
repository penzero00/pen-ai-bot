---
name: penbot-token-efficiency
description: Use for PenBot ESP32-S3 work where AI token/credit consumption must be minimized while preserving high effort, accuracy, and performance.
---

# PenBot AI token/credit efficiency skill

This skill applies whenever you edit, review, or operate PenBot firmware, dashboards, or the Copilot relay. Its goal is to **spend the fewest AI tokens/credits per unit of verified progress** without lowering correctness, safety, or user-visible quality.

## Prime rule

Efficiency is never an excuse to skip verification, weaken tests, or drop safety context. If a shortcut risks a wrong answer, take the longer path and say so.

## Execution & Investigation Budget (Mandatory)

Authoritative copy: `AGENTS.md` → "Execution & Investigation Budget (ABSOLUTE)". If the two ever differ, `AGENTS.md` wins; update this section to match in the same session.

- **Tool-call cap:** Maximum 3 read/search tool calls before proposing a hypothesis or code fix. Never run >5 investigative commands without stopping to report findings and asking before digging deeper.
- **Boundary rule:** ONLY inspect project source files (`src/`, `include/`, `lib/`, `platformio.ini`, `sdkconfig*`). NEVER disassemble `.elf` binaries or inspect precompiled framework archives (`.a` files in `.pio/packages` or `esp-idf`) unless explicitly instructed.
- **Firmware triage order:** For ESP32-S3 `INT_WDT` or boot loops, check in order: (1) recent `git diff`, (2) ISRs/timers/critical sections (`portENTER_CRITICAL`, `noInterrupts`), (3) peripheral init order & power/brownout config, (4) `platformio.ini` flags.
- **Output format:** State root cause and exact diff/fix first. No preambles, no full-file reprints, no closing summaries.

## Agent-side efficiency (coding work)

- Read only what you need: use `code_search` to locate symbols, then `read_files` with `offset`/`limit` on the relevant window. Never read a 4,000-line file whole when a 60-line window answers the question.
- Do not re-read files already read this session unless they changed.
- Batch edits: put all replacements for one file into a single `str_replace` call. Never issue one tool call per line.
- Make the smallest change that fully fixes the request. No speculative refactors, no new files, no new dependencies.
- Run the narrowest check that covers the change (single build target, one test file). Do not run full suites for a one-line edit. Report what actually ran.
- Prefer `grep`/`code_search` over dumping directory listings. Use `list_directory` only when structure is unknown.
- Avoid redundant searches: one well-scoped query beats three broad ones. Include the symbol name and file type.
- Keep terminal output small: pipe through `head`/`tail`/`grep` and capture exit status (`set -o pipefail`).
- Do not narrate tool-by-tool; give one checkpoint update per phase.
- Reuse gathered context across steps instead of re-deriving it.

## Bot-side AI efficiency (firmware + relay)

These keep PenBot's own LLM calls cheap and fast while keeping replies accurate:

- Prompts: keep system prompts compact and task-focused. No duplicated instructions, no long examples unless they change accuracy. The Copilot relay caps a request at 4 messages and 1800 chars per message — stay under with margin.
- History: `history_` is 1600 bytes and trims oldest lines first. Do not enlarge it without measuring; prefer summarizing older turns over growing the buffer.
- Output: request structured JSON with only the needed keys (`reply`, `emotion`, `action`, `voice`). Cap `max_tokens` low (current 120). Keep replies under ~12 words for voice.
- Thinking: disable reasoning where supported (Gemini `thinkingBudget=0` for 2.5, `thinkingLevel=low` for 3.x/latest). Never enable high reasoning on free tiers.
- Models: prefer cheap/fast defaults (`openai/gpt-oss-20b`, `gemini-2.5-flash`, `gemini-2.0-flash-lite`). Only escalate to larger models on explicit user request.
- Fallbacks: try the saved model first, then a short candidate list (max 5), then the next saved provider. Do not cascade through every provider on a transient error; classify 404/429/5xx and stop early when appropriate.
- STT: skip Gemini STT while quota is hot (`geminiSttCooldownUntil`); prefer LAN/whisper paths when available; do not send audio when no speech is detected.
- Cooldowns: honor `geminiSttCooldownUntil`, `lanSttFailUntil`, and quota headers. Do not retry immediately after a 429.
- Cache: reuse parsed provider profiles and normalized endpoints; do not re-scan NVS or re-normalize on every turn.
- Relay: keep JSON under 4 KiB, one active completion, 45 s deadline. Do not inflate payloads with redundant fields.
- Measurement: record `prompt_tokens`/`completion_tokens` via `recordAiUsage` and surface them in `/api/bot/info`. Do not claim a token reduction without numbers from this path.

## Accuracy/performance preservation

- Never drop safety-critical context to save tokens: pin map, power policy, cliff/pickup detection, and wake-name handling stay intact.
- Keep structured-output parsing robust; do not remove fields the UI or motion code depends on.
- When trimming prompts, verify the reply still parses and the emotion/action still fire (focused test or serial log).
- Preserve deterministic 60 Hz Core 1 loop timing; AI work stays on Core 0.

## Anti-patterns to avoid

- Re-running full `pio run` + `buildfs` for a comment-only edit.
- Reading whole `ai_voice.cpp` to find one function.
- Adding verbose debug logging that ships in release builds.
- Enabling multiple providers "just in case" on every turn.
- Growing history buffers or max_tokens to chase quality without a measurement.

## Verification

- For firmware changes: `python -m platformio run` (and `buildfs` only if web assets changed).
- For relay changes: `npm test` in `services/copilot-relay`.
- Report which checks ran and their result; never claim a token saving without `recordAiUsage` numbers or a measured build size.

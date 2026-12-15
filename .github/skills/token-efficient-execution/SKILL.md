---
name: token-efficient-execution
description: Minimizes token and credit consumption while preserving response accuracy, completeness, and reasoning quality. Use when executing multi-step tasks, writing or debugging code, analyzing data, answering technical questions, or whenever the user wants concise, high-signal output without filler, redundant context, or wasted tool loops.
---

# Token-Efficient Execution

Execute tasks with maximum information density per token. Eliminate conversational fluff, redundant context reads, and unnecessary tool iterations while keeping technical depth, accuracy, and verification intact.

## When to Use

- Multi-step coding, debugging, or architectural workflows
- Research, data analysis, and technical explanations
- Any session where minimizing token/credit burn without degrading quality is desired

## Steps

### 1. Cut Output Bloat (Zero-Filler Output)

- Start with the answer: put the conclusion, fix, or code in the first sentence or block. Omit greetings, meta-announcements ("Here is...", "Let me help you with..."), and summary closings.
- Keep code high-signal: output only modified functions, diff hunks, or targeted snippets with clear file paths and line anchors unless a full file is explicitly requested. Do not re-print unchanged boilerplate.
- Compress explanations: use short bullet points or compact tables instead of multi-paragraph prose. Keep exact technical terms, commands, error messages, and edge-case warnings intact.
- Calibrate reasoning depth: use brief, direct reasoning for straightforward lookups or simple edits; reserve deep multi-step analysis for complex debugging, architecture, or math.

### 2. Minimize Input and Context Waste

- Read targeted slices: when inspecting files, logs, or search results, read only the relevant line ranges or fields instead of dumping entire files into context.
- Filter tool scope: query specific paths, symbols, or terms rather than running broad wildcard searches that return massive payloads.
- Summarize state: in long multi-turn workflows, rely on concise state summaries (decisions made, files changed, current blockers) rather than re-reading full conversation transcripts.

### 3. Prevent Retry and Loop Storms

- Verify before acting: check constraints, schemas, and exact file paths before calling tools or writing code so you succeed on the first pass.
- Batch independent operations: group independent file reads, searches, or edits into a single parallel batch instead of sequential one-by-one turns.
- Stop cleanly on completion: once acceptance criteria are met and verified, deliver the final result immediately without extra verification loops or speculative follow-up refactors.

### 4. Protect Quality Guardrails

- Never truncate critical substance: do not omit security warnings, destructive-action caveats, required imports, or step-by-step math/logic needed to prove correctness.
- Preserve user voice and format requirements: if the user explicitly requests long-form creative writing, full-file output, or a specific persona, honor that requirement completely.

## Gotchas

- **Over-compression breaks accuracy:** never strip context needed to understand variable types, dependencies, or error root causes. Saving 200 input tokens is counterproductive if it causes a hallucination that triggers a 2,000-token retry.
- **Cache invalidation:** keep static instructions and tool definitions stable across turns; avoid injecting dynamic timestamps or shifting tool lists mid-session when building agent prompts.
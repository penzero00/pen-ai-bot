---
name: penbot-wifi-ai-web
description: Use when working on PenBot Wi-Fi (PenBot-Setup SoftAP, house STA autoconnect, PENBOT_WIFI diagnostics, NAPT, NexusLink), AI provider NVS secrets (k_*, u_*, m_*, Gemini, Groq, Copilot relay PAT setup), embedded Web OS dashboards (web-dashboard/ and firmware/data/ mirror, LittleFS buildfs), or firmware release versioning.
---

# PenBot Wi-Fi, AI Providers, Web OS & Release Workflow

Current proven firmware baseline: **`PENBOT_FIRMWARE_VERSION` >= `1.3.31`**.

## 1. Wi-Fi (SoftAP + House STA)

> [!CAUTION]
> **STRICT DIRECTIVE — DO NOT ALTER WI-FI, NETWORK, OR SOUND/AI VOICE VOLUME:** Agents MUST NOT modify any Wi-Fi or networking configuration, TX power settings, join/scan/SoftAP logic, network task timing, or sound/AI voice volume constants (`AMP_CLEAN_PEAK*`, `AMP_VOICE_VOL_BAT`, `AMP_CUE_PEAK*`, `BOOT_PACK_JINGLE_SCALE`, `penbotAmpPlay` volume scaling) unless the user explicitly allows it. The Wi-Fi/network stack and audio/voice volumes must remain untouched and stable.

| Item | Working value |
| :--- | :--- |
| SoftAP SSID | `PenBot-Setup` |
| SoftAP password | `12345678` |
| SoftAP IP | `192.168.4.1` |
| SoftAP channel (cold start) | **6** (`PENBOT_AP_CHANNEL`) |
| SoftAP mode | Always on: `WIFI_AP` or `WIFI_AP_STA` |
| Country | `PH`, channels 1–13 (jurisdiction-appropriate; do not copy unchanged for another region) |
| Manual Connect flow | Save `ssid`/`pass` to NVS → reply `reboot:true` → reboot ~2.2s → **boot quiet `WiFi.begin`** |
| Boot join | SoftAP first (AP+STA if saved SSID) → plain `WiFi.begin(ssid, pass)` → wait lease; on reason-15 try STA-only then restore SoftAP |
| While phone on SoftAP | Freeze mid-session STA join / SoftAP retune / `WiFi.mode()` (prevents SoftAP connect–disconnect flap) |
| Scan | Allowed on SoftAP (brief hiccup OK); blocked only while house STA is already linked |
| Linked indicator | Face Wi‑Fi glyph + dashboard when real STA lease exists (e.g. `192.168.1.49`), never SoftAP-only |
| Internet probe | Force DNS `8.8.8.8` / `1.1.1.1`; TCP + DNS + HTTP (accept 200/204/302); NAPT optional for SoftAP clients |
| NVS Wi‑Fi keys | namespace `penbot`: `ssid`, `pass`, optional `wifiCh` |

### Network Invariants & `PENBOT_WIFI` Diagnostics
- Do **not** call `WiFi.begin` while the phone is associated to `PenBot-Setup`. Join happens after reboot (or when SoftAP has zero clients).
- Distinguish the phone-to-PenBot AP link from PenBot's STA link to the home router; never use AP client count as evidence that the robot joined home Wi-Fi.
- Start the saved station connection once at boot and once when credentials are explicitly saved; keep `WiFi.setAutoReconnect(true)` enabled; never repeatedly call `WiFi.begin()` from a loop while a join is pending.
- **NexusLink** is an AI endpoint hosted by a phone; its reachability checks must not alter Wi-Fi mode, saved credentials, or AP lifecycle.
- Single 2.4 GHz radio: in `AP+STA` mode, the AP follows the associated router's channel — do not tear down the AP to force a station join.
- Trace saved credentials via `PENBOT_WIFI` serial logs (AP startup, mode, STA status, disconnect reason, IP, channel). Never log passwords or other credentials. Report association, DHCP/IP, Internet reachability, and NAPT sharing as separate states.

## 2. AI Provider Secrets (NVS)

| Item | Working value |
| :--- | :--- |
| Secure store | ESP32 **NVS** (`Preferences`, namespace `penbot`) |
| Per-provider key | `k_<provider>` (e.g. `k_gemini`, `k_groq`, `k_copilotrelay`) |
| Per-provider URL / model | `u_<provider>`, `m_<provider>` |
| Active / legacy mirrors | `aiKey`, `aiProv`, `aiUrl`, `aiModel`, `aiGroqKey`, `aiFbKey` |
| Dashboard restore | `GET /api/ai/providers` returns each saved profile's `apiKey` over SoftAP/LAN so the input stays filled and restores when switching providers |
| Browser localStorage | URL/model metadata only — **do not** persist raw API keys in `localStorage` |

## 3. GitHub Copilot on PenBot (`copilotrelay`)

PenBot's **`copilotrelay`** provider talks to a **LAN OpenAI-compatible relay** (hint `http://LAN-HOST:43117/v1`) with a shared bearer token — not the Cursor/GitHub IDE session.

To mint a GitHub Copilot token for a relay/CLI (no public API-key page like OpenAI):
1. GitHub → **Settings** → **Developer settings** → **Personal access tokens** → **Fine-grained tokens**
2. Resource owner = **your personal account** (not an org)
3. Account permission: **Copilot Requests**
4. Generate and copy the `github_pat_…` token once
5. Paste that token (or your relay's shared bearer) into PenBot's Copilot relay API key field and Save

Classic `ghp_` PATs are not supported for Copilot CLI/API auth. A Copilot subscription on the same GitHub account is required.

## 4. Web UI Parity, Mirroring & Release Checklist

- **Zero-Drift Rule:** `web-dashboard/` and `firmware/data/` MUST ALWAYS BE 100% IDENTICAL. Edit only `web-dashboard/`, never `firmware/data/` directly.
- **Automatic Sync Hook:** After any edit to `web-dashboard/` (`desktop/index.html`, `mobile/index.html`, or root `index.html`), immediately run `python scripts/embed_web.py` to mirror into `firmware/data/`.
- **Automatic Browser Responsiveness:** Mobile (`mobile/`) and Desktop (`desktop/`) routing is automatic based on screen width (`< 768px`) and mobile User-Agent. Do NOT add manual toggle buttons.
- **Build Verification:** After web edits, run:
  1. `python scripts/embed_web.py`
  2. `python -m platformio run --target buildfs`
  3. `python -m platformio run`
- **Firmware Release Checklist:** Before each release, update `PENBOT_FIRMWARE_NAME`, `PENBOT_FIRMWARE_VERSION`, and `PENBOT_FIRMWARE_RELEASE` in `firmware/include/config.h`; add a top entry in `CHANGELOG.md` (and `changelog/`); expose metadata through `/api/bot/info`; and verify dashboard labels read that API data. Flash only with explicit user authorization and verify live logs/status before claiming a device fix.

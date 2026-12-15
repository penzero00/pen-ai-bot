#!/usr/bin/env python3
"""One-shot UI patch: Chuwi wake name, remove rename + event logs, dual cliffs."""
from __future__ import annotations

import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def patch_desktop(path: Path) -> None:
    s = path.read_text(encoding="utf-8")
    orig = s

    s2 = re.sub(
        r"\n\s*<!-- Real-Time Event Stream -->.*?</div>\n\s*</div>\n",
        "\n",
        s,
        count=1,
        flags=re.S,
    )
    print("desktop event logs:", "ok" if s2 != s else "MISS")
    s = s2

    s2 = re.sub(
        r"<!-- Bot Customization Card -->.*?<!-- Region & Timezone",
        """<!-- Robot Identity (wake name fixed) -->
        <div class="glass rounded-2xl p-4 flex flex-col gap-3">
          <div class="flex justify-between items-center">
            <span class="text-xs mono uppercase text-zinc-400">Robot Identity</span>
          </div>
          <div class="flex flex-wrap items-center justify-between gap-3 p-3 bg-zinc-900/80 rounded-xl border border-white/5">
            <div>
              <div class="text-xs font-semibold text-zinc-200">Wake name: <span id="specsBotName" class="text-cyan-400">Chuwi</span></div>
              <div class="text-[11px] text-zinc-400 mono">Model <span class="text-zinc-300">penbot</span> · aliases: chewy / chewey / cheewee · Wi-Fi stays PenBot-Setup</div>
            </div>
          </div>
        </div>

        <!-- Region & Timezone""",
        s,
        count=1,
        flags=re.S,
    )
    print("desktop identity:", "ok" if s2 != s else "MISS")
    s = s2

    s = s.replace("Center Cliff IR", "Front-Right Cliff")
    s = s.replace('id="cliffCenterBtn"', 'id="cliffFrontBtn"')
    s = s.replace('id="cliffCenterBadge"', 'id="cliffFrontBadge"')
    s = s.replace("botName: 'PenBot'", "botName: 'Chuwi'")
    s = s.replace("state.botName || 'PenBot'", "state.botName || 'Chuwi'")
    s = s.replace("(state.botName || 'PenBot')", "(state.botName || 'Chuwi')")
    s = s.replace("You are PenBot", "You are Chuwi, a playful penbot")
    s = s.replace(
        "document.getElementById('renameBotInlineBtn')?.addEventListener('click', openRenameModal);",
        "// rename disabled — wake name fixed as Chuwi",
    )

    # Soft-disable logEvent body when #eventLog is gone
    s = s.replace(
        "if (!eventLog) return;",
        "if (!eventLog) return; // event log removed",
    )

    if s != orig:
        path.write_text(s, encoding="utf-8")
        print("desktop saved")
    else:
        print("desktop unchanged")


def patch_mobile(path: Path) -> None:
    s = path.read_text(encoding="utf-8")
    orig = s

    s2 = re.sub(
        r"\n\s*<!-- Live Log \(Face Tab\) -->.*?</div>\n\s*\n\s*</div>",
        "\n\n    </div>",
        s,
        count=1,
        flags=re.S,
    )
    print("mobile event logs:", "ok" if s2 != s else "MISS")
    s = s2

    s = s.replace(
        "localStorage.getItem('penbot_name') || 'PenBot'",
        "'Chuwi'",
    )
    s = s.replace("botName: localStorage.getItem('penbot_name') || 'Chuwi'", "botName: 'Chuwi'")
    s = s.replace("state.botName || 'PenBot'", "state.botName || 'Chuwi'")
    s = s.replace("(state.botName || 'PenBot')", "(state.botName || 'Chuwi')")
    s = s.replace("You are PenBot", "You are Chuwi, a playful penbot")
    s = s.replace(
        "Define custom behavior, personality traits, and instructions for PenBot:",
        "Define custom behavior for Chuwi (penbot model):",
    )

    # Neutralize rename openers
    s = re.sub(
        r"document\.getElementById\('renameBotBtn'\)\?\.addEventListener\('click',\s*openRenameModal\);",
        "// rename disabled — wake name fixed as Chuwi",
        s,
    )
    s = re.sub(
        r"function openRenameModal\(\)\s*\{.*?\n\s*\}",
        "function openRenameModal() { /* wake name fixed as Chuwi */ }",
        s,
        count=1,
        flags=re.S,
    )

    if s != orig:
        path.write_text(s, encoding="utf-8")
        print("mobile saved")
    else:
        print("mobile unchanged")


def main() -> None:
    patch_desktop(ROOT / "web-dashboard" / "desktop" / "index.html")
    patch_mobile(ROOT / "web-dashboard" / "mobile" / "index.html")


if __name__ == "__main__":
    main()

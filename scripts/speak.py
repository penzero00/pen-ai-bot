import asyncio
import json
import sys
import os
import datetime

try:
    import websockets
except ImportError:
    print("Error: 'websockets' module not found. Run: pip install websockets")
    sys.exit(1)

ROBOT_IP = "192.168.1.49"
WS_URI = f"ws://{ROBOT_IP}/ws"

def format_current_time():
    now = datetime.datetime.now()
    h = now.hour % 12
    if h == 0:
        h = 12
    ampm = "am" if now.hour < 12 else "pm"
    m = now.minute
    
    hours_words = ["twelve", "one", "two", "three", "four", "five",
                   "six", "seven", "eight", "nine", "ten", "eleven", "twelve"]
    ones = ["", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine"]
    teens = ["ten", "eleven", "twelve", "thirteen", "fourteen", "fifteen",
             "sixteen", "seventeen", "eighteen", "nineteen"]
    tens = ["", "", "twenty", "thirty", "forty", "fifty"]

    h_str = hours_words[h]
    if m == 0:
        return f"its {h_str} oclock {ampm}"
    elif m < 10:
        return f"its {h_str} o {ones[m]} {ampm}"
    elif m < 20:
        return f"its {h_str} {teens[m - 10]} {ampm}"
    elif m % 10 == 0:
        return f"its {h_str} {tens[m // 10]} {ampm}"
    else:
        return f"its {h_str} {tens[m // 10]} {ones[m % 10]} {ampm}"

async def send_phrase(ws, text):
    text_clean = text.strip()
    if not text_clean:
        return

    if text_clean.lower() in ("time", "what time is it", "the time"):
        spoken = format_current_time()
        payload = {"say": spoken, "sayEmotion": 1}
        print(f"[Time] Speaking: \"{spoken}\"")
    elif text_clean.lower().startswith("vol "):
        try:
            v = int(text_clean.split()[1])
            v = max(1, min(100, v))
            payload = {"voiceVol": v, "say": f"volume {v}"}
            print(f"[Config] Volume set to: {v}%")
        except Exception:
            print("Usage: vol 100")
            return
    elif text_clean.lower() == "happy":
        payload = {"say": "im feeling very happy", "sayEmotion": 1}
    else:
        payload = {"say": text_clean, "sayEmotion": 1}

    await ws.send(json.dumps(payload))
    print(f"PenBot Spoken -> \"{payload.get('say', text_clean)}\"")

async def run_interactive():
    print("=" * 64)
    print("       PEN-BOT SPEECH TERMINAL (Direct Voice Control)        ")
    print("=" * 64)
    print(f"Connecting to PenBot at {WS_URI}...")
    
    try:
        async with websockets.connect(WS_URI, ping_interval=None) as ws:
            print(">>> CONNECTED! PenBot is ready to speak. <<<")
            print("Type whatever you want PenBot to speak and press ENTER.")
            print("Special commands: 'time', 'vol 100', 'exit'")
            print("-" * 64)

            loop = asyncio.get_event_loop()
            while True:
                try:
                    line = await loop.run_in_executor(None, input, "PenBot Speak> ")
                except (EOFError, KeyboardInterrupt):
                    print("\nExiting speech terminal.")
                    break

                text = line.strip()
                if not text:
                    continue

                if text.lower() in ("exit", "quit", "q"):
                    print("Goodbye!")
                    break

                await send_phrase(ws, text)

    except Exception as e:
        print(f"\n[!] Connection error: {e}")
        print("Please check that PenBot is powered on and connected to your Wi-Fi.")

async def run_oneshot(phrase):
    try:
        async with websockets.connect(WS_URI, ping_interval=None) as ws:
            await send_phrase(ws, phrase)
    except Exception as e:
        print(f"Error connecting to PenBot: {e}")

if __name__ == "__main__":
    if len(sys.argv) > 1:
        phrase = " ".join(sys.argv[1:])
        asyncio.run(run_oneshot(phrase))
    else:
        try:
            asyncio.run(run_interactive())
        except KeyboardInterrupt:
            print("\nClosed.")

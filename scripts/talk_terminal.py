import sys
import os
import time
import struct

try:
    import serial
except ImportError:
    os.system(f"{sys.executable} -m pip install pyserial")
    import serial

# Windows speech synthesizer helper using PowerShell
def text_to_pcm(text: str) -> bytes:
    import tempfile, subprocess
    with tempfile.NamedTemporaryFile(suffix=".wav", delete=False) as tf:
        wav_path = tf.name

    ps_script = f'''
Add-Type -AssemblyName System.Speech;
$synth = New-Object System.Speech.Synthesis.SpeechSynthesizer;
$format = New-Object System.Speech.AudioFormat.SpeechAudioFormatInfo(16000, [System.Speech.AudioFormat.AudioBitsPerSample]::Sixteen, [System.Speech.AudioFormat.AudioChannel]::Mono);
$synth.SetOutputToWaveFile("{wav_path.replace(chr(92), '/')}", $format);
$synth.Speak("{text.replace('"', '')}");
$synth.Dispose();
'''
    subprocess.run(["powershell", "-NoProfile", "-Command", ps_script], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    try:
        import wave
        with wave.open(wav_path, 'rb') as w:
            pcm_data = w.readframes(w.getnframes())
        os.remove(wav_path)
        return pcm_data
    except Exception as e:
        print(f"Synthesis error: {e}")
        return b""

def main():
    port = "COM5"
    if len(sys.argv) > 1 and sys.argv[1].startswith("COM"):
        port = sys.argv[1]

    print("=======================================================")
    print("   PEN-AI-BOT NATURAL HUMAN VOICE TERMINAL BRIDGE")
    print(f"   Connecting to ESP32 on {port} @ 115200 baud...")
    print("=======================================================")

    try:
        ser = serial.Serial(port, 115200, timeout=1)
        time.sleep(1.0)
    except Exception as e:
        print(f"Error opening {port}: {e}")
        print("Make sure the pio monitor is closed in your other terminal!")
        return

    print("Connected! Any phrase you type will be spoken by PenBot")
    print("in natural, clear human voice (no robotic effects).")
    print("Type 'exit' to quit.\n")

    while True:
        try:
            phrase = input("Say > ").strip()
            if not phrase:
                continue
            if phrase.lower() in ["exit", "quit"]:
                break

            print(f"[*] Synthesizing natural human voice: \"{phrase}\"...")
            pcm = text_to_pcm(phrase)
            if not pcm:
                continue

            print(f"[*] Sending audio to PenBot speaker ({len(pcm)} bytes)...")
            ser.reset_input_buffer()
            header = f"PCM:{len(pcm)}\n".encode('ascii')
            ser.write(header)
            ser.flush()

            # Wait for ACK_READY
            ready = False
            start_wait = time.time()
            while time.time() - start_wait < 2.0:
                line = ser.readline().decode('utf-8', errors='ignore').strip()
                if "ACK_READY" in line:
                    ready = True
                    break

            if not ready:
                print("[!] Did not receive ACK_READY from ESP32. Retrying...")
                continue

            # Stream full PCM payload in 2048-byte chunks
            chunk_size = 2048
            for offset in range(0, len(pcm), chunk_size):
                chunk = pcm[offset:offset + chunk_size]
                ser.write(chunk)
                time.sleep(0.005)

            ser.flush()

            # Wait for playback to finish
            start_play = time.time()
            while time.time() - start_play < (len(pcm) / 32000.0) + 3.0:
                line = ser.readline().decode('utf-8', errors='ignore').strip()
                if "Playback finished cleanly" in line:
                    break

            print("[✓] Spoken with crystal clarity!\n")

        except KeyboardInterrupt:
            break

    ser.close()
    print("\nDisconnected.")

if __name__ == "__main__":
    main()

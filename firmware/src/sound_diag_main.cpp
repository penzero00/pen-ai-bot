#include <Arduino.h>
#include <ESP_I2S.h>
#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#include <math.h>

#include "config.h"
#include "state.h"
#include "ai_voice.h"
#include "human_voice.h"

// ============================================================================
// PEN-AI-BOT — INTERACTIVE MAX98357A SOUND & SPEECH TERMINAL TEST
// Hardware Configuration:
// Sound cluster (config.h): GPIO 4/5/6/7/15/16
//   Mic SD/WS/SCK -> GPIO 6 / 4 / 5 (as-soldered)
//   LRC   -> GPIO 16  (Word Select / WS)
//   BCLK  -> GPIO 15  (Bit Clock)
//   DIN   -> GPIO 7   (Data Out from ESP32)
//   GAIN  -> GND      (12 dB gain)
//   SD    -> VIN      (Left Channel select)
//   GND   -> ESP32 GND
//   VIN   -> 3V3
// ============================================================================

// I2S instance on Port 1
static I2SClass ampI2s(I2S_NUM_1);
static bool ampReady = false;

// Display ST7789 instances
static SPIClass* customSpi = nullptr;
static Adafruit_ST7789* tft = nullptr;

// Voice configuration for phoneme speech synthesizer (talk.cpp)
// Preset 1 = Natural Clear Human Voice, pitch=1.00, speed=0.92
VoiceConfig globalVoiceConfig = {"Natural Human", 1.00f, 0.92f, 100, 1};

// Audio buffer for I2S playback
static constexpr size_t SAMPLE_RATE = 16000;
static int currentVuPeak = 0;
static String lastSpokenText = "Waiting for input...";

// Dummy stubs required by talk.cpp / ai_voice.h
static volatile uint32_t earBusyUntil = 0;
void penbotMarkEarBusy(uint32_t ms) { earBusyUntil = millis() + ms; }
void penbotClearEarBusy() { earBusyUntil = 0; }
bool penbotEarBusy() { return (int32_t)(millis() - earBusyUntil) < 0; }
void penbotMarkVoiceSession(uint32_t) {}
void penbotClearVoiceSession() {}
bool penbotVoiceSessionHold() { return false; }
bool penbotSpeakNeural(const char* text) {
  (void)text;
  return false;
}
bool penbotCloudTtsSay(const char* text) {
  (void)text;
  return false;
}
void penbotPlayPcm(const int16_t* pcm, size_t count, int srcHz, int gainNum, int gainDen) {
  (void)pcm;
  (void)count;
  (void)srcHz;
  (void)gainNum;
  (void)gainDen;
}
void penbotPlayClearVoiceTest() {}
void penbotBeginAudio() {}
void penbotEndAudio() {}
bool penbotAudioHold() { return false; }

// Forward declarations
void drawUi();
void updateVu(int peak);
void updateSpokenText(const String& txt);
void playTone(int freqHz, int durationMs, int16_t amplitude = 12000);
void playChime();

// ----------------------------------------------------------------------------
// Display VU Meter
// ----------------------------------------------------------------------------
static int lastDrawnW = -1;
void updateVu(int peakLevel) {
  if (!tft) return;
  const int barX = 14;
  const int barY = 196;
  const int barMaxW = 212;
  const int barH = 18;

  if (lastDrawnW < 0) {
    tft->fillRect(barX, barY, barMaxW, barH, 0x10A2);
    tft->drawRect(barX - 1, barY - 1, barMaxW + 2, barH + 2, ST77XX_WHITE);
    lastDrawnW = 0;
  }

  int w = map(constrain(peakLevel, 0, 16000), 0, 16000, 0, barMaxW);
  if (w == lastDrawnW) return;

  if (w > lastDrawnW) {
    tft->fillRect(barX + lastDrawnW, barY, w - lastDrawnW, barH, ST77XX_GREEN);
  } else {
    tft->fillRect(barX + w, barY, lastDrawnW - w, barH, 0x10A2);
  }
  lastDrawnW = w;
}

void updateSpokenText(const String& txt) {
  lastSpokenText = txt;
  if (!tft) return;
  tft->fillRect(10, 134, 220, 42, ST77XX_BLACK);
  tft->drawRect(10, 134, 220, 42, 0x2124);
  tft->setTextSize(1);
  tft->setTextColor(ST77XX_YELLOW);
  tft->setCursor(16, 140);
  tft->print("Last Spoken:");
  tft->setTextColor(ST77XX_CYAN);
  tft->setCursor(16, 155);
  String disp = txt;
  if (disp.length() > 28) disp = disp.substring(0, 25) + "...";
  tft->print(disp);
}

// ----------------------------------------------------------------------------
// Core Audio Player: Plays mono 16-bit PCM to MAX98357A I2S (Stereo L=R)
// ----------------------------------------------------------------------------
void penbotAmpPlay(const int16_t* mono, size_t count) {
  if (!ampReady || !mono || count == 0) return;

  float vol = (float)globalVoiceConfig.volume / 100.0f;
  if (vol < 0.1f) vol = 0.1f;
  if (vol > 1.0f) vol = 1.0f;

  const int peakLimit = 28000;
  size_t i = 0;
  int maxChunkPeak = 0;

  while (i < count) {
    int16_t out[512];
    size_t chunk = count - i;
    if (chunk > 256) chunk = 256;

    int chunkPeak = 0;
    for (size_t k = 0; k < chunk; k++) {
      int sample = (int)lroundf((float)mono[i + k] * vol);
      if (sample > peakLimit) sample = peakLimit;
      if (sample < -peakLimit) sample = -peakLimit;

      int absS = abs(sample);
      if (absS > chunkPeak) chunkPeak = absS;

      // Duplicate sample to both Left and Right channels:
      // Left channel is selected by SD -> VIN
      out[k * 2]     = (int16_t)sample; // Left
      out[k * 2 + 1] = (int16_t)sample; // Right
    }

    ampI2s.write((uint8_t*)out, chunk * 2 * sizeof(int16_t));
    i += chunk;

    if (chunkPeak > maxChunkPeak) maxChunkPeak = chunkPeak;
    updateVu(chunkPeak);
  }

  currentVuPeak = maxChunkPeak;
}

// ----------------------------------------------------------------------------
// Pure Sine Tone Generator with Anti-Pop Cosine Envelopes
// ----------------------------------------------------------------------------
void playTone(int freqHz, int durationMs, int16_t amplitude) {
  if (!ampReady) return;

  const int framesPerBuf = 256;
  int16_t buffer[512];
  float phase = 0.0f;
  const float step = 2.0f * (float)M_PI * (float)freqHz / (float)SAMPLE_RATE;
  int16_t peak = constrain(amplitude, 0, 24000);
  unsigned long startT = millis();

  // 10ms smooth ramp-up and ramp-down to eliminate pop/click
  const int rampSamples = (int)(SAMPLE_RATE * 0.010f); // 160 samples
  int totalSamples = (int)(SAMPLE_RATE * (durationMs / 1000.0f));
  if (totalSamples < rampSamples * 2) totalSamples = rampSamples * 2;
  int sampleIndex = 0;

  while ((int)(millis() - startT) < durationMs) {
    for (int i = 0; i < framesPerBuf; i++) {
      float env = 1.0f;
      if (sampleIndex < rampSamples) {
        env = 0.5f * (1.0f - cosf((float)sampleIndex / rampSamples * (float)M_PI));
      } else if (sampleIndex > totalSamples - rampSamples) {
        int rem = totalSamples - sampleIndex;
        if (rem < 0) rem = 0;
        env = 0.5f * (1.0f - cosf((float)rem / rampSamples * (float)M_PI));
      }

      int16_t sample = (int16_t)(sinf(phase) * (float)peak * env);
      buffer[i * 2]     = sample;
      buffer[i * 2 + 1] = sample;

      phase += step;
      if (phase >= 2.0f * (float)M_PI) phase -= 2.0f * (float)M_PI;
      sampleIndex++;
    }
    ampI2s.write((uint8_t*)buffer, sizeof(buffer));
    updateVu(peak);
  }
}

// ----------------------------------------------------------------------------
// Melodic Welcome Chime (C5 -> E5 -> G5 -> C6)
// ----------------------------------------------------------------------------
void playChime() {
  Serial.println("[Sound] Playing startup musical chime...");
  playTone(523, 110, 10000); // C5
  delay(20);
  playTone(659, 110, 11000); // E5
  delay(20);
  playTone(784, 110, 12000); // G5
  delay(20);
  playTone(1046, 260, 14000); // C6
  updateVu(0);
}

// ----------------------------------------------------------------------------
// High-Fidelity Studio Natural Human Voice Player (16 kHz 16-bit PCM)
// ----------------------------------------------------------------------------
void playHumanVoiceSample() {
  if (!ampReady) return;
  Serial.println("\n[HumanVoice] >>> PLAYING STUDIO HUMAN VOICE AUDIO <<<");
  updateSpokenText("Natural Human Voice");

  constexpr size_t chunk = 256;
  int16_t outBuf[512];

  for (size_t i = 0; i < HUMAN_VOICE_SAMPLE_COUNT; i += chunk) {
    size_t n = chunk;
    if (i + n > HUMAN_VOICE_SAMPLE_COUNT) n = HUMAN_VOICE_SAMPLE_COUNT - i;

    int chunkPeak = 0;
    for (size_t k = 0; k < n; k++) {
      int16_t s = (int16_t)pgm_read_word(&humanVoicePcm[i + k]);
      outBuf[k * 2]     = s; // Left Channel (SD -> VIN)
      outBuf[k * 2 + 1] = s; // Right Channel
      int absS = abs((int)s);
      if (absS > chunkPeak) chunkPeak = absS;
    }

    ampI2s.write((uint8_t*)outBuf, n * 2 * sizeof(int16_t));
    updateVu(chunkPeak);
  }

  updateVu(0);
  Serial.println("[HumanVoice] Studio human voice playback complete!\n");
}
void setupDisplay() {
  pinMode(PIN_TFT_BLK, OUTPUT);
  digitalWrite(PIN_TFT_BLK, HIGH);

  pinMode(PIN_TFT_RST, OUTPUT);
  digitalWrite(PIN_TFT_RST, HIGH);
  delay(10);
  digitalWrite(PIN_TFT_RST, LOW);
  delay(20);
  digitalWrite(PIN_TFT_RST, HIGH);
  delay(100);

  customSpi = new SPIClass(FSPI);
  customSpi->begin(PIN_TFT_SCK, -1, PIN_TFT_MOSI, -1);
  tft = new Adafruit_ST7789(customSpi, -1, PIN_TFT_DC, PIN_TFT_RST);
  tft->init(240, 240, SPI_MODE3);
  tft->setSPISpeed(20000000);
  tft->setRotation(2);
  tft->fillScreen(ST77XX_BLACK);
}

void drawUi() {
  if (!tft) return;
  tft->fillScreen(ST77XX_BLACK);

  // Outer border
  tft->drawRect(2, 2, 236, 236, 0x07E0);

  // Header Title
  tft->fillRect(6, 6, 228, 38, 0x08F7);
  tft->setTextColor(ST77XX_WHITE);
  tft->setTextSize(2);
  tft->setCursor(14, 12);
  tft->print("SOUND TERMINAL");
  tft->setTextSize(1);
  tft->setCursor(14, 30);
  tft->setTextColor(ST77XX_CYAN);
  tft->print("MAX98357A I2S Audio Test");

  // Hardware Pins Info Box
  tft->fillRect(8, 48, 224, 76, 0x1084);
  tft->drawRect(8, 48, 224, 76, 0x4208);
  tft->setTextColor(ST77XX_YELLOW);
  tft->setCursor(14, 54);
  tft->printf("LRC : GPIO %d   | BCLK: GPIO %d", PIN_AMP_LRC, PIN_AMP_BCLK);
  tft->setCursor(14, 68);
  tft->printf("DIN : GPIO %d    | MIC: %d/%d/%d", PIN_AMP_DIN, PIN_MIC_SD,
              PIN_MIC_WS, PIN_MIC_SCK);
  tft->setCursor(14, 82);
  tft->print("SD  : VIN(Left) | VIN : 5V / GND");
  tft->setCursor(14, 100);
  tft->setTextColor(0x07FF);
  tft->print("STATUS: Ready for Serial Input");

  // Spoken Text Box
  updateSpokenText("Type in terminal to speak");

  // VU Meter Label
  tft->setTextSize(1);
  tft->setTextColor(ST77XX_WHITE);
  tft->setCursor(14, 184);
  tft->print("AUDIO OUTPUT VU:");

  lastDrawnW = -1;
  updateVu(0);

  // Footer instructions
  tft->setTextColor(0x8410);
  tft->setCursor(14, 222);
  tft->print("Terminal: Type phrase + Enter");
}

// ----------------------------------------------------------------------------
// Process Received Line: Speak or Run Quick Test Commands
// ----------------------------------------------------------------------------
void processCommandLine(String cmd) {
  cmd.trim();
  if (cmd.length() == 0) return;

  // Stream raw 16kHz 16-bit PCM from PC (Pre-buffered in RAM to prevent I2S underruns)
  if (cmd.startsWith("PCM:")) {
    int byteCount = cmd.substring(4).toInt();
    if (byteCount > 0 && byteCount < 2000000) {
      updateSpokenText("Receiving Audio...");

      // Allocate in PSRAM (8MB available) or heap
      int16_t* pcmBuf = nullptr;
      if (psramFound()) {
        pcmBuf = (int16_t*)ps_malloc(byteCount);
      }
      if (!pcmBuf) {
        pcmBuf = (int16_t*)malloc(byteCount);
      }

      if (!pcmBuf) {
        Serial.println("[ERROR] Out of memory for PCM buffer!");
        Serial.print("\nPenBot> ");
        return;
      }

      // Signal PC that ESP32 is ready for binary payload
      Serial.println("ACK_READY");
      Serial.flush();

      size_t received = 0;
      uint8_t* rawDst = (uint8_t*)pcmBuf;
      unsigned long lastRxTime = millis();

      while (received < (size_t)byteCount) {
        if (Serial.available()) {
          size_t n = Serial.readBytes((char*)(rawDst + received), (size_t)byteCount - received);
          received += n;
          lastRxTime = millis();
        } else {
          if (millis() - lastRxTime > 3000) {
            Serial.printf("[ERROR] Receive timeout (%d / %d bytes)\n", (int)received, byteCount);
            break;
          }
          delay(1);
        }
      }

      if (received >= (size_t)byteCount) {
        Serial.printf("[PCM] Received %d bytes. Playing at full 16 kHz...\n", (int)received);
        updateSpokenText("Natural Human Voice");

        size_t totalSamples = received / sizeof(int16_t);
        constexpr size_t chunk = 256;
        int16_t stereoChunk[512];

        for (size_t i = 0; i < totalSamples; i += chunk) {
          size_t n = chunk;
          if (i + n > totalSamples) n = totalSamples - i;

          int chunkPeak = 0;
          for (size_t k = 0; k < n; k++) {
            // Volume boost (1.8x) with soft ceiling to ensure loud, crisp output
            int32_t s = (int32_t)pcmBuf[i + k] * 18 / 10;
            if (s > 28000) s = 28000;
            if (s < -28000) s = -28000;

            stereoChunk[k * 2]     = (int16_t)s; // Left (SD -> VIN)
            stereoChunk[k * 2 + 1] = (int16_t)s; // Right
            int absS = abs((int)s);
            if (absS > chunkPeak) chunkPeak = absS;
          }

          ampI2s.write((uint8_t*)stereoChunk, n * 2 * sizeof(int16_t));
          updateVu(chunkPeak);
        }

        updateVu(0);
        Serial.println("[PCM] Playback finished cleanly!\n");
      }

      free(pcmBuf);
      Serial.print("PenBot> ");
      return;
    }
  }

  Serial.printf("\n[Received] \"%s\"\n", cmd.c_str());

  if (cmd.startsWith("pitch ") || cmd.startsWith("pitch=")) {
    float p = cmd.substring(6).toFloat();
    if (p >= 0.5f && p <= 2.0f) {
      globalVoiceConfig.pitch = p;
      Serial.printf("[Config] Pitch set to: %.2f (lower=deeper, higher=brighter)\n", p);
      talkSay("pitch updated");
    } else {
      Serial.println("[Config] Invalid pitch. Range: 0.5 to 2.0 (e.g. 'pitch 0.9')");
    }
  } else if (cmd.startsWith("speed ") || cmd.startsWith("speed=")) {
    float s = cmd.substring(6).toFloat();
    if (s >= 0.5f && s <= 2.0f) {
      globalVoiceConfig.speed = s;
      Serial.printf("[Config] Speed set to: %.2f (lower=slower, higher=faster)\n", s);
      talkSay("speed updated");
    } else {
      Serial.println("[Config] Invalid speed. Range: 0.5 to 2.0 (e.g. 'speed 0.9')");
    }
  } else if (cmd.startsWith("voice ") || cmd.startsWith("voice=")) {
    int v = cmd.substring(6).toInt();
    if (v >= 1 && v <= 5) {
      globalVoiceConfig.preset = v;
      const char* names[] = {"", "Natural Clear", "Deep Male", "Standard", "Bright Female", "Warm Radio"};
      Serial.printf("[Config] Voice preset set to: %d (%s)\n", v, names[v]);
      talkSay("voice preset changed");
    } else {
      Serial.println("[Config] Presets: 1=Natural Clear, 2=Deep Male, 4=Bright Female, 5=Warm Radio");
    }
  } else if (cmd.equalsIgnoreCase("chime") || cmd.equalsIgnoreCase("melody")) {
    updateSpokenText("[Musical Chime]");
    playChime();
    Serial.println("[Sound] Chime played.");
  } else if (cmd.equalsIgnoreCase("beep") || cmd.equalsIgnoreCase("tone")) {
    updateSpokenText("[880 Hz Beep]");
    playTone(880, 500, 14000);
    updateVu(0);
    Serial.println("[Sound] 880 Hz beep played.");
  } else if (cmd.equalsIgnoreCase("sweep")) {
    updateSpokenText("[Sweep 300-2400Hz]");
    Serial.println("[Sound] Frequency sweep...");
    for (int f = 300; f <= 2400; f += 60) {
      playTone(f, 30, 12000);
    }
    updateVu(0);
    Serial.println("[Sound] Sweep complete.");
  } else if (cmd.equalsIgnoreCase("demo") || cmd.equalsIgnoreCase("human")) {
    updateSpokenText("Human Voice Demo");
    Serial.println("[Speech] Speaking human voice demo...");
    talkSay("hello this is penbot speaking clearly");
    updateVu(0);
  } else {
    // Natural human voice speech synthesis via talkSay
    updateSpokenText(cmd);
    Serial.printf("[Speech] Speaking: \"%s\"\n", cmd.c_str());
    talkSay(cmd.c_str());
    updateVu(0);
    Serial.println("[Speech] Speech complete.");
  }

  Serial.print("\nPenBot> ");
}

// ----------------------------------------------------------------------------
// Setup
// ----------------------------------------------------------------------------
void setup() {
  Serial.begin(115200);
  delay(400);

  Serial.println("\n\n=======================================================");
  Serial.println("   PEN-AI-BOT (CYBER-CUBE MINI) — SOUND SYSTEM TEST");
  Serial.println("=======================================================");
  Serial.printf(" Hardware Pinout Configured for MAX98357A:\n");
  Serial.printf("   LRC   (WS)   -> GPIO %d\n", PIN_AMP_LRC);
  Serial.printf("   BCLK  (CLK)  -> GPIO %d\n", PIN_AMP_BCLK);
  Serial.printf("   DIN   (DATA) -> GPIO %d\n", PIN_AMP_DIN);
  Serial.printf("   GAIN         -> GND (12 dB gain)\n");
  Serial.printf("   SD           -> VIN (Left Channel select)\n");
  Serial.printf("   GND          -> ESP32 GND\n");
  Serial.printf("   VIN          -> 3V3\n");
  Serial.println("=======================================================");

  setupDisplay();
  drawUi();

  // Initialize MAX98357A I2S
  ampI2s.setPins(PIN_AMP_BCLK, PIN_AMP_LRC, PIN_AMP_DIN);
  if (!ampI2s.begin(I2S_MODE_STD, SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO)) {
    Serial.printf("[ERROR] MAX98357A I2S begin failed! Error code: %d\n", ampI2s.lastError());
    ampReady = false;
  } else {
    ampReady = true;
    Serial.println("[Amp] MAX98357A I2S initialized successfully (16 kHz, 16-bit stereo).");
  }

  // Play startup greeting
  if (ampReady) {
    playChime();
    delay(300);
    playHumanVoiceSample();
  }

  Serial.println("\n-------------------------------------------------------");
  Serial.println(" READY! Type whatever you want PenBot to speak.");
  Serial.println(" Special commands: 'human' (studio voice), 'beep', 'chime'");
  Serial.println("-------------------------------------------------------");
  Serial.print("PenBot> ");
}

// ----------------------------------------------------------------------------
// Loop: Read from Serial & Speak on Enter
// ----------------------------------------------------------------------------
static String inputBuffer = "";

void loop() {
  while (Serial.available() > 0) {
    char c = (char)Serial.read();

    if (c == '\r' || c == '\n') {
      if (inputBuffer.length() > 0) {
        processCommandLine(inputBuffer);
        inputBuffer = "";
      }
    } else if (c == '\b' || c == 127) { // Backspace
      if (inputBuffer.length() > 0) {
        inputBuffer.remove(inputBuffer.length() - 1);
        Serial.print("\b \b"); // Visual backspace in terminal
      }
    } else {
      inputBuffer += c;
      Serial.print(c); // Echo character back to terminal
    }
  }

  delay(5);
}

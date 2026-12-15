#include "ai_voice.h"
#include "config.h"

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

// Speech is cloud-only: every spoken line goes through the AI provider's own
// TTS engine (Gemini TTS, Groq PlayAI/Orpheus, or an OpenAI-compatible
// /audio/speech endpoint). There is no on-chip synthesizer anymore, so if the
// cloud voice is down the robot stays silent instead of stalling the
// conversation with a slow local synthesis pass.

static SemaphoreHandle_t talkMutex = nullptr;

bool talkEngineStart() { return true; }

void talkSay(const char* text) {
  if (!text || !text[0]) return;
  if (!talkMutex) talkMutex = xSemaphoreCreateMutex();
  if (talkMutex) xSemaphoreTake(talkMutex, portMAX_DELAY);
  penbotBeginAudio();
  const bool spoke = penbotCloudTtsSay(text);
  if (!spoke) {
    // 1.3.37 restore: no local ack chirp (post–emotion-sound AI voice path).
    // Cloud miss stays silent rather than stacking MAX98357A chirps on pack.
    Serial.printf("[Voice] Cloud TTS miss (silent — ack chirp commented out): %s\n",
                  text);
    // penbotPlayAckChirp();
    // if (strlen(text) > 24) {
    //   vTaskDelay(pdMS_TO_TICKS(120));
    //   penbotPlayAckChirp();
    // }
  }
  penbotEndAudio();
  if (talkMutex) xSemaphoreGive(talkMutex);
}

void talkSayReply(const char* text) { talkSay(text); }

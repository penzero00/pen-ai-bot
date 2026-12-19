#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include "state.h"

struct AiUsageStatus {
    char primary[16];
    char activeProvider[16];
    char activeModel[48];
    uint32_t inputTokens;
    uint32_t outputTokens;
    uint32_t requests;
    bool tokenUsageKnown;
    uint32_t limit;
    uint32_t remaining;
    float limitUsedPercent;
    char limitUnit[12];
    char limitReset[32];
    bool limitKnown;
};

// Spoken on the MAX98357A with the saved pitch, speed, volume, and preset.
// emotion 255 leaves the face alone. Safe to call from Core 1 or the websocket task.
void aiVoiceSay(const char* text, uint8_t emotion);

void aiVoiceStart();
void aiLoadPrefs();
// Queue a cloud check. The AI task runs it after house Wi-Fi is the real route.
void aiRequestLinkCheck();
void aiVoiceRequestTest();
// One-line status of mic / speech-to-text / voice for /api/bot/info.
void aiVoiceDiagText(char* out, size_t len);
// Snapshot for the on-screen status page of the voice-diag build.
struct VoiceDiagSnap {
    bool homeWifi;
    bool micArmed;
    float micEnv;
    float micFloor;
    uint32_t clips;
    char provider[24];
    char stage[20];
    char heard[72];
    char stt[80];
    char tts[80];
};
void aiVoiceDiagSnap(VoiceDiagSnap* snap);
void aiVoiceListenNow();
// Run a phrase through local system commands, name wake, then text AI chat if needed.
// Used by websocket/Web Speech inject (no robot mic STT). Safe from websocket / REST.
void aiVoiceLocalHeard(const char* phrase);

void aiNoteVoice(const char* name, float pitch, float speed, uint8_t volume, uint8_t preset);
void aiNoteProvider(const char* provider, const char* baseUrl, const char* model);
void aiNoteKey(const char* key);
bool aiProviderIsSaved(const char* provider);
void aiCopyPrimaryProvider(char* provider, size_t providerLen);
void aiCopyProviderConfig(const char* provider, char* baseUrl, size_t baseUrlLen,
                         char* model, size_t modelLen);
// Copies the NVS-saved API key for a provider (empty string if none).
void aiCopyProviderKey(const char* provider, char* apiKey, size_t apiKeyLen);
// Gemini + Groq key rotation (up to AI_KEY_SLOTS keys each, NVS k_<p>, k_<p>1..k_<p>4).
#define AI_KEY_SLOTS 5
// Replace all saved keys for gemini/groq (count 0 clears). Empty model keeps the saved one.
void aiNoteProviderKeys(const char* provider, const char* const* keys, size_t count,
                        const char* model);
// Save NexusLink optional LAN/phone endpoint, model, and key (empty key clears).
void aiNoteNexusLink(const char* baseUrl, const char* model, const char* key);
// After a dashboard key save: pick primary chat brain, restart rotation at key 1.
void aiApplyKeySave();
// Raw saved key in one slot (0-based), empty if none.
void aiCopyProviderKeySlot(const char* provider, uint8_t slot, char* apiKey, size_t apiKeyLen);
// Shared rotation slot (0-based) used by both Gemini and Groq right now.
uint8_t aiCurrentKeySlot();
// Advance Gemini + Groq to the next saved key slot (1→2→…→5→1). Call once per voice turn.
void aiRotateApiKeys();
void aiCopyUsageStatus(AiUsageStatus* status);
void aiCopyPersonalInstruction(char* instruction, size_t instructionLen);
void aiNotePrompt(const char* prompt);
void aiNoteListen(bool on);
void aiNoteTimezone(const char* region, const char* timezone);
void aiResetToDefault();

// Show centered 12h clock on the ST7789 for CLOCK_SHOW_MS (Core 1 renders it).
void penbotShowClock(uint32_t holdMs = 0);
// Show Spotify-style now-playing card on the ST7789 (title/artist from voice ask).
void penbotShowSpotify(const char* title, const char* artist, uint32_t holdMs = 0);
void penbotApplyTimezone();
bool penbotTimeReady();
bool penbotFormatClock12(char* buf, size_t len);
bool penbotFormatClockSpoken(char* buf, size_t len);

// Live voice pipeline state for the web UI.
struct VoiceLive {
  char stage[16];        // LISTENING / RECORDING / BUSY / TRANSCRIBING / THINKING / SPEAKING
  bool convo;            // conversation window open
  uint32_t convoLeftMs;  // silence timer left before the conversation ends
  uint32_t convoTotalMs;
};
void aiVoiceLive(VoiceLive* v);
// True only between amp start and stop (real speaker output).
bool penbotAmpPlaying();

void aiSetPhase(const char* phase, const char* heard, const char* reply);
void aiCopyStatus(char* phase, size_t phaseLen, char* heard, size_t heardLen,
                  char* reply, size_t replyLen, bool* ready, bool* listening,
                  bool* chatting = nullptr);

// I2S owned by main.cpp. Only the AI task calls these after boot beep.
size_t penbotMicPull(int16_t* dst, size_t maxSamples);
void penbotAmpPlay(const int16_t* mono, size_t count);
bool penbotMicVoiced();
float penbotMicEnv();
float penbotMicFloor();
void penbotMicKeepFull(bool on);
void penbotMicFlush();
void penbotSetEmotion(EyeEmotion emotion);
// Brief neck wiggle after a clearly emotional spoken reply (does not talk).
void penbotNeckReact();
// Tank speeds −100..100. Holds for holdMs even if the dashboard sends a zero heartbeat.
void penbotVoiceDrive(int8_t left, int8_t right, uint16_t holdMs);
void penbotRequestListenHold();
void penbotMarkEarBusy(uint32_t ms);
void penbotClearEarBusy();
bool penbotEarBusy();
// Conversation rail lock: parks wheels/neck like audio, but the mic may still
// record follow-ups. Cliff/wall escape can still override when the amp is idle.
void penbotMarkVoiceSession(uint32_t ms);
void penbotClearVoiceSession();
bool penbotVoiceSessionHold();
void penbotMarkVoiceTurnLock(uint32_t ms);
void penbotClearVoiceTurnLock();
bool penbotVoiceTurnLocked();
void penbotRunVoiceLoopback();
// Local female neural "Hello" clip (Aria). No API key, no wake name.
void penbotPlayClearVoiceTest();
// Play mono s16 PCM, resampled to the amp rate. gainNum/gainDen is a volume scale.
void penbotPlayPcm(const int16_t* pcm, size_t count, int srcHz, int gainNum, int gainDen);
// Emotion cues + ack chirp: APIs kept, bodies disabled (1.3.37 restore).
void penbotRequestEmotionCue(uint8_t emotion);
void penbotPlayEmotionCue(uint8_t emotion);
void penbotServiceEmotionCues();
void penbotPlayAckChirp();
// Cloud TTS probe / entry point (all speech is provider voice now).
bool penbotSpeakNeural(const char* text);
// True when a hosted provider voice is usable right now (cloud brain + Wi-Fi).
bool penbotCloudTtsAvailable();
// Speak with the provider's own voice engine (Gemini TTS, Groq PlayAI, or any
// OpenAI-compatible /audio/speech). False means nothing played.
bool penbotCloudTtsSay(const char* text);
bool penbotAmpEnsure();
// Kept for boot ordering; speech is cloud-only now.
bool talkEngineStart();
// Drop motors + neck + extra TFT so speech/drive inrush cannot kill IP5306 5V.
void penbotBeginAudio();
void penbotEndAudio();
bool penbotAudioHold();
// True while a local emotion cue owns the speaker (face stays lit, just dim).
bool penbotCueHold();
// True while N20s or neck servo own the pack rail (mic/amp must stay off).
bool penbotMotionHold();
// True only while wheels or neck servo are physically driven (mic gate).
bool penbotMotorsActive();

void talkSay(const char* text);
// AI replies: provider voice. Silent when the cloud voice is unavailable.
void talkSayReply(const char* text);

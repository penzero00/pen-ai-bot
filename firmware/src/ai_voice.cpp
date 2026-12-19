#include "ai_voice.h"
#include "config.h"

#include <Arduino.h>

AiSettings globalAiSettings = {
    "gemini",
    "gemini-flash-latest",
    "https://generativelanguage.googleapis.com",
    "",
    "",
    true,
};
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include "esp_wifi.h"
#include <Preferences.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdarg.h>

extern Preferences prefs;

// --- Voice diagnostics (read by /api/bot/info) ------------------------------
// Last outcome of each stage, so "no voice / no wake" can be diagnosed from the
// dashboard without a serial cable.
static volatile uint32_t gDiagLoopBeatMs = 0;
static volatile bool gDiagMicArmed = false;
static volatile uint32_t gDiagClips = 0;
static char gDiagTts[80] = "not tried yet";
static char gDiagStt[80] = "not tried yet";
static char gDiagHeard[72] = "";
static const char* volatile gDiagStage = "LISTENING";
// Last cloud voice clip: tenths of a second sent to the amp (-1 = audio was
// not playable, 0 = nothing sent) and its source peak (0..32767).
static volatile int gTtsPlayNote = 0;
static volatile int gTtsPlayPeak = 0;
static void diagNote(char* dst, size_t len, const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(dst, len, fmt, ap);
  va_end(ap);
}
extern volatile bool voiceTestReq;

// Legacy id kept only so old dead branches compile; never loadable (Gemini + Groq + NexusLink).
static const char* kQwenProvider = "freellmapi";
// Supported providers: Gemini, Groq, and optional NexusLink.
static const char* const kAiProviders[] = {"gemini", "groq", "nexuslink"};
static constexpr size_t kAiProviderCount = sizeof(kAiProviders) / sizeof(kAiProviders[0]);

static volatile bool linkCheckReq = false;
static volatile uint8_t linkCheckTries = 0;
static volatile uint32_t linkCheckNextMs = 0;
// After boot link-check, keep the mic closed briefly so we don't open a chat from boot noise.
static volatile uint32_t listenArmMs = 0;
struct QuotaHeaders {
  uint32_t limit;
  uint32_t remaining;
  char unit[12];
  bool known;
  bool hasLimit;
  bool hasRemaining;
};
static QuotaHeaders lastQuotaHeaders = {};
static AiUsageStatus providerUsage[kAiProviderCount] = {};
static AiUsageStatus lastActiveUsage = {};

static int providerIndex(const char* provider) {
  for (size_t i = 0; i < kAiProviderCount; ++i)
    if (provider && strcasecmp(provider, kAiProviders[i]) == 0) return (int)i;
  return -1;
}

static void providerPrefKey(char* out, size_t outLen, const char* prefix,
                            const char* provider) {
  snprintf(out, outLen, "%s%s", prefix, provider ? provider : "");
}

// --- Gemini + Groq multi-key rotation ---------------------------------------
// Slot 0 = k_<p> (legacy single key), slots 1..4 = k_<p>1..k_<p>4.
// One shared RAM slot drives both providers: turn 1 uses key 1 of each, turn 2
// key 2, … key 5, then back to key 1. A provider with fewer keys wraps to its
// next saved key. RAM-only (no NVS write per turn); reboot restarts at key 1.
static volatile uint8_t gAiKeySlot = 0;

static bool isMultiKeyProvider(const char* provider) {
  return provider && (strcasecmp(provider, "gemini") == 0 || strcasecmp(provider, "groq") == 0);
}

static bool isSupportedProvider(const char* provider) {
  return isMultiKeyProvider(provider) || (provider && strcasecmp(provider, "nexuslink") == 0);
}

static void providerSlotKeyName(char* out, size_t outLen, const char* provider, uint8_t slot) {
  if (slot == 0)
    snprintf(out, outLen, "k_%s", provider);
  else
    snprintf(out, outLen, "k_%s%u", provider, (unsigned)slot);
}

static String providerSlotKey(const char* provider, uint8_t slot) {
  if (!isSupportedProvider(provider) || slot >= AI_KEY_SLOTS) return String();
  if (!isMultiKeyProvider(provider) && slot > 0) return String();
  const char* canon = strcasecmp(provider, "groq") == 0 ? "groq"
                    : strcasecmp(provider, "gemini") == 0 ? "gemini"
                                                          : "nexuslink";
  char name[16];
  providerSlotKeyName(name, sizeof(name), canon, slot);
  String key = prefs.isKey(name) ? prefs.getString(name, "") : String();
  if (slot == 0 && key.length() < 8 && strcmp(canon, "groq") == 0 && prefs.isKey("aiGroqKey"))
    key = prefs.getString("aiGroqKey", "");
  return key.length() >= 8 ? key : String();
}

static uint8_t providerKeyCount(const char* provider) {
  if (!isMultiKeyProvider(provider)) return providerSlotKey(provider, 0).length() ? 1 : 0;
  uint8_t n = 0;
  for (uint8_t s = 0; s < AI_KEY_SLOTS; ++s)
    if (providerSlotKey(provider, s).length()) ++n;
  return n;
}

// Key for the current rotation slot; if that slot is empty, the next saved one.
static String providerRotatedKey(const char* provider) {
  if (!isMultiKeyProvider(provider)) return providerSlotKey(provider, 0);
  const uint8_t start = gAiKeySlot % AI_KEY_SLOTS;
  for (uint8_t i = 0; i < AI_KEY_SLOTS; ++i) {
    String key = providerSlotKey(provider, (uint8_t)((start + i) % AI_KEY_SLOTS));
    if (key.length()) return key;
  }
  return String();
}

static bool providerHasCredentials(const char* provider) {
  if (!isSupportedProvider(provider)) return false;
  if (isMultiKeyProvider(provider)) return providerRotatedKey(provider).length() > 0;
  return providerSlotKey("nexuslink", 0).length() > 0;
}

static bool loadProviderProfile(AiSettings* cfg, const char* provider) {
  if (!cfg || !isSupportedProvider(provider)) return false;
  const bool groq = strcasecmp(provider, "groq") == 0;
  const bool nexus = strcasecmp(provider, "nexuslink") == 0;
  provider = groq ? "groq" : (nexus ? "nexuslink" : "gemini");
  char urlName[16], modelName[16];
  providerPrefKey(urlName, sizeof(urlName), "u_", provider);
  providerPrefKey(modelName, sizeof(modelName), "m_", provider);
  String key = nexus ? providerSlotKey("nexuslink", 0) : providerRotatedKey(provider);
  if (key.length() < 8) return false;

  String url = prefs.isKey(urlName) ? prefs.getString(urlName, "") : String();
  String model = prefs.isKey(modelName) ? prefs.getString(modelName, "") : String();
  if (groq) {
    if (!url.length()) url = "https://api.groq.com/openai/v1";
    // Default only when unset — user/NVS model is never overwritten here.
    if (!model.length()) model = "openai/gpt-oss-20b";
  } else if (nexus) {
    if (!model.length()) model = "nexuslink";
  } else {
    if (!url.length()) url = "https://generativelanguage.googleapis.com";
    if (!model.length()) model = "gemini-flash-latest";
  }
  strlcpy(cfg->provider, provider, sizeof(cfg->provider));
  strlcpy(cfg->apiKey, key.c_str(), sizeof(cfg->apiKey));
  strlcpy(cfg->baseUrl, url.c_str(), sizeof(cfg->baseUrl));
  strlcpy(cfg->model, model.c_str(), sizeof(cfg->model));
  return true;
}

// Cloud failover order (Gemini + Groq only).
static const char* kCloudProviderOrder[] = {"groq", "gemini"};

static bool isNexusLinkProvider(const char* provider) {
  return provider && strcasecmp(provider, "nexuslink") == 0;
}

static bool nextSavedProvider(AiSettings* cfg, uint16_t* triedMask) {
  if (!cfg || !triedMask) return false;
  const int primary = providerIndex(cfg->provider);
  if (primary >= 0) *triedMask |= (uint16_t)(1U << primary);

  // Prefer saved cloud providers in priority order (skip NexusLink).
  for (const char* name : kCloudProviderOrder) {
    const int index = providerIndex(name);
    if (index < 0) continue;
    const uint16_t bit = (uint16_t)(1U << index);
    if (*triedMask & bit) continue;
    if (!providerHasCredentials(name)) continue;
    *triedMask |= bit;
    if (loadProviderProfile(cfg, name)) return true;
  }
  return false;
}

// If NexusLink is selected and home Wi-Fi is connected with a saved cloud key, switch active chat to cloud.
static bool preferCloudOverNexusLink(AiSettings* cfg, bool persist) {
  if (!cfg || !isNexusLinkProvider(cfg->provider)) return false;
  if (WiFi.status() != WL_CONNECTED) return false;
  AiSettings cloud = {};
  for (const char* name : kCloudProviderOrder) {
    if (!providerHasCredentials(name)) continue;
    if (!loadProviderProfile(&cloud, name)) continue;
    *cfg = cloud;
    if (persist) {
      strlcpy(globalAiSettings.provider, cloud.provider, sizeof(globalAiSettings.provider));
      strlcpy(globalAiSettings.baseUrl, cloud.baseUrl, sizeof(globalAiSettings.baseUrl));
      strlcpy(globalAiSettings.model, cloud.model, sizeof(globalAiSettings.model));
      strlcpy(globalAiSettings.apiKey, cloud.apiKey, sizeof(globalAiSettings.apiKey));
      prefs.putString("aiProv", globalAiSettings.provider);
      prefs.putString("aiUrl", globalAiSettings.baseUrl);
      prefs.putString("aiModel", globalAiSettings.model);
      prefs.putString("aiKey", globalAiSettings.apiKey);
    }
    Serial.printf("[AI] Prefer cloud provider %s over NexusLink\n", cloud.provider);
    return true;
  }
  return false;
}

static bool providerResponseError(const char* body) {
  if (!body || !body[0]) return true;
  const char* p = body;
  while ((p = strstr(p, "\"error\"")) != nullptr) {
    p += 7;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    if (*p == ':') return true;
  }
  return false;
}

// Only strip clearly invalid chat models (STT IDs / other-provider leftovers).
static bool chatModelIsUnusableForProvider(const char* provider, const char* model) {
  if (!model || !model[0]) return true;
  if (strncmp(model, "whisper", 7) == 0) return true;  // STT-only
  if (!provider) return false;
  if (strcasecmp(provider, "groq") == 0 &&
      (strstr(model, "gemini") || strcasecmp(model, "nexuslink") == 0))
    return true;
  if (strcasecmp(provider, "gemini") == 0 &&
      (strncmp(model, "llama", 5) == 0 || strncmp(model, "openai/", 7) == 0 ||
       strcasecmp(model, "nexuslink") == 0))
    return true;
  return false;
}

// Free/dev Groq retired these on 2026-08-16 — they 404 and must not be auto-fallbacks.
// Enterprise keys may still work; user-saved ids are tried once, then gpt-oss.
static bool groqModelRetiredFreeTier(const char* model) {
  if (!model || !model[0]) return false;
  return strcasecmp(model, "llama-3.1-8b-instant") == 0 ||
         strcasecmp(model, "llama-3.3-70b-versatile") == 0 ||
         strcasecmp(model, "llama3-8b-8192") == 0 ||
         strcasecmp(model, "llama3-70b-8192") == 0 ||
         strstr(model, "llama-4-scout") != nullptr ||
         strstr(model, "qwen3-32b") != nullptr;
}

// Soft repairs only. Never clobber custom relays, Azure URLs, or user models.
static void normalizeProviderEndpoint(AiSettings* cfg) {
  if (!cfg || !cfg->provider[0]) return;

  if (strcasecmp(cfg->provider, "groq") == 0) {
    // Official Groq host without /openai/v1 → HTTP 404 on every call.
    // Custom hosts (LAN relays, proxies) are left untouched.
    if (!cfg->baseUrl[0]) {
      strlcpy(cfg->baseUrl, "https://api.groq.com/openai/v1", sizeof(cfg->baseUrl));
    } else if (strstr(cfg->baseUrl, "api.groq.com") && !strstr(cfg->baseUrl, "/openai/v1")) {
      strlcpy(cfg->baseUrl, "https://api.groq.com/openai/v1", sizeof(cfg->baseUrl));
    }
    if (chatModelIsUnusableForProvider("groq", cfg->model)) {
      strlcpy(cfg->model, "openai/gpt-oss-20b", sizeof(cfg->model));
    }
  } else if (strcasecmp(cfg->provider, "openai") == 0) {
    if (!cfg->baseUrl[0])
      strlcpy(cfg->baseUrl, "https://api.openai.com/v1", sizeof(cfg->baseUrl));
  } else if (strcasecmp(cfg->provider, "deepseek") == 0) {
    if (!cfg->baseUrl[0])
      strlcpy(cfg->baseUrl, "https://api.deepseek.com/v1", sizeof(cfg->baseUrl));
  } else if (strcasecmp(cfg->provider, "gemini") == 0) {
    if (chatModelIsUnusableForProvider("gemini", cfg->model)) {
      strlcpy(cfg->model, "gemini-flash-latest", sizeof(cfg->model));
    }
  }
  // gemini / anthropic / azure / copilot / ollama / freellmapi / custom / nexuslink:
  // no forced URL rewrite — profiles stay as the user saved them.
}

static size_t providerModelCandidates(const AiSettings& cfg, char models[][48], size_t capacity) {
  // Always try the user's saved model first; extras are soft fallbacks on 404/429.
  const char* candidates[5] = {nullptr, nullptr, nullptr, nullptr, nullptr};
  size_t nCand = 0;
  auto add = [&](const char* m) {
    if (!m || !m[0] || nCand >= 5) return;
    candidates[nCand++] = m;
  };

  // Prefer a live free-tier Groq model ahead of a saved retired Llama id.
  if (strcasecmp(cfg.provider, "groq") == 0 && groqModelRetiredFreeTier(cfg.model)) {
    add("openai/gpt-oss-20b");
  } else if (cfg.model[0] && !chatModelIsUnusableForProvider(cfg.provider, cfg.model)) {
    add(cfg.model);
  }

  if (strcasecmp(cfg.provider, "gemini") == 0) {
    add("gemini-2.5-flash");
    add("gemini-2.0-flash-lite");
    add("gemini-flash-latest");
  } else if (strcasecmp(cfg.provider, "groq") == 0) {
    // Current free-tier chat models (Llama ids 404 for free/dev since 2026-08-16).
    add("openai/gpt-oss-20b");
    add("openai/gpt-oss-120b");
    add("qwen/qwen3.8-27b");
  } else if (strcasecmp(cfg.provider, "openai") == 0) {
    add("gpt-4.1-mini");
    add("gpt-4o-mini");
    add("gpt-4o");
  } else if (strcasecmp(cfg.provider, "deepseek") == 0) {
    add("deepseek-chat");
    add("deepseek-reasoner");
  } else if (cfg.model[0]) {
    // anthropic / azure / copilot / ollama / custom / freellmapi: user model only
    // (no invented fallbacks that could hit the wrong API shape).
  }

  size_t count = 0;
  for (size_t i = 0; i < nCand && count < capacity; ++i) {
    bool duplicate = false;
    for (size_t j = 0; j < count; ++j)
      if (strcasecmp(models[j], candidates[i]) == 0) duplicate = true;
    if (!duplicate) strlcpy(models[count++], candidates[i], sizeof(models[0]));
  }
  if (count == 0 && cfg.model[0] && count < capacity) {
    strlcpy(models[count++], cfg.model, sizeof(models[0]));
  }
  return count;
}

static bool modelUnavailableOrLimited(int status, const char* body) {
  // 404/429 → try next model candidate; other providers still fail over via nextSavedProvider.
  if (status == 429 || status == 404) return true;
  if (!body) return false;
  return strstr(body, "model_not_found") || strstr(body, "model not found") ||
         strstr(body, "model unavailable") || strstr(body, "model is unavailable") ||
         strstr(body, "rate_limit") || strstr(body, "rate limit") ||
         strstr(body, "quota") || strstr(body, "resource_exhausted");
}

static uint32_t pullJsonUnsigned(const char* body, const char* key) {
  if (!body || !key || !key[0]) return 0;
  char needle[48];
  snprintf(needle, sizeof(needle), "\"%s\"", key);
  const char* p = strstr(body, needle);
  if (!p) return 0;
  p += strlen(needle);
  while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
  if (*p++ != ':') return 0;
  while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
  return (uint32_t)strtoul(p, nullptr, 10);
}

static bool pullJsonFloat(const char* body, const char* key, float* value) {
  if (!body || !key || !key[0] || !value) return false;
  char needle[48];
  snprintf(needle, sizeof(needle), "\"%s\"", key);
  const char* p = strstr(body, needle);
  if (!p) return false;
  p += strlen(needle);
  while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
  if (*p++ != ':') return false;
  while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
  char* end = nullptr;
  const float parsed = strtof(p, &end);
  if (end == p || parsed < 0.0f || parsed > 100.0f) return false;
  *value = parsed;
  return true;
}

static bool hostLooksLan(const char* host) {
  if (!host || !host[0]) return false;
  if (strncmp(host, "192.168.", 8) == 0 || strncmp(host, "10.", 3) == 0 ||
      strncmp(host, "172.", 4) == 0)
    return true;
  if (strcasecmp(host, "localhost") == 0 || strcmp(host, "127.0.0.1") == 0) return true;
  return false;
}

static bool looksLikeGeminiKey(const char* key) {
  return key && (strncmp(key, "AQ.", 3) == 0 || strncmp(key, "AIza", 4) == 0);
}

// After Gemini 429: prefer Groq (current rotated key), then Gemini. Gemini + Groq only.
static void fillSpeechFallback(AiSettings* cfg) {
  if (!cfg) return;
  if (loadProviderProfile(cfg, "groq")) {
    Serial.println("[AI] Fallback provider: Groq profile (online STT/chat)");
    return;
  }
  if (loadProviderProfile(cfg, "gemini")) {
    Serial.println("[AI] Fallback provider: Gemini profile");
    return;
  }
  Serial.println("[AI] Fallback provider: none (no Gemini/Groq key saved)");
}

// Pick any saved cloud provider. Never returns NexusLink.
static bool loadCloudChatFallback(AiSettings* cfg) {
  if (!cfg) return false;
  for (const char* p : kCloudProviderOrder) {
    if (providerHasCredentials(p) && loadProviderProfile(cfg, p)) {
      Serial.printf("[AI] Cloud fallback → %s\n", p);
      return true;
    }
  }
  AiSettings tmp = {};
  fillSpeechFallback(&tmp);
  if (isNexusLinkProvider(tmp.provider)) return false;
  if (tmp.apiKey[0] || strcasecmp(tmp.provider, "ollama") == 0 ||
      strcasecmp(tmp.provider, kQwenProvider) == 0) {
    *cfg = tmp;
    return cfg->provider[0] != 0;
  }
  return false;
}

// Skip burning Gemini audio STT while free-tier quota is hot.
static uint32_t geminiSttCooldownUntil = 0;
static uint32_t groqSttCoolUntil = 0;  // HTTP 429/503 — stop hammering Whisper
static uint32_t groqTtsCoolUntil = 0;  // HTTP 429 on Orpheus
static uint32_t lanSttFailUntil = 0;

namespace {

SemaphoreHandle_t aiMutex = nullptr;
QueueHandle_t sayQ = nullptr;
volatile bool listenNowFlag = false;
volatile bool localHeardFlag = false;
char localHeardBuf[120] = "";

bool pullLastKey(const char* body, const char* key, char* out, size_t outLen);

struct SayJob {
  char text[200];
  uint8_t emotion;
};

char phase_[16] = "idle";
char heard_[120] = "";
char reply_[160] = "";
char action_[16] = "";
bool awakeFlag_ = false;

// Wake-name chat: stay open until 20s with no new user speech.
bool inConvo = false;
uint32_t convoUntil = 0;
char history_[1600] = "";

void lockAi() {
  if (aiMutex) xSemaphoreTake(aiMutex, portMAX_DELAY);
}
void unlockAi() {
  if (aiMutex) xSemaphoreGive(aiMutex);
}

static bool isKeyLimitStatus(int status) {
  return status == 429 || status == 401 || status == 403;
}

static uint8_t providerActiveSlot(const char* provider) {
  if (!isMultiKeyProvider(provider)) return 0;
  const uint8_t start = gAiKeySlot % AI_KEY_SLOTS;
  for (uint8_t i = 0; i < AI_KEY_SLOTS; ++i) {
    const uint8_t s = (uint8_t)((start + i) % AI_KEY_SLOTS);
    if (providerSlotKey(provider, s).length()) return s;
  }
  return 0;
}

// Switch instantaneously to the next saved key of `provider` when rate/quota-limited.
static bool aiAdvanceKeyOnLimit(const char* provider, char* keyOut, size_t keyLen,
                                uint8_t* triedMask, int status) {
  if (!isMultiKeyProvider(provider) || !triedMask) return false;
  bool switched = false;
  uint8_t cur = 0, next = 0;
  lockAi();
  cur = providerActiveSlot(provider);
  *triedMask |= (uint8_t)(1u << cur);
  for (uint8_t i = 1; i < AI_KEY_SLOTS; ++i) {
    const uint8_t s = (uint8_t)((cur + i) % AI_KEY_SLOTS);
    if ((*triedMask) & (uint8_t)(1u << s)) continue;
    String k = providerSlotKey(provider, s);
    if (k.length()) {
      *triedMask |= (uint8_t)(1u << s);
      gAiKeySlot = s;
      next = s;
      if (strcasecmp(globalAiSettings.provider, provider) == 0) {
        strlcpy(globalAiSettings.apiKey, k.c_str(), sizeof(globalAiSettings.apiKey));
      }
      if (strcasecmp(provider, "groq") == 0) {
        groqSttCoolUntil = 0;
        groqTtsCoolUntil = 0;
      } else {
        geminiSttCooldownUntil = 0;
      }
      if (keyOut && keyLen) strlcpy(keyOut, k.c_str(), keyLen);
      switched = true;
      break;
    }
  }
  unlockAi();
  if (switched) {
    Serial.printf("[AI] %s HTTP %d — instant switch to key %u\n", provider, status,
                  (unsigned)next + 1u);
  }
  return switched;
}

void recordAiUsage(const char* provider, const char* model, const char* response) {
  const int index = providerIndex(provider);
  if (index < 0) return;
  const uint32_t input = pullJsonUnsigned(response, "prompt_tokens") +
                         pullJsonUnsigned(response, "input_tokens");
  const uint32_t output = pullJsonUnsigned(response, "completion_tokens") +
                          pullJsonUnsigned(response, "output_tokens");
  lockAi();
  AiUsageStatus& usage = providerUsage[index];
  strlcpy(usage.activeProvider, provider, sizeof(usage.activeProvider));
  strlcpy(usage.activeModel, model ? model : "", sizeof(usage.activeModel));
  usage.inputTokens += input;
  usage.outputTokens += output;
  if (input || output) usage.tokenUsageKnown = true;
  usage.requests++;
  if (lastQuotaHeaders.known) {
    usage.limit = lastQuotaHeaders.limit;
    usage.remaining = lastQuotaHeaders.remaining;
    usage.limitUsedPercent =
        ((float)(lastQuotaHeaders.limit - lastQuotaHeaders.remaining) * 100.0f) /
        (float)lastQuotaHeaders.limit;
    usage.limitKnown = true;
    strlcpy(usage.limitUnit, lastQuotaHeaders.unit, sizeof(usage.limitUnit));
    usage.limitReset[0] = 0;
  } else if (strcasecmp(provider, "copilotrelay") == 0) {
    float remainingPercent = 0.0f;
    const uint32_t entitlement = pullJsonUnsigned(response, "entitlementRequests");
    const uint32_t used = pullJsonUnsigned(response, "usedRequests");
    char kind[12] = "";
    if (entitlement > 0 && pullJsonFloat(response, "remainingPercentage", &remainingPercent) &&
        pullLastKey(response, "quotaKind", kind, sizeof(kind))) {
      usage.limit = entitlement;
      usage.remaining = used >= entitlement ? 0 : entitlement - used;
      usage.limitUsedPercent = 100.0f - remainingPercent;
      usage.limitKnown = true;
      strlcpy(usage.limitUnit, kind, sizeof(usage.limitUnit));
      usage.limitReset[0] = 0;
      pullLastKey(response, "resetDate", usage.limitReset, sizeof(usage.limitReset));
    }
  }
  lastActiveUsage = usage;
  unlockAi();
}

bool geminiKey(const char* key) {
  return key && (strncmp(key, "AQ.", 3) == 0 || strncmp(key, "AIza", 4) == 0);
}

bool geminiBusyOrMissing(int status) {
  return status == 404 || status == 429 || status == 503 || status < 0;
}

// Keep Gemini from burning seconds (and the whole output budget) on hidden
// reasoning. Gemini 2.5 wants thinkingBudget=0; Gemini 3 / gemini-flash-latest
// reject that field and want the thinkingLevel enum instead.
static const char* geminiThinkingOpt(const char* model) {
  if (!model || !model[0]) return "";
  if (strstr(model, "2.5")) return ",\"thinkingConfig\":{\"thinkingBudget\":0}";
  if (strstr(model, "gemini-3") || strstr(model, "gemini-4") ||
      strstr(model, "gemini-flash-latest") || strstr(model, "gemini-flash-lite-latest"))
    return ",\"thinkingConfig\":{\"thinkingLevel\":\"low\"}";
  return "";
}

void pinGemini(AiSettings* cfg) {
  if (!cfg || !geminiKey(cfg->apiKey)) return;
  strlcpy(cfg->provider, "gemini", sizeof(cfg->provider));
  // Keep the last model that answered (including lite). Only replace dead 2.x IDs.
  // Forcing away from lite was resetting every turn to 3.6 → endless 429 cascades.
  if (!cfg->model[0] || !strstr(cfg->model, "gemini") || strstr(cfg->model, "2.5") ||
      strstr(cfg->model, "2.0")) {
    strlcpy(cfg->model, "gemini-3.6-flash", sizeof(cfg->model));
  }
  if (!strstr(cfg->baseUrl, "generativelanguage.googleapis.com")) {
    strlcpy(cfg->baseUrl, "https://generativelanguage.googleapis.com", sizeof(cfg->baseUrl));
  }
}

bool houseWifiUp() {
  const bool staMode =
      (static_cast<uint8_t>(WiFi.getMode()) & static_cast<uint8_t>(WIFI_STA)) != 0;
  if (!staMode) return false;
  wifi_ap_record_t apInfo;
  memset(&apInfo, 0, sizeof(apInfo));
  if (esp_wifi_sta_get_ap_info(&apInfo) != ESP_OK || !apInfo.ssid[0]) return false;
  if (strcmp(reinterpret_cast<const char *>(apInfo.ssid), PENBOT_AP_SSID) == 0) {
    return false;
  }
  IPAddress ap = WiFi.softAPIP();
  if (ap == IPAddress(0, 0, 0, 0)) ap = IPAddress(192, 168, 4, 1);
  IPAddress ip = WiFi.STA.localIP();
  if (ip == IPAddress(0, 0, 0, 0) || ip == ap) ip = WiFi.localIP();
  // Only the robot SoftAP IP is a false lease — home routers may use 192.168.4.x.
  if (ip == IPAddress(0, 0, 0, 0) || ip == ap) return false;
  return true;
}
// SoftAP is enough for phone inject / local drive; STT still needs internet.
bool localNetUp() {
  return houseWifiUp() || (WiFi.getMode() & WIFI_AP);
}

bool phoneOnSoftAp() { return WiFi.softAPgetStationNum() > 0; }

// NexusLink lives on the phone (SoftAP client 192.168.4.2 or house LAN).
bool nexusLinkReachable() {
  char url[96];
  char prov[16];
  bool keyOk = false;
  lockAi();
  strlcpy(prov, globalAiSettings.provider, sizeof(prov));
  strlcpy(url, globalAiSettings.baseUrl, sizeof(url));
  keyOk = strlen(globalAiSettings.apiKey) >= 8;
  unlockAi();
  if (strcasecmp(prov, "nexuslink") != 0 || !keyOk) return false;
  if (strstr(url, "192.168.4.")) return phoneOnSoftAp();
  return houseWifiUp() || phoneOnSoftAp();
}

bool aiChatReachable() { return houseWifiUp() || nexusLinkReachable(); }

void prepareCloudRoute() {
  if (!houseWifiUp()) return;
  WiFi.STA.setDefault();
  WiFi.setDNS(IPAddress(8, 8, 8, 8), IPAddress(1, 1, 1, 1));
}

void compactAlnum(const char* in, char* out, size_t outLen) {
  size_t j = 0;
  if (!in) {
    out[0] = 0;
    return;
  }
  for (size_t i = 0; in[i] && j + 1 < outLen; i++) {
    unsigned char c = (unsigned char)in[i];
    if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) out[j++] = (char)c;
  }
  out[j] = 0;
}

void copyBotName(char* out, size_t outLen) {
  lockAi();
  strlcpy(out, globalBotName[0] ? globalBotName : PENBOT_WAKE_NAME, outLen);
  unlockAi();
}

int editDist(const char* a, const char* b, int maxD) {
  int na = (int)strlen(a), nb = (int)strlen(b);
  if (abs(na - nb) > maxD) return maxD + 1;
  if (na > 24 || nb > 24) return maxD + 1;
  int prev[25], cur[25];
  for (int j = 0; j <= nb; j++) prev[j] = j;
  for (int i = 1; i <= na; i++) {
    cur[0] = i;
    int rowMin = cur[0];
    for (int j = 1; j <= nb; j++) {
      int cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
      cur[j] = prev[j - 1] + cost;
      int del = prev[j] + 1;
      int ins = cur[j - 1] + 1;
      if (del < cur[j]) cur[j] = del;
      if (ins < cur[j]) cur[j] = ins;
      if (cur[j] < rowMin) rowMin = cur[j];
    }
    if (rowMin > maxD) return maxD + 1;
    for (int j = 0; j <= nb; j++) prev[j] = cur[j];
  }
  return prev[nb];
}

static void soundFold(const char* in, char* out, size_t outLen) {
  size_t j = 0;
  if (!in) {
    if (outLen) out[0] = 0;
    return;
  }
  for (size_t i = 0; in[i] && j + 1 < outLen; i++) {
    char c = (char)tolower((unsigned char)in[i]);
    if (c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u' || c == 'y') {
      c = '*';
    } else if (c == 'p' || c == 'b' || c == 'v') {
      c = 'b';
    } else if (c == 't' || c == 'd') {
      c = 't';
    } else if (c == 'k' || c == 'c' || c == 'q') {
      c = 'k';
    } else if (c == 's' || c == 'z') {
      c = 's';
    }
    if (j == 0 || out[j - 1] != c) {
      out[j++] = c;
    }
  }
  out[j] = 0;
}

// Fixed wake aliases for Chuwi (STT often invents Chewy / Chewey / Cheewee).
static bool matchesWakeAlias(const char* cand) {
  if (!cand || !cand[0]) return false;
  static const char* kAliases[] = {
      // Base name + the renderings English STT commonly produces for "Chuwi".
      "chuwi",   "chewy",   "chewey",  "cheewee", "chewee",  "chuwee",
      "chewie",  "chuey",   "chui",    "chuwy",   "chuwii",  "chewyi",
      "qiwi",    "chuwey",  "chewwy",  "chewwie", "cheui",   "chuwie",
      "chooi",   "chowy",   "chewyee", "tsui",    "chuuwi",  "chuwyi",
      // Short / clipped / accented forms ("chuy", "chwee", "shuwi"...).
      "chuy",    "chuwe",   "chuw",    "chewi",   "chwee",   "chwi",
      "zhui",    "shuwi",   "chooey",  "chooie",  "chuewi",  "cheewy",
      // Spoken as two words: "chew wee", "choo wee", "chew we".
      "chewwee", "chewwe",  "choowee", "chuuwee",
      // Model brand aliases.
      "penbot",  "pen bot"};
  for (size_t i = 0; i < sizeof(kAliases) / sizeof(kAliases[0]); i++) {
    if (strcmp(cand, kAliases[i]) == 0) return true;
    const int al = (int)strlen(kAliases[i]);
    const int cl = (int)strlen(cand);
    const int maxD = (al >= 5) ? 2 : 1;
    if (abs(al - cl) <= maxD && editDist(kAliases[i], cand, maxD) <= maxD) {
      return true;
    }
  }
  return false;
}

bool tokenMatchesBotName(const char* tokAlnum) {
  if (!tokAlnum || !tokAlnum[0]) return false;
  char name[32];
  copyBotName(name, sizeof(name));
  char nameC[32];
  compactAlnum(name, nameC, sizeof(nameC));
  if (!nameC[0]) return false;
  const int nameLen = (int)strlen(nameC);
  if (nameLen < 2) return false;

  const char* cand = tokAlnum;
  if (strncmp(cand, "hello", 5) == 0 && (int)strlen(cand) > 5 + 1) cand += 5;
  else if (strncmp(cand, "hey", 3) == 0 && (int)strlen(cand) > 3 + 1) cand += 3;
  else if (strncmp(cand, "hi", 2) == 0 && (int)strlen(cand) > 2 + 1) cand += 2;
  else if (strncmp(cand, "ok", 2) == 0 && (int)strlen(cand) > 2 + 1) cand += 2;
  else if (strncmp(cand, "yo", 2) == 0 && (int)strlen(cand) > 2 + 1) cand += 2;

  const int tl = (int)strlen(cand);
  if (tl < 2) return false;
  if (strcmp(cand, nameC) == 0) return true;
  if (matchesWakeAlias(cand)) return true;

  // Dynamic edit distance based on name length (2 edits allowed for names >= 5 chars)
  const int maxD = (nameLen >= 5) ? 2 : (nameLen >= 3 ? 1 : 0);
  if (maxD > 0 && tl >= nameLen - maxD && tl <= nameLen + maxD) {
    if (editDist(nameC, cand, maxD) <= maxD) return true;
  }

  // Sound-folded phonetic match (vowel / consonant sound-alike tolerance)
  char nameFold[32], candFold[36];
  soundFold(nameC, nameFold, sizeof(nameFold));
  soundFold(cand, candFold, sizeof(candFold));
  if (nameFold[0] && strcmp(candFold, nameFold) == 0) return true;

  // Alias phonetic fold (chewy ≈ chuwi)
  char aliasFold[32];
  soundFold("chuwi", aliasFold, sizeof(aliasFold));
  if (aliasFold[0] && strcmp(candFold, aliasFold) == 0) return true;

  const int foldLen = (int)strlen(nameFold);
  const int candFoldLen = (int)strlen(candFold);
  const int foldMaxD = (foldLen >= 5) ? 1 : 0;
  if (foldMaxD > 0 && abs(candFoldLen - foldLen) <= foldMaxD) {
    if (editDist(nameFold, candFold, foldMaxD) <= foldMaxD) return true;
  }

  return false;
}

bool mentionsBotName(const char* text) {
  if (!text || !text[0]) return false;

  char toks[8][36];
  int nTok = 0;
  char token[36];
  size_t t = 0;
  for (size_t i = 0;; i++) {
    unsigned char c = (unsigned char)text[i];
    const bool end = (c == 0);
    const bool sp = end || c == ' ' || c == '\t' || c == '\n' || c == '\r' ||
                    c == ',' || c == '.' || c == '!' || c == '?' || c == '"' ||
                    c == '\'' || c == ':' || c == ';';
    if (!sp) {
      if (t + 1 < sizeof(token)) token[t++] = (char)c;
    } else if (t > 0) {
      token[t] = 0;
      if (nTok < 8) {
        compactAlnum(token, toks[nTok], sizeof(toks[0]));
        if (toks[nTok][0]) nTok++;
      }
      t = 0;
    }
    if (end) break;
  }

  for (int i = 0; i < nTok; i++) {
    if (tokenMatchesBotName(toks[i])) return true;
  }
  // Join 2–4 consecutive tokens: "cyber"+"cube" → "cybercube"
  for (int i = 0; i < nTok; i++) {
    char joined[40] = "";
    for (int n = 1; n <= 4 && i + n <= nTok; n++) {
      strlcat(joined, toks[i + n - 1], sizeof(joined));
      if (n >= 2 && tokenMatchesBotName(joined)) return true;
    }
  }
  return false;
}

bool pullAwakeFlag(const char* body) {
  if (!body) return false;
  const char* p = body;
  while ((p = strstr(p, "awake")) != nullptr) {
    p += 5;
    while (*p == '"' || *p == ' ' || *p == ':' || *p == '\n' || *p == '\r' || *p == '\t') p++;
    if (strncmp(p, "true", 4) == 0) return true;
    if (*p == '1' && (p[1] == ',' || p[1] == '}' || p[1] == ' ' || p[1] == '\n')) return true;
  }
  return false;
}

void clearConvo() {
  inConvo = false;
  convoUntil = 0;
  history_[0] = 0;
  penbotClearVoiceSession();
  Serial.println("[AI] Conversation ended.");
}

void bumpConvo() {
  inConvo = true;
  convoUntil = millis() + (uint32_t)VOICE_SESSION_MS;
  penbotMarkVoiceSession((uint32_t)VOICE_SESSION_MS + 400u);
}

static int countWords(const char* s) {
  int n = 0;
  bool inWord = false;
  if (!s) return 0;
  for (const char* p = s; *p; p++) {
    const bool sp = (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r');
    if (!sp) {
      if (!inWord) {
        n++;
        inWord = true;
      }
    } else {
      inWord = false;
    }
  }
  return n;
}

void appendHistory(const char* who, const char* text) {
  if (!who || !text || !text[0]) return;
  char line[200];
  snprintf(line, sizeof(line), "%s: %s\n", who, text);
  size_t need = strlen(line);
  size_t have = strlen(history_);
  while (have + need + 1 >= sizeof(history_) && have > 0) {
    const char* nl = strchr(history_, '\n');
    if (!nl) {
      history_[0] = 0;
      have = 0;
      break;
    }
    size_t drop = (size_t)(nl - history_) + 1;
    memmove(history_, history_ + drop, have - drop + 1);
    have = strlen(history_);
  }
  strlcat(history_, line, sizeof(history_));
}

bool sameText(const char* a, const char* b) {
  if (!a || !b) return false;
  while (*a && *b) {
    char ca = (char)tolower((unsigned char)*a++);
    char cb = (char)tolower((unsigned char)*b++);
    if (ca != cb) return false;
  }
  return *a == 0 && *b == 0;
}

void copySafe(char* dst, size_t dstLen, const char* src, bool modelChars) {
  if (!dst || dstLen == 0) return;
  size_t j = 0;
  if (!src) {
    dst[0] = 0;
    return;
  }
  for (size_t i = 0; src[i] && j + 1 < dstLen; i++) {
    unsigned char c = (unsigned char)src[i];
    if (modelChars) {
      if (!(isalnum(c) || c == '.' || c == '_' || c == '-' || c == ':' || c == '/')) continue;
    }
    dst[j++] = (char)c;
  }
  dst[j] = 0;
}

void jsonEscape(const char* in, char* out, size_t outLen) {
  size_t j = 0;
  if (!in) in = "";
  for (size_t i = 0; in[i] && j + 2 < outLen; i++) {
    char c = in[i];
    if (c == '"' || c == '\\') {
      out[j++] = '\\';
      out[j++] = c;
    } else if (c == '\n' || c == '\r' || c == '\t') {
      out[j++] = ' ';
    } else if ((unsigned char)c >= 32 && (unsigned char)c < 127) {
      out[j++] = c;
    }
  }
  out[j] = 0;
}

// Extract a JSON string value for "key":"value" (handles \" escapes). Prefers last match.
bool pullLastKey(const char* body, const char* key, char* out, size_t outLen) {
  out[0] = 0;
  if (!body || !key || !key[0]) return false;
  char needle[48];
  snprintf(needle, sizeof(needle), "\"%s\"", key);
  const char* last = nullptr;
  for (const char* s = body; (s = strstr(s, needle)); s += strlen(needle)) last = s;
  if (!last) return false;
  const char* p = last + strlen(needle);
  while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t') p++;
  if (*p != ':') return false;
  p++;
  while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t') p++;
  // Boolean / bareword (awake:true) — not used for string fields here.
  if (*p != '"') return false;
  p++;
  size_t i = 0;
  while (*p && i + 1 < outLen) {
    if (*p == '\\' && p[1]) {
      char c = p[1];
      if (c == '"' || c == '\\' || c == '/') {
        out[i++] = c;
      } else if (c == 'n' || c == 't' || c == 'r') {
        out[i++] = ' ';
      } else {
        out[i++] = c;
      }
      p += 2;
      continue;
    }
    if (*p == '"') break;
    out[i++] = *p++;
  }
  while (i > 0 && out[i - 1] == ' ') i--;
  out[i] = 0;
  return true;  // empty string is still a successful pull
}

// Pull generateContent candidates[].content.parts[].text (unescaped).
bool pullGeminiText(const char* body, char* out, size_t outLen) {
  out[0] = 0;
  if (!body) return false;
  const char* last = nullptr;
  for (const char* s = body; (s = strstr(s, "\"text\"")); s += 6) {
    const char* p = s + 6;
    while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t') p++;
    if (*p == ':') last = s;
  }
  if (!last) return false;
  return pullLastKey(last, "text", out, outLen);
}

bool schemaJunk(const char* s) {
  if (!s || !s[0]) return true;
  return sameText(s, "heard") || sameText(s, "reply") || sameText(s, "emotion") ||
         sameText(s, "action") || sameText(s, "awake") || sameText(s, "transcript") ||
         sameText(s, "idle") || sameText(s, "none") || sameText(s, "true") ||
         sameText(s, "false") || sameText(s, "think, sleep") || sameText(s, "under 12 words");
}

void cleanSpeech(char* s) {
  size_t j = 0;
  bool sp = false;
  for (size_t i = 0; s[i]; i++) {
    unsigned char c = (unsigned char)s[i];
    if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
    bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == ' ' ||
              c == ',' || c == '.' || c == '?';
    if (!ok) {
      if (c == '!' || c == ';' || c == ':') c = '.';
      else if (c == '\'' || c == '-') c = ' ';
      else continue;
    }
    if (c == ' ') {
      if (sp || j == 0) continue;
      sp = true;
    } else {
      sp = false;
    }
    s[j++] = (char)c;
    if (j >= 150) break;
  }
  while (j > 0 && (s[j - 1] == ' ' || s[j - 1] == '.')) j--;
  s[j] = 0;
}

EyeEmotion emoFrom(const char* s) {
  if (!s || !s[0]) return EMOTION_IDLE;
  if (strstr(s, "happy") || strstr(s, "joy")) return EMOTION_HAPPY;
  if (strstr(s, "ang") || strstr(s, "mad")) return EMOTION_ANGRY;
  if (strstr(s, "think") || strstr(s, "wonder")) return EMOTION_IDLE;
  if (strstr(s, "sleep") || strstr(s, "tired") || strstr(s, "night")) return EMOTION_SLEEP;
  if (strstr(s, "scare") || strstr(s, "fear")) return EMOTION_SCARED_CLIFF;
  return EMOTION_IDLE;
}

struct UrlParts {
  bool https;
  char host[80];
  uint16_t port;
  char path[96];
};

bool parseUrl(const char* in, UrlParts* u) {
  memset(u, 0, sizeof(*u));
  u->https = true;
  u->port = 443;
  if (!in || !in[0]) return false;
  const char* p = in;
  if (strncmp(p, "https://", 8) == 0) {
    p += 8;
  } else if (strncmp(p, "http://", 7) == 0) {
    p += 7;
    u->https = false;
    u->port = 80;
  }
  const char* slash = strchr(p, '/');
  const char* colon = strchr(p, ':');
  const char* hostEnd = slash ? slash : p + strlen(p);
  if (colon && colon < hostEnd) {
    size_t n = (size_t)(colon - p);
    if (n >= sizeof(u->host)) n = sizeof(u->host) - 1;
    memcpy(u->host, p, n);
    u->host[n] = 0;
    u->port = (uint16_t)atoi(colon + 1);
  } else {
    size_t n = (size_t)(hostEnd - p);
    if (n >= sizeof(u->host)) n = sizeof(u->host) - 1;
    memcpy(u->host, p, n);
    u->host[n] = 0;
  }
  if (slash && slash[1]) {
    strlcpy(u->path, slash, sizeof(u->path));
    size_t n = strlen(u->path);
    while (n > 1 && u->path[n - 1] == '/') u->path[--n] = 0;
  }
  return u->host[0] != 0;
}

void prepareHttpRoute(const UrlParts& url) {
  // Phone on PenBot SoftAP: send sockets out the AP netif, not STA.
  if (strncmp(url.host, "192.168.4.", 10) == 0) {
    WiFi.AP.setDefault();
    return;
  }
  prepareCloudRoute();
}

const char b64tab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

void wavHeader(uint8_t h[44], uint32_t pcmBytes) {
  memset(h, 0, 44);
  memcpy(h, "RIFF", 4);
  uint32_t riff = 36 + pcmBytes;
  memcpy(h + 4, &riff, 4);
  memcpy(h + 8, "WAVEfmt ", 8);
  uint32_t fmtLen = 16;
  memcpy(h + 16, &fmtLen, 4);
  uint16_t audio = 1, ch = 1, bits = 16, align = 2;
  uint32_t rate = 16000, bps = 32000;
  memcpy(h + 20, &audio, 2);
  memcpy(h + 22, &ch, 2);
  memcpy(h + 24, &rate, 4);
  memcpy(h + 28, &bps, 4);
  memcpy(h + 32, &align, 2);
  memcpy(h + 34, &bits, 2);
  memcpy(h + 36, "data", 4);
  memcpy(h + 40, &pcmBytes, 4);
}

uint8_t wavByte(const uint8_t* hdr, const int16_t* pcm, size_t samples, size_t index) {
  if (index < 44) return hdr[index];
  size_t off = index - 44;
  size_t si = off >> 1;
  if (si >= samples) return 0;
  int16_t s = pcm[si];
  return (off & 1) ? (uint8_t)((uint16_t)s >> 8) : (uint8_t)((uint16_t)s & 0xff);
}

struct B64Ctx {
  const int16_t* pcm;
  size_t samples;
  uint8_t hdr[44];
  char prefix[1800];
  char suffix[280];
};

void writeGeminiBody(Client& client, void* v) {
  B64Ctx* ctx = (B64Ctx*)v;
  client.print(ctx->prefix);
  const size_t wavLen = 44 + ctx->samples * 2;
  const size_t b64Total = ((wavLen + 2) / 3) * 4;
  uint8_t tri[3];
  int fill = 0;
  char chunk[512];
  size_t chunkN = 0;
  size_t emitted = 0;
  auto flushChunk = [&]() {
    if (!chunkN) return;
    size_t off = 0;
    while (off < chunkN) {
      size_t n = client.write((const uint8_t*)chunk + off, chunkN - off);
      if (n == 0) {
        vTaskDelay(pdMS_TO_TICKS(2));
        continue;
      }
      off += n;
    }
    emitted += chunkN;
    chunkN = 0;
    if ((emitted & 8191) == 0 || emitted >= b64Total) {
      Serial.printf("[AI] upload %u/%u\n", (unsigned)emitted, (unsigned)b64Total);
    }
  };
  for (size_t i = 0; i < wavLen; i++) {
    tri[fill++] = wavByte(ctx->hdr, ctx->pcm, ctx->samples, i);
    if (fill == 3) {
      chunk[chunkN++] = b64tab[(tri[0] >> 2) & 63];
      chunk[chunkN++] = b64tab[((tri[0] & 3) << 4) | (tri[1] >> 4)];
      chunk[chunkN++] = b64tab[((tri[1] & 15) << 2) | (tri[2] >> 6)];
      chunk[chunkN++] = b64tab[tri[2] & 63];
      fill = 0;
      if (chunkN + 4 > sizeof(chunk)) flushChunk();
    }
  }
  if (fill) {
    uint8_t a = tri[0], b = (fill > 1) ? tri[1] : 0;
    chunk[chunkN++] = b64tab[(a >> 2) & 63];
    chunk[chunkN++] = b64tab[((a & 3) << 4) | (b >> 4)];
    chunk[chunkN++] = (fill == 2) ? b64tab[((b & 15) << 2)] : '=';
    chunk[chunkN++] = '=';
  }
  flushChunk();
  client.print(ctx->suffix);
}

static uint32_t httpReadBudgetMs = 12000;
// Bytes actually stored in the response buffer. Binary bodies (cloud TTS WAV)
// contain NULs, so callers cannot use strlen() on them.
static size_t httpLastBodyLen = 0;

static void captureQuotaHeader(const char* line) {
  if (!line) return;
  const char* colon = strchr(line, ':');
  if (!colon) return;
  const char* value = colon + 1;
  while (*value == ' ' || *value == '\t') ++value;
  const uint32_t parsed = (uint32_t)strtoul(value, nullptr, 10);
  if (strncmp(line, "x-ratelimit-limit-requests:", 27) == 0) {
    lastQuotaHeaders.limit = parsed;
    lastQuotaHeaders.hasLimit = true;
    strlcpy(lastQuotaHeaders.unit, "requests", sizeof(lastQuotaHeaders.unit));
  } else if (strncmp(line, "x-ratelimit-remaining-requests:", 31) == 0) {
    lastQuotaHeaders.remaining = parsed;
    lastQuotaHeaders.hasRemaining = true;
    strlcpy(lastQuotaHeaders.unit, "requests", sizeof(lastQuotaHeaders.unit));
  } else if (strncmp(line, "x-ratelimit-limit-tokens:", 25) == 0) {
    lastQuotaHeaders.limit = parsed;
    lastQuotaHeaders.hasLimit = true;
    strlcpy(lastQuotaHeaders.unit, "tokens", sizeof(lastQuotaHeaders.unit));
  } else if (strncmp(line, "x-ratelimit-remaining-tokens:", 29) == 0) {
    lastQuotaHeaders.remaining = parsed;
    lastQuotaHeaders.hasRemaining = true;
    strlcpy(lastQuotaHeaders.unit, "tokens", sizeof(lastQuotaHeaders.unit));
  } else if (strncmp(line, "x-ratelimit-limit:", 19) == 0) {
    lastQuotaHeaders.limit = parsed;
    lastQuotaHeaders.hasLimit = true;
    strlcpy(lastQuotaHeaders.unit, "quota", sizeof(lastQuotaHeaders.unit));
  } else if (strncmp(line, "x-ratelimit-remaining:", 22) == 0) {
    lastQuotaHeaders.remaining = parsed;
    lastQuotaHeaders.hasRemaining = true;
    strlcpy(lastQuotaHeaders.unit, "quota", sizeof(lastQuotaHeaders.unit));
  }
}

int readHttp(Client& client, char* resp, size_t respMax) {
  memset(&lastQuotaHeaders, 0, sizeof(lastQuotaHeaders));
  uint32_t deadline = millis() + httpReadBudgetMs;
  auto waitByte = [&]() -> int {
    while (!client.available()) {
      if ((int32_t)(millis() - deadline) > 0) return -1;
      if (!client.connected()) return -1;
      vTaskDelay(pdMS_TO_TICKS(2));
    }
    return client.read();
  };
  char line[80];
  size_t ln = 0;
  for (;;) {
    int c = waitByte();
    if (c < 0) return -1;
    if (c == '\n') break;
    if (c != '\r' && ln + 1 < sizeof(line)) line[ln++] = (char)c;
  }
  line[ln] = 0;
  int status = 0;
  const char* sp = strchr(line, ' ');
  if (sp) status = atoi(sp + 1);

  bool chunked = false;
  int contentLength = -1;
  for (;;) {
    ln = 0;
    for (;;) {
      int c = waitByte();
      if (c < 0) return status;
      if (c == '\n') break;
      if (c != '\r' && ln + 1 < sizeof(line)) line[ln++] = (char)tolower((unsigned char)c);
    }
    line[ln] = 0;
    if (ln == 0) break;
    captureQuotaHeader(line);
    if (strncmp(line, "transfer-encoding:", 18) == 0 && strstr(line, "chunked")) chunked = true;
    if (strncmp(line, "content-length:", 15) == 0) contentLength = atoi(line + 15);
  }

  lastQuotaHeaders.known = lastQuotaHeaders.hasLimit && lastQuotaHeaders.hasRemaining &&
                           lastQuotaHeaders.limit > 0 &&
                           lastQuotaHeaders.remaining <= lastQuotaHeaders.limit;
  size_t got = 0;
  httpLastBodyLen = 0;
  auto push = [&](char c) {
    if (got + 1 < respMax) resp[got++] = c;
  };
  if (chunked) {
    for (;;) {
      ln = 0;
      for (;;) {
        int c = waitByte();
        if (c < 0) {
          resp[got] = 0;
          httpLastBodyLen = got;
          return status;
        }
        if (c == '\n') break;
        if (c != '\r' && ln + 1 < sizeof(line)) line[ln++] = (char)c;
      }
      line[ln] = 0;
      int sz = (int)strtol(line, nullptr, 16);
      if (sz <= 0) break;
      for (int i = 0; i < sz; i++) {
        int c = waitByte();
        if (c < 0) {
          resp[got] = 0;
          httpLastBodyLen = got;
          return status;
        }
        push((char)c);
      }
      waitByte();
      waitByte();
    }
  } else {
    int limit = contentLength >= 0 ? contentLength : (int)respMax - 1;
    for (int i = 0; i < limit; i++) {
      if (!client.available()) {
        if (!client.connected() || (int32_t)(millis() - deadline) > 0) break;
        vTaskDelay(pdMS_TO_TICKS(2));
        if (!client.available()) continue;
      }
      int c = client.read();
      if (c < 0) break;
      push((char)c);
      if (got + 1 >= respMax) break;
    }
  }
  resp[got] = 0;
  httpLastBodyLen = got;
  return status;
}

int httpExchange(const UrlParts& url, const char* method, const char* path,
                 const char* contentType, const char* extraHeaders, size_t bodyLen,
                 void (*writeBody)(Client&, void*), void* ctx, char* resp, size_t respMax,
                 const char* acceptType = "application/json") {
  prepareHttpRoute(url);
  bool numericHost = url.host[0] != 0;
  for (const char* p = url.host; *p; ++p) {
    if (*p != '.' && (*p < '0' || *p > '9')) numericHost = false;
  }
  if (!numericHost) {
    IPAddress resolved;
    int dnsOk = WiFi.hostByName(url.host, resolved);
    bool captive = dnsOk && resolved[0] == 192 && resolved[1] == 168 && resolved[2] == 4;
    Serial.printf("[AI] DNS %s -> %s\n", url.host, dnsOk ? resolved.toString().c_str() : "fail");
    if (!dnsOk || captive) {
      prepareCloudRoute();
      dnsOk = WiFi.hostByName(url.host, resolved);
      captive = dnsOk && resolved[0] == 192 && resolved[1] == 168 && resolved[2] == 4;
      Serial.printf("[AI] DNS retry %s -> %s\n", url.host,
                    dnsOk ? resolved.toString().c_str() : "fail");
      if (!dnsOk || captive) return -1;
    }
  }
  WiFiClient plain;
  WiFiClientSecure secure;
  Client* client = nullptr;
  // Honour the caller's read budget for connect too — a stuck 15–45 s TLS
  // handshake is what turned one web chat into a ~2 minute silent stall.
  uint32_t sockSec = httpReadBudgetMs / 1000u;
  if (sockSec < 3) sockSec = 3;
  if (sockSec > 20) sockSec = 20;
  int connectMs = (int)httpReadBudgetMs;
  if (connectMs < 2500) connectMs = 2500;
  if (connectMs > 8000) connectMs = 8000;
  if (url.https) {
    secure.setInsecure();
    secure.setTimeout(sockSec);
    if (!secure.connect(url.host, url.port, connectMs)) {
      Serial.printf("[AI] TLS connect failed %s:%u (budget %ums)\n", url.host, url.port,
                    (unsigned)httpReadBudgetMs);
      return -1;
    }
    client = &secure;
  } else {
    if (hostLooksLan(url.host) && connectMs > 2000) connectMs = 2000;
    plain.setTimeout(sockSec);
    if (!plain.connect(url.host, url.port, connectMs)) {
      Serial.printf("[AI] Connect failed %s:%u\n", url.host, url.port);
      return -1;
    }
    client = &plain;
  }
  client->print(method);
  client->print(' ');
  client->print(path);
  client->print(" HTTP/1.1\r\nHost: ");
  client->print(url.host);
  if (!((url.https && url.port == 443) || (!url.https && url.port == 80))) {
    client->print(':');
    client->print(url.port);
  }
  client->print("\r\nContent-Type: ");
  client->print(contentType);
  client->print("\r\nContent-Length: ");
  client->print((unsigned)bodyLen);
  client->print("\r\nConnection: close\r\nAccept: ");
  client->print(acceptType && acceptType[0] ? acceptType : "application/json");
  client->print("\r\n");
  client->print("Accept-Encoding: identity\r\n");  // ESP cannot gunzip — avoid opaque bodies
  if (extraHeaders && extraHeaders[0]) client->print(extraHeaders);
  client->print("\r\n");
  if (writeBody) writeBody(*client, ctx);
  int status = readHttp(*client, resp, respMax);
  client->stop();
  return status;
}

void speakJob(const SayJob& job) {
  if (!job.text[0]) return;
  Serial.printf("[AI] Say: %s\n", job.text);
  const EyeEmotion speakEmo =
      (job.emotion != 255 && job.emotion <= EMOTION_DIZZY_PICKUP)
          ? (EyeEmotion)job.emotion
          : EMOTION_HAPPY;
  penbotSetEmotion(speakEmo);
  aiSetPhase("speak", nullptr, job.text);
  talkSayReply(job.text);
  if (job.emotion != 255 && job.emotion <= EMOTION_DIZZY_PICKUP &&
      job.emotion != EMOTION_THINKING) {
    penbotSetEmotion((EyeEmotion)job.emotion);
    if (job.emotion == EMOTION_HAPPY || job.emotion == EMOTION_ANGRY) {
      penbotNeckReact();
    }
  } else {
    penbotSetEmotion(EMOTION_IDLE);
  }
  aiSetPhase("listen", nullptr, job.text);
}

bool sttGeminiHeardOnly(const int16_t* pcm, size_t samples, char* heardOut, size_t heardLen);
bool sttPublicWhisper(const int16_t* pcm, size_t samples, char* heardOut, size_t heardLen);

int azureFoundryChat(const UrlParts& url, const AiSettings& cfg, const char* system,
                     const char* user, char* response, size_t responseLen) {
  char systemEsc[1400], userEsc[320], modelEsc[64], path[192], auth[220];
  jsonEscape(system, systemEsc, sizeof(systemEsc));
  jsonEscape(user, userEsc, sizeof(userEsc));
  jsonEscape(cfg.model, modelEsc, sizeof(modelEsc));
  static char body[2400];
  int bodyLen = snprintf(body, sizeof(body),
                         "{\"model\":\"%s\",\"temperature\":0.4,\"max_tokens\":120,"
                         "\"messages\":[{\"role\":\"system\",\"content\":\"%s\"},"
                         "{\"role\":\"user\",\"content\":\"%s\"}]}",
                         modelEsc, systemEsc, userEsc);
  if (bodyLen < 0 || (size_t)bodyLen >= sizeof(body)) return -1;
  const char* root = url.path[0] ? url.path : "";
  snprintf(path, sizeof(path), "%s/openai/v1/chat/completions", root);
  snprintf(auth, sizeof(auth), "api-key: %s\r\n", cfg.apiKey);
  struct MemCtx {
    const char* data;
    size_t len;
  } mem{body, (size_t)bodyLen};
  auto writeMem = [](Client& client, void* context) {
    MemCtx* payload = (MemCtx*)context;
    client.write((const uint8_t*)payload->data, payload->len);
  };
  return httpExchange(url, "POST", path, "application/json", auth, mem.len, writeMem, &mem,
                      response, responseLen);
}

int copilotRelayChat(const UrlParts& url, const AiSettings& cfg, const char* system,
                     const char* user, char* response, size_t responseLen) {
  char systemEsc[1400], userEsc[320], modelEsc[64], path[144], auth[220];
  jsonEscape(system, systemEsc, sizeof(systemEsc));
  jsonEscape(user, userEsc, sizeof(userEsc));
  jsonEscape(cfg.model, modelEsc, sizeof(modelEsc));
  static char body[2400];
  int bodyLen = snprintf(body, sizeof(body),
                         "{\"model\":\"%s\",\"temperature\":0.4,\"max_tokens\":120,"
                         "\"messages\":[{\"role\":\"system\",\"content\":\"%s\"},"
                         "{\"role\":\"user\",\"content\":\"%s\"}]}",
                         modelEsc, systemEsc, userEsc);
  if (bodyLen < 0 || (size_t)bodyLen >= sizeof(body)) return -1;
  const char* root = url.path[0] ? url.path : "";
  snprintf(path, sizeof(path), "%s/chat/completions", root);
  snprintf(auth, sizeof(auth), "Authorization: Bearer %s\r\n", cfg.apiKey);
  struct MemCtx {
    const char* data;
    size_t len;
  } mem{body, (size_t)bodyLen};
  auto writeMem = [](Client& client, void* context) {
    MemCtx* payload = (MemCtx*)context;
    client.write((const uint8_t*)payload->data, payload->len);
  };
  return httpExchange(url, "POST", path, "application/json", auth, mem.len, writeMem, &mem,
                      response, responseLen);
}

EyeEmotion answerCloud(const int16_t* pcm, size_t samples, char* spoken, size_t spokenLen) {
  spoken[0] = 0;
  action_[0] = 0;
  heard_[0] = 0;
  awakeFlag_ = false;
  AiSettings cfg;
  char bot[32];
  lockAi();
  cfg = globalAiSettings;
  if (sameText(cfg.provider, "gemini")) pinGemini(&cfg);
  strlcpy(bot, globalBotName[0] ? globalBotName : PENBOT_WAKE_NAME, sizeof(bot));
  unlockAi();

  if (!houseWifiUp()) {
    Serial.printf("[AI] No house Wi-Fi (status %d). Saved network is required for Gemini.\n",
                  (int)WiFi.status());
    strlcpy(spoken, "no wifi", spokenLen);
    return EMOTION_IDLE;
  }
  prepareCloudRoute();
  bool geminiCall = false;
  uint16_t triedProviders = 0;
retry_ai:
  geminiCall = sameText(cfg.provider, "gemini");
  {
    const int idx = providerIndex(cfg.provider);
    if (idx >= 0) triedProviders |= (uint16_t)(1U << idx);
  }
  if (geminiCall && cfg.apiKey[0] == 0) {
    if (nextSavedProvider(&cfg, &triedProviders)) goto retry_ai;
    aiSetPhase("error", nullptr, "AI provider is not configured");
    strlcpy(spoken, "AI provider is not configured", spokenLen);
    return EMOTION_IDLE;
  }
  if (!geminiCall && cfg.apiKey[0] == 0 && !sameText(cfg.provider, "ollama") &&
      !sameText(cfg.provider, kQwenProvider)) {
    if (nextSavedProvider(&cfg, &triedProviders)) goto retry_ai;
    aiSetPhase("error", nullptr, "AI provider is not configured");
    strlcpy(spoken, "AI provider is not configured", spokenLen);
    return EMOTION_IDLE;
  }
  if (cfg.apiKey[0] == 0 && sameText(cfg.provider, kQwenProvider)) {
    if (nextSavedProvider(&cfg, &triedProviders)) goto retry_ai;
    aiSetPhase("error", nullptr, "AI provider is not configured");
    strlcpy(spoken, "AI provider is not configured", spokenLen);
    return EMOTION_IDLE;
  }

  UrlParts url;
  if (!parseUrl(cfg.baseUrl, &url)) {
    if (nextSavedProvider(&cfg, &triedProviders)) goto retry_ai;
    aiSetPhase("error", nullptr, "AI provider URL is invalid");
    strlcpy(spoken, "AI provider URL is invalid", spokenLen);
    return EMOTION_IDLE;
  }

  char promptEsc[1400];
  char persona[300];
  if (!cfg.prompt[0]) {
    strlcpy(persona,
            "You are Chuwi, a playful penbot desktop companion. "
            "Witty, curious, kind. Short replies, tiny jokes or trivia ok. "
            "Never rename yourself.",
            sizeof(persona));
  } else {
    strlcpy(persona, cfg.prompt, sizeof(persona));
  }
  // AI chat only. Time/drive are handled locally on-device from heard — do not invent them.
  // Mention the wake name once only; repeating it made Gemini invent it in heard.
  char modeLine[520];
  if (inConvo) {
    snprintf(modeLine, sizeof(modeLine),
             "Chat open: fill heard with real speech only. "
             "If user is chatting (not only a device command): short reply max 10 words. "
             "Silence/noise: reply \"\", heard \"\".");
  } else {
    snprintf(modeLine, sizeof(modeLine),
             "Idle. Transcribe real speech into heard. "
             "Never invent wake name \"%s\". "
             "If \"%s\" clearly said and user is chatting: short reply max 10 words. "
             "Else reply \"\".",
             bot, bot);
  }
  char merged[1400];
  snprintf(merged, sizeof(merged),
           "Desktop robot chat. %s %s "
           "Chat:\n%s"
           "JSON only: {\"heard\":\"words\",\"reply\":\"\",\"emotion\":\"idle\",\"awake\":false}. "
           "Do not control motors or clock — robot does that locally. "
           "Prefer emotion idle.",
           persona, modeLine, history_[0] ? history_ : "(none)\n");
  jsonEscape(merged, promptEsc, sizeof(promptEsc));

  static char* resp = nullptr;
  if (!resp) {
    resp = (char*)ps_malloc(14000);
    if (!resp) resp = (char*)malloc(14000);
  }
  if (!resp) {
    strlcpy(spoken, "sorry", spokenLen);
    return EMOTION_IDLE;
  }
  resp[0] = 0;

  aiSetPhase("think", nullptr, nullptr);
  // Thinking face while waiting on the cloud / preparing a reply.
  penbotSetEmotion(EMOTION_THINKING);
  Serial.printf("[AI] %s model %s  audio %.1fs  heap %u\n", cfg.provider, cfg.model,
                (float)samples / 16000.0f, (unsigned)ESP.getFreeHeap());

  int status = -1;
  if (sameText(cfg.provider, "anthropic")) {
    if (nextSavedProvider(&cfg, &triedProviders)) goto retry_ai;
    aiSetPhase("error", nullptr, "AI provider has no supported microphone API");
    strlcpy(spoken, "AI provider is unavailable", spokenLen);
    return EMOTION_IDLE;
  }

  if (sameText(cfg.provider, "gemini")) {
    char tryModels[5][48];
    const size_t nTry = providerModelCandidates(cfg, tryModels, 5);
    char keyHeader[220];
    snprintf(keyHeader, sizeof(keyHeader), "x-goog-api-key: %s\r\n", cfg.apiKey);
    B64Ctx ctx;
    ctx.pcm = pcm;
    ctx.samples = samples;
    wavHeader(ctx.hdr, (uint32_t)(samples * 2));
    // generateContent multimodal (audio) — interactions hangs on ESP32 TLS upload.
    // Slightly warmer temp so mic STT fills heard instead of empty refusals.
    snprintf(ctx.suffix, sizeof(ctx.suffix),
             "\"}}]}],\"generationConfig\":{\"temperature\":0.4,\"maxOutputTokens\":160,"
             "\"responseMimeType\":\"application/json\"}}");
    size_t wavLen = 44 + samples * 2;
    size_t b64Len = ((wavLen + 2) / 3) * 4;
    for (size_t mi = 0; mi < nTry; mi++) {
      strlcpy(cfg.model, tryModels[mi], sizeof(cfg.model));
      // camelCase inlineData is what generateContent documents; snake_case is often dropped.
      snprintf(ctx.prefix, sizeof(ctx.prefix),
               "{\"contents\":[{\"role\":\"user\",\"parts\":[{\"text\":\"%s\"},"
               "{\"inlineData\":{\"mimeType\":\"audio/wav\",\"data\":\"",
               promptEsc);
      char path[160];
      snprintf(path, sizeof(path), "/v1beta/models/%s:generateContent", cfg.model);
      size_t bodyLen = strlen(ctx.prefix) + b64Len + strlen(ctx.suffix);
      Serial.printf("[AI] Asking %s via generateContent (%u B audio)\n", cfg.model,
                    (unsigned)wavLen);
      status = httpExchange(url, "POST", path, "application/json", keyHeader, bodyLen,
                            writeGeminiBody, &ctx, resp, 14000);
      recordAiUsage(cfg.provider, cfg.model, resp);
      Serial.printf("[AI] %s HTTP %d\n", cfg.model, status);
      const bool appError = providerResponseError(resp);
      if (status >= 200 && status < 300 && !appError) break;
      if (!modelUnavailableOrLimited(status, resp)) break;
      if (mi + 1 < nTry) Serial.printf("[AI] Model unavailable/limited, trying %s\n", tryModels[mi + 1]);
    }
  } else if (sameText(cfg.provider, "azurefoundry") ||
             sameText(cfg.provider, "copilotrelay")) {
    char transcript[200];
    if (!sttPublicWhisper(pcm, samples, transcript, sizeof(transcript))) {
      if (nextSavedProvider(&cfg, &triedProviders)) goto retry_ai;
      aiSetPhase("error", nullptr, "Speech transcription is unavailable");
      strlcpy(spoken, "Speech transcription is unavailable", spokenLen);
      return EMOTION_IDLE;
    }
    aiSetPhase("think", transcript, nullptr);
    char userLine[220];
    snprintf(userLine, sizeof(userLine), "The person said: %s", transcript);
    const uint32_t previousBudget = httpReadBudgetMs;
    if (sameText(cfg.provider, "copilotrelay")) httpReadBudgetMs = 20000;
    status = sameText(cfg.provider, "azurefoundry")
                 ? azureFoundryChat(url, cfg, merged, userLine, resp, 14000)
                 : copilotRelayChat(url, cfg, merged, userLine, resp, 14000);
    httpReadBudgetMs = previousBudget;
    recordAiUsage(cfg.provider, cfg.model, resp);
  } else {
    // OpenAI-compatible: Groq / OpenAI / DeepSeek / Ollama / custom.
    char path[140];
    const char* root = url.path[0] ? url.path : "";
    snprintf(path, sizeof(path), "%s/audio/transcriptions", root);
    char auth[220];
    auth[0] = 0;
    if (cfg.apiKey[0]) snprintf(auth, sizeof(auth), "Authorization: Bearer %s\r\n", cfg.apiKey);

    const char* modelLine = "whisper-large-v3-turbo";
    if (sameText(cfg.provider, "openai")) modelLine = "whisper-1";
    else if (sameText(cfg.provider, "freellmapi")) modelLine = "auto";
    char head[512];
    char botNameHint[32];
    copyBotName(botNameHint, sizeof(botNameHint));
    int headN = 0;
    if (botNameHint[0]) {
      headN = snprintf(head, sizeof(head),
                       "--PenBotBoundary7\r\n"
                       "Content-Disposition: form-data; name=\"model\"\r\n\r\n"
                       "%s\r\n"
                       "--PenBotBoundary7\r\n"
                       "Content-Disposition: form-data; name=\"prompt\"\r\n\r\n"
                       "%s robot, also Chewy Chewey Cheewee\r\n"
                       "--PenBotBoundary7\r\n"
                       "Content-Disposition: form-data; name=\"language\"\r\n\r\n"
                       "en\r\n"
                       "--PenBotBoundary7\r\n"
                       "Content-Disposition: form-data; name=\"file\"; filename=\"mic.wav\"\r\n"
                       "Content-Type: audio/wav\r\n\r\n",
                       modelLine, botNameHint);
    } else {
      headN = snprintf(head, sizeof(head),
                       "--PenBotBoundary7\r\n"
                       "Content-Disposition: form-data; name=\"model\"\r\n\r\n"
                       "%s\r\n"
                       "--PenBotBoundary7\r\n"
                       "Content-Disposition: form-data; name=\"language\"\r\n\r\n"
                       "en\r\n"
                       "--PenBotBoundary7\r\n"
                       "Content-Disposition: form-data; name=\"file\"; filename=\"mic.wav\"\r\n"
                       "Content-Type: audio/wav\r\n\r\n",
                       modelLine);
    }
    const char* tail = "\r\n--PenBotBoundary7--\r\n";
    size_t wavLen = 44 + samples * 2;
    struct WavCtx {
      const int16_t* pcm;
      size_t samples;
      uint8_t hdr[44];
      const char* head;
      const char* tail;
    } wctx{pcm, samples, {}, head, tail};
    wavHeader(wctx.hdr, (uint32_t)(samples * 2));
    auto writeWav = [](Client& client, void* v) {
      WavCtx* c = (WavCtx*)v;
      client.print(c->head);
      uint8_t chunk[512];
      size_t left = 44 + c->samples * 2;
      size_t idx = 0;
      while (left) {
        size_t n = left > sizeof(chunk) ? sizeof(chunk) : left;
        for (size_t i = 0; i < n; i++) chunk[i] = wavByte(c->hdr, c->pcm, c->samples, idx++);
        client.write(chunk, n);
        left -= n;
        vTaskDelay(1);
      }
      client.print(c->tail);
    };
    size_t bodyLen = (size_t)headN + wavLen + strlen(tail);
    status = httpExchange(url, "POST", path, "multipart/form-data; boundary=PenBotBoundary7", auth,
                          bodyLen, writeWav, &wctx, resp, 14000);
    Serial.printf("[AI] STT HTTP %d\n", status);
    if (status < 200 || status >= 300 || providerResponseError(resp)) {
      if (nextSavedProvider(&cfg, &triedProviders)) {
        Serial.println("[AI] Speech provider failed; trying next saved provider");
        goto retry_ai;
      }
      aiSetPhase("error", nullptr, "AI providers failed");
      strlcpy(spoken, "AI providers failed", spokenLen);
      return EMOTION_IDLE;
    }
    char transcript[200];
    if (!pullLastKey(resp, "text", transcript, sizeof(transcript))) {
      strlcpy(spoken, "what", spokenLen);
      return EMOTION_IDLE;
    }
    cleanSpeech(transcript);
    if (!transcript[0]) {
      strlcpy(spoken, "what", spokenLen);
      return EMOTION_IDLE;
    }
    aiSetPhase("think", transcript, nullptr);
    char sysEsc[1400], userEsc[260], modelEsc[64];
    jsonEscape(merged, sysEsc, sizeof(sysEsc));
    char userLine[220];
    snprintf(userLine, sizeof(userLine), "The person said: %s", transcript);
    jsonEscape(userLine, userEsc, sizeof(userEsc));
    static char chat[2800];
    struct MemCtx {
      const char* data;
      size_t len;
    } mem{chat, 0};
    auto writeMem = [](Client& client, void* v) {
      MemCtx* m = (MemCtx*)v;
      client.write((const uint8_t*)m->data, m->len);
    };
    snprintf(path, sizeof(path), "%s/chat/completions", root);
    char tryModels[5][48];
    const size_t modelCount = providerModelCandidates(cfg, tryModels, 5);
    for (size_t mi = 0; mi < modelCount; ++mi) {
      strlcpy(cfg.model, tryModels[mi], sizeof(cfg.model));
      jsonEscape(cfg.model, modelEsc, sizeof(modelEsc));
      int chatN = snprintf(chat, sizeof(chat),
                           "{\"model\":\"%s\",\"temperature\":0.4,\"max_tokens\":120,"
                           "\"messages\":[{\"role\":\"system\",\"content\":\"%s\"},"
                           "{\"role\":\"user\",\"content\":\"%s\"}]}",
                           modelEsc, sysEsc, userEsc);
      if (chatN < 0) chatN = 0;
      mem.len = (size_t)chatN;
      status = httpExchange(url, "POST", path, "application/json", auth, mem.len, writeMem, &mem,
                            resp, 14000);
      recordAiUsage(cfg.provider, cfg.model, resp);
      if (status >= 200 && status < 300 && !providerResponseError(resp)) break;
      if (!modelUnavailableOrLimited(status, resp)) break;
    }
  }

  Serial.printf("[AI] HTTP %d\n", status);
  if (status < 200 || status >= 300 || providerResponseError(resp)) {
    if (nextSavedProvider(&cfg, &triedProviders)) {
      Serial.printf("[AI] Provider %s failed (%d); trying next saved provider\n", cfg.provider,
                    status);
      goto retry_ai;
    }
    aiSetPhase("error", nullptr, "AI providers failed");
    strlcpy(spoken, "AI providers failed", spokenLen);
    return EMOTION_IDLE;
  }

  char reply[180], emotion[24], heard[120];
  reply[0] = emotion[0] = heard[0] = 0;
  action_[0] = 0;
  char outText[500];
  outText[0] = 0;
  // Interactions: output_text. generateContent: parts[].text
  pullLastKey(resp, "output_text", outText, sizeof(outText));
  if (!outText[0]) pullGeminiText(resp, outText, sizeof(outText));
  const char* src = outText[0] ? outText : resp;
  const bool hasReply = pullLastKey(src, "reply", reply, sizeof(reply));
  pullLastKey(src, "emotion", emotion, sizeof(emotion));
  const bool hasHeard = pullLastKey(src, "heard", heard, sizeof(heard));
  pullLastKey(src, "action", action_, sizeof(action_));
  awakeFlag_ = pullAwakeFlag(src);
  // If the model returned plain text (not our JSON), use it as reply only inside a chat.
  if (!reply[0] && outText[0] && !strstr(outText, "\"reply\"") && !schemaJunk(outText)) {
    strlcpy(reply, outText, sizeof(reply));
  }
  cleanSpeech(reply);
  cleanSpeech(heard);
  if (schemaJunk(reply)) reply[0] = 0;
  if (schemaJunk(heard)) heard[0] = 0;
  if (!hasReply && !hasHeard && !outText[0]) {
    if (nextSavedProvider(&cfg, &triedProviders)) goto retry_ai;
    aiSetPhase("error", nullptr, "AI providers returned invalid responses");
    strlcpy(spoken, "AI providers returned invalid responses", spokenLen);
    return EMOTION_IDLE;
  }
  // Never invent filler replies — empty output means try another provider upstream.
  strlcpy(spoken, reply, spokenLen);
  if (heard[0]) aiSetPhase("think", heard, nullptr);
  Serial.printf("[AI] heard=\"%s\" reply=\"%s\" awake=%d\n", heard, reply, awakeFlag_ ? 1 : 0);
  if (!heard[0] && !reply[0]) {
    Serial.printf("[AI] Raw: %.300s\n", resp);
  }
  return emoFrom(emotion);
}

bool hasWord(const char* text, const char* word) {
  if (!text || !word || !word[0]) return false;
  size_t n = strlen(word);
  const char* p = text;
  while ((p = strstr(p, word)) != nullptr) {
    bool leftOk = (p == text) || !isalpha((unsigned char)p[-1]);
    bool rightOk = !isalpha((unsigned char)p[n]);
    if (leftOk && rightOk) return true;
    p += n;
  }
  return false;
}

// True if `stem` appears as a word start (allows short suffixes: s/ed/ing/ward/wards).
bool hasStem(const char* text, const char* stem) {
  if (!text || !stem || !stem[0]) return false;
  const size_t n = strlen(stem);
  for (const char* p = text; (p = strstr(p, stem)) != nullptr; p += n) {
    const bool leftOk = (p == text) || !isalpha((unsigned char)p[-1]);
    if (!leftOk) continue;
    size_t i = n;
    while (i < n + 5 && isalpha((unsigned char)p[i])) i++;
    if (isalpha((unsigned char)p[i])) continue;  // longer glued word
    return true;  // exact stem or stem+short suffix (forward/forwards/spinning)
  }
  return false;
}

bool hitPhrase(const char* text, const char* phrase) {
  return text && phrase && phrase[0] && strstr(text, phrase) != nullptr;
}

void lowerCopy(const char* in, char* out, size_t outLen) {
  if (!out || outLen == 0) return;
  size_t j = 0;
  if (in) {
    for (; in[j] && j + 1 < outLen; j++) {
      unsigned char c = (unsigned char)in[j];
      if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
      out[j] = (char)c;
    }
  }
  out[j] = 0;
}

bool isTimeAsk(const char* heard) {
  if (!heard || !heard[0]) return false;
  char buf[160];
  lowerCopy(heard, buf, sizeof(buf));
  // English + Tagalog time asks (local clock — not an AI answer).
  if (hitPhrase(buf, "what time") || hitPhrase(buf, "whats the time") ||
      hitPhrase(buf, "what's the time") || hitPhrase(buf, "what is the time") ||
      hitPhrase(buf, "whats time") || hitPhrase(buf, "tell me the time") ||
      hitPhrase(buf, "tell the time") || hitPhrase(buf, "tell me time") ||
      hitPhrase(buf, "current time") || hitPhrase(buf, "the time") ||
      hitPhrase(buf, "anong oras") || hitPhrase(buf, "ano oras") ||
      hitPhrase(buf, "anong oras na") || hitPhrase(buf, "ano ng oras") ||
      hitPhrase(buf, "oras na") || (hitPhrase(buf, "sabihin") && hitPhrase(buf, "oras"))) {
    return true;
  }
  return hasWord(buf, "time") || hasWord(buf, "clock") || hasWord(buf, "oras") ||
         hasWord(buf, "o clock") || hasStem(buf, "hour");
}

bool isWeatherAsk(const char* heard) {
  if (!heard || !heard[0]) return false;
  char buf[160];
  lowerCopy(heard, buf, sizeof(buf));
  if (hitPhrase(buf, "weather") || hitPhrase(buf, "temperature") ||
      hitPhrase(buf, "how hot") || hitPhrase(buf, "how cold") ||
      hitPhrase(buf, "is it raining") || hitPhrase(buf, "is it sunny") ||
      hitPhrase(buf, "whats the weather") || hitPhrase(buf, "what is the weather") ||
      hitPhrase(buf, "how's the weather") || hitPhrase(buf, "how is the weather") ||
      hitPhrase(buf, "panahon") || hitPhrase(buf, "init ba") || hitPhrase(buf, "umulan")) {
    return true;
  }
  return hasWord(buf, "weather") || hasWord(buf, "forecast") || hasWord(buf, "panahon") ||
         hasStem(buf, "temperatur");
}

void regionLatLon(float* lat, float* lon) {
  *lat = 14.5995f;
  *lon = 120.9842f;  // Manila default
  char reg[48];
  lockAi();
  strlcpy(reg, globalTimeConfig.region, sizeof(reg));
  unlockAi();
  for (char* p = reg; *p; ++p) *p = (char)tolower((unsigned char)*p);
  if (strstr(reg, "singapore")) {
    *lat = 1.3521f;
    *lon = 103.8198f;
  } else if (strstr(reg, "tokyo") || strstr(reg, "japan")) {
    *lat = 35.6762f;
    *lon = 139.6503f;
  } else if (strstr(reg, "beijing") || strstr(reg, "china")) {
    *lat = 39.9042f;
    *lon = 116.4074f;
  } else if (strstr(reg, "hong kong")) {
    *lat = 22.3193f;
    *lon = 114.1694f;
  } else if (strstr(reg, "kolkata") || strstr(reg, "india")) {
    *lat = 22.5726f;
    *lon = 88.3639f;
  } else if (strstr(reg, "sydney") || strstr(reg, "australia")) {
    *lat = -33.8688f;
    *lon = 151.2093f;
  } else if (strstr(reg, "london") || strstr(reg, "uk")) {
    *lat = 51.5074f;
    *lon = -0.1278f;
  } else if (strstr(reg, "berlin") || strstr(reg, "europe")) {
    *lat = 52.5200f;
    *lon = 13.4050f;
  } else if (strstr(reg, "new york") || strstr(reg, "eastern")) {
    *lat = 40.7128f;
    *lon = -74.0060f;
  } else if (strstr(reg, "chicago") || strstr(reg, "central")) {
    *lat = 41.8781f;
    *lon = -87.6298f;
  } else if (strstr(reg, "los angeles") || strstr(reg, "pacific")) {
    *lat = 34.0522f;
    *lon = -118.2437f;
  }
}

void appendSpokenInt(char* buf, size_t len, int n) {
  static const char* ones[] = {"zero", "one", "two",   "three", "four",
                               "five", "six", "seven", "eight", "nine"};
  static const char* teens[] = {"ten",     "eleven",  "twelve",    "thirteen", "fourteen",
                                "fifteen", "sixteen", "seventeen", "eighteen", "nineteen"};
  static const char* tens[] = {"", "", "twenty", "thirty", "forty", "fifty",
                               "sixty", "seventy", "eighty", "ninety"};
  if (n < 0) {
    strlcat(buf, "minus ", len);
    n = -n;
  }
  if (n > 99) n = 99;
  char piece[48] = "";
  if (n < 10) {
    snprintf(piece, sizeof(piece), "%s", ones[n]);
  } else if (n < 20) {
    snprintf(piece, sizeof(piece), "%s", teens[n - 10]);
  } else if ((n % 10) == 0) {
    snprintf(piece, sizeof(piece), "%s", tens[n / 10]);
  } else {
    snprintf(piece, sizeof(piece), "%s %s", tens[n / 10], ones[n % 10]);
  }
  strlcat(buf, piece, len);
}

const char* weatherCodeWord(int code) {
  if (code == 0) return "sunny";
  if (code <= 3) return "cloudy";
  if (code == 45 || code == 48) return "foggy";
  if (code >= 51 && code <= 67) return "rainy";
  if (code >= 71 && code <= 77) return "snowy";
  if (code >= 80 && code <= 82) return "rainy";
  if (code >= 85 && code <= 86) return "snowy";
  if (code >= 95) return "storm";
  return "clear";
}

bool pullJsonNumberAfter(const char* body, const char* key, float* out) {
  if (!body || !key || !out) return false;
  char needle[48];
  snprintf(needle, sizeof(needle), "\"%s\"", key);
  const char* p = strstr(body, needle);
  if (!p) return false;
  p += strlen(needle);
  while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == ':') p++;
  char* end = nullptr;
  float v = strtof(p, &end);
  if (end == p) return false;
  *out = v;
  return true;
}

// Local weather via Open-Meteo (no API key). Uses saved region lat/lon.
bool takeVoiceWeather(const char* heard) {
  if (!isWeatherAsk(heard)) return false;
  if (!houseWifiUp()) {
    penbotSetEmotion(EMOTION_ANGRY);
    aiSetPhase("speak", heard, "no wifi");
    talkSay("no wifi");
    penbotSetEmotion(EMOTION_IDLE);
    aiSetPhase("listen", heard, "no wifi");
    return true;
  }

  penbotSetEmotion(EMOTION_THINKING);
  aiSetPhase("think", heard, nullptr);

  float lat = 14.5995f, lon = 120.9842f;
  regionLatLon(&lat, &lon);
  char path[192];
  snprintf(path, sizeof(path),
           "/v1/forecast?latitude=%.4f&longitude=%.4f&current=temperature_2m,weather_code", lat,
           lon);

  UrlParts url{};
  strlcpy(url.host, "api.open-meteo.com", sizeof(url.host));
  url.port = 443;
  url.https = true;

  static char* resp = nullptr;
  if (!resp) {
    resp = (char*)ps_malloc(4096);
    if (!resp) resp = (char*)malloc(4096);
  }
  if (!resp) {
    talkSay("sorry");
    penbotSetEmotion(EMOTION_IDLE);
    return true;
  }
  resp[0] = 0;
  int status = httpExchange(url, "GET", path, "application/json", nullptr, 0, nullptr, nullptr,
                            resp, 4096);
  Serial.printf("[AI] Weather HTTP %d\n", status);

  float tempC = 0;
  float codeF = 0;
  const bool gotTemp = pullJsonNumberAfter(resp, "temperature_2m", &tempC);
  const bool gotCode = pullJsonNumberAfter(resp, "weather_code", &codeF);
  if (status < 200 || status >= 300 || !gotTemp) {
    Serial.printf("[AI] Weather body: %.180s\n", resp);
    penbotSetEmotion(EMOTION_ANGRY);
    aiSetPhase("speak", heard, "sorry");
    talkSay("sorry");
    penbotSetEmotion(EMOTION_IDLE);
    aiSetPhase("listen", heard, "sorry");
    return true;
  }

  int temp = (int)lroundf(tempC);
  const char* sky = weatherCodeWord(gotCode ? (int)lroundf(codeF) : 0);
  char spoken[96] = "its ";
  appendSpokenInt(spoken, sizeof(spoken), temp);
  strlcat(spoken, " degrees and ", sizeof(spoken));
  strlcat(spoken, sky, sizeof(spoken));

  Serial.printf("[AI] Weather ask → %s (%.1fC code=%d)\n", spoken, tempC,
                gotCode ? (int)codeF : -1);
  penbotSetEmotion(EMOTION_HAPPY);
  aiSetPhase("speak", heard, spoken);
  talkSayReply(spoken);
  penbotSetEmotion(EMOTION_IDLE);
  aiSetPhase("listen", heard, spoken);
  return true;
}

// Local time intent: speak the time, then hold the 12h clock on the ST7789.
bool takeVoiceTime(const char* heard) {
  if (!isTimeAsk(heard)) return false;
  char spoken[96];
  penbotFormatClockSpoken(spoken, sizeof(spoken));
  Serial.printf("[AI] Time ask → %s\n", spoken);
  // Start clock before speech so Core 1 can paint it even while amp is held.
  penbotShowClock((uint32_t)CLOCK_SHOW_MS);
  penbotSetEmotion(EMOTION_HAPPY);
  aiSetPhase("speak", heard, spoken);
  talkSayReply(spoken);
  // Refresh duration after speak so the face stays on the clock afterward.
  penbotShowClock((uint32_t)CLOCK_SHOW_MS);
  penbotSetEmotion(EMOTION_IDLE);
  aiSetPhase("listen", heard, spoken);
  return true;
}

// Percent-encode for iTunes search path (keeps alnum, space→+, rest → %XX).
void urlEncodeQuery(const char* in, char* out, size_t outLen) {
  if (!out || outLen == 0) return;
  size_t o = 0;
  auto put = [&](char c) {
    if (o + 1 < outLen) out[o++] = c;
  };
  for (const char* p = in ? in : ""; *p; ++p) {
    unsigned char c = (unsigned char)*p;
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
        c == '-' || c == '_' || c == '.' || c == '~') {
      put((char)c);
    } else if (c == ' ') {
      put('+');
    } else if (o + 3 < outLen) {
      static const char* hex = "0123456789ABCDEF";
      put('%');
      put(hex[c >> 4]);
      put(hex[c & 0xF]);
    }
  }
  out[o] = 0;
}

// Pull "trackName":"…" / "artistName":"…" from iTunes JSON (first result).
bool pullItunesField(const char* body, const char* key, char* out, size_t outLen) {
  if (!body || !key || !out || outLen == 0) return false;
  out[0] = 0;
  char needle[40];
  snprintf(needle, sizeof(needle), "\"%s\"", key);
  const char* p = strstr(body, needle);
  if (!p) return false;
  p += strlen(needle);
  while (*p == ' ' || *p == '\t' || *p == ':') p++;
  if (*p != '"') return false;
  p++;
  size_t o = 0;
  while (*p && *p != '"' && o + 1 < outLen) {
    if (*p == '\\' && p[1]) {
      p++;
      out[o++] = *p++;
      continue;
    }
    out[o++] = *p++;
  }
  out[o] = 0;
  return out[0] != 0;
}

// Strip wake name + play fillers → remaining query for the display.
bool extractPlayQuery(const char* heard, char* query, size_t queryLen) {
  if (!heard || !query || queryLen == 0) return false;
  query[0] = 0;
  char buf[160];
  lowerCopy(heard, buf, sizeof(buf));

  char name[32], nameC[32];
  copyBotName(name, sizeof(name));
  compactAlnum(name, nameC, sizeof(nameC));

  // Find play / put on / spotify play cue.
  const char* start = nullptr;
  if (hitPhrase(buf, "play on spotify ")) start = strstr(buf, "play on spotify ") + 16;
  else if (hitPhrase(buf, "spotify play ")) start = strstr(buf, "spotify play ") + 13;
  else if (hitPhrase(buf, "put on ")) start = strstr(buf, "put on ") + 7;
  else if (hitPhrase(buf, "play some ")) start = strstr(buf, "play some ") + 10;
  else if (hitPhrase(buf, "play a ")) start = strstr(buf, "play a ") + 7;
  else if (hitPhrase(buf, "play the ")) start = strstr(buf, "play the ") + 9;
  else if (hasWord(buf, "play")) {
    const char* p = strstr(buf, "play");
    if (p) {
      p += 4;
      while (*p == ' ') p++;
      start = p;
    }
  } else if (hitPhrase(buf, "pakinggan ")) {
    start = strstr(buf, "pakinggan ") + 10;
  }
  if (!start) return false;

  // Copy remaining tokens, drop wake name / filler words.
  char out[120];
  size_t o = 0;
  char tok[36];
  size_t t = 0;
  auto flush = [&]() {
    if (!t) return;
    tok[t] = 0;
    t = 0;
    char tc[36];
    compactAlnum(tok, tc, sizeof(tc));
    if (!tc[0]) return;
    if (nameC[0] && strcmp(tc, nameC) == 0) return;
    if (strcmp(tc, "hey") == 0 || strcmp(tc, "hi") == 0 || strcmp(tc, "hello") == 0 ||
        strcmp(tc, "please") == 0 || strcmp(tc, "spotify") == 0 || strcmp(tc, "song") == 0 ||
        strcmp(tc, "track") == 0 || strcmp(tc, "music") == 0 || strcmp(tc, "for") == 0 ||
        strcmp(tc, "me") == 0 || strcmp(tc, "now") == 0 || strcmp(tc, "something") == 0)
      return;
    if (o && o + 1 < sizeof(out)) out[o++] = ' ';
    for (size_t i = 0; tok[i] && o + 1 < sizeof(out); i++) out[o++] = tok[i];
  };
  for (const char* p = start; *p; ++p) {
    if (isalnum((unsigned char)*p) || *p == '\'' || *p == '-') {
      if (t + 1 < sizeof(tok)) tok[t++] = *p;
    } else {
      flush();
    }
  }
  flush();
  out[o] = 0;

  if (!out[0]) {
    strlcpy(query, "Lofi Beats", queryLen);
  } else {
    // Title-case first letter for display.
    if (out[0] >= 'a' && out[0] <= 'z') out[0] = (char)(out[0] - 'a' + 'A');
    strlcpy(query, out, queryLen);
  }
  return true;
}

bool isPlayAsk(const char* heard) {
  if (!heard || !heard[0]) return false;
  char buf[160];
  lowerCopy(heard, buf, sizeof(buf));
  // Avoid "display" / "playful" false hits — require play as a word or put on.
  if (hitPhrase(buf, "put on ") || hitPhrase(buf, "pakinggan ") ||
      hitPhrase(buf, "spotify play") || hitPhrase(buf, "play on spotify")) {
    return true;
  }
  return hasWord(buf, "play");
}

// Resolve title/artist via iTunes Search (no API key). Display only — not amp audio.
bool resolvePlayMeta(const char* query, char* title, size_t titleLen, char* artist,
                     size_t artistLen) {
  if (!query || !title || !artist || titleLen == 0 || artistLen == 0) return false;
  strlcpy(title, query, titleLen);
  strlcpy(artist, "Spotify", artistLen);
  if (!houseWifiUp()) return false;

  char enc[160];
  urlEncodeQuery(query, enc, sizeof(enc));
  char path[220];
  snprintf(path, sizeof(path), "/search?term=%s&entity=song&limit=1", enc);

  UrlParts url{};
  strlcpy(url.host, "itunes.apple.com", sizeof(url.host));
  url.port = 443;
  url.https = true;

  static char* resp = nullptr;
  if (!resp) {
    resp = (char*)ps_malloc(6144);
    if (!resp) resp = (char*)malloc(6144);
  }
  if (!resp) return false;
  resp[0] = 0;
  int status = httpExchange(url, "GET", path, "application/json", nullptr, 0, nullptr, nullptr,
                            resp, 6144);
  Serial.printf("[AI] iTunes search HTTP %d q=\"%s\"\n", status, query);
  if (status < 200 || status >= 300) return false;

  char tn[64], an[48];
  if (!pullItunesField(resp, "trackName", tn, sizeof(tn))) return false;
  pullItunesField(resp, "artistName", an, sizeof(an));
  strlcpy(title, tn, titleLen);
  if (an[0]) strlcpy(artist, an, artistLen);
  return true;
}

bool takeVoicePlay(const char* heard) {
  if (!isPlayAsk(heard)) return false;
  char query[80];
  if (!extractPlayQuery(heard, query, sizeof(query))) return false;

  penbotSetEmotion(EMOTION_THINKING);
  aiSetPhase("think", heard, nullptr);

  char title[48];
  char artist[40];
  resolvePlayMeta(query, title, sizeof(title), artist, sizeof(artist));

  penbotShowSpotify(title, artist, (uint32_t)SPOTIFY_SHOW_MS);

  char spoken[96];
  snprintf(spoken, sizeof(spoken), "playing %s", title);
  Serial.printf("[AI] Play ask → \"%s\" / \"%s\"\n", title, artist);
  penbotSetEmotion(EMOTION_HAPPY);
  aiSetPhase("speak", heard, spoken);
  talkSayReply(spoken);
  penbotSetEmotion(EMOTION_IDLE);
  aiSetPhase("listen", heard, spoken);
  return true;
}

bool takeVoiceMove(const char* heard, const char* /*action*/) {
  // Local drive only — ignore model "action" field. Match many STT variants.
  if (!heard || !heard[0]) return false;
  char buf[160];
  lowerCopy(heard, buf, sizeof(buf));

  const bool turnL = hasWord(buf, "left") || hasWord(buf, "kaliwa") ||
                     hitPhrase(buf, "turn left") || hitPhrase(buf, "go left") ||
                     hitPhrase(buf, "move left") || hitPhrase(buf, "rotate left");
  const bool turnR = hasWord(buf, "right") || hasWord(buf, "kanan") ||
                     hitPhrase(buf, "turn right") || hitPhrase(buf, "go right") ||
                     hitPhrase(buf, "move right") || hitPhrase(buf, "rotate right");
  const bool fwd =
      hasStem(buf, "forward") || hasWord(buf, "forwards") || hasWord(buf, "ahead") ||
      hasWord(buf, "abante") || hasWord(buf, "sulong") || hasWord(buf, "defrente") ||
      hitPhrase(buf, "move forward") || hitPhrase(buf, "go forward") ||
      hitPhrase(buf, "move forwards") || hitPhrase(buf, "go forwards") ||
      hitPhrase(buf, "come here") || hitPhrase(buf, "come closer") ||
      hitPhrase(buf, "come to me") || hitPhrase(buf, "move ahead") ||
      hitPhrase(buf, "go ahead") || hitPhrase(buf, "drive forward") ||
      hitPhrase(buf, "roll forward") || hitPhrase(buf, "walk forward");
  const bool back =
      hasStem(buf, "backward") || hasStem(buf, "backwards") || hasWord(buf, "reverse") ||
      hasWord(buf, "atras") || hasWord(buf, "urong") ||
      hitPhrase(buf, "go back") || hitPhrase(buf, "move back") ||
      hitPhrase(buf, "come back") || hitPhrase(buf, "go backward") ||
      hitPhrase(buf, "move backward") || hitPhrase(buf, "go backwards") ||
      hitPhrase(buf, "move backwards") || hitPhrase(buf, "drive back") ||
      hitPhrase(buf, "roll back") ||
      (hasWord(buf, "back") &&
       (hasWord(buf, "move") || hasWord(buf, "go") || hasWord(buf, "drive") ||
        hasWord(buf, "roll") || hasWord(buf, "step")));
  const bool spin = hasStem(buf, "spin") || hasStem(buf, "rotate") || hasStem(buf, "twirl") ||
                    hasWord(buf, "ikot") || hitPhrase(buf, "turn around") ||
                    hitPhrase(buf, "spin around") || hitPhrase(buf, "do a spin") ||
                    hitPhrase(buf, "full turn");
  // Never treat Q&A as a drive command ("how to go", "where should I move").
  const bool askish = hasWord(buf, "how") || hasWord(buf, "what") || hasWord(buf, "why") ||
                      hasWord(buf, "where") || hasWord(buf, "when") || hasWord(buf, "which") ||
                      hasWord(buf, "who") || hitPhrase(buf, "how to") || hitPhrase(buf, "tell me");
  // Bare "go/move" only for short drive orders ("chuwi go"), not chat sentences.
  const int wc = countWords(buf);
  const bool go =
      !askish && wc > 0 && wc <= 4 &&
      (hasWord(buf, "move") || hasWord(buf, "go") || hasWord(buf, "drive") ||
       hasWord(buf, "roll") || hasWord(buf, "walk"));
  const bool stop = hasWord(buf, "stop") || hasWord(buf, "halt") || hasWord(buf, "freeze") ||
                    hasWord(buf, "tigil") || hitPhrase(buf, "stop moving") ||
                    hitPhrase(buf, "hold still") || hitPhrase(buf, "don't move");
  if (askish && !(fwd || back || turnL || turnR || spin || stop)) return false;
  if (!(fwd || back || turnL || turnR || spin || go || stop)) return false;

  const int spd = 70;
  int8_t left = 0, right = 0;
  uint16_t ms = 1200;

  if (stop) {
    left = right = 0;
    ms = 200;
  } else if (turnL && !turnR) {
    left = (int8_t)(-spd);
    right = (int8_t)spd;
    ms = 900;
  } else if (turnR && !turnL) {
    left = (int8_t)spd;
    right = (int8_t)(-spd);
    ms = 900;
  } else if (back && !fwd) {
    left = right = (int8_t)(-spd);
    ms = 1200;
  } else if ((fwd || go) && !back && !turnL && !turnR && !spin) {
    left = right = (int8_t)spd;
    ms = 1200;
  } else if (spin && !turnL && !turnR) {
    left = (int8_t)(-spd);
    right = (int8_t)spd;
    ms = 1400;
  } else {
    return false;
  }

  Serial.printf("[CMD] Voice move L%d R%d %ums heard=\"%s\"\n", left, right, ms, buf);
  penbotVoiceDrive(left, right, ms);
  return true;
}

// Local system commands only — never touches the AI chat brain.
bool tryLocalSystemCommand(const char* heard, bool sessionOk) {
  if (!heard || !heard[0]) return false;
  // Time / weather / play are unambiguous — allow from web UI or voice without
  // an open wake session (chat still requires wake / inConvo).
  if (isTimeAsk(heard) && takeVoiceTime(heard)) {
    Serial.println("[CMD] Local system: time");
    return true;
  }
  if (isWeatherAsk(heard) && takeVoiceWeather(heard)) {
    Serial.println("[CMD] Local system: weather");
    return true;
  }
  if (isPlayAsk(heard) && takeVoicePlay(heard)) {
    Serial.println("[CMD] Local system: spotify play");
    return true;
  }
  // Wheel motion stays wake/session gated for safety.
  if (!sessionOk) return false;
  if (takeVoiceMove(heard, "")) {
    penbotSetEmotion(EMOTION_HAPPY);
    aiSetPhase("listen", heard, "okay");
    Serial.println("[CMD] Local system: move");
    return true;
  }
  return false;
}

bool onlyWakeOrFiller(const char* heard) {
  if (!heard || !heard[0]) return false;
  char buf[160];
  lowerCopy(heard, buf, sizeof(buf));
  char name[32], nameC[32];
  copyBotName(name, sizeof(name));
  compactAlnum(name, nameC, sizeof(nameC));
  // Drop wake name + common fillers; leftover empty ⇒ name-only wake.
  char out[160];
  size_t o = 0;
  char tok[36];
  size_t t = 0;
  auto flush = [&]() {
    if (!t) return;
    tok[t] = 0;
    t = 0;
    char tc[36];
    compactAlnum(tok, tc, sizeof(tc));
    if (!tc[0]) return;
    if (tokenMatchesBotName(tc)) return;
    if (strcmp(tc, "hey") == 0 || strcmp(tc, "hi") == 0 || strcmp(tc, "hello") == 0 ||
        strcmp(tc, "please") == 0 || strcmp(tc, "ok") == 0 || strcmp(tc, "okay") == 0 ||
        strcmp(tc, "yo") == 0)
      return;
    if (o && o + 1 < sizeof(out)) out[o++] = ' ';
    for (size_t i = 0; tc[i] && o + 1 < sizeof(out); i++) out[o++] = tc[i];
  };
  for (size_t i = 0;; i++) {
    unsigned char c = (unsigned char)buf[i];
    const bool end = (c == 0);
    const bool sp = end || c == ' ' || c == '.' || c == ',' || c == '?' || c == '!';
    if (!sp) {
      if (t + 1 < sizeof(tok)) tok[t++] = (char)c;
    } else {
      flush();
    }
    if (end) break;
  }
  out[o] = 0;
  return out[0] == 0;
}

// Whisper / OpenAI-compatible transcription only — not AI chat.
// Text-only AI chat (no mic WAV). Used after STT and for phone/dashboard inject.
EyeEmotion answerCloudText(const char* userHeard, char* spoken, size_t spokenLen) {
  spoken[0] = 0;
  action_[0] = 0;
  awakeFlag_ = false;
  if (!userHeard || !userHeard[0]) {
    strlcpy(spoken, "what", spokenLen);
    return EMOTION_IDLE;
  }
  AiSettings cfg;
  char bot[32];
  lockAi();
  cfg = globalAiSettings;
  if (sameText(cfg.provider, "gemini")) pinGemini(&cfg);
  strlcpy(bot, globalBotName[0] ? globalBotName : PENBOT_WAKE_NAME, sizeof(bot));
  unlockAi();

  // Cloud keys beat NexusLink — do not stay locked on the phone brain.
  // Do not persist NVS on the hot chat path (flash stalls → brownout/WDT).
  if (preferCloudOverNexusLink(&cfg, false)) {
    prepareCloudRoute();
  }
  normalizeProviderEndpoint(&cfg);

  const bool selectedPhoneBrain = isNexusLinkProvider(cfg.provider);
  if (!selectedPhoneBrain && !houseWifiUp()) {
    strlcpy(spoken, "no wifi", spokenLen);
    return EMOTION_IDLE;
  }
  if (!selectedPhoneBrain) prepareCloudRoute();

  bool phoneBrain = false;
  uint16_t triedProviders = 0;
  uint8_t triedKeyMask = 0;
  bool cloudFbUsed = false;
  // Ceiling for one spoken turn. Extended when falling over to the next saved
  // provider so a Gemini 503 does not burn the whole window and leave Groq
  // as a silent "busy".
  uint32_t chatDeadlineMs = millis() + 10000u;
retry_text:
  if ((int32_t)(millis() - chatDeadlineMs) >= 0) {
    Serial.println("[AI] Text chat deadline hit — reply abandoned");
    aiSetPhase("error", userHeard, "busy");
    strlcpy(spoken, "cloud busy try again", spokenLen);
    return EMOTION_IDLE;
  }
  normalizeProviderEndpoint(&cfg);
  phoneBrain = isNexusLinkProvider(cfg.provider);
  {
    const int idx = providerIndex(cfg.provider);
    if (idx >= 0) triedProviders |= (uint16_t)(1U << idx);
  }
  if (phoneBrain) {
    // NexusLink is opt-in only. If any cloud provider is saved, use that instead.
    Serial.println("[AI] NexusLink selected — preferring saved cloud providers first");
    if (nextSavedProvider(&cfg, &triedProviders)) {
      preferCloudOverNexusLink(&cfg, false);
      normalizeProviderEndpoint(&cfg);
      prepareCloudRoute();
      goto retry_text;
    }
    if (!cloudFbUsed && loadCloudChatFallback(&cfg)) {
      cloudFbUsed = true;
      preferCloudOverNexusLink(&cfg, false);
      normalizeProviderEndpoint(&cfg);
      prepareCloudRoute();
      goto retry_text;
    }
    // No cloud keys: allow NexusLink only when the phone is actually reachable.
    if (strlen(cfg.apiKey) < 8 || !nexusLinkReachable()) {
      aiSetPhase("error", userHeard, "Phone provider is unavailable");
      strlcpy(spoken, "Phone provider is unavailable", spokenLen);
      return EMOTION_IDLE;
    }
  }
  if (sameText(cfg.provider, "gemini") && cfg.apiKey[0] == 0) {
    if (nextSavedProvider(&cfg, &triedProviders)) goto retry_text;
    aiSetPhase("error", userHeard, "AI provider is not configured");
    strlcpy(spoken, "AI provider is not configured", spokenLen);
    return EMOTION_IDLE;
  }
  if (!sameText(cfg.provider, "gemini") && cfg.apiKey[0] == 0 &&
      !sameText(cfg.provider, "ollama") && !sameText(cfg.provider, kQwenProvider) &&
      !sameText(cfg.provider, "groq")) {
    if (nextSavedProvider(&cfg, &triedProviders)) goto retry_text;
    aiSetPhase("error", userHeard, "AI provider is not configured");
    strlcpy(spoken, "AI provider is not configured", spokenLen);
    return EMOTION_IDLE;
  }

  UrlParts url;
  if (!parseUrl(cfg.baseUrl, &url)) {
    if (nextSavedProvider(&cfg, &triedProviders)) goto retry_text;
    aiSetPhase("error", userHeard, "AI provider URL is invalid");
    strlcpy(spoken, "AI provider URL is invalid", spokenLen);
    return EMOTION_IDLE;
  }
  // Skip dead LAN bridge quickly — text chat needs an online provider.
  // NexusLink is the chosen phone brain, so a previous LAN miss must not skip it.
  if (!phoneBrain && hostLooksLan(url.host) && (int32_t)(millis() - lanSttFailUntil) < 0) {
    if (nextSavedProvider(&cfg, &triedProviders)) goto retry_text;
    aiSetPhase("error", userHeard, "AI provider is unavailable");
    strlcpy(spoken, "AI provider is unavailable", spokenLen);
    return EMOTION_IDLE;
  }

  char persona[300];
  if (!cfg.prompt[0]) {
    strlcpy(persona,
            "You are Chuwi, a warm playful penbot desktop companion. "
            "Witty, curious, kind. Talk like a friend across the desk. "
            "Never rename yourself.",
            sizeof(persona));
  } else {
    strlcpy(persona, cfg.prompt, sizeof(persona));
  }
  char merged[1400];
  snprintf(merged, sizeof(merged),
           "Desktop robot chat. %s Wake name \"%s\". "
           "The user already said the line below. Answer it out loud like a friend: "
           "1-2 natural spoken sentences, about 15-35 words, with a little personality. "
           "No lists, markdown, or stage directions. "
           "JSON only: {\"reply\":\"your spoken reply\",\"emotion\":\"idle\"}. "
           "Do not control motors or clock. Chat:\n%s",
           persona, bot, history_[0] ? history_ : "(none)\n");
  char promptEsc[1400], userEsc[260];
  jsonEscape(merged, promptEsc, sizeof(promptEsc));
  jsonEscape(userHeard, userEsc, sizeof(userEsc));

  static char* resp = nullptr;
  if (!resp) {
    resp = (char*)ps_malloc(8000);
    if (!resp) resp = (char*)malloc(8000);
  }
  if (!resp) {
    strlcpy(spoken, "sorry", spokenLen);
    return EMOTION_IDLE;
  }
  resp[0] = 0;

  aiSetPhase("think", userHeard, nullptr);
  penbotSetEmotion(EMOTION_THINKING);
  // No "hmm" chirp here: it is a blocking ~0.5 s amp burst (plus rail wait)
  // in front of every cloud request. Thinking shows as the face only.
  Serial.printf("[AI] Text chat %s model %s heard=\"%s\"\n", cfg.provider, cfg.model, userHeard);

  int status = -1;
  struct MemCtx {
    const char* data;
    size_t len;
  };
  auto writeMem = [](Client& client, void* v) {
    MemCtx* m = (MemCtx*)v;
    client.write((const uint8_t*)m->data, m->len);
  };

  if (sameText(cfg.provider, "gemini")) {
    char tryModels[5][48];
    size_t nTry = providerModelCandidates(cfg, tryModels, 5);
    if (nTry > 1) nTry = 1;  // one model per turn — keeps the reply in the 3-5 s window
    char keyHeader[220];
    snprintf(keyHeader, sizeof(keyHeader), "x-goog-api-key: %s\r\n", cfg.apiKey);
    static char body[3200];
    const uint32_t prevBudget = httpReadBudgetMs;
    httpReadBudgetMs = 6500;
    for (size_t mi = 0; mi < nTry; mi++) {
      strlcpy(cfg.model, tryModels[mi], sizeof(cfg.model));
      const char* thinkOpt = geminiThinkingOpt(cfg.model);
      int n = snprintf(body, sizeof(body),
                       "{\"contents\":[{\"role\":\"user\",\"parts\":[{\"text\":\"%s\\n\\nUser said: %s\"}]}],"
                       "\"generationConfig\":{\"temperature\":0.5,\"maxOutputTokens\":240,"
                       "\"responseMimeType\":\"application/json\"%s}}",
                       promptEsc, userEsc, thinkOpt);
      if (n < 0) n = 0;
      MemCtx mem{body, (size_t)n};
      char path[160];
      snprintf(path, sizeof(path), "/v1beta/models/%s:generateContent", cfg.model);
      status = httpExchange(url, "POST", path, "application/json", keyHeader, mem.len, writeMem, &mem,
                            resp, 12000);
      recordAiUsage(cfg.provider, cfg.model, resp);
      Serial.printf("[AI] Text %s HTTP %d\n", cfg.model, status);
      if (status >= 200 && status < 300 && !providerResponseError(resp)) break;
      if (!modelUnavailableOrLimited(status, resp)) break;
      if ((int32_t)(millis() - chatDeadlineMs) >= 0) break;
    }
    httpReadBudgetMs = prevBudget;
  } else if (sameText(cfg.provider, "azurefoundry") ||
             sameText(cfg.provider, "copilotrelay")) {
    char userLine[240];
    snprintf(userLine, sizeof(userLine), "The person said: %s", userHeard);
    const uint32_t previousBudget = httpReadBudgetMs;
    if (sameText(cfg.provider, "copilotrelay")) httpReadBudgetMs = 20000;
    status = sameText(cfg.provider, "azurefoundry")
                 ? azureFoundryChat(url, cfg, merged, userLine, resp, 12000)
                 : copilotRelayChat(url, cfg, merged, userLine, resp, 12000);
    httpReadBudgetMs = previousBudget;
    recordAiUsage(cfg.provider, cfg.model, resp);
  } else {
    char modelEsc[64], sysEsc[1400], uEsc[280];
    jsonEscape(merged, sysEsc, sizeof(sysEsc));
    char userLine[240];
    snprintf(userLine, sizeof(userLine), "The person said: %s", userHeard);
    jsonEscape(userLine, uEsc, sizeof(uEsc));
    static char chat[2800];
    char keyEsc[200];
    keyEsc[0] = 0;
    if (phoneBrain) jsonEscape(cfg.apiKey, keyEsc, sizeof(keyEsc));
    MemCtx mem{chat, 0};
    char auth[220] = "";
    if (cfg.apiKey[0]) snprintf(auth, sizeof(auth), "Authorization: Bearer %s\r\n", cfg.apiKey);
    char path[140];
    const char* root = url.path[0] ? url.path : "";
    snprintf(path, sizeof(path), "%s/chat/completions", root);
    const uint32_t prevBudget = httpReadBudgetMs;
    httpReadBudgetMs = phoneBrain ? 20000 : 6000;
    char tryModels[5][48];
    size_t modelCount = providerModelCandidates(cfg, tryModels, 5);
    if (modelCount > 1) modelCount = 1;  // one model per provider — keeps turns snappy
    // gpt-oss reasons before answering — tiny max_tokens yields empty content → "what".
    const int maxTok = sameText(cfg.provider, "groq") ? 700 : 120;
    const char* groqOpts =
        sameText(cfg.provider, "groq") ? ",\"reasoning_effort\":\"low\"" : "";
    for (size_t mi = 0; mi < modelCount; ++mi) {
      strlcpy(cfg.model, tryModels[mi], sizeof(cfg.model));
      jsonEscape(cfg.model, modelEsc, sizeof(modelEsc));
      int chatN = phoneBrain
                      ? snprintf(chat, sizeof(chat),
                                 "{\"model\":\"%s\",\"temperature\":0.4,\"max_tokens\":%d,"
                                 "\"nexus_key\":\"%s\","
                                 "\"messages\":[{\"role\":\"system\",\"content\":\"%s\"},"
                                 "{\"role\":\"user\",\"content\":\"%s\"}]}",
                                 modelEsc, maxTok, keyEsc, sysEsc, uEsc)
                      : snprintf(chat, sizeof(chat),
                                 "{\"model\":\"%s\",\"temperature\":0.4,\"max_tokens\":%d%s,"
                                 "\"messages\":[{\"role\":\"system\",\"content\":\"%s\"},"
                                 "{\"role\":\"user\",\"content\":\"%s\"}]}",
                                 modelEsc, maxTok, groqOpts, sysEsc, uEsc);
      if (chatN < 0) chatN = 0;
      mem.len = (size_t)chatN;
      status = httpExchange(url, "POST", path, "application/json", auth, mem.len, writeMem, &mem,
                            resp, 12000);
      recordAiUsage(cfg.provider, cfg.model, resp);
      Serial.printf("[AI] Text %s/%s HTTP %d path=%s\n", cfg.provider, cfg.model, status, path);
      if (status >= 200 && status < 300 && !providerResponseError(resp)) break;
      if (!modelUnavailableOrLimited(status, resp)) break;
      if ((int32_t)(millis() - chatDeadlineMs) >= 0) break;
    }
    httpReadBudgetMs = prevBudget;
    Serial.printf("[AI] Text chat HTTP %d\n", status);
  }

  if (status < 200 || status >= 300 || providerResponseError(resp)) {
    if (hostLooksLan(url.host)) lanSttFailUntil = millis() + 60000;
    if (isMultiKeyProvider(cfg.provider) && isKeyLimitStatus(status) &&
        aiAdvanceKeyOnLimit(cfg.provider, cfg.apiKey, sizeof(cfg.apiKey), &triedKeyMask,
                            status)) {
      chatDeadlineMs = millis() + 10000u;
      goto retry_text;
    }
    if (status == 429 || status == 503) {
      Serial.printf("[AI] Text %s HTTP %d — falling over to next provider\n", cfg.provider,
                    status);
    }
    if (nextSavedProvider(&cfg, &triedProviders)) {
      // Fresh window for the fallback (Groq) after a slow Gemini 503/timeout.
      triedKeyMask = 0;
      chatDeadlineMs = millis() + 10000u;
      Serial.printf("[AI] Text provider failed (HTTP %d); trying %s\n", status, cfg.provider);
      goto retry_text;
    }
    aiSetPhase("error", userHeard, "AI providers failed");
    strlcpy(spoken, "cloud busy try again", spokenLen);
    return EMOTION_IDLE;
  }

  char reply[180], emotion[24];
  reply[0] = emotion[0] = 0;
  char outText[500];
  outText[0] = 0;
  bool hasOutput = pullLastKey(resp, "output_text", outText, sizeof(outText));
  if (!hasOutput) hasOutput = pullGeminiText(resp, outText, sizeof(outText));
  if (!hasOutput) hasOutput = pullLastKey(resp, "content", outText, sizeof(outText));
  const char* src = outText[0] ? outText : resp;
  const bool hasReply = pullLastKey(src, "reply", reply, sizeof(reply));
  pullLastKey(src, "emotion", emotion, sizeof(emotion));
  if (!hasReply && !hasOutput) {
    if (nextSavedProvider(&cfg, &triedProviders)) {
      chatDeadlineMs = millis() + 10000u;
      goto retry_text;
    }
    aiSetPhase("error", userHeard, "busy");
    strlcpy(spoken, "cloud busy try again", spokenLen);
    return EMOTION_IDLE;
  }
  if (!reply[0] && outText[0] && !strstr(outText, "\"reply\"") && !schemaJunk(outText)) {
    strlcpy(reply, outText, sizeof(reply));
  }
  cleanSpeech(reply);
  if (schemaJunk(reply)) reply[0] = 0;
  // Empty content (common when reasoning ate max_tokens) — try next provider, never "what".
  if (!reply[0]) {
    Serial.println("[AI] Empty model content — next provider");
    if (nextSavedProvider(&cfg, &triedProviders)) {
      chatDeadlineMs = millis() + 10000u;
      goto retry_text;
    }
    aiSetPhase("error", userHeard, "busy");
    strlcpy(spoken, "cloud busy try again", spokenLen);
    return EMOTION_IDLE;
  }
  strlcpy(spoken, reply, spokenLen);
  Serial.printf("[AI] Text reply=\"%s\"\n", reply);
  return emoFrom(emotion);
}

bool sttWhisperOnce(AiSettings& cfg, const int16_t* pcm, size_t samples, char* heardOut,
                    size_t heardLen, uint8_t* noiseRejectKind = nullptr) {
  heardOut[0] = 0;
  if (noiseRejectKind) *noiseRejectKind = 0;
  UrlParts url;
  if (!parseUrl(cfg.baseUrl, &url)) return false;
  static char* resp = nullptr;
  if (!resp) {
    resp = (char*)ps_malloc(8000);
    if (!resp) resp = (char*)malloc(8000);
  }
  if (!resp) return false;
  resp[0] = 0;

  char path[140];
  const char* root = url.path[0] ? url.path : "";
  snprintf(path, sizeof(path), "%s/audio/transcriptions", root);
  const char* modelLine = "whisper-large-v3-turbo";
  if (sameText(cfg.provider, "openai")) modelLine = "whisper-1";
  else if (sameText(cfg.provider, "freellmapi")) modelLine = "auto";

  // verbose_json returns per-segment confidence so noise clips can be dropped
  // instead of trusted; temperature 0 stops Whisper inventing text.
  // No "prompt" hint with the wake name: on unclear audio Whisper copies the
  // hint into the transcript, so the robot "heard" Chewey when nobody said it.
  // The wake-name aliases (chewy/chewey/cheewee) cover how it spells the name.
  static char head[900];
  int headN = 0;
  {
    headN = snprintf(head, sizeof(head),
                     "--PenBotBoundary7\r\n"
                     "Content-Disposition: form-data; name=\"model\"\r\n\r\n"
                     "%s\r\n"
                     "--PenBotBoundary7\r\n"
                     // 1.4.29: wake-name hint restored (1.3.100 had it). Without
                     // it Whisper never spells the made-up word "Chuwi" and the
                     // name never matched. Echoes are dropped below.
                     "Content-Disposition: form-data; name=\"prompt\"\r\n\r\n"
                     "Chuwi, the robot.\r\n"
                     "--PenBotBoundary7\r\n"
                     "Content-Disposition: form-data; name=\"language\"\r\n\r\n"
                     "en\r\n"
                     "--PenBotBoundary7\r\n"
                     "Content-Disposition: form-data; name=\"response_format\"\r\n\r\n"
                     "verbose_json\r\n"
                     "--PenBotBoundary7\r\n"
                     "Content-Disposition: form-data; name=\"temperature\"\r\n\r\n"
                     "0\r\n"
                     "--PenBotBoundary7\r\n"
                     "Content-Disposition: form-data; name=\"file\"; filename=\"mic.wav\"\r\n"
                     "Content-Type: audio/wav\r\n\r\n",
                     modelLine);
  }
  if (headN <= 0 || headN >= (int)sizeof(head)) return false;
  const char* tail = "\r\n--PenBotBoundary7--\r\n";
  size_t wavLen = 44 + samples * 2;
  struct WavCtx {
    const int16_t* pcm;
    size_t samples;
    uint8_t hdr[44];
    const char* head;
    const char* tail;
  } wctx{pcm, samples, {}, head, tail};
  wavHeader(wctx.hdr, (uint32_t)(samples * 2));
  auto writeWav = [](Client& client, void* v) {
    WavCtx* c = (WavCtx*)v;
    client.print(c->head);
    uint8_t chunk[512];
    size_t left = 44 + c->samples * 2;
    size_t idx = 0;
    while (left) {
      size_t n = left > sizeof(chunk) ? sizeof(chunk) : left;
      for (size_t i = 0; i < n; i++) chunk[i] = wavByte(c->hdr, c->pcm, c->samples, idx++);
      client.write(chunk, n);
      left -= n;
      vTaskDelay(1);
    }
    client.print(c->tail);
  };
  size_t bodyLen = (size_t)headN + wavLen + strlen(tail);
  const uint8_t maxKeyTries = sameText(cfg.provider, "groq") ? AI_KEY_SLOTS : 1;
  uint8_t triedKeys = 0;
  int status = -1;
  for (uint8_t kTry = 0; kTry < maxKeyTries; ++kTry) {
    resp[0] = 0;
    char auth[220] = "";
    if (cfg.apiKey[0]) snprintf(auth, sizeof(auth), "Authorization: Bearer %s\r\n", cfg.apiKey);
    Serial.printf("[CMD] STT %s model %s (%.1fs)\n", cfg.provider, modelLine,
                  (float)samples / 16000.0f);
    status = httpExchange(url, "POST", path, "multipart/form-data; boundary=PenBotBoundary7",
                          auth, bodyLen, writeWav, &wctx, resp, 8000);
    Serial.printf("[CMD] STT HTTP %d\n", status);
    diagNote(gDiagStt, sizeof(gDiagStt), "%s %s HTTP %d", cfg.provider, modelLine, status);
    if (status >= 200 && status < 300) break;
    if (sameText(cfg.provider, "groq") && isKeyLimitStatus(status) &&
        aiAdvanceKeyOnLimit("groq", cfg.apiKey, sizeof(cfg.apiKey), &triedKeys, status)) {
      continue;
    }
    if (status == 429 || status == 503) {
      if (sameText(cfg.provider, "groq")) {
        groqSttCoolUntil = millis() + 90000UL;
        diagNote(gDiagStt, sizeof(gDiagStt),
                 "groq rate-limited HTTP %d — wait ~90s (or use another STT)", status);
        Serial.println("[CMD] Groq STT rate-limited — cooldown 90s");
      }
      return false;
    }
    return false;
  }
  if (status < 200 || status >= 300) return false;

  // Whisper confidence per segment: best (lowest) "no speech" probability and
  // best (highest) average log-probability across the clip.
  float bestNoSpeech = 2.0f, bestLogprob = -100.0f;
  int segs = 0;
  for (const char* p = resp; (p = strstr(p, "\"no_speech_prob\":")) != nullptr;) {
    p += strlen("\"no_speech_prob\":");
    const float v = strtof(p, nullptr);
    if (v < bestNoSpeech) bestNoSpeech = v;
    segs++;
  }
  for (const char* p = resp; (p = strstr(p, "\"avg_logprob\":")) != nullptr;) {
    p += strlen("\"avg_logprob\":");
    const float v = strtof(p, nullptr);
    if (v > bestLogprob) bestLogprob = v;
  }
  // Keep only the top-level "text" (each segment repeats a "text" key).
  char* segAt = strstr(resp, "\"segments\"");
  if (segAt) *segAt = 0;

  char transcript[200];
  if (!pullLastKey(resp, "text", transcript, sizeof(transcript))) {
    if (noiseRejectKind) *noiseRejectKind = 1;
    return false;
  }
  cleanSpeech(transcript);
  if (!transcript[0]) {
    if (noiseRejectKind) *noiseRejectKind = 1;
    return false;
  }

  if (segs > 0) {
    Serial.printf("[CMD] STT confidence: noSpeech=%.2f logprob=%.2f \"%s\"\n",
                  (double)bestNoSpeech, (double)bestLogprob, transcript);
    // A lone made-up name ("Chuwi" → "Chewy.") always scores low logprob /
    // high no-speech in Whisper, so the strict gate dropped every real wake.
    // When the transcript holds the wake name, use a looser gate; the clip
    // RMS / voiced-length / weak-name gates still filter hiss downstream.
    const bool hasName = mentionsBotName(transcript);
    const float nsMax = hasName ? 0.90f : 0.60f;
    const float lpMin = hasName ? -1.80f : -1.00f;
    if (bestNoSpeech > nsMax || bestLogprob < lpMin) {
      diagNote(gDiagStt, sizeof(gDiagStt), "%s: ignored noise (ns %.2f lp %.2f)", cfg.provider,
               (double)bestNoSpeech, (double)bestLogprob);
      Serial.printf("[CMD] STT rejected — noise, not speech (name=%d).\n", hasName ? 1 : 0);
      if (noiseRejectKind) *noiseRejectKind = 2;
      return false;
    }
    diagNote(gDiagStt, sizeof(gDiagStt), "%s %s HTTP %d ns %.2f lp %.2f", cfg.provider,
             modelLine, status, (double)bestNoSpeech, (double)bestLogprob);
  }
  // On noise Whisper tends to repeat its own hint ("<name> robot, also Chewy
  // Chewey Cheewee") back as the transcript. Never accept that as speech.
  if (strcasestr(transcript, "also che") || strcasestr(transcript, "robot, also") ||
      strcasestr(transcript, "robot also") || strcasestr(transcript, "the robot")) {
    diagNote(gDiagStt, sizeof(gDiagStt), "%s: ignored noise (hint echoed back)", cfg.provider);
    Serial.printf("[CMD] STT rejected — hint echo: \"%s\"\n", transcript);
    if (noiseRejectKind) *noiseRejectKind = 1;
    return false;
  }
  strlcpy(heardOut, transcript, heardLen);
  return true;
}

// Gemini audio → heard only. One model only — multi-upload was killing the command window.
bool sttGeminiHeardOnly(const int16_t* pcm, size_t samples, char* heardOut, size_t heardLen) {
  heardOut[0] = 0;
  if ((int32_t)(millis() - geminiSttCooldownUntil) < 0) {
    Serial.println("[CMD] Gemini STT on cooldown — skip");
    return false;
  }
  AiSettings cfg;
  lockAi();
  cfg = globalAiSettings;
  pinGemini(&cfg);
  unlockAi();
  // Primary may be Groq: still use the Gemini profile (current rotated key).
  if (!geminiKey(cfg.apiKey) && loadProviderProfile(&cfg, "gemini")) pinGemini(&cfg);
  if (!geminiKey(cfg.apiKey)) return false;

  UrlParts url;
  memset(&url, 0, sizeof(url));
  strlcpy(url.host, "generativelanguage.googleapis.com", sizeof(url.host));
  url.port = 443;
  url.https = true;

  static char* resp = nullptr;
  if (!resp) {
    resp = (char*)ps_malloc(8000);
    if (!resp) resp = (char*)malloc(8000);
  }
  if (!resp) return false;
  resp[0] = 0;

  const char* prompt =
      "Transcribe ONLY clear human speech in this WAV. JSON only: {\"heard\":\"words\"}. "
      "If you clearly hear the robot name pronounced chewy/chuwi, write \"Chuwi\". "
      "If the audio is only silence, clicks, pops, static, or noise with no human voice, "
      "you MUST return {\"heard\":\"\"}.";
  char promptEsc[400];
  jsonEscape(prompt, promptEsc, sizeof(promptEsc));
  B64Ctx ctx;
  ctx.pcm = pcm;
  ctx.samples = samples;
  wavHeader(ctx.hdr, (uint32_t)(samples * 2));
  snprintf(ctx.suffix, sizeof(ctx.suffix),
           "\"}}]}],\"generationConfig\":{\"temperature\":0.1,\"maxOutputTokens\":60,"
           "\"responseMimeType\":\"application/json\"}}");
  snprintf(ctx.prefix, sizeof(ctx.prefix),
           "{\"contents\":[{\"role\":\"user\",\"parts\":[{\"text\":\"%s\"},"
           "{\"inlineData\":{\"mimeType\":\"audio/wav\",\"data\":\"",
           promptEsc);
  size_t wavLen = 44 + samples * 2;
  size_t b64Len = ((wavLen + 2) / 3) * 4;
  size_t bodyLen = strlen(ctx.prefix) + b64Len + strlen(ctx.suffix);

  // Alias, not a dated model name: dated names get retired and return 404.
  const char* model = "gemini-flash-lite-latest";
  char path[160];
  snprintf(path, sizeof(path), "/v1beta/models/%s:generateContent", model);
  uint8_t triedKeys = 0;
  int status = -1;
  for (uint8_t kTry = 0; kTry < AI_KEY_SLOTS; ++kTry) {
    resp[0] = 0;
    char keyHeader[220];
    snprintf(keyHeader, sizeof(keyHeader), "x-goog-api-key: %s\r\n", cfg.apiKey);
    Serial.printf("[CMD] STT gemini-heard-only %s (%.1fs)\n", model, (float)samples / 16000.0f);
    status = httpExchange(url, "POST", path, "application/json", keyHeader, bodyLen,
                          writeGeminiBody, &ctx, resp, 8000);
    Serial.printf("[CMD] STT gemini HTTP %d\n", status);
    diagNote(gDiagStt, sizeof(gDiagStt), "gemini %s HTTP %d", model, status);
    if (status >= 200 && status < 300) break;
    if (isKeyLimitStatus(status) &&
        aiAdvanceKeyOnLimit("gemini", cfg.apiKey, sizeof(cfg.apiKey), &triedKeys, status)) {
      continue;
    }
    if (status == 429 || status == 503) {
      geminiSttCooldownUntil = millis() + 90000UL;
      Serial.println("[CMD] Gemini STT rate-limited — cooldown 90s");
      return false;
    }
    if (status == 404) {
      Serial.println("[CMD] Gemini STT model missing — try other STT");
      return false;
    }
    return false;
  }
  if (status < 200 || status >= 300) return false;
  char outText[400];
  outText[0] = 0;
  pullGeminiText(resp, outText, sizeof(outText));
  const char* src = outText[0] ? outText : resp;
  char heard[120];
  heard[0] = 0;
  pullLastKey(src, "heard", heard, sizeof(heard));
  cleanSpeech(heard);
  if (!heard[0]) return false;
  strlcpy(heardOut, heard, heardLen);
  return true;
}

// Keyless public Whisper (STT only). Used when Gemini audio quota is spent.
bool sttPublicWhisper(const int16_t* pcm, size_t samples, char* heardOut, size_t heardLen) {
  heardOut[0] = 0;
  static uint32_t publicFailUntil = 0;
  if ((int32_t)(millis() - publicFailUntil) < 0) {
    Serial.println("[CMD] Public STT on cooldown — skip");
    return false;
  }

  UrlParts url;
  memset(&url, 0, sizeof(url));
  strlcpy(url.host, "notetakers.vipresearch.ca", sizeof(url.host));
  url.port = 443;
  url.https = true;

  static char* resp = nullptr;
  if (!resp) {
    resp = (char*)ps_malloc(6000);
    if (!resp) resp = (char*)malloc(6000);
  }
  if (!resp) return false;
  resp[0] = 0;

  char head[480];
  int headN = snprintf(head, sizeof(head),
                       "--PenBotBoundary7\r\n"
                       "Content-Disposition: form-data; name=\"engine\"\r\n\r\n"
                       "whisper\r\n"
                       "--PenBotBoundary7\r\n"
                       "Content-Disposition: form-data; name=\"language\"\r\n\r\n"
                       "en\r\n"
                       "--PenBotBoundary7\r\n"
                       "Content-Disposition: form-data; name=\"file\"; filename=\"mic.wav\"\r\n"
                       "Content-Type: audio/wav\r\n\r\n");
  const char* tail = "\r\n--PenBotBoundary7--\r\n";
  size_t wavLen = 44 + samples * 2;
  struct WavCtx {
    const int16_t* pcm;
    size_t samples;
    uint8_t hdr[44];
    const char* head;
    const char* tail;
  } wctx{pcm, samples, {}, head, tail};
  wavHeader(wctx.hdr, (uint32_t)(samples * 2));
  auto writeWav = [](Client& client, void* v) {
    WavCtx* c = (WavCtx*)v;
    client.print(c->head);
    uint8_t chunk[512];
    size_t left = 44 + c->samples * 2;
    size_t idx = 0;
    while (left) {
      size_t n = left > sizeof(chunk) ? sizeof(chunk) : left;
      for (size_t i = 0; i < n; i++) chunk[i] = wavByte(c->hdr, c->pcm, c->samples, idx++);
      client.write(chunk, n);
      left -= n;
      vTaskDelay(1);
    }
    client.print(c->tail);
  };
  size_t bodyLen = (size_t)headN + wavLen + strlen(tail);
  Serial.printf("[CMD] STT public-whisper (%.1fs)\n", (float)samples / 16000.0f);
  int status =
      httpExchange(url, "POST", "/stt/v1/transcribe", "multipart/form-data; boundary=PenBotBoundary7",
                   nullptr, bodyLen, writeWav, &wctx, resp, 25000);
  Serial.printf("[CMD] STT public HTTP %d body=%.160s\n", status, resp);
  diagNote(gDiagStt, sizeof(gDiagStt), "public-whisper HTTP %d", status);
  if (status == 429) {
    publicFailUntil = millis() + 600000UL;  // 10 min — daily cap is tight
    return false;
  }
  if (status < 200 || status >= 300) {
    publicFailUntil = millis() + 30000UL;
    return false;
  }
  char transcript[200];
  transcript[0] = 0;
  if (!pullLastKey(resp, "text", transcript, sizeof(transcript)) || !transcript[0]) {
    pullLastKey(resp, "transcript", transcript, sizeof(transcript));
  }
  cleanSpeech(transcript);
  if (!transcript[0]) {
    Serial.println("[CMD] Public STT: empty transcript");
    return false;
  }
  strlcpy(heardOut, transcript, heardLen);
  Serial.printf("[CMD] STT public heard=\"%s\"\n", heardOut);
  return true;
}

// Engine that actually transcribed last turn. Re-racing four providers for
// every utterance added seconds of silence per exchange, so the winner goes
// first and a turn never tries more than two engines.
enum SttId { STT_NONE = 0, STT_GROQ = 1, STT_GEMINI = 2, STT_LAN = 3, STT_PUBLIC = 4 };
static int8_t gSttWinner = STT_NONE;

static bool sttHasGroq() {
  if ((int32_t)(millis() - groqSttCoolUntil) < 0) return false;
  AiSettings cfg = {};
  if (!loadProviderProfile(&cfg, "groq")) return false;
  UrlParts url;
  if (!parseUrl(cfg.baseUrl, &url)) return false;
  return !hostLooksLan(url.host) && cfg.apiKey[0];
}

static bool sttHasGemini() {
  if ((int32_t)(millis() - geminiSttCooldownUntil) < 0) return false;
  AiSettings gem = {};
  if (loadProviderProfile(&gem, "gemini")) return geminiKey(gem.apiKey);
  AiSettings fb = {};
  fillSpeechFallback(&fb);
  return sameText(fb.provider, "gemini") && geminiKey(fb.apiKey);
}

static bool sttHasLan() {
  return false;  // LAN FreeLLMAPI STT removed (Gemini + Groq only)
}

static bool sttEngineReady(int id) {
  switch (id) {
    case STT_GROQ:
      return sttHasGroq();
    case STT_GEMINI:
      return sttHasGemini();
    case STT_LAN:
      return sttHasLan();
    case STT_PUBLIC:
      return true;  // keyless fallback
    default:
      return false;
  }
}

static bool sttRunEngine(int id, const int16_t* pcm, size_t samples, char* heardOut,
                         size_t heardLen, uint8_t* noiseRejectKind = nullptr) {
  if (noiseRejectKind) *noiseRejectKind = 0;
  AiSettings cfg = {};
  switch (id) {
    case STT_GROQ:
      if (!loadProviderProfile(&cfg, "groq")) return false;
      return sttWhisperOnce(cfg, pcm, samples, heardOut, heardLen, noiseRejectKind);
    case STT_GEMINI:
      return sttGeminiHeardOnly(pcm, samples, heardOut, heardLen);
    case STT_LAN:
      return false;  // removed provider
    case STT_PUBLIC:
      return sttPublicWhisper(pcm, samples, heardOut, heardLen);
    default:
      return false;
  }
}

bool sttTranscribe(const int16_t* pcm, size_t samples, char* heardOut, size_t heardLen,
                   bool showThinking = true) {
  heardOut[0] = 0;
  if (!houseWifiUp()) return false;
  prepareCloudRoute();
  if (showThinking) {
    penbotSetEmotion(EMOTION_THINKING);
    aiSetPhase("think", nullptr, nullptr);
  }
  const uint32_t savedBudget = httpReadBudgetMs;
  // Groq Whisper turbo is the fast path (~1–2 s). Keep budget tight so a dead
  // engine fails over quickly instead of sitting for 12 s.
  if (!showThinking) httpReadBudgetMs = 8000;
  else httpReadBudgetMs = 7000;

  // Always prefer fast Groq Whisper first, then Gemini → public Whisper.
  // Skip engines on cooldown (429/503). If Whisper HTTP 200 already rejected
  // the clip as noise, stop immediately instead of uploading noise to Gemini.
  const int8_t order[4] = {STT_GROQ, STT_GEMINI, STT_PUBLIC, STT_LAN};
  int attempts = 0;
  for (int pass = 0; pass < 4; pass++) {
    const int8_t id = order[pass];
    if (attempts >= 2) break;
    if (!sttEngineReady(id)) continue;
    attempts++;
    uint8_t noiseRejectKind = 0;
    if (sttRunEngine(id, pcm, samples, heardOut, heardLen, &noiseRejectKind)) {
      gSttWinner = id;
      httpReadBudgetMs = savedBudget;
      if (showThinking) aiSetPhase("think", heardOut, nullptr);
      return true;
    }
    if (noiseRejectKind == 1 || (noiseRejectKind == 2 && !showThinking)) {
      Serial.println("[CMD] Noise rejected by Whisper — skipping fallback STT");
      break;
    }
    Serial.printf("[CMD] STT engine %d failed — next\n", (int)id);
  }

  httpReadBudgetMs = savedBudget;
  Serial.println("[CMD] STT failed — no transcript");
  if (strncmp(gDiagStt, "not tried", 9) == 0)
    diagNote(gDiagStt, sizeof(gDiagStt), "no speech-to-text engine available");
  return false;
}

bool nexusHandshakeAndTelemetry() {
  AiSettings cfg;
  lockAi();
  cfg = globalAiSettings;
  unlockAi();
  if (!sameText(cfg.provider, "nexuslink")) return false;
  UrlParts url;
  if (!parseUrl(cfg.baseUrl, &url)) return false;
  char auth[260] = "";
  if (cfg.apiKey[0]) {
    snprintf(auth, sizeof(auth),
             "Authorization: Bearer %s\r\nX-Penbot: Chuwi\r\n", cfg.apiKey);
  }
  char resp[768];
  resp[0] = 0;
  char path[160];
  const char* root = url.path[0] ? url.path : "/v1";
  const uint32_t prevBudget = httpReadBudgetMs;
  httpReadBudgetMs = 2500;
  char body[220];
  int n = snprintf(body, sizeof(body),
                   "{\"ok\":true,\"name\":\"Chuwi\",\"ip\":\"192.168.4.1\","
                   "\"ap\":true,\"stations\":%u}",
                   (unsigned)WiFi.softAPgetStationNum());
  if (n < 0) n = 0;
  struct MemCtx {
    const char* data;
    size_t len;
  } mem{body, (size_t)n};
  auto writeMem = [](Client& client, void* v) {
    MemCtx* m = (MemCtx*)v;
    client.write((const uint8_t*)m->data, m->len);
  };
  snprintf(path, sizeof(path), "%s/penbot/telemetry", root);
  int tel = httpExchange(url, "POST", path, "application/json", auth, mem.len, writeMem, &mem,
                         resp, sizeof(resp));
  Serial.printf("[AI] NexusLink telemetry POST %s HTTP %d\n", path, tel);
  int status = -1;
  if (tel < 200 || tel >= 500) {
    snprintf(path, sizeof(path), "%s/models", root);
    status = httpExchange(url, "GET", path, "application/json", auth, 0, nullptr, nullptr,
                          resp, sizeof(resp));
    Serial.printf("[AI] NexusLink handshake GET %s HTTP %d\n", path, status);
  }
  httpReadBudgetMs = prevBudget;
  const bool reached = (status >= 200 && status < 500) || (tel >= 200 && tel < 500);
  if (reached) aiSetPhase("listen", "", "phone linked");
  return reached;
}

// True when the check is finished (reached the provider, or there is no key to try).
// False when the house link was not ready, so the caller should try again.
bool probeSavedAi() {
  AiSettings peek;
  lockAi();
  peek = globalAiSettings;
  unlockAi();
  // Prefer cloud providers for boot/link checks — NexusLink is not the default path.
  if (preferCloudOverNexusLink(&peek, true)) {
    lockAi();
    peek = globalAiSettings;
    unlockAi();
  } else {
    // Keep runtime copy in sync even when already cloud.
    lockAi();
    peek = globalAiSettings;
    unlockAi();
  }
  if (isNexusLinkProvider(peek.provider)) {
    if (!nexusLinkReachable()) return false;
    return nexusHandshakeAndTelemetry();
  }
  // Cloud path: lightweight readiness only. Full HTTPS model probes at boot were
  // stacking TLS + display + SoftAP and brownout-rebooting the pack; real chat/STT
  // validates the key on first utterance instead.
  if (!houseWifiUp()) return false;
  prepareCloudRoute();
  AiSettings cfg;
  lockAi();
  cfg = globalAiSettings;
  pinGemini(&cfg);
  if (geminiKey(cfg.apiKey) || sameText(cfg.provider, "gemini")) {
    strlcpy(globalAiSettings.provider, "gemini", sizeof(globalAiSettings.provider));
    strlcpy(globalAiSettings.model, cfg.model[0] ? cfg.model : "gemini-flash-latest",
            sizeof(globalAiSettings.model));
    strlcpy(globalAiSettings.baseUrl, "https://generativelanguage.googleapis.com",
            sizeof(globalAiSettings.baseUrl));
    strlcpy(cfg.provider, globalAiSettings.provider, sizeof(cfg.provider));
    strlcpy(cfg.model, globalAiSettings.model, sizeof(cfg.model));
    strlcpy(cfg.baseUrl, globalAiSettings.baseUrl, sizeof(cfg.baseUrl));
    globalAiSettings.listen = true;
  }
  const bool hasKey = cfg.apiKey[0] != 0 || sameText(cfg.provider, "ollama");
  unlockAi();
  Serial.printf("[AI] Boot check light  %s  model %s  wifi %s  rssi %d  key %s\n", cfg.provider,
                cfg.model, WiFi.localIP().toString().c_str(), WiFi.RSSI(),
                hasKey ? "yes" : "no");
  if (!hasKey) {
    Serial.println("[AI] Boot check: no API key — mic armed for local cmds only.");
  }
  aiSetPhase("listen", "", "");
  bool done = true;
  return done;
}

void TaskAiVoice(void* /*arg*/) {
  vTaskDelay(pdMS_TO_TICKS(500));

  // Capture cap: 6.2s covers speech + 1.5s trailing silence in PSRAM.
  constexpr size_t kMax = 16000 * 62 / 10;  // ~6.2 s hard cap
  constexpr size_t kPre = 4000;             // ~0.25 s pre-roll
  int16_t* rec = (int16_t*)ps_malloc(kMax * sizeof(int16_t));
  int16_t* pre = (int16_t*)ps_malloc(kPre * sizeof(int16_t));
  if (!rec) rec = (int16_t*)malloc(kMax * sizeof(int16_t));
  if (!pre) pre = (int16_t*)malloc(kPre * sizeof(int16_t));
  if (!rec || !pre) {
    Serial.println("[AI] No buffer for microphone.");
    aiSetPhase("error", "", "");
    vTaskDelete(nullptr);
    return;
  }
  clearConvo();  // never resume a chat across reboot / task start

  size_t prePos = 0, preFilled = 0;
  bool capturing = false;
  bool forced = false;
  size_t recN = 0, silenceN = 0, voiceN = 0, voiceRun = 0;
  uint32_t captureStart = 0;
  uint32_t nextListenMs = millis() + 600;
  uint32_t holdTick = 0;
  penbotMicKeepFull(false);
  aiSetPhase("listen", "", "");

  size_t quietRun = 0;
  uint32_t nextMicLogMs = millis() + 5000;
  for (;;) {
    // Face-driven cues (touch / cliff / pickup / sleep snore) are queued by
    // Core 1 and played here so the amp always has a single owner.
    penbotServiceEmotionCues();
    gDiagLoopBeatMs = millis();
#if PENBOT_VOICE_DIAG
    {
      // Speaker check that needs no internet: built-in "Hello" clip, once.
      static bool diagHelloDone = false;
      if (!diagHelloDone && millis() > 6000u) {
        diagHelloDone = true;
        gDiagStage = "SPEAKER TEST";
        Serial.println("[Diag] Playing built-in speaker test clip.");
        penbotPlayClearVoiceTest();
        gDiagStage = "LISTENING";
        nextListenMs = millis() + 600;
      }
    }
#endif
    if (listenArmMs == 0 && aiChatReachable() && !linkCheckReq) {
      listenArmMs = millis() + 1500;
      nextListenMs = listenArmMs;
      Serial.println("[AI] Mic armed (house Wi-Fi up) — wake listening in 1.5s");
    }
    if (inConvo && !capturing && !penbotEarBusy() && !listenNowFlag &&
        (int32_t)(millis() - convoUntil) >= 0) {
      clearConvo();
      aiSetPhase("listen", nullptr, nullptr);
    }
    if (!capturing && (int32_t)(millis() - nextMicLogMs) >= 0) {
      nextMicLogMs = millis() + 5000;
      bool listenOn = false;
      lockAi();
      listenOn = globalAiSettings.listen;
      unlockAi();
      Serial.printf("[Mic] voiced=%d listen=%d earBusy=%d env=%.0f floor=%.0f\n",
                    penbotMicVoiced() ? 1 : 0, listenOn ? 1 : 0, penbotEarBusy() ? 1 : 0,
                    penbotMicEnv(), penbotMicFloor());
    }
    // Prioritize WebSocket / NexusLink commands immediately — even over idle mic capture.
    if (localHeardFlag) {
      if (capturing) {
        capturing = false;
        forced = false;
        penbotMicKeepFull(false);
        penbotClearVoiceTurnLock();
      }
      localHeardFlag = false;
      char phrase[120];
      lockAi();
      strlcpy(phrase, localHeardBuf, sizeof(phrase));
      localHeardBuf[0] = 0;
      unlockAi();
      cleanSpeech(phrase);
      if (phrase[0]) {
        strlcpy(heard_, phrase, sizeof(heard_));
        const bool nameInHeard = mentionsBotName(phrase);
        const int heardWords = countWords(phrase);
        const bool sessionOk = nameInHeard || inConvo;
        Serial.printf("[CMD] Injected heard=\"%s\"\n", phrase);
        if (tryLocalSystemCommand(phrase, sessionOk)) {
          bumpConvo();
          appendHistory("user", phrase);
          appendHistory("bot", "(local)");
        } else if (nameInHeard && onlyWakeOrFiller(phrase)) {
          penbotMarkVoiceTurnLock(30000u);
          penbotMarkEarBusy(15000u);
          bumpConvo();
          gDiagStage = "SPEAKING";
          talkSay("yes");
          penbotClearEarBusy();
          penbotMarkVoiceTurnLock(25000u);
          penbotSetEmotion(EMOTION_IDLE);
          aiSetPhase("record", phrase, "yes");
          gDiagStage = "RECORDING";
          listenNowFlag = true;
          nextListenMs = millis() + 300;
        } else {
          const bool wantChat =
              (nameInHeard && heardWords >= 2 && !onlyWakeOrFiller(phrase)) ||
              (inConvo && phrase[0] && heardWords >= 1 && heardWords <= 8);
          if (wantChat) {
            char spoken[160];
            penbotMarkVoiceTurnLock(25000u);
            penbotMarkEarBusy(25000u);
            gDiagStage = "THINKING";
            EyeEmotion emo = answerCloudText(phrase, spoken, sizeof(spoken));
            cleanSpeech(spoken);
            const bool hardFail = sameText(spoken, "sorry") || sameText(spoken, "busy") ||
                                  sameText(spoken, "what") || sameText(spoken, "no wifi") ||
                                  sameText(spoken, "set a key") || sameText(spoken, "no phone") ||
                                  sameText(spoken, "Phone provider is unavailable") ||
                                  sameText(spoken, "AI provider is unavailable") ||
                                  sameText(spoken, "AI provider is not configured") ||
                                  sameText(spoken, "AI providers failed") ||
                                  strstr(spoken, "cloud busy") != nullptr ||
                                  strstr(spoken, "invalid responses") != nullptr;
            if (hardFail || !spoken[0]) {
              gDiagStage = "SPEAKING";
              if (spoken[0])
                talkSay(spoken);
              else
                talkSay("cloud busy try again");
              penbotSetEmotion(EMOTION_IDLE);
              aiSetPhase("listen", phrase, spoken[0] ? spoken : nullptr);
            } else {
              bumpConvo();
              appendHistory("user", phrase);
              appendHistory("bot", spoken);
              aiSetPhase("speak", phrase, spoken);
              gDiagStage = "SPEAKING";
              talkSayReply(spoken);
              if (emo != EMOTION_IDLE && emo != EMOTION_THINKING) {
                penbotSetEmotion(emo);
              } else {
                penbotSetEmotion(EMOTION_IDLE);
              }
              aiSetPhase("listen", phrase, spoken);
            }
            penbotClearVoiceTurnLock();
            penbotClearEarBusy();
            gDiagStage = "LISTENING";
            aiRotateApiKeys();  // AI turn done → next Gemini/Groq key
          } else {
            Serial.println("[CMD] Injected phrase: say wake name + command/chat");
            aiSetPhase("listen", phrase, nullptr);
          }
        }
      }
      penbotMicFlush();
      preFilled = 0;
      prePos = 0;
      nextListenMs = millis() + 400;
      continue;
    }

    SayJob job;
    if (!capturing && sayQ && xQueueReceive(sayQ, &job, 0) == pdTRUE) {
      speakJob(job);
      capturing = false;
      forced = false;
      voiceRun = 0;
      quietRun = 0;
      penbotMicFlush();
      preFilled = 0;
      prePos = 0;
      // penbotEarBusy() already covers playback — re-arm the mic right away.
      nextListenMs = millis() + 400;
      continue;
    }
    if (voiceTestReq) {
      voiceTestReq = false;
      capturing = false;
      aiSetPhase("play", "voice test", "hello");
      penbotPlayClearVoiceTest();
      penbotMicFlush();
      preFilled = 0;
      prePos = 0;
      nextListenMs = millis() + 400;
      aiSetPhase("listen", nullptr, nullptr);
      continue;
    }
    {
      // Only when NexusLink is the active provider (never while cloud is preferred).
      static uint32_t nextNexusBeatMs = 0;
      bool nexusActive = false;
      lockAi();
      nexusActive = isNexusLinkProvider(globalAiSettings.provider);
      unlockAi();
      if (nexusActive && !capturing && !localHeardFlag && nexusLinkReachable() &&
          (nextNexusBeatMs == 0 || (int32_t)(millis() - nextNexusBeatMs) >= 0)) {
        nextNexusBeatMs = millis() + 60000;
        nexusHandshakeAndTelemetry();
      }
    }
    if (linkCheckReq && !aiChatReachable() &&
        (int32_t)(millis() - linkCheckNextMs) >= 20000) {
      linkCheckReq = false;
      listenArmMs = millis() + 2000;
      Serial.println("[AI] Boot check skipped — no house Wi-Fi yet; voice stays local.");
    }
    if (linkCheckReq && !capturing && !localHeardFlag && aiChatReachable() &&
        (int32_t)(millis() - linkCheckNextMs) >= 0) {
      // Internal connectivity only — no think face / no voice chat.
      aiSetPhase("listen", "", "");
      const bool doneOk = probeSavedAi();
      if (doneOk || ++linkCheckTries >= 3) {
        linkCheckReq = false;
        linkCheckTries = 0;
        // Light cloud check — arm mic quickly so voice works soon after STA up.
        listenArmMs = millis() + 2000;
        nextListenMs = listenArmMs;
        voiceRun = 0;
        quietRun = 0;
        clearConvo();
        if (!doneOk) Serial.println("[AI] Boot check stopped after 3 tries.");
        Serial.println("[AI] Boot check done — wake listening arms in 2s (name only).");
      } else {
        linkCheckNextMs = millis() + 2500;
        Serial.printf("[AI] Boot check retry %u\n", linkCheckTries);
      }
    }

    if (listenNowFlag && !capturing && !linkCheckReq &&
        listenArmMs != 0 && (int32_t)(millis() - listenArmMs) >= 0 &&
        (int32_t)(millis() - nextListenMs) >= 0 &&
        !penbotAudioHold() &&
        (!penbotMotorsActive() || penbotVoiceSessionHold())) {
      listenNowFlag = false;
      capturing = true;
      forced = true;
      penbotMicKeepFull(true);
      penbotRequestListenHold();
      penbotMarkVoiceTurnLock(25000u);
      recN = 0;
      silenceN = 0;
      voiceN = 0;
      captureStart = millis();
      aiSetPhase("record", nullptr, nullptr);
      gDiagStage = "RECORDING";
      Serial.println("[AI] Listen now.");
    } else if (listenNowFlag && (linkCheckReq || listenArmMs == 0 ||
                                 (int32_t)(millis() - listenArmMs) < 0)) {
      listenNowFlag = false;  // ignore forced listen during boot
    }

    int16_t chunk[256];
    size_t n = penbotMicPull(chunk, 256);
    if (n == 0) {
      vTaskDelay(pdMS_TO_TICKS(2));
      continue;
    }
    bool voiced = penbotMicVoiced();
    // Mic heartbeat: env near 0 forever = capture path dead (I2S/pin/power),
    // env tracking speech = the mic is fine and the gate is the problem.
    {
      static uint32_t lastMicLogMs = 0;
      if (millis() - lastMicLogMs >= 3000u) {
        lastMicLogMs = millis();
        Serial.printf("[Mic] env=%.0f floor=%.0f voiced=%d armed=%d wifi=%d\n",
                      penbotMicEnv(), penbotMicFloor(), voiced ? 1 : 0,
                      (listenArmMs != 0 && (int32_t)(millis() - listenArmMs) >= 0) ? 1 : 0,
                      houseWifiUp() ? 1 : 0);
      }
    }
    bool allow = (int32_t)(millis() - nextListenMs) >= 0;
    // Keep idle wheel/neck moves parked for the whole capture (wake name
    // included) so a random fidget cannot abort the clip mid-word.
    if (capturing && (int32_t)(millis() - holdTick) >= 700) {
      holdTick = millis();
      penbotRequestListenHold();
      if (inConvo || forced) penbotMarkVoiceTurnLock(25000u);
    }
    bool listening = false;
    lockAi();
    listening = globalAiSettings.listen;
    const bool haveKey = globalAiSettings.apiKey[0] != 0;
    unlockAi();
#if PENBOT_VOICE_DIAG
    listening = true;  // diagnostic build always listens
#else
    // Main firmware: same wake/chat path as the working diag build when a
    // key is saved. Mic still stays off while wheels/neck/amp own the rail.
    if (haveKey) listening = true;
#endif

    if (!capturing) {
      // Mic only records voice for commands when house Wi-Fi is online (or
      // when explicitly triggered via double-tap / dashboard Listen).
      // Never record while offline, while wheels/servo move, or while amp owns rail.
      // Check busy gates BEFORE writing pre[] so motor/speaker audio never leaks into pre-roll.
      const bool micArmed = !linkCheckReq && listenArmMs != 0 && (int32_t)(millis() - listenArmMs) >= 0;
      gDiagMicArmed = micArmed && listening && houseWifiUp();
      // Always-listen for the wake name. Skip only while wheels/servo actually
      // run (no rail overlap) — a live conversation parks them instead.
      const bool motionBusy =
          penbotMotorsActive() && !penbotVoiceSessionHold() && !inConvo;
      if (!allow || !listening || !houseWifiUp() || !micArmed || penbotEarBusy() ||
          motionBusy || penbotAudioHold() || penbotCueHold()) {
        voiceRun = 0;
        quietRun = 0;
        preFilled = 0;
        prePos = 0;
        continue;
      }
      for (size_t i = 0; i < n; i++) {
        pre[prePos] = chunk[i];
        prePos = (prePos + 1) % kPre;
        if (preFilled < kPre) preFilled++;
      }
      // Voice, not hiss/static/hum: loud enough AND human speech zero-crossing band.
      int chunkZc = 0;
      for (size_t i = 1; i < n; i++) {
        if ((chunk[i - 1] >= 0) != (chunk[i] >= 0)) chunkZc++;
      }
      const float zcrRate = (n > 1) ? ((float)chunkZc / (float)n) : 1.0f;
      const bool speechLike = voiced && zcrRate >= 0.02f && zcrRate <= 0.34f;
      if (speechLike) {
        voiceRun += n;
        quietRun = 0;
      } else {
        quietRun += n;
        if (quietRun > 16000 / 8) voiceRun = 0;
      }
      // After a real wake, park idle fidget so the command isn't cut. Do not
      // hold the drivetrain while still hunting for the name — that froze web RC.
      if (inConvo && voiceRun >= 1600 &&
          (int32_t)(millis() - holdTick) >= 700) {
        holdTick = millis();
        penbotRequestListenHold();
      }
      // Idle wake: ~0.16 s of speech-like sound; in-session ~0.12 s.
      const size_t startNeed = inConvo ? (16000 * 12 / 100) : (16000 * 16 / 100);
      if (voiceRun >= startNeed) {
        capturing = true;
        forced = false;
        quietRun = 0;
        penbotMicKeepFull(true);
        if (inConvo) {
          penbotRequestListenHold();
          penbotMarkVoiceTurnLock(25000u);
          penbotMarkVoiceSession((uint32_t)VOICE_SESSION_MS + 8000u);
        }
        holdTick = millis();
        recN = 0;
        silenceN = 0;
        captureStart = millis();
        size_t start = (preFilled < kPre) ? 0 : prePos;
        for (size_t i = 0; i < preFilled && recN < kMax; i++) {
          rec[recN++] = pre[(start + i) % kPre];
        }
        voiceN = (voiceRun < preFilled) ? voiceRun : preFilled;
        // Stay LISTENING during idle wake-word check; only show RECORDING once
        // already in an active conversation (follow-up or post-"yes").
        if (inConvo) {
          aiSetPhase("record", nullptr, nullptr);
          gDiagStage = "RECORDING";
        }
        Serial.println("[AI] Speech started.");
      }
      continue;
    }

    // Idle wake: drop the clip if wheels/neck/amp take the rail (web/danger
    // keep working). After a confirmed wake, only amp/cue abort the command.
    if (penbotAudioHold() || penbotCueHold() ||
        (!inConvo && !forced && penbotMotorsActive())) {
      capturing = false;
      forced = false;
      penbotMicKeepFull(false);
      penbotClearVoiceTurnLock();
      voiceRun = 0;
      quietRun = 0;
      recN = 0;
      preFilled = 0;
      prePos = 0;
      continue;
    }
    for (size_t i = 0; i < n && recN < kMax; i++) rec[recN++] = chunk[i];
    // Same speech-like gate as arming: brief VAD dips mid-word must not count
    // as end-of-utterance silence (that was cutting commands in half).
    {
      int chunkZc = 0;
      for (size_t i = 1; i < n; i++) {
        if ((chunk[i - 1] >= 0) != (chunk[i] >= 0)) chunkZc++;
      }
      const float zcrRate = (n > 1) ? ((float)chunkZc / (float)n) : 1.0f;
      const bool speechLike = voiced && zcrRate >= 0.02f && zcrRate <= 0.35f;
      if (speechLike) {
        silenceN = 0;
        voiceN += n;
      } else {
        silenceN += n;
      }
    }
    // Idle wake: snappy 0.65 s min / 0.45 s silence / 3.0 s cap.
    // Command / follow-up: wait 1.5 s of silence after speech (6.0 s hard cap).
    const uint32_t capMs = millis() - captureStart;
    const bool cmdCapture = inConvo || forced;
    const bool enoughVoice =
        voiceN >= (size_t)(cmdCapture ? (16000 * 25 / 100) : (16000 * 18 / 100));
    const uint32_t minCapMs = cmdCapture ? 800u : 650u;
    const size_t silenceEnd =
        (size_t)(cmdCapture ? (16000 * 15 / 10) : (16000 * 45 / 100));
    const uint32_t hardCapMs = cmdCapture ? 6000u : 3000u;
    bool ended = recN >= kMax || capMs > hardCapMs ||
                 (enoughVoice && capMs >= minCapMs && silenceN >= silenceEnd);
    if (forced && !enoughVoice && capMs > 4500u) ended = true;
    if (!ended) continue;

    const bool wasForced = forced;
    capturing = false;
    forced = false;
    penbotMicKeepFull(false);
    voiceRun = 0;
    preFilled = 0;
    prePos = 0;
    // Keep UI in LISTENING during background idle wake-word check; only move
    // to BUSY/TRANSCRIBING + hardware lock for confirmed command recordings.
    if (inConvo || wasForced) {
      gDiagStage = "BUSY";
      penbotMarkVoiceTurnLock(25000u);
      penbotMarkEarBusy(15000);
      penbotMarkVoiceSession(20000);
    }
    // Trim the quiet tail (keep 0.35 s): long silence makes speech-to-text
    // invent words.
    if (silenceN > 5600 && recN > silenceN - 5600) recN -= silenceN - 5600;
    // Judge the clip on its loud frames only, so trailing quiet does not
    // dilute real speech or let background hiss set the score.
    constexpr size_t kFrame = 256;
    int32_t frameMax = 0;
    for (size_t f = 0; f + kFrame <= recN; f += kFrame) {
      int32_t sum = 0;
      for (size_t i = f; i < f + kFrame; i++) sum += abs((int)rec[i]);
      if (sum > frameMax) frameMax = sum;
    }
    int64_t acc = 0;
    int zc = 0;
    size_t used = 0;
    int16_t peak = 0;
    for (size_t f = 0; f + kFrame <= recN; f += kFrame) {
      int32_t sum = 0;
      for (size_t i = f; i < f + kFrame; i++) sum += abs((int)rec[i]);
      if (sum * 100 < frameMax * 35) continue;
      for (size_t i = f; i < f + kFrame; i++) {
        int16_t s = rec[i];
        acc += (int32_t)s * (int32_t)s;
        if (s < 0) s = (int16_t)-s;
        if (s > peak) peak = s;
        if (i > f && ((rec[i - 1] >= 0) != (rec[i] >= 0))) zc++;
      }
      used += kFrame;
    }
    float rms = used ? sqrtf((float)(acc / (int64_t)used)) : 0;
    float zcr = used ? (float)zc / (float)used : 1.0f;
    float crest = (rms > 1.0f) ? ((float)peak / rms) : 0.0f;
    Serial.printf("[AI] Clip %u samples  voice %u  used %u  rms %.0f  zcr %.2f  crest %.1f\n",
                  (unsigned)recN, (unsigned)voiceN, (unsigned)used, rms, zcr, crest);
    gDiagClips = gDiagClips + 1;
    // Drop hiss/static AND DC steps / sharp electrical spikes (low ZCR / high crest).
    if (rms < 70.0f || zcr < 0.02f || zcr > 0.35f || used < 1536 ||
        (crest > 7.5f && voiceN < (16000 * 40 / 100)) ||
        (voiceN < 16000 / 10 && rms < 110.0f)) {
      Serial.printf("[AI] Clip ignored (noise/glitch) voice=%u used=%u rms=%.0f zcr=%.2f crest=%.1f\n",
                    (unsigned)voiceN, (unsigned)used, rms, zcr, crest);
      penbotClearVoiceTurnLock();
      penbotClearEarBusy();
      penbotMicFlush();
      if (inConvo)
        bumpConvo();
      else
        penbotClearVoiceSession();
      aiSetPhase("listen", nullptr, nullptr);
      gDiagStage = "LISTENING";
      nextListenMs = millis() + 400;
      continue;
    }
    // Idle wake needs a real spoken name, not static that Whisper turns into "Chewy".
    if (!inConvo && !wasForced && (voiceN < (16000 * 14 / 100) || rms < 70.0f)) {
      Serial.printf("[AI] Wake ignored (too thin) voice=%u rms=%.0f — say the name clearly\n",
                    (unsigned)voiceN, rms);
      penbotClearVoiceTurnLock();
      penbotClearEarBusy();
      penbotMicFlush();
      if (!inConvo) penbotClearVoiceSession();
      aiSetPhase("listen", nullptr, nullptr);
      gDiagStage = "LISTENING";
      nextListenMs = millis() + 350;
      continue;
    }

    // --- Pipeline: STT → local system commands → (optional) AI chat only. ---
    // Lock drivetrain/neck/cues across TRANSCRIBING → THINKING → SPEAKING for
    // confirmed sessions; idle wake checks stay LISTENING until Chuwi matches.
    char heardBuf[120];
    if (inConvo || wasForced) {
      penbotMarkVoiceTurnLock(25000u);
      penbotMarkEarBusy(25000u);
      gDiagStage = "TRANSCRIBING";
    }
    const bool sttOk = sttTranscribe(rec, recN, heardBuf, sizeof(heardBuf), inConvo || wasForced);
#if PENBOT_VOICE_DIAG
    // Same wake-name + AI chat path as normal firmware; screen shows transcript.
    if (!sttOk)
      strlcpy(gDiagHeard, "(speech detected, no transcript)", sizeof(gDiagHeard));
    else
      strlcpy(gDiagHeard, heardBuf, sizeof(gDiagHeard));
#endif
    if (!sttOk) {
      Serial.println("[CMD] No transcript — AI chat not consulted");
      if (strstr(gDiagStt, "429") || strstr(gDiagStt, "401") || strstr(gDiagStt, "403")) {
        aiRotateApiKeys();
      }
      penbotClearVoiceTurnLock();
      penbotClearEarBusy();
      penbotMicFlush();
      gDiagStage = "LISTENING";
      if (inConvo) {
        bumpConvo();
        penbotSetEmotion(EMOTION_IDLE);
        aiSetPhase("listen", nullptr, nullptr);
        nextListenMs = millis() + 400;
      } else {
        penbotClearVoiceSession();
        penbotSetEmotion(EMOTION_IDLE);
        aiSetPhase("listen", nullptr, nullptr);
        nextListenMs = millis() + 500;
      }
      continue;
    }
    if (inConvo || wasForced) gDiagStage = "THINKING";

    const bool nameInHeard = mentionsBotName(heardBuf);
    const int heardWords = countWords(heardBuf);
    const bool sessionOk = nameInHeard || inConvo;
    snprintf(gDiagHeard, sizeof(gDiagHeard), "%.48s%s", heardBuf,
             nameInHeard ? " [name ok]" : " [no name]");

    // 1) Direct system commands (require wake name or open conversation).
    if (tryLocalSystemCommand(heardBuf, sessionOk)) {
      strlcpy(heard_, heardBuf, sizeof(heard_));
      aiSetPhase("think", heard_, nullptr);
      bumpConvo();
      appendHistory("user", heard_);
      appendHistory("bot", "(local)");
      penbotClearVoiceTurnLock();
      penbotClearEarBusy();
      penbotMicFlush();
      aiRotateApiKeys();  // Voice command done → next Gemini/Groq key
      gDiagStage = "LISTENING";
      nextListenMs = millis() + 400;
      continue;
    }

    // 2) Name-only wake — say "yes", then force-record the command.
    if (nameInHeard && onlyWakeOrFiller(heardBuf)) {
      if (voiceN < (16000 * 14 / 100) || rms < 70.0f || zcr < 0.02f || zcr > 0.35f ||
          used < 1536) {
        Serial.printf("[CMD] Name-only ignored (weak/glitch clip) rms=%.0f zcr=%.2f\n", rms,
                      zcr);
        penbotClearVoiceTurnLock();
        penbotClearEarBusy();
        penbotClearVoiceSession();
        penbotMicFlush();
        aiSetPhase("listen", nullptr, nullptr);
        gDiagStage = "LISTENING";
        nextListenMs = millis() + 400;
        continue;
      }
      strlcpy(heard_, heardBuf, sizeof(heard_));
      // Lock hardware across "yes" AND keep locked into RECORDING (until 1.5s silence
      // -> TRANSCRIBING -> THINKING -> SPEAKING finishes).
      penbotMarkVoiceTurnLock(30000u);
      penbotMarkEarBusy(15000);
      bumpConvo();
      penbotSetEmotion(EMOTION_HAPPY);
      gDiagStage = "SPEAKING";
      vTaskDelay(pdMS_TO_TICKS(60));  // let Core 1 park wheels/neck before amp
      talkSay("yes");
      penbotClearEarBusy();
      penbotMarkVoiceTurnLock(25000u);
      penbotMicFlush();
      penbotSetEmotion(EMOTION_IDLE);
      aiSetPhase("record", heard_, "yes");
      Serial.printf("[CMD] Name wake — yes, then record (1.5s end silence, session %ums)\n",
                    (unsigned)VOICE_SESSION_MS);
      gDiagStage = "RECORDING";
      listenNowFlag = true;
      nextListenMs = millis() + 300;
      continue;
    }

    // 3) AI chat for real conversation after name / follow-up in the open window.
    const bool wantChat =
        (nameInHeard && heardWords >= 2 && !onlyWakeOrFiller(heardBuf)) ||
        (inConvo && heardBuf[0] && heardWords >= 1 && heardWords <= 12);
    if (!wantChat) {
      // Do NOT broadcast non-command speech over WebSocket or store in heard_.
      Serial.printf("[CMD] Ignored non-command speech (wake=\"%s\")\n", PENBOT_WAKE_NAME);
      penbotClearVoiceTurnLock();
      penbotClearEarBusy();
      penbotMicFlush();
      if (inConvo)
        bumpConvo();
      else
        penbotClearVoiceSession();
      penbotSetEmotion(EMOTION_IDLE);
      aiSetPhase("listen", nullptr, nullptr);
      gDiagStage = "LISTENING";
      nextListenMs = millis() + 400;
      continue;
    }

    strlcpy(heard_, heardBuf, sizeof(heard_));
    penbotMarkVoiceTurnLock(25000u);
    penbotMarkEarBusy(25000u);
    gDiagStage = "THINKING";
    aiSetPhase("think", heard_, nullptr);
    Serial.printf("[CMD] heard=\"%s\"\n", heard_);

    // Text chat — cloud when online; local witty lines when offline.
    char spoken[160];
    EyeEmotion emo = EMOTION_HAPPY;
    if (!aiChatReachable()) {
      static const char* kOffline[] = {
          "wifi is nap time but i still hear you",
          "offline mode. want me to roll",
          "no cloud. still chuwi",
          "ask me to move or tell time",
          "here is a joke. i have too many tabs open in my head",
          "trivia. your desk is my universe",
          "hi. say chuwi go forward"};
      strlcpy(spoken, kOffline[esp_random() % (sizeof(kOffline) / sizeof(kOffline[0]))],
              sizeof(spoken));
      Serial.println("[AI] Offline local reply (no internet)");
    } else {
      emo = answerCloudText(heard_, spoken, sizeof(spoken));
      cleanSpeech(spoken);
      const bool hardFail = sameText(spoken, "sorry") || sameText(spoken, "busy") ||
                            sameText(spoken, "what") || sameText(spoken, "no wifi") ||
                            sameText(spoken, "set a key") || sameText(spoken, "no phone") ||
                            sameText(spoken, "Phone provider is unavailable") ||
                            sameText(spoken, "AI provider is unavailable") ||
                            sameText(spoken, "AI provider is not configured") ||
                            sameText(spoken, "AI providers failed") ||
                            strstr(spoken, "cloud busy") != nullptr ||
                            strstr(spoken, "invalid responses") != nullptr;
      if (hardFail || !spoken[0]) {
        Serial.printf("[AI] Chat failed reply=\"%s\"\n", spoken);
        penbotSetEmotion(EMOTION_IDLE);
        // Speak the real short reason (e.g. "cloud busy try again") instead of
        // always collapsing to a bare "busy".
        if (spoken[0])
          talkSay(spoken);
        else
          talkSay("cloud busy try again");
        bumpConvo();
        penbotClearVoiceTurnLock();
        penbotClearEarBusy();
        penbotMicFlush();
        aiSetPhase("listen", heard_, spoken[0] ? spoken : nullptr);
        aiRotateApiKeys();  // Voice turn done → next Gemini/Groq key
        gDiagStage = "LISTENING";
        nextListenMs = millis() + 400;
        continue;
      }
    }
    bumpConvo();
    appendHistory("user", heard_);
    appendHistory("bot", spoken);
    aiSetPhase("speak", heard_, spoken);
    gDiagStage = "SPEAKING";
    talkSayReply(spoken);
#if PENBOT_VOICE_DIAG
    Serial.printf("[Diag] Voice chat reply: \"%s\" | %s\n", spoken, gDiagTts);
#endif
    if (emo != EMOTION_IDLE && emo != EMOTION_THINKING) {
      penbotSetEmotion(emo);
    } else {
      penbotSetEmotion(EMOTION_IDLE);
    }
    bumpConvo();
    penbotClearVoiceTurnLock();
    penbotClearEarBusy();
    penbotMicFlush();
    aiSetPhase("listen", heard_, spoken);
    aiRotateApiKeys();  // Voice turn done → next Gemini/Groq key
    Serial.printf("[AI] Chat reply heard=\"%s\"\n", heard_);
    // 5 s silence window for a follow-up (no wake name). Motion stays locked.
    gDiagStage = "LISTENING";
    nextListenMs = millis() + 400;
  }
}

int b64Val(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

size_t b64Decode(const char* src, size_t srcLen, uint8_t* dst, size_t dstMax) {
  size_t o = 0;
  int val = 0, valb = -8;
  for (size_t i = 0; i < srcLen; i++) {
    char c = src[i];
    if (c == '"' || c == '=' || c == 0) break;
    if (c == '\n' || c == '\r' || c == ' ' || c == '\\') continue;
    int d = b64Val(c);
    if (d < 0) continue;
    val = (val << 6) + d;
    valb += 6;
    if (valb >= 0) {
      if (o >= dstMax) break;
      dst[o++] = (uint8_t)((val >> valb) & 0xFF);
      valb -= 8;
    }
  }
  return o;
}

// ---------------------------------------------------------------------------
// Cloud TTS — the only voice engine. Three providers cover every brain:
//   Gemini native TTS (base64 PCM in JSON),
//   Groq PlayAI / Orpheus (binary WAV),
//   any OpenAI-compatible /audio/speech endpoint (OpenAI, FreeLLMAPI,
//   Copilot relay, custom relays).
// Providers with no TTS API (Anthropic, DeepSeek, Ollama, Azure Foundry) fall
// through to the next saved key; if none answers, the robot stays silent.
// There is no on-chip synthesizer anymore.
// ---------------------------------------------------------------------------

enum TtsEngine { TTS_NONE = -1, TTS_GEMINI = 0, TTS_GROQ = 1, TTS_OPENAI = 2 };

struct TtsPick {
  int engine;
  char key[160];
  char baseUrl[96];
};

// Sticky: once a model ID answers, talk to it first next time.
static int8_t gGeminiTtsModelIdx = 0;
// Sticky: engine that actually produced audio last turn.
static int8_t gTtsWinner = TTS_NONE;
// Back off after a hard failure instead of paying for it on every reply.
static uint32_t gCloudTtsDownUntil = 0;

// Only the documented speech model IDs. `gemini-2.5-flash-tts` (no "preview")
// is not a real model and returns 404.
static const char* const kGeminiTtsModels[] = {"gemini-2.5-flash-preview-tts",
                                               "gemini-2.5-pro-preview-tts"};
// Sticky: Gemini speech returned 404 for this key — skip it for the rest of
// the boot and use Groq/OpenAI for voice while Gemini stays the chat brain.
static bool gGeminiTtsUnavailable = false;

// Dashboard voice presets 1..5 pick the persona on every engine.
// Preset 4 (the default) is Leda — the youngest, brightest Gemini voice.
static const char* geminiTtsVoice() {
  static const char* const kVoice[5] = {"Aoede", "Kore", "Callirrhoe", "Leda", "Autonoe"};
  int p = (int)globalVoiceConfig.preset;
  if (p < 1 || p > 5) p = 1;
  return kVoice[p - 1];
}

static const char* groqTtsVoice() {
  // Orpheus English voices, one per dashboard voice preset.
  static const char* const kVoice[5] = {"hannah", "autumn", "diana", "hannah", "autumn"};
  int p = (int)globalVoiceConfig.preset;
  if (p < 1 || p > 5) p = 1;
  return kVoice[p - 1];
}

static const char* openAiTtsVoice() {
  static const char* const kVoice[5] = {"nova", "shimmer", "coral", "sage", "ballad"};
  int p = (int)globalVoiceConfig.preset;
  if (p < 1 || p > 5) p = 1;
  return kVoice[p - 1];
}

// Groq/OpenAI speech endpoints take a clamp; Gemini ignores it.
static float ttsSpeed() {
  float speed = globalVoiceConfig.speed;
  if (speed < 0.75f) speed = 0.75f;
  if (speed > 1.4f) speed = 1.4f;
  return speed;
}

// Gemini has no pitch control either. A modest resample lift (coupled with the
// slower rate above) makes its adult voices read younger without chipmunking.
static float geminiPitchLift() {
  float p = globalVoiceConfig.pitch;
  if (p < 0.8f) p = 0.8f;
  if (p > 1.5f) p = 1.5f;
  float lift = 1.0f + (p - 1.0f) * 0.5f;
  if (lift < 0.97f) lift = 0.97f;
  if (lift > 1.12f) lift = 1.12f;
  return lift;
}

// Providers that expose no speech endpoint at all — skip instead of wasting a
// round trip on a guaranteed 404.
static bool providerHasTtsEndpoint(const AiSettings& cfg) {
  if (!cfg.apiKey[0]) return false;
  if (isNexusLinkProvider(cfg.provider)) return false;
  if (sameText(cfg.provider, "anthropic") || sameText(cfg.provider, "deepseek") ||
      sameText(cfg.provider, "ollama") || sameText(cfg.provider, "azurefoundry"))
    return false;
  return true;
}

static void ttsPushCandidate(TtsPick* list, size_t* n, size_t max, int engine,
                             const char* key, const char* baseUrl) {
  if (!list || !n || !key || !key[0] || *n >= max) return;
  for (size_t i = 0; i < *n; i++) {
    if (list[i].engine != engine) continue;
    if (engine != TTS_OPENAI) return;  // native engines dedupe by kind alone
    if (strcasecmp(list[i].baseUrl, baseUrl ? baseUrl : "") == 0) return;
  }
  TtsPick& p = list[*n];
  p.engine = engine;
  strlcpy(p.key, key, sizeof(p.key));
  strlcpy(p.baseUrl, baseUrl ? baseUrl : "", sizeof(p.baseUrl));
  (*n)++;
}

static void ttsPushProfile(TtsPick* list, size_t* n, size_t max, const AiSettings& cfg) {
  if (!providerHasTtsEndpoint(cfg)) return;
  if (geminiKey(cfg.apiKey)) {
    if (!gGeminiTtsUnavailable)
      ttsPushCandidate(list, n, max, TTS_GEMINI, cfg.apiKey, nullptr);
    return;
  }
  if (sameText(cfg.provider, "groq")) {
    if ((int32_t)(millis() - groqTtsCoolUntil) >= 0)
      ttsPushCandidate(list, n, max, TTS_GROQ, cfg.apiKey, nullptr);
    return;
  }
  // Everything else that still looks OpenAI-shaped is tried as /audio/speech.
  if (cfg.baseUrl[0]) ttsPushCandidate(list, n, max, TTS_OPENAI, cfg.apiKey, cfg.baseUrl);
}

// Ordered engines: the brain in use first (when it can speak), then any other
// saved key. Gemini chat can stay active while Groq supplies the voice after
// Gemini speech returns 404 for this API key.
static size_t ttsBuildCandidates(TtsPick* list, size_t max) {
  if (!list || max == 0) return 0;
  size_t n = 0;

  AiSettings active;
  lockAi();
  active = globalAiSettings;
  unlockAi();

  // Prefer Groq Orpheus for speech when a Groq key exists: Gemini chat can
  // stay active while voice skips a guaranteed free-tier speech 404 (~1–2 s).
  AiSettings saved = {};
  AiSettings groqFb = {};
  const bool haveGroqProfile = loadProviderProfile(&saved, "groq");
  if (haveGroqProfile) ttsPushProfile(list, &n, max, saved);
  if (!haveGroqProfile || n == 0) {
    fillSpeechFallback(&groqFb);
    if (sameText(groqFb.provider, "groq") && groqFb.apiKey[0])
      ttsPushProfile(list, &n, max, groqFb);
  }
  const size_t firstFallback = n;

  ttsPushProfile(list, &n, max, active);
  if (loadProviderProfile(&saved, "gemini")) ttsPushProfile(list, &n, max, saved);
  if (loadProviderProfile(&saved, "openai")) ttsPushProfile(list, &n, max, saved);

  // Among the fallbacks only, start with the engine that worked last time.
  if (gTtsWinner != TTS_NONE) {
    for (size_t i = firstFallback; i < n; i++) {
      if (list[i].engine != gTtsWinner) continue;
      if (i > firstFallback) {
        const TtsPick tmp = list[firstFallback];
        list[firstFallback] = list[i];
        list[i] = tmp;
      }
      break;
    }
  }
  return n;
}

// Keep a natural 1-2 sentence reply but still bound the TTS download, cutting
// at the last sentence end inside ~260 characters.
static void ttsTrimText(const char* in, char* out, size_t outLen) {
  if (!out || outLen < 2) return;
  out[0] = 0;
  if (!in || !in[0]) return;
  const size_t n = strlen(in);
  // Short spoken lines finish Orpheus sooner (~1–2 s saved on long replies).
  const size_t cap = (outLen - 1 < 140) ? (outLen - 1) : 140;
  if (n <= cap) {
    strlcpy(out, in, outLen);
    return;
  }
  size_t cut = 0;
  for (size_t i = 0; i < cap; i++) {
    const char c = in[i];
    if (c == '.' || c == '!' || c == '?') cut = i + 1;
  }
  if (cut < cap / 2) {
    cut = cap;
    while (cut > 0 && in[cut] != ' ') cut--;
    if (cut == 0) cut = cap;
  }
  memcpy(out, in, cut);
  out[cut] = 0;
}

// Locate 16-bit PCM inside a WAV (or treat the whole body as raw PCM).
// Stereo frames are folded to mono in place so L/R is not played as 2×-rate hash.
static bool ttsWavPcm(uint8_t* raw, size_t n, size_t* off, size_t* samples, int* srcHz) {
  if (!raw || n < 16) return false;
  size_t skip = 0;
  int hz = 24000;
  uint16_t ch = 1;
  if (n >= 44 && memcmp(raw, "RIFF", 4) == 0) {
    size_t i = 12;
    while (i + 8 <= n) {
      uint32_t chunkSz = 0;
      memcpy(&chunkSz, raw + i + 4, 4);
      if (memcmp(raw + i, "fmt ", 4) == 0 && chunkSz >= 16 && i + 24 <= n) {
        uint16_t nch = 0;
        memcpy(&nch, raw + i + 10, 2);
        if (nch == 1 || nch == 2) ch = nch;
        uint32_t rate = 0;
        memcpy(&rate, raw + i + 12, 4);
        if (rate >= 8000 && rate <= 48000) hz = (int)rate;
        uint16_t bits = 0;
        memcpy(&bits, raw + i + 22, 2);
        if (bits != 16) return false;
      }
      if (memcmp(raw + i, "data", 4) == 0) {
        skip = i + 8;
        break;
      }
      i += 8 + (size_t)chunkSz + (chunkSz & 1u);
    }
  }
  if (n <= skip + 8) return false;
  *off = skip;
  size_t frames = (n - skip) / (2u * (size_t)ch);
  if (ch == 2) {
    int16_t* pcm = (int16_t*)(raw + skip);
    for (size_t f = 0; f < frames; f++) {
      const int32_t m = ((int32_t)pcm[f * 2] + (int32_t)pcm[f * 2 + 1]) / 2;
      pcm[f] = (int16_t)m;
    }
  }
  *samples = frames;
  *srcHz = hz;
  return frames > 8;
}

static void ttsPlayDecoded(uint8_t* raw, size_t nbytes, int srcHz, bool fixEndian,
                           float rate = 1.0f, float pitch = 1.0f) {
  size_t off = 0, samples = 0;
  if (!ttsWavPcm(raw, nbytes, &off, &samples, &srcHz)) {
    // Audio arrived but is not playable 16-bit PCM — say so instead of
    // reporting a silent "played".
    gTtsPlayNote = -1;
    Serial.printf("[Voice] cloud TTS audio not playable (%u bytes)\n", (unsigned)nbytes);
    return;
  }
  int16_t* pcm = (int16_t*)(raw + off);
  if (fixEndian) {
    // Some Gemini TTS clips come back byte-swapped — detect and fix first.
    int peakLe = 0, peakBe = 0;
    const size_t peekN = samples < 8000 ? samples : 8000;
    for (size_t i = 0; i < peekN; i++) {
      const int a = abs((int)pcm[i]);
      if (a > peakLe) peakLe = a;
      const uint16_t u = (uint16_t)pcm[i];
      const int b = abs((int)(int16_t)((u << 8) | (u >> 8)));
      if (b > peakBe) peakBe = b;
    }
    if (peakLe < 400 && peakBe > peakLe * 4) {
      for (size_t i = 0; i < samples; i++) {
        const uint16_t u = (uint16_t)pcm[i];
        pcm[i] = (int16_t)((u << 8) | (u >> 8));
      }
    }
  }
  // Gemini ignores the speed control and masters its clips quiet. Resample to
  // honour the dashboard speed, then normalise so the volume slider is the only
  // thing that sets loudness.
  if (rate < 0.7f) rate = 0.7f;
  if (rate > 1.4f) rate = 1.4f;
  if (pitch < 0.9f) pitch = 0.9f;
  if (pitch > 1.2f) pitch = 1.2f;
  int outHz = (int)lroundf((float)srcHz * rate * pitch);
  if (outHz < 8000) outHz = 8000;
  if (outHz > 48000) outHz = 48000;
  int peak = 0;
  for (size_t i = 0; i < samples; i++) {
    const int a = abs((int)pcm[i]);
    if (a > peak) peak = a;
  }
  if (peak < 1) peak = 1;
  // Quiet Gemini clips need a lift; Groq Orpheus is already hot. Boosting a
  // loud clip to 32k then pack-peak-capping is what turned later diag voice
  // into hash (the boot Hello clip uses only 1.2× and stayed smooth).
  int gain1000 = (int)((16000LL * 1000LL) / peak);
  if (peak >= 8000) {
    if (gain1000 > 1200) gain1000 = 1200;  // same ballpark as Hello 12/10
  } else {
    if (gain1000 > 4000) gain1000 = 4000;
  }
  if (gain1000 < 250) gain1000 = 250;
  Serial.printf("[Voice] cloud TTS %u samples @ %d Hz -> %d Hz peak %d gain %d/1000\n",
                (unsigned)samples, srcHz, outHz, peak, gain1000);
  // tenths of a second sent to the speaker, and the clip's own loudness
  gTtsPlayNote = (int)((samples * 10u) / (size_t)outHz);
  gTtsPlayPeak = peak;
  penbotPlayPcm(pcm, samples, outHz, gain1000, 1000);
}

static bool geminiTtsSay(const char* text, const char* key) {
  // Gemini TTS honours natural-language style prompts. Ask for the cute,
  // childlike delivery the dashboard persona is meant to have.
  char styled[560];
  snprintf(styled, sizeof(styled),
           "Say this in a cute, cheerful, childlike robot voice, warm and playful: %s",
           text);
  char textEsc[760];
  jsonEscape(styled, textEsc, sizeof(textEsc));
  if (!textEsc[0]) return false;

  static char* resp = nullptr;
  constexpr size_t kRespMax = 360000;
  if (!resp) {
    resp = (char*)ps_malloc(kRespMax);
    if (!resp) resp = (char*)malloc(kRespMax);
  }
  if (!resp) return false;
  resp[0] = 0;

  UrlParts url{};
  strlcpy(url.host, "generativelanguage.googleapis.com", sizeof(url.host));
  url.port = 443;
  url.https = true;

  char keyHeader[220];
  snprintf(keyHeader, sizeof(keyHeader), "x-goog-api-key: %s\r\n", key);

  static char body[1600];
  const int n = snprintf(
      body, sizeof(body),
      "{\"contents\":[{\"parts\":[{\"text\":\"%s\"}]}],"
      "\"generationConfig\":{\"responseModalities\":[\"AUDIO\"],"
      "\"speechConfig\":{\"voiceConfig\":{\"prebuiltVoiceConfig\":"
      "{\"voiceName\":\"%s\"}}}}}",
      textEsc, geminiTtsVoice());
  if (n <= 0 || n >= (int)sizeof(body)) return false;

  struct MemCtx {
    const char* data;
    size_t len;
  };
  MemCtx mem{body, (size_t)n};
  auto writeMem = [](Client& client, void* v) {
    MemCtx* m = (MemCtx*)v;
    client.write((const uint8_t*)m->data, m->len);
  };

  if (gGeminiTtsUnavailable) {
    diagNote(gDiagTts, sizeof(gDiagTts),
             "gemini voice unavailable (404) — using Groq/OpenAI for speech");
    return false;
  }

  char curKey[160];
  strlcpy(curKey, key ? key : "", sizeof(curKey));
  uint8_t triedKeys = 0;

  int tries = (int)(sizeof(kGeminiTtsModels) / sizeof(kGeminiTtsModels[0]));
  if (tries > 2) tries = 2;
  int start = (gGeminiTtsModelIdx >= 0 && gGeminiTtsModelIdx < tries)
                  ? (int)gGeminiTtsModelIdx
                  : 0;
  int used = -1;
  int lastStatus = 0;
  int notFound = 0;
  for (uint8_t kTry = 0; kTry < AI_KEY_SLOTS; ++kTry) {
    resp[0] = 0;
    snprintf(keyHeader, sizeof(keyHeader), "x-goog-api-key: %s\r\n", curKey);
    used = -1;
    lastStatus = 0;
    notFound = 0;
    for (int k = 0; k < tries; k++) {
      const int idx = (start + k) % tries;
      char path[130];
      snprintf(path, sizeof(path), "/v1beta/models/%s:generateContent",
               kGeminiTtsModels[idx]);
      const int status = httpExchange(url, "POST", path, "application/json", keyHeader,
                                      mem.len, writeMem, &mem, resp, kRespMax);
      lastStatus = status;
      Serial.printf("[Voice] Gemini TTS %s HTTP %d\n", kGeminiTtsModels[idx], status);
      diagNote(gDiagTts, sizeof(gDiagTts), "gemini %s HTTP %d", kGeminiTtsModels[idx], status);
      if (status >= 200 && status < 300) {
        used = idx;
        break;
      }
      if (status == 404) {
        notFound++;
        continue;  // try the other documented model once
      }
      // Quota/auth/bad request: break inner model loop to check next key or fall back.
      break;
    }
    if (used >= 0) break;
    if (isKeyLimitStatus(lastStatus) &&
        aiAdvanceKeyOnLimit("gemini", curKey, sizeof(curKey), &triedKeys, lastStatus)) {
      continue;
    }
    break;
  }
  if (used < 0) {
    // This API key has no Gemini speech models (typical free-tier / region).
    // Skip Gemini voice for the rest of this boot so replies stay fast.
    if (notFound > 0 || lastStatus == 404) {
      gGeminiTtsUnavailable = true;
      diagNote(gDiagTts, sizeof(gDiagTts),
               "gemini voice 404 — key has no speech model; falling back");
      Serial.println(
          "[Voice] Gemini speech unavailable for this key — voice falls back to Groq/OpenAI");
    }
    return false;
  }
  gGeminiTtsModelIdx = (int8_t)used;

  int srcHz = 24000;
  const char* mimeAt = strstr(resp, "\"mimeType\"");
  if (!mimeAt) mimeAt = strstr(resp, "\"mime_type\"");
  if (mimeAt) {
    const char* rateAt = strstr(mimeAt, "rate=");
    if (rateAt) {
      const int hz = atoi(rateAt + 5);
      if (hz >= 8000 && hz <= 48000) srcHz = hz;
    }
    if (!strstr(mimeAt, "L16") && !strstr(mimeAt, "pcm") && !strstr(mimeAt, "wav") &&
        !strstr(mimeAt, "wave")) {
      Serial.println("[Voice] Gemini TTS returned compressed audio — skip.");
      return false;
    }
  }

  const char* dataAt = strstr(resp, "\"data\"");
  if (!dataAt) {
    Serial.println("[Voice] Gemini TTS JSON missing audio data.");
    return false;
  }
  const char* q = strchr(dataAt + 6, '"');
  if (!q) return false;
  q++;
  const char* qEnd = strchr(q, '"');
  if (!qEnd) return false;
  const size_t b64Len = (size_t)(qEnd - q);

  const size_t pcmMax = (b64Len / 4) * 3 + 8;
  uint8_t* raw = (uint8_t*)ps_malloc(pcmMax);
  if (!raw) raw = (uint8_t*)malloc(pcmMax);
  if (!raw) return false;
  const size_t nbytes = b64Decode(q, b64Len, raw, pcmMax);
  ttsPlayDecoded(raw, nbytes, srcHz, true, globalVoiceConfig.speed, geminiPitchLift());
  free(raw);
  return true;
}

// Shared body writer for the JSON speech endpoints.
struct TtsJsonCtx {
  const char* data;
  size_t len;
};

static void ttsWriteMem(Client& client, void* v) {
  TtsJsonCtx* m = (TtsJsonCtx*)v;
  client.write((const uint8_t*)m->data, m->len);
}

static bool groqTtsOnce(const char* text, const char* key, const char* model,
                        const char* voice, char* resp, size_t respMax, int* outStatus = nullptr) {
  // Orpheus rejects inputs over 200 characters: cut at the last word inside.
  char clipped[204];
  strlcpy(clipped, text, sizeof(clipped));
  if (strlen(text) > 200) {
    size_t cut = 200;
    while (cut > 100 && clipped[cut] != ' ') cut--;
    clipped[cut] = 0;
  }
  char inputEsc[520];
  jsonEscape(clipped, inputEsc, sizeof(inputEsc));
  if (!inputEsc[0]) return false;

  UrlParts url{};
  strlcpy(url.host, "api.groq.com", sizeof(url.host));
  url.port = 443;
  url.https = true;

  char auth[220];
  snprintf(auth, sizeof(auth), "Authorization: Bearer %s\r\n", key);

  static char body[800];
  const int n = snprintf(
      body, sizeof(body),
      // Only the fields Orpheus documents; extra ones (sample_rate, speed) are
      // a likely cause of the HTTP 400 seen on the robot.
      "{\"model\":\"%s\",\"input\":\"%s\",\"voice\":\"%s\",\"response_format\":\"wav\"}",
      model, inputEsc, voice);
  if (n <= 0 || n >= (int)sizeof(body)) return false;

  TtsJsonCtx mem{body, (size_t)n};
  resp[0] = 0;
  const int status = httpExchange(url, "POST", "/openai/v1/audio/speech",
                                  "application/json", auth, mem.len, ttsWriteMem, &mem,
                                  resp, respMax, "audio/wav");
  if (outStatus) *outStatus = status;
  Serial.printf("[Voice] Groq TTS %s HTTP %d (%u B)\n", model, status,
                (unsigned)httpLastBodyLen);
  if (status < 200 || status >= 300) {
    // Surface Groq's own reason (terms not accepted, bad voice, quota...).
    char why[52] = "";
    const char* m = strstr(resp, "\"message\":\"");
    if (m) {
      m += 11;
      size_t k = 0;
      while (*m && *m != '"' && k + 1 < sizeof(why)) why[k++] = *m++;
      why[k] = 0;
    }
    if (status == 429 || status == 503) {
      diagNote(gDiagTts, sizeof(gDiagTts), "groq voice rate-limited HTTP %d — trying next key",
               status);
    } else if (strstr(resp, "terms"))
      diagNote(gDiagTts, sizeof(gDiagTts),
               "groq voice blocked: accept the Orpheus model terms in the Groq console");
    else
      diagNote(gDiagTts, sizeof(gDiagTts), "groq orpheus HTTP %d %s", status, why);
    if (resp[0]) Serial.printf("[Voice] Groq TTS says: %.300s\n", resp);
    return false;
  }
  diagNote(gDiagTts, sizeof(gDiagTts), "groq orpheus (%s) HTTP %d", voice, status);
  return httpLastBodyLen > 64;
}

static bool groqTtsSay(const char* text, const char* key) {
  static char* resp = nullptr;
  constexpr size_t kRespMax = 420000;
  if (!resp) {
    resp = (char*)ps_malloc(kRespMax);
    if (!resp) resp = (char*)malloc(kRespMax);
  }
  if (!resp) return false;

  char curKey[160];
  strlcpy(curKey, key ? key : "", sizeof(curKey));
  uint8_t triedKeys = 0;
  bool ok = false;
  int lastStatus = 0;
  for (uint8_t kTry = 0; kTry < AI_KEY_SLOTS; ++kTry) {
    lastStatus = 0;
    // Orpheus is Groq's speech model; the retired PlayAI model is no longer
    // tried (it only added a failed round trip and hid the real error).
    if (groqTtsOnce(text, curKey, "canopylabs/orpheus-v1-english", groqTtsVoice(), resp, kRespMax,
                    &lastStatus)) {
      ok = true;
      break;
    }
    if (isKeyLimitStatus(lastStatus) &&
        aiAdvanceKeyOnLimit("groq", curKey, sizeof(curKey), &triedKeys, lastStatus)) {
      continue;
    }
    break;
  }
  if (!ok) {
    if (lastStatus == 429 || lastStatus == 503) {
      groqTtsCoolUntil = millis() + 90000UL;
      diagNote(gDiagTts, sizeof(gDiagTts), "groq voice rate-limited HTTP %d — wait ~90s",
               lastStatus);
    }
    return false;
  }
  ttsPlayDecoded((uint8_t*)resp, httpLastBodyLen, 24000, false);
  return true;
}

static bool openAiTtsOnce(const char* text, const char* key, const UrlParts& url,
                          const char* model, char* resp, size_t respMax) {
  char inputEsc[520];
  jsonEscape(text, inputEsc, sizeof(inputEsc));
  if (!inputEsc[0]) return false;

  char auth[220];
  snprintf(auth, sizeof(auth), "Authorization: Bearer %s\r\n", key);

  char path[180];
  const char* root = url.path[0] ? url.path : "";
  snprintf(path, sizeof(path), "%.140s/audio/speech", root);

  static char body[800];
  const int n = snprintf(
      body, sizeof(body),
      "{\"model\":\"%s\",\"input\":\"%s\",\"voice\":\"%s\","
      "\"response_format\":\"wav\",\"speed\":%.2f}",
      model, inputEsc, openAiTtsVoice(), (double)ttsSpeed());
  if (n <= 0 || n >= (int)sizeof(body)) return false;

  TtsJsonCtx mem{body, (size_t)n};
  resp[0] = 0;
  const int status = httpExchange(url, "POST", path, "application/json", auth, mem.len,
                                  ttsWriteMem, &mem, resp, respMax, "audio/wav");
  Serial.printf("[Voice] OpenAI-style TTS %s:%s%s HTTP %d (%u B)\n", url.host, path,
                model, status, (unsigned)httpLastBodyLen);
  diagNote(gDiagTts, sizeof(gDiagTts), "%s %s HTTP %d", url.host, model, status);
  if (status < 200 || status >= 300) return false;
  return httpLastBodyLen > 64;
}

static bool openAiTtsSay(const char* text, const char* key, const char* baseUrl) {
  static char* resp = nullptr;
  constexpr size_t kRespMax = 420000;
  if (!resp) {
    resp = (char*)ps_malloc(kRespMax);
    if (!resp) resp = (char*)malloc(kRespMax);
  }
  if (!resp) return false;

  UrlParts url{};
  if (!parseUrl(baseUrl && baseUrl[0] ? baseUrl : "https://api.openai.com/v1", &url))
    return false;

  // gpt-4o-mini-tts first; tts-1 is the fallback for older/relay endpoints.
  if (!openAiTtsOnce(text, key, url, "gpt-4o-mini-tts", resp, kRespMax) &&
      !openAiTtsOnce(text, key, url, "tts-1", resp, kRespMax))
    return false;

  ttsPlayDecoded((uint8_t*)resp, httpLastBodyLen, 24000, false);
  return true;
}

static bool cloudTtsWanted() {
  if (!houseWifiUp()) return false;
  if ((int32_t)(millis() - gCloudTtsDownUntil) < 0) return false;
  TtsPick list[3];
  return ttsBuildCandidates(list, 3) > 0;
}

static bool cloudTtsSay(const char* text) {
  if (!text || !text[0]) return false;
  if (!cloudTtsWanted()) {
    TtsPick probe[3];
    if (!houseWifiUp())
      diagNote(gDiagTts, sizeof(gDiagTts), "skipped: robot is not on home Wi-Fi");
    else if (ttsBuildCandidates(probe, 3) == 0)
      diagNote(gDiagTts, sizeof(gDiagTts),
               "skipped: no saved AI provider offers a voice (TTS) service");
    // else: cooling down after a failure — keep the failure note
    return false;
  }

  char trimmed[280];
  ttsTrimText(text, trimmed, sizeof(trimmed));
  if (!trimmed[0]) return false;

  TtsPick list[3];
  const size_t count = ttsBuildCandidates(list, 3);
  for (size_t i = 0; i < count; i++) {
    const uint32_t savedBudget = httpReadBudgetMs;
    // Orpheus (Groq) is LLM-based speech: 4–6 s is often too short and the
    // clip arrives truncated or empty. Give the first engine ~18 s, fallback
    // ~12 s.
    httpReadBudgetMs = (list[i].engine == TTS_GROQ) ? ((i == 0) ? 18000u : 12000u)
                                                    : ((i == 0) ? 10000u : 8000u);
    bool ok = false;
    gTtsPlayNote = 0;
    gTtsPlayPeak = 0;
    switch (list[i].engine) {
      case TTS_GEMINI:
        ok = geminiTtsSay(trimmed, list[i].key);
        break;
      case TTS_GROQ:
        ok = groqTtsSay(trimmed, list[i].key);
        break;
      case TTS_OPENAI:
        ok = openAiTtsSay(trimmed, list[i].key, list[i].baseUrl);
        break;
      default:
        break;
    }
    httpReadBudgetMs = savedBudget;
    if (ok && gTtsPlayNote <= 0) {
      // The provider answered 2xx but no sound reached the speaker.
      ok = false;
      strlcat(gDiagTts, gTtsPlayNote < 0 ? " BAD AUDIO FORMAT" : " NO AUDIO", sizeof(gDiagTts));
    }
    if (ok) {
      gTtsWinner = (int8_t)list[i].engine;
      char tail[40];
      snprintf(tail, sizeof(tail), " played %d.%ds pk%d vol%u", gTtsPlayNote / 10,
               gTtsPlayNote % 10, gTtsPlayPeak, (unsigned)globalVoiceConfig.volume);
      strlcat(gDiagTts, tail, sizeof(gDiagTts));
      return true;
    }
    Serial.printf("[Voice] TTS engine %d failed — next provider\n", list[i].engine);
  }

  // No on-chip synthesizer: retry soon; talkSay may play a local ack chirp.
  gCloudTtsDownUntil = millis() + 4000UL;
  Serial.println("[Voice] Cloud TTS unavailable — retry in 8s");
  return false;
}

}  // namespace

bool penbotCloudTtsAvailable() { return cloudTtsWanted(); }

bool penbotCloudTtsSay(const char* text) { return cloudTtsSay(text); }

void aiVoiceDiagSnap(VoiceDiagSnap* s) {
  if (!s) return;
  memset(s, 0, sizeof(*s));
  lockAi();
  strlcpy(s->provider, globalAiSettings.provider, sizeof(s->provider));
  unlockAi();
  s->homeWifi = houseWifiUp();
  s->micArmed = gDiagMicArmed;
  s->micEnv = penbotMicEnv();
  s->micFloor = penbotMicFloor();
  s->clips = gDiagClips;
  strlcpy(s->stage, gDiagStage, sizeof(s->stage));
  strlcpy(s->heard, gDiagHeard, sizeof(s->heard));
  strlcpy(s->stt, gDiagStt, sizeof(s->stt));
  strlcpy(s->tts, gDiagTts, sizeof(s->tts));
}

void aiVoiceDiagText(char* out, size_t len) {
  if (!out || len == 0) return;
  bool listenOn = false;
  char prov[24] = "";
  lockAi();
  listenOn = globalAiSettings.listen;
  strlcpy(prov, globalAiSettings.provider, sizeof(prov));
  unlockAi();
  snprintf(out, len,
           "provider=%s homeWifi=%d listenSetting=%d micArmed=%d voiceReady=%d "
           "loopAgeMs=%lu micEnv=%.0f micFloor=%.0f clips=%lu heard=\"%s\" | "
           "speech-to-text: %s | voice: %s",
           prov, houseWifiUp() ? 1 : 0, listenOn ? 1 : 0, gDiagMicArmed ? 1 : 0,
           cloudTtsWanted() ? 1 : 0,
           (unsigned long)(millis() - gDiagLoopBeatMs), penbotMicEnv(), penbotMicFloor(),
           (unsigned long)gDiagClips, gDiagHeard, gDiagStt, gDiagTts);
}

bool penbotSpeakNeural(const char* text) { return cloudTtsSay(text); }

void aiVoiceLive(VoiceLive* v) {
  if (!v) return;
  strlcpy(v->stage, gDiagStage, sizeof(v->stage));
  v->convo = inConvo;
  const int32_t left = (int32_t)(convoUntil - millis());
  v->convoLeftMs = (inConvo && left > 0) ? (uint32_t)left : 0;
  v->convoTotalMs = (uint32_t)VOICE_SESSION_MS;
}

void aiSetPhase(const char* phase, const char* heard, const char* reply) {
  lockAi();
  if (phase && phase[0]) strlcpy(phase_, phase, sizeof(phase_));
  if (heard) strlcpy(heard_, heard, sizeof(heard_));
  if (reply) strlcpy(reply_, reply, sizeof(reply_));
  unlockAi();
}

void aiCopyStatus(char* phase, size_t phaseLen, char* heard, size_t heardLen, char* reply,
                  size_t replyLen, bool* ready, bool* listening, bool* chatting) {
  lockAi();
  if (phase && phaseLen) strlcpy(phase, phase_, phaseLen);
  if (heard && heardLen) strlcpy(heard, heard_, heardLen);
  if (reply && replyLen) strlcpy(reply, reply_, replyLen);
  bool hasKey = globalAiSettings.apiKey[0] != 0 || sameText(globalAiSettings.provider, "ollama");
  if (ready) *ready = hasKey && houseWifiUp();
  if (listening) *listening = globalAiSettings.listen;
  if (chatting) *chatting = inConvo;
  unlockAi();
}

void aiVoiceSay(const char* text, uint8_t emotion) {
  if (!text || !text[0] || !sayQ) return;
  SayJob job{};
  strlcpy(job.text, text, sizeof(job.text));
  job.emotion = emotion;
  xQueueSend(sayQ, &job, 0);
}

void aiVoiceRequestTest() { voiceTestReq = true; }
void aiVoiceListenNow() { listenNowFlag = true; }

void aiVoiceLocalHeard(const char* phrase) {
  if (!phrase || !phrase[0]) return;
  lockAi();
  strlcpy(localHeardBuf, phrase, sizeof(localHeardBuf));
  localHeardFlag = true;
  unlockAi();
  Serial.printf("[CMD] Queued local heard=\"%s\"\n", phrase);
}

void aiNoteVoice(const char* name, float pitch, float speed, uint8_t volume, uint8_t preset) {
  lockAi();
  if (name && name[0]) {
    strlcpy(globalVoiceConfig.voiceName, name, sizeof(globalVoiceConfig.voiceName));
    prefs.putString("vName", globalVoiceConfig.voiceName);
  }
  if (pitch >= 0.5f && pitch <= 2.0f) {
    globalVoiceConfig.pitch = pitch;
    prefs.putFloat("vPitch", pitch);
  }
  if (speed >= 0.7f && speed <= 1.5f) {
    globalVoiceConfig.speed = speed;
    prefs.putFloat("vSpeed", speed);
  }
  if (volume <= 100) {
    globalVoiceConfig.volume = volume;
    prefs.putUChar("vVol", volume);
  }
  if (preset >= 1 && preset <= 5) {
    globalVoiceConfig.preset = preset;
    prefs.putUChar("vPreset", preset);
  }
  unlockAi();
  Serial.printf("[AI] Voice %s preset %u pitch %.2f speed %.2f vol %u\n",
                globalVoiceConfig.voiceName, globalVoiceConfig.preset, globalVoiceConfig.pitch,
                globalVoiceConfig.speed, globalVoiceConfig.volume);
}

void aiNoteProvider(const char* provider, const char* baseUrl, const char* model) {
  // Gemini + Groq only; ignore any other provider id from old dashboards.
  if (provider && provider[0] && !isSupportedProvider(provider)) {
    Serial.printf("[AI] Provider %s ignored (Gemini/Groq only)\n", provider);
    return;
  }
  lockAi();
  if (provider && provider[0]) {
    copySafe(globalAiSettings.provider, sizeof(globalAiSettings.provider), provider, false);
    prefs.putString("aiProv", globalAiSettings.provider);
  }
  const char* activeProvider = globalAiSettings.provider;
  if (baseUrl && baseUrl[0]) {
    copySafe(globalAiSettings.baseUrl, sizeof(globalAiSettings.baseUrl), baseUrl, false);
    prefs.putString("aiUrl", globalAiSettings.baseUrl);
    char urlName[16];
    providerPrefKey(urlName, sizeof(urlName), "u_", activeProvider);
    prefs.putString(urlName, globalAiSettings.baseUrl);
    if (sameText(globalAiSettings.provider, "freellmapi")) {
      prefs.putString("aiFbUrl", globalAiSettings.baseUrl);
    }
  }
  if (model && model[0]) {
    copySafe(globalAiSettings.model, sizeof(globalAiSettings.model), model, true);
    prefs.putString("aiModel", globalAiSettings.model);
    char modelName[16];
    providerPrefKey(modelName, sizeof(modelName), "m_", activeProvider);
    prefs.putString(modelName, globalAiSettings.model);
  }
  AiSettings profile = globalAiSettings;
  if (loadProviderProfile(&profile, activeProvider)) {
    strlcpy(globalAiSettings.apiKey, profile.apiKey, sizeof(globalAiSettings.apiKey));
    if ((!baseUrl || !baseUrl[0]) && profile.baseUrl[0])
      strlcpy(globalAiSettings.baseUrl, profile.baseUrl, sizeof(globalAiSettings.baseUrl));
    if ((!model || !model[0]) && profile.model[0])
      strlcpy(globalAiSettings.model, profile.model, sizeof(globalAiSettings.model));
  } else if (activeProvider[0]) {
    globalAiSettings.apiKey[0] = 0;
  }
  unlockAi();
  Serial.printf("[AI] Provider %s model %s\n", globalAiSettings.provider, globalAiSettings.model);
  if (sameText(globalAiSettings.provider, "nexuslink")) aiRequestLinkCheck();
}

void aiNoteKey(const char* key) {
  if (!key || strlen(key) < 8) return;
  const bool isGeminiKey = strncmp(key, "AQ.", 3) == 0 || strncmp(key, "AIza", 4) == 0;
  const bool isGroqKey = strncmp(key, "gsk_", 4) == 0;
  bool announce = false;
  lockAi();
  announce = strcmp(globalAiSettings.apiKey, key) != 0;
  strlcpy(globalAiSettings.apiKey, key, sizeof(globalAiSettings.apiKey));
  prefs.putString("aiKey", globalAiSettings.apiKey);
  char keyName[16];
  providerPrefKey(keyName, sizeof(keyName), "k_", globalAiSettings.provider);
  prefs.putString(keyName, globalAiSettings.apiKey);
  if (isGroqKey) {
    prefs.putString("aiGroqKey", key);  // keep for STT even if chat provider changes later
  }
  if (isGeminiKey && !sameText(globalAiSettings.provider, "gemini")) {
    strlcpy(globalAiSettings.provider, "gemini", sizeof(globalAiSettings.provider));
    strlcpy(globalAiSettings.model, "gemini-flash-latest", sizeof(globalAiSettings.model));
    strlcpy(globalAiSettings.baseUrl, "https://generativelanguage.googleapis.com",
            sizeof(globalAiSettings.baseUrl));
    prefs.putString("aiProv", globalAiSettings.provider);
    prefs.putString("aiModel", globalAiSettings.model);
    prefs.putString("aiUrl", globalAiSettings.baseUrl);
    announce = true;
  }
  if (sameText(globalAiSettings.provider, "freellmapi")) {
    prefs.putString("aiFbKey", globalAiSettings.apiKey);
  }
  if (sameText(globalAiSettings.provider, "groq") || isGroqKey) {
    prefs.putString("aiGroqKey", globalAiSettings.apiKey);
  }
  unlockAi();
  Serial.printf("[AI] API key stored (%u chars) provider %s\n", (unsigned)strlen(key),
                globalAiSettings.provider);
  if (sameText(globalAiSettings.provider, "nexuslink")) {
    aiRequestLinkCheck();
  } else if (announce) {
    if (houseWifiUp()) aiVoiceSay("ok", EMOTION_HAPPY);
    else Serial.println("[AI] Provider credential stored. Waiting for the saved Wi-Fi.");
  }
}

bool aiProviderIsSaved(const char* provider) {
  lockAi();
  const bool saved = providerHasCredentials(provider);
  unlockAi();
  return saved;
}

void aiCopyPrimaryProvider(char* provider, size_t providerLen) {
  if (!provider || providerLen == 0) return;
  lockAi();
  strlcpy(provider, globalAiSettings.provider, providerLen);
  unlockAi();
}

void aiCopyProviderConfig(const char* provider, char* baseUrl, size_t baseUrlLen, char* model,
                          size_t modelLen) {
  if (!provider || !baseUrl || !baseUrlLen || !model || !modelLen) return;
  baseUrl[0] = model[0] = 0;
  if (!isSupportedProvider(provider)) return;
  const bool groq = strcasecmp(provider, "groq") == 0;
  const bool nexus = strcasecmp(provider, "nexuslink") == 0;
  const char* canon = groq ? "groq" : (nexus ? "nexuslink" : "gemini");
  lockAi();
  char urlName[16], modelName[16];
  providerPrefKey(urlName, sizeof(urlName), "u_", canon);
  providerPrefKey(modelName, sizeof(modelName), "m_", canon);
  String url = prefs.isKey(urlName) ? prefs.getString(urlName, "") : String();
  String mod = prefs.isKey(modelName) ? prefs.getString(modelName, "") : String();
  unlockAi();
  if (!url.length()) {
    if (groq)
      url = "https://api.groq.com/openai/v1";
    else if (!nexus)
      url = "https://generativelanguage.googleapis.com";
  }
  if (!mod.length()) {
    if (groq)
      mod = "openai/gpt-oss-20b";
    else if (nexus)
      mod = "nexuslink";
    else
      mod = "gemini-flash-latest";
  }
  strlcpy(baseUrl, url.c_str(), baseUrlLen);
  strlcpy(model, mod.c_str(), modelLen);
}

void aiCopyProviderKey(const char* provider, char* apiKey, size_t apiKeyLen) {
  if (!apiKey || apiKeyLen == 0) return;
  apiKey[0] = 0;
  if (!provider || !provider[0]) return;
  lockAi();
  AiSettings profile = {};
  if (loadProviderProfile(&profile, provider) && profile.apiKey[0]) {
    strlcpy(apiKey, profile.apiKey, apiKeyLen);
  }
  unlockAi();
}

// Primary chat brain: Gemini when it has any key, else Groq, else NexusLink.
// Groq stays the first STT engine whenever configured. Caller holds lockAi().
static void reconcilePrimaryLocked(bool persist) {
  const char* want = providerKeyCount("gemini")      ? "gemini"
                     : providerKeyCount("groq")      ? "groq"
                     : providerKeyCount("nexuslink") ? "nexuslink"
                                                     : "gemini";
  AiSettings prof = globalAiSettings;
  if (loadProviderProfile(&prof, want)) {
    strlcpy(globalAiSettings.provider, prof.provider, sizeof(globalAiSettings.provider));
    strlcpy(globalAiSettings.baseUrl, prof.baseUrl, sizeof(globalAiSettings.baseUrl));
    strlcpy(globalAiSettings.model, prof.model, sizeof(globalAiSettings.model));
    strlcpy(globalAiSettings.apiKey, prof.apiKey, sizeof(globalAiSettings.apiKey));
  } else {
    strlcpy(globalAiSettings.provider, "gemini", sizeof(globalAiSettings.provider));
    strlcpy(globalAiSettings.baseUrl, "https://generativelanguage.googleapis.com",
            sizeof(globalAiSettings.baseUrl));
    strlcpy(globalAiSettings.model, "gemini-flash-latest", sizeof(globalAiSettings.model));
    globalAiSettings.apiKey[0] = 0;
  }
  if (sameText(globalAiSettings.provider, "gemini")) pinGemini(&globalAiSettings);
  normalizeProviderEndpoint(&globalAiSettings);
  if (persist) {
    if (prefs.getString("aiProv", "") != globalAiSettings.provider)
      prefs.putString("aiProv", globalAiSettings.provider);
    if (prefs.getString("aiUrl", "") != globalAiSettings.baseUrl)
      prefs.putString("aiUrl", globalAiSettings.baseUrl);
    if (prefs.getString("aiModel", "") != globalAiSettings.model)
      prefs.putString("aiModel", globalAiSettings.model);
  }
}

void aiNoteProviderKeys(const char* provider, const char* const* keys, size_t count,
                        const char* model) {
  if (!isMultiKeyProvider(provider)) return;
  const char* p = strcasecmp(provider, "groq") == 0 ? "groq" : "gemini";
  uint8_t stored = 0;
  lockAi();
  for (uint8_t slot = 0; slot < AI_KEY_SLOTS; ++slot) {
    char name[16];
    providerSlotKeyName(name, sizeof(name), p, slot);
    const char* k = (keys && slot < count) ? keys[slot] : nullptr;
    if (k && strlen(k) >= 8 && strlen(k) < sizeof(globalAiSettings.apiKey)) {
      if (prefs.getString(name, "") != k) prefs.putString(name, k);
      ++stored;
    } else if (prefs.isKey(name)) {
      prefs.remove(name);
    }
  }
  if (strcmp(p, "groq") == 0) {
    // Legacy STT mirror follows key 1 (or is cleared with it).
    if (stored && prefs.isKey("k_groq")) {
      if (prefs.getString("aiGroqKey", "") != prefs.getString("k_groq", ""))
        prefs.putString("aiGroqKey", prefs.getString("k_groq", ""));
    } else if (prefs.isKey("aiGroqKey")) {
      prefs.remove("aiGroqKey");
    }
  }
  if (model && model[0]) {
    char modelName[16];
    providerPrefKey(modelName, sizeof(modelName), "m_", p);
    char clean[48];
    copySafe(clean, sizeof(clean), model, true);
    if (clean[0] && prefs.getString(modelName, "") != clean) prefs.putString(modelName, clean);
  }
  unlockAi();
  Serial.printf("[AI] %s keys saved: %u of %u\n", p, (unsigned)stored, (unsigned)AI_KEY_SLOTS);
}

void aiNoteNexusLink(const char* baseUrl, const char* model, const char* key) {
  lockAi();
  if (baseUrl) {
    char cleanUrl[96];
    copySafe(cleanUrl, sizeof(cleanUrl), baseUrl, false);
    if (cleanUrl[0]) {
      if (prefs.getString("u_nexuslink", "") != cleanUrl) prefs.putString("u_nexuslink", cleanUrl);
    } else if (prefs.isKey("u_nexuslink")) {
      prefs.remove("u_nexuslink");
    }
  }
  {
    char cleanModel[48];
    copySafe(cleanModel, sizeof(cleanModel), (model && model[0]) ? model : "nexuslink", true);
    if (cleanModel[0] && prefs.getString("m_nexuslink", "") != cleanModel)
      prefs.putString("m_nexuslink", cleanModel);
  }
  if (key) {
    if (strlen(key) >= 8 && strlen(key) < sizeof(globalAiSettings.apiKey)) {
      if (prefs.getString("k_nexuslink", "") != key) prefs.putString("k_nexuslink", key);
    } else if (key[0] == 0 && prefs.isKey("k_nexuslink")) {
      prefs.remove("k_nexuslink");
    }
  }
  unlockAi();
  Serial.printf("[AI] NexusLink saved (key=%s)\n", (key && strlen(key) >= 8) ? "yes" : "no");
}

void aiApplyKeySave() {
  lockAi();
  gAiKeySlot = 0;  // restart the cycle at key 1
  reconcilePrimaryLocked(true);
  const bool haveKey = globalAiSettings.apiKey[0] != 0;
  if (haveKey && !globalAiSettings.listen) {
    globalAiSettings.listen = true;
    prefs.putUChar("aiListen", 1);
  }
  unlockAi();
  Serial.printf("[AI] Keys applied: primary %s, gemini %u keys, groq %u keys, nexuslink %u, slot 1\n",
                globalAiSettings.provider, (unsigned)providerKeyCount("gemini"),
                (unsigned)providerKeyCount("groq"), (unsigned)providerKeyCount("nexuslink"));
  if (haveKey && houseWifiUp()) aiVoiceSay("ok", EMOTION_HAPPY);
}

void aiCopyProviderKeySlot(const char* provider, uint8_t slot, char* apiKey, size_t apiKeyLen) {
  if (!apiKey || apiKeyLen == 0) return;
  apiKey[0] = 0;
  lockAi();
  const String k = providerSlotKey(provider, slot);
  unlockAi();
  if (k.length()) strlcpy(apiKey, k.c_str(), apiKeyLen);
}

uint8_t aiCurrentKeySlot() { return gAiKeySlot % AI_KEY_SLOTS; }

void aiRotateApiKeys() {
  const uint8_t cur = gAiKeySlot % AI_KEY_SLOTS;
  uint8_t next = 0;
  lockAi();
  // Next slot where Gemini or Groq has a key (skip empty slots, wrap to key 1).
  for (uint8_t i = 1; i <= AI_KEY_SLOTS; ++i) {
    const uint8_t s = (uint8_t)((cur + i) % AI_KEY_SLOTS);
    if (providerSlotKey("gemini", s).length() || providerSlotKey("groq", s).length()) {
      next = s;
      break;
    }
  }
  gAiKeySlot = next;
  if (next != cur) {
    groqSttCoolUntil = 0;
    groqTtsCoolUntil = 0;
    geminiSttCooldownUntil = 0;
  }
  if (isMultiKeyProvider(globalAiSettings.provider)) {
    const String k = providerRotatedKey(globalAiSettings.provider);
    if (k.length()) strlcpy(globalAiSettings.apiKey, k.c_str(), sizeof(globalAiSettings.apiKey));
  }
  unlockAi();
  if (next != cur) Serial.printf("[AI] Key rotation: slot %u -> %u\n", cur + 1, next + 1);
}

void aiCopyUsageStatus(AiUsageStatus* status) {
  if (!status) return;
  memset(status, 0, sizeof(*status));
  lockAi();
  strlcpy(status->primary, globalAiSettings.provider, sizeof(status->primary));
  const int primaryIndex = providerIndex(globalAiSettings.provider);
  strlcpy(status->activeProvider, lastActiveUsage.activeProvider,
          sizeof(status->activeProvider));
  strlcpy(status->activeModel, lastActiveUsage.activeModel, sizeof(status->activeModel));
  int usageIndex = providerIndex(lastActiveUsage.activeProvider);
  if (usageIndex < 0) usageIndex = primaryIndex;
  if (usageIndex >= 0) {
    const AiUsageStatus& activeUsage = providerUsage[usageIndex];
    status->inputTokens = activeUsage.inputTokens;
    status->outputTokens = activeUsage.outputTokens;
    status->requests = activeUsage.requests;
    status->tokenUsageKnown = activeUsage.tokenUsageKnown;
    status->limit = activeUsage.limit;
    status->remaining = activeUsage.remaining;
    status->limitKnown = activeUsage.limitKnown;
    strlcpy(status->limitUnit, activeUsage.limitUnit, sizeof(status->limitUnit));
    strlcpy(status->limitReset, activeUsage.limitReset, sizeof(status->limitReset));
  }
  unlockAi();
}

void aiCopyPersonalInstruction(char* instruction, size_t instructionLen) {
  if (!instruction || instructionLen == 0) return;
  lockAi();
  strlcpy(instruction, globalAiSettings.prompt, instructionLen);
  unlockAi();
}

void aiNotePrompt(const char* prompt) {
  if (!prompt) return;
  lockAi();
  strlcpy(globalAiSettings.prompt, prompt, sizeof(globalAiSettings.prompt));
  prefs.putString("aiPrompt", globalAiSettings.prompt);
  unlockAi();
  Serial.println("[AI] Personal instructions stored.");
}

void aiNoteListen(bool on) {
  lockAi();
  globalAiSettings.listen = on;
  prefs.putUChar("aiListen", on ? 1 : 0);
  unlockAi();
  Serial.printf("[AI] Mic listen %s\n", on ? "on" : "off");
}

void aiNoteTimezone(const char* region, const char* timezone) {
  lockAi();
  if (region && region[0]) {
    strlcpy(globalTimeConfig.region, region, sizeof(globalTimeConfig.region));
    prefs.putString("tzRegion", globalTimeConfig.region);
  }
  if (timezone && timezone[0]) {
    strlcpy(globalTimeConfig.timezone, timezone, sizeof(globalTimeConfig.timezone));
    prefs.putString("tzPOSIX", globalTimeConfig.timezone);
  }
  unlockAi();
  penbotApplyTimezone();
  Serial.printf("[AI] Timezone %s (%s)\n", globalTimeConfig.region, globalTimeConfig.timezone);
}

void aiResetToDefault() {
  lockAi();
  gAiKeySlot = 0;
  reconcilePrimaryLocked(true);
  unlockAi();
  Serial.printf("[AI] Reset to %s / %s\n", globalAiSettings.provider, globalAiSettings.model);
}

void aiLoadPrefs() {
  if (!aiMutex) aiMutex = xSemaphoreCreateMutex();
  if (!sayQ) sayQ = xQueueCreate(6, sizeof(SayJob));
  String prompt = prefs.getString("aiPrompt", globalAiSettings.prompt);
  strlcpy(globalAiSettings.prompt, prompt.c_str(), sizeof(globalAiSettings.prompt));
  globalAiSettings.listen = prefs.getUChar("aiListen", 1) != 0;

  // One-time migration of legacy single-key mirrors into the Gemini/Groq slots.
  {
    const String legacy[] = {prefs.isKey("aiKey") ? prefs.getString("aiKey", "") : String(),
                             prefs.isKey("aiFbKey") ? prefs.getString("aiFbKey", "") : String()};
    for (const String& k : legacy) {
      if (k.length() < 8) continue;
      if (looksLikeGeminiKey(k.c_str()) && !providerSlotKey("gemini", 0).length())
        prefs.putString("k_gemini", k);
      else if (k.startsWith("gsk_") && !providerSlotKey("groq", 0).length())
        prefs.putString("k_groq", k);
    }
  }
  gAiKeySlot = 0;
  lockAi();
  reconcilePrimaryLocked(true);
  unlockAi();
  (void)kQwenProvider;

  if (!prefs.isKey("vPreset")) {
    strlcpy(globalVoiceConfig.voiceName, "Voice 1", sizeof(globalVoiceConfig.voiceName));
    globalVoiceConfig.pitch = 1.00f;
    globalVoiceConfig.speed = 0.92f;
    globalVoiceConfig.volume = 70;
    globalVoiceConfig.preset = 4;
    prefs.putString("vName", "Voice 1");
    prefs.putFloat("vPitch", 1.00f);
    prefs.putFloat("vSpeed", 0.92f);
    prefs.putUChar("vVol", 70);
    prefs.putUChar("vPreset", 4);
  } else {
    String vn = prefs.getString("vName", "Voice 1");
    strlcpy(globalVoiceConfig.voiceName, vn.c_str(), sizeof(globalVoiceConfig.voiceName));
    if (strcasecmp(globalVoiceConfig.voiceName, "Wall-E") == 0) {
      strlcpy(globalVoiceConfig.voiceName, "Voice 1", sizeof(globalVoiceConfig.voiceName));
      prefs.putString("vName", "Voice 1");
    }
    globalVoiceConfig.pitch = prefs.getFloat("vPitch", 1.00f);
    globalVoiceConfig.speed = prefs.getFloat("vSpeed", 0.92f);
    globalVoiceConfig.volume = prefs.getUChar("vVol", 70);
    if (globalVoiceConfig.volume < 20) globalVoiceConfig.volume = 70;
    if (globalVoiceConfig.volume > 90) globalVoiceConfig.volume = 90;
    globalVoiceConfig.preset = prefs.getUChar("vPreset", 4);
    if (globalVoiceConfig.preset < 1 || globalVoiceConfig.preset > 5) {
      globalVoiceConfig.preset = 4;
    }
    // Voice 1 / old male default → clear female (sound-diag Aria path).
    if (globalVoiceConfig.preset == 1) globalVoiceConfig.preset = 4;
  }
  if (globalAiSettings.apiKey[0] && !globalAiSettings.listen) {
    globalAiSettings.listen = true;
    prefs.putUChar("aiListen", 1);
  }
  {
    String region = prefs.getString("tzRegion", globalTimeConfig.region);
    String tz = prefs.getString("tzPOSIX", globalTimeConfig.timezone);
    strlcpy(globalTimeConfig.region, region.c_str(), sizeof(globalTimeConfig.region));
    strlcpy(globalTimeConfig.timezone, tz.c_str(), sizeof(globalTimeConfig.timezone));
    penbotApplyTimezone();
  }
  Serial.printf("[AI] Loaded %s / %s  key %s  listen %d  voice %s  tz %s\n", globalAiSettings.provider,
                globalAiSettings.model, globalAiSettings.apiKey[0] ? "yes" : "no",
                globalAiSettings.listen ? 1 : 0, globalVoiceConfig.voiceName,
                globalTimeConfig.timezone);
}

void aiRequestLinkCheck() {
  linkCheckTries = 0;
  // Defer post-join TLS probe by 6s so Core 0 WebServer startup and Core 1's
  // staged ADC/touch/sensor calibration finish cleanly without mbedTLS + TX overlap.
  linkCheckNextMs = millis() + 6000u;
  linkCheckReq = true;
  listenArmMs = 0;  // mic stays closed until the internal check finishes

  Serial.println("[AI] Connection check queued for this boot (+6s settle).");
}

void aiVoiceStart() {
  // SoftAP-only boots never get a house Wi-Fi link check — arm mic locally.
  // If a link check is already queued (boot STA OK), keep the mic closed until
  // that light probe finishes and sets listenArmMs itself.
  if (listenArmMs == 0 && !linkCheckReq) {
    listenArmMs = millis() + 3500;
  }
  if (!sayQ) sayQ = xQueueCreate(6, sizeof(SayJob));
  BaseType_t ok = xTaskCreatePinnedToCore(TaskAiVoice, "AI_Voice", 32768, nullptr, 1, nullptr, 0);
  Serial.printf("[AI] Voice task %s\n", ok == pdPASS ? "started" : "FAILED");
}

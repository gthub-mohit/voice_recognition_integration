/**
 * GrihaSetu Voice-Integration — command parsing (implementation)
 *
 * MultiNet mn5q8_en runs fully on-device with a generated phrase list
 * built from the synced registry: per-channel ("turn on bedroom light",
 * "turn on ceiling light"), type-wide ("turn on the light", "switch on
 * the light", "light on"), room-wide and global phrases.
 *
 * Per Espressif's ESP-SR MultiNet5 architecture:
 *   1. mn5q8_en expects phoneme strings (from tool/multinet_g2p.py alphabet)
 *      in esp_mn_commands_add(), NOT raw English spelling (phrase->phonemes
 *      is only read by MultiNet7).
 *   2. Command IDs start at 1 (1..N).
 *   3. set_det_threshold(0.20f) prevents MultiNet5 from self-resetting
 *      mid-utterance on weak (<0.20) partial matches.
 *   4. create(mn_name, 6000) aligns MultiNet's internal frame timeout
 *      with the 6-second command listening window.
 */

#include "command_parser.h"
#include "device_registry.h"
#include "audio/sr_models.h"
#include "audio/i2s_mic.h"

#include <Arduino.h>
#include <ctype.h>
#include <string.h>
#include <esp_mn_iface.h>
#include <esp_mn_models.h>
#include <esp_mn_speech_commands.h>
#include <model_path.h>

#include <esp_heap_caps.h>

static const char* TAG = "parser";

// MultiNet5 beam width is 10; keeping the active dictionary concise (<220)
// preserves high beam-search accuracy while leaving headroom for up to ~20 devices.
#define MAX_PHRASES 240
// MultiNet caps phrases at ESP_MN_MAX_PHRASE_LEN (63) chars; the build
// buffer is wider so snprintf never warns — overlong phrases are dropped
// by collect() against the esp-sr limit.
#define PHRASE_LEN 96

static constexpr float MN_DET_THRESHOLD = 0.20f;
static constexpr int   MN_DURATION_MS   = 6000;

typedef struct {
  int id;
  voice_intent_t intent;
} command_entry_t;

typedef struct {
  char phrase[PHRASE_LEN];
  char phonemes[PHRASE_LEN];
  voice_intent_t intent;
  uint8_t occurrences;
} phrase_candidate_t;

static command_entry_t* s_entries = nullptr;
static size_t s_entry_count = 0;
static phrase_candidate_t* s_candidates = nullptr;
static size_t s_candidate_count = 0;
static const esp_mn_iface_t* s_mn = nullptr;
static model_iface_data_t* s_mn_data = nullptr;

// ---------------------------------------------------------------- helpers

static void normalize_into(char* dst, size_t dst_len, const char* src) {
  strlcpy(dst, src, dst_len);
  for (char* p = dst; *p; ++p) {
    if (*p == '-' || *p == '_') *p = ' ';
    else *p = (char)tolower((unsigned char)*p);
  }
  // collapse runs of spaces
  char* w = dst;
  for (char* r = dst; *r; ++r) {
    if (*r == ' ' && w > dst && *(w - 1) == ' ') continue;
    *w++ = *r;
  }
  *w = '\0';
  // trim
  char* start = dst;
  while (*start == ' ') start++;
  size_t len = strlen(start);
  while (len > 0 && start[len - 1] == ' ') start[--len] = '\0';
  if (start != dst) memmove(dst, start, len + 1);
}

static bool same_intent(const voice_intent_t* a, const voice_intent_t* b) {
  return a->kind == b->kind && a->state == b->state &&
         strcmp(a->device_id, b->device_id) == 0 &&
         strcmp(a->channel, b->channel) == 0 &&
         strcmp(a->room, b->room) == 0 &&
         strcmp(a->type, b->type) == 0;
}

/** Classify a registry entry as light / fan / socket / switch by its names. */
static void classify_type(char* out, size_t out_len, const voice_device_t* d) {
  char hay[3 * VOICE_DEV_STR + 8];
  snprintf(hay, sizeof(hay), "%s %s %s", d->name, d->label, d->type);
  for (char* p = hay; *p; ++p) *p = (char)tolower((unsigned char)*p);
  if (strstr(hay, "light") || strstr(hay, "bulb") || strstr(hay, "lamp")) strlcpy(out, "light", out_len);
  else if (strstr(hay, "fan") || strstr(hay, "exhaust")) strlcpy(out, "fan", out_len);
  else if (strstr(hay, "socket") || strstr(hay, "plug")) strlcpy(out, "socket", out_len);
  else strlcpy(out, "switch", out_len);
}

static bool has_word(const char* text, const char* word) {
  size_t len = strlen(word);
  const char* p = text;
  while ((p = strstr(p, word)) != nullptr) {
    bool left_ok = (p == text || *(p - 1) == ' ');
    bool right_ok = (p[len] == '\0' || p[len] == ' ');
    if (left_ok && right_ok) return true;
    p += len;
  }
  return false;
}

/** Replace spoken number words with digits, then strip spaces: "one zero one" -> "101". */
static void number_digits_into(char* dst, size_t dst_len, const char* src) {
  static const char* words[] = {"zero", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine"};
  strlcpy(dst, src, dst_len);
  for (int i = 0; i < 10; ++i) {
    size_t wlen = strlen(words[i]);
    char* p = dst;
    while ((p = strstr(p, words[i])) != nullptr) {
      *p = (char)('0' + i);
      memmove(p + 1, p + wlen, strlen(p + wlen) + 1);
      p += 1;
    }
  }
  char* w = dst;
  for (char* r = dst; *r; ++r) {
    if (*r == ' ') continue;
    *w++ = *r;
  }
  *w = '\0';
}

// ------------------------------------------------ MultiNet5 G2P translation

typedef struct {
  const char* word;
  const char* phonemes;
} word_phoneme_t;

// Phonemes verified against Espressif's esp-sr/tool/multinet_g2p.py alphabet
// and Kconfig.projbuild MN5Q8 defaults.
static const word_phoneme_t k_word_phonemes[] = {
  // Actions / articles / quantifiers
  {"turn",       "TkN"},
  {"switch",     "SWgp"},
  {"open",       "bPcN"},
  {"close",      "KLbZ"},
  {"start",      "STnRT"},
  {"stop",       "STnP"},
  {"on",         "nN"},
  {"off",        "eF"},
  {"the",        "jc"},
  {"a",          "c"},
  {"all",        "eL"},
  {"to",         "To"},
  {"my",         "Mi"},
  {"in",         "gN"},
  {"device",     "DgViS"},
  {"devices",    "DgViScZ"},
  {"everything", "fVRmvgl"},

  // Appliance / device types & common names
  {"light",      "LiT"},
  {"lights",     "LiTS"},
  {"fan",        "FaN"},
  {"fans",       "FaNZ"},
  {"exhaust",    "gGZeST"},
  {"socket",     "SnKcT"},
  {"sockets",    "SnKcTS"},
  {"plug",       "PLcG"},
  {"plugs",      "PLcGZ"},
  {"switches",   "SWgpcZ"},
  {"bulb",       "BcLB"},
  {"bulbs",      "BcLBZ"},
  {"lamp",       "LaMP"},
  {"lamps",      "LaMPS"},
  {"tube",       "ToB"},
  {"tubelight",  "ToBLiT"},
  {"cooler",     "KoLk"},
  {"heater",     "hmTk"},
  {"geyser",     "GiZk"},
  {"ac",         "dSm"},
  {"air",        "fR"},
  {"conditioner","KcNDgscNk"},
  {"tv",         "TmVm"},
  {"pump",       "PcMP"},
  {"motor",      "MbTk"},
  {"curtain",    "KkTcN"},
  {"curtains",   "KkTcNZ"},
  {"door",       "DeR"},
  {"ceiling",    "SmLgl"},
  {"table",      "TdBcL"},
  {"wall",       "WeL"},
  {"night",      "NiT"},
  {"main",       "MdN"},
  {"strip",      "STRgP"},
  {"charger",    "pnRqk"},
  {"fridge",     "FRgq"},
  {"microwave",  "MiKRcWdV"},
  {"speaker",    "SPmKk"},
  {"led",        "fLmD"},
  {"stand",      "STaND"},

  // Rooms
  {"bedroom",    "BfDRoM"},
  {"bathroom",   "BavRoM"},
  {"washroom",   "WnsRoM"},
  {"kitchen",    "KgpcN"},
  {"living",     "LgVgl"},
  {"dining",     "DiNgl"},
  {"room",       "RoM"},
  {"hall",       "heL"},
  {"hallway",    "heLWd"},
  {"study",      "STcDm"},
  {"office",     "eFcS"},
  {"garage",     "GkRnr"},
  {"balcony",    "BaLKcNm"},
  {"porch",      "PeRp"},
  {"lobby",      "LnBm"},
  {"lounge",     "LtNq"},
  {"drawing",    "DRegl"},
  {"guest",      "GfST"},
  {"master",     "MaSTk"},
  {"kids",       "KgDZ"},
  {"store",      "STeR"},
  {"garden",     "GnRDcN"},
  {"terrace",    "TfRcS"},
  {"foyer",      "Fuk"},
  {"basement",   "BdSMcNT"},
  {"toilet",     "TuLcT"},
  {"corridor",   "KeRcDeR"},
  {"veranda",    "VkRaNDc"},
  {"bed",        "BfD"},
  {"bath",       "Bav"},
  {"home",       "hbM"},
  {"house",      "htS"},

  // Digits & ordinals
  {"zero",       "ZgRb"},
  {"one",        "WcN"},
  {"two",        "To"},
  {"three",      "vRm"},
  {"four",       "FeR"},
  {"five",       "FiV"},
  {"six",        "SgKS"},
  {"seven",      "SfVcN"},
  {"eight",      "dT"},
  {"nine",       "NiN"},
  {"ten",        "TfN"},
  {"eleven",     "gLfVcN"},
  {"twelve",     "TWfLV"},
  {"first",      "FkST"},
  {"second",     "SfKcND"},
  {"third",      "vkD"},
};

static const char* lookup_word_phoneme(const char* word) {
  for (size_t i = 0; i < sizeof(k_word_phonemes) / sizeof(k_word_phonemes[0]); ++i) {
    if (strcmp(word, k_word_phonemes[i].word) == 0) {
      return k_word_phonemes[i].phonemes;
    }
  }
  return nullptr;
}

static bool append_token(char* out, size_t out_len, size_t* pos, const char* s) {
  size_t slen = strlen(s);
  if (*pos + slen >= out_len) return false;
  memcpy(out + *pos, s, slen);
  *pos += slen;
  out[*pos] = '\0';
  return true;
}

/** Rule-based English -> MultiNet5 phoneme fallback for custom room/device names. */
static bool word_g2p_fallback(const char* w, char* out, size_t out_len) {
  size_t len = strlen(w);
  size_t pos = 0;
  out[0] = '\0';

  for (size_t i = 0; i < len; ++i) {
    char c = w[i];
    char n1 = (i + 1 < len) ? w[i + 1] : '\0';
    char n2 = (i + 2 < len) ? w[i + 2] : '\0';

    if (c >= '0' && c <= '9') {
      static const char* dph[] = {"ZgRb","WcN","To","vRm","FeR","FiV","SgKS","SfVcN","dT","NiN"};
      if (!append_token(out, out_len, &pos, dph[c - '0'])) return false;
      continue;
    }

    // Two-letter / three-letter patterns
    if (c == 'c' && n1 == 'h') { if (!append_token(out, out_len, &pos, "p")) return false; i++; continue; }
    if (c == 's' && n1 == 'h') { if (!append_token(out, out_len, &pos, "s")) return false; i++; continue; }
    if (c == 't' && n1 == 'h') { if (!append_token(out, out_len, &pos, "v")) return false; i++; continue; }
    if (c == 'p' && n1 == 'h') { if (!append_token(out, out_len, &pos, "F")) return false; i++; continue; }
    if (c == 'n' && n1 == 'g') { if (!append_token(out, out_len, &pos, "l")) return false; i++; continue; }
    if (c == 'c' && n1 == 'k') { if (!append_token(out, out_len, &pos, "K")) return false; i++; continue; }
    if (c == 'q' && n1 == 'u') { if (!append_token(out, out_len, &pos, "KW")) return false; i++; continue; }
    if (c == 'g' && n1 == 'h' && n2 == 't') { if (!append_token(out, out_len, &pos, "T")) return false; i += 2; continue; }
    if ((c == 'e' && n1 == 'e') || (c == 'e' && n1 == 'a')) { if (!append_token(out, out_len, &pos, "m")) return false; i++; continue; }
    if (c == 'o' && n1 == 'o') { if (!append_token(out, out_len, &pos, "o")) return false; i++; continue; }
    if ((c == 'o' && n1 == 'u') || (c == 'o' && n1 == 'w')) { if (!append_token(out, out_len, &pos, "t")) return false; i++; continue; }
    if ((c == 'a' && n1 == 'i') || (c == 'a' && n1 == 'y')) { if (!append_token(out, out_len, &pos, "d")) return false; i++; continue; }
    if ((c == 'o' && n1 == 'i') || (c == 'o' && n1 == 'y')) { if (!append_token(out, out_len, &pos, "u")) return false; i++; continue; }
    if (c == 'o' && n1 == 'a') { if (!append_token(out, out_len, &pos, "b")) return false; i++; continue; }
    if (c == 'a' && n1 == 'r') { if (!append_token(out, out_len, &pos, "nR")) return false; i++; continue; }
    if ((c == 'e' || c == 'i' || c == 'u') && n1 == 'r') { if (!append_token(out, out_len, &pos, "k")) return false; i++; continue; }
    if (c == 'o' && n1 == 'r') { if (!append_token(out, out_len, &pos, "eR")) return false; i++; continue; }

    // Skip doubled identical consonants (e.g. "tt" -> "T", "ll" -> "L")
    if (c == n1 && strchr("bcdfgklmnprstvz", c)) continue;

    // Silent trailing 'e'
    if (c == 'e' && i == len - 1 && len > 2) continue;

    const char* ph = nullptr;
    switch (c) {
      case 'a': ph = "a"; break;
      case 'b': ph = "B"; break;
      case 'c': ph = (n1 == 'e' || n1 == 'i' || n1 == 'y') ? "S" : "K"; break;
      case 'd': ph = "D"; break;
      case 'e': ph = "f"; break;
      case 'f': ph = "F"; break;
      case 'g': ph = (n1 == 'e' || n1 == 'i' || n1 == 'y') ? "q" : "G"; break;
      case 'h': ph = "h"; break;
      case 'i': ph = "g"; break;
      case 'j': ph = "q"; break;
      case 'k': ph = "K"; break;
      case 'l': ph = "L"; break;
      case 'm': ph = "M"; break;
      case 'n': ph = "N"; break;
      case 'o': ph = "n"; break;
      case 'p': ph = "P"; break;
      case 'q': ph = "K"; break;
      case 'r': ph = "R"; break;
      case 's': ph = "S"; break;
      case 't': ph = "T"; break;
      case 'u': ph = "c"; break;
      case 'v': ph = "V"; break;
      case 'w': ph = "W"; break;
      case 'x': ph = "KS"; break;
      case 'y': ph = (i == len - 1) ? "m" : "Y"; break;
      case 'z': ph = "Z"; break;
      default:  ph = ""; break;
    }
    if (ph[0] && !append_token(out, out_len, &pos, ph)) return false;
  }
  return pos > 0;
}

static bool phrase_to_phonemes(const char* phrase, char* out, size_t out_len, bool* used_fallback) {
  if (used_fallback) *used_fallback = false;
  char buf[PHRASE_LEN];
  strlcpy(buf, phrase, sizeof(buf));
  out[0] = '\0';
  size_t pos = 0;

  char* saveptr = nullptr;
  char* tok = strtok_r(buf, " ", &saveptr);
  while (tok != nullptr) {
    if (pos > 0 && !append_token(out, out_len, &pos, " ")) return false;

    const char* known = lookup_word_phoneme(tok);
    if (known) {
      if (!append_token(out, out_len, &pos, known)) return false;
    } else {
      char fb[48];
      if (!word_g2p_fallback(tok, fb, sizeof(fb))) return false;
      if (!append_token(out, out_len, &pos, fb)) return false;
      if (used_fallback) *used_fallback = true;
    }
    tok = strtok_r(nullptr, " ", &saveptr);
  }

  size_t plen = strlen(out);
  return plen >= ESP_MN_MIN_PHRASE_LEN && plen < ESP_MN_MAX_PHRASE_LEN;
}

// ------------------------------------------------------------ phrase setup

static void collect(const char* raw_phrase, const voice_intent_t* intent) {
  char phrase[PHRASE_LEN];
  normalize_into(phrase, sizeof(phrase), raw_phrase);
  size_t len = strlen(phrase);
  if (len < ESP_MN_MIN_PHRASE_LEN || len >= ESP_MN_MAX_PHRASE_LEN) return;

  char phonemes[PHRASE_LEN];
  bool used_fb = false;
  if (!phrase_to_phonemes(phrase, phonemes, sizeof(phonemes), &used_fb)) return;

  for (size_t i = 0; i < s_candidate_count; ++i) {
    if (strcmp(s_candidates[i].phrase, phrase) == 0 ||
        strcmp(s_candidates[i].phonemes, phonemes) == 0) {
      if (!same_intent(&s_candidates[i].intent, intent)) {
        // Two channels of the same type in the same room (e.g. 2 bedroom lights)
        // safely promote to VOICE_INTENT_ROOM_TYPE instead of dropping the phrase.
        if (s_candidates[i].intent.state == intent->state &&
            (s_candidates[i].intent.kind == VOICE_INTENT_SINGLE ||
             s_candidates[i].intent.kind == VOICE_INTENT_ROOM_TYPE) &&
            intent->kind == VOICE_INTENT_SINGLE &&
            s_candidates[i].intent.room[0] &&
            strcmp(s_candidates[i].intent.room, intent->room) == 0 &&
            strcmp(s_candidates[i].intent.type, intent->type) == 0) {
          s_candidates[i].intent.kind = VOICE_INTENT_ROOM_TYPE;
          s_candidates[i].intent.device_id[0] = '\0';
          s_candidates[i].intent.channel[0] = '\0';
        } else {
          s_candidates[i].occurrences++;
        }
      }
      return;
    }
  }
  if (s_candidate_count < MAX_PHRASES) {
    strlcpy(s_candidates[s_candidate_count].phrase, phrase, PHRASE_LEN);
    strlcpy(s_candidates[s_candidate_count].phonemes, phonemes, PHRASE_LEN);
    s_candidates[s_candidate_count].intent = *intent;
    s_candidates[s_candidate_count].occurrences = 1;
    s_candidate_count++;
    if (used_fb) {
      ESP_LOGW(TAG, "G2P fallback for \"%s\" -> \"%s\"", phrase, phonemes);
    }
  }
}

bool parser_init(void) {
  if (!s_entries) {
    s_entries = static_cast<command_entry_t*>(
        heap_caps_calloc(MAX_PHRASES, sizeof(command_entry_t), MALLOC_CAP_SPIRAM));
  }
  if (!s_candidates) {
    s_candidates = static_cast<phrase_candidate_t*>(
        heap_caps_calloc(MAX_PHRASES, sizeof(phrase_candidate_t), MALLOC_CAP_SPIRAM));
  }
  if (!s_entries || !s_candidates) {
    ESP_LOGE(TAG, "PSRAM alloc failed for phrases");
    return false;
  }

  srmodel_list_t* models = sr_models_get();
  if (!models) {
    ESP_LOGE(TAG, "sr_models_get() returned null");
    return false;
  }
  // esp-sr's handle lookup takes char* (not const), so the name lives in a
  // writable static.
  static char mn_name[] = "mn5q8_en";
  s_mn = esp_mn_handle_from_name(mn_name);
  if (!s_mn) {
    ESP_LOGE(TAG, "esp_mn_handle_from_name failed for %s", mn_name);
    return false;
  }
  s_mn_data = s_mn->create(mn_name, MN_DURATION_MS);
  if (!s_mn_data) {
    ESP_LOGE(TAG, "s_mn->create failed for %s", mn_name);
    return false;
  }
  if (s_mn->set_det_threshold) {
    s_mn->set_det_threshold(s_mn_data, MN_DET_THRESHOLD);
  }
  ESP_LOGI(TAG, "%s ready: rate=%d chunk=%d duration=%dms thr=%.2f lang=%s",
           mn_name,
           s_mn->get_samp_rate ? s_mn->get_samp_rate(s_mn_data) : 16000,
           s_mn->get_samp_chunksize(s_mn_data),
           MN_DURATION_MS,
           MN_DET_THRESHOLD,
           s_mn->get_language ? s_mn->get_language(s_mn_data) : "?");
  return true;
}

bool parser_refresh(void) {
  if (!s_mn || !s_mn_data || !registry_loaded()) return false;
  esp_mn_commands_free();
  if (esp_mn_commands_alloc(s_mn, s_mn_data) != ESP_OK) return false;
  s_entry_count = 0;
  s_candidate_count = 0;

  // 1. Global Master Commands
  voice_intent_t all_on = {};
  all_on.matched = true;
  all_on.state = true;
  all_on.kind = VOICE_INTENT_ALL;
  voice_intent_t all_off = all_on;
  all_off.state = false;
  collect("all devices on", &all_on);
  collect("turn on all devices", &all_on);
  collect("all devices off", &all_off);
  collect("turn off all devices", &all_off);

  char room[32], type[16], dev_name[64], phrase[PHRASE_LEN];

  // 2. Specific room + type and friendly device-name commands
  for (size_t i = 0; i < registry_count(); ++i) {
    const voice_device_t* d = registry_at(i);
    if (!d || !d->device_id[0] || !d->channel[0]) continue;

    voice_intent_t on = {};
    on.matched = true;
    on.state = true;
    on.kind = VOICE_INTENT_SINGLE;
    strlcpy(on.device_id, d->device_id, sizeof(on.device_id));
    strlcpy(on.channel, d->channel, sizeof(on.channel));
    voice_intent_t off = on;
    off.state = false;

    normalize_into(room, sizeof(room), d->room);
    classify_type(type, sizeof(type), d);
    strlcpy(on.room, room, sizeof(on.room));
    strlcpy(off.room, room, sizeof(off.room));
    strlcpy(on.type, type, sizeof(on.type));
    strlcpy(off.type, type, sizeof(off.type));

    if (room[0]) {
      // With "the"
      snprintf(phrase, sizeof(phrase), "turn on the %s %s", room, type);
      collect(phrase, &on);
      snprintf(phrase, sizeof(phrase), "turn off the %s %s", room, type);
      collect(phrase, &off);

      // Without "the"
      snprintf(phrase, sizeof(phrase), "turn on %s %s", room, type);
      collect(phrase, &on);
      snprintf(phrase, sizeof(phrase), "turn off %s %s", room, type);
      collect(phrase, &off);

      // Short natural: "<room> <type> on/off"
      snprintf(phrase, sizeof(phrase), "%s %s on", room, type);
      collect(phrase, &on);
      snprintf(phrase, sizeof(phrase), "%s %s off", room, type);
      collect(phrase, &off);

      // Distinct verb: "switch on/off <room> <type>"
      snprintf(phrase, sizeof(phrase), "switch on %s %s", room, type);
      collect(phrase, &on);
      snprintf(phrase, sizeof(phrase), "switch off %s %s", room, type);
      collect(phrase, &off);
    }

    // Channel's own name (e.g. "ceiling light", "table fan", "exhaust fan")
    normalize_into(dev_name, sizeof(dev_name), d->name);
    if (dev_name[0]) {
      snprintf(phrase, sizeof(phrase), "turn on %s", dev_name);
      collect(phrase, &on);
      snprintf(phrase, sizeof(phrase), "turn off %s", dev_name);
      collect(phrase, &off);
      snprintf(phrase, sizeof(phrase), "%s on", dev_name);
      collect(phrase, &on);
      snprintf(phrase, sizeof(phrase), "%s off", dev_name);
      collect(phrase, &off);
    }
  }

  // 3. Direct natural and type-wide commands (Light and Fan)
  static const char* types[] = {"light", "fan"};
  for (const char* t : types) {
    voice_intent_t on = {};
    on.matched = true;
    on.state = true;
    on.kind = VOICE_INTENT_TYPE_WIDE;
    strlcpy(on.type, t, sizeof(on.type));
    voice_intent_t off = on;
    off.state = false;

    // "turn on the light" / "turn off the light" (with "the")
    snprintf(phrase, sizeof(phrase), "turn on the %s", t);
    collect(phrase, &on);
    snprintf(phrase, sizeof(phrase), "turn off the %s", t);
    collect(phrase, &off);

    // "turn on light" / "turn off light" (without "the")
    snprintf(phrase, sizeof(phrase), "turn on %s", t);
    collect(phrase, &on);
    snprintf(phrase, sizeof(phrase), "turn off %s", t);
    collect(phrase, &off);

    // Distinct verb: "switch on the light" / "switch off the light"
    snprintf(phrase, sizeof(phrase), "switch on the %s", t);
    collect(phrase, &on);
    snprintf(phrase, sizeof(phrase), "switch off the %s", t);
    collect(phrase, &off);

    // "switch on light" / "switch off light"
    snprintf(phrase, sizeof(phrase), "switch on %s", t);
    collect(phrase, &on);
    snprintf(phrase, sizeof(phrase), "switch off %s", t);
    collect(phrase, &off);

    // "light on" / "light off"
    snprintf(phrase, sizeof(phrase), "%s on", t);
    collect(phrase, &on);
    snprintf(phrase, sizeof(phrase), "%s off", t);
    collect(phrase, &off);

    // "turn on all lights" / "all lights on"
    snprintf(phrase, sizeof(phrase), "turn on all %ss", t);
    collect(phrase, &on);
    snprintf(phrase, sizeof(phrase), "all %ss on", t);
    collect(phrase, &on);

    // "turn off all lights" / "all lights off"
    snprintf(phrase, sizeof(phrase), "turn off all %ss", t);
    collect(phrase, &off);
    snprintf(phrase, sizeof(phrase), "all %ss off", t);
    collect(phrase, &off);
  }

  for (size_t i = 0; i < s_candidate_count && s_entry_count < MAX_PHRASES; ++i) {
    if (s_candidates[i].occurrences != 1) continue; // ambiguous phrase, drop

    if (s_mn->check_speech_command &&
        s_mn->check_speech_command(s_mn_data, s_candidates[i].phonemes) == 0) {
      ESP_LOGW(TAG, "invalid mn5 phonemes skipped: \"%s\" (%s)",
               s_candidates[i].phrase, s_candidates[i].phonemes);
      continue;
    }

    int id = (int)s_entry_count + 1; // command_id >= 1 per Espressif docs
    // MultiNet5 reads phrase->string directly as phonemes.
    esp_err_t err = esp_mn_commands_add(id, s_candidates[i].phonemes);
    if (err == ESP_OK) {
      s_entries[s_entry_count].id = id;
      s_entries[s_entry_count].intent = s_candidates[i].intent;
      strlcpy(s_entries[s_entry_count].intent.phrase, s_candidates[i].phrase,
              sizeof(s_entries[s_entry_count].intent.phrase));
      ESP_LOGI(TAG, "cmd[%2d] \"%s\" -> [%s]",
               id, s_candidates[i].phrase, s_candidates[i].phonemes);
      s_entry_count++;
    }
  }

  esp_mn_error_t* errors = esp_mn_commands_update();
  if (errors && errors->num > 0) {
    ESP_LOGW(TAG, "MultiNet rejected %d generated phrases", errors->num);
  } else {
    ESP_LOGI(TAG, "registered %u MultiNet5 commands successfully", (unsigned)s_entry_count);
  }
  esp_mn_active_commands_print();
  return true;
}

// ------------------------------------------------------------- recognition

voice_intent_t parser_from_pcm(int16_t* samples, size_t sample_count) {
  voice_intent_t result = {};
  if (!s_mn || !s_mn_data || !samples || !sample_count) return result;
  parser_start_session();
  const int chunk = s_mn->get_samp_chunksize(s_mn_data);
  for (size_t offset = 0; offset + (size_t)chunk <= sample_count; offset += chunk) {
    if (s_mn->detect(s_mn_data, samples + offset) == ESP_MN_STATE_DETECTED) {
      esp_mn_results_t* recognized = s_mn->get_results(s_mn_data);
      if (recognized && recognized->num > 0 && recognized->prob[0] >= MN_DET_THRESHOLD) {
        ESP_LOGI(TAG, "MultiNet match: cmd_id=%d prob=%.3f",
                 recognized->command_id[0], recognized->prob[0]);
        return parser_from_multinet_id(recognized->command_id[0]);
      }
    }
  }
  return result;
}

void parser_start_session(void) {
  if (s_mn && s_mn_data && s_mn->clean) {
    s_mn->clean(s_mn_data);
  }
}

int parser_process_chunk_state(const int16_t* chunk, voice_intent_t* out_intent) {
  if (!s_mn || !s_mn_data || !chunk || !out_intent) return ESP_MN_STATE_DETECTING;

  esp_mn_state_t mn_state = s_mn->detect(s_mn_data, const_cast<int16_t*>(chunk));
  if (mn_state == ESP_MN_STATE_DETECTED) {
    esp_mn_results_t* recognized = s_mn->get_results(s_mn_data);
    if (recognized && recognized->num > 0) {
      for (int k = 0; k < recognized->num && k < 3; ++k) {
        voice_intent_t cand = parser_from_multinet_id(recognized->command_id[k]);
        ESP_LOGI(TAG, "MN5 cand[%d]: id=%d prob=%.3f phrase=\"%s\"",
                 k, recognized->command_id[k], recognized->prob[k],
                 cand.phrase[0] ? cand.phrase : "?");
      }
      if (recognized->prob[0] >= MN_DET_THRESHOLD) {
        *out_intent = parser_from_multinet_id(recognized->command_id[0]);
        if (out_intent->matched) {
          return ESP_MN_STATE_DETECTED;
        }
      } else {
        ESP_LOGW(TAG, "MultiNet match rejected: prob %.3f < %.2f",
                 recognized->prob[0], MN_DET_THRESHOLD);
      }
    }
    return ESP_MN_STATE_DETECTING;
  }

  if (mn_state == ESP_MN_STATE_TIMEOUT) {
    esp_mn_results_t* recognized = s_mn->get_results(s_mn_data);
    ESP_LOGW(TAG, "MultiNet timeout (heard CTC: \"%s\")",
             (recognized && recognized->string[0]) ? recognized->string : "");
    if (s_mn->clean) {
      s_mn->clean(s_mn_data);
    }
    return ESP_MN_STATE_TIMEOUT;
  }

  return ESP_MN_STATE_DETECTING;
}

bool parser_process_chunk(const int16_t* chunk, voice_intent_t* out_intent) {
  return parser_process_chunk_state(chunk, out_intent) == ESP_MN_STATE_DETECTED;
}

voice_intent_t parser_listen_stream(uint32_t timeout_ms) {
  voice_intent_t result = {};
  if (!s_mn || !s_mn_data) return result;

  i2s_mic_flush();
  parser_start_session();

  const int chunk = s_mn->get_samp_chunksize(s_mn_data);
  if (chunk <= 0 || chunk > 512) return result;
  int16_t chunk_buf[512];

  uint32_t start_ms = millis();
  ESP_LOGI(TAG, "streaming command listener active (timeout %ums)...", (unsigned)timeout_ms);

  while (millis() - start_ms < timeout_ms) {
    size_t samples_read = i2s_mic_read_chunk(chunk_buf, chunk, 100);
    if (samples_read != (size_t)chunk) {
      vTaskDelay(pdMS_TO_TICKS(1));
      continue;
    }

    i2s_mic_preprocess(chunk_buf, chunk, 1.5f);
    int state = parser_process_chunk_state(chunk_buf, &result);
    if (state == ESP_MN_STATE_DETECTED) return result;
    if (state == ESP_MN_STATE_TIMEOUT) break;
  }

  ESP_LOGW(TAG, "listening window ended (no command matched)");
  return result;
}

voice_intent_t parser_from_text(const char* raw) {
  voice_intent_t intent = {};
  if (!raw) return intent;
  char text[192];
  normalize_into(text, sizeof(text), raw);
  if (!text[0]) {
    strlcpy(intent.error, "nothing said", sizeof(intent.error));
    return intent;
  }

  if (strstr(text, "turn on") || strstr(text, "switch on") || strstr(text, "switching on")) intent.state = true;
  else if (strstr(text, "turn off") || strstr(text, "switch off") || strstr(text, "switching off")) intent.state = false;
  else {
    strlcpy(intent.error, "action not recognized", sizeof(intent.error));
    return intent;
  }

  if (strstr(text, "all lights") || strstr(text, "all light")) {
    intent.matched = true;
    intent.kind = VOICE_INTENT_TYPE_WIDE;
    strlcpy(intent.type, "light", sizeof(intent.type));
    return intent;
  }
  if (strstr(text, "all fans") || strstr(text, "all fan")) {
    intent.matched = true;
    intent.kind = VOICE_INTENT_TYPE_WIDE;
    strlcpy(intent.type, "fan", sizeof(intent.type));
    return intent;
  }
  if (strstr(text, "everything") || strstr(text, "all devices")) {
    intent.matched = true;
    intent.kind = VOICE_INTENT_ALL;
    return intent;
  }

  static const char* type_words[] = {"light", "lights", "bulb", "bulbs", "fan", "fans", "switch", "switches", "socket", "sockets", "plug", "plugs"};
  for (const char* word : type_words) {
    if (has_word(text, word)) {
      if (strncmp(word, "light", 5) == 0 || strncmp(word, "bulb", 4) == 0) strlcpy(intent.type, "light", sizeof(intent.type));
      else if (strncmp(word, "fan", 3) == 0) strlcpy(intent.type, "fan", sizeof(intent.type));
      else if (strncmp(word, "socket", 6) == 0 || strncmp(word, "plug", 4) == 0) strlcpy(intent.type, "socket", sizeof(intent.type));
      else strlcpy(intent.type, "switch", sizeof(intent.type));
      break;
    }
  }
  if (!intent.type[0]) {
    strlcpy(intent.error, "device type not recognized", sizeof(intent.error));
    return intent;
  }

  // Room: prefer rooms that actually exist in the registry.
  char room[32] = "";
  for (size_t i = 0; i < registry_count(); ++i) {
    const voice_device_t* d = registry_at(i);
    if (!d->room[0]) continue;
    char d_room[32];
    normalize_into(d_room, sizeof(d_room), d->room);
    if (d_room[0] && strstr(text, d_room)) {
      strlcpy(room, d_room, sizeof(room));
      break;
    }
  }
  if (!room[0]) {
    static const char* rooms[] = {"bathroom", "bedroom", "kitchen", "living room", "living", "dining", "hall", "study", "garage"};
    for (const char* candidate : rooms) {
      if (strstr(text, candidate)) {
        strlcpy(room, candidate, sizeof(room));
        break;
      }
    }
  }

  char digits[192];
  number_digits_into(digits, sizeof(digits), text);
  int numeric = -1;
  for (int i = 1; i <= 999; ++i) {
    char formatted[12];
    snprintf(formatted, sizeof(formatted), "%03d", i);
    if (strstr(digits, formatted)) {
      numeric = i;
      break;
    }
  }

  if (room[0]) {
    strlcpy(intent.room, room, sizeof(intent.room));
    intent.kind = VOICE_INTENT_ROOM_TYPE;
    intent.matched = true; // expands to every matching channel in the room
    return intent;
  }
  if (numeric < 0) {
    strlcpy(intent.error, "target is not specific", sizeof(intent.error));
    return intent;
  }

  // "turn on light one zero one" -> nth channel of that type
  int ordinal = 0;
  for (size_t i = 0; i < registry_count(); ++i) {
    const voice_device_t* d = registry_at(i);
    char type[16];
    classify_type(type, sizeof(type), d);
    if (strcmp(type, intent.type) != 0) continue;
    if (++ordinal == numeric) {
      intent.matched = true;
      intent.kind = VOICE_INTENT_SINGLE;
      strlcpy(intent.device_id, d->device_id, sizeof(intent.device_id));
      strlcpy(intent.channel, d->channel, sizeof(intent.channel));
      return intent;
    }
  }
  strlcpy(intent.error, "device not found", sizeof(intent.error));
  return intent;
}

voice_intent_t parser_from_multinet_id(int command_id) {
  voice_intent_t result = {};
  for (size_t i = 0; i < s_entry_count; ++i) {
    if (s_entries[i].id == command_id) return s_entries[i].intent;
  }
  return result;
}

// -------------------------------------------------------------- expansion

bool parser_intent_to_request(const voice_intent_t* intent, char* out, size_t out_len) {
  if (!intent || !intent->matched || !out || out_len == 0) return false;
  if (!registry_loaded()) return false;

  const voice_device_t* targets[VOICE_MAX_COMMANDS];
  size_t n = 0;
  for (size_t i = 0; i < registry_count() && n < VOICE_MAX_COMMANDS; ++i) {
    const voice_device_t* d = registry_at(i);
    bool hit = false;
    switch (intent->kind) {
      case VOICE_INTENT_SINGLE:
        hit = strcmp(d->device_id, intent->device_id) == 0 && strcmp(d->channel, intent->channel) == 0;
        break;
      case VOICE_INTENT_TYPE_WIDE: {
        char type[16];
        classify_type(type, sizeof(type), d);
        hit = strcmp(type, intent->type) == 0;
        break;
      }
      case VOICE_INTENT_ROOM_TYPE: {
        char room[32], type[16];
        normalize_into(room, sizeof(room), d->room);
        classify_type(type, sizeof(type), d);
        hit = strcmp(room, intent->room) == 0 && (!intent->type[0] || strcmp(type, intent->type) == 0);
        break;
      }
      case VOICE_INTENT_ALL:
        hit = true;
        break;
      default:
        break;
    }
    if (hit) targets[n++] = d;
  }
  if (n == 0) return false;

  uint32_t now = millis();
  char request_id[13];
  snprintf(request_id, sizeof(request_id), "ci%08lx", (unsigned long)now);
  int off = snprintf(out, out_len,
                     "{\"v\":1,\"request_id\":\"%s\",\"ts\":%lu,\"op\":\"command.batch\",\"commands\":[",
                     request_id, (unsigned long)(now / 1000));
  if (off <= 0 || (size_t)off >= out_len) return false;
  for (size_t i = 0; i < n; ++i) {
    off += snprintf(out + off, out_len - (size_t)off,
                    "%s{\"device_id\":\"%s\",\"channel\":\"%s\",\"state\":\"%s\"}",
                    i ? "," : "", targets[i]->device_id, targets[i]->channel,
                    intent->state ? "ON" : "OFF");
    if (off <= 0 || (size_t)off >= out_len) return false;
  }
  snprintf(out + off, out_len - (size_t)off, "]}");
  return true;
}

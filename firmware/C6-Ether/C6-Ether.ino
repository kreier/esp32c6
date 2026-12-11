#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <HTTPClient.h>
#include <HTTPUpdate.h>
#include <WiFiClientSecure.h>
#include <Update.h>
#include <esp_wifi.h>
#include <esp_ota_ops.h>
#include <time.h>
#include <BLE.h>
#include "SpectraTypes.h"

extern "C" {
  #include "esp_ieee802154.h"
}

// ===================== CONFIGURATION =====================
#define FIRMWARE_VERSION "0.4.0"
#define RGB_LED_PIN      8     // ESP32-C6 SuperMini onboard WS2812 RGB LED
#define BOOT_BTN_PIN     9     // ESP32-C6 SuperMini BOOT button (active LOW)
#define BOOT_HOLD_MS     3000  // Hold BOOT for 3s to enter Wi-Fi Config Portal

const char* MDNS_HOST          = "c6-scanner";        // http://c6-scanner.local
const char* AP_SETUP_SSID      = "C6-Spectrum-Setup"; // Captive portal SSID
const char* OTA_GITHUB_URL     = "https://github.com/kreier/esp32c6/releases/latest/download/SpectraC6.ino.bin";
const char* OTA_PAGES_URL      = "https://kreier.github.io/esp32c6/firmware/SpectraC6.ino.bin";

const uint32_t WIFI_DWELL_MS     = 220;   // ~2.9s for Wi-Fi CH 1-13
const uint32_t BLE_SCAN_TIME_SEC = 4;     // 4s BLE scan
const uint32_t Z154_DWELL_MS     = 90;    // ~1.44s for 802.15.4 CH 11-26
const uint32_t SCAN_INTERVAL_MS  = 30000; // Background scan every 30s (20 samples / 10 min)
// =========================================================

WebServer server(80);
DNSServer dnsServer;
Preferences prefs;

bool isPortalMode = false;
bool passiveMode  = true;  // Default: Passive Eco (zero Wi-Fi probes / BLE SCAN_REQ)
String savedSsid  = "";
String savedPass  = "";

String latestJsonPayload = "{\"app\":\"SpectraC6\",\"version\":\"" FIRMWARE_VERSION "\",\"status\":\"initializing\",\"wifi\":[],\"ble\":[],\"ieee154\":[],\"channels\":[0,0,0,0,0,0,0,0,0,0,0,0,0],\"channels_154\":[0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0]}";
unsigned long lastScanTime = 0;
bool scanInProgress = false;
bool otaInProgress = false;

unsigned long bootPressStart = 0;
bool bootHandled = false;
unsigned long lastPortalBlink = 0;
bool portalLedPhase = false;

// ===================== AUTONOMOUS C6 RAM HISTORY BUFFERS =====================
static ChannelBucket   chanHist[CHAN_HIST_SLOTS];
static uint16_t        chanHistHead = 0;
static uint16_t        chanHistCount = 0;

static uint32_t        curBucketTs = 0;
static uint16_t        curChanSamples = 0;
static uint32_t        curWifiSum[13] = {0};
static uint32_t        cur154Sum[16] = {0};

static SensorHistEntry sensorHist[SENSOR_HIST_SLOTS];
static uint16_t        sensorHistHead = 0;
static uint16_t        sensorHistCount = 0;
static SensorAccum     curSensors[MAX_ACTIVE_SENSORS];

static DailyBattEntry  battHist[BATT_HIST_SLOTS];
static uint16_t        battHistHead = 0;
static uint16_t        battHistCount = 0;

static WifiSeenEntry   wifiReg[WIFI_REG_MAX];
static I154SeenEntry   i154Reg[I154_REG_MAX];

// ===================== TIME & MAC HELPERS =====================
uint32_t currentEpochOrUptime(bool* isUtc = nullptr) {
  time_t now = time(nullptr);
  if (now > 1700000000) {
    if (isUtc) *isUtc = true;
    return (uint32_t)now;
  }
  if (isUtc) *isUtc = false;
  return (uint32_t)(millis() / 1000);
}

bool parseMacBytes(const char* s, uint8_t out[6]) {
  unsigned int b[6];
  if (sscanf(s, "%x:%x:%x:%x:%x:%x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) {
    return false;
  }
  for (int i = 0; i < 6; i++) out[i] = (uint8_t)b[i];
  return true;
}

String fmtMacBytes(const uint8_t m[6]) {
  char buf[18];
  snprintf(buf, sizeof(buf), "%02x:%02x:%02x:%02x:%02x:%02x",
           m[0], m[1], m[2], m[3], m[4], m[5]);
  return String(buf);
}

// ===================== RGB LED INDICATOR =====================
void setLedColor(uint8_t r, uint8_t g, uint8_t b) {
  rgbLedWrite(RGB_LED_PIN, r, g, b);
}

void setStatusLed(LedState state) {
  switch (state) {
    case LED_BOOT:      setLedColor(24, 24, 24); break; // Soft White
    case LED_IDLE_LAN:  setLedColor(0, 22, 6);   break; // Soft Green
    case LED_PORTAL:    setLedColor(40, 18, 0);  break; // Amber
    case LED_WIFI_SCAN: setLedColor(0, 30, 36);  break; // Cyan
    case LED_BLE_SCAN:  setLedColor(0, 0, 52);   break; // Blue
    case LED_154_SCAN:  setLedColor(36, 0, 44);  break; // Magenta / Purple
    case LED_OTA:       setLedColor(44, 38, 12); break; // Bright Warm White
    case LED_ERROR:     setLedColor(52, 0, 0);   break; // Red
  }
}

void restoreIdleLed() {
  setStatusLed(isPortalMode ? LED_PORTAL : LED_IDLE_LAN);
}

// ===================== 10-MINUTE & REGISTRY RECORDING =====================
void commit10MinBucket() {
  if (curBucketTs == 0 || curChanSamples == 0) return;

  ChannelBucket& cb = chanHist[chanHistHead];
  cb.ts = curBucketTs;
  cb.samples = curChanSamples;
  for (int i = 0; i < 13; i++) {
    uint32_t v = (curWifiSum[i] * 10 + curChanSamples / 2) / curChanSamples;
    cb.wifiAvgX10[i] = v > 255 ? 255 : (uint8_t)v;
  }
  for (int i = 0; i < 16; i++) {
    uint32_t v = (cur154Sum[i] * 10 + curChanSamples / 2) / curChanSamples;
    cb.z154AvgX10[i] = v > 255 ? 255 : (uint8_t)v;
  }
  chanHistHead = (chanHistHead + 1) % CHAN_HIST_SLOTS;
  if (chanHistCount < CHAN_HIST_SLOTS) chanHistCount++;

  // Commit per-sensor 10-minute averages
  for (int i = 0; i < MAX_ACTIVE_SENSORS; i++) {
    SensorAccum& sa = curSensors[i];
    if (!sa.used) continue;
    SensorHistEntry& se = sensorHist[sensorHistHead];
    memcpy(se.mac, sa.mac, 6);
    se.ts = curBucketTs;
    se.tempX100 = sa.tempCount > 0 ? (int16_t)(sa.tempSumX100 / (int32_t)sa.tempCount) : INT16_MIN;
    se.humX100  = sa.humCount > 0 ? (uint16_t)(sa.humSumX100 / sa.humCount) : 0xFFFF;
    se.batt     = sa.battCount > 0 ? (uint8_t)(sa.battSum / sa.battCount) : 255;
    se.rssi     = sa.rssiCount > 0 ? (int8_t)(sa.rssiSum / (int32_t)sa.rssiCount) : -99;
    se.samples  = sa.rssiCount;
    sensorHistHead = (sensorHistHead + 1) % SENSOR_HIST_SLOTS;
    if (sensorHistCount < SENSOR_HIST_SLOTS) sensorHistCount++;
  }

  // Reset accumulators
  curChanSamples = 0;
  memset(curWifiSum, 0, sizeof(curWifiSum));
  memset(cur154Sum, 0, sizeof(cur154Sum));
  memset(curSensors, 0, sizeof(curSensors));
}

void ensureCurrentBucket(uint32_t nowTs) {
  uint32_t bucketTs = (nowTs / 600) * 600;
  if (curBucketTs == 0) {
    curBucketTs = bucketTs;
  } else if (bucketTs != curBucketTs) {
    commit10MinBucket();
    curBucketTs = bucketTs;
  }
}

void recordDailyBattery(const uint8_t mac[6], uint32_t nowTs, uint8_t batt) {
  uint32_t dayTs = (nowTs / 86400) * 86400;
  for (uint16_t i = 0; i < battHistCount; i++) {
    uint16_t idx = (battHistHead + BATT_HIST_SLOTS - 1 - i) % BATT_HIST_SLOTS;
    if (battHist[idx].dayTs == dayTs && memcmp(battHist[idx].mac, mac, 6) == 0) {
      battHist[idx].battSum += batt;
      battHist[idx].samples++;
      return;
    }
  }
  DailyBattEntry& db = battHist[battHistHead];
  memcpy(db.mac, mac, 6);
  db.dayTs = dayTs;
  db.battSum = batt;
  db.samples = 1;
  battHistHead = (battHistHead + 1) % BATT_HIST_SLOTS;
  if (battHistCount < BATT_HIST_SLOTS) battHistCount++;
}

void accumulateSensorSample(const uint8_t mac[6], const String& name, const SensorReading& s, int8_t rssi, uint32_t nowTs) {
  if (!s.hasTemp && !s.hasHum && !s.hasBatt) return;
  if (s.hasBatt) {
    recordDailyBattery(mac, nowTs, (uint8_t)s.battery);
  }
  int freeSlot = -1;
  for (int i = 0; i < MAX_ACTIVE_SENSORS; i++) {
    if (curSensors[i].used && memcmp(curSensors[i].mac, mac, 6) == 0) {
      freeSlot = i;
      break;
    }
    if (!curSensors[i].used && freeSlot < 0) freeSlot = i;
  }
  if (freeSlot < 0) return;

  SensorAccum& sa = curSensors[freeSlot];
  if (!sa.used) {
    memset(&sa, 0, sizeof(sa));
    sa.used = true;
    memcpy(sa.mac, mac, 6);
  }
  if (name.length() > 0) {
    strncpy(sa.name, name.c_str(), sizeof(sa.name) - 1);
  }
  if (s.hasTemp) { sa.tempSumX100 += (int32_t)lroundf(s.tempC * 100.0f); sa.tempCount++; }
  if (s.hasHum)  { sa.humSumX100 += (uint32_t)lroundf(s.humidity * 100.0f); sa.humCount++; }
  if (s.hasBatt) { sa.battSum += (uint16_t)s.battery; sa.battCount++; }
  sa.rssiSum += rssi;
  sa.rssiCount++;
}

void updateWifiRegistry(const uint8_t bssid[6], const String& ssid, uint8_t ch, uint8_t genCode, int8_t rssi, uint32_t nowTs) {
  int target = -1;
  uint32_t oldestTs = UINT32_MAX;
  int oldestIdx = 0;

  for (int i = 0; i < WIFI_REG_MAX; i++) {
    if (wifiReg[i].used && memcmp(wifiReg[i].bssid, bssid, 6) == 0) {
      target = i;
      break;
    }
    if (!wifiReg[i].used && target < 0) {
      target = i;
    } else if (wifiReg[i].used && wifiReg[i].lastSeenTs < oldestTs) {
      oldestTs = wifiReg[i].lastSeenTs;
      oldestIdx = i;
    }
  }
  if (target < 0) target = oldestIdx;

  WifiSeenEntry& e = wifiReg[target];
  if (!e.used || memcmp(e.bssid, bssid, 6) != 0) {
    memset(&e, 0, sizeof(e));
    e.used = true;
    memcpy(e.bssid, bssid, 6);
    e.maxRssi = rssi;
  }
  if (ssid != "<Hidden SSID>" || e.ssid[0] == '\0') {
    strncpy(e.ssid, ssid.c_str(), sizeof(e.ssid) - 1);
  }
  e.ch = ch;
  e.genCode = genCode;
  e.lastRssi = rssi;
  if (rssi > e.maxRssi) e.maxRssi = rssi;
  e.lastSeenTs = nowTs;
  e.seenCount++;
  e.live = true;
}

void updateI154Registry(const I154NodeSummary& nd, uint32_t nowTs) {
  uint8_t protoCode = (nd.proto == "Zigbee") ? 1 : 2;
  uint16_t panVal = (uint16_t)strtoul(nd.pan.c_str(), nullptr, 16);

  int target = -1;
  uint32_t oldestTs = UINT32_MAX;
  int oldestIdx = 0;

  for (int i = 0; i < I154_REG_MAX; i++) {
    if (i154Reg[i].used &&
        i154Reg[i].protoCode == protoCode &&
        i154Reg[i].pan == panVal &&
        strncmp(i154Reg[i].src, nd.src.c_str(), sizeof(i154Reg[i].src)) == 0) {
      target = i;
      break;
    }
    if (!i154Reg[i].used && target < 0) {
      target = i;
    } else if (i154Reg[i].used && i154Reg[i].lastSeenTs < oldestTs) {
      oldestTs = i154Reg[i].lastSeenTs;
      oldestIdx = i;
    }
  }
  if (target < 0) target = oldestIdx;

  I154SeenEntry& e = i154Reg[target];
  if (!e.used || e.protoCode != protoCode || e.pan != panVal || strncmp(e.src, nd.src.c_str(), sizeof(e.src)) != 0) {
    memset(&e, 0, sizeof(e));
    e.used = true;
    e.protoCode = protoCode;
    e.pan = panVal;
    strncpy(e.src, nd.src.c_str(), sizeof(e.src) - 1);
  }
  e.ch = nd.ch;
  strncpy(e.typeLabel, nd.typeLabel.c_str(), sizeof(e.typeLabel) - 1);
  e.lastRssi = nd.rssi;
  e.lqi = nd.lqi;
  e.lastSeenTs = nowTs;
  e.totalPkts += nd.pkts;
  e.live = true;
}

// ===================== IEEE 802.15.4 CAPTURE RING BUFFER =====================
static volatile I154RawFrame i154Queue[I154_QUEUE_SIZE];
static volatile uint8_t i154Head = 0;
static volatile uint8_t i154Tail = 0;

void IRAM_ATTR onI154ReceiveDone(uint8_t* frame, esp_ieee802154_frame_info_t* frame_info) {
  if (frame && frame_info && frame[0] >= 3) {
    uint8_t nextHead = (i154Head + 1) % I154_QUEUE_SIZE;
    if (nextHead != i154Tail) {
      uint8_t copyLen = frame[0];
      if (copyLen > I154_MAX_BYTES) copyLen = I154_MAX_BYTES;
      I154RawFrame& slot = const_cast<I154RawFrame&>(i154Queue[i154Head]);
      slot.ch   = frame_info->channel;
      slot.rssi = frame_info->rssi;
      slot.lqi  = frame_info->lqi;
      slot.len  = copyLen;
      for (uint8_t i = 0; i < copyLen; i++) {
        slot.data[i] = frame[1 + i];
      }
      i154Head = nextHead;
    }
  }
  if (frame) {
    esp_ieee802154_receive_handle_done(frame);
  }
}

static I154NodeSummary i154Nodes[MAX_I154_NODES];
static int i154NodeCount = 0;

String fmtHex16(uint16_t v) {
  char buf[8];
  snprintf(buf, sizeof(buf), "0x%04X", v);
  return String(buf);
}

String fmtExtAddr(const uint8_t* p) {
  char buf[20];
  snprintf(buf, sizeof(buf), "%02x:%02x:%02x:%02x:%02x:%02x",
           p[7], p[6], p[5], p[4], p[3], p[2]);
  return String(buf);
}

void decodeAndRecord154Frame(const I154RawFrame& f, int chActivity[16]) {
  if (f.ch >= 11 && f.ch <= 26) {
    chActivity[f.ch - 11]++;
  }
  if (f.len < 3) return;

  uint16_t fcf = f.data[0] | (f.data[1] << 8);
  uint8_t frameType = fcf & 0x07;
  bool secEnabled   = (fcf & 0x0008) != 0;
  bool panComp      = (fcf & 0x0040) != 0;
  bool seqSuppress  = (fcf & 0x0100) != 0;
  uint8_t dstMode   = (fcf >> 10) & 0x03;
  uint8_t frameVer  = (fcf >> 12) & 0x03;
  uint8_t srcMode   = (fcf >> 14) & 0x03;

  if (frameType == 2) return; // Skip raw ACK frames

  size_t idx = seqSuppress ? 2 : 3;
  uint16_t panId = 0xFFFF;
  bool hasPan = false;
  String dstStr = "-";
  String srcStr = "anon";

  if (dstMode == 2) {
    if (idx + 4 > f.len) return;
    panId = f.data[idx] | (f.data[idx + 1] << 8);
    hasPan = true;
    idx += 2;
    uint16_t d = f.data[idx] | (f.data[idx + 1] << 8);
    dstStr = fmtHex16(d);
    idx += 2;
  } else if (dstMode == 3) {
    if (idx + 10 > f.len) return;
    panId = f.data[idx] | (f.data[idx + 1] << 8);
    hasPan = true;
    idx += 2;
    dstStr = fmtExtAddr(&f.data[idx]);
    idx += 8;
  }

  if (srcMode != 0) {
    if (!panComp || dstMode == 0) {
      if (idx + 2 > f.len) return;
      uint16_t sPan = f.data[idx] | (f.data[idx + 1] << 8);
      if (!hasPan) { panId = sPan; hasPan = true; }
      idx += 2;
    }
    if (srcMode == 2) {
      if (idx + 2 > f.len) return;
      uint16_t s = f.data[idx] | (f.data[idx + 1] << 8);
      srcStr = fmtHex16(s);
      idx += 2;
    } else if (srcMode == 3) {
      if (idx + 8 > f.len) return;
      srcStr = fmtExtAddr(&f.data[idx]);
      idx += 8;
    }
  }

  String proto = "Zigbee";
  String typeLabel = "Frame";

  if (frameVer >= 2) {
    proto = "Thread / Matter";
    if (frameType == 0)      typeLabel = "Enhanced Beacon";
    else if (frameType == 1) typeLabel = secEnabled ? "Thread/Matter Data" : "MLE / Mesh";
    else if (frameType == 3) typeLabel = "2015 MAC Cmd";
    else                     typeLabel = "2015 Frame";
  } else {
    if (frameType == 0) {
      if (idx + 3 < f.len && f.data[idx + 2] == 0x03) {
        proto = "Thread / Matter";
        typeLabel = "Thread Beacon";
      } else {
        proto = "Zigbee";
        typeLabel = (srcStr == "0x0000") ? "Coordinator Beacon" : "Router Beacon";
      }
    } else if (frameType == 1) {
      if (!secEnabled && idx < f.len && ((f.data[idx] & 0xE0) == 0x60 || f.data[idx] == 0x41)) {
        proto = "Thread / Matter";
        typeLabel = "6LoWPAN / MLE";
      } else {
        proto = "Zigbee";
        typeLabel = secEnabled ? "NWK Encrypted Data" : "Data";
      }
    } else if (frameType == 3) {
      proto = "Zigbee";
      typeLabel = "MAC Command";
    }
  }

  String panStr = hasPan ? fmtHex16(panId) : "0x----";

  for (int i = 0; i < i154NodeCount; i++) {
    if (i154Nodes[i].ch == f.ch &&
        i154Nodes[i].proto == proto &&
        i154Nodes[i].pan == panStr &&
        i154Nodes[i].src == srcStr) {
      i154Nodes[i].pkts++;
      i154Nodes[i].rssi = f.rssi;
      i154Nodes[i].lqi = f.lqi;
      i154Nodes[i].typeLabel = typeLabel;
      return;
    }
  }

  if (i154NodeCount < MAX_I154_NODES) {
    i154Nodes[i154NodeCount++] = {
      f.ch, f.rssi, f.lqi, 1, proto, typeLabel, panStr, srcStr, dstStr
    };
  }
}

void drainI154Queue(int chActivity[16]) {
  while (i154Tail != i154Head) {
    I154RawFrame copy;
    const volatile I154RawFrame& slot = i154Queue[i154Tail];
    copy.ch = slot.ch;
    copy.rssi = slot.rssi;
    copy.lqi = slot.lqi;
    copy.len = slot.len;
    for (uint8_t i = 0; i < copy.len; i++) copy.data[i] = slot.data[i];
    i154Tail = (i154Tail + 1) % I154_QUEUE_SIZE;
    decodeAndRecord154Frame(copy, chActivity);
  }
}

// ===================== JSON & SENSOR PARSERS =====================
String jsonEscape(const String& s) {
  String out;
  out.reserve(s.length() + 8);
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '\"') out += "\\\"";
    else if (c == '\\') out += "\\\\";
    else if (c == '\b') out += "\\b";
    else if (c == '\f') out += "\\f";
    else if (c == '\n') out += "\\n";
    else if (c == '\r') out += "\\r";
    else if (c == '\t') out += "\\t";
    else if ((uint8_t)c >= 0x20) out += c;
  }
  return out;
}

const char* getVendorName(uint16_t companyId) {
  switch (companyId) {
    case 0x004C: return "Apple";
    case 0x0075: return "Samsung";
    case 0x0006: return "Microsoft";
    case 0x00E0: return "Google";
    case 0x038F: return "Xiaomi";
    case 0x0157: return "Huami/Amazfit";
    case 0x000D: return "Texas Instruments";
    case 0x0059: return "Nordic Semi";
    case 0x02E5: return "Espressif";
    case 0x0087: return "Garmin";
    case 0x0171: return "Amazon";
    case 0x0822: return "Goodix";
    case 0x00D2: return "Dialog Semi";
    default:     return "Unknown";
  }
}

SensorReading parseEnvironmentalServiceData(const String& svcDataUuid, const uint8_t* buf, size_t len) {
  SensorReading out;
  String uuidLower = svcDataUuid;
  uuidLower.toLowerCase();

  // 1. Xiaomi MiBeacon (0xFE95)
  if (uuidLower.indexOf("fe95") >= 0 && len >= 5) {
    uint16_t frameCtrl = buf[0] | (buf[1] << 8);
    uint16_t productId = buf[2] | (buf[3] << 8);
    bool isEncrypted   = (frameCtrl & 0x0008) != 0;
    bool hasMac        = (frameCtrl & 0x0010) != 0;
    bool hasCapability = (frameCtrl & 0x0020) != 0;
    bool hasObject     = (frameCtrl & 0x0040) != 0;

    char header[32];
    snprintf(header, sizeof(header), "MiBeacon 0x%04X", productId);
    if (isEncrypted) { out.text = String(header) + " (Encrypted)"; return out; }
    if (!hasObject)  { out.text = String(header) + " (No Obj)";    return out; }

    size_t idx = 5;
    if (hasMac) idx += 6;
    if (hasCapability) {
      if (idx >= len) { out.text = String(header); return out; }
      uint8_t cap = buf[idx++];
      if ((cap & 0x20) != 0) idx += 2;
    }

    String readings = "";
    while (idx + 3 <= len) {
      uint16_t objId = buf[idx] | (buf[idx + 1] << 8);
      uint8_t objLen = buf[idx + 2];
      idx += 3;
      if (idx + objLen > len) break;

      if (objId == 0x1004 && objLen >= 2) {
        int16_t rawT = (int16_t)(buf[idx] | (buf[idx + 1] << 8));
        out.hasTemp = true; out.tempC = rawT / 10.0f;
        readings += String(out.tempC, 1) + "°C ";
      } else if (objId == 0x1006 && objLen >= 2) {
        uint16_t rawH = buf[idx] | (buf[idx + 1] << 8);
        out.hasHum = true; out.humidity = rawH / 10.0f;
        readings += String(out.humidity, 1) + "% ";
      } else if (objId == 0x100A && objLen >= 1) {
        out.hasBatt = true; out.battery = buf[idx];
        readings += "Batt:" + String(out.battery) + "% ";
      } else if (objId == 0x100D && objLen >= 4) {
        int16_t rawT  = (int16_t)(buf[idx] | (buf[idx + 1] << 8));
        uint16_t rawH = buf[idx + 2] | (buf[idx + 3] << 8);
        out.hasTemp = true; out.tempC = rawT / 10.0f;
        out.hasHum  = true; out.humidity = rawH / 10.0f;
        readings += String(out.tempC, 1) + "°C " + String(out.humidity, 1) + "% ";
      }
      idx += objLen;
    }
    out.text = readings.length() > 0 ? readings : String(header);
    return out;
  }

  // 2. Qingping (0xFDCD)
  if (uuidLower.indexOf("fdcd") >= 0 && len >= 8) {
    size_t idx = 8;
    String readings = "";
    while (idx + 2 <= len) {
      uint8_t dataId  = buf[idx];
      uint8_t dataLen = buf[idx + 1];
      idx += 2;
      if (idx + dataLen > len) break;

      if (dataId == 0x01 && dataLen >= 4) {
        int16_t rawT  = (int16_t)(buf[idx] | (buf[idx + 1] << 8));
        uint16_t rawH = buf[idx + 2] | (buf[idx + 3] << 8);
        out.hasTemp = true; out.tempC = rawT / 10.0f;
        out.hasHum  = true; out.humidity = rawH / 10.0f;
        readings += String(out.tempC, 1) + "°C " + String(out.humidity, 1) + "% ";
      } else if (dataId == 0x02 && dataLen >= 1) {
        out.hasBatt = true; out.battery = buf[idx];
        readings += "Batt:" + String(out.battery) + "% ";
      }
      idx += dataLen;
    }
    out.text = readings;
    return out;
  }

  // 3. PVVX / ATC (0x181A)
  if (uuidLower.indexOf("181a") >= 0) {
    if (len == 15) {
      int16_t rawT  = (int16_t)(buf[6] | (buf[7] << 8));
      uint16_t rawH = buf[8] | (buf[9] << 8);
      out.hasTemp = true; out.tempC = rawT / 100.0f;
      out.hasHum  = true; out.humidity = rawH / 100.0f;
      out.hasBatt = true; out.battery = buf[12];
      out.text = String(out.tempC, 2) + "°C " + String(out.humidity, 2) + "% Batt:" + String(out.battery) + "%";
      return out;
    } else if (len == 13) {
      int16_t rawT = (int16_t)((buf[6] << 8) | buf[7]);
      out.hasTemp = true; out.tempC = rawT / 10.0f;
      out.hasHum  = true; out.humidity = buf[8];
      out.hasBatt = true; out.battery = buf[9];
      out.text = String(out.tempC, 1) + "°C " + String(buf[8]) + "% Batt:" + String(out.battery) + "%";
      return out;
    }
  }
  return out;
}

String decodePayloadHint(uint16_t companyId, const uint8_t* data, size_t len, const String& svcUuid, const String& mac, bool& isBle5) {
  if (companyId == 0x004C && len >= 3) {
    switch (data[2]) {
      case 0x02: isBle5 = false; return "iBeacon";
      case 0x05: isBle5 = true;  return "AirDrop";
      case 0x07: isBle5 = true;  return "AirPods / Beats";
      case 0x09: isBle5 = true;  return "AirPlay Target";
      case 0x0C: isBle5 = true;  return "Handoff";
      case 0x10: isBle5 = true;  return "Nearby Info";
      case 0x12: isBle5 = true;  return "Find My / AirTag";
      case 0x16: isBle5 = true;  return "Find My Accessory";
      default:   isBle5 = true;  return "Continuity 0x" + String(data[2], HEX);
    }
  }
  if (companyId == 0x0075 && len >= 4) {
    isBle5 = true;
    if (data[2] == 0x42) return "SmartThings / Continuity";
    if (data[2] == 0x02) return "Galaxy Nearby / Buds";
    return "Samsung Beacon";
  }
  if (companyId == 0x0006 && len >= 4) {
    isBle5 = true;
    if (data[2] == 0x01 && data[3] == 0x09) return "Windows CDP / Nearby";
    return "Swift Pair";
  }
  if (svcUuid.indexOf("fe95") >= 0 || svcUuid.indexOf("fdcd") >= 0 || svcUuid.indexOf("181a") >= 0 || mac.startsWith("58:2d:34")) {
    isBle5 = false;
    return "Env Sensor";
  }
  if (svcUuid.indexOf("fef3") >= 0) { isBle5 = true;  return "Fast Pair"; }
  if (svcUuid.indexOf("fff6") >= 0) { isBle5 = true;  return "Matter BLE"; }
  if (svcUuid.indexOf("ffe0") >= 0) { isBle5 = false; return "BLE UART (0xFFE0)"; }
  return "-";
}

const char* phyStr(BLEPhy p) {
  switch (p) {
    case BLEPhy::PHY_2M:    return "2M";
    case BLEPhy::PHY_Coded: return "Coded";
    default:                return "1M";
  }
}

const char* advTypeStr(BLEAdvType t) {
  switch (t) {
    case BLEAdvType::ConnectableScannable: return "ADV_IND";
    case BLEAdvType::ConnectableDirected:  return "ADV_DIRECT";
    case BLEAdvType::ScannableUndirected:  return "ADV_SCAN";
    case BLEAdvType::NonConnectable:       return "NONCONN";
    case BLEAdvType::DirectedHighDuty:     return "DIR_HI";
    case BLEAdvType::DirectedLowDuty:      return "DIR_LO";
    default:                               return "ADV";
  }
}

const char* getWifiGeneration(const wifi_ap_record_t* ap, uint8_t* outCode = nullptr) {
  if (!ap) { if (outCode) *outCode = 0; return "Unknown"; }
  if (ap->phy_11ax) { if (outCode) *outCode = 6; return "Wi-Fi 6"; }
  if (ap->phy_11n)  { if (outCode) *outCode = 4; return "Wi-Fi 4"; }
  if (ap->phy_11g)  { if (outCode) *outCode = 3; return "Wi-Fi 3"; }
  if (ap->phy_11b)  { if (outCode) *outCode = 1; return "Wi-Fi 1"; }
  if (outCode) *outCode = 0;
  return "Unknown";
}

const char* genCodeToStr(uint8_t c) {
  switch (c) {
    case 6: return "Wi-Fi 6";
    case 4: return "Wi-Fi 4";
    case 3: return "Wi-Fi 3";
    case 1: return "Wi-Fi 1";
    default: return "Unknown";
  }
}

// ===================== FULL TRI-RADIO SCAN CYCLE =====================
void runFullScanCycle(bool forceActive = false) {
  if (otaInProgress) return;
  scanInProgress = true;

  bool useActive = forceActive || !passiveMode;
  bool isUtc = false;
  uint32_t nowTs = currentEpochOrUptime(&isUtc);
  ensureCurrentBucket(nowTs);

  for (int i = 0; i < WIFI_REG_MAX; i++) wifiReg[i].live = false;
  for (int i = 0; i < I154_REG_MAX; i++) i154Reg[i].live = false;

  int channelCounts[14] = {0};
  int wifi6Count = 0, wifi4Count = 0, wifiLegacyCount = 0;

  // 1. Wi-Fi Scan (Cyan LED) - passive=true sends ZERO probe requests
  setStatusLed(LED_WIFI_SCAN);
  int n = WiFi.scanNetworks(false, true, !useActive, WIFI_DWELL_MS);
  String wifiJson = "[";
  for (int i = 0; i < n; i++) {
    int ch = WiFi.channel(i);
    if (ch >= 1 && ch <= 13) channelCounts[ch]++;

    const wifi_ap_record_t* ap = reinterpret_cast<const wifi_ap_record_t*>(WiFi.getScanInfoByIndex(i));
    uint8_t genCode = 0;
    const char* gen = getWifiGeneration(ap, &genCode);
    if (genCode == 6) wifi6Count++;
    else if (genCode == 4) wifi4Count++;
    else wifiLegacyCount++;

    String ssid = WiFi.SSID(i);
    if (ssid.length() == 0) ssid = "<Hidden SSID>";
    String bssidStr = WiFi.BSSIDstr(i);
    bssidStr.toLowerCase();
    int rssi = WiFi.RSSI(i);

    uint8_t bssidBytes[6] = {0};
    if (parseMacBytes(bssidStr.c_str(), bssidBytes)) {
      updateWifiRegistry(bssidBytes, ssid, (uint8_t)ch, genCode, (int8_t)rssi, nowTs);
    }

    if (i > 0) wifiJson += ",";
    wifiJson += "{\"ch\":" + String(ch) +
                ",\"rssi\":" + String(rssi) +
                ",\"gen\":\"" + String(gen) + "\"" +
                ",\"bssid\":\"" + bssidStr + "\"" +
                ",\"ssid\":\"" + jsonEscape(ssid) + "\"}";
  }
  wifiJson += "]";
  WiFi.scanDelete();

  server.handleClient();
  if (isPortalMode) dnsServer.processNextRequest();
  delay(60);

  // 2. BLE Scan (Blue LED) - passive captures Xiaomi/Qingping/PVVX with zero SCAN_REQ
  setStatusLed(LED_BLE_SCAN);
  int ble4Count = 0, ble5Count = 0;
  BLEScan bleScan = BLE.getScan();
  bleScan.setActiveScan(useActive);
  bleScan.clearResults();
  BLEScan::Results results = bleScan.startBlocking(BLE_SCAN_TIME_SEC * 1000);
  int totalBle = results.size();

  String bleJson = "[";
  int bleIdx = 0;
  for (const BLEAdvertisedDevice& device : results) {
    String mac = device.getAddress().toString();
    mac.toLowerCase();
    size_t payloadLen = device.getPayloadLength();

    String svcUuid = device.haveServiceUUID() ? device.getServiceUUID().toString() : "";
    svcUuid.toLowerCase();
    String svcDataUuid = device.haveServiceData() ? device.getServiceDataUUID(0).toString() : "";
    svcDataUuid.toLowerCase();
    String combinedUuid = svcUuid + " " + svcDataUuid;

    uint16_t companyId = 0xFFFF;
    String vendor = "Unknown";
    SensorReading sensor;
    bool isLegacy = device.isLegacyAdvertisement();
    bool isBle5 = (!isLegacy || payloadLen > 31);

    size_t mfgLen = 0;
    const uint8_t* mfgData = device.haveManufacturerData() ? device.getManufacturerData(&mfgLen) : nullptr;
    if (mfgData && mfgLen >= 2) {
      companyId = mfgData[0] | (mfgData[1] << 8);
      vendor = getVendorName(companyId);
    }

    String hint = decodePayloadHint(companyId, mfgData, mfgLen, combinedUuid, mac, isBle5);

    if (device.haveServiceData()) {
      for (size_t sIdx = 0; sIdx < device.getServiceDataCount(); sIdx++) {
        size_t sLen = 0;
        const uint8_t* sPtr = device.getServiceData(sIdx, &sLen);
        if (sPtr && sLen > 0) {
          String sUuid = device.getServiceDataUUID(sIdx).toString();
          SensorReading candidate = parseEnvironmentalServiceData(sUuid, sPtr, sLen);
          if (candidate.text.length() > 0) {
            sensor = candidate;
            break;
          }
        }
      }
    }

    if (companyId == 0x038F || combinedUuid.indexOf("fe95") >= 0 || combinedUuid.indexOf("fdcd") >= 0 || combinedUuid.indexOf("181a") >= 0 || mac.startsWith("58:2d:34")) {
      vendor = "Xiaomi/Qingping";
    } else if (companyId == 0x00E0 || combinedUuid.indexOf("fef3") >= 0) {
      vendor = "Google";
    }

    if (isBle5) ble5Count++;
    else ble4Count++;

    String name = device.haveName() ? device.getName() : "";
    int rssi = device.getRSSI();

    uint8_t macBytes[6] = {0};
    if ((sensor.hasTemp || sensor.hasHum || sensor.hasBatt) && parseMacBytes(mac.c_str(), macBytes)) {
      accumulateSensorSample(macBytes, name, sensor, (int8_t)rssi, nowTs);
    }

    // Finer BLE PHY / PDU metadata
    String pdu = isLegacy ? "Legacy" : (device.getPeriodicInterval() > 0 ? "Periodic" : "Extended");
    String phy = isLegacy ? "1M" : (String(phyStr(device.getPrimaryPhy())) + "/" + String(phyStr(device.getSecondaryPhy())));
    String addrType = (device.getAddressType() == BTAddress::Public || device.getAddressType() == BTAddress::PublicID) ? "Public" : "Random";

    if (bleIdx++ > 0) bleJson += ",";
    bleJson += "{\"mac\":\"" + mac + "\"" +
               ",\"rssi\":" + String(rssi) +
               ",\"ver\":\"" + String(isBle5 ? "BLE 5.x" : "BLE 4.x") + "\"" +
               ",\"pdu\":\"" + pdu + "\"" +
               ",\"phy\":\"" + phy + "\"" +
               ",\"adv\":\"" + String(advTypeStr(device.getAdvType())) + "\"" +
               ",\"addr_type\":\"" + addrType + "\"" +
               ",\"plen\":" + String(payloadLen) +
               ",\"vendor\":\"" + jsonEscape(vendor) + "\"" +
               ",\"type\":\"" + jsonEscape(hint) + "\"" +
               ",\"name\":\"" + jsonEscape(name) + "\"" +
               ",\"sensor\":\"" + jsonEscape(sensor.text) + "\"";
    if (device.haveTXPower())  bleJson += ",\"tx_pwr\":" + String(device.getTXPower());
    if (device.haveAppearance()) bleJson += ",\"app\":" + String(device.getAppearance());
    if (svcUuid.length() > 0)  bleJson += ",\"svc\":\"" + jsonEscape(svcUuid) + "\"";
    if (sensor.hasTemp) bleJson += ",\"temp_c\":" + String(sensor.tempC, 2);
    if (sensor.hasHum)  bleJson += ",\"humidity\":" + String(sensor.humidity, 1);
    if (sensor.hasBatt) bleJson += ",\"battery\":" + String(sensor.battery);
    bleJson += "}";
  }
  bleJson += "]";

  server.handleClient();
  if (isPortalMode) dnsServer.processNextRequest();

  // 3. IEEE 802.15.4 Scan: Zigbee & Thread/Matter CH 11-26 (Magenta LED)
  setStatusLed(LED_154_SCAN);
  int ch154Activity[16] = {0};
  i154NodeCount = 0;
  i154Head = 0;
  i154Tail = 0;

  esp_ieee802154_event_cb_list_t cbList = {};
  cbList.rx_done_cb = onI154ReceiveDone;
  esp_ieee802154_event_callback_list_register(cbList);

  if (esp_ieee802154_enable() == ESP_OK) {
    esp_ieee802154_set_promiscuous(true);
    esp_ieee802154_set_rx_when_idle(true);

    for (uint8_t ch = 11; ch <= 26; ch++) {
      esp_ieee802154_set_channel(ch);
      esp_ieee802154_receive();
      unsigned long startCh = millis();
      while (millis() - startCh < Z154_DWELL_MS) {
        drainI154Queue(ch154Activity);
        if (esp_ieee802154_get_state() == ESP_IEEE802154_RADIO_IDLE) {
          esp_ieee802154_receive();
        }
        delay(4);
      }
      drainI154Queue(ch154Activity);
    }

    esp_ieee802154_sleep();
    esp_ieee802154_disable();
  }
  esp_ieee802154_event_callback_list_unregister();

  // Accumulate channel counts into current 10-min bucket
  curChanSamples++;
  for (int ch = 1; ch <= 13; ch++) curWifiSum[ch - 1] += channelCounts[ch];
  for (int i = 0; i < 16; i++) cur154Sum[i] += ch154Activity[i];

  int zigbeeCount = 0, threadCount = 0;
  String z154Json = "[";
  for (int i = 0; i < i154NodeCount; i++) {
    const auto& nd = i154Nodes[i];
    updateI154Registry(nd, nowTs);
    if (nd.proto == "Zigbee") zigbeeCount++;
    else threadCount++;
    if (i > 0) z154Json += ",";
    z154Json += "{\"ch\":" + String(nd.ch) +
                ",\"rssi\":" + String(nd.rssi) +
                ",\"lqi\":" + String(nd.lqi) +
                ",\"proto\":\"" + jsonEscape(nd.proto) + "\"" +
                ",\"type\":\"" + jsonEscape(nd.typeLabel) + "\"" +
                ",\"pan\":\"" + jsonEscape(nd.pan) + "\"" +
                ",\"src\":\"" + jsonEscape(nd.src) + "\"" +
                ",\"dst\":\"" + jsonEscape(nd.dst) + "\"" +
                ",\"pkts\":" + String(nd.pkts) + "}";
  }
  z154Json += "]";

  String chJson = "[";
  for (int ch = 1; ch <= 13; ch++) {
    if (ch > 1) chJson += ",";
    chJson += String(channelCounts[ch]);
  }
  chJson += "]";

  String ch154Json = "[";
  for (int i = 0; i < 16; i++) {
    if (i > 0) ch154Json += ",";
    ch154Json += String(ch154Activity[i]);
  }
  ch154Json += "]";

  String modeStr = isPortalMode ? ("Field AP (" + String(AP_SETUP_SSID) + ")") : ("LAN (" + WiFi.SSID() + ")");
  String ipStr = isPortalMode ? WiFi.softAPIP().toString() : WiFi.localIP().toString();

  latestJsonPayload = "{\"app\":\"SpectraC6\""
                      ",\"version\":\"" FIRMWARE_VERSION "\""
                      ",\"board\":\"esp32-c6-supermini\""
                      ",\"scan_mode\":\"" + String(useActive ? "active" : "passive") + "\"" +
                      ",\"passive_default\":" + String(passiveMode ? "true" : "false") +
                      ",\"ts\":" + String(nowTs) +
                      ",\"utc\":" + String(isUtc ? "true" : "false") +
                      ",\"uptime_s\":" + String(millis() / 1000) +
                      ",\"mode\":\"" + jsonEscape(modeStr) + "\"" +
                      ",\"ip\":\"" + ipStr + "\"" +
                      ",\"mdns\":\"" + String(MDNS_HOST) + ".local\"" +
                      ",\"free_heap\":" + String(ESP.getFreeHeap()) +
                      ",\"wifi_total\":" + String(n) +
                      ",\"wifi6\":" + String(wifi6Count) +
                      ",\"wifi4\":" + String(wifi4Count) +
                      ",\"wifi_legacy\":" + String(wifiLegacyCount) +
                      ",\"ble_total\":" + String(totalBle) +
                      ",\"ble5\":" + String(ble5Count) +
                      ",\"ble4\":" + String(ble4Count) +
                      ",\"z154_total\":" + String(i154NodeCount) +
                      ",\"zigbee_total\":" + String(zigbeeCount) +
                      ",\"thread_total\":" + String(threadCount) +
                      ",\"hist_channels\":" + String(chanHistCount) +
                      ",\"hist_sensors\":" + String(sensorHistCount) +
                      ",\"channels\":" + chJson +
                      ",\"channels_154\":" + ch154Json +
                      ",\"wifi\":" + wifiJson +
                      ",\"ble\":" + bleJson +
                      ",\"ieee154\":" + z154Json + "}";

  Serial.println("#SPECTRA:" + latestJsonPayload);

  restoreIdleLed();
  lastScanTime = millis();
  scanInProgress = false;
}

// ===================== STREAMED HISTORY JSON BUILDER =====================
void streamHistoryJson(Print& out, bool includeLiveSnapshot = false) {
  bool isUtc = false;
  uint32_t nowTs = currentEpochOrUptime(&isUtc);

  out.print("{\"app\":\"SpectraC6\",\"version\":\"" FIRMWARE_VERSION "\"");
  out.print(",\"ts\":"); out.print(nowTs);
  out.print(",\"utc\":"); out.print(isUtc ? "true" : "false");
  out.print(",\"passive_default\":"); out.print(passiveMode ? "true" : "false");
  out.print(",\"free_heap\":"); out.print(ESP.getFreeHeap());

  uint32_t ramBytes = sizeof(chanHist) + sizeof(sensorHist) + sizeof(battHist) + sizeof(wifiReg) + sizeof(i154Reg);
  out.print(",\"capacity\":{\"chan_slots\":"); out.print(CHAN_HIST_SLOTS);
  out.print(",\"sensor_slots\":"); out.print(SENSOR_HIST_SLOTS);
  out.print(",\"batt_slots\":"); out.print(BATT_HIST_SLOTS);
  out.print(",\"wifi_slots\":"); out.print(WIFI_REG_MAX);
  out.print(",\"z154_slots\":"); out.print(I154_REG_MAX);
  out.print(",\"ram_bytes\":"); out.print(ramBytes);
  out.print("}");

  if (includeLiveSnapshot) {
    out.print(",\"snapshot\":");
    out.print(latestJsonPayload);
  }

  // 1. 10-min channel congestion history
  out.print(",\"channels_10m\":[");
  for (uint16_t i = 0; i < chanHistCount; i++) {
    uint16_t idx = (chanHistHead + CHAN_HIST_SLOTS - chanHistCount + i) % CHAN_HIST_SLOTS;
    const ChannelBucket& cb = chanHist[idx];
    if (i > 0) out.print(",");
    out.print("{\"ts\":"); out.print(cb.ts);
    out.print(",\"n\":"); out.print(cb.samples);
    out.print(",\"w\":[");
    for (int c = 0; c < 13; c++) { if (c > 0) out.print(","); out.print(cb.wifiAvgX10[c] / 10.0f, 1); }
    out.print("],\"z\":[");
    for (int c = 0; c < 16; c++) { if (c > 0) out.print(","); out.print(cb.z154AvgX10[c] / 10.0f, 1); }
    out.print("]}");
  }
  out.print("]");

  // 2. 10-min sensor averages
  out.print(",\"sensors_10m\":[");
  for (uint16_t i = 0; i < sensorHistCount; i++) {
    uint16_t idx = (sensorHistHead + SENSOR_HIST_SLOTS - sensorHistCount + i) % SENSOR_HIST_SLOTS;
    const SensorHistEntry& se = sensorHist[idx];
    if (i > 0) out.print(",");
    out.print("{\"mac\":\""); out.print(fmtMacBytes(se.mac));
    out.print("\",\"ts\":"); out.print(se.ts);
    if (se.tempX100 != INT16_MIN) { out.print(",\"temp_c\":"); out.print(se.tempX100 / 100.0f, 2); }
    if (se.humX100 != 0xFFFF)     { out.print(",\"humidity\":"); out.print(se.humX100 / 100.0f, 1); }
    if (se.batt != 255)           { out.print(",\"battery\":"); out.print(se.batt); }
    out.print(",\"rssi\":"); out.print(se.rssi);
    out.print(",\"n\":"); out.print(se.samples);
    out.print("}");
  }
  out.print("]");

  // 3. Daily battery averages
  out.print(",\"daily_battery\":[");
  for (uint16_t i = 0; i < battHistCount; i++) {
    uint16_t idx = (battHistHead + BATT_HIST_SLOTS - battHistCount + i) % BATT_HIST_SLOTS;
    const DailyBattEntry& db = battHist[idx];
    if (i > 0) out.print(",");
    out.print("{\"mac\":\""); out.print(fmtMacBytes(db.mac));
    out.print("\",\"day_ts\":"); out.print(db.dayTs);
    out.print(",\"avg_batt\":"); out.print((float)db.battSum / db.samples, 1);
    out.print(",\"n\":"); out.print(db.samples);
    out.print("}");
  }
  out.print("]");

  // 4. Wi-Fi registry (1 row per BSSID: live or last_seen)
  out.print(",\"wifi_registry\":[");
  bool firstW = true;
  for (int i = 0; i < WIFI_REG_MAX; i++) {
    const WifiSeenEntry& e = wifiReg[i];
    if (!e.used) continue;
    if (!firstW) out.print(",");
    firstW = false;
    out.print("{\"bssid\":\""); out.print(fmtMacBytes(e.bssid));
    out.print("\",\"ssid\":\""); out.print(jsonEscape(String(e.ssid)));
    out.print("\",\"ch\":"); out.print(e.ch);
    out.print(",\"gen\":\""); out.print(genCodeToStr(e.genCode));
    out.print("\",\"last_rssi\":"); out.print(e.lastRssi);
    out.print(",\"max_rssi\":"); out.print(e.maxRssi);
    out.print(",\"last_ts\":"); out.print(e.lastSeenTs);
    out.print(",\"seen\":"); out.print(e.seenCount);
    out.print(",\"live\":"); out.print(e.live ? "true" : "false");
    out.print("}");
  }
  out.print("]");

  // 5. IEEE 802.15.4 nodes registry
  out.print(",\"z154_registry\":[");
  bool firstZ = true;
  for (int i = 0; i < I154_REG_MAX; i++) {
    const I154SeenEntry& e = i154Reg[i];
    if (!e.used) continue;
    if (!firstZ) out.print(",");
    firstZ = false;
    out.print("{\"proto\":\""); out.print(e.protoCode == 1 ? "Zigbee" : "Thread / Matter");
    out.print("\",\"ch\":"); out.print(e.ch);
    out.print(",\"pan\":\""); out.print(fmtHex16(e.pan));
    out.print("\",\"src\":\""); out.print(jsonEscape(String(e.src)));
    out.print("\",\"type\":\""); out.print(jsonEscape(String(e.typeLabel)));
    out.print("\",\"last_rssi\":"); out.print(e.lastRssi);
    out.print(",\"lqi\":"); out.print(e.lqi);
    out.print(",\"last_ts\":"); out.print(e.lastSeenTs);
    out.print(",\"pkts\":"); out.print(e.totalPkts);
    out.print(",\"live\":"); out.print(e.live ? "true" : "false");
    out.print("}");
  }
  out.print("]}");
}

class WebServerPrint : public Print {
  WebServer& _srv;
  String _buf;
public:
  WebServerPrint(WebServer& s) : _srv(s) { _buf.reserve(1024); }
  size_t write(uint8_t c) override {
    _buf += (char)c;
    if (_buf.length() >= 960) flush();
    return 1;
  }
  size_t write(const uint8_t* buffer, size_t size) override {
    for (size_t i = 0; i < size; i++) write(buffer[i]);
    return size;
  }
  void flush() override {
    if (_buf.length() > 0) {
      _srv.sendContent(_buf);
      _buf = "";
    }
  }
};

// ===================== EMBEDDED WEB UI =====================
const char INDEX_HTML[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>SpectraC6 - Multi-Protocol Monitor</title>
<style>
  :root {
    --bg:#0f172a; --card:#1e293b; --border:#334155;
    --text:#f8fafc; --muted:#94a3b8; --accent:#38bdf8;
    --w6:#22c55e; --w4:#eab308; --w3:#ef4444;
    --b5:#818cf8; --b4:#f472b6; --zb:#f59e0b; --th:#c084fc;
  }
  * { box-sizing:border-box; margin:0; padding:0; }
  body { font-family:system-ui,-apple-system,sans-serif; background:var(--bg); color:var(--text); padding:16px; max-width:1280px; margin:0 auto; }
  header { display:flex; flex-wrap:wrap; justify-content:space-between; align-items:center; gap:12px; margin-bottom:16px; }
  h1 { font-size:1.2rem; font-weight:700; }
  .controls { display:flex; flex-wrap:wrap; align-items:center; gap:8px; font-size:0.84rem; color:var(--muted); }
  .btn { background:var(--accent); color:#0f172a; border:none; padding:6px 12px; border-radius:6px; font-weight:600; cursor:pointer; text-decoration:none; font-size:0.8rem; display:inline-block; }
  .btn-sec { background:#334155; color:var(--text); }
  .btn-ota { background:#f59e0b; color:#0f172a; }
  .btn-gh  { background:#a855f7; color:#fff; }
  .btn:disabled { opacity:0.5; cursor:wait; }
  .stats { display:grid; grid-template-columns:repeat(auto-fit,minmax(160px,1fr)); gap:12px; margin-bottom:16px; }
  .stat-card { background:var(--card); border:1px solid var(--border); border-radius:8px; padding:12px; }
  .stat-label { font-size:0.72rem; color:var(--muted); text-transform:uppercase; letter-spacing:0.05em; }
  .stat-val { font-size:1.4rem; font-weight:700; margin-top:4px; }
  .panel { background:var(--card); border:1px solid var(--border); border-radius:8px; padding:16px; margin-bottom:16px; overflow-x:auto; }
  .panel h2 { font-size:0.98rem; margin-bottom:12px; color:var(--accent); }
  .chart { display:flex; align-items:flex-end; gap:6px; height:130px; padding-top:18px; border-bottom:1px solid var(--border); }
  .bar-col { flex:1; display:flex; flex-direction:column; align-items:center; height:100%; justify-content:flex-end; }
  .bar { width:100%; max-width:36px; background:var(--accent); border-radius:4px 4px 0 0; min-height:2px; }
  .bar.crowded { background:var(--w3); } .bar.moderate { background:var(--w4); } .bar.clear { background:var(--w6); }
  .bar.z154 { background:var(--th); }
  .bar-num { font-size:0.72rem; margin-bottom:3px; font-weight:600; }
  .bar-lbl { font-size:0.68rem; color:var(--muted); margin-top:5px; }
  table { width:100%; border-collapse:collapse; font-size:0.84rem; }
  th, td { text-align:left; padding:8px 10px; border-bottom:1px solid var(--border); white-space:nowrap; }
  th { color:var(--muted); font-weight:600; font-size:0.72rem; text-transform:uppercase; }
  .badge { padding:2px 8px; border-radius:999px; font-size:0.72rem; font-weight:700; color:#0f172a; }
  .bg-w6 { background:var(--w6); } .bg-w4 { background:var(--w4); } .bg-w3 { background:var(--w3); color:#fff; }
  .bg-b5 { background:var(--b5); } .bg-b4 { background:var(--b4); }
  .bg-zb { background:var(--zb); } .bg-th { background:var(--th); }
  .mono { font-family:ui-monospace,SFMono-Regular,Menlo,monospace; font-size:0.8rem; }
  .sensor { color:#34d399; font-weight:600; }
  .row-tools { display:flex; flex-wrap:wrap; gap:10px; align-items:center; }
  input[type="file"] { font-size:0.8rem; color:var(--muted); }
</style>
</head>
<body>
  <header>
    <h1>SpectraC6 &bull; 2.4 GHz Monitor <span id="verTag" class="mono" style="color:var(--muted);">v0.4.0</span></h1>
    <div class="controls">
      <span id="status">Loading...</span>
      <button class="btn" id="btnScan" onclick="triggerScan(true)">Scan Now (Active)</button>
      <button class="btn btn-sec" id="btnMode" onclick="toggleMode()">Mode: Passive</button>
      <a class="btn btn-sec" href="/api/export" download="spectrac6-export.json">Export Full JSON</a>
      <a class="btn btn-gh" href="https://kreier.github.io/esp32c6/" target="_blank" rel="noopener">Rich Studio (SQLite &amp; USB Flash)</a>
      <button class="btn btn-ota" id="btnOta" onclick="triggerGithubOta()">Update Firmware</button>
      <a class="btn btn-sec" href="/wifi">Wi-Fi Setup</a>
    </div>
  </header>

  <div class="stats">
    <div class="stat-card"><div class="stat-label">Wi-Fi APs (CH 1-13)</div><div class="stat-val" id="sWifi">-</div></div>
    <div class="stat-card"><div class="stat-label">Wi-Fi 6 / Wi-Fi 4</div><div class="stat-val" id="sWifiGen">-</div></div>
    <div class="stat-card"><div class="stat-label">BLE Devices</div><div class="stat-val" id="sBle">-</div></div>
    <div class="stat-card"><div class="stat-label">BLE 5.x / 4.x</div><div class="stat-val" id="sBleVer">-</div></div>
    <div class="stat-card"><div class="stat-label">Zigbee / Thread</div><div class="stat-val" id="s154">-</div></div>
    <div class="stat-card"><div class="stat-label">C6 10m Buckets</div><div class="stat-val" id="sHist">-</div></div>
  </div>

  <div class="panel">
    <h2>2.4 GHz Wi-Fi Channel Congestion (CH 1-13)</h2>
    <div class="chart" id="chChart"></div>
  </div>

  <div class="panel">
    <h2>IEEE 802.15.4 Activity (CH 11-26 &bull; Zigbee &amp; Thread/Matter)</h2>
    <div class="chart" id="zChart"></div>
  </div>

  <div class="panel">
    <h2>Zigbee &amp; Thread / Matter (IEEE 802.15.4)</h2>
    <table>
      <thead><tr><th>CH</th><th>Protocol</th><th>Frame Type</th><th>PAN ID</th><th>Source</th><th>Dest</th><th>RSSI</th><th>LQI</th><th>Pkts</th></tr></thead>
      <tbody id="zBody"></tbody>
    </table>
  </div>

  <div class="panel">
    <h2>Nearby Wi-Fi Networks</h2>
    <table>
      <thead><tr><th>CH</th><th>RSSI</th><th>Standard</th><th>SSID</th><th>BSSID</th></tr></thead>
      <tbody id="wifiBody"></tbody>
    </table>
  </div>

  <div class="panel">
    <h2>Nearby Bluetooth Low Energy (BLE) Devices</h2>
    <table>
      <thead><tr><th>RSSI</th><th>Version / PHY</th><th>PDU</th><th>Vendor</th><th>Type / Sensor</th><th>Name</th><th>MAC</th></tr></thead>
      <tbody id="bleBody"></tbody>
    </table>
  </div>

  <div class="panel">
    <h2>Firmware OTA &amp; USB Provisioning</h2>
    <div class="row-tools">
      <button class="btn btn-ota" onclick="triggerGithubOta()">Download &amp; Flash Latest GitHub Release</button>
      <form onsubmit="uploadLocalBin(event)" style="display:flex;gap:8px;align-items:center;flex-wrap:wrap;">
        <input type="file" id="binFile" accept=".bin" required>
        <button class="btn btn-sec" type="submit">Upload .bin OTA</button>
      </form>
      <a class="btn btn-gh" href="https://kreier.github.io/esp32c6/#flash" target="_blank" rel="noopener">USB Web Flasher (min_spiffs 1.9MB)</a>
    </div>
    <p id="otaMsg" class="mono" style="margin-top:10px;color:var(--muted);">Hold BOOT (GPIO9) for 3s anytime to open Wi-Fi Setup AP.</p>
  </div>

<script>
const esc = v => String(v ?? '').replace(/[&<>"']/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
let passiveDefault = true;

function badgeClass(val) {
  if (val === 'Wi-Fi 6') return 'bg-w6';
  if (val === 'Wi-Fi 4') return 'bg-w4';
  if (val === 'BLE 5.x') return 'bg-b5';
  if (val === 'BLE 4.x') return 'bg-b4';
  if (val === 'Zigbee')  return 'bg-zb';
  if (String(val).includes('Thread')) return 'bg-th';
  return 'bg-w3';
}

function render(data) {
  if (data.version) document.getElementById('verTag').textContent = 'v' + data.version;
  passiveDefault = data.passive_default !== false;
  document.getElementById('btnMode').textContent = passiveDefault ? 'Mode: Passive Eco' : 'Mode: Active';
  document.getElementById('sWifi').textContent = data.wifi_total ?? 0;
  document.getElementById('sWifiGen').textContent = `${data.wifi6 ?? 0} / ${data.wifi4 ?? 0}`;
  document.getElementById('sBle').textContent = data.ble_total ?? 0;
  document.getElementById('sBleVer').textContent = `${data.ble5 ?? 0} / ${data.ble4 ?? 0}`;
  document.getElementById('s154').textContent = `${data.zigbee_total ?? 0} / ${data.thread_total ?? 0}`;
  document.getElementById('sHist').textContent = `${data.hist_channels ?? 0} ch / ${data.hist_sensors ?? 0} env`;
  document.getElementById('status').textContent = `${data.mode || ''} | ${data.scan_mode || 'passive'} | Up ${data.uptime_s ?? 0}s`;

  const chart = document.getElementById('chChart');
  const maxVal = Math.max(1, ...(data.channels || [1]));
  chart.innerHTML = (data.channels || []).map((cnt, idx) => {
    const pct = Math.round((cnt / maxVal) * 100);
    const cls = cnt >= 5 ? 'crowded' : (cnt >= 2 ? 'moderate' : 'clear');
    return `<div class="bar-col"><div class="bar-num">${cnt}</div><div class="bar ${cls}" style="height:${Math.max(4, pct)}%"></div><div class="bar-lbl">CH${idx + 1}</div></div>`;
  }).join('');

  const zChart = document.getElementById('zChart');
  const maxZ = Math.max(1, ...(data.channels_154 || [1]));
  zChart.innerHTML = (data.channels_154 || []).map((cnt, idx) => {
    const pct = Math.round((cnt / maxZ) * 100);
    return `<div class="bar-col"><div class="bar-num">${cnt}</div><div class="bar z154" style="height:${Math.max(4, pct)}%"></div><div class="bar-lbl">${idx + 11}</div></div>`;
  }).join('');

  const zBody = document.getElementById('zBody');
  const nodes = (data.ieee154 || []).sort((a, b) => b.rssi - a.rssi);
  zBody.innerHTML = nodes.length ? nodes.map(n => `<tr>
    <td><strong>${n.ch}</strong></td>
    <td><span class="badge ${badgeClass(n.proto)}">${esc(n.proto)}</span></td>
    <td>${esc(n.type)}</td>
    <td class="mono">${esc(n.pan)}</td>
    <td class="mono">${esc(n.src)}</td>
    <td class="mono">${esc(n.dst)}</td>
    <td class="mono">${n.rssi} dBm</td>
    <td class="mono">${n.lqi}</td>
    <td>${n.pkts}</td>
  </tr>`).join('') : '<tr><td colspan="9" style="color:var(--muted);">No 802.15.4 frames captured in this cycle.</td></tr>';

  document.getElementById('wifiBody').innerHTML = (data.wifi || []).sort((a, b) => b.rssi - a.rssi).map(ap => `<tr>
    <td><strong>${ap.ch}</strong></td>
    <td class="mono">${ap.rssi} dBm</td>
    <td><span class="badge ${badgeClass(ap.gen)}">${esc(ap.gen)}</span></td>
    <td><strong>${esc(ap.ssid)}</strong></td>
    <td class="mono">${esc(ap.bssid)}</td>
  </tr>`).join('');

  document.getElementById('bleBody').innerHTML = (data.ble || []).sort((a, b) => b.rssi - a.rssi).map(dev => {
    const info = dev.sensor ? `<span class="sensor">${esc(dev.sensor)}</span>` : esc(dev.type);
    return `<tr>
      <td class="mono">${dev.rssi} dBm</td>
      <td><span class="badge ${badgeClass(dev.ver)}">${esc(dev.ver)}</span> <span class="mono">${esc(dev.phy || '1M')}</span></td>
      <td class="mono">${esc(dev.pdu || 'Legacy')}</td>
      <td><strong>${esc(dev.vendor)}</strong></td>
      <td>${info}</td>
      <td>${esc(dev.name || '-')}</td>
      <td class="mono">${esc(dev.mac)}</td>
    </tr>`;
  }).join('');
}

async function fetchStatus() {
  try {
    const res = await fetch('/api/status');
    render(await res.json());
  } catch (e) {
    document.getElementById('status').textContent = 'Scanning radio (retrying...)';
  }
}

async function triggerScan(active = true) {
  const btn = document.getElementById('btnScan');
  btn.disabled = true;
  document.getElementById('status').textContent = active ? 'Active Scan (Wi-Fi, BLE, 802.15.4)...' : 'Passive Scan...';
  try {
    const res = await fetch('/api/scan?active=' + (active ? '1' : '0'));
    render(await res.json());
  } catch (e) {}
  btn.disabled = false;
}

async function toggleMode() {
  const nextPassive = passiveDefault ? '0' : '1';
  try {
    const res = await fetch('/api/mode?passive=' + nextPassive, { method: 'POST' });
    const d = await res.json();
    passiveDefault = !!d.passive_default;
    document.getElementById('btnMode').textContent = passiveDefault ? 'Mode: Passive Eco' : 'Mode: Active';
  } catch (e) {}
}

async function triggerGithubOta() {
  if (!confirm('Download and flash the latest SpectraC6 OTA firmware from GitHub?')) return;
  const msg = document.getElementById('otaMsg');
  const btn = document.getElementById('btnOta');
  btn.disabled = true;
  msg.textContent = 'Downloading OTA binary from GitHub... Keep power connected!';
  try {
    const res = await fetch('/api/ota/github', { method: 'POST' });
    const data = await res.json();
    msg.textContent = data.message || JSON.stringify(data);
    if (data.ok) setTimeout(() => location.reload(), 8000);
  } catch (e) {
    msg.textContent = 'OTA request failed or device is rebooting: ' + e.message;
  }
  btn.disabled = false;
}

async function uploadLocalBin(ev) {
  ev.preventDefault();
  const file = document.getElementById('binFile').files[0];
  if (!file) return;
  const msg = document.getElementById('otaMsg');
  msg.textContent = 'Uploading ' + file.name + ' (' + file.size + ' bytes)...';
  const fd = new FormData();
  fd.append('firmware', file);
  try {
    const res = await fetch('/api/ota/upload', { method: 'POST', body: fd });
    const txt = await res.text();
    msg.textContent = txt;
    if (res.ok) setTimeout(() => location.reload(), 6000);
  } catch (e) {
    msg.textContent = 'Upload failed: ' + e.message;
  }
}

fetchStatus();
setInterval(fetchStatus, 5000);
</script>
</body>
</html>
)rawliteral";

const char WIFI_CONFIG_HTML[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>SpectraC6 - Wi-Fi Configuration</title>
<style>
  :root { --bg:#0f172a; --card:#1e293b; --border:#334155; --text:#f8fafc; --muted:#94a3b8; --accent:#38bdf8; --danger:#ef4444; }
  * { box-sizing:border-box; margin:0; padding:0; }
  body { font-family:system-ui,-apple-system,sans-serif; background:var(--bg); color:var(--text); padding:20px; max-width:480px; margin:0 auto; }
  .card { background:var(--card); border:1px solid var(--border); border-radius:10px; padding:20px; }
  h1 { font-size:1.25rem; margin-bottom:6px; color:var(--accent); }
  p { font-size:0.85rem; color:var(--muted); margin-bottom:16px; }
  label { display:block; font-size:0.8rem; color:var(--muted); margin-bottom:6px; text-transform:uppercase; }
  input { width:100%; padding:10px; border-radius:6px; border:1px solid var(--border); background:#0f172a; color:var(--text); font-size:0.95rem; margin-bottom:14px; }
  .btn { width:100%; padding:10px; border:none; border-radius:6px; background:var(--accent); color:#0f172a; font-weight:700; font-size:0.95rem; cursor:pointer; margin-bottom:10px; }
  .btn-danger { background:var(--danger); color:#fff; }
  .btn-sec { background:#334155; color:var(--text); display:block; text-align:center; text-decoration:none; }
  .net-list { margin-bottom:16px; max-height:180px; overflow-y:auto; border:1px solid var(--border); border-radius:6px; }
  .net-item { padding:8px 12px; border-bottom:1px solid var(--border); cursor:pointer; display:flex; justify-content:space-between; font-size:0.85rem; }
  .net-item:hover { background:#334155; }
  .net-item:last-child { border-bottom:none; }
</style>
</head>
<body>
  <div class="card">
    <h1>SpectraC6 Wi-Fi Setup</h1>
    <p>Select a 2.4 GHz network below or enter credentials manually. Saved securely in ESP32-C6 NVS Flash.</p>

    <label>Detected Networks (Click to fill)</label>
    <div class="net-list" id="netList"><div class="net-item">Loading scanned SSIDs...</div></div>

    <form action="/save" method="POST">
      <label for="ssid">Wi-Fi SSID</label>
      <input type="text" id="ssid" name="ssid" required placeholder="Enter Wi-Fi name">

      <label for="pass">Wi-Fi Password</label>
      <input type="password" id="pass" name="pass" placeholder="Leave blank if open network">

      <button type="submit" class="btn">Save &amp; Reboot</button>
    </form>

    <form action="/reset" method="POST" onsubmit="return confirm('Clear saved Wi-Fi credentials and reboot into Setup AP mode?');">
      <button type="submit" class="btn btn-danger">Forget Saved Wi-Fi (Field AP Mode)</button>
    </form>

    <a href="/dashboard" class="btn btn-sec">Open Scanner Dashboard</a>
  </div>

<script>
fetch('/api/status')
  .then(r => r.json())
  .then(data => {
    const list = document.getElementById('netList');
    const seen = new Set();
    const aps = (data.wifi || []).filter(ap => ap.ssid && ap.ssid !== '<Hidden SSID>' && !seen.has(ap.ssid) && seen.add(ap.ssid));
    aps.sort((a, b) => b.rssi - a.rssi);
    if (aps.length === 0) {
      list.innerHTML = '<div class="net-item">No networks cached yet.</div>';
      return;
    }
    list.innerHTML = '';
    aps.forEach(ap => {
      const div = document.createElement('div');
      div.className = 'net-item';
      const left = document.createElement('span');
      const strong = document.createElement('strong');
      strong.textContent = ap.ssid;
      left.appendChild(strong);
      left.appendChild(document.createTextNode(` (CH ${ap.ch})`));
      const right = document.createElement('span');
      right.textContent = `${ap.rssi} dBm`;
      div.append(left, right);
      div.onclick = () => { document.getElementById('ssid').value = ap.ssid; document.getElementById('pass').focus(); };
      list.appendChild(div);
    });
  })
  .catch(() => {});
</script>
</body>
</html>
)rawliteral";

// ===================== CORS & HTTP HANDLERS =====================
void sendCorsHeaders() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
  server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
  server.sendHeader("Access-Control-Allow-Private-Network", "true");
}

void handleCorsPreflight() {
  sendCorsHeaders();
  server.send(204);
}

void handleRoot() {
  if (isPortalMode) {
    server.send_P(200, "text/html", WIFI_CONFIG_HTML);
  } else {
    server.send_P(200, "text/html", INDEX_HTML);
  }
}

void handleDashboard() {
  server.send_P(200, "text/html", INDEX_HTML);
}

void handleWifiPage() {
  server.send_P(200, "text/html", WIFI_CONFIG_HTML);
}

void handleSaveWifi() {
  if (!server.hasArg("ssid") || server.arg("ssid").length() == 0) {
    server.send(400, "text/plain", "SSID cannot be empty");
    return;
  }
  String newSsid = server.arg("ssid");
  String newPass = server.hasArg("pass") ? server.arg("pass") : "";

  prefs.begin("c6_scanner", false);
  prefs.putString("ssid", newSsid);
  prefs.putString("pass", newPass);
  prefs.putBool("force_ap", false);
  prefs.end();

  String resp = "<html><body style='font-family:sans-serif;background:#0f172a;color:#f8fafc;padding:24px;'>"
                "<h2>Saved Wi-Fi: " + jsonEscape(newSsid) + "</h2>"
                "<p>Rebooting ESP32-C6 now. Reconnect to your LAN and open <b>http://" + String(MDNS_HOST) + ".local</b></p>"
                "</body></html>";
  server.send(200, "text/html", resp);
  delay(1500);
  ESP.restart();
}

void handleResetWifi() {
  prefs.begin("c6_scanner", false);
  prefs.clear();
  prefs.end();

  String resp = "<html><body style='font-family:sans-serif;background:#0f172a;color:#f8fafc;padding:24px;'>"
                "<h2>Credentials Cleared</h2>"
                "<p>Rebooting into Field AP mode (<b>" + String(AP_SETUP_SSID) + "</b> at <b>192.168.4.1</b>)...</p>"
                "</body></html>";
  server.send(200, "text/html", resp);
  delay(1500);
  ESP.restart();
}

void handleStatus() {
  sendCorsHeaders();
  server.send(200, "application/json", latestJsonPayload);
}

void handleHistory() {
  sendCorsHeaders();
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "application/json", "");
  WebServerPrint printer(server);
  streamHistoryJson(printer, false);
  printer.flush();
  server.sendContent("");
}

void handleExport() {
  sendCorsHeaders();
  server.sendHeader("Content-Disposition", "attachment; filename=\"spectrac6-export.json\"");
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "application/json", "");
  WebServerPrint printer(server);
  streamHistoryJson(printer, true);
  printer.flush();
  server.sendContent("");
}

void handleTriggerScan() {
  sendCorsHeaders();
  bool forceActive = server.hasArg("active") && server.arg("active") == "1";
  if (!scanInProgress) {
    runFullScanCycle(forceActive);
  }
  server.send(200, "application/json", latestJsonPayload);
}

void handleMode() {
  sendCorsHeaders();
  if (server.hasArg("passive")) {
    passiveMode = (server.arg("passive") != "0");
    prefs.begin("c6_scanner", false);
    prefs.putBool("passive", passiveMode);
    prefs.end();
  }
  server.send(200, "application/json", String("{\"passive_default\":") + (passiveMode ? "true" : "false") + "}");
}

void handleVersion() {
  sendCorsHeaders();
  const esp_partition_t* running = esp_ota_get_running_partition();
  String partLabel = running ? String(running->label) : "unknown";
  String json = "{\"app\":\"SpectraC6\""
                ",\"version\":\"" FIRMWARE_VERSION "\""
                ",\"build_date\":\"" __DATE__ " " __TIME__ "\""
                ",\"chip\":\"" + String(ESP.getChipModel()) + "\""
                ",\"sketch_size\":" + String(ESP.getSketchSize()) +
                ",\"free_sketch_space\":" + String(ESP.getFreeSketchSpace()) +
                ",\"partition\":\"" + partLabel + "\"}";
  server.send(200, "application/json", json);
}

void handleGithubOta() {
  sendCorsHeaders();
  if (isPortalMode || WiFi.status() != WL_CONNECTED) {
    server.send(400, "application/json", "{\"ok\":false,\"message\":\"Connect ESP32-C6 to LAN Wi-Fi first.\"}");
    return;
  }

  otaInProgress = true;
  setStatusLed(LED_OTA);

  String targetUrl = server.hasArg("url") && server.arg("url").length() > 0 ? server.arg("url") : String(OTA_GITHUB_URL);

  WiFiClientSecure client;
  client.setInsecure();
  client.setTimeout(15000);

  httpUpdate.rebootOnUpdate(false);
  httpUpdate.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);

  Serial.printf("[OTA] Fetching firmware from: %s\n", targetUrl.c_str());
  t_httpUpdate_return ret = httpUpdate.update(client, targetUrl);

  if (ret == HTTP_UPDATE_FAILED && targetUrl == String(OTA_GITHUB_URL)) {
    Serial.printf("[OTA] Release fetch failed (%s), trying Pages mirror: %s\n",
                  httpUpdate.getLastErrorString().c_str(), OTA_PAGES_URL);
    ret = httpUpdate.update(client, OTA_PAGES_URL);
  }

  if (ret == HTTP_UPDATE_OK) {
    server.send(200, "application/json", "{\"ok\":true,\"message\":\"OTA update flashed! Rebooting into new firmware...\"}");
    delay(1200);
    ESP.restart();
  } else {
    setStatusLed(LED_ERROR);
    String errMsg = httpUpdate.getLastErrorString();
    Serial.printf("[OTA] Failed (%d): %s\n", httpUpdate.getLastError(), errMsg.c_str());
    server.send(500, "application/json", "{\"ok\":false,\"message\":\"OTA failed: " + jsonEscape(errMsg) + "\"}");
    delay(1500);
    otaInProgress = false;
    restoreIdleLed();
  }
}

void handleOtaUploadDone() {
  sendCorsHeaders();
  bool ok = !Update.hasError();
  server.send(ok ? 200 : 500, "text/plain", ok ? "OTA Upload OK! Rebooting..." : "OTA Upload Failed");
  otaInProgress = false;
  if (ok) {
    delay(1000);
    ESP.restart();
  } else {
    setStatusLed(LED_ERROR);
    delay(1500);
    restoreIdleLed();
  }
}

void handleOtaUploadChunk() {
  HTTPUpload& upload = server.upload();
  if (upload.status == UPLOAD_FILE_START) {
    otaInProgress = true;
    setStatusLed(LED_OTA);
    Serial.printf("[OTA] Upload start: %s\n", upload.filename.c_str());
    if (!Update.begin(UPDATE_SIZE_UNKNOWN)) {
      Update.printError(Serial);
    }
  } else if (upload.status == UPLOAD_FILE_WRITE) {
    if (Update.write(upload.buf, upload.currentSize) != upload.currentSize) {
      Update.printError(Serial);
    }
  } else if (upload.status == UPLOAD_FILE_END) {
    if (Update.end(true)) {
      Serial.printf("[OTA] Upload Success: %u bytes\n", upload.totalSize);
    } else {
      Update.printError(Serial);
    }
  }
}

void handleNotFound() {
  if (isPortalMode) {
    server.sendHeader("Location", String("http://") + WiFi.softAPIP().toString() + "/wifi", true);
    server.send(302, "text/plain", "");
  } else {
    server.send(404, "text/plain", "Not Found");
  }
}

void startCaptivePortal() {
  isPortalMode = true;
  setStatusLed(LED_PORTAL);
  WiFi.disconnect(true);
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(AP_SETUP_SSID);

  IPAddress apIP = WiFi.softAPIP();
  dnsServer.start(53, "*", apIP);

  Serial.printf("\n[PORTAL MODE] Connect to Wi-Fi '%s' -> Open http://%s\n",
                AP_SETUP_SSID, apIP.toString().c_str());
}

void enterPortalModeAndReboot() {
  for (int i = 0; i < 4; i++) {
    setStatusLed(LED_ERROR);
    delay(100);
    setStatusLed(LED_PORTAL);
    delay(100);
  }
  prefs.begin("c6_scanner", false);
  prefs.putBool("force_ap", true);
  prefs.end();
  Serial.println("\n[BOOT BUTTON] Entering Wi-Fi Config Portal mode...");
  delay(200);
  ESP.restart();
}

void checkBootButton() {
  bool pressed = (digitalRead(BOOT_BTN_PIN) == LOW);
  if (pressed) {
    if (bootPressStart == 0) {
      bootPressStart = millis();
      bootHandled = false;
    } else if (!bootHandled && (millis() - bootPressStart >= BOOT_HOLD_MS)) {
      bootHandled = true;
      enterPortalModeAndReboot();
    }
  } else {
    bootPressStart = 0;
    bootHandled = false;
  }
}

void checkSerialCommands() {
  if (!Serial.available()) return;
  String cmd = Serial.readStringUntil('\n');
  cmd.trim();
  cmd.toUpperCase();
  if (cmd == "JSON") {
    Serial.println("#SPECTRA:" + latestJsonPayload);
  } else if (cmd == "HIST") {
    Serial.print("#SPECTRA_HIST:");
    streamHistoryJson(Serial, false);
    Serial.println();
  } else if (cmd == "SCAN") {
    if (!scanInProgress) runFullScanCycle(false);
  } else if (cmd == "ACTIVE") {
    if (!scanInProgress) runFullScanCycle(true);
  } else if (cmd == "PORTAL") {
    enterPortalModeAndReboot();
  }
}

// ===================== SETUP & LOOP =====================
void setup() {
  pinMode(BOOT_BTN_PIN, INPUT_PULLUP);
  setStatusLed(LED_BOOT);

  Serial.begin(115200);
  delay(800);
  Serial.println("\n=== SpectraC6 v" FIRMWARE_VERSION " Booting ===");

  prefs.begin("c6_scanner", false);
  savedSsid = prefs.getString("ssid", "");
  savedPass = prefs.getString("pass", "");
  passiveMode = prefs.getBool("passive", true);
  bool forceAp = prefs.getBool("force_ap", false);
  if (forceAp) prefs.putBool("force_ap", false);
  prefs.end();

  if (digitalRead(BOOT_BTN_PIN) == LOW) {
    unsigned long t0 = millis();
    while (digitalRead(BOOT_BTN_PIN) == LOW && millis() - t0 < 1500) {
      delay(50);
    }
    if (digitalRead(BOOT_BTN_PIN) == LOW) {
      forceAp = true;
      Serial.println("[BOOT] Held at startup -> Entering Config Portal.");
    }
  }

  WiFi.mode(WIFI_STA);
  wifi_country_t country = {
    .cc = "VN",
    .schan = 1,
    .nchan = 13,
    .policy = WIFI_COUNTRY_POLICY_MANUAL
  };
  esp_wifi_set_country(&country);

  if (!forceAp && savedSsid.length() > 0) {
    Serial.printf("Connecting to saved Wi-Fi: %s", savedSsid.c_str());
    WiFi.begin(savedSsid.c_str(), savedPass.c_str());

    unsigned long startAttempt = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - startAttempt < 10000) {
      delay(500);
      Serial.print(".");
      checkBootButton();
    }

    if (WiFi.status() == WL_CONNECTED) {
      isPortalMode = false;
      setStatusLed(LED_IDLE_LAN);
      Serial.printf("\n[LAN MODE] Connected! IP: http://%s | mDNS: http://%s.local\n",
                    WiFi.localIP().toString().c_str(), MDNS_HOST);
      configTime(0, 0, "pool.ntp.org", "time.nist.gov");
      if (MDNS.begin(MDNS_HOST)) {
        MDNS.addService("http", "tcp", 80);
      }
    } else {
      Serial.println("\nConnection timed out -> Falling back to Captive Portal.");
      startCaptivePortal();
    }
  } else {
    Serial.println("Entering Captive Portal Wi-Fi Setup.");
    startCaptivePortal();
  }

  // Initialize BLE Scanner
  BLE.begin("");
  BLEScan bleScan = BLE.getScan();
  bleScan.setActiveScan(!passiveMode);
  bleScan.setInterval(100);
  bleScan.setWindow(99);
  bleScan.setFilterDuplicates(true);

  // Register HTTP Routes & CORS preflight
  server.on("/", HTTP_GET, handleRoot);
  server.on("/dashboard", HTTP_GET, handleDashboard);
  server.on("/wifi", HTTP_GET, handleWifiPage);
  server.on("/save", HTTP_POST, handleSaveWifi);
  server.on("/reset", HTTP_POST, handleResetWifi);
  server.on("/api/status", HTTP_GET, handleStatus);
  server.on("/api/status", HTTP_OPTIONS, handleCorsPreflight);
  server.on("/api/history", HTTP_GET, handleHistory);
  server.on("/api/history", HTTP_OPTIONS, handleCorsPreflight);
  server.on("/api/export", HTTP_GET, handleExport);
  server.on("/api/export", HTTP_OPTIONS, handleCorsPreflight);
  server.on("/api/scan", HTTP_GET, handleTriggerScan);
  server.on("/api/scan", HTTP_OPTIONS, handleCorsPreflight);
  server.on("/api/mode", HTTP_POST, handleMode);
  server.on("/api/mode", HTTP_GET, handleMode);
  server.on("/api/mode", HTTP_OPTIONS, handleCorsPreflight);
  server.on("/api/version", HTTP_GET, handleVersion);
  server.on("/api/version", HTTP_OPTIONS, handleCorsPreflight);
  server.on("/api/ota/github", HTTP_POST, handleGithubOta);
  server.on("/api/ota/github", HTTP_OPTIONS, handleCorsPreflight);
  server.on("/api/ota/upload", HTTP_POST, handleOtaUploadDone, handleOtaUploadChunk);
  server.on("/api/ota/upload", HTTP_OPTIONS, handleCorsPreflight);
  server.onNotFound(handleNotFound);
  server.begin();

  runFullScanCycle(false);
}

void loop() {
  if (isPortalMode) {
    dnsServer.processNextRequest();
    if (!scanInProgress && !otaInProgress && millis() - lastPortalBlink > 700) {
      lastPortalBlink = millis();
      portalLedPhase = !portalLedPhase;
      if (portalLedPhase) setLedColor(44, 20, 0);
      else                setLedColor(8, 3, 0);
    }
  }

  server.handleClient();
  checkBootButton();
  checkSerialCommands();

  if (!otaInProgress && millis() - lastScanTime >= SCAN_INTERVAL_MS && !scanInProgress) {
    runFullScanCycle(false);
  }
}

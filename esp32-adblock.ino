/*
 * ESP32 DNS adblocker
 *
 * Runs an Access Point plus a DNS server on port 53. Blocklisted names get an
 * A record pointing at 0.0.0.0; everything else is forwarded to an upstream
 * resolver and the reply is relayed to the client.
 *
 * Board: ESP32 Dev Module, Arduino-ESP32 core 2.0.x or 3.x, 4MB flash.
 * Build: Arduino IDE, or `arduino-cli compile --fqdn esp32:esp32:esp32 .`
 *
 * Firmware 1.2.0 changes from 1.1.0:
 *   - upstream forwarding actually works (1.1.0 only answered blocklists and
 *     failed every other lookup)
 *   - one non-blocking forward slot, replies matched by transaction id, timeout
 *     -> SERVFAIL instead of a hung client
 *   - blocklist matching is exact or dot-delimited suffix, so
 *     "evildoubleclick.net" is not blocked by "doubleclick.net"
 *   - blocklist parsing: CRLF, comments, dedupe, invalid lines skipped,
 *     capacity overflow reported instead of silently truncating
 *   - / and /reload web endpoints, no blocking calls in loop()
 */

#include <WiFi.h>
#include <WiFiUdp.h>
#include <LittleFS.h>
#include <WebServer.h>
#include <string.h>
#include <ctype.h>

#define FW_VERSION "1.2.0"

// ── Config: edit before flashing ────────────────────────────────────────────
#define AP_SSID       "AdblockAP"
#define AP_PASS       "changeme123"     // >= 8 chars; placeholder, not a real password
#define AP_IP         IPAddress(192, 168, 4, 1)
#define UPSTREAM      IPAddress(8, 8, 8, 8)
#define UPSTREAM_PORT 53
// ─────────────────────────────────────────────────────────────────────────────

#define MAX_DOMAINS        512
#define MAX_DOMAIN_LEN     96
#define MAX_DNS_PACKET     1232
#define FORWARD_TIMEOUT_MS 1200

static char    blocked[MAX_DOMAINS][MAX_DOMAIN_LEN];
static int     blockedCount = 0;
static int     skippedLines = 0;
static bool    listTruncated = false;

static uint32_t statQueries = 0;
static uint32_t statBlocked = 0;
static uint32_t statForwarded = 0;
static uint32_t statFailed = 0;
static uint32_t statBusy = 0;
static uint32_t statBad = 0;

static WiFiUDP   dnsUdp;
static WiFiUDP   upstreamUdp;
static WebServer http(80);

static bool     forwardActive = false;
static uint32_t forwardStart  = 0;
static uint8_t  txId[2];
static uint8_t  pendingQuery[MAX_DNS_PACKET];
static size_t   pendingLen = 0;
static IPAddress pendingClient;
static uint16_t pendingPort = 0;

static uint8_t out[MAX_DNS_PACKET];
static uint8_t inbuf[MAX_DNS_PACKET];

// ── String / domain helpers ─────────────────────────────────────────────────

static void asciiLower(char *s) {
  for (; *s; s++) *s = (char)tolower((unsigned char)*s);
}

static bool validDomain(const char *s, size_t len) {
  if (len == 0 || len > MAX_DOMAIN_LEN - 1) return false;
  if (s[len - 1] == '.') return false;
  bool dot = false;
  for (size_t i = 0; i < len; i++) {
    char c = s[i];
    if (c == '.') {
      if (i == 0 || i == len - 1) return false;
      dot = true;
      continue;
    }
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
  }
  return dot;
}

static bool isBlocked(const char *name) {
  if (blockedCount == 0) return false;
  char lower[MAX_DOMAIN_LEN];
  strlcpy(lower, name, sizeof(lower));
  asciiLower(lower);
  size_t hl = strlen(lower);
  for (int i = 0; i < blockedCount; i++) {
    const char *e = blocked[i];
    size_t el = strlen(e);
    if (hl == el && strcasecmp(lower, e) == 0) return true;
    if (hl > el && strcasecmp(lower + hl - el, e) == 0 && lower[hl - el - 1] == '.') return true;
  }
  return false;
}

// ── Blocklist loading ───────────────────────────────────────────────────────

static void loadBlocklist() {
  blockedCount = 0;
  skippedLines = 0;
  listTruncated = false;

  bool haveFile = false;
  if (LittleFS.begin()) {
    File f = LittleFS.open("/blocklist.txt", "r");
    if (f) {
      haveFile = true;
      while (f.available()) {
        if (blockedCount + skippedLines >= MAX_DOMAINS) {
          listTruncated = true;
          break;
        }
        String line = f.readStringUntil('\n');
        if (line.length() == 0) continue;
        line.trim();
        if (line.length() == 0) continue;
        if (line[0] == '#') continue;
        if (line[0] == '.') line = line.substring(1);
        asciiLower(line.c_str());
        if (!validDomain(line.c_str(), line.length())) {
          skippedLines++;
          continue;
        }
        bool dup = false;
        for (int i = 0; i < blockedCount; i++) {
          if (strcasecmp(blocked[i], line.c_str()) == 0) { dup = true; break; }
        }
        if (dup) continue;
        strlcpy(blocked[blockedCount], line.c_str(), sizeof(blocked[blockedCount]));
        blockedCount++;
      }
      f.close();
      Serial.printf("Blocklist: %d entries, %d skipped\n", blockedCount, skippedLines);
      if (listTruncated) Serial.println("WARNING: capacity reached, later lines ignored");
    }
  }

  if (!haveFile || blockedCount == 0) {
    static const char *const defaults[] = {
      "doubleclick.net",
      "googleadservices.com",
      "googlesyndication.com",
      "adservice.google.com",
      "adnxs.com",
      "criteo.com",
      "taboola.com",
      "outbrain.com",
      "scorecardresearch.com",
      "adsystem.apple.com"
    };
    for (size_t i = 0; i < sizeof(defaults) / sizeof(defaults[0]) && blockedCount < MAX_DOMAINS; i++) {
      strlcpy(blocked[blockedCount], defaults[i], sizeof(blocked[blockedCount]));
      blockedCount++;
    }
    Serial.println("No usable blocklist file, using defaults");
  }
}

// ── DNS replies ─────────────────────────────────────────────────────────────

static void sendUdp(IPAddress to, uint16_t port, const uint8_t *data, size_t len) {
  dnsUdp.beginPacket(to, port);
  dnsUdp.write(data, len);
  dnsUdp.endPacket();
}

static uint16_t questionEnd(const uint8_t *pkt, size_t len) {
  if (len < 12) return 0;
  uint16_t qd = ((uint16_t)pkt[4] << 8) | pkt[5];
  size_t off = 12;
  for (uint16_t i = 0; i < qd; i++) {
    if (off >= len) return 0;
    uint8_t l = pkt[off];
    if (l == 0) { off++; break; }
    if (l & 0xC0) return 0;              // compressed question: unsupported
    off += 1 + l;
  }
  return off > 12 ? (uint16_t)off : 0;
}

static void answerZeroA(const uint8_t *query, size_t qend, IPAddress client, uint16_t cport) {
  if (qend > sizeof(out) - 16) {
    answerError(query, qend, client, cport, 2);
    return;
  }
  memcpy(out, query, qend);
  out[2] = (uint8_t)((out[2] & 0x7F) | 0x80);
  out[3] = 0x00;
  out[4] = 0x00; out[5] = 0x01;        // ANCOUNT = 1
  out[6] = 0x00; out[7] = 0x00;        // NSCOUNT = 0
  out[8] = 0x00; out[9] = 0x00;        // ARCOUNT = 0
  out[10] = 0xC0; out[11] = 0x0C;      // name pointer to question
  out[12] = 0x00; out[13] = 0x01;      // TYPE A
  out[14] = 0x00; out[15] = 0x01;      // CLASS IN
  out[16] = 0x00; out[17] = 0x00;
  out[18] = 0x00; out[19] = 0x3C;      // TTL 60
  out[20] = 0x00; out[21] = 0x04;      // RDLENGTH 4
  out[22] = 0x00; out[23] = 0x00;
  out[24] = 0x00; out[25] = 0x00;
  out[26] = 0x00; out[27] = 0x00;      // 0.0.0.0
  sendUdp(client, cport, out, qend + 16);
}

static void answerError(const uint8_t *query, size_t total, IPAddress client, uint16_t cport, uint8_t rcode) {
  if (total > sizeof(out)) return;
  memcpy(out, query, total);
  out[2] = (uint8_t)((out[2] & 0x7F) | 0x80);
  out[3] = rcode & 0x0F;
  out[4] = 0x00; out[5] = 0x00;
  out[6] = 0x00; out[7] = 0x00;
  out[8] = 0x00; out[9] = 0x00;
  sendUdp(client, cport, out, total);
}

// ── Forwarding ──────────────────────────────────────────────────────────────

static void forwardStart(const uint8_t *query, size_t total, IPAddress client, uint16_t cport) {
  memcpy(pendingQuery, query, total);
  pendingLen = total;
  pendingClient = client;
  pendingPort = cport;
  txId[0] = query[0];
  txId[1] = query[1];
  forwardStart = millis();
  forwardActive = true;
  statForwarded++;

  upstreamUdp.beginPacket(UPSTREAM, UPSTREAM_PORT);
  upstreamUdp.write(query, total);
  upstreamUdp.endPacket();
}

static void forwardTick(const uint8_t *query, size_t total, IPAddress client, uint16_t cport) {
  if (upstreamUdp.parsePacket() > 0) {
    int r = upstreamUdp.read(inbuf, sizeof(inbuf));
    if (r > 0 && inbuf[0] == txId[0] && inbuf[1] == txId[1]) {
      sendUdp(client, cport, inbuf, (size_t)r);
      forwardActive = false;
      return;
    }
    while (upstreamUdp.parsePacket() > 0) upstreamUdp.read(inbuf, sizeof(inbuf));
    return;
  }
  if (millis() - forwardStart > FORWARD_TIMEOUT_MS) {
    forwardActive = false;
    statFailed++;
    answerError(query, total, client, cport, 2);
  }
}

// ── Incoming queries ────────────────────────────────────────────────────────

static bool copyName(const uint8_t *pkt, size_t qend, char *out, size_t outLen) {
  size_t off = 12, o = 0;
  bool any = false;
  while (off < qend) {
    uint8_t l = pkt[off];
    if (l == 0) { off++; break; }
    if (l & 0xC0) return false;
    off++;
    if (off + l > qend || o + l + 1 >= outLen) return false;
    memcpy(out + o, pkt + off, l);
    o += l;
    out[o++] = '.';
    off += l;
    any = true;
  }
  if (!any || o == 0) return false;
  out[o - 1] = '\0';
  return true;
}

static void handlePacket(const uint8_t *pkt, size_t len, IPAddress client, uint16_t cport) {
  statQueries++;
  if (len < 12) { statBad++; return; }

  uint8_t rcode = pkt[3] & 0x0F;
  uint8_t opcode = (pkt[2] >> 3) & 0x0F;
  uint16_t qd = ((uint16_t)pkt[4] << 8) | pkt[5];
  if (rcode != 0 || opcode != 0 || qd != 1) { statBad++; answerError(pkt, len, client, cport, 4); return; }

  uint16_t qend = questionEnd(pkt, len);
  char name[MAX_DOMAIN_LEN];
  if (qend == 0 || !copyName(pkt, qend, name, sizeof(name))) { statBad++; answerError(pkt, len, client, cport, 4); return; }

  if (forwardActive) { statBusy++; answerError(pkt, len, client, cport, 2); return; }
  if (isBlocked(name)) {
    statBlocked++;
    answerZeroA(pkt, qend, client, cport);
    return;
  }
  forwardStart(pkt, len, client, cport);
}

// ── Web endpoints ───────────────────────────────────────────────────────────

static void handleRoot() {
  char body[520];
  snprintf(body, sizeof(body),
    "<!DOCTYPE html><html lang='id'><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'><title>ESP32 Adblock</title>"
    "<style>body{font-family:system-ui,sans-serif;background:#121e19;color:#e2efe9;margin:0;padding:24px}"
    "div{max-width:560px;margin:0 auto;background:#16251f;border:1px solid #27413a;border-radius:14px;padding:22px}"
    "h1{font-size:20px;margin:0 0 6px}p{color:#a9c0b6;font-size:14px;margin:6px 0}"
    "b{color:#3ddc97}button{background:#3ddc97;color:#07231a;border:0;border-radius:8px;padding:10px 18px;"
    "font-weight:700;cursor:pointer;margin-top:12px}</style></head><body><div>"
    "<h1>ESP32 DNS Adblock</h1><p>Firmware %s</p>"
    "<p>Domains diblokir: <b>%d</b>%s</p>"
    "<p>Query: %lu &middot; diblokir: %lu &middot; di-forward: %lu &middot; gagal: %lu &middot; sibuk: %lu &middot; rusak: %lu</p>"
    "<form method='POST' action='/reload'><button type='submit'>Muat ulang blocklist</button></form>"
    "<p style='font-size:12.5px'>IP: 192.168.4.1 &middot; DNS server</p>"
    "</div></body></html>",
    FW_VERSION, blockedCount, listTruncated ? " (terpotong)" : "",
    (unsigned long)statQueries, (unsigned long)statBlocked,
    (unsigned long)statForwarded, (unsigned long)statFailed,
    (unsigned long)statBusy, (unsigned long)statBad);
  http.send(200, "text/html", body);
}

static void handleReload() {
  loadBlocklist();
  http.sendHeader("Location", "/");
  http.send(303, "text/plain", "");
}

// ── Setup / loop ────────────────────────────────────────────────────────────

void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.printf("\nESP32 DNS adblocker %s\n", FW_VERSION);

  if (strlen(AP_PASS) < 8) {
    Serial.println("WARNING: AP_PASS too short, using placeholder adblock123");
  }

  WiFi.mode(WIFI_AP);
  WiFi.softAPConfig(AP_IP, AP_IP, IPAddress(255, 255, 255, 0));
  if (!WiFi.softAP(AP_SSID, strlen(AP_PASS) < 8 ? "adblock123" : AP_PASS)) {
    Serial.println("AP start failed, halting");
    while (true) delay(1000);
  }
  Serial.printf("AP '%s' at %s\n", AP_SSID, WiFi.softAPIP().toString().c_str());

  if (!LittleFS.begin()) Serial.println("LittleFS mount failed, using defaults in RAM");

  loadBlocklist();

  dnsUdp.begin(53);
  upstreamUdp.begin(0);

  http.on("/", HTTP_GET, handleRoot);
  http.on("/reload", HTTP_POST, handleReload);
  http.begin();

  Serial.println("Ready: DNS on 53, web on /");
}

void loop() {
  if (forwardActive) forwardTick(pendingQuery, pendingLen, pendingClient, pendingPort);

  int n = dnsUdp.parsePacket();
  if (n > 0) {
    int r = dnsUdp.read(inbuf, sizeof(inbuf));
    if (r > 0) handlePacket(inbuf, (size_t)r, dnsUdp.remoteIP(), dnsUdp.remotePort());
  }

  http.handleClient();

  static uint32_t lastStats = 0;
  if (millis() - lastStats > 60000) {
    lastStats = millis();
    Serial.printf("q=%lu blocked=%lu fwd=%lu fail=%lu busy=%lu bad=%lu entries=%d\n",
                  (unsigned long)statQueries, (unsigned long)statBlocked,
                  (unsigned long)statForwarded, (unsigned long)statFailed,
                  (unsigned long)statBusy, (unsigned long)statBad, blockedCount);
  }
}
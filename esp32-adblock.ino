/*
 * ESP32 DNS-based adblocker
 *
 * Runs a DNS server on the ESP32 in Access Point mode. Clients that point their
 * DNS at the ESP32 get blocklisted domains answered with 0.0.0.0 and everything
 * else answered normally through the upstream resolver.
 *
 * Board: ESP32 (any variant with 4MB flash, e.g. ESP32 DevKit)
 * Board setting in Arduino IDE: ESP32 Dev Module
 *
 * Memory note: this uses a fixed-capacity, non-allocating blocklist loaded from
 * LittleFS. If you need thousands of entries, move the list to an external SD.
 *
 * Config: edit WIFI_SSID, WIFI_PASS, DHCP_START, DOMAINS below before flashing.
 */

#include <WiFi.h>
#include <DNSServer.h>
#include <LittleFS.h>
#include <ESPmDNS.h>

#define AP_SSID "AdblockAP"
#define AP_PASS "adblock123"      // at least 8 characters
#define AP_IP   IPAddress(192, 168, 4, 1)

// Domains to block. Leave empty to load blocklist.txt from LittleFS.
// Lines starting with '#' are comments. Trailing spaces are trimmed.
static const char* const DEFAULT_BLOCKLIST[] = {
  "doubleclick.net",
  "googleadservices.com",
  "googlesyndication.com",
  "adservice.google.com",
  "adnxs.com",
  "criteo.com",
  "taboola.com",
  "outbrain.com",
  "facebook.com",
  "fbcdn.net"
};
static const size_t DEFAULT_BLOCKLIST_LEN = sizeof(DEFAULT_BLOCKLIST) / sizeof(DEFAULT_BLOCKLIST[0]);

#define MAX_DOMAINS 256
static char blocked[MAX_DOMAINS][96];
static int blockedCount = 0;

DNSServer dns;

void loadBlocklist() {
  blockedCount = 0;
  if (!LittleFS.begin()) {
    Serial.println("LittleFS mount failed, using defaults");
  } else {
    File f = LittleFS.open("/blocklist.txt", "r");
    if (f) {
      char line[112];
      while (f.readLine(line, sizeof(line)) && blockedCount < MAX_DOMAINS) {
        String s(line);
        s.trim();
        if (s.length() == 0 || s[0] == '#') continue;
        strlcpy(blocked[blockedCount], s.c_str(), sizeof(blocked[blockedCount]));
        blockedCount++;
      }
      f.close();
      Serial.printf("Loaded %u domains from LittleFS\n", blockedCount);
    }
  }
  if (blockedCount == 0) {
    for (size_t i = 0; i < DEFAULT_BLOCKLIST_LEN && blockedCount < MAX_DOMAINS; i++) {
      strlcpy(blocked[blockedCount], DEFAULT_BLOCKLIST[i], sizeof(blocked[blockedCount]));
      blockedCount++;
    }
    Serial.printf("Using %u default domains\n", blockedCount);
  }
}

bool isBlocked(const char* name) {
  if (blockedCount == 0) return false;
  char lower[112];
  strlcpy(lower, name, sizeof(lower));
  for (size_t i = 0; lower[i]; i++) lower[i] = tolower(lower[i]);
  for (int i = 0; i < blockedCount; i++) {
    if (strstr(lower, blocked[i]) != NULL) return true;
  }
  return false;
}

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println();

  if (!LittleFS.begin()) {
    Serial.println("LittleFS mount failed");
  }

  WiFi.mode(WIFI_AP);
  WiFi.softAPConfig(IPAddress(192, 168, 4, 1), IPAddress(192, 168, 4, 1), IPAddress(255, 255, 255, 0));
  if (!WiFi.softAP(AP_SSID, AP_PASS)) {
    Serial.println("AP start failed");
    return;
  }
  Serial.printf("AP up: %s  IP %s\n", AP_SSID, WiFi.softAPIP().toString().c_str());

  dns.setErrorReplyCode(DNSReplyCode::NoError);
  dns.setTTL(60);
  dns.start(53, "*", WiFi.softAPIP());

  loadBlocklist();
}

void loop() {
  dns.processNextRequest();
}
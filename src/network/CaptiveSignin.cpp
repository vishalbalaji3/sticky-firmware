#include "CaptiveSignin.h"

#include <Logging.h>
#include <WiFi.h>
#include <WiFiClient.h>
#include <esp_random.h>

namespace captivesignin {
namespace {
constexpr const char* kSsid = "Sticky-signin";
char password[9] = {};  // 8 chars + NUL, fresh for every sign-in
// A subnet airports rarely hand out, so the hotspot can't shadow the portal's own.
const IPAddress kApIp(192, 168, 47, 1);
constexpr uint32_t kTimeoutMs = 4000;
constexpr uint32_t kRetryMs = 3000;

// Guards the three below. beginCheck() and stop() bump `generation`; a check task whose
// generation is stale exits after its current probe and never publishes.
portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
uint32_t generation = 0;
bool done = false;
Net result = Net::Unknown;

Net probe(const char* host, const char* path, const char* okStatus, const char* okBody) {
  WiFiClient client;
  if (!client.connect(host, 80, kTimeoutMs)) return Net::Unknown;
  client.printf("GET %s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n\r\n", path, host);
  // One deadline for the whole reply, so a slow or endless portal page can't hold the task.
  char reply[640] = {};
  size_t n = 0;
  const uint32_t start = millis();
  while (n + 1 < sizeof(reply) && millis() - start < kTimeoutMs) {
    if (client.available()) {
      const int got = client.read(reinterpret_cast<uint8_t*>(reply + n), sizeof(reply) - 1 - n);
      if (got <= 0) break;
      n += got;
      // Stop once the answer is known instead of waiting for a portal page to finish.
      if (okBody ? std::strstr(reply, okBody) != nullptr : std::strchr(reply, '\n') != nullptr) break;
    } else if (!client.connected()) {
      break;
    } else {
      vTaskDelay(pdMS_TO_TICKS(20));
    }
  }
  client.stop();
  Net net = classify(reply, std::strcspn(reply, "\n"), okStatus);
  const char* body = std::strstr(reply, "\r\n\r\n");
  if (net == Net::Online && okBody && !(body && std::strstr(body, okBody))) net = Net::Portal;
  LOG_DBG("PORTAL", "%s: %.12s -> %d", host, reply, static_cast<int>(net));
  return net;
}

bool current(const uint32_t mine) {
  portENTER_CRITICAL(&lock);
  const bool same = generation == mine;
  portEXIT_CRITICAL(&lock);
  return same;
}

// arg packs the generation (high bits) and whether to repeat until Online (bit 0).
void checkTask(void* arg) {
  const uint32_t packed = reinterpret_cast<uintptr_t>(arg);
  const uint32_t mine = packed >> 1;
  const bool untilOnline = packed & 1;
  while (current(mine)) {
    const Net net = check();
    portENTER_CRITICAL(&lock);
    const bool publish = generation == mine && (!untilOnline || net == Net::Online);
    if (publish) {
      result = net;
      done = true;
    }
    portEXIT_CRITICAL(&lock);
    if (publish) break;
    vTaskDelay(pdMS_TO_TICKS(kRetryMs));
  }
  LOG_DBG("PORTAL", "Check task stack free: %u bytes", static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
  vTaskDelete(nullptr);
}

void cancel() {
  portENTER_CRITICAL(&lock);
  ++generation;
  done = false;
  portEXIT_CRITICAL(&lock);
}
}  // namespace

Net check() {
  const Net net = probe("connectivitycheck.gstatic.com", "/generate_204", "204", nullptr);
  return net != Net::Unknown ? net : probe("captive.apple.com", "/hotspot-detect.html", "200", "<BODY>Success</BODY>");
}

bool beginCheck(const bool untilOnline) {
  portENTER_CRITICAL(&lock);
  const uint32_t mine = ++generation;
  done = false;
  portEXIT_CRITICAL(&lock);
  // 640 B reply buffer plus WiFiClient, DNS and logging; the task logs its high-water mark.
  const uintptr_t arg = (static_cast<uintptr_t>(mine) << 1) | (untilOnline ? 1 : 0);
  if (xTaskCreate(checkTask, "portalCheck", 6144, reinterpret_cast<void*>(arg), 1, nullptr) != pdPASS) {
    LOG_ERR("PORTAL", "Could not start the sign-in check");
    cancel();
    return false;
  }
  return true;
}

bool checkResult(Net& out) {
  portENTER_CRITICAL(&lock);
  const bool ready = done;
  out = result;
  portEXIT_CRITICAL(&lock);
  return ready;
}

bool start(const char*& ssid, const char*& pass) {
  static constexpr char kChars[] = "abcdefghjkmnpqrstuvwxyz23456789";
  for (size_t i = 0; i + 1 < sizeof(password); ++i) password[i] = kChars[esp_random() % (sizeof(kChars) - 1)];

  IPAddress upstreamDns = WiFi.dnsIP(0);
  // With no DNS the phone never sees the portal; portals usually answer DNS on their gateway.
  if (static_cast<uint32_t>(upstreamDns) == 0) upstreamDns = WiFi.gatewayIP();
  // AP_STA keeps the station link; the AP must sit on the station's channel.
  if (!WiFi.mode(WIFI_AP_STA) ||
      !WiFi.softAPConfig(kApIp, kApIp, IPAddress(255, 255, 255, 0), IPAddress(192, 168, 47, 2), upstreamDns) ||
      !WiFi.softAP(kSsid, password, WiFi.channel(), false, 1) || !WiFi.AP.enableNAPT(true)) {
    LOG_ERR("PORTAL", "Could not start the sign-in hotspot");
    stop();
    return false;
  }
  ssid = kSsid;
  pass = password;
  return true;
}

void stop() {
  cancel();
  if (!WiFi.AP.started()) return;
  WiFi.AP.enableNAPT(false);
  WiFi.softAPdisconnect(true);  // drops the AP half only; STA stays joined
}

}  // namespace captivesignin

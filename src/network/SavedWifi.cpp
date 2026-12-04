#include "SavedWifi.h"

#include <Logging.h>
#include <TrustedTime.h>
#include <WiFi.h>
#include <esp_attr.h>

#include <cstring>

#include "CaptiveSignin.h"
#include "WifiCredentialStore.h"

namespace {
// Active scan per channel: about 1.5 s over all channels, the cost when no saved network is near.
constexpr uint32_t kScanMsPerChannel = 120;
// A join with DHCP usually takes 1-3 s. The last candidate gets whatever budget is left.
constexpr unsigned long kAttemptMs = 4000;

struct Candidate {
  std::string ssid;
  uint8_t bssid[6];
  int32_t channel;
};

// shortcut: hidden SSIDs never show in the scan, so a hidden saved network is not joined here;
// add a direct begin() of the last-used SSID if one is ever saved.
std::vector<Candidate> scanSaved() {
  std::vector<std::string> saved;
  for (size_t i = 0; i < WIFI_STORE.getCredentialCount(); ++i) {
    if (auto ssid = WIFI_STORE.getSsidAt(i)) saved.push_back(std::move(*ssid));
  }
  const int16_t found = WiFi.scanNetworks(/*async=*/false, /*show_hidden=*/false, /*passive=*/false, kScanMsPerChannel);
  std::vector<ScannedNetwork> scan;
  for (int16_t i = 0; i < found; ++i) scan.push_back({WiFi.SSID(i).c_str(), WiFi.RSSI(i)});
  std::vector<Candidate> candidates;
  for (const size_t i : savedJoinOrder(scan, saved)) {
    Candidate c{scan[i].ssid, {}, WiFi.channel(i)};
    memcpy(c.bssid, WiFi.BSSID(i), sizeof(c.bssid));
    candidates.push_back(std::move(c));
  }
  WiFi.scanDelete();
  return candidates;
}
}  // namespace

bool hasSavedWifi() {
  WIFI_STORE.loadFromFile();
  return WIFI_STORE.getCredentialCount() > 0;
}

namespace {
bool needsSignin = false;
}  // namespace

bool savedWifiNeedsSignin() { return needsSignin; }

namespace {
constexpr uint32_t kUnreachableMagic = 0x4e4f5746u;  // "NOWF"
// RTC_NOINIT survives deep sleep and silent reboots; power loss reads as reachable.
RTC_NOINIT_ATTR uint32_t unreachableMagic;

bool joined(const bool ok) {
  unreachableMagic = ok ? 0 : kUnreachableMagic;
  return ok;
}
}  // namespace

void clearUnreachableOnConnect() {
  // Every way of joining (picker, Live, Dev Mode) proves Wi-Fi works, not just joinSavedWifi().
  WiFi.onEvent([](arduino_event_id_t, arduino_event_info_t) { unreachableMagic = 0; }, ARDUINO_EVENT_WIFI_STA_GOT_IP);
}

bool savedWifiUnreachable() { return unreachableMagic == kUnreachableMagic && WiFi.status() != WL_CONNECTED; }

bool joinSavedWifi(const unsigned long timeoutMs) {
  if (WiFi.status() == WL_CONNECTED) return joined(true);
  needsSignin = false;
  const unsigned long start = millis();
  WiFi.mode(WIFI_STA);
  const std::vector<Candidate> candidates = scanSaved();
  for (size_t i = 0; i < candidates.size(); ++i) {
    const unsigned long elapsed = millis() - start;
    const auto cred = WIFI_STORE.findCredential(candidates[i].ssid);
    if (!cred || elapsed >= timeoutMs) continue;
    const bool last = i + 1 == candidates.size();
    const unsigned long attemptMs = last ? timeoutMs - elapsed : std::min(kAttemptMs, timeoutMs - elapsed);
    LOG_DBG("WIFI", "Background join: %s", cred->ssid.c_str());
    WiFi.disconnect(false);
    // The scanned channel and BSSID skip the driver's own scan. Only CONNECTED is trusted:
    // the core updates the status from async events, so a failure code can be stale.
    WiFi.begin(cred->ssid.c_str(), cred->password.c_str(), candidates[i].channel, candidates[i].bssid);
    const unsigned long attemptStart = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - attemptStart < attemptMs) delay(100);
    if (WiFi.status() == WL_CONNECTED) {
      // Unknown stays a join: a flaky first probe must not cost a sync that would have worked.
      if (captivesignin::check() == captivesignin::Net::Portal) {
        LOG_DBG("WIFI", "Background join: %s needs sign-in", cred->ssid.c_str());
        needsSignin = true;  // a weaker saved network may still be open, so keep trying
        continue;
      }
      trustedtime::startSync();  // snap the clock floor while the network is up
      return joined(true);
    }
  }
  if (needsSignin) WiFi.disconnect(false);  // don't leave a later caller reusing the portal link
  return joined(false);
}

bool connectSavedWifi(const unsigned long timeoutMs) {
  return WiFi.status() == WL_CONNECTED || (hasSavedWifi() && joinSavedWifi(timeoutMs));
}

void stopWifi() {
  if (WiFi.getMode() == WIFI_MODE_NULL) return;
  WiFi.disconnect(false);
  delay(30);
  WiFi.mode(WIFI_OFF);
}

# Captive-portal sign-in for a browserless Sticky

Researched 2026-11-21. Primary sources only. Anything without a source is marked *unverified*.

## TL;DR (recommended design)

- **Keep the NAT-bridge hotspot.** It is the only approach that works on both phone OSes without the Sticky rendering HTML. Roku's Hotel & Dorm Connect uses the same pattern: the phone joins a network the TV shows and signs in from its browser ([Roku](https://support.roku.com/article/215058118); the detail that the network is broadcast by the Roku comes from Roku community posts only, so it is *unverified*). Google's streamers simply don't support portals ([Google](https://support.google.com/chromecast/answer/7566322)).
- **Show a `WIFI:T:WPA;S:<ssid>;P:<pw>;;` QR code** on the sign-in screen and keep the text underneath as a fallback. The firmware's password alphabet needs no escaping.
- **Stay on WPA2, not an open network.** An open hotspot would let any bystander use the Sticky's authorised portal session. iOS also labels open networks "Unsecured Network". A QR code removes the typing cost of WPA2.
- **Detect sign-in on the Sticky by itself.** Poll the probe every 3–5 s off the UI thread. On a 204, wait about 10 s so the phone's sheet can finish, then tear the hotspot down and continue. The Done button becomes optional.
- **Use a three-state probe** (online, portal, unknown) and add a second probe (`captive.apple.com`) before calling a network "online". Today a failed connect counts as online.
- **Add the same cheap probe to background joins**, which run with no check today. On "portal", show "Wi-Fi needs sign-in" instead of failing silently. Portal sessions expire, by default after 1 day on Meraki.
- **Skip RFC 8910/8908 for now.** It needs a rebuilt lwIP, few portals deploy it, and it yields an API URL that the phone can't use on the Sticky's behalf anyway.
- **Offer phone-tethering as the documented fallback** for portals that refuse the bridge.

## 1. Does the bridge work on iOS and Android?

**Detection goes through NAT unchanged.** The phone's probe is NATed out with the Sticky's IP and MAC. The portal intercepts it, so the phone sees a portal and the portal authorises the Sticky (lwIP rewrites the source address, [ip4_napt.c](https://github.com/espressif/esp-lwip/blob/2.1.3-esp/src/core/ipv4/ip4_napt.c)).

**Android probes and their interpretation** ([NetworkStack config.xml](https://android.googlesource.com/platform/packages/modules/NetworkStack/+/refs/heads/main/res/values/config.xml)):
- Probes: HTTP `http://connectivitycheck.gstatic.com/generate_204`, HTTPS `https://www.google.com/generate_204`, and fallbacks `http://www.google.com/gen_204` and `http://play.googleapis.com/generate_204`.
- A 200 with an empty body or `Content-Length <= 4` counts as *failed*, not as a portal ([NetworkMonitor.java](https://android.googlesource.com/platform/packages/modules/NetworkStack/+/refs/heads/main/src/com/android/server/connectivity/NetworkMonitor.java)).

**Will the sign-in sheet pop up?**
- **Android:** NetworkMonitor always posts a "sign in" notification, then rechecks every 10 min (same file). The sheet opens automatically only when the user connected manually through Settings' picker (`mShouldAutoOpenCaptivePortal`, [StandardWifiEntry.java](https://android.googlesource.com/platform/frameworks/opt/net/wifi/+/refs/heads/main/libs/WifiTrackerLib/src/com/android/wifitrackerlib/StandardWifiEntry.java)). A join from a Camera or Lens QR code may only produce the notification (*unverified*).
- **iOS:** Apple says "tap the name of the network, then wait for a login screen to appear" ([Apple HT204497](https://support.apple.com/en-in/HT204497)). Whether the same thing happens after a Camera QR join is *unverified* but expected, since the probe runs on association. iOS probes `captive.apple.com/hotspot-detect.html` ([WBA captive behaviour](https://captivebehavior.wballiance.com/), secondary).

**Will the phone drop the hotspot or move to cellular?**
- **Android** keeps the network up while it is unvalidated. Its login activity calls `bindProcessToNetwork(mNetwork)`, so the portal page loads over Wi-Fi even if cellular is the default ([CaptivePortalLoginActivity.java](https://android.googlesource.com/platform/packages/modules/CaptivePortalLogin/+/refs/heads/main/src/com/android/captiveportallogin/CaptivePortalLoginActivity.java)).
- **iOS:** "When you tap Cancel on the login screen, you disassociate the device" ([Apple](https://support.apple.com/en-in/HT204497)). The UI must tell the user not to tap Cancel.

**Mini-browser limits:**
- **iOS:**
  - Cookies are discarded when the sheet closes, and `alert()`/`confirm()` are unreliable ([WBA](https://captivebehavior.wballiance.com/), secondary).
  - The sheet vanishes if the user switches apps (same source).
  - Behaviour of OAuth popups and PDF links is *unverified*.
  - Apple documents no "Open in Safari" button. The usual escape is to dismiss the sheet with "Without Internet" (More Info flow) and open `captive.apple.com` in Safari. *Unverified* as an Apple-documented procedure.
- **Android:** the login activity accepts third-party cookies, supports downloads through DownloadService, and can hand off to a Custom Tabs browser ([CaptivePortalLoginActivity.java](https://android.googlesource.com/platform/packages/modules/CaptivePortalLogin/+/refs/heads/main/src/com/android/captiveportallogin/CaptivePortalLoginActivity.java)).

## 2. Wi-Fi QR format

**ZXing grammar:** `WIFI:T:<WEP|WPA|WPA2-EAP|nopass>;S:<ssid>;P:<pw>;H:<true|false>;;` ([ZXing wiki](https://github.com/zxing/zxing/wiki/Barcode-Contents)).
- Field order is free.
- `\ ; , " :` must be escaped with `\`.
- Wrap S or P in double quotes when an ASCII value could be read as hex.
- `H:true` marks a hidden SSID.
- `P` is ignored when `T:nopass`.

**Android** parses the same fields and also accepts `T:SAE` ([WifiQrCode.java](https://android.googlesource.com/platform/packages/apps/Settings/+/refs/heads/main/src/com/android/settings/wifi/dpp/WifiQrCode.java)). The formal definition is in WPA3 spec §7, registered as the `wifi` URI scheme ([IANA](https://www.iana.org/assignments/uri-schemes/prov/wifi)). The spec PDF needs a login, so its exact ABNF is *unverified* here.

**Joining directly from the camera:** the ZXing section is titled "Android, iOS 11+". Whether iOS Camera and Google Lens join directly is *unverified* from primary sources.

**Open vs WPA2:** Android treats `nopass` as open or OWE (same file). iOS shows "Unsecured Network" for open networks (Apple Community, *unverified*). With a QR code the two cost the user the same, so WPA2 wins.

**What the Sticky needs:** "Sticky-signin" and the `abcdefghjkmnpqrstuvwxyz23456789` password contain no reserved characters, so no escaping is needed. The existing `CrossPointWebServerActivity.cpp:548` builder does not escape, which is fine for this SSID but not for arbitrary ones.

## 3. How portals authorise clients, and NAT failure modes

**What gets authorised:**
- **pfSense** tracks clients by MAC by default. It notes that "all users behind a router will show up to the portal with the MAC address of the intermediate router". It also offers idle and hard timeouts and a concurrent-login policy, including a "Last Login" mode that disconnects earlier logins ([Netgate docs](https://docs.netgate.com/pfsense/en/latest/captiveportal/configuration.html)).
- **Meraki** re-shows the splash page per client after the configured frequency, default 1 day ([Meraki](https://documentation.meraki.com/General_Administration/Cross-Platform_Content/Splash_Page_Frequency)). Its grant goes through the client browser visiting `base_grant_url` ([Meraki custom splash](https://documentation.meraki.com/Wireless/Operate_and_Maintain/User_Guides/MR_Splash_Page/Configuring_a_Custom-Hosted_Splash_Page_to_Work_with_the_Meraki_Cloud)). Through NAT, that request comes from the Sticky, which is exactly what we want.

**TTL:** lwIP decrements TTL on forwarded packets ([ip4.c `ip4_forward`](https://github.com/espressif/esp-lwip/blob/2.1.3-esp/src/core/ipv4/ip4.c)), so a portal could spot the bridge. Hotels actually doing TTL-based tethering detection is *unverified* (forum anecdotes only). The phone's traffic only passes through during sign-in, so the risk is small.

**Other checks:**
- Per-room device caps count the Sticky as one device.
- Portals that check the User-Agent would see the phone's real browser, which helps.
- Some portals tie authorisation to IP rather than MAC (*unverified* prevalence). For those, a DHCP lease change after a long sleep would force a new sign-in.

**MAC:** the station MAC is the factory eFuse base MAC ([ESP-IDF MAC docs](https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32s3/api-reference/system/misc_system_api.html)). The firmware never overrides it, so it is stable, and MAC-keyed sessions survive reconnects. Keep it that way: no randomisation.

## 4. RFC 8910 / RFC 8908

- **Option 114 carries the API URI, not the page.** RFC 8910 says DHCPv4 option 114 (RA option 37) "MUST be that of the captive portal API endpoint", up to 255 bytes ([RFC 8910 §2](https://www.rfc-editor.org/rfc/rfc8910.html)). The API is served over HTTPS as `application/captive+json` with `captive`, `user-portal-url`, `seconds-remaining` and related keys. It identifies the client by what it sees, usually the IP, or by a per-client URI ([RFC 8908 §4–5](https://www.rfc-editor.org/rfc/rfc8908.html)).
- **Deployment:** iOS 14 and macOS Big Sur consume it, and the API must use TLS ([Apple](https://developer.apple.com/news/?id=q78sq5rv)). How widely portals deploy it is *unverified* but believed low. Apple's own forums report iOS not using it reliably.
- **ESP32 cost:** the lwIP client only exposes extra options through `CONFIG_LWIP_HOOK_DHCP_EXTRA_OPTION` ([ESP-IDF lwIP Kconfig](https://github.com/espressif/esp-idf/blob/v5.5/components/lwip/Kconfig)). The prebuilt arduino-esp32 3.3.11 libs ship with it set to NONE (local `framework-arduinoespressif32-libs/esp32s3/sdkconfig`). Using it means a custom lib build, which is not cheap.
- **Benefit:** small. `seconds-remaining` would be the useful part, for predicting re-auth. A `user-portal-url` QR code fails for the reason given in 6b.

## 5. Prior art

| Device | Approach |
|---|---|
| Roku | Hotel & Dorm Connect: finish sign-in "on your computer or smartphone" within several minutes ([Roku](https://support.roku.com/article/215058118)). The phone-joins-Roku-network detail is *unverified*. |
| Chromecast / Google TV | Not supported ([Google](https://support.google.com/chromecast/answer/7566322)). |
| Fire TV | Hidden portal web view (*unverified*, forums only). |
| Nintendo Switch | Built-in authentication page since system 2.0.0 ([Nintendo](https://www.nintendo.com/en-gb/Support/Nintendo-Switch/Error-Code-2110-3400-1508940.html)). |
| Kindle | Browser pop-up, or "open any simple website" (Amazon help, mirrored; *unverified* canonical URL). |
| Kobo | "Some captive networks may not work"; fallback is the Beta web browser ([Kobo](https://help.kobo.com/hc/en-us/articles/360017637213-Add-a-captive-Wi-Fi-hotspot-network-to-your-Kobo-eReader)). |
| Sonos | Portal networks unsupported ([Sonos](https://support.sonos.com/article/sonos-system-requirements)). |
| Steam Deck | Desktop-mode browser; no Valve documentation found (*unverified*). |

Only Roku bridges through the phone. Everyone else either has a browser or gives up.

## 6. Alternatives, ranked for seamlessness × reliability

1. **NAT bridge with QR code and auto-detect** (current approach, improved). Works with any portal the phone can complete.
2. **(d) Phone-hotspot fallback.** Very reliable, but it uses cellular data and needs the user's tethering plan.
3. **(a) Auto-submit click-through.** Seamless on simple "Accept" pages. It is fragile with JS, CSRF and redirects, and it accepts terms on the user's behalf. Worth trying as a first pass only for a single `<form>` with no text inputs.
4. **(e) Cloud-assisted** (a server-side parser or rule set for known portal vendors). The portal is only reachable locally, so the cloud can only ship rules for (a).
5. **(b) Portal-URL QR code on the phone.** This usually fails because the phone's request arrives from a different MAC and IP (or over cellular). The grant is keyed to the requester, as with Meraki's client-side grant and pfSense's MAC tracking above.
6. **(c) MAC cloning.** You would need the phone's MAC, which is per-SSID randomised (*unverified* for the current OS defaults). Two devices sharing one MAC on the same network break each other.

## 7. ESP32 specifics

- **Channel:** in AP+STA mode "the home channel of AP and station must be the same", and the station's channel wins. On a change, the AP moves and announces it with CSA, so clients may drop ([ESP-IDF Wi-Fi guide](https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32s3/api-guides/wifi.html)). A station roam or reconnect mid-sign-in can therefore kick the phone. Whether reconnect scans disrupt the AP is *unverified*.
- **NAPT:** `WiFi.AP.enableNAPT()` calls `esp_netif_napt_enable` (arduino-esp32 3.3.11, local `libraries/WiFi/src/AP.cpp:297`). It needs `CONFIG_LWIP_IP_FORWARD` and `CONFIG_LWIP_IPV4_NAPT`. Both are `y` in the prebuilt S3 sdkconfig and are the settings the IDF [softap_sta example](https://github.com/espressif/esp-idf/tree/v5.5/examples/wifi/softap_sta) uses.
- **NAPT memory:** the table holds `IP_NAPT_MAX` = 512 entries of about 32 B, so roughly 16 KB, plus 32 port-map entries. It is calloc'd on enable and freed on disable. TCP entries time out after 30 min ([lwip_napt.h](https://github.com/espressif/esp-lwip/blob/2.1.3-esp/src/include/lwip/lwip_napt.h)). The extra Wi-Fi buffer cost of softAP mode is *unverified*.
- **DNS:** the 5th argument to `softAPConfig` becomes DHCP option 6. arduino-esp32 offers DNS only if that IP is non-zero (local `Network/src/NetworkInterface.cpp:500`). There is no DNS proxy, so the phone queries the upstream resolver directly through NAT.
- **Client limit:** 15 clients maximum, 10 by default ([ESP-IDF Wi-Fi guide](https://docs.espressif.com/projects/esp-idf/en/v5.5/esp32s3/api-guides/wifi.html)). The current limit of 1 is fine. Raise it to 2 if a stale association blocks a rejoin (*unverified* risk).
- **Probes:**
  - Keep `generate_204`. Treat 204 as online, and 3xx or a 200 with a body as a portal.
  - Treat a failed connect as unknown, then check `http://captive.apple.com/hotspot-detect.html` for the body "Success" (*unverified* exact body, per WBA) before deciding.
  - HTTPS probes are unnecessary: portals intercept HTTP, and a TLS check would just fail.
- **Auto-done:** run the probe in a FreeRTOS task every 3–5 s while the sign-in screen is up. Android itself re-evaluates with backoff starting at 1 s ([NetworkMonitor.java](https://android.googlesource.com/platform/packages/modules/NetworkStack/+/refs/heads/main/src/com/android/server/connectivity/NetworkMonitor.java)).

## Risks to the current implementation

These describe the base commit `6331b720`. The follow-up change addresses the probe result, blocking, DNS fallback, QR code, Done-only completion and background-join items. It finishes as soon as the probe passes, without the 10 s wait suggested above. Only the reader's open-time sync shows the sign-in notice. The subnet, channel, iOS Cancel hint and stale-password items remain open, and real-portal behavior still needs testing on the device.

- `src/network/CaptiveSignin.cpp:21` returns `false` (meaning "online") when the TCP connect fails, for example when DNS is blocked before sign-in. Such portals never get the hotspot. Line 27 does the same for a non-HTTP reply.
- `CaptiveSignin.cpp:20-24`: one blocking probe of up to 8 s plus DNS time, run on the UI thread from `WifiSelectionActivity.cpp:877` and `:1104`. Polling it as written would freeze input.
- `CaptiveSignin.cpp:37/40`: the upstream DNS is captured once. If `WiFi.dnsIP(0)` is 0.0.0.0, arduino skips option 6, the phone gets no DNS, and no sign-in sheet appears.
- `CaptiveSignin.cpp:15`: a fixed 192.168.47.0/24. Nothing checks it against `WiFi.localIP()`, so a portal on that subnet would break routing.
- `CaptiveSignin.cpp:12`: a fixed SSID with a new password each session. A phone that saved the last session may auto-retry the stale password (*unverified*). A per-session suffix or a QR code fixes it.
- `CaptiveSignin.cpp:41`: AP on `WiFi.channel()`. A station reconnect or roam on another channel moves the AP and may drop the phone mid-sign-in. Nothing in the activity watches for this.
- `WifiSelectionActivity.cpp:874-889`: success is detected only when Done is pressed, and Skip (`:885`) leaves the user unsigned with no later reminder.
- `WifiSelectionActivity.cpp:1588-1606`: the screen shows only text and has no QR code, and it never tells the user not to tap Cancel on iOS.
- `WifiSelectionActivity.cpp:1102`: the check runs once per join (`portalChecked`, reset at `:606`). AutoProgressSync, KOReaderSync, LiveEngine, main.cpp, DevMode and voice notes never check, so an expired portal session (Meraki default 1 day) makes them fail silently.

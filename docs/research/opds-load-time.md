# Why the OPDS browser opens slowly, and how to make it instant

Researched 2026-11-26. Primary sources are the firmware and cloud code at their current checkouts, plus device logs
`serve.log` and `serve2.log` from a 2026-11-26 serial session (in the bc47d28f session's scratchpad). File paths are
relative to `firmware/` unless they start with `cloud/`. Anything without a source is marked *unverified*.

## TL;DR

- **About 75% of the open is Wi-Fi.** On a warm, repeated open, the join takes 3.6 s and the sign-in-check screen
  another 0.65 s. The TLS handshake takes about 0.25 s, and the 50-entry feed adds a few hundred ms more. Each e-ink
  repaint costs about 0.65 s. Tap to the list on screen is about 5–6 s.
- **The cached copy already works.** Press Back on the Wi-Fi screen and the saved feed paints in under 1 s
  (`serve2.log`). The fix is to take that path first, not as a fallback.
- **Smallest design: cache first, refresh on demand.** `onEnter` calls `browseOffline()` before
  `checkAndConnectWifi()`. Then add a "Refresh" row while offline. Downloading a book and Retry on an error already
  bring Wi-Fi up when needed.
- **Take the free-space query out of every feed load.** `refreshTitle()` runs `Storage.freeBytes()` before the
  list is marked BROWSING. That FAT walk has been measured at 5.3 s, and the log shows a ~14 s stall after one
  download. On a cache-first open it would be the slowest step left.
- **Skip conditional GET (ETag/304) for now.** It saves only the ~20 KB body. The 3.6 s join and the TLS handshake
  stay. The firmware's OPDS fetch also can't send or read those headers today.
- **Background auto-refresh is phase 2.** `joinSavedWifi()` is a UI-less join that already exists, but it blocks. It
  needs a worker task, a RenderLock swap, and teardown ordering in `onExit`.

## 1. Where the time goes today

### Call path on open

1. `OpdsBookBrowserActivity::onEnter` → `checkAndConnectWifi()` (`src/activities/browser/OpdsBookBrowserActivity.cpp:46-54`).
2. With no association, `launchWifiSelection()` pushes `WifiSelectionActivity` (`src/activities/CatalogActivity.cpp:51-74`).
3. WifiSelection loads the credentials under RenderLock, then tries the last-connected saved network first, before any
   scan (`src/activities/network/WifiSelectionActivity.cpp:130-135`, comment at ~:190, `tryAutoConnectCredential`
   :471-488). `attemptConnection()` does `WiFi.disconnect(true,true)` + `delay(100)` and an all-channel join
   (:563-570). The auto-connect timeout is 7 s, or 15 s for a manual join (`WifiSelectionActivity.h:140-141`).
4. On `WL_CONNECTED` it may run NTP sync, `trustedtime::startSync()`, a store write under RenderLock, and
   `pluginevents::drain()` (:600-655). Then `completeConnection()` starts the captive-portal check and repaints a
   PORTAL_CHECK screen (:1124-1131).
5. The result callback calls `startBrowse()` → `beginLoading()` (Loading screen, `requestUpdate(true)`) →
   `fetchFeed()` (`OpdsBookBrowserActivity.cpp:377-381`, `CatalogActivity.cpp:45-49`).
6. `fetchFeed` streams the body to the parser and to `<cache>.tmp`, then replaces the cached file
   (`OpdsBookBrowserActivity.cpp:178-197`). It calls `refreshTitle()`, which calls `Storage.freeBytes()`
   (:208, :328-345), and only then builds rows and sets `State::BROWSING` (:237-240).

### Measured (serve.log, second open, radio cold, at 314204 ms)

| Step | Log evidence (ms since boot) | Cost |
|---|---|---|
| WifiSelection's first paint ("connecting") | `PERF WifiSelection repaint 819ms` @315012 | 0.8 s, overlaps the join |
| Association + DHCP to the saved AP | "Attempting saved network" @314211 → "Connected BSSID" @317839 | **3.6 s** |
| Captive-portal probe (`generate_204`) | @317891 | 0.05 s |
| PORTAL_CHECK screen repaint, then exit | `repaint 671ms` @318514, exit @318515 | **0.65 s** |
| Loading screen paint | `OpdsBookBrowser repaint 740ms` @319286 | 0.74 s, overlaps the fetch |
| TLS 1.3 handshake | `SecureClient handshake ok … in 242 ms` | 0.25 s |
| Feed body + parse + list paint | the log was cut ("short read") | *unmeasured*; other OPDS list repaints in the log are 0.67–0.72 s |

The first open (@31820) matches: join 3.6 s, handshake 267 ms. The join time is the same with and without a scan
cache, so it is the AP association and DHCP, not the scan. Every e-ink repaint is ~0.61 s of panel time
(`Wait complete: refresh (611 ms)` throughout).

### Offline path (serve2.log)

Back on the Wi-Fi screen (`OK BTN BACK` after the @19035 repaint) → `browseOffline()` → the cached list painted by
@21124 (`repaint 823ms`). Under 1 s from the decision, with no radio work. This path is
`CatalogActivity.cpp:68-70` → `OpdsBookBrowserActivity.cpp:322-326` → the `!fetched` branch at :198-206.

### The free-space query

- `HalStorage::freeBytes` → `SDCardManager::refreshFreeClusters()`. It walks the FAT when FSInfo isn't valid, and
  caches the answer for only 20 s. Failures aren't cached
  (`freeink-sdk/libs/hardware/SDCardManager/src/SDCardManager.cpp:497-553`, `include/SDCardManager.h:133`).
- It was measured on hardware at **5.3 s** (`src/apps_local/notes/NotesLibrary.h:75-77`).
- serve.log: the download finished @231231 and its repaint @232269. Then nothing until
  `[SD] free-cluster query FAILED` @246109, followed straight away by the reader opening. `refreshTitle()` after the
  download (`OpdsBookBrowserActivity.cpp:448`) sat about **14 s** in that walk. The next paint reported
  `Time = 15187 ms from clearScreen to displayBuffer` (@246314). The render task was blocked behind the same SD
  lock.
- The file's own comment admits the cost ("the first card query can take seconds", :49). Even so, every
  `fetchFeed` calls it before the list is marked BROWSING.

### Heap is not the bottleneck

At fetch time the log shows 126–128 KB free and a 65–86 KB max block. The floors are 40 KB free and 20 KB max block
(`src/network/HttpDownloader.h:30-35`; enforced for downloads in `CatalogActivity.cpp:185-190`; feed fetches don't
check it).

## 2. Options

### A. Open from the cache, refresh on demand (recommended)

- `browseOffline()` already does the right thing when a copy exists (`OpdsBookBrowserActivity.cpp:322-326`).
  `fetchFeed` already reads the cache when `!wifiConnected()` (:178, :198-206), and the title already says
  "Offline" (:330; `STR_OFFLINE`, `lib/I18n/translations/english.yaml:342`).
- Wi-Fi already comes up lazily where it's actually needed:
  - downloading a book that isn't on the card (`OpdsBookBrowserActivity.cpp:402-405`);
  - Retry on an error screen, including "feed not cached" (`CatalogActivity.cpp:110-121`).
  Opening a book that's already on the card needs no network (:395-401).
- The missing piece is a deliberate "check for new books" action. One extra row at the top while `offline`, or a
  header button like the search icon (`CatalogActivity.cpp:207-212`), calls `launchWifiSelection()`. Its success
  callback is already `startBrowse()`, which then fetches live and rewrites the cache (`CatalogActivity.cpp:67-73`).
  No string fits yet: `STR_QUICK_REFRESH` ("Refresh", english.yaml:765) belongs to a display setting, so a new key
  is cleaner.
- Staleness rule: none is needed. The user refreshes when they expect new uploads. The cloud feed lists newest first
  (`cloud/convex/books.ts:213-216`), so new books land at the top of page 1 after a refresh.
- Trade-offs:
  - A book uploaded since the last refresh isn't visible until the user taps Refresh.
  - Page 2+ is cached under its cursor URL. Convex `continueCursor` values are opaque and change when the list
    changes (`cloud/convex/http.ts:338`), so after a refresh, old page-N files are orphaned. That's harmless but
    grows `/.crosspoint/opds/` slowly. A missing page shows the error screen, and Retry joins Wi-Fi.
  - Search always needs the network. The search template comes from the cached feed, so the search runs against a
    URL with no cache and hits the same error→Retry path.
  - If dev mode already holds an association, `wifiConnected()` is true and the first open fetches live. That's
    still fast, since there's no join.

### B. Background refresh after showing the cache

- A UI-less join already exists: `joinSavedWifi()` / `connectSavedWifi()` (`src/network/SavedWifi.h:7-18`,
  `SavedWifi.cpp:56-92`). It runs one active scan (~1.5 s, :13-14), joins with the scanned channel and BSSID, runs
  `captivesignin::check()` (a portal counts as not connected), and starts trusted-time sync. Callers are the sleep
  path (`src/main.cpp:430`), `AutoProgressSync.cpp:124`, `EpubReaderActivity.cpp:1371`, and the Notes/Cards
  activities. This is the "Background join" log line.
- Constraints:
  - It blocks: `delay(100)` polling for up to `timeoutMs` (`SavedWifi.cpp:74`). Run on the activity loop, it would
    freeze input for 2–6 s, so it needs a worker task. Rules: stacks sized from a measured high-water mark, shared
    state synchronized, `vTaskDelete()` before destruction, and no per-screen render tasks
    (`.agents/rules/ui-activities.md:97-104`).
  - Swapping `entries` / `rowItems` / `onDevice` has to happen under RenderLock, because the render task reads them
    (`OpdsBookBrowserActivity.cpp:94-110`, :236). RenderLock is a plain FreeRTOS mutex taken with `portMAX_DELAY`
    (`src/activities/ActivityManager.cpp:708-720`). It isn't recursive, and `refreshTitle()` takes it itself
    (:343), so don't call `refreshTitle()` while holding the lock (the existing code at :111 already avoids that).
  - `CatalogActivity::onExit` tears Wi-Fi down, by `silentRestart()` on boards that need it, unless
    `devmode::holdsRadio()` (`CatalogActivity.cpp:24-33`; `src/DevMode.cpp:463`). The worker has to be stopped
    first. `WifiSelectionActivity` calls `devmode::pause()` (`WifiSelectionActivity.cpp:128`), which a worker using
    `joinSavedWifi` would bypass. That's fine for a join, but it needs checking against dev mode's own rejoin logic.
  - `preventAutoSleep()` only covers explicit states (`CatalogActivity.h:53-56`). A BROWSING screen with a live
    worker could auto-sleep mid-fetch.
  - The user navigating mid-refresh races `currentPath`.
- Trade-off: you get fresh data without asking, but it costs radio and battery on every open, plus the most new code
  and the riskiest kind (task lifetime, locks, teardown). Worth doing only if on-demand refresh proves annoying.

### C. Conditional GET (ETag / If-None-Match → 304)

- HTTP semantics: the client sends `If-None-Match: <etag>` and the server answers `304 Not Modified` with no body
  ([RFC 9110 §13.1.2](https://www.rfc-editor.org/rfc/rfc9110#section-13.1.2),
  [§15.4.5](https://www.rfc-editor.org/rfc/rfc9110#section-15.4.5)). `Last-Modified` / `If-Modified-Since` is the
  weaker, date-based form (§8.8.2, §13.1.3). Stored-response validation is in
  [RFC 9111 §4.3](https://www.rfc-editor.org/rfc/rfc9111#section-4.3).
- Firmware, today:
  - The transport can do it. `SecureHttpClient::addHeader` and `getHeader` exist
    (`freeink-sdk/libs/network/SecureNet/include/SecureHttpClient.h:123-124`, :308-330).
  - The OPDS path can't. `HttpDownloader::fetchUrl(DataCallback)` passes no request headers (`{}`) and returns only
    a bool (`src/network/HttpDownloader.cpp:160-166`). `runGetSecure` maps any non-2xx, including 304, to
    `HTTP_ERROR` (:126-129).
  - By accident, a 304 would make `fetchFeed` fall back to the cache, but with `offline = true` (`OpdsBookBrowserActivity.cpp:198-207`).
  - A working pattern exists in `src/apps_local/bridge/BridgeHttp.h:49-95` (`Headers::add/collect/value`, and a GET
    that returns 304 as an answer), used by Live (`src/apps_local/live/LiveBridge.cpp:194-228`).
- Cloud: `opdsFeed` builds the body from `internal.books.page` and returns it with only `Content-Type`
  (`cloud/convex/http.ts:312-342`). A Convex HTTP action returns a standard Fetch `Response`, so it could set `ETag`
  and answer 304 ([Convex HTTP actions](https://docs.convex.dev/functions/http-actions)). The ETag would have to be
  a hash of the rendered body, e.g. `crypto.subtle.digest` (Web Crypto is in Convex's default runtime,
  [docs](https://docs.convex.dev/functions/runtimes)), because the feed's `<updated>` is only the newest book's
  creation time (http.ts:334). Edits and deletes wouldn't change it.
  [RFC 4287 §4.2.15](https://www.rfc-editor.org/rfc/rfc4287#section-4.2.15) defines `atom:updated` as the
  instant of the last significant change, so the feed is arguably under-reporting it. The query still runs. It saves
  egress, not work.
- Verdict: it saves a ~20 KB body. At the logged ~120 KB/s (`Downloaded 7335776 bytes in 61414 ms`) that's
  ~0.15 s, after paying the 3.6 s join and the 0.25 s handshake. Not worth the code. Revisit only for B, where it
  would make background refreshes cheap.

### D. Keep Wi-Fi up between opens

This is against the current design. `onExit` deliberately powers the radio down, or restarts on touch boards
(`CatalogActivity.cpp:24-33`; log line "WiFi stopped without restart on touch device"). It costs battery while
reading. Not recommended.

### E. Smaller wins that apply whatever option is chosen

- **Free space off the hot path.** Drop `refreshTitle()`'s `freeBytes` call from `fetchFeed` (:208). Keep it after
  a download (:448), or show it only when a download needs it. Otherwise the cache-first open can still stall for
  seconds on a card without valid FSInfo, and the render task stalls too, because it shares the SD lock.
- **Portal-check screen.** Each join spends ~0.65 s repainting PORTAL_CHECK for a 50 ms probe
  (`WifiSelectionActivity.cpp:1124-1131`; log @317864-318514). This is shared with every Wi-Fi user, so it's out of
  scope here, but it's free time to win back later.

## 3. Recommendation

Do A + the free-space part of E:

1. `OpdsBookBrowserActivity::onEnter` (`OpdsBookBrowserActivity.cpp:51-53`): `if (!browseOffline())
   checkAndConnectWifi();`. Keep `state = CHECK_WIFI` only for the fallback. Nothing else changes, because
   `fetchFeed` already reads the cache with no radio.
2. Add a "Refresh" action, shown only while `offline`, that calls `launchWifiSelection()`. It touches
   `rebuildRowItems` / `activateIndex` / `drawFooter` (or `screenHeader` for a header button) in the same file, the
   prev-row index bookkeeping (`prevRowPresent` offsets, :145-147, :223-228), and one new I18n key in
   `lib/I18n/translations/*.yaml`.
3. Remove the `refreshTitle()` call from `fetchFeed` (:208), or make it skip `freeBytes`, so the list paints without
   a FAT walk.

Result: the open costs one SD read of a ~20 KB file, a parse, and one ~0.7 s panel refresh. Expect ~1 s instead of
~5–6 s (based on serve2.log's offline open). The radio comes up only for Refresh, for downloading a book that isn't
on the card, for search, or for a page that was never cached.

Trade-offs: new uploads are invisible until Refresh. Orphaned page-N cache files pile up. The title reads "Offline"
until a refresh, which is honest but may need gentler wording (e.g. "Saved").

Not checked:
- the feed body and list paint times on a live open (the log was cut);
- whether this card's FSInfo is valid, i.e. how slow `freeBytes` is on a normal open;
- whether `atom:updated` on the cached feed could drive an automatic staleness rule.

#include "OpdsBookBrowserActivity.h"

#include <Arduino.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <I18n.h>
#include <LibraryBuilder.h>
#include <Logging.h>
#include <Memory.h>
#include <ZipFile.h>

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <optional>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "RecentBooksStore.h"
#include "activities/ActivityManager.h"
#include "activities/util/ConfirmationActivity.h"
#include "components/CatalogScreens.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "network/HttpDownloader.h"
#include "util/BookCacheUtils.h"
#include "util/OpdsFilename.h"
#include "util/PluginHttp.h"
#include "util/StringUtils.h"
#include "util/UrlUtils.h"

namespace fui = freeink::ui;

namespace {
constexpr char CACHE_DIR[] = "/.crosspoint/opds";
constexpr char DOWNLOADS_PATH[] = "/.crosspoint/opds/downloads.tsv";
// shortcut: the record is read whole; ~250 books at this cap, raise it if libraries grow past that.
constexpr size_t DOWNLOADS_CAP = 32 * 1024;
}  // namespace

OpdsBookBrowserActivity::OpdsBookBrowserActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                                 OpdsServer server)
    : CatalogActivity("OpdsBookBrowser", renderer, mappedInput, /*wantsTouchLongPress=*/true),
      server(std::move(server)) {}

void OpdsBookBrowserActivity::onEnter() {
  CatalogActivity::onEnter();
  loadDownloads();
  // Open from the saved feed when there is one: joining Wi-Fi costs ~5 s. Refresh goes online.
  if (browseOffline()) return;
  state = State::CHECK_WIFI;
  statusMessage = tr(STR_CHECKING_WIFI);
  checkAndConnectWifi();
}

void OpdsBookBrowserActivity::onExit() {
  releaseEntries();
  navigationHistory.clear();
  std::vector<std::pair<std::string, std::string>>().swap(downloads);
  CatalogActivity::onExit();
}

void OpdsBookBrowserActivity::activateIndex(const int index) {
  if (index < 0 || index >= listCount()) return;
  app.clearTapFlash();
  if (index == 0) {
    // Refresh: fetch live (rewriting the saved copy), joining Wi-Fi first if needed.
    wifiConnected() ? startBrowse() : launchWifiSelection();
    return;
  }
  const auto& entry = entries[index];
  entry.type == OpdsEntryType::BOOK ? downloadBook(entry) : navigateToEntry(entry);
}

bool OpdsBookBrowserActivity::handleButtons() {
  if (state == State::BROWSING && mappedInput.wasLongPressed(MappedInputManager::Button::Confirm, 1000)) {
    app.clearTapFlash();
    onRowLongPress(nav.selected);
    return true;
  }
  return CatalogActivity::handleButtons();
}

void OpdsBookBrowserActivity::onRowLongPress(const int index) {
  if (state != State::BROWSING || index < 0 || index >= listCount() || onDevice[index].empty()) return;
  const std::string path = onDevice[index];
  auto confirmation = makeUniqueNoThrow<ConfirmationActivity>(renderer, mappedInput, tr(STR_DELETE) + std::string("? "),
                                                              entries[index].title);
  if (!confirmation) {
    LOG_ERR("OPDS", "OOM: delete confirmation");
    return;
  }
  startActivityForResult(std::move(confirmation), [this, path](const ActivityResult& result) {
    // The dialog acts on press; its release must not also open or go back here.
    for (auto b : {MappedInputManager::Button::Confirm, MappedInputManager::Button::Back})
      if (mappedInput.isPressed(b)) mappedInput.suppressNextRelease(b);
    if (result.isCancelled) return;
    {
      // The render task reads rowItems; swap the marks under its lock.
      RenderLock lock(*this);
      if (!removeBookFile(path) && Storage.exists(path.c_str())) {
        // Still on the card: keep its record and recents so the row stays marked.
        LOG_ERR("OPDS", "cannot delete %s", path.c_str());
        return;
      }
      if (RECENT_BOOKS.removeByPath(path)) RECENT_BOOKS.saveToFile();
      library::markLibraryIndexDirty();
      const auto before = downloads.size();
      downloads.erase(
          std::remove_if(downloads.begin(), downloads.end(),
                         [&path](const std::pair<std::string, std::string>& d) { return d.second == path; }),
          downloads.end());
      if (downloads.size() != before) saveDownloads();
      rebuildRowItems();
    }
    closeRouting();
    requestUpdate();
  });
}

void OpdsBookBrowserActivity::buildScreen(UiScreen& screen) {
  screenHeader(screen, server.name.empty() ? tr(STR_OPDS_BROWSER) : server.name.c_str());
  if (!buildStatusScreen(screen, /*boldError=*/false, /*showDownloadTotal=*/true)) buildBrowsingScreen(screen);
}

void OpdsBookBrowserActivity::buildBrowsingScreen(UiScreen& screen) {
  if (entries.empty()) {
    screen.centeredText(tr(STR_NO_ENTRIES), screen.theme().bodyText);
    return;
  }

  fui::ListProps props;
  props.items = rowItems.data();
  props.count = static_cast<uint16_t>(rowItems.size());
  props.action = ACTION_ROW;
  props.inputMask = fui::InputTouch | fui::InputLongPress;  // physical buttons stay in loop()
  props.valueInset = 8;                                     // air between the nav chevron and the row edge
  syncListViewport(screen, props);
  screen.list(props);
}

void OpdsBookBrowserActivity::drawFooter() {
  MappedInputManager::Labels labels;
  switch (state) {
    case State::BROWSING: {
      // Feeds open; books and the pager rows fetch, matching the plugin catalog.
      const char* confirmLabel = tr(STR_OPEN);
      if (!entries.empty()) {
        const bool onPager = nav.selected == 0 || (prevRowPresent && nav.selected == 1) ||
                             (nextRowPresent && nav.selected == static_cast<int>(entries.size()) - 1);
        if (onPager || (entries[nav.selected].type == OpdsEntryType::BOOK && onDevice[nav.selected].empty()))
          confirmLabel = tr(STR_FETCH);
      }
      const char* searchLabel = (!searchTemplate.empty() && nav.selected == 0) ? tr(STR_SEARCH) : tr(STR_DIR_UP);
      labels = mappedInput.mapLabels(tr(STR_BACK), confirmLabel, searchLabel, tr(STR_DIR_DOWN));
      break;
    }
    case State::DOWNLOADING:
      labels = mappedInput.mapLabels(tr(STR_CANCEL), "", "", "");
      break;
    case State::ERROR:
      labels = mappedInput.mapLabels(tr(STR_BACK), cardFull ? tr(STR_OK_BUTTON) : tr(STR_RETRY), "", "");
      break;
    default:
      labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
      break;
  }
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}

void OpdsBookBrowserActivity::fetchFeed(const std::string& path) {
  if (server.url.empty()) {
    fail(StrId::STR_NO_SERVER_URL);
    return;
  }

  std::string url = UrlUtils::buildUrl(server.url, path);
  const std::string cached = cachePath(url);
  // A finished parser cannot take a second document, so the offline read gets a fresh one.
  std::optional<OpdsParser> parser;
  bool fetched = false;
  if (wifiConnected()) {
    parser.emplace();
    LOG_DBG("OPDS", "Fetching: %s", url.c_str());
    // Keep a copy of the feed for offline use; it replaces the old one only once complete.
    const std::string tmp = cached + ".tmp";
    HalFile copy;
    if (!Storage.exists(CACHE_DIR)) Storage.mkdir(CACHE_DIR);
    bool copying = Storage.openFileForWrite("OPDS", tmp, copy);
    fetched = HttpDownloader::fetchUrl(
        url,
        [&](const uint8_t* data, size_t len) {
          copying = copying && copy.write(data, len) == len;  // a short write must not replace the last good copy
          return parser->write(data, len) == len;
        },
        server.username, server.password);
    parser->flush();
    copying = copy.close() && copying;  // close flushes the last block
    if (fetched && *parser && copying) Storage.replaceFile(tmp.c_str(), cached.c_str());
    if (Storage.exists(tmp.c_str())) Storage.remove(tmp.c_str());
  }
  if (!fetched && !wifiConnected() && !Storage.exists(cached.c_str())) {
    launchWifiSelection();  // a page never saved: go online for it (success fetches currentPath)
    return;
  }
  if (!fetched) {
    parser.emplace();
    // No network: show the last copy of this feed, so on-device books stay reachable.
    if (!Storage.exists(cached.c_str()) || !Storage.readFileToStream(cached.c_str(), *parser, 1024)) {
      fail(StrId::STR_FETCH_FEED_FAILED);
      return;
    }
    parser->flush();
  }

  if (!*parser) {
    fail(StrId::STR_PARSE_FEED_FAILED);
    return;
  }

  searchTemplate = parser->getSearchTemplate();
  const auto& nextUrl = parser->getNextPageUrl();
  const auto& prevUrl = parser->getPrevPageUrl();
  const bool feedTruncated = parser->truncated();
  // Reset selection before swapping in a potentially shorter feed.
  nav.reset();
  entries = std::move(*parser).getEntries();

  entries.reserve(entries.size() + (prevUrl.empty() ? 0 : 1) + (nextUrl.empty() ? 0 : 1));
  prevRowPresent = !prevUrl.empty();
  nextRowPresent = !nextUrl.empty();
  if (prevRowPresent) {
    entries.insert(entries.begin(), OpdsEntry{OpdsEntryType::NAVIGATION, tr(STR_PREV_PAGE), "", prevUrl, ""});
  }
  if (nextRowPresent) {
    entries.push_back(OpdsEntry{OpdsEntryType::NAVIGATION, tr(STR_NEXT_PAGE), "", nextUrl, ""});
  }
  // The list opens from the saved feed, which may miss new uploads; the top row fetches the live one.
  entries.insert(entries.begin(), OpdsEntry{OpdsEntryType::NAVIGATION, tr(STR_REFRESH), "", "", ""});
  if (feedTruncated) {
    LOG_INF("OPDS", "Feed truncated to fit memory");
  }

  // Rows first: the render task reads them (and onDevice) once state says BROWSING.
  rebuildRowItems();
  state = entries.empty() ? State::ERROR : State::BROWSING;
  if (entries.empty()) errorMessage = tr(STR_NO_ENTRIES);
  requestUpdate();
}

// Derives rowItems from entries. Called whenever entries changes
// (fetchFeed()/releaseEntries()) so buildBrowsingScreen() reuses the cached
// rows on every repaint instead of rebuilding them per render.
void OpdsBookBrowserActivity::rebuildRowItems() {
  rowItems.clear();
  rowItems.reserve(entries.size());
  onDevice.assign(entries.size(), std::string());
  for (const auto& entry : entries) {
    fui::ListItem item;
    item.label = entry.title.c_str();
    if (entry.type == OpdsEntryType::BOOK && !entry.author.empty()) item.subtitle = entry.author.c_str();
    if (entry.type == OpdsEntryType::NAVIGATION) item.value = ">";
    if (entry.type == OpdsEntryType::BOOK) {
      onDevice[rowItems.size()] = devicePath(entry);
      if (!onDevice[rowItems.size()].empty()) item.value = tr(STR_ON_DEVICE);
    }
    item.actionValue = static_cast<int16_t>(rowItems.size());
    rowItems.push_back(item);
  }
}

// Where downloadBook() writes this book, so the browser can tell it is on the card.
std::string OpdsBookBrowserActivity::localPath(const OpdsEntry& book) const {
  std::string path = SETTINGS.opdsDownloadFolder;  // "" => SD root
  path += '/';
  path += opdsBookFilename(book.author, book.title, static_cast<OpdsFilenameFormat>(SETTINGS.opdsFilenameFormat));
  return path;
}

// The card path of a book: the one recorded at download, else the path a
// download would write now (books fetched before the record existed).
std::string OpdsBookBrowserActivity::devicePath(const OpdsEntry& book) const {
  if (!book.id.empty()) {
    for (const auto& d : downloads) {
      if (d.first == book.id && Storage.exists(d.second.c_str())) return d.second;
    }
  }
  std::string path = localPath(book);
  return Storage.exists(path.c_str()) ? path : std::string();
}

void OpdsBookBrowserActivity::loadDownloads() {
  downloads.clear();
  std::string text;
  if (!Storage.exists(DOWNLOADS_PATH) || !Storage.readFileToString("OPDS", DOWNLOADS_PATH, DOWNLOADS_CAP, text)) return;
  size_t start = 0;
  while (start < text.size()) {
    size_t end = text.find('\n', start);
    if (end == std::string::npos) end = text.size();
    const size_t tab = text.find('\t', start);
    if (tab != std::string::npos && tab < end)
      downloads.emplace_back(text.substr(start, tab - start), text.substr(tab + 1, end - tab - 1));
    start = end + 1;
  }
}

void OpdsBookBrowserActivity::saveDownloads() const {
  if (!Storage.exists(CACHE_DIR)) Storage.mkdir(CACHE_DIR);
  const std::string tmp = std::string(DOWNLOADS_PATH) + ".tmp";
  HalFile file;
  if (!Storage.openFileForWrite("OPDS", tmp, file)) return;
  bool ok = true;
  for (const auto& d : downloads) {
    ok = ok && file.write(d.first.data(), d.first.size()) == d.first.size() && file.write('\t') == 1 &&
         file.write(d.second.data(), d.second.size()) == d.second.size() && file.write('\n') == 1;
  }
  file.close();
  if (!ok || !Storage.replaceFile(tmp.c_str(), DOWNLOADS_PATH)) {
    LOG_ERR("OPDS", "cannot save download record");
    Storage.remove(tmp.c_str());
  }
}

std::string OpdsBookBrowserActivity::cachePath(const std::string& url) const {
  char name[48];
  snprintf(name, sizeof(name), "%s/%016" PRIx64 ".xml", CACHE_DIR, ZipFile::fnvHash64(url.data(), url.size()));
  return name;
}

bool OpdsBookBrowserActivity::browseOffline() {
  pendingDownload.reset();  // Wi-Fi was cancelled: startBrowse() must not retry the download
  if (!Storage.exists(cachePath(UrlUtils::buildUrl(server.url, currentPath)).c_str())) return false;
  startBrowse();
  return true;
}

void OpdsBookBrowserActivity::releaseEntries() {
  // The app's interaction table holds row indices (and hit rects) for the old
  // entries; stop routing touches against it until the next render.
  closeRouting();
  std::vector<OpdsEntry>().swap(entries);
  std::vector<fui::ListItem>().swap(rowItems);
  std::vector<std::string>().swap(onDevice);
}

void OpdsBookBrowserActivity::navigateToEntry(const OpdsEntry& entry) {
  navigationHistory.push_back(currentPath);
  // Resolve to a full URL so sub-sub-navigation retains parent path context
  const std::string feedUrl = UrlUtils::buildUrl(server.url, currentPath);
  currentPath = UrlUtils::buildUrl(feedUrl, entry.href);

  releaseEntries();
  startBrowse();
}

void OpdsBookBrowserActivity::onBackButton() {
  if (state == State::CHECK_WIFI || navigationHistory.empty()) {
    onGoHome();
  } else {
    currentPath = navigationHistory.back();
    navigationHistory.pop_back();
    releaseEntries();
    startBrowse();
  }
}

void OpdsBookBrowserActivity::startBrowse() {
  if (pendingDownload) {
    const OpdsEntry book = std::move(*pendingDownload);
    pendingDownload.reset();
    downloadBook(book);
    return;
  }
  cardFull = false;
  nav.reset();
  beginLoading();
  fetchFeed(currentPath);
}

void OpdsBookBrowserActivity::downloadFinished(bool cancelled) {
#if FREEINK_DEVICE_STICKY
  if (!cancelled && !openAfterDownload.empty()) {
    activityManager.goToReader(openAfterDownload);
    return;
  }
#endif
  startBrowse();
}

void OpdsBookBrowserActivity::downloadBook(const OpdsEntry& book) {
  openAfterDownload.clear();
#if FREEINK_DEVICE_STICKY
  const std::string onCard = devicePath(book);
  if (!onCard.empty()) {
    activityManager.goToReader(onCard);
    return;
  }
#endif
  if (!wifiConnected()) {
    pendingDownload = book;  // Wi-Fi's success path calls startBrowse(), which downloads it
    launchWifiSelection();
    return;
  }
  beginDownload(book.title);

  // Build full download URL relative to the current feed, not the root server URL
  const std::string feedUrl = UrlUtils::buildUrl(server.url, currentPath);
  std::string downloadUrl = UrlUtils::buildUrl(feedUrl, book.href);
  const char* folder = SETTINGS.opdsDownloadFolder;  // "" => SD root
  std::string filename = localPath(book);
  if (folder[0] != '\0' && !Storage.exists(folder) && !Storage.mkdir(folder)) {
    // exists()-guard first: mkdir's return-on-existing is unconfirmed. On real
    // failure, fall back to SD root so the download is never lost.
    LOG_ERR("OPDS", "mkdir failed for %s, using SD root", folder);
    filename.erase(0, filename.rfind('/'));
  }
  LOG_DBG("OPDS", "Downloading: %s -> %s", downloadUrl.c_str(), filename.c_str());

  // The selected book data is now copied into the download URL, filename, and
  // status line. Reclaim the catalog while TLS owns its record buffers; reload
  // the current feed when the transfer finishes.
  const std::string bookId = book.id;
  releaseEntries();

  // downloadFile() (CatalogActivity) releases font caches and checks the TLS heap floor.
  const auto result = downloadFile(downloadUrl, filename, server.username, server.password);
  if (result == HttpDownloader::OK) {
    uint8_t magic[4]{};
    HalFile file;
    if (Storage.openFileForRead("OPDS", filename.c_str(), file)) file.read(magic, sizeof(magic));
    file.close();
    if (magic[0] != 'P' || magic[1] != 'K' || magic[2] != 3 || magic[3] != 4) {
      Storage.remove(filename.c_str());
      finishDownload(HttpDownloader::HTTP_ERROR);
      return;
    }
    openAfterDownload = filename;
    if (!bookId.empty()) {
      downloads.erase(
          std::remove_if(downloads.begin(), downloads.end(),
                         [&bookId](const std::pair<std::string, std::string>& d) { return d.first == bookId; }),
          downloads.end());
      downloads.emplace_back(bookId, filename);
      saveDownloads();
    }
    clearBookCache(filename);
    library::markLibraryIndexDirty();
  }
  // Space is only checked once a write fails: the card's free-space query can take seconds.
  uint64_t free = 0;
  if (result == HttpDownloader::FILE_ERROR && Storage.freeBytes(free) && free < downloadTotal + 1024 * 1024) {
    cardFull = true;
    state = State::ERROR;
    errorMessage = tr(STR_CARD_FULL);
    requestUpdate();
    return;
  }
  finishDownload(result);
}

void OpdsBookBrowserActivity::performSearch(const std::string& query) {
  if (query.empty() || searchTemplate.empty()) {
    state = State::BROWSING;
    requestUpdate();
    return;
  }

  std::string url = searchTemplate;
  const std::string placeholder = "{searchTerms}";
  const size_t pos = url.find(placeholder);
  if (pos != std::string::npos) url.replace(pos, placeholder.length(), pluginhttp::urlEncodeQuery(query));

  navigationHistory.push_back(currentPath);
  currentPath = url;

  releaseEntries();
  startBrowse();
}

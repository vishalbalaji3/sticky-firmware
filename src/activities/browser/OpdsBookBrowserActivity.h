#pragma once
#include <OpdsParser.h>

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "OpdsServerStore.h"
#include "activities/CatalogActivity.h"

/**
 * Activity for browsing and downloading books from an OPDS server.
 * Supports navigation through catalog hierarchy and downloading EPUBs.
 */
class OpdsBookBrowserActivity final : public CatalogActivity {
 public:
  explicit OpdsBookBrowserActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, OpdsServer server);

  void onEnter() override;
  void onExit() override;

 private:
  std::vector<OpdsEntry> entries;
  // Row buffer, built whenever entries changes (fetchFeed()/releaseEntries())
  // so buildBrowsingScreen() reuses it on every repaint instead of rebuilding
  // a ListItem vector per render.
  std::vector<freeink::ui::ListItem> rowItems;
  // Per entry: where the book sits on the card, or empty when it is not there.
  std::vector<std::string> onDevice;
  void rebuildRowItems();
  std::string localPath(const OpdsEntry& book) const;
  std::string devicePath(const OpdsEntry& book) const;
  // Feed id -> card path of each book this browser downloaded, so marks survive
  // download-folder and filename-format changes. Mirrored in DOWNLOADS_PATH.
  std::vector<std::pair<std::string, std::string>> downloads;
  void loadDownloads();
  void saveDownloads() const;
  // The last copy of each fetched feed. The browser opens from it; the top Refresh row goes online.
  std::string cachePath(const std::string& url) const;
  bool browseOffline() override;
  // A download failed for lack of card space; the error screen says so and OK returns to the list.
  bool cardFull = false;
  std::vector<std::string> navigationHistory;
  std::string currentPath;
  std::string openAfterDownload;
  std::string searchTemplate;
  // Synthetic pager rows fetchFeed() bracketed the entries with; their footer
  // hint is Fetch (a server round-trip), not Open.
  bool prevRowPresent = false;
  bool nextRowPresent = false;
  OpdsServer server;  // Copied at construction — safe even if the store changes during browsing

  int listCount() const override { return state == State::BROWSING ? static_cast<int>(entries.size()) : 0; }
  bool hasSearch() const override { return !searchTemplate.empty(); }
  void activateIndex(int index) override;
  // Long-press (touch) or hold Confirm on an on-device book offers to delete it.
  void onRowLongPress(int index) override;
  bool handleButtons() override;
  void buildScreen(UiScreen& screen) override;
  void drawFooter() override;
  void buildBrowsingScreen(UiScreen& screen);
  void startBrowse() override;
  void downloadFinished(bool cancelled) override;
  void fetchFeed(const std::string& path);
  void releaseEntries();
  void navigateToEntry(const OpdsEntry& entry);
  void onBackButton() override;
  void downloadBook(const OpdsEntry& book);
  // A book tapped while offline: downloaded once Wi-Fi joins, instead of only reloading the list.
  std::optional<OpdsEntry> pendingDownload;
  void performSearch(const std::string& query) override;
};

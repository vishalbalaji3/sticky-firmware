#pragma once

#include <Epub.h>

#include <memory>
#include <string>

#include "AutoSyncPolicy.h"
#include "KOReaderSyncClient.h"
#include "ProgressMapper.h"

// Automatic KOReader progress sync: pull when a book opens, push when it is
// left, and the per-book status the reader menu shows.
namespace autosync {

// Total join budget. With no saved network in range the scan alone ends it, in about 1.5 s.
constexpr unsigned long kJoinTimeoutMs = 8000;

// True when the book should pull now.
bool shouldPullOnOpen(const std::string& path);
// Called when launching the automatic sync: the reader it reopens skips its pull once.
void skipNextPull(const std::string& path);
// pushOnly distinguishes exit uploads from completed pull/reconciliation.
void record(const std::string& path, bool ok, bool pushOnly = false);
std::string statusText(const std::string& path);
uint64_t syncScope(const std::string& document);

// Upload record for the local position, shared with the manual sync.
KOReaderProgress buildUploadProgress(const std::string& documentHash, const SavedProgressPosition& localProgress,
                                     const CrossPointPosition& localPosition, Epub* epub, const std::string& epubPath);

// Blocking: joins a saved network if needed, reads the remote position, uploads
// only when reconciliation permits it, and turns WiFi off again if it joined.
bool pushProgress(const std::shared_ptr<Epub>& epub, const CrossPointPosition& position);

#ifdef FREEINK_DEVICE_STICKY
// Blocking, on a joined network: true when the server holds exactly this book's synced position,
// so the open pull has nothing to do.
bool remoteMatches(const Epub& epub);
#endif

}  // namespace autosync

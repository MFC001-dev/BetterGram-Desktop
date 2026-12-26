// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#include "ayu/features/filters/filters_cache_controller.h"

#include "ayu/ayu_settings.h"
#include "ayu/data/ayu_database.h"
#include "ayu/features/filters/filters_controller.h"
#include "data/data_groups.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "rpl/event_stream.h"

#include "main/main_session.h"

#include <array>
#include <map>
#include <set>
#include <memory>
#include <mutex>
#include <unordered_set>

namespace FiltersCacheController {

std::mutex rebuildMutex;
std::mutex cacheMutex;
std::mutex filteredMessagesMutex;

rpl::event_stream<> filtersUpdateStream;

void fireUpdate() {
	filtersUpdateStream.fire({});
}

rpl::producer<> updates() {
	return filtersUpdateStream.events();
}

std::shared_ptr<const Cache> cache;

namespace {

using DialogKey = std::pair<uint64, uint64>;

DialogKey Key(not_null<PeerData*> peer) {
	return { peer->session().uniqueId(), peer->id.value };
}

// A collision only causes re-evaluation. Positive matches must remain
// available for grouped messages and the "show filtered" action.
struct NonMatch {
	DialogKey dialog = {};
	int64 message = 0;
};

std::array<NonMatch, 8192> nonMatches = {};
std::map<DialogKey, std::unordered_set<int64>> filteredMessages;
std::set<DialogKey> dialogsWithHiddenBlockedMessages;

// Evaluations not yet written to SQLite. Guarded by
// filteredMessagesMutex. Erases are always flushed immediately (see
// invalidateSingle), so an erase is the last entry of its batch and a
// stale upsert can never resurrect an invalidated message.
struct PendingPersist {
	DialogKey dialog = {};
	int64 message = 0;
	bool filtered = false;
	bool erase = false;
};

std::vector<PendingPersist> pendingPersist;
constexpr auto kPersistBatchSize = std::size_t(512);

// Fingerprint of the compiled pattern set, recomputed in buildCache().
// Persisted entries are trusted only while this matches the stored value.
std::string currentFilterFingerprint;

NonMatch &Slot(DialogKey dialog, int64 message) {
	const auto hash = dialog.first * 31 + dialog.second * 131 + uint64(message);
	return nonMatches[hash % nonMatches.size()];
}

} // namespace

std::shared_ptr<const Cache> buildCache() {
	const auto filters = AyuDatabase::getAllRegexFilters();
	const auto exclusions = AyuDatabase::getAllFiltersExclusions();

	auto shared = std::vector<HashablePattern>();
	auto byDialogId = std::unordered_map<ID, std::vector<ReversiblePattern>>();

	for (const auto &filter : filters) {
		if (!filter.enabled || filter.text.empty()) {
			continue;
		}

		auto flags = int(UREGEX_MULTILINE);
		if (filter.caseInsensitive) {
			flags |= UREGEX_CASE_INSENSITIVE;
		}

		auto status = U_ZERO_ERROR;
		const auto pattern = icu::RegexPattern::compile(
			icu::UnicodeString::fromUTF8(filter.text),
			flags,
			status);
		if (!pattern) {
			continue;
		}

		if (filter.dialogId) {
			byDialogId[*filter.dialogId].push_back({
				std::shared_ptr<icu::RegexPattern>(pattern),
				filter.reversed,
			});
		} else {
			shared.push_back({
				filter.id,
				{
					std::shared_ptr<icu::RegexPattern>(pattern),
					filter.reversed,
				},
			});
		}
	}

	{
		// FNV-1a over the enabled pattern set. Deterministic across
		// runs, so a restart with unchanged filters validates the
		// persisted evaluation cache instead of recomputing everything.
		auto hash = uint64(1469598103934665603ull);
		const auto mix = [&](uint64 value) {
			for (auto i = 0; i != 8; ++i) {
				hash ^= (value & 0xff);
				hash *= 1099511628211ull;
				value >>= 8;
			}
		};
		for (const auto &filter : filters) {
			if (!filter.enabled || filter.text.empty()) {
				continue;
			}
			for (const auto byte : filter.id) {
				mix(uint64(static_cast<unsigned char>(byte)));
			}
			for (const auto ch : filter.text) {
				mix(uint64(static_cast<unsigned char>(ch)));
			}
			mix(filter.dialogId.has_value() ? uint64(1) : uint64(0));
			if (filter.dialogId) {
				mix(uint64(*filter.dialogId));
			}
			mix(uint64(filter.reversed ? 2 : 0) | uint64(filter.caseInsensitive ? 4 : 0));
		}
		auto fingerprint = std::string();
		fingerprint.reserve(16);
		for (auto shift = 60; shift >= 0; shift -= 4) {
			fingerprint.push_back("0123456789abcdef"[(hash >> shift) & 0xf]);
		}
		currentFilterFingerprint = std::move(fingerprint);
	}

	auto exclByDialogId = buildExclusions(exclusions, shared);
	auto result = std::make_shared<Cache>();
	result->sharedPatterns = std::move(shared);
	result->patternsByDialogId = std::move(byDialogId);
	result->exclusionsByDialogId = std::move(exclByDialogId);

	return result;
}

void rebuildCache() {
	const auto rebuildLock = std::lock_guard(rebuildMutex);
	auto next = buildCache();
	{
		const auto cacheLock = std::lock_guard(cacheMutex);
		const auto filteredLock = std::lock_guard(filteredMessagesMutex);
		cache = std::move(next);
		filteredMessages.clear();
		nonMatches.fill(NonMatch{});
		dialogsWithHiddenBlockedMessages.clear();
		// Queued entries were evaluated against the previous pattern
		// set; drop them rather than persisting stale results.
		pendingPersist.clear();
	}
	loadPersistedFilterCache();
}

ExclusionsByDialogId buildExclusions(
		const std::vector<RegexFilterGlobalExclusion> &exclusions,
		const std::vector<HashablePattern> &shared) {
	auto exclusionsByDialogId = ExclusionsByDialogId();

	for (const auto &exclusion : exclusions) {
		auto &exclusionSet = exclusionsByDialogId[exclusion.dialogId];

		for (const auto &filter : shared) {
			if (filter.id == exclusion.filterId) {
				exclusionSet.insert(filter);
				break;
			}
		}
	}
	return exclusionsByDialogId;
}

void flushFilterCachePersistLocked() {
	if (pendingPersist.empty()) {
		return;
	}
	auto batch = std::vector<PendingPersist>();
	batch.swap(pendingPersist);
	if (!AyuSettings::getInstance().persistFilterCache()) {
		return;
	}
	// Upserts first, erases last: an erase is always the final entry of
	// its batch (invalidateSingle flushes right after queueing it), so
	// the applied order matches the in-memory order.
	auto upserts = std::vector<FilterCacheEntry>();
	auto erases = std::vector<FilterCacheEntry>();
	upserts.reserve(batch.size());
	erases.reserve(batch.size());
	for (const auto &pending : batch) {
		const auto entry = FilterCacheEntry{
			0,
			ID(pending.dialog.first),
			ID(pending.dialog.second),
			int(pending.message),
			pending.filtered,
		};
		(pending.erase ? erases : upserts).push_back(entry);
	}
	if (!upserts.empty()) {
		AyuDatabase::replaceFilterCacheEntries(upserts);
	}
	if (!erases.empty()) {
		AyuDatabase::removeFilterCacheEntries(erases);
	}
}

void flushFilterCachePersist() {
	const auto lock = std::lock_guard(filteredMessagesMutex);
	flushFilterCachePersistLocked();
}

void loadPersistedFilterCache() {
	if (!AyuSettings::getInstance().persistFilterCache()) {
		return;
	}
	try {
		const auto stored = AyuDatabase::getFilterCacheFingerprint();
		if (stored != currentFilterFingerprint) {
			// Pattern set changed (or first run): persisted evaluations
			// are stale, drop them instead of trusting them blindly.
			AyuDatabase::clearFilterCache();
			AyuDatabase::setFilterCacheFingerprint(currentFilterFingerprint);
			return;
		}
		const auto positives = AyuDatabase::getPositiveFilterCacheEntries();
		const auto negatives = AyuDatabase::getRecentNegativeFilterCacheEntries(8192);
		const auto lock = std::lock_guard(filteredMessagesMutex);
		for (const auto &entry : positives) {
			const auto key = DialogKey{
				uint64(entry.dialogFirst),
				uint64(entry.dialogSecond),
			};
			filteredMessages[key].insert(entry.messageId);
			dialogsWithHiddenBlockedMessages.insert(key);
		}
		for (const auto &entry : negatives) {
			const auto key = DialogKey{
				uint64(entry.dialogFirst),
				uint64(entry.dialogSecond),
			};
			Slot(key, entry.messageId) = NonMatch{ key, entry.messageId };
		}
	} catch (...) {
		// Best-effort cache: any failure just means recomputation.
	}
}

std::shared_ptr<const Cache> snapshot() {
	{
		const auto lock = std::lock_guard(cacheMutex);
		if (cache) {
			return cache;
		}
	}

	const auto rebuildLock = std::lock_guard(rebuildMutex);
	{
		const auto lock = std::lock_guard(cacheMutex);
		if (cache) {
			return cache;
		}
	}

	auto next = buildCache();
	const auto lock = std::lock_guard(cacheMutex);
	if (!cache) {
		cache = std::move(next);
		loadPersistedFilterCache();
	}
	return cache;
}

std::optional<bool> isFiltered(not_null<HistoryItem*> item) {
	const auto key = Key(item->history()->peer);
	const auto id = item->id.bare;
	const auto lock = std::lock_guard(filteredMessagesMutex);
	const auto it = filteredMessages.find(key);
	if (it != filteredMessages.end() && it->second.contains(id)) {
		return true;
	}
	const auto &slot = Slot(key, id);
	if (slot.dialog == key && slot.message == id) {
		return false;
	}
	return std::nullopt;
}

bool hasFilteredMessages(not_null<PeerData*> peer) {
	const auto key = Key(peer);
	const auto lock = std::lock_guard(filteredMessagesMutex);
	return dialogsWithHiddenBlockedMessages.contains(key)
		|| filteredMessages.contains(key);
}

void putHiddenBlockedMessage(not_null<HistoryItem*> item) {
	const auto key = Key(item->history()->peer);
	const auto lock = std::lock_guard(filteredMessagesMutex);
	dialogsWithHiddenBlockedMessages.insert(key);
}

void putFiltered(
		not_null<HistoryItem*> item,
		const Data::Group *group,
		bool res,
		const std::shared_ptr<const Cache> &matchedCache) {
	const auto cacheLock = std::lock_guard(cacheMutex);
	if (cache != matchedCache) {
		return;
	}

	const auto filteredLock = std::lock_guard(filteredMessagesMutex);
	const auto key = Key(item->history()->peer);
	const auto id = item->id.bare;
	if (!res) {
		Slot(key, id) = NonMatch{ key, id };
		pendingPersist.push_back(PendingPersist{ key, id, false, false });
		if (pendingPersist.size() >= kPersistBatchSize) {
			flushFilterCachePersistLocked();
		}
		return;
	}
	auto &dialog = filteredMessages[key];
	dialog.insert(id);
	pendingPersist.push_back(PendingPersist{ key, id, true, false });
	if (group) {
		for (const auto &groupItem : group->items) {
			dialog.insert(groupItem->id.bare);
			pendingPersist.push_back(PendingPersist{
				key,
				groupItem->id.bare,
				true,
				false });
		}
	}
	if (pendingPersist.size() >= kPersistBatchSize) {
		flushFilterCachePersistLocked();
	}
}

void invalidateSingle(not_null<HistoryItem*> item) {
	const auto key = Key(item->history()->peer);
	const auto id = item->id.bare;
	auto &slot = Slot(key, id);
	if (slot.dialog == key && slot.message == id) {
		slot = NonMatch{};
	}
	const auto it = filteredMessages.find(key);
	if (it != filteredMessages.end()) {
		it->second.erase(id);
		if (it->second.empty()) {
			filteredMessages.erase(it);
		}
	}
	pendingPersist.push_back(PendingPersist{ key, id, false, true });
	// Erases flush immediately so a queued upsert for the same message
	// can never resurrect a stale entry after a restart.
	flushFilterCachePersistLocked();
}

void invalidate(not_null<HistoryItem*> item) {
	const auto lock = std::lock_guard(filteredMessagesMutex);
	if (const auto group = item->history()->owner().groups().find(item)) {
		for (const auto &groupItem : group->items) {
			invalidateSingle(groupItem);
		}
	} else {
		invalidateSingle(item);
	}
}

} // namespace FiltersCacheController

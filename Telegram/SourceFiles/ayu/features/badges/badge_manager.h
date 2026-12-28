/*
 * This is the source code of AyuGram for Desktop.
 *
 * We do not and cannot prevent the use of our code,
 * but be respectful and credit the original author.
 *
 * Copyright @Radolyn, 2026
 */
#pragma once

#include "ayu/data/entities.h"
#include "ayu/features/badges/bettergram_badges.h"

#include <QtNetwork/QNetworkReply>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

class BadgeManager final : public QObject {
	Q_OBJECT

public:
	static BadgeManager &getInstance() {
		static const auto instance = new BadgeManager();
		return *instance;
	}

	BadgeManager(const BadgeManager &) = delete;
	BadgeManager &operator=(const BadgeManager &) = delete;
	BadgeManager(BadgeManager &&) = delete;
	BadgeManager &operator=(BadgeManager &&) = delete;

	void start();

	// Bitmask of BetterGramBadges::Level values held by this peer
	// (0 = none). The permanent admin id (kPermanentAdminUid) always
	// includes the Admin bit, even with an empty registry.
	[[nodiscard]] uint8_t levelsFor(ID peerId) const {
		auto result = uint8_t(0);
		const auto it = _masks.find(peerId);
		if (it != _masks.end()) {
			result = it->second;
		}
		if (BetterGramBadges::IsPermanentAdminUid(int64_t(peerId))) {
			result = uint8_t(result | uint8_t(BetterGramBadges::Level::Admin));
		}
		return result;
	}

	[[nodiscard]] bool hasLevel(
			ID peerId,
			BetterGramBadges::Level level) const {
		return (levelsFor(peerId) & uint8_t(level)) != 0;
	}

	void fetchRegistry();
	[[nodiscard]] rpl::producer<> changes() const {
		return _changes.events();
	}

	// Parses and signature-verifies a registry document, replaces the
	// cached entries/masks. Used for network responses and locally
	// after issuing a badge.
	bool applyRegistryData(const QByteArray &data);

	// Serializes the currently cached (verified) registry entries.
	[[nodiscard]] QByteArray registryData() const;

	enum class IssueError {
		None,
		NoEmbeddedPublicKey,
		BadPrivateKey,
		KeyMismatch,
	};

	// Signs a new entry for (uid, level) with the owner's private key
	// given as raw "d" hex or whole bettergram_badges.key JSON, then
	// self-verifies the signature against the embedded public key.
	// A mismatched (e.g. fork) key is refused here and never reaches
	// the registry. On success the entry is upserted in the cache.
	bool issueBadge(
		int64_t uid,
		BetterGramBadges::Level level,
		int64_t exp,
		const std::string &privateKeyInput,
		IssueError &error);

	// Removes the entry for (uid, level), or every level for uid when
	// level is empty. Returns true if anything was removed.
	bool revokeBadge(
		int64_t uid,
		std::optional<BetterGramBadges::Level> level);

	// Uploads registryData() to badges/badges.json in the original
	// BetterGram repository via the GitHub Contents API. The target
	// repository is hardcoded: a token for some fork cannot redirect
	// genuine clients, it simply lacks access there.
	void uploadRegistry(
		const QString &githubToken,
		std::function<void(bool)> done);

private:
	BadgeManager() = default;
	~BadgeManager();

	void makeRequest();
	void sendRequest();
	void gotResponse();
	void clearSentRequest();
	bool applyResponse(const QByteArray &response);
	void rebuildMasks();

	QTimer *_timer = nullptr;

	std::unique_ptr<QNetworkAccessManager> _manager;
	QNetworkReply *_reply = nullptr;

	rpl::lifetime _lifetime;
	rpl::event_stream<> _changes;

	struct RegistryEntry {
		int64_t uid = 0;
		BetterGramBadges::Level level = BetterGramBadges::Level::Supporter;
		int64_t exp = 0;
		std::string sigBase64;
	};
	std::vector<RegistryEntry> _entries;
	std::unordered_map<ID, uint8_t> _masks;

};

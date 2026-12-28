/*
 * This is the source code of AyuGram for Desktop.
 *
 * We do not and cannot prevent the use of our code,
 * but be respectful and credit the original author.
 *
 * Copyright @Radolyn, 2026
 */
#include "ayu/features/badges/badge_manager.h"

#include "ayu/ayu_settings.h"

#include <QtCore/QDateTime>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QTimer>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkRequest>

#include <algorithm>
#include <chrono>

namespace {

constexpr auto kRegistryUrl =
	"https://raw.githubusercontent.com/MFC001-dev/BetterGram-Desktop"
	"/main/badges/badges.json";
constexpr auto kFetchTimeout = std::chrono::seconds(15);
constexpr auto kRefreshInterval = 60 * 60 * 1000;

// Issuance uploads go only to the original repository. The URL is a
// compile-time constant on purpose: there is no setting to point it
// at a fork, and a fork-scoped token has no write access here.
constexpr auto kContentsApiUrl =
	"https://api.github.com/repos/MFC001-dev/BetterGram-Desktop"
	"/contents/badges/badges.json";
constexpr auto kCommitMessage = "BetterGram: update signed badges registry";

} // namespace

BadgeManager::~BadgeManager() {
	clearSentRequest();
}

void BadgeManager::start() {
	_manager = std::make_unique<QNetworkAccessManager>();

	_timer = new QTimer(this);
	connect(_timer, &QTimer::timeout, this, &BadgeManager::makeRequest);

	AyuSettings::getInstance().reduceNetworkActivityValue(
	) | rpl::on_next([=](bool disabled) {
		if (disabled) {
			_timer->stop();
			clearSentRequest();
		} else {
			makeRequest();
			_timer->start(kRefreshInterval);
		}
	}, _lifetime);
}

void BadgeManager::makeRequest() {
	sendRequest();
}

void BadgeManager::sendRequest() {
	if (!_manager) {
		return;
	}
	clearSentRequest();

	auto request = QNetworkRequest(QUrl(QString::fromLatin1(kRegistryUrl)));
	request.setAttribute(
		QNetworkRequest::RedirectPolicyAttribute,
		QNetworkRequest::NoLessSafeRedirectPolicy);
	request.setTransferTimeout(kFetchTimeout);
	_reply = _manager->get(request);
	connect(_reply, &QNetworkReply::finished, this, [=] {
		gotResponse();
	});
}

void BadgeManager::gotResponse() {
	if (!_reply) {
		return;
	}
	const auto data = _reply->readAll();
	const auto error = _reply->error();
	clearSentRequest();
	if (error != QNetworkReply::NoError) {
		DEBUG_LOG(("BadgeManager: registry request failed"));
		return;
	}
	applyResponse(data);
}

void BadgeManager::clearSentRequest() {
	if (_reply) {
		_reply->deleteLater();
		_reply = nullptr;
	}
}

bool BadgeManager::applyResponse(const QByteArray &response) {
	return applyRegistryData(response);
}

void BadgeManager::fetchRegistry() {
	makeRequest();
}

void BadgeManager::rebuildMasks() {
	auto masks = decltype(_masks)();
	for (const auto &entry : _entries) {
		auto &mask = masks[ID(entry.uid)];
		mask = uint8_t(mask | uint8_t(entry.level));
	}
	if (_masks != masks) {
		_masks = std::move(masks);
		_changes.fire({});
	}
}

bool BadgeManager::applyRegistryData(const QByteArray &data) {
	const auto document = QJsonDocument::fromJson(data);
	if (!document.isObject()) {
		DEBUG_LOG(("BadgeManager: not a JSON object received"));
		return false;
	}
	const auto badges = document.object().value("badges").toArray();
	const auto now = QDateTime::currentSecsSinceEpoch();

	std::vector<RegistryEntry> entries;
	for (const auto &badge : badges) {
		if (!badge.isObject()) {
			continue;
		}
		const auto obj = badge.toObject();
		const auto uid = obj.value("uid").toVariant().toLongLong();
		if (!uid) {
			continue;
		}
		const auto levelText = obj.value("level").toString();
		BetterGramBadges::Level level;
		if (!BetterGramBadges::ParseLevel(
				levelText.toStdString(), level)) {
			continue;
		}
		const auto exp = obj.value("exp").toVariant().toLongLong();
		if (exp != 0 && exp <= now) {
			continue;
		}
		const auto sig = QByteArray::fromBase64(
			obj.value("sig").toString().toLatin1());
		if (!BetterGramBadges::VerifySignature(
				uid,
				levelText.toStdString(),
				exp,
				reinterpret_cast<const uint8_t *>(sig.constData()),
				size_t(sig.size()))) {
			DEBUG_LOG(("BadgeManager: invalid signature for %1").arg(uid));
			continue;
		}
		entries.push_back(RegistryEntry{
			.uid = uid,
			.level = level,
			.exp = exp,
			.sigBase64 = obj.value("sig").toString().toStdString(),
		});
	}

	_entries = std::move(entries);
	rebuildMasks();
	DEBUG_LOG(("BadgeManager: loaded %1 signed badges").arg(_entries.size()));
	return true;
}

QByteArray BadgeManager::registryData() const {
	auto entries = _entries;
	std::sort(entries.begin(), entries.end(), [](const auto &a, const auto &b) {
		if (a.uid != b.uid) {
			return a.uid < b.uid;
		}
		return BetterGramBadges::LevelText(a.level)
			< BetterGramBadges::LevelText(b.level);
	});

	auto badges = QJsonArray();
	for (const auto &entry : entries) {
		badges.append(QJsonObject{
			{ "uid", entry.uid },
			{ "level", QString::fromLatin1(
				BetterGramBadges::LevelText(entry.level).data(),
				int(BetterGramBadges::LevelText(entry.level).size())) },
			{ "exp", entry.exp },
			{ "sig", QString::fromStdString(entry.sigBase64) },
		});
	}
	return QJsonDocument(QJsonObject{
		{ "v", 1 },
		{ "badges", badges },
	}).toJson(QJsonDocument::Indented);
}

bool BadgeManager::issueBadge(
		int64_t uid,
		BetterGramBadges::Level level,
		int64_t exp,
		const std::string &privateKeyInput,
		IssueError &error) {
	error = IssueError::None;
	if (!BetterGramBadges::HasEmbeddedPublicKey()) {
		error = IssueError::NoEmbeddedPublicKey;
		return false;
	}
	if (uid <= 0) {
		error = IssueError::BadPrivateKey;
		return false;
	}
	auto dHex = std::string();
	if (!BetterGramBadges::ParsePrivateExponentHex(privateKeyInput, dHex)) {
		error = IssueError::BadPrivateKey;
		return false;
	}
	const auto levelText = BetterGramBadges::LevelText(level);
	const auto signature = BetterGramBadges::SignSignature(
		uid,
		levelText,
		exp,
		dHex);
	if (signature.empty()) {
		error = IssueError::BadPrivateKey;
		return false;
	}
	if (!BetterGramBadges::VerifySignature(
			uid,
			levelText,
			exp,
			signature.data(),
			signature.size())) {
		// The pasted key does not belong to the embedded public key
		// (e.g. a fork's own keypair). Refuse to publish anything.
		error = IssueError::KeyMismatch;
		return false;
	}

	const auto sigBase64 = QByteArray(
		reinterpret_cast<const char *>(signature.data()),
		int(signature.size())).toBase64();
	std::erase_if(_entries, [&](const RegistryEntry &entry) {
		return entry.uid == uid && entry.level == level;
	});
	_entries.push_back(RegistryEntry{
		.uid = uid,
		.level = level,
		.exp = exp,
		.sigBase64 = sigBase64.toStdString(),
	});
	rebuildMasks();
	return true;
}

bool BadgeManager::revokeBadge(
		int64_t uid,
		std::optional<BetterGramBadges::Level> level) {
	const auto before = _entries.size();
	std::erase_if(_entries, [&](const RegistryEntry &entry) {
		return entry.uid == uid
			&& (!level || entry.level == *level);
	});
	if (_entries.size() == before) {
		return false;
	}
	rebuildMasks();
	return true;
}

void BadgeManager::uploadRegistry(
		const QString &githubToken,
		std::function<void(bool)> done) {
	if (githubToken.isEmpty()) {
		done(false);
		return;
	}
	if (!_manager) {
		_manager = std::make_unique<QNetworkAccessManager>();
	}
	const auto manager = _manager.get();

	auto authorizedRequest = QNetworkRequest(
		QUrl(QString::fromLatin1(kContentsApiUrl)));
	authorizedRequest.setRawHeader(
		"Authorization",
		QByteArray("Bearer ") + githubToken.toUtf8());
	authorizedRequest.setRawHeader("Accept", "application/vnd.github+json");
	authorizedRequest.setRawHeader("X-GitHub-Api-Version", "2022-11-28");

	auto *getReply = manager->get(authorizedRequest);
	connect(getReply, &QNetworkReply::finished, this, [=] {
		const auto status = getReply->attribute(
			QNetworkRequest::HttpStatusCodeAttribute).toInt();
		const auto payload = getReply->readAll();
		const auto failed = getReply->error() != QNetworkReply::NoError;
		getReply->deleteLater();
		if (failed && status != 404) {
			done(false);
			return;
		}
		auto sha = QString();
		if (!failed) {
			sha = QJsonDocument::fromJson(payload)
				.object().value("sha").toString();
		}
		auto body = QJsonObject{
			{ "message", QString::fromLatin1(kCommitMessage) },
			{ "content", QString::fromUtf8(registryData().toBase64()) },
		};
		if (!sha.isEmpty()) {
			body["sha"] = sha;
		}
		auto putRequest = authorizedRequest;
		putRequest.setHeader(
			QNetworkRequest::ContentTypeHeader,
			QStringLiteral("application/json"));
		auto *putReply = manager->put(
			putRequest,
			QJsonDocument(body).toJson(QJsonDocument::Compact));
		connect(putReply, &QNetworkReply::finished, this, [=] {
			const auto ok = putReply->error() == QNetworkReply::NoError;
			putReply->deleteLater();
			done(ok);
		});
	});
}

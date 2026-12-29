// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#include "ayu/data/messages_storage.h"

#include "ayu/data/ayu_database.h"
#include "ayu/utils/ayu_mapper.h"
#include "ayu/utils/telegram_helpers.h"
#include "base/unixtime.h"
#include "data/data_forum_topic.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "history/history_item_components.h"
#include "main/main_session.h"

namespace AyuMessages {
namespace {

template <typename DerivedMessage>
[[nodiscard]] std::vector<AyuMessageBase> ConvertToBase(
		const std::vector<DerivedMessage> &messages) {
	auto based = std::vector<AyuMessageBase>();
	based.reserve(messages.size());
	for (const auto &msg : messages) {
		based.push_back(static_cast<AyuMessageBase>(msg));
	}
	return based;
}

[[nodiscard]] ID SessionUserId(not_null<Main::Session*> session) {
	return ID(session->userId().bare & PeerId::kChatTypeMask);
}

void Map(not_null<HistoryItem*> item, AyuMessageBase &message) {
	const auto userId = SessionUserId(&item->history()->session());

	message.userId = userId;
	message.dialogId = getDialogIdFromPeer(item->history()->peer);
	message.groupedId = item->groupId().raw();
	message.peerId = item->history()->peer->id.value & PeerId::kChatTypeMask;
	message.fromId = item->from()->id.value & PeerId::kChatTypeMask;
	if (item->topic()) {
		message.topicId = item->topicRootId().bare;
	} else {
		message.topicId = 0;
	}
	message.messageId = item->id.bare;
	message.date = item->date();
	message.flags = AyuMapper::mapItemFlagsToMTPFlags(item);

	if (const auto edited = item->Get<HistoryMessageEdited>()) {
		message.editDate = edited->date;
	} else {
		message.editDate = base::unixtime::now();
	}

	message.views = item->viewsCount();
	message.fwdFlags = 0;
	message.fwdFromId = 0;
	// message.fwdName
	message.fwdDate = 0;
	// message.fwdPostAuthor
	if (const auto msgsigned = item->Get<HistoryMessageSigned>()) {
		message.postAuthor = msgsigned->author.toStdString();
	}
	message.replyFlags = 0;
	message.replyMessageId = 0;
	message.replyPeerId = 0;
	message.replyTopId = 0;
	message.replyForumTopic = false;
	// message.replySerialized
	// message.replyMarkupSerialized
	message.entityCreateDate = base::unixtime::now();

	auto serializedText = AyuMapper::serializeTextWithEntities(item);
	message.text = std::move(serializedText.first);
	message.textEntities = std::move(serializedText.second);

	// todo: implement mapping
	message.mediaPath = "/";
	// message.hqThumbPath
	message.documentType = 0; // document type none
	// message.documentSerialized
	// message.thumbsSerialized
	// message.documentAttributesSerialized
	// message.mimeType
}

} // namespace

void addEditedMessage(not_null<HistoryItem*> item) {
	auto message = EditedMessage();
	Map(item, message);

	if (message.text.empty()) {
		return;
	}

	AyuDatabase::addEditedMessage(message);
}

std::vector<AyuMessageBase> getEditedMessages(
		not_null<HistoryItem*> item,
		ID minId,
		ID maxId,
		int totalLimit) {
	const auto userId = SessionUserId(&item->history()->session());
	const auto dialogId = getDialogIdFromPeer(item->history()->peer);
	const auto msgId = item->id.bare;

	return ConvertToBase(AyuDatabase::getEditedMessages(
		userId,
		dialogId,
		msgId,
		minId,
		maxId,
		totalLimit));
}

bool hasRevisions(not_null<HistoryItem*> item) {
	const auto userId = SessionUserId(&item->history()->session());
	const auto dialogId = getDialogIdFromPeer(item->history()->peer);
	const auto msgId = item->id.bare;

	return AyuDatabase::hasRevisions(userId, dialogId, msgId);
}

void removeEditedMessage(ID fakeId) {
	AyuDatabase::removeEditedMessage(fakeId);
}

void saveDeletedMessages(std::vector<not_null<HistoryItem*>> &pending) {
	constexpr auto kBatchSize = 64;
	auto batch = std::vector<DeletedMessage>();
	auto positions = std::vector<size_t>();
	auto keepInHistory = std::vector<bool>(pending.size(), false);
	const auto flush = [&] {
		const auto archived = AyuDatabase::addDeletedMessages(batch);
		for (auto i = size_t(0); i < archived.size(); ++i) {
			if (!archived[i]) {
				keepInHistory[positions[i]] = true;
			}
		}
		batch.clear();
		positions.clear();
	};
	for (auto i = size_t(0); i < pending.size(); ++i) {
		const auto item = pending[i];
		if (!isMessageSavable(item)) {
			continue;
		}
		auto &message = batch.emplace_back();
		Map(item, message);
		// The archive can store captions, but it does not store attachments.
		keepInHistory[i] = message.text.empty() || item->media();
		if (message.text.empty()) {
			batch.pop_back();
			continue;
		}
		positions.push_back(i);
		if (batch.size() == kBatchSize) {
			flush();
		}
	}
	flush();

	auto toDestroy = pending.begin();
	for (auto i = size_t(0); i < pending.size(); ++i) {
		const auto item = pending[i];
		if (keepInHistory[i]) {
			if (item->ttlDestroyAt() > 0) {
				item->applyTTL(0);
			}
			item->setDeleted();
		} else {
			*toDestroy++ = item;
		}
	}
	pending.erase(toDestroy, pending.end());
}

std::vector<AyuMessageBase> getDeletedMessages(
		not_null<PeerData*> peer,
		ID topicId,
		ID minId,
		ID maxId,
		int totalLimit,
		const QString &searchQuery) {
	const auto userId = SessionUserId(&peer->session());
	return ConvertToBase(AyuDatabase::getDeletedMessages(
		userId,
		getDialogIdFromPeer(peer),
		topicId,
		minId,
		maxId,
		totalLimit,
		searchQuery.toStdString()));
}

bool hasDeletedMessages(not_null<PeerData*> peer, ID topicId) {
	const auto userId = SessionUserId(&peer->session());
	return AyuDatabase::hasDeletedMessages(userId, getDialogIdFromPeer(peer), topicId);
}

void removeDeletedMessages(
		not_null<PeerData*> peer,
		const std::vector<ID> &messageIds) {
	const auto userId = SessionUserId(&peer->session());
	AyuDatabase::removeDeletedMessages(
		userId, getDialogIdFromPeer(peer), messageIds);
}

void clearDeletedMessages(not_null<PeerData*> peer, ID topicId) {
	const auto userId = SessionUserId(&peer->session());
	AyuDatabase::clearDeletedMessages(userId, getDialogIdFromPeer(peer), topicId);
}

} // namespace AyuMessages

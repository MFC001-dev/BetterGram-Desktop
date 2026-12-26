#pragma once

class HistoryItem;

namespace Main {
class Session;
} // namespace Main

namespace AyuPlugins {

void Manage(not_null<Main::Session*> session);
[[nodiscard]] bool Enabled(not_null<Main::Session*> session);
void Filter(
	not_null<Main::Session*> session,
	not_null<QObject*> context,
	const QString &text,
	Fn<void(QString result, QString error)> done);

// Fire-and-forget notification for a newly received message. Observe-only:
// the host process cannot change the already-delivered message.
void NotifyIncoming(
	not_null<Main::Session*> session,
	not_null<HistoryItem*> item);

} // namespace AyuPlugins

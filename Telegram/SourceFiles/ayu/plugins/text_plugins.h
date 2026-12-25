#pragma once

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

} // namespace AyuPlugins

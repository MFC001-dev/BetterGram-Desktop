#include "ayu/plugins/text_plugins.h"

#include "ayu/ayu_settings.h"
#include "core/application.h"
#include "data/data_document.h"
#include "data/data_media_types.h"
#include "api/api_common.h"
#include "apiwrap.h"
#include "data/data_peer_id.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_account.h"
#include "main/main_session.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QFile>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QPointer>
#include <QtCore/QProcess>
#include <QtCore/QTimer>
#include <QtCore/QRegularExpression>
#include <QtWidgets/QApplication>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QFormLayout>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QDialog>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QLabel>
#include <QtWidgets/QListWidget>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QVBoxLayout>

#include <map>

#ifdef Q_OS_WIN
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#endif // Q_OS_WIN

namespace AyuPlugins {
namespace {

struct State {
	QJsonArray plugins;
	QPointer<QDialog> manager;
	int revision = 0;
	bool busy = false;
	int receiveInFlight = 0;
};

using States = std::map<Main::Session*, std::shared_ptr<State>>;

States &Sessions() {
	static auto result = States();
	return result;
}

QString Folder() {
	return QCoreApplication::applicationDirPath() + u"/desktop-plugins/"_q;
}

#ifdef Q_OS_WIN
// Resource limits for the plugin subprocess via a Windows Job Object.
// This bounds accidents/runaway code (memory + CPU); it is not a security
// sandbox — plugin code still runs with the user's privileges. Failing
// to apply the limits aborts the run instead of executing unbounded.
struct PluginJob {
	HANDLE handle = nullptr;

	~PluginJob() {
		if (handle != nullptr) {
			CloseHandle(handle);
		}
	}
};

[[nodiscard]] bool LimitToJob(
		not_null<QProcess*> process,
		const std::shared_ptr<PluginJob> &job) {
	job->handle = CreateJobObjectW(nullptr, nullptr);
	if (job->handle == nullptr) {
		return false;
	}
	auto info = JOBOBJECT_EXTENDED_LIMIT_INFORMATION{};
	info.BasicLimitInformation.LimitFlags =
		JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
		| JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION
		| JOB_OBJECT_LIMIT_ACTIVE_PROCESS
		| JOB_OBJECT_LIMIT_PROCESS_MEMORY
		| JOB_OBJECT_LIMIT_JOB_MEMORY
		| JOB_OBJECT_LIMIT_PROCESS_TIME;
	info.BasicLimitInformation.ActiveProcessLimit = 1;
	// 4 seconds of user CPU (100-ns units). The 5 s wall-clock timeout
	// in Run() remains the outer bound.
	info.BasicLimitInformation.PerProcessUserTimeLimit.QuadPart =
		LONGLONG(4) * 10000000LL;
	info.ProcessMemoryLimit = SIZE_T(512) * 1024 * 1024;
	info.JobMemoryLimit = SIZE_T(512) * 1024 * 1024;
	if (!SetInformationJobObject(
		job->handle,
		JobObjectExtendedLimitInformation,
		&info,
		sizeof(info))) {
		return false;
	}
	const auto pid = static_cast<DWORD>(process->processId());
	const auto own = OpenProcess(
		PROCESS_SET_QUOTA | PROCESS_TERMINATE | PROCESS_QUERY_INFORMATION,
		FALSE,
		pid);
	if (own == nullptr) {
		return false;
	}
	const auto assigned = AssignProcessToJobObject(job->handle, own);
	CloseHandle(own);
	return assigned != FALSE;
}
#endif // Q_OS_WIN

// An executable path relative to the application avoids searching PATH or
// running another interpreter from the user's downloads or current directory.
void Run(
		not_null<QObject*> context,
		const QJsonObject &request,
		Fn<void(QJsonObject)> callback) {
	const auto process = new QProcess(context);
#ifdef Q_OS_WIN
	const auto job = std::make_shared<PluginJob>();
#endif // Q_OS_WIN
	process->setWorkingDirectory(Folder());
	process->setStandardErrorFile(QProcess::nullDevice());
	const auto done = std::make_shared<Fn<void(QJsonObject)>>(std::move(callback));
	const auto finish = [=](QJsonObject reply) {
		if (!*done) {
			return;
		}
		auto call = base::take(*done);
		process->deleteLater();
		call(std::move(reply));
	};
	// On a timeout, let Qt reap the child before completing the request.
	// A failed start is the only error with no finished signal.
	const auto aborted = std::make_shared<bool>(false);
	const auto abortRun = [=] {
		*aborted = true;
		if (process->state() == QProcess::NotRunning) {
			finish({});
		} else {
			process->kill();
		}
	};
	QObject::connect(process, &QProcess::errorOccurred, process, abortRun);
	QObject::connect(process, &QProcess::finished, process, [=] {
		const auto bytes = process->readAllStandardOutput();
		finish((!*aborted && process->exitStatus() == QProcess::NormalExit
			&& process->exitCode() == 0 && bytes.size() <= 1024 * 1024)
			? QJsonDocument::fromJson(bytes).object()
			: QJsonObject());
	});
	QTimer::singleShot(5000, process, abortRun);
	QObject::connect(process, &QProcess::started, process, [=] {
#ifdef Q_OS_WIN
		if (!LimitToJob(process, job)) {
			*aborted = true;
			process->kill();
			return;
		}
#endif // Q_OS_WIN
		process->write(QJsonDocument(request).toJson(QJsonDocument::Compact));
		process->closeWriteChannel();
	});
	process->start(Folder() + u"python/python.exe"_q,
		{ u"-I"_q, u"-S"_q, Folder() + u"host.py"_q });
}

PeerData *ResolveActionPeer(
		not_null<Main::Session*> session,
		qint64 chatId) {
	if (chatId == 0) {
		return nullptr;
	}
	if (chatId > 0) {
		const auto raw = uint64(chatId);
		if (const auto peer = session->data().peerLoaded(PeerId(raw))) {
			return peer;
		}
		if (const auto peer = session->data().peerLoaded(
				peerFromUser(UserId(raw)))) {
			return peer;
		}
		if (const auto peer = session->data().peerLoaded(
				peerFromChannel(ChannelId(raw)))) {
			return peer;
		}
	} else if (const auto peer = session->data().peerLoaded(
			peerFromChat(ChatId(uint64(-chatId))))) {
		return peer;
	}
	return nullptr;
}

// Executes client() actions recorded by the Python host (e.g.
// send_message from a plugin receive hook). Only plain-text sends to
// already-known peers are honored, capped at ten per operation.
void ExecuteActions(
		not_null<Main::Session*> session,
		const QJsonArray &actions) {
	const auto limit = std::min<qsizetype>(actions.size(), 10);
	for (auto i = 0; i != limit; ++i) {
		const auto action = actions.at(i).toObject();
		const auto method = action.value(u"method"_q).toString();
		if (method != u"send_message"_q && method != u"send_text"_q) {
			continue;
		}
		const auto text = action.value(u"text"_q).toString();
		if (text.trimmed().isEmpty() || text.size() > 65536) {
			continue;
		}
		const auto peer = ResolveActionPeer(
			session,
			action.value(u"chat_id"_q).toInteger());
		if (!peer) {
			continue;
		}
		auto message = ApiWrap::MessageToSend(
			Api::SendAction(session->data().history(peer)));
		message.textWithTags = { text, TextWithTags::Tags() };
		session->api().sendMessage(std::move(message));
	}
}

} // namespace

bool Enabled(not_null<Main::Session*> session) {
	const auto it = Sessions().find(session.get());
	return it != Sessions().end() && !it->second->plugins.isEmpty();
}

void Manage(not_null<Main::Session*> session) {
	auto &entry = Sessions()[session.get()];
	if (!entry) {
		entry = std::make_shared<State>();
		session->lifetime().add([key = session.get()] {
			auto &states = Sessions();
			const auto i = states.find(key);
			if (i != states.end()) {
				if (i->second->manager) {
					i->second->manager->close();
				}
				states.erase(i);
			}
		});
	}
	const auto state = entry;
	if (state->manager) {
		state->manager->raise();
		state->manager->activateWindow();
		return;
	}
	const auto dialog = new QDialog(QApplication::activeWindow());
	state->manager = dialog;
	dialog->setAttribute(Qt::WA_DeleteOnClose);
	dialog->setWindowTitle(u"BetterGram · Плагины exteraGram"_q);
	dialog->resize(480, 360);
	const auto layout = new QVBoxLayout(dialog);
	const auto info = new QLabel(
		u"Только для этого аккаунта до выхода или перезапуска. "
		"Включённые плагины получают текст при отправке в основном чате. "
		"Поддерживаются Python-хуки исходящего текста без Android и Java. "
		"Опционально (настройки) плагины также получают уведомления "
		"о входящих сообщениях."_q,
		dialog);
	info->setWordWrap(true);
	layout->addWidget(info);
	const auto list = new QListWidget(dialog);
	layout->addWidget(list);
	const auto refresh = [=] {
		list->clear();
		for (const auto &item : state->plugins) {
			const auto obj = item.toObject();
			list->addItem(obj.value(u"name"_q).toString()
				+ u"  "_q + obj.value(u"version"_q).toString()
				+ u"  ·  "_q + obj.value(u"id"_q).toString());
		}
	};
	refresh();
	const auto add = new QPushButton(u"Загрузить .plugin…"_q, dialog);
	const auto remove = new QPushButton(u"Отключить выбранный"_q, dialog);
	const auto editSettings = new QPushButton(u"Настройки выбранного…"_q, dialog);
	layout->addWidget(add);
	layout->addWidget(remove);
	layout->addWidget(editSettings);
	QObject::connect(editSettings, &QPushButton::clicked, dialog, [=] {
		const auto index = list->currentRow();
		if (index < 0 || index >= state->plugins.size()) {
			return;
		}
		auto spec = state->plugins.at(index).toObject();
		const auto schema = spec.value(u"settings_schema"_q).toObject();
		if (schema.isEmpty()) {
			QMessageBox::information(dialog, u"BetterGram"_q,
				u"Плагин не объявляет настроек (settings_schema)."_q);
			return;
		}
		const auto values = spec.value(u"settings"_q).toObject();
		const auto settingsDialog = new QDialog(dialog);
		settingsDialog->setAttribute(Qt::WA_DeleteOnClose);
		settingsDialog->setWindowTitle(u"Настройки плагина"_q);
		const auto form = new QFormLayout(settingsDialog);
		auto checkboxes = std::map<QString, QCheckBox*>();
		auto editors = std::map<QString, QLineEdit*>();
		auto kinds = std::map<QString, QString>();
		for (auto it = schema.constBegin(); it != schema.constEnd(); ++it) {
			const auto key = it.key();
			const auto entry = it.value().toObject();
			const auto kind = entry.value(u"type"_q).toString();
			const auto title = entry.value(u"title"_q).toString().isEmpty()
				? key
				: entry.value(u"title"_q).toString();
			kinds[key] = kind;
			if (kind == u"bool"_q) {
				const auto box = new QCheckBox(title, settingsDialog);
				box->setChecked(values.value(key).toBool(
					entry.value(u"default"_q).toBool()));
				checkboxes[key] = box;
				form->addRow(box);
			} else {
				const auto editor = new QLineEdit(settingsDialog);
				const auto current = values.value(key);
				editor->setText(kind == u"str"_q
					? current.toString(entry.value(u"default"_q).toString())
					: QString::number(current.toDouble(
						entry.value(u"default"_q).toDouble())));
				editors[key] = editor;
				form->addRow(title, editor);
			}
		}
		const auto row = new QHBoxLayout();
		form->addRow(row);
		const auto save = new QPushButton(u"Сохранить"_q, settingsDialog);
		const auto cancel = new QPushButton(u"Отмена"_q, settingsDialog);
		row->addWidget(save);
		row->addWidget(cancel);
		QObject::connect(cancel, &QPushButton::clicked, settingsDialog,
			[settingsDialog] { settingsDialog->close(); });
		QObject::connect(save, &QPushButton::clicked, settingsDialog, [=] {
			auto updated = values;
			for (const auto &[key, box] : checkboxes) {
				updated.insert(key, box->isChecked());
			}
			for (const auto &[key, editor] : editors) {
				const auto text = editor->text().trimmed();
				auto ok = true;
				if (kinds.at(key) == u"int"_q) {
					ok = false;
					const auto number = text.toLongLong(&ok);
					if (ok) {
						updated.insert(key, number);
					}
				} else if (kinds.at(key) == u"float"_q) {
					ok = false;
					const auto number = text.toDouble(&ok);
					if (ok) {
						updated.insert(key, number);
					}
				} else {
					updated.insert(key, text);
				}
				if (!ok) {
					QMessageBox::warning(settingsDialog, u"BetterGram"_q,
						u"Некорректное числовое значение для «"_q + key + u"»."_q);
					return;
				}
			}
			auto updatedSpec = spec;
			updatedSpec.insert(u"settings"_q, updated);
			state->plugins.replace(index, updatedSpec);
			++state->revision;
			refresh();
			settingsDialog->close();
		});
		settingsDialog->open();
	});
	QObject::connect(remove, &QPushButton::clicked, dialog, [=] {
		if (const auto index = list->currentRow(); index >= 0) {
			state->plugins.removeAt(index);
			++state->revision;
			refresh();
		}
	});
	QObject::connect(add, &QPushButton::clicked, dialog, [=] {
		const auto guard = QPointer<QDialog>(dialog);
		const auto path = QFileDialog::getOpenFileName(dialog,
			u"Выберите плагин"_q, Folder() + u"examples"_q,
			u"exteraGram (*.plugin)"_q);
		if (!guard || path.isEmpty()) {
			return;
		}
		auto file = QFile(path);
		constexpr auto kMaxBytes = 512 * 1024;
		if (!file.open(QIODevice::ReadOnly) || file.size() > kMaxBytes) {
			QMessageBox::warning(dialog, u"BetterGram"_q,
				u"Файл недоступен или превышает 512 КиБ."_q);
			return;
		}
		const auto bytes = file.read(kMaxBytes + 1);
		const auto source = QString::fromUtf8(bytes);
		if (bytes.size() > kMaxBytes || source.toUtf8() != bytes || bytes.isEmpty()) {
			QMessageBox::warning(dialog, u"BetterGram"_q, u"Нужен файл UTF-8."_q);
			return;
		}
		const auto hash = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
		// Best-effort preview parsed from the source before any run.
		// The host re-validates everything during the check operation;
		// this exists so the user sees what they are about to approve.
		const auto metaValue = [&](const QString &name) {
			const auto pattern = QRegularExpression(
				u"__"_q + name + u"__\\s*=\\s*['\"]([^'\"]*)['\"]"_q);
			const auto match = pattern.match(source);
			return match.hasMatch() ? match.captured(1) : QString();
		};
		const auto pluginIdPreview = metaValue(u"id"_q);
		auto permissionsPreview = QStringList();
		{
			const auto match = QRegularExpression(
				u"__permissions__\\s*=\\s*\\[([^\\]]*)\\]"_q).match(source);
			if (match.hasMatch()) {
				auto items = QRegularExpression(
					u"'([^']+)'|\"([^\"]+)\""_q).globalMatch(match.captured(1));
				while (items.hasNext()) {
					const auto item = items.next();
					const auto value = item.captured(1).isEmpty()
						? item.captured(2)
						: item.captured(1);
					if (!value.isEmpty()) {
						permissionsPreview << value;
					}
				}
			}
		}
		auto sourcePreview = source.split(u"\n"_q).mid(0, 15).join(u"\n"_q);
		if (sourcePreview.size() > 1200) {
			sourcePreview = sourcePreview.left(1200) + u"..."_q;
		}
		auto replacesExisting = false;
		if (!pluginIdPreview.isEmpty()) {
			for (const auto &item : state->plugins) {
				if (item.toObject().value(u"id"_q).toString() == pluginIdPreview) {
					replacesExisting = true;
					break;
				}
			}
		}
		const auto choice = QMessageBox::warning(dialog, u"Запустить Python-код?"_q,
			u"Плагин получит права вашей учётной записи Windows, доступ к "
			"файлам, сети и исходящему тексту. Процесс ограничен "
			"Windows Job Object (512 МиБ RAM, 4 с CPU, тайм-аут 5 с), "
			"но полной изоляции нет. Запускайте только проверенный код.\n"_q
			+ (pluginIdPreview.isEmpty()
				? QString()
				: u"\nID: "_q + pluginIdPreview + u"\n"_q)
			+ (replacesExisting
				? u"Плагин с таким ID уже включён и будет заменён.\n"_q
				: QString())
			+ u"Заявленные разрешения: "_q
			+ (permissionsPreview.isEmpty()
				? u"(не указаны)"_q
				: permissionsPreview.join(u", "_q))
			+ u"\n\nSHA-256\n"_q + QString::fromLatin1(hash.toHex())
			+ u"\n\nПервые строки плагина:\n"_q + sourcePreview,
			QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
		if (!guard || choice != QMessageBox::Yes || Core::App().passcodeLocked()) {
			return;
		}
		add->setEnabled(false);
		Run(dialog, {
			{ u"op"_q, u"check"_q },
			{ u"plugins"_q, QJsonArray{ QJsonObject{ { u"source"_q, source } } } },
		}, [=](QJsonObject obj) {
			add->setEnabled(true);
			const auto id = obj.value(u"id"_q).toString();
			if (obj.value(u"status"_q) != u"ok"_q || id.isEmpty()) {
				QMessageBox::warning(dialog, u"BetterGram"_q,
					u"Плагин несовместим или Python недоступен. "_q
					+ obj.value(u"error"_q).toString());
				return;
			}
			obj.insert(u"source"_q, source);
			auto replaced = false;
			for (auto i = 0; i != state->plugins.size(); ++i) {
				if (state->plugins.at(i).toObject().value(u"id"_q).toString() == id) {
					state->plugins.replace(i, obj);
					replaced = true;
					break;
				}
			}
			if (!replaced) {
				state->plugins.append(obj);
			}
			++state->revision;
			refresh();
		});
	});
	dialog->open();
}

void NotifyIncoming(
		not_null<Main::Session*> session,
		not_null<HistoryItem*> item) {
	if (!AyuSettings::getInstance().pluginReceiveHooks()) {
		return;
	}
	const auto it = Sessions().find(session.get());
	if (it == Sessions().end()) {
		return;
	}
	const auto state = it->second;
	if (state->receiveInFlight >= 4) {
		return;
	}
	const auto revision = state->revision;
	++state->receiveInFlight;
	auto attachments = QJsonArray();
	if (const auto media = item->media()) {
		if (const auto document = media->document()) {
			attachments.append(QJsonObject{
				{ u"type"_q, u"document"_q },
				{ u"mime"_q, document->mimeString() },
				{ u"name"_q, document->filename() },
				{ u"size"_q, document->size },
			});
		} else if (media->photo()) {
			attachments.append(QJsonObject{
				{ u"type"_q, u"photo"_q },
			});
		}
	}
	// Fire-and-forget: the hook runs in its own short-lived process and
	// only its settings round-trip is applied back. At most four runs
	// are in flight; extra messages are skipped rather than queued.
	Run(QCoreApplication::instance(), {
		{ u"op"_q, u"receive"_q },
		{ u"account"_q, session->account().storageIndex() },
		{ u"text"_q, item->originalText().text },
		{ u"chatId"_q, qint64(item->history()->peer->id.value) },
		{ u"senderId"_q, qint64(item->from()->id.value) },
		{ u"messageId"_q, qint64(item->id.bare) },
		{ u"attachments"_q, attachments },
		{ u"plugins"_q, state->plugins },
	}, [=](QJsonObject result) {
		--state->receiveInFlight;
		const auto settings = result.value(u"settings"_q).toArray();
		if (result.value(u"status"_q).toString() == u"ok"_q
			&& revision == state->revision
			&& settings.size() == state->plugins.size()) {
			for (auto i = 0; i != settings.size(); ++i) {
				auto spec = state->plugins.at(i).toObject();
				spec.insert(u"settings"_q, settings.at(i).toObject());
				state->plugins.replace(i, spec);
			}
		}
		if (result.value(u"status"_q).toString() == u"ok"_q) {
			ExecuteActions(session, result.value(u"actions"_q).toArray());
		}
	});
}

void Filter(
	not_null<Main::Session*> session,
	not_null<QObject*> context,
	const QString &text,
	Fn<void(QString, QString)> done) {
	const auto state = Sessions().at(session.get());
	if (state->busy) {
		done({}, u"Дождитесь обработки предыдущего сообщения."_q);
		return;
	}
	state->busy = true;
	const auto revision = state->revision;
	const auto release = std::shared_ptr<State>(state.get(), [state](State*) {
		state->busy = false;
	});
	Run(context, {
		{ u"op"_q, u"send"_q },
		{ u"account"_q, session->account().storageIndex() },
		{ u"text"_q, text },
		{ u"plugins"_q, state->plugins },
	}, [=](QJsonObject result) {
		(void)release;
		const auto status = result.value(u"status"_q).toString();
		const auto settings = result.value(u"settings"_q).toArray();
		const auto value = result.value(u"text"_q).toString();
		if (revision != state->revision
			|| settings.size() != state->plugins.size()
			|| (status != u"ok"_q && status != u"cancel"_q)
			|| value.trimmed().isEmpty()) {
			done({}, u"Ошибка плагина. Текст остался в черновике."_q);
			return;
		}
		for (auto i = 0; i != settings.size(); ++i) {
			auto spec = state->plugins.at(i).toObject();
			spec.insert(u"settings"_q, settings.at(i).toObject());
			state->plugins.replace(i, spec);
		}
		if (status == u"ok"_q) {
			ExecuteActions(session, result.value(u"actions"_q).toArray());
		}
		if (status == u"cancel"_q) {
			done({}, u"Плагин отменил отправку."_q);
		} else {
			done(value, {});
		}
	});
}

} // namespace AyuPlugins

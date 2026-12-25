#include "ayu/plugins/text_plugins.h"

#include "core/application.h"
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
#include <QtWidgets/QApplication>
#include <QtWidgets/QDialog>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QLabel>
#include <QtWidgets/QListWidget>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QVBoxLayout>

#include <map>

namespace AyuPlugins {
namespace {

struct State {
	QJsonArray plugins;
	QPointer<QDialog> manager;
	int revision = 0;
	bool busy = false;
};

using States = std::map<Main::Session*, std::shared_ptr<State>>;

States &Sessions() {
	static auto result = States();
	return result;
}

QString Folder() {
	return QCoreApplication::applicationDirPath() + u"/desktop-plugins/"_q;
}

// An executable path relative to the application avoids searching PATH or
// running another interpreter from the user's downloads or current directory.
void Run(
		not_null<QObject*> context,
		const QJsonObject &request,
		Fn<void(QJsonObject)> callback) {
	const auto process = new QProcess(context);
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
		process->write(QJsonDocument(request).toJson(QJsonDocument::Compact));
		process->closeWriteChannel();
	});
	process->start(Folder() + u"python/python.exe"_q,
		{ u"-I"_q, u"-S"_q, Folder() + u"host.py"_q });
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
		"Поддерживаются Python-хуки исходящего текста без Android и Java."_q,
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
	layout->addWidget(add);
	layout->addWidget(remove);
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
		const auto choice = QMessageBox::warning(dialog, u"Запустить Python-код?"_q,
			u"Плагин получит права вашей учётной записи Windows, доступ к "
			"файлам, сети и исходящему тексту. Изоляции нет. Запускайте "
			"только проверенный код.\n\nSHA-256\n"_q + QString::fromLatin1(hash.toHex()),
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
			for (const auto &item : state->plugins) {
				if (item.toObject().value(u"id"_q).toString() == id) {
					QMessageBox::warning(dialog, u"BetterGram"_q,
						u"Плагин с таким ID уже включён."_q);
					return;
				}
			}
			obj.insert(u"source"_q, source);
			state->plugins.append(obj);
			++state->revision;
			refresh();
		});
	});
	dialog->open();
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
		if (status == u"cancel"_q) {
			done({}, u"Плагин отменил отправку."_q);
		} else {
			done(value, {});
		}
	});
}

} // namespace AyuPlugins

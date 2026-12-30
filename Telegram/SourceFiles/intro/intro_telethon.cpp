#include "intro/intro_telethon.h"

#include "config.h"
#include "lang/lang_keys.h"
#include "settings/cloud_password/settings_cloud_password_common.h"
#include "ui/layers/generic_box.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/fields/password_input.h"
#include "ui/widgets/labels.h"

#include "styles/style_layers.h"
#include "styles/style_widgets.h"

#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QPointer>
#include <QtCore/QProcess>
#include <QtCore/QRegularExpression>
#include <QtCore/QStandardPaths>
#include <QtWidgets/QFileDialog>

namespace Intro::details {

void FillTelethonLoginBox(
		not_null<Ui::GenericBox*> box,
		Fn<QByteArray()> currentLoginLink) {
	box->setTitle(tr::ayu_telethon_login());
	struct State {
		QPointer<QProcess> process;
		QString path;
		rpl::variable<QString> notice;
		rpl::variable<QString> action;
		bool canConfirm = false;
		bool helperReplied = false;
	};
	const auto state = box->lifetime().make_state<State>();
	state->notice = tr::ayu_telethon_instructions(tr::now);
	state->action = tr::ayu_telethon_check(tr::now);

	box->addRow(object_ptr<Ui::FlatLabel>(
		box,
		state->notice.value(),
		st::defaultFlatLabel));
	const auto choose = box->addRow(object_ptr<Ui::LinkButton>(
		box,
		tr::ayu_telethon_choose(tr::now)));
	choose->setClickedCallback([=] {
		const auto weak = QPointer<Ui::GenericBox>(box.get());
		const auto path = QFileDialog::getOpenFileName(
			box,
			tr::ayu_telethon_choose(tr::now),
			QString(),
			u"Telethon (*.session *.txt);;All files (*)"_q);
		if (weak && !path.isEmpty()) {
			state->path = path;
			choose->setText(QFileInfo(path).fileName());
		}
	});

	const auto stringSession = Settings::CloudPassword::AddPasswordField(
		box->verticalLayout(),
		tr::ayu_telethon_string_placeholder(),
		QString());
	const auto apiId = box->addRow(object_ptr<Ui::InputField>(
		box,
		st::defaultInputField,
		rpl::single(u"API ID"_q)));
	apiId->setInputMethodHints(Qt::ImhDigitsOnly);
	const auto apiHash = Settings::CloudPassword::AddPasswordField(
		box->verticalLayout(),
		rpl::single(u"API Hash"_q),
		QString());

	box->addButton(state->action.value(), [=] {
		if (const auto process = state->process.data()) {
			if (!state->canConfirm) {
				return;
			}
			const auto link = currentLoginLink();
			const auto prefix = QByteArray("tg://login?token=");
			if (!link.startsWith(prefix) || link.size() <= prefix.size()) {
				state->notice = tr::ayu_telethon_qr_wait(tr::now);
				return;
			}
			state->canConfirm = false;
			state->notice = tr::ayu_telethon_checking(tr::now);
			process->write(link.mid(prefix.size()) + '\n');
			return;
		}

		const auto sessionText = stringSession->text().trimmed();
		const auto hasFile = QFileInfo(state->path).isFile();
		const auto enteredId = apiId->getLastText().trimmed();
		const auto enteredHash = apiHash->text().trimmed();
		const auto useClientCredentials = enteredId.isEmpty() && enteredHash.isEmpty();
		auto validId = useClientCredentials;
		const auto id = useClientCredentials ? ApiId : enteredId.toInt(&validId);
		const auto hash = useClientCredentials ? QString::fromLatin1(ApiHash) : enteredHash;
		const auto hashPattern = QRegularExpression(u"^[A-Fa-f0-9]{32}$"_q);
		if ((!hasFile && sessionText.isEmpty())
			|| sessionText.size() > 4096
			|| !validId
			|| id <= 0
			|| !hashPattern.match(hash).hasMatch()) {
			state->notice = tr::ayu_telethon_check_fields(tr::now);
			return;
		}
#ifdef Q_OS_WIN
		auto python = QStandardPaths::findExecutable(u"py"_q);
		auto args = python.isEmpty() ? QStringList() : QStringList{ u"-3"_q };
		if (python.isEmpty()) {
			python = QStandardPaths::findExecutable(u"python"_q);
		}
#else
		const auto python = QStandardPaths::findExecutable(u"python3"_q);
		auto args = QStringList();
#endif
		auto source = QFile(u":/gui/intro/telethon_pair.py"_q);
		if (python.isEmpty() || !source.open(QIODevice::ReadOnly)) {
			state->notice = tr::ayu_telethon_python(tr::now);
			return;
		}

		const auto process = new QProcess(box);
		state->process = process;
		state->helperReplied = false;
		choose->setDisabled(true);
		stringSession->setDisabled(true);
		apiId->setDisabled(true);
		apiHash->setDisabled(true);
		state->notice = tr::ayu_telethon_checking(tr::now);
		process->setStandardErrorFile(QProcess::nullDevice());
		QObject::connect(process, &QProcess::readyReadStandardOutput, box, [=] {
			while (process->canReadLine()) {
				const auto message = QJsonDocument::fromJson(process->readLine()).object();
				const auto status = message.value("status").toString();
				if (status.isEmpty()) {
					continue;
				}
				state->helperReplied = true;
				if (status == u"ready"_q) {
					state->canConfirm = true;
					state->action = tr::ayu_telethon_confirm(tr::now);
					state->notice = tr::ayu_telethon_confirm_id(
						tr::now, lt_id, message.value("user_id").toString());
				} else if (status == u"expired"_q) {
					state->canConfirm = true;
					state->notice = tr::ayu_telethon_qr_wait(tr::now);
				} else if (status == u"accepted"_q) {
					box->closeBox();
					return;
				} else if (status == u"missing_telethon"_q) {
					state->notice = tr::ayu_telethon_install(tr::now);
				} else if (status == u"invalid_format"_q) {
					state->notice = tr::ayu_telethon_invalid_format(tr::now);
				} else if (status == u"unreadable_file"_q) {
					state->notice = tr::ayu_telethon_unreadable_file(tr::now);
				} else if (status == u"sqlite_error"_q) {
					state->notice = tr::ayu_telethon_sqlite_error(tr::now);
				} else if (status == u"unauthorized"_q) {
					state->notice = tr::ayu_telethon_unauthorized(tr::now);
				} else if (status == u"bot_session"_q) {
					state->notice = tr::ayu_telethon_bot_session(tr::now);
				} else if (status == u"connection_error"_q) {
					state->notice = tr::ayu_telethon_connection_error(tr::now);
				} else if (status == u"api_credentials"_q) {
					state->notice = tr::ayu_telethon_api_credentials(tr::now);
				} else if (status == u"telegram_error"_q) {
					const auto stage = message.value("stage").toString();
					state->notice = (stage == u"confirm"_q)
						? tr::ayu_telethon_qr_rejected(tr::now)
						: tr::ayu_telethon_account_rejected(tr::now);
				} else if (status == u"timeout"_q) {
					const auto stage = message.value("stage").toString();
					state->notice = (stage == u"connect"_q)
						? tr::ayu_telethon_connect_timeout(tr::now)
						: (stage == u"account"_q)
						? tr::ayu_telethon_account_timeout(tr::now)
						: tr::ayu_telethon_confirm_timeout(tr::now);
				} else {
					state->notice = tr::ayu_telethon_failed(tr::now);
				}
			}
		});
		const auto reset = [=] {
			state->process = nullptr;
			state->canConfirm = false;
			state->action = tr::ayu_telethon_check(tr::now);
			choose->setDisabled(false);
			stringSession->setDisabled(false);
			apiId->setDisabled(false);
			apiHash->setDisabled(false);
			process->deleteLater();
		};
		QObject::connect(process, &QProcess::errorOccurred, box, [=](QProcess::ProcessError error) {
			if (error == QProcess::FailedToStart) {
				state->notice = tr::ayu_telethon_python(tr::now);
				reset();
			}
		});
		QObject::connect(process, &QProcess::finished, box, [=](int code, QProcess::ExitStatus exit) {
			if (!state->helperReplied) {
				state->notice = tr::ayu_telethon_python(tr::now);
			} else if (state->canConfirm || code != 0 || exit != QProcess::NormalExit) {
				state->notice = tr::ayu_telethon_failed(tr::now);
			}
			reset();
		});

		const auto request = QJsonDocument(QJsonObject{
			{ "path", sessionText.isEmpty() ? state->path : QString() },
			{ "string_session", sessionText },
			{ "api_id", id },
			{ "api_hash", hash },
		}).toJson(QJsonDocument::Compact) + '\n';
		QObject::connect(process, &QProcess::started, box, [process, request] {
			process->write(request);
		}, Qt::SingleShotConnection);
		stringSession->clear();
		apiHash->clear();
		args << u"-E"_q << u"-P"_q << u"-c"_q << QString::fromUtf8(source.readAll());
		process->start(python, args);
	});
	box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
	box->boxClosing() | rpl::on_next([=] {
		if (const auto process = state->process.data()) {
			process->disconnect(box);
			process->kill();
		}
	}, box->lifetime());
}

} // namespace Intro::details

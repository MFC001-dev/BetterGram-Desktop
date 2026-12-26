#include "window/window_logout_box.h"

#include "core/application.h"
#include "data/data_user.h"
#include "lang/lang_keys.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "mtproto/mtproto_dc_options.h"
#include "settings/sections/settings_local_passcode.h"
#include "settings/sections/settings_local_storage.h"
#include "settings/sections/settings_main.h"
#include "settings/detailed_settings_button.h"
#include "storage/storage_domain.h"
#include "ui/boxes/confirm_box.h"
#include "ui/layers/generic_box.h"
#include "ui/vertical_list.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"

#include <vector>

namespace Window {

namespace {

void ShowConfirmation(
		not_null<Controller*> window,
		Main::Account *account,
		base::weak_qptr<Ui::GenericBox> options) {
	const auto session = account && account->sessionExists()
		? &account->session()
		: nullptr;
	const auto callback = [
		options,
		weakAccount = base::make_weak(account),
		weakSession = base::make_weak(session),
		locked = !account,
		hadSession = (session != nullptr)
	](Fn<void()> close) {
		const auto account = weakAccount.get();
		const auto allowed = locked || (account && (!hadSession || weakSession));
		if (options) {
			options->closeBox();
		}
		if (close) {
			close();
		}
		if (allowed) {
			Core::App().logoutWithChecks(account);
		}
	};
	window->show(Ui::MakeConfirmBox({
		.text = LogoutConfirmationText(account),
		.confirmed = callback,
		.confirmText = tr::lng_settings_logout(),
		.confirmStyle = &st::attentionBoxButton,
	}));
}

} // namespace

void ShowLogoutConfirmation(
		not_null<Controller*> window,
		Main::Account *account) {
	ShowConfirmation(window, account, {});
}

void ShowLogoutOptions(
		not_null<Controller*> window,
		not_null<Main::Session*> session) {
	window->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(tr::lng_settings_logout());
		box->setWidth(st::boxWideWidth);

		const auto content = box->verticalLayout();
		Ui::AddSubsectionTitle(content, tr::lng_logout_alternatives());

		const auto addRow = [&](
				rpl::producer<QString> title,
				rpl::producer<QString> description,
				const style::icon &icon,
				Fn<void()> action) {
			const auto row = content->add(object_ptr<DetailedSettingsButton>(
				content,
				std::move(title),
				std::move(description),
				Settings::IconDescriptor{ &icon },
				std::nullopt,
				st::logoutOptionsButtonStyle));
			row->setClickedCallback(crl::guard(session, [
				box,
				action = std::move(action)
			] {
				const auto run = action;
				box->closeBox();
				run();
			}));
		};
		const auto &domain = session->domain();
		addRow(
			tr::lng_menu_add_account(),
			tr::lng_logout_add_account_about(),
			st::logoutIconAddAccount,
			[=] {
				Core::App().setActivePrimaryWindow(window);
				session->domain().addActivated(MTP::Environment{});
			});
		const auto openSettings = [=](Settings::Type section) {
			window->invokeForSessionController(
				&session->account(),
				nullptr,
				[=](not_null<SessionController*> controller) {
					controller->showSettings(section);
				});
		};
		if (!domain.local().hasLocalPasscode()) {
			addRow(
				tr::lng_logout_set_passcode(),
				tr::lng_logout_set_passcode_about(),
				st::logoutIconSetPasscode,
				[=] { openSettings(Settings::LocalPasscodeCreateId()); });
		}
		addRow(
			tr::lng_logout_clear_cache(),
			tr::lng_logout_clear_cache_about(),
			st::logoutIconClearCache,
			[=] { openSettings(Settings::LocalStorageId()); });
		addRow(
			tr::lng_logout_contact_support(),
			tr::lng_logout_contact_support_about(),
			st::logoutIconContactSupport,
			[=] {
				window->invokeForSessionController(
					&session->account(),
					nullptr,
					Settings::OpenAskQuestionConfirm);
			});

		Ui::AddSubsectionTitle(content, tr::ayu_AccountsHeader());
		for (auto &[index, account] : session->domain().accounts()) {
			if (!account) {
				continue;
			}
			const auto weakAccount = base::make_weak(account.get());
			const auto otherSession = account->maybeSession();
			const auto isCurrent = (account.get() == &session->account());
			auto title = QString();
			auto description = QString();
			if (otherSession && otherSession->user()) {
				title = otherSession->user()->name();
				description = otherSession->user()->phone();
			} else {
				title = u"Account "_q + QString::number(account->storageIndex() + 1);
			}
			if (isCurrent) {
				description += (description.isEmpty() ? QString() : u" · "_q)
					+ tr::ayu_CurrentAccount(tr::now);
			}
			addRow(
				rpl::single(title),
				rpl::single(description),
				st::menuIconShowAll,
				[=] {
					if (const auto actual = weakAccount.get()) {
						window->showAccount(actual);
					}
				});
		}
		addRow(
			tr::ayu_LogoutOtherAccounts(),
			tr::ayu_LogoutOtherAccountsAbout(),
			st::logoutIconClearCache,
			[=] {
				window->show(Ui::MakeConfirmBox({
					.text = tr::ayu_LogoutOtherAccounts(tr::now),
					.confirmed = [=](Fn<void()> &&close) {
						// Collect first: logging out mutates the
						// accounts list we would be iterating.
						auto targets = std::vector<Main::Account*>();
						const auto current = &session->account();
						for (auto &[index, account]
							: session->domain().accounts()) {
							if (account && account.get() != current) {
								targets.push_back(account.get());
							}
						}
						for (const auto target : targets) {
							Core::App().logoutWithChecks(target);
						}
						close();
					},
					.confirmText = tr::lng_settings_logout(),
					.confirmStyle = &st::attentionBoxButton,
				}));
			});
		addRow(
			tr::ayu_LogoutAllAccounts(),
			tr::ayu_LogoutAllAccountsAbout(),
			st::logoutIconClearCache,
			[=] { ShowConfirmation(window, nullptr, box.get()); });

		box->addButton(
			tr::lng_settings_logout(),
			crl::guard(session, [=] {
				ShowConfirmation(window, &session->account(), box.get());
			}),
			st::attentionBoxButton);
		box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
	}), Ui::LayerOption::CloseOther);
}

} // namespace Window

// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#include "ayu/ui/settings/settings_other.h"

#include "lang_auto.h"
#include "ayu/ui/boxes/donate_qr_box.h"
#include "ayu/ui/settings/ayu_builder.h"
#include "ayu/ui/settings/settings_ayu_utils.h"
#include "ayu/ui/settings/settings_main.h"
#include "ayu/ui/boxes/bettergram_donate_qr_box.h"
#include "ayu/features/badges/badge_manager.h"
#include "ayu/utils/telegram_helpers.h"
#include "ayu/ayu_settings.h"
#include "boxes/abstract_box.h"
#include "core/application.h"
#include "data/data_user.h"
#include "lang/lang_text_entity.h"
#include "main/main_session.h"
#include "settings/settings_builder.h"
#include "settings/settings_common.h"
#include "ui/boxes/confirm_box.h"
#include "ui/text/text_utilities.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/wrap/vertical_layout.h"
#include "ui/integration.h"
#include "ui/painter.h"
#include "ui/rect.h"
#include "ui/vertical_list.h"
#include "window/themes/window_theme.h"
#include "window/window_session_controller.h"

#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"

#include <QDesktopServices>
#include <QGuiApplication>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>

#include <vector>
#include <QSvgRenderer>

namespace Settings {

using namespace Builder;
using namespace AyuBuilder;

namespace {

struct Asset {
	QString icon;
	QColor background;
};

[[nodiscard]] Asset GetAsset(const QString &name) {
	const auto isNightMode = Window::Theme::IsNightMode();
	const auto normalized = name.toLower();
	return {
		.icon = u":/gui/icons/ayu/donates/%1.svg"_q.arg(normalized),
		.background = isNightMode ? QColor(0xEEEEEE) : QColor(0x242B2C),
	};
}

[[nodiscard]] QImage GetImage(const QString &name) {
	const auto iconData = GetAsset(name);

	const auto factor = style::DevicePixelRatio();
	const auto size = st::menuIconLink.size();
	auto image = QImage(
		size * factor,
		QImage::Format_ARGB32_Premultiplied);
	image.setDevicePixelRatio(factor);
	image.fill(Qt::transparent);
	{
		auto p = QPainter(&image);
		auto hq = PainterHighQualityEnabler(p);

		p.setPen(Qt::NoPen);
		p.setBrush(iconData.background);
		p.drawRoundedRect(Rect(size), size.width() / 4., size.height() / 4.);
		p.setBrush(Qt::transparent);

		auto svgIcon = QSvgRenderer(iconData.icon);
		svgIcon.render(&p, Rect(size));
	}

	return image;
}

[[nodiscard]] not_null<Ui::SettingsButton*> AddDonate(
		not_null<Ui::SettingsButton*> button,
		const QString &name) {
	const auto btnContainer = Ui::CreateChild<Ui::RpWidget>(button);
	const auto &buttonSt = button->st();
	const auto fullHeight = buttonSt.height
		+ rect::m::sum::v(buttonSt.padding);

	const auto iconWidget = Ui::CreateChild<Ui::RpWidget>(button.get());

	const auto icon = GetImage(name);
	iconWidget->resize(icon.size() / style::DevicePixelRatio());
	iconWidget->paintRequest(
	) | rpl::on_next([=] {
		auto p = QPainter(iconWidget);
		p.drawImage(0, 0, icon);
	}, iconWidget->lifetime());

	button->sizeValue(
	) | rpl::on_next([=](const QSize &s) {
		iconWidget->moveToLeft(
			button->st().iconLeft
				+ (st::menuIconShop.width() - iconWidget->width()) / 2,
			(s.height() - iconWidget->height()) / 2);
		btnContainer->moveToLeft(
			iconWidget->x() - (fullHeight - iconWidget->height()) / 2,
			0);
	}, iconWidget->lifetime());

	btnContainer->resize(fullHeight, fullHeight);

	return button;
}

// BetterGram's own TON donate button. The QR box encodes a
// ton://transfer link whose comment is pre-filled with the current
// user's own Telegram id, so the admin can issue the badge by id.
void AddBetterGramTonDonate(
		not_null<Window::SessionController*> controller,
		not_null<Ui::VerticalLayout*> container) {
	const auto ownId = QString::number(
		qint64(getBareID(controller->session().user())));
	const auto button = AddDonate(
		AddButtonWithIcon(
			container,
			rpl::single(u"TON"_q),
			st::settingsButton),
		u"ton"_q);
	button->setClickedCallback([=] {
		auto box = Box(
			Ui::FillBetterGramDonateQrBox,
			u"UQA8RTGoYKdFT-pDkDDPGI1FPnxWOTL5eWUKANpSyg4jyCaT"_q,
			ownId,
			GetAsset(u"ton"_q).icon);
		controller->show(std::move(box));
	});
}

// Owner-only issuance of signed BetterGram badges by Telegram id.
// The private key is used in memory for this one action and is
// never stored by the client. Signing is self-verified against the
// embedded public key inside BadgeManager, so a key that does not
// belong to this build's owner keypair is refused before anything
// is published. Without a GitHub token the updated registry is
// saved next to the executable for manual upload.
void BuildBetterGramBadgeIssuance(SectionBuilder &builder) {
	const auto controller = builder.controller();
	builder.add([=](const BuildContext &ctx) {
		v::match(ctx, [&](const WidgetContext &wctx) {
			const auto container = wctx.container;

			AddSubsectionTitle(
				container,
				tr::ayu_bettergram_badges_header());

			const auto uidField = container->add(
				object_ptr<Ui::InputField>(
					container,
					st::settingsChatIntroField,
					tr::ayu_bettergram_badge_uid_placeholder()),
				st::settingsChatIntroFieldMargins);
			const auto daysField = container->add(
				object_ptr<Ui::InputField>(
					container,
					st::settingsChatIntroField,
					tr::ayu_bettergram_badge_days_placeholder(),
					u"365"_q),
				st::settingsChatIntroFieldMargins);

			const auto supporterCheck = container->add(
				object_ptr<Ui::Checkbox>(
					container,
					tr::ayu_bettergram_supporter_title(tr::now),
					true),
				st::settingsCheckboxPadding);
			const auto adminCheck = container->add(
				object_ptr<Ui::Checkbox>(
					container,
					tr::ayu_bettergram_admin_title(tr::now),
					false),
				st::settingsCheckboxPadding);
			const auto verifiedCheck = container->add(
				object_ptr<Ui::Checkbox>(
					container,
					tr::ayu_bettergram_verified_title(tr::now),
					false),
				st::settingsCheckboxPadding);

			const auto privateKeyField = container->add(
				object_ptr<Ui::InputField>(
					container,
					st::settingsChatIntroField,
					tr::ayu_bettergram_badge_private_key_placeholder()),
				st::settingsChatIntroFieldMargins);
			const auto tokenField = container->add(
				object_ptr<Ui::InputField>(
					container,
					st::settingsChatIntroField,
					tr::ayu_bettergram_badge_token_placeholder()),
				st::settingsChatIntroFieldMargins);

			const auto checkedLevels = [=] {
				auto result = std::vector<BetterGramBadges::Level>();
				if (supporterCheck->checked()) {
					result.push_back(BetterGramBadges::Level::Supporter);
				}
				if (adminCheck->checked()) {
					result.push_back(BetterGramBadges::Level::Admin);
				}
				if (verifiedCheck->checked()) {
					result.push_back(BetterGramBadges::Level::Verified);
				}
				return result;
			};

			const auto publishRegistry = [=](const QString &doneText) {
				const auto token = tokenField->getTextWithTags().text
					.trimmed();
				if (token.isEmpty()) {
					const auto path = QDir(
						QCoreApplication::applicationDirPath())
						.filePath(u"bettergram_badges.json"_q);
					auto file = QFile(path);
					if (file.open(QIODevice::WriteOnly)) {
						file.write(BadgeManager::getInstance().registryData());
						file.close();
					}
					controller->showToast(
						tr::ayu_bettergram_badge_saved_locally(
							tr::now,
							lt_path,
							path));
					return;
				}
				BadgeManager::getInstance().uploadRegistry(token, [=](bool ok) {
					controller->showToast(ok
						? doneText
						: tr::ayu_bettergram_badge_upload_failed(tr::now));
					if (ok) {
						BadgeManager::getInstance().fetchRegistry();
					}
				});
			};

			const auto parseUid = [=] {
				auto ok = false;
				const auto uid = uidField->getTextWithTags().text
					.trimmed().toLongLong(&ok);
				return (ok && uid > 0)
					? std::optional<int64_t>(uid)
					: std::optional<int64_t>();
			};

			AddButtonWithIcon(
				container,
				tr::ayu_bettergram_badge_issue(),
				st::settingsButton)->setClickedCallback([=] {
				const auto uid = parseUid();
				if (!uid) {
					controller->showToast(
						tr::ayu_bettergram_badge_bad_uid(tr::now));
					return;
				}
				if (!BetterGramBadges::HasEmbeddedPublicKey()) {
					controller->showToast(
						tr::ayu_bettergram_badge_no_public_key(tr::now));
					return;
				}
				auto daysOk = false;
				auto days = daysField->getTextWithTags().text
					.trimmed().toLongLong(&daysOk);
				if (!daysOk || days < 0) {
					days = 365;
				}
				const auto exp = days == 0
					? int64_t(0)
					: QDateTime::currentSecsSinceEpoch() + days * 86400;

				auto levels = checkedLevels();
				if (levels.empty()) {
					levels.push_back(BetterGramBadges::Level::Supporter);
				}
				const auto keyText = privateKeyField->getTextWithTags()
					.text.toStdString();
				for (const auto level : levels) {
					auto error = BadgeManager::IssueError::None;
					if (!BadgeManager::getInstance().issueBadge(
							*uid,
							level,
							exp,
							keyText,
							error)) {
						controller->showToast(error
							== BadgeManager::IssueError::KeyMismatch
							? tr::ayu_bettergram_badge_bad_key_mismatch(
								tr::now)
							: error
								== BadgeManager::IssueError::NoEmbeddedPublicKey
							? tr::ayu_bettergram_badge_no_public_key(
								tr::now)
							: tr::ayu_bettergram_badge_bad_key(tr::now));
						return;
					}
				}
				publishRegistry(tr::ayu_bettergram_badge_issued(
					tr::now,
					lt_id,
					QString::number(*uid)));
			});

			AddButtonWithIcon(
				container,
				tr::ayu_bettergram_badge_revoke(),
				st::settingsButton)->setClickedCallback([=] {
				const auto uid = parseUid();
				if (!uid) {
					controller->showToast(
						tr::ayu_bettergram_badge_bad_uid(tr::now));
					return;
				}
				auto levels = checkedLevels();
				auto removed = false;
				if (levels.empty()) {
					removed = BadgeManager::getInstance().revokeBadge(*uid, std::nullopt);
				} else {
					for (const auto level : levels) {
						removed = BadgeManager::getInstance().revokeBadge(*uid, level)
							|| removed;
					}
				}
				if (!removed) {
					controller->showToast(
						tr::ayu_bettergram_badge_bad_uid(tr::now));
					return;
				}
				publishRegistry(tr::ayu_bettergram_badge_revoked(
					tr::now,
					lt_id,
					QString::number(*uid)));
			});
		}, [&](const SearchContext &sctx) {
			sctx.entries->push_back({
				.id = u"ayu/bettergramBadges"_q,
				.title = tr::ayu_bettergram_badges_header(tr::now),
				.section = sctx.sectionId,
			});
		});
	});
}

void BuildDonations(SectionBuilder &builder) {
	const auto controller = builder.controller();
	builder.add([=](const BuildContext &ctx) {
		v::match(ctx, [&](const WidgetContext &wctx) {
			const auto container = wctx.container;

			AddSubsectionTitle(container, tr::ayu_SupportHeader());
			AddBetterGramTonDonate(controller, container);
			AddDonate(
				AddButtonWithIcon(
					container,
					rpl::single(u"GitHub"_q),
					st::settingsButton),
				u"github"_q
			)->setClickedCallback([=] {
				QDesktopServices::openUrl(
					QUrl(u"https://github.com/MFC001-dev/BetterGram-Desktop"_q));
			});
			AddSkip(container);

			const auto ownId = QString::number(
				qint64(getBareID(controller->session().user())));
			AddDividerText(
				container,
				tr::ayu_bettergram_donate_comment_hint(
					lt_id,
					rpl::single(ownId)));
		}, [&](const SearchContext &sctx) {
			sctx.entries->push_back({
				.id = u"ayu/donate"_q,
				.title = tr::ayu_SupportHeader(tr::now),
				.section = sctx.sectionId,
			});
		});
	});
}

void BuildCrashReporting(SectionBuilder &builder, AyuSectionBuilder &ayu) {
#ifndef TDESKTOP_DISABLE_AUTOUPDATE
	ayu.addSettingToggle({
		.id = u"ayu/crashReporting"_q,
		.altIds = { u"ayu/crashlytics"_q },
		.title = tr::ayu_CrashReporting(),
		.getter = &AyuSettings::crashReporting,
		.setter = &AyuSettings::setCrashReporting,
		.icon = { &st::menuIconReport },
	});
	builder.addSkip();
	builder.addDividerText(tr::ayu_CrashReportingDescription());
	builder.addSkip();
#endif // !TDESKTOP_DISABLE_AUTOUPDATE
}

void BuildReduceNetworkActivity(
		SectionBuilder &builder,
		AyuSectionBuilder &ayu) {
	ayu.addSettingToggle({
		.id = u"ayu/reduceNetworkActivity"_q,
		.title = tr::ayu_ReduceNetworkActivity(),
		.getter = &AyuSettings::reduceNetworkActivity,
		.setter = &AyuSettings::setReduceNetworkActivity,
		.icon = { &st::menuIconNetwork },
	});
	builder.addSkip();
	builder.add([](const BuildContext &ctx) {
		v::match(ctx, [&](const WidgetContext &wctx) {
			AddDividerText(
				wctx.container,
				tr::ayu_ReduceNetworkActivityDescription(
					lt_updates,
					tr::ayu_ReduceNetworkActivityUpdates(tr::url(
						u"tg://settings/advanced?highlight=advanced/auto_update"_q)),
					lt_translator,
					tr::ayu_ReduceNetworkActivityTranslator(tr::url(
						u"tg://ayusettings?s=translationProvider"_q)),
					tr::marked));
		}, [](const SearchContext &) {
		});
	});
}

void BuildOtherThings(SectionBuilder &builder) {
	const auto controller = builder.controller();

	builder.addSkip();
	builder.addButton({
		.id = u"ayu/registerUrlScheme"_q,
		.title = tr::ayu_RegisterURLScheme(),
		.icon = { &st::menuIconLink },
		.onClick = [=] {
			Core::Application::RegisterUrlScheme();
			controller->showToast(tr::lng_box_done(tr::now));
		},
	});
	builder.addButton({
		.id = u"ayu/resetSettings"_q,
		.title = tr::ayu_ResetSettings(),
		.icon = { &st::menuIconRestore },
		.onClick = [=] {
			controller->show(Ui::MakeConfirmBox({
				.text = tr::ayu_ResetSettingsConfirmation(tr::rich),
				.confirmed = [=](Fn<void()> &&close) {
					AyuSettings::reset();
					controller->showToast(tr::lng_box_done(tr::now));
					close();
				},
				.confirmText = tr::lng_box_yes(),
			}));
		},
	});
	builder.addSkip();
}

const auto kMeta = BuildHelper({
	.id = AyuOther::Id(),
	.parentId = AyuMain::Id(),
	.title = &tr::ayu_CategoryOther,
	.icon = &st::menuIconFave,
}, [](SectionBuilder &builder) {
	auto ayu = AyuSectionBuilder(builder);

	builder.addSkip();
	BuildDonations(builder);
	builder.addSkip();
	BuildBetterGramBadgeIssuance(builder);
	builder.addSkip();
	builder.addSubsectionTitle(tr::ayu_CategoryOther());
	BuildCrashReporting(builder, ayu);
	BuildReduceNetworkActivity(builder, ayu);
	BuildOtherThings(builder);
});

} // namespace

rpl::producer<QString> AyuOther::title() {
	return tr::ayu_CategoryOther();
}

AyuOther::AyuOther(
		QWidget *parent,
		not_null<Window::SessionController*> controller)
: Section(parent, controller) {
	setupContent();
}

void AyuOther::setupContent() {
	const auto content = Ui::CreateChild<Ui::VerticalLayout>(this);
	build(content, kMeta.build);
	Ui::ResizeFitChild(this, content);
}

Type AyuOtherId() {
	return AyuOther::Id();
}

} // namespace Settings

/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "info/profile/info_profile_badge.h"
#include "ui/painter.h"
#include "ui/style/style_core_direction.h"

#include "data/stickers/data_custom_emoji.h"
#include "data/data_changes.h"
#include "data/data_emoji_statuses.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "info/profile/info_profile_emoji_status_panel.h"
#include "info/profile/info_profile_values.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "ui/text/text_custom_emoji.h"
#include "ui/widgets/buttons.h"
#include "ui/power_saving.h"

#include "styles/style_info.h"

// AyuGram includes
#include "styles/style_ayu_icons.h"
#include "ayu/features/badges/badge_manager.h"

#include <QtGui/QPainter>

namespace Info::Profile {
namespace {

[[nodiscard]] bool HasPremiumClick(const Badge::Content &content) {
	const auto flags = base::flags<BadgeType>(content.badge);
	return (flags & BadgeType::Premium)
		|| ((flags & BadgeType::Verified)
			&& (content.emojiStatusId || content.verifiedByBetterGram))
		|| (flags & BadgeType::Extera)
		|| (flags & BadgeType::ExteraSupporter)
		|| (flags & BadgeType::ExteraCustom);
}

} // namespace

Badge::Badge(
	not_null<QWidget*> parent,
	const style::InfoPeerBadge &st,
	not_null<Main::Session*> session,
	rpl::producer<Content> content,
	EmojiStatusPanel *emojiStatusPanel,
	Fn<bool()> animationPaused,
	int customStatusLoopsLimit,
	base::flags<BadgeType> allowed)
: _parent(parent)
, _st(st)
, _session(session)
, _emojiStatusPanel(emojiStatusPanel)
, _customStatusLoopsLimit(customStatusLoopsLimit)
, _allowed(allowed)
, _animationPaused(std::move(animationPaused)) {
	std::move(
		content
	) | rpl::on_next([=](Content content) {
		setContent(content);
	}, _lifetime);
}

Badge::~Badge() = default;

Ui::RpWidget *Badge::widget() const {
	return _view.data();
}

void Badge::setContent(Content content) {
	// Keep only the allowed bits; drop the Premium bit alone when
	// premium badges are hidden. Combined contents (official +
	// exteraGram + BetterGram flags) lose single bits instead of
	// the whole content.
	auto filtered = base::flags<BadgeType>(content.badge) & _allowed;
	if (!_session->premiumBadgesShown()) {
		filtered = base::flags<BadgeType>(static_cast<BadgeType>(
			filtered.value()
				& ~base::flags<BadgeType>(BadgeType::Premium).value()));
	}
	content.badge = static_cast<BadgeType>(filtered.value());
	if (_content == content) {
		return;
	}
	_content = content;
	_emojiStatus = nullptr;
	_betterGramButton.destroy();
	_betterGramClickArea = {};
	_view.destroy();
	if (_content.badge == BadgeType::None) {
		_updated.fire({});
		return;
	}
	_view.create(_parent);
	const auto badgeFlags = base::flags<BadgeType>(_content.badge);
	const auto hasBadge = [&](BadgeType type) {
		return (badgeFlags & type).value() != 0;
	};
	const auto betterGramIcon = hasBadge(BadgeType::BetterGramAdmin)
		? &st::infoBetterGramAdminBadge
		: hasBadge(BadgeType::BetterGramSupporter)
		? &st::infoBetterGramSupporterBadge
		: nullptr;
	_view->setAccessibleName([&] {
		if (hasBadge(BadgeType::BetterGramAdmin)) {
			return tr::ayu_bettergram_admin_title(tr::now);
		}
		if (hasBadge(BadgeType::BetterGramSupporter)) {
			return tr::ayu_bettergram_supporter_title(tr::now);
		}
		if (hasBadge(BadgeType::Verified)) {
			return _content.verifiedByBetterGram
				? tr::ayu_bettergram_verification_notice(tr::now)
				: tr::lng_sr_verified_badge(tr::now);
		}
		if (hasBadge(BadgeType::BotVerified)) {
			return tr::lng_sr_bot_verified_badge(tr::now);
		}
		if (hasBadge(BadgeType::Premium)) {
			if (_content.emojiStatusId) {
				return tr::lng_profile_bot_emoji_status_access(tr::now);
			}
			return tr::lng_premium_summary_title(tr::now);
		}
		if (hasBadge(BadgeType::Scam)) {
			return tr::lng_scam_badge(tr::now);
		}
		if (hasBadge(BadgeType::Fake)) {
			return tr::lng_fake_badge(tr::now);
		}
		if (hasBadge(BadgeType::Direct)) {
			return tr::lng_direct_badge(tr::now);
		}
		return tr::lng_premium_summary_title(tr::now);
	}());
	_view->show();
	if (hasBadge(BadgeType::ExteraCustom)
		|| hasBadge(BadgeType::Verified)
		|| hasBadge(BadgeType::BotVerified)
		|| hasBadge(BadgeType::Premium)) {
		const auto id = _content.emojiStatusId;
		const auto emoji = id
			? (Data::FrameSizeFromTag(sizeTag())
				/ style::DevicePixelRatio())
			: 0;
		const auto &style = st();
		const auto icon = hasBadge(BadgeType::Verified)
			? &style.verified
			: id
			? nullptr
			: &style.premium;
		const auto iconForeground = hasBadge(BadgeType::Verified)
			? &style.verifiedCheck
			: nullptr;
		if (id) {
			_emojiStatus = _session->data().customEmojiManager().create(
				Data::EmojiStatusCustomId(id),
				[raw = _view.data()] { raw->update(); },
				sizeTag());
			if (hasBadge(BadgeType::BotVerified)) {
				_emojiStatus = MakeWrappedEmoji<Ui::Text::FirstFrameEmoji>(
					std::move(_emojiStatus));
			} else if (_customStatusLoopsLimit > 0) {
				_emojiStatus = MakeWrappedEmoji<Ui::Text::LimitedLoopsEmoji>(
					std::move(_emojiStatus),
					_customStatusLoopsLimit);
			}
		}
		const auto leadingWidth = emoji + (icon ? icon->width() : 0);
		const auto betterGramLeft = leadingWidth
			+ ((leadingWidth && betterGramIcon)
				? st::infoVerifiedCheckPosition.x()
				: 0);
		const auto width = betterGramLeft
			+ (betterGramIcon ? betterGramIcon->width() : 0);
		const auto height = std::max({
			emoji,
			icon ? icon->height() : 0,
			betterGramIcon ? betterGramIcon->height() : 0 });
		_view->resize(width, height);
		if (betterGramIcon) {
			_betterGramClickArea = QRect(betterGramLeft, 0,
				betterGramIcon->width(), height);
		}
		_view->paintRequest(
		) | rpl::on_next([=, check = _view.data()]{
			if (_emojiStatus) {
				auto args = Ui::Text::CustomEmoji::Context{
					.textColor = style.premiumFg->c,
					.now = crl::now(),
					.paused = ((_animationPaused && _animationPaused())
						|| On(PowerSaving::kEmojiStatus)),
				};
				if (!_emojiStatusPanel
					|| !_emojiStatusPanel->paintBadgeFrame(check)) {
					auto p = QPainter(check);
					_emojiStatus->paint(p, args);
				}
			}
			if (icon) {
				auto p = QPainter(check);
				if (_overrideSt && !iconForeground) {
					icon->paint(
						p,
						emoji,
						0,
						check->width(),
						_overrideSt->premiumFg->c);
				} else {
					icon->paint(p, emoji, 0, check->width());
				}
				if (iconForeground) {
					if (_overrideSt) {
						iconForeground->paint(
							p,
							emoji,
							0,
							check->width(),
							_overrideSt->premiumFg->c);
					} else {
						iconForeground->paint(p, emoji, 0, check->width());
					}
				}
			}
			if (betterGramIcon) {
				auto p = QPainter(check);
				const auto x = betterGramLeft;
				if (_overrideSt) {
					betterGramIcon->paint(
						p,
						x,
						0,
						check->width(),
						_overrideSt->premiumFg->c);
				} else {
					betterGramIcon->paint(p, x, 0, check->width());
				}
			}
		}, _view->lifetime());
	} else if (hasBadge(BadgeType::Scam)
		|| hasBadge(BadgeType::Fake)
		|| hasBadge(BadgeType::Direct)) {
		const auto type = hasBadge(BadgeType::Direct)
			? Ui::TextBadgeType::Direct
			: hasBadge(BadgeType::Fake)
			? Ui::TextBadgeType::Fake
			: Ui::TextBadgeType::Scam;
		const auto size = Ui::TextBadgeSize(type);
		const auto skip = st::infoVerifiedCheckPosition.x();
		const auto iconWidth = betterGramIcon ? betterGramIcon->width() : 0;
		const auto iconHeight = betterGramIcon ? betterGramIcon->height() : 0;
		_view->resize(
			size.width() + 2 * skip + iconWidth,
			std::max(size.height() + 2 * skip, iconHeight));
		if (betterGramIcon) {
			_betterGramClickArea = QRect(size.width() + 2 * skip, 0,
				iconWidth, _view->height());
		}
		_view->paintRequest(
		) | rpl::on_next([=, badge = _view.data()]{
			auto p = QPainter(badge);
			Ui::DrawTextBadge(
				type,
				p,
				badge->rect().marginsRemoved({ skip, skip, skip, skip }),
				badge->width(),
				_overrideSt
					? _overrideSt->premiumFg
					: (type == Ui::TextBadgeType::Direct
						? st::windowSubTextFg
						: st::attentionButtonFg));
			if (betterGramIcon) {
				const auto x = size.width() + 2 * skip;
				const auto y = (badge->height() - iconHeight) / 2;
				if (_overrideSt) {
					betterGramIcon->paint(
						p,
						x,
						y,
						badge->width(),
						_overrideSt->premiumFg->c);
				} else {
					betterGramIcon->paint(p, x, y, badge->width());
				}
			}
			}, _view->lifetime());
	} else if (hasBadge(BadgeType::Extera)
		|| hasBadge(BadgeType::ExteraSupporter)
		|| hasBadge(BadgeType::BetterGramSupporter)
		|| hasBadge(BadgeType::BetterGramAdmin)) {
		const auto exteraIcon = hasBadge(BadgeType::Extera)
			? &st::infoExteraOfficialBadge
			: hasBadge(BadgeType::ExteraSupporter)
			? &st::infoExteraSupporterBadge
			: nullptr;
		const auto skip = st::infoVerifiedCheckPosition.x();
		const auto gap = (exteraIcon && betterGramIcon) ? skip : 0;
		auto width = skip + gap;
		auto height = 0;
		if (exteraIcon) {
			width += exteraIcon->width();
			height = std::max(height, exteraIcon->height());
		}
		if (betterGramIcon) {
			width += betterGramIcon->width();
			height = std::max(height, betterGramIcon->height());
		}
		_view->resize(width, height);
		if (betterGramIcon) {
			_betterGramClickArea = QRect(width - betterGramIcon->width(), 0,
				betterGramIcon->width(), height);
		}
		_view->paintRequest(
		) | rpl::on_next([=, check = _view.data()] {
			auto p = QPainter(check);
			auto x = skip;
			if (exteraIcon) {
				if (_overrideSt) {
					exteraIcon->paint(
						p,
						x,
						0,
						check->width(),
						_overrideSt->premiumFg->c);
				} else {
					exteraIcon->paint(p, x, 0, check->width());
				}
				x += exteraIcon->width() + gap;
			}
			if (betterGramIcon) {
				if (_overrideSt) {
					betterGramIcon->paint(
						p,
						x,
						0,
						check->width(),
						_overrideSt->premiumFg->c);
				} else {
					betterGramIcon->paint(p, x, 0, check->width());
				}
			}
		}, _view->lifetime());
	}

	updateClickTargets();
	_updated.fire({});
}

void Badge::setPremiumClickCallback(Fn<void()> callback) {
	_premiumClickCallback = std::move(callback);
	updateClickTargets();
}

void Badge::setBetterGramClickCallback(Fn<void()> callback) {
	_betterGramClickCallback = std::move(callback);
	updateClickTargets();
}

void Badge::updateClickTargets() {
	if (!_view) {
		return;
	}
	const auto primary = HasPremiumClick(_content) && _premiumClickCallback;
	const auto betterGram = !_betterGramClickArea.isEmpty()
		&& _betterGramClickCallback;
	_view->setAttribute(Qt::WA_TransparentForMouseEvents, !primary && !betterGram);
	_view->setClickedCallback(primary ? _premiumClickCallback : Fn<void()>());
	if (!betterGram) {
		_betterGramButton.destroy();
		return;
	}
	if (!_betterGramButton) {
		_betterGramButton.create(_view.data());
	}
	const auto flags = base::flags<BadgeType>(_content.badge);
	_betterGramButton->setAccessibleName((flags & BadgeType::BetterGramAdmin)
		? tr::ayu_bettergram_admin_title(tr::now)
		: tr::ayu_bettergram_supporter_title(tr::now));
	_betterGramButton->setGeometry(
		style::rtlrect(_betterGramClickArea, _view->width()));
	_betterGramButton->setClickedCallback(_betterGramClickCallback);
	_betterGramButton->show();
}

void Badge::setOverrideStyle(const style::InfoPeerBadge *st) {
	const auto was = _content;
	_overrideSt = st;
	_content = {};
	setContent(was);
}

rpl::producer<> Badge::updated() const {
	return _updated.events();
}

void Badge::move(int left, int top, int bottom) {
	if (!_view) {
		return;
	}
	const auto &style = st();
	const auto badgeFlags = base::flags<BadgeType>(_content.badge);
	const auto star = !_emojiStatus
		&& ((badgeFlags & BadgeType::Premium)
			|| (badgeFlags & BadgeType::Verified));
	const auto fake = !_emojiStatus && !star;
	const auto skip = fake ? 0 : style.position.x();
	const auto badgeLeft = left + skip;
	const auto badgeTop = top
		+ (star
			? style.position.y()
			: (bottom - top - _view->height()) / 2);
	_view->moveToLeft(badgeLeft, badgeTop);
}

const style::InfoPeerBadge &Badge::st() const {
	return _overrideSt ? *_overrideSt : _st;
}

Data::CustomEmojiSizeTag Badge::sizeTag() const {
	using SizeTag = Data::CustomEmojiSizeTag;
	const auto &style = st();
	return (style.sizeTag == 2)
		? SizeTag::Isolated
		: (style.sizeTag == 1)
		? SizeTag::Large
		: SizeTag::Normal;
}

rpl::producer<Badge::Content> BadgeContentForPeer(not_null<PeerData*> peer) {
	const auto statusOnlyForPremium = peer->isUser();
	return rpl::combine(
		BadgeValue(peer),
		ShownEmojiStatusIdValue(peer)
	) | rpl::map([=](BadgeType badge, EmojiStatusId emojiStatusId) {
		if (emojiStatusId.collectible && (badge == BadgeType::Verified)) {
			return Badge::Content{ BadgeType::Premium, emojiStatusId };
		}
		if (badge == BadgeType::Verified) {
			badge = BadgeType::None;
		}
		if (statusOnlyForPremium && badge != BadgeType::Premium) {
			emojiStatusId = EmojiStatusId();
		} else if (emojiStatusId && badge == BadgeType::None) {
			badge = BadgeType::Premium;
		}
		return Badge::Content{ badge, emojiStatusId };
	});
}

rpl::producer<Badge::Content> VerifiedContentForPeer(
		not_null<PeerData*> peer) {
	return BadgeValue(peer) | rpl::map([=](BadgeType badge) {
		const auto betterGramVerified = BadgeManager::getInstance().hasLevel(
			ID(peer->id.value & PeerId::kChatTypeMask),
			BetterGramBadges::Level::Verified);
		if (badge == BadgeType::Verified
			|| (betterGramVerified
				&& (badge == BadgeType::None
					|| badge == BadgeType::Premium))) {
			badge = BadgeType::Verified;
		} else {
			badge = BadgeType::None;
		}
		return Badge::Content{
			.badge = badge,
			.verifiedByBetterGram = (badge == BadgeType::Verified)
				&& betterGramVerified
				&& !peer->isVerified(),
		};
	});
}

rpl::producer<Badge::Content> BotVerifyBadgeForPeer(
		not_null<PeerData*> peer) {
	return peer->session().changes().peerFlagsValue(
		peer,
		Data::PeerUpdate::Flag::VerifyInfo
	) | rpl::map([=] {
		const auto info = peer->botVerifyDetails();
		return Badge::Content{
			.badge = info ? BadgeType::BotVerified : BadgeType::None,
			.emojiStatusId = { info ? info->iconId : DocumentId() },
		};
	});
}

} // namespace Info::Profile

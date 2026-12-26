// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#pragma once

namespace Ui {

class GenericBox;

// BetterGram donate QR box: like AyuGram's FillDonateQrBox, but the
// QR payload is a ton://transfer link that already carries the
// viewer's own Telegram id as the transfer comment (?text=<id>), so
// the wallet pre-fills it and the admin can issue the badge by that
// id. The plain address and the id are also shown separately.
void FillBetterGramDonateQrBox(
	not_null<Ui::GenericBox*> box,
	const QString &address,
	const QString &commentId,
	const QString &iconResourcePath);

} // namespace Ui

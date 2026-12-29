// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#include "ayu/ui/ayu_logo.h"

#include "ayu/ayu_settings.h"
#include "ui/rect.h"

#include "styles/style_ayu_styles.h"

#include <QtCore/QFile>
#include <QtCore/QSaveFile>
#include <QtGui/QPainter>

namespace AyuAssets {
namespace {

constexpr auto kLogoSize = 256;
constexpr auto kLogoPadding = 12;

QString LastLoadedName;
QImage LastLoaded;
QImage LastLoadedPad;

[[nodiscard]] QImage CreateImage(
		const QString &name,
		const QSize resultImageSize,
		const int padding = 0) {
	const auto iconSize = resultImageSize.shrunkBy(
		QMargins(padding, padding, padding, padding));
	const auto iconRect = QRect(
		padding,
		padding,
		iconSize.width(),
		iconSize.height());

	const auto source = QImage(u":/gui/art/ayu/%1/app.png"_q.arg(name));
	if (source.isNull()) {
		return {};
	}
	auto image = QImage(
		resultImageSize * style::DevicePixelRatio(),
		QImage::Format_ARGB32_Premultiplied);
	image.setDevicePixelRatio(style::DevicePixelRatio());
	image.fill(Qt::transparent);
	{
		auto painter = QPainter(&image);
		painter.setRenderHint(QPainter::SmoothPixmapTransform);
		painter.drawImage(iconRect, source);
	}
	return image;
}

void LoadIcons() {
	const auto &settings = AyuSettings::getInstance();
	if (LastLoadedName != settings.appIcon()) {
		LastLoadedName = settings.appIcon();
		LastLoaded = CreateImage(settings.appIcon(), Size(kLogoSize));
		LastLoadedPad = CreateImage(
			settings.appIcon(),
			Size(kLogoSize),
			kLogoPadding);
	}
}

} // namespace

QString appIcoPath() {
	const auto &settings = AyuSettings::getInstance();
	// Use a new path so Explorer refreshes previously cached shortcut icons.
	return cWorkingDir()
		+ u"tdata/BetterGram-"_q
		+ settings.appIcon()
		+ u"-v2.ico"_q;
}

void loadAppIco() {
	const auto &settings = AyuSettings::getInstance();
	auto source = QFile(u":/gui/art/ayu/%1/app_icon.ico"_q.arg(settings.appIcon()));
	if (!source.open(QIODevice::ReadOnly)) {
		return;
	}
	const auto bytes = source.readAll();
	const auto path = appIcoPath();
	{
		auto current = QFile(path);
		if (current.open(QIODevice::ReadOnly) && current.readAll() == bytes) {
			return;
		}
	}
	auto target = QSaveFile(path);
	if (!bytes.isEmpty()
		&& target.open(QIODevice::WriteOnly)
		&& target.write(bytes) == bytes.size()) {
		target.commit();
	}
}

QImage loadPreview(const QString &name) {
	return CreateImage(
		name,
		Size(st::iconPickerIconSize),
		st::iconPickerImagePadding);
}

QString currentAppLogoName() {
	return LastLoadedName;
}

QImage currentAppLogo() {
	LoadIcons();
	return LastLoaded;
}

QImage currentAppLogoPad() {
	LoadIcons();
	return LastLoadedPad;
}

} // namespace AyuAssets

#pragma once

namespace Ui {
class GenericBox;
} // namespace Ui

namespace Intro::details {

void FillTelethonLoginBox(
	not_null<Ui::GenericBox*> box,
	Fn<QByteArray()> currentLoginLink);

} // namespace Intro::details

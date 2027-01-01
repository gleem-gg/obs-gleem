/*
 * obs-gleem
 * Copyright (C) 2027 Anikeen UG (haftungsbeschränkt) & Co. KG
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program. If not, see <https://www.gnu.org/licenses/>.
 */

#pragma once

#include <QEvent>
#include <QWidget>

/**
 * Number fields and lists take the mouse wheel for themselves, so scrolling
 * past one changes it. With this the wheel goes on to what scrolls around it.
 */
class WheelGuard : public QObject {
public:
	static void install(QWidget *field) { field->installEventFilter(new WheelGuard(field)); }

private:
	using QObject::QObject;

	bool eventFilter(QObject *, QEvent *event) override
	{
		if (event->type() != QEvent::Wheel)
			return false;
		event->ignore();
		return true;
	}
};

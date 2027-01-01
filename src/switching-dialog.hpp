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

#include "scene-switcher.hpp"

#include <QDialog>

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QSpinBox;

// The settings of the automatic scene switching. Nothing is saved before OK.
class SwitchingDialog : public QDialog {
	Q_OBJECT

public:
	explicit SwitchingDialog(QWidget *parent = nullptr);

	static void run();

private:
	void validate();
	void save();

	SwitchSettings before_;
	QCheckBox *enabled_;
	QComboBox *device_;
	QComboBox *online_;
	QComboBox *offline_;
	QSpinBox *max_rtt_;
	QSpinBox *threshold_;
	QCheckBox *start_paused_;
	QLabel *problem_;
	QPushButton *ok_;
};

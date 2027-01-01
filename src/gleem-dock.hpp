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

#include <QPointer>
#include <QWidget>

#include <map>
#include <string>

struct IrlDevice;
class QLabel;
class QPushButton;
class QTimer;
class QVBoxLayout;

// One IRL Sidekick in the dock.
class SidekickPanel : public QWidget {
	Q_OBJECT

public:
	explicit SidekickPanel(QWidget *parent = nullptr);

	// `current`: the values come from the latest answer, not an older one.
	void show_device(const IrlDevice &device, bool current);

private:
	QLabel *name_;
	QLabel *health_;
	QLabel *numbers_;
	QLabel *links_;
};

// The account, scene switching, and how every IRL Sidekick is doing.
class GleemDock : public QWidget {
	Q_OBJECT

public:
	explicit GleemDock(QWidget *parent = nullptr);
	~GleemDock() override;

protected:
	void showEvent(QShowEvent *event) override;
	void hideEvent(QHideEvent *event) override;

private:
	void refresh();
	void refresh_account();
	void refresh_switching();
	void refresh_devices();
	void watch(bool on);

	QLabel *account_;
	QPushButton *account_button_;

	QLabel *switching_;
	QLabel *switching_note_;
	QPushButton *pause_;
	QPushButton *online_;
	QPushButton *offline_;
	QPushButton *settings_;

	QLabel *message_;
	QVBoxLayout *list_;
	std::map<std::string, SidekickPanel *> panels_;

	QTimer *timer_;
	bool watching_ = false;
};

// Adds the dock to OBS, which owns it from then on.
void register_gleem_dock();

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

#include "irl-device.hpp"
#include "river-view.hpp"
#include "sidekick-controls.hpp"

#include <QWidget>

#include <chrono>
#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <vector>

class DeviceButton;
class IconButton;
class QBoxLayout;
class QDoubleSpinBox;
class QGridLayout;
class QLabel;
class QPushButton;
class QScrollArea;
class QTimer;
class SceneTile;
class StatusLine;
struct DevicePoll;
struct SwitchStatus;

// Signs in from within the dock: the same device flow as the dialog's.
class SignInPage : public QWidget {
	Q_OBJECT

public:
	explicit SignInPage(QWidget *parent = nullptr);
	void refresh();
	// Must not dictate the dock's width.
	QSize minimumSizeHint() const override { return QSize(1, QWidget::minimumSizeHint().height()); }

protected:
	void paintEvent(QPaintEvent *event) override;
	void resizeEvent(QResizeEvent *event) override;

private:
	double spark_size() const;
	void arrange_buttons();
	void start();

	QLabel *title_;
	QLabel *message_;
	QLabel *code_;
	QPushButton *primary_;
	QPushButton *copy_;
	QPushButton *cancel_;
	QBoxLayout *buttons_;
	// Started here, so the browser is opened from here, once.
	bool open_browser_ = false;
};

/**
 * One IRL Sidekick at a time, from its links to the scene it is shown in. Lies
 * flat under the preview with everything side by side, and stacks up in a side
 * column.
 */
class GleemDock : public QWidget {
	Q_OBJECT

public:
	explicit GleemDock(QWidget *parent = nullptr);
	~GleemDock() override;

protected:
	void showEvent(QShowEvent *event) override;
	void hideEvent(QHideEvent *event) override;
	void resizeEvent(QResizeEvent *event) override;

private:
	QWidget *create_head();
	QWidget *create_switching();
	void arrange();
	void arrange_devices();

	void refresh();
	void refresh_devices(const SwitchStatus &switching);
	void refresh_head(const IrlDevice *device, bool current, const SwitchStatus &switching);
	void refresh_river(const IrlDevice *device, bool current, const SwitchStatus &switching);
	void refresh_switching(const SwitchStatus &switching);
	void remember(const DevicePoll &poll);

	// What the line above the river is for.
	enum class Head { Status, Bitrate, Stop, Restart };
	void show_head(Head head);
	void toggle_controls();
	void open_account_menu();

	enum class Watch { None, Normal, Closely };
	void watch(Watch watch);

	SignInPage *sign_in_;
	QScrollArea *scroll_;
	QWidget *body_;
	QGridLayout *grid_;
	// Unset until the first layout.
	int wide_ = -1;

	QWidget *rail_;
	QBoxLayout *rail_layout_;
	QScrollArea *devices_scroll_;
	QWidget *devices_;
	QGridLayout *devices_grid_;
	std::map<std::string, DeviceButton *> buttons_;
	std::vector<std::string> order_;
	int columns_ = 0;
	StatusLine *account_;
	IconButton *scenes_;
	IconButton *account_button_;

	QWidget *head_;
	Head head_mode_ = Head::Status;
	QWidget *status_row_;
	QLabel *rate_;
	QLabel *rate_unit_;
	StatusLine *status_;
	StatusLine *detail_;
	QPushButton *turn_on_;
	QPushButton *start_;
	QPushButton *bitrate_;
	IconButton *restart_;
	IconButton *stop_;
	QWidget *bitrate_row_;
	QBoxLayout *bitrate_layout_;
	QLabel *lowest_;
	QLabel *highest_;
	QDoubleSpinBox *min_;
	QDoubleSpinBox *max_;
	QLabel *unit_;
	QPushButton *apply_;
	QWidget *question_row_;
	StatusLine *question_;
	StatusLine *consequence_;
	QPushButton *yes_;

	RiverView *river_;

	QWidget *switching_head_;
	StatusLine *switching_;
	IconButton *pause_;
	QWidget *tiles_;
	QBoxLayout *tiles_layout_;
	SceneTile *online_;
	SceneTile *offline_;
	IconButton *tiles_pause_;
	QWidget *setup_;
	QLabel *setup_text_;
	QBoxLayout *setup_layout_;

	// The one shown; `picked_` once someone chose it.
	IrlDevice device_;
	bool picked_ = false;

	struct Past {
		std::chrono::steady_clock::time_point at;
		double bps;
	};
	std::map<std::string, std::deque<Past>> history_;
	std::chrono::steady_clock::time_point remembered_{};
	uint64_t remembered_sign_in_ = 0;

	QTimer *timer_;
	Watch watching_ = Watch::None;
};

// Adds the dock to OBS, which owns it from then on.
void register_gleem_dock();

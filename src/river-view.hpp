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

#include <QColor>
#include <QElapsedTimer>
#include <QPointer>
#include <QTimer>
#include <QWidget>

#include <vector>

// Readable on OBS's dark and light themes.
namespace dock_colors {
inline const QColor green(0x2f, 0xa8, 0x4f);
inline const QColor orange(0xd9, 0x83, 0x24);
inline const QColor red(0xe5, 0x48, 0x4d);
inline const QColor gray(0x8b, 0x94, 0x9e);
inline const QColor violet(0x7c, 0x3a, 0xed);
// White text stays readable on it.
inline const QColor violet_deep(0x6d, 0x28, 0xd9);
} // namespace dock_colors

// The bitrate a stream had, `age_s` seconds ago.
struct BitrateSample {
	double age_s = 0;
	double bps = 0;
};

// What the river shows of one IRL Sidekick.
struct RiverState {
	// Empty: nothing streams, and the riverbed stays dry.
	std::vector<IrlLink> links;
	bool streaming = false;
	double bitrate_bps = 0;
	// Newest first, without a gap in between.
	std::vector<BitrateSample> history;
	// The bitrate window, zero when there is none.
	double min_bps = 0;
	double max_bps = 0;
	// False: the values are from before a request failed.
	bool current = true;
	// Where the stream is shown; null when no scene belongs to it.
	QWidget *outlet = nullptr;
	// That scene is the one on air.
	bool on_air = false;
};

/**
 * The stream's way from the IRL Sidekick to the scene. Every link flows in from
 * the left, as thick as its bitrate; together they fill a river that shows the
 * last two minutes and ends at the scene it is shown in. A link that is down is
 * crossed out, and the river runs dry behind it.
 */
class RiverView : public QWidget {
	Q_OBJECT

public:
	explicit RiverView(QWidget *parent = nullptr);

	void show_state(const RiverState &state);
	QSize sizeHint() const override;
	QSize minimumSizeHint() const override;

protected:
	void paintEvent(QPaintEvent *event) override;
	void showEvent(QShowEvent *event) override;
	void hideEvent(QHideEvent *event) override;

private:
	void update_animation();

	RiverState state_;
	QPointer<QWidget> outlet_;
	QTimer *animation_;
	QElapsedTimer clock_;
};

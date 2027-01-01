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

#include <QAbstractButton>
#include <QColor>
#include <QFont>
#include <QString>

#include <chrono>

class QTimer;

// One line of text that keeps its place whatever it says. What does not fit, or
// takes more words to explain, is in its tooltip, also with a click.
class StatusLine : public QWidget {
	Q_OBJECT

public:
	explicit StatusLine(bool bold, QWidget *parent = nullptr);
	// Without a color it is muted, or plain when bold. `warning` puts a sign
	// in front, which says that there is more to read.
	void show_text(const QString &text, const QColor &color = QColor(), const QString &explanation = QString(),
		       bool warning = false);
	QSize sizeHint() const override;
	QSize minimumSizeHint() const override { return QSize(1, sizeHint().height()); }

protected:
	bool event(QEvent *event) override;
	void mousePressEvent(QMouseEvent *event) override;
	void paintEvent(QPaintEvent *event) override;

private:
	QFont line_font() const;
	int text_left() const;
	QString explanation() const;

	bool bold_;
	QString text_;
	QColor color_;
	QString explanation_;
	bool warning_ = false;
};

// The dock's own buttons. They take their greys from the OBS theme.
class DockButton : public QAbstractButton {
	Q_OBJECT

public:
	explicit DockButton(QWidget *parent = nullptr);

protected:
	void enterEvent(QEnterEvent *event) override;
	void leaveEvent(QEvent *event) override;
	void paint_ground(QPainter &painter, const QColor &ground);
	QColor ink(double strength = 1) const;
};

class IconButton : public DockButton {
	Q_OBJECT

public:
	enum class Icon { Scenes, Account, Settings, Pause, Resume, Restart, Stop, Warning };

	explicit IconButton(Icon icon, QWidget *parent = nullptr);
	void set_icon(Icon icon);
	// Shown below the icon.
	void set_caption(const QString &caption, const QColor &color = QColor());
	// Draws it in this color, with a dot; an invalid one ends that.
	void set_marked(const QColor &color);
	// What it does, as a tooltip and for screen readers.
	void set_meaning(const QString &meaning);
	// Looks like a button before it is touched.
	void set_raised(bool raised) { raised_ = raised; }
	QSize sizeHint() const override;

protected:
	void paintEvent(QPaintEvent *event) override;

private:
	Icon icon_;
	QString caption_;
	QColor color_;
	QColor mark_;
	bool raised_ = false;
};

// One IRL Sidekick in the list.
class DeviceButton : public DockButton {
	Q_OBJECT

public:
	explicit DeviceButton(QWidget *parent = nullptr);
	// `filled`: it streams. `value` is left out where the list is narrow.
	void show_device(const QString &name, const QString &status, const QString &value, const QColor &color,
			 bool filled, bool problem);
	void set_compact(bool compact);
	QSize sizeHint() const override;
	QSize minimumSizeHint() const override { return QSize(1, sizeHint().height()); }

protected:
	void paintEvent(QPaintEvent *event) override;

private:
	QString name_;
	QString value_;
	QColor color_;
	bool filled_ = false;
	bool problem_ = false;
	bool compact_ = false;
};

// A scene to switch to; filled while it is on air.
class SceneTile : public DockButton {
	Q_OBJECT

public:
	explicit SceneTile(QWidget *parent = nullptr);
	// `problem`: why it cannot be switched to.
	void show_scene(const QString &name, const QString &status, bool on_air, const QString &problem = QString());
	// Counts down to this scene by itself: `passed` of `total` seconds are
	// over. Zero in total: no countdown.
	void count_down(double passed, double total);
	QString shown_status() const;
	QSize sizeHint() const override;
	QSize minimumSizeHint() const override { return QSize(1, sizeHint().height()); }

protected:
	void paintEvent(QPaintEvent *event) override;
	void showEvent(QShowEvent *event) override;
	void hideEvent(QHideEvent *event) override;

private:
	double passed() const;

	QString name_;
	QString status_;
	bool on_air_ = false;
	bool problem_ = false;
	double total_s_ = 0;
	// When the countdown began.
	std::chrono::steady_clock::time_point since_;
	QTimer *animation_;
};

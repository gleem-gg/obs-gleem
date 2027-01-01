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

#include "dock-buttons.hpp"
#include "river-view.hpp"

#include <QEnterEvent>
#include <QHelpEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QToolTip>

#include <obs-module.h>

#include <QTimer>

#include <algorithm>
#include <cmath>

namespace {

// A ring with an exclamation mark, `size` wide.
void paint_warning(QPainter &p, const QRectF &area, const QColor &color)
{
	p.save();
	p.setRenderHint(QPainter::Antialiasing);
	p.setBrush(Qt::NoBrush);
	p.setPen(QPen(color, 1.5, Qt::SolidLine, Qt::RoundCap));
	p.drawEllipse(area.adjusted(1, 1, -1, -1));
	const double x = area.center().x();
	const double h = area.height();
	p.drawLine(QPointF(x, area.top() + h * 0.3), QPointF(x, area.top() + h * 0.53));
	p.drawPoint(QPointF(x, area.top() + h * 0.72));
	p.restore();
}

} // namespace

StatusLine::StatusLine(bool bold, QWidget *parent) : QWidget(parent), bold_(bold)
{
	setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

void StatusLine::show_text(const QString &text, const QColor &color, const QString &explanation, bool warning)
{
	if (text_ == text && color_ == color && explanation_ == explanation && warning_ == warning)
		return;
	text_ = text;
	color_ = color;
	explanation_ = explanation;
	warning_ = warning;
	setAccessibleName(text);
	setAccessibleDescription(explanation);
	update();
}

QFont StatusLine::line_font() const
{
	QFont line = font();
	line.setBold(bold_);
	return line;
}

QSize StatusLine::sizeHint() const
{
	return QSize(80, QFontMetrics(line_font()).height());
}

int StatusLine::text_left() const
{
	return warning_ ? QFontMetrics(line_font()).ascent() + 5 : 0;
}

QString StatusLine::explanation() const
{
	if (!explanation_.isEmpty())
		return explanation_;
	return QFontMetrics(line_font()).horizontalAdvance(text_) > width() - text_left() ? text_ : QString();
}

bool StatusLine::event(QEvent *event)
{
	if (event->type() != QEvent::ToolTip)
		return QWidget::event(event);
	// Names and errors come from elsewhere, so never as rich text.
	const QString more = explanation().toHtmlEscaped();
	if (more.isEmpty())
		QToolTip::hideText();
	else
		QToolTip::showText(static_cast<QHelpEvent *>(event)->globalPos(), "<p>" + more + "</p>", this);
	return true;
}

void StatusLine::mousePressEvent(QMouseEvent *event)
{
	const QString more = explanation().toHtmlEscaped();
	if (!more.isEmpty())
		QToolTip::showText(event->globalPosition().toPoint(), "<p>" + more + "</p>", this);
}

void StatusLine::paintEvent(QPaintEvent *)
{
	QPainter p(this);
	QColor color = color_;
	if (!color.isValid()) {
		color = palette().color(QPalette::WindowText);
		if (!bold_)
			color.setAlphaF(0.7f);
	}
	const QFont line = line_font();
	const QFontMetrics metrics(line);
	if (warning_) {
		const double size = metrics.ascent();
		paint_warning(p, QRectF(0, (height() - size) / 2, size, size), color);
	}
	p.setFont(line);
	p.setPen(color);
	const QRect area = rect().adjusted(text_left(), 0, 0, 0);
	p.drawText(area, Qt::AlignLeft | Qt::AlignVCenter, metrics.elidedText(text_, Qt::ElideRight, area.width()));
}

DockButton::DockButton(QWidget *parent) : QAbstractButton(parent)
{
	setFocusPolicy(Qt::TabFocus);
}

void DockButton::enterEvent(QEnterEvent *event)
{
	QAbstractButton::enterEvent(event);
	update();
}

void DockButton::leaveEvent(QEvent *event)
{
	QAbstractButton::leaveEvent(event);
	update();
}

QColor DockButton::ink(double strength) const
{
	QColor color = palette().color(QPalette::Active, QPalette::WindowText);
	color.setAlphaF(static_cast<float>(isEnabled() ? strength : strength * 0.4));
	return color;
}

void DockButton::paint_ground(QPainter &painter, const QColor &ground)
{
	painter.setRenderHint(QPainter::Antialiasing);
	painter.setPen(Qt::NoPen);
	const QRectF area = rect();
	painter.setBrush(ground);
	painter.drawRoundedRect(area, 4, 4);
	if (isEnabled() && (underMouse() || isDown())) {
		painter.setBrush(ink(isDown() ? 0.16 : 0.08));
		painter.drawRoundedRect(area, 4, 4);
	}
	if (hasFocus()) {
		painter.setBrush(Qt::NoBrush);
		painter.setPen(QPen(QColor(0xa7, 0x8b, 0xfa), 2));
		painter.drawRoundedRect(area.adjusted(1, 1, -1, -1), 4, 4);
	}
}

IconButton::IconButton(Icon icon, QWidget *parent) : DockButton(parent), icon_(icon)
{
	setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

void IconButton::set_icon(Icon icon)
{
	if (icon_ == icon)
		return;
	icon_ = icon;
	update();
}

void IconButton::set_caption(const QString &caption, const QColor &color)
{
	if (caption_ == caption && color_ == color)
		return;
	caption_ = caption;
	color_ = color;
	updateGeometry();
	update();
}

void IconButton::set_marked(const QColor &color)
{
	if (mark_ == color)
		return;
	mark_ = color;
	update();
}

void IconButton::set_meaning(const QString &meaning)
{
	setToolTip(meaning);
	setAccessibleName(meaning);
}

QSize IconButton::sizeHint() const
{
	if (caption_.isEmpty())
		return QSize(30, 30);
	return QSize(std::max(44, fontMetrics().horizontalAdvance(caption_) + 12), 30 + fontMetrics().height());
}

void IconButton::paintEvent(QPaintEvent *)
{
	QPainter p(this);
	paint_ground(p, raised_ ? ink(0.1) : QColor(Qt::transparent));

	const QColor color = mark_.isValid() ? mark_ : color_.isValid() ? color_ : ink(0.8);
	const int text_h = caption_.isEmpty() ? 0 : fontMetrics().height() + 3;
	p.save();
	p.translate((width() - 16) / 2.0, (height() - 16 - text_h) / 2.0);
	p.setBrush(Qt::NoBrush);
	p.setPen(QPen(color, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
	switch (icon_) {
	case Icon::Scenes:
		p.drawPolygon(QPolygonF({{8, 2}, {14, 5.2}, {8, 8.4}, {2, 5.2}}));
		p.drawPolyline(QPolygonF({{2, 8.4}, {8, 11.6}, {14, 8.4}}));
		p.drawPolyline(QPolygonF({{2, 11.2}, {8, 14.4}, {14, 11.2}}));
		break;
	case Icon::Account: {
		p.drawEllipse(QPointF(8, 5.2), 2.9, 2.9);
		QPainterPath shoulders(QPointF(2.5, 14));
		shoulders.cubicTo(3.1, 11, 5.3, 9.7, 8, 9.7);
		shoulders.cubicTo(10.7, 9.7, 12.9, 11, 13.5, 14);
		p.drawPath(shoulders);
		break;
	}
	case Icon::Settings:
		p.drawLine(QPointF(2, 5), QPointF(7, 5));
		p.drawLine(QPointF(11, 5), QPointF(14, 5));
		p.drawLine(QPointF(2, 11), QPointF(5, 11));
		p.drawLine(QPointF(9, 11), QPointF(14, 11));
		p.drawEllipse(QPointF(9, 5), 1.9, 1.9);
		p.drawEllipse(QPointF(7, 11), 1.9, 1.9);
		break;
	case Icon::Pause:
		p.fillRect(QRectF(4, 3, 3, 10), color);
		p.fillRect(QRectF(9, 3, 3, 10), color);
		break;
	case Icon::Resume:
		p.setPen(Qt::NoPen);
		p.setBrush(color);
		p.drawPolygon(QPolygonF({{4, 2.5}, {13, 8}, {4, 13.5}}));
		break;
	case Icon::Restart:
		p.drawArc(QRectF(3, 3, 10, 10), 45 * 16, 315 * 16);
		p.drawPolyline(QPolygonF({{12.6, 1.6}, {12.6, 4.6}, {9.6, 4.6}}));
		break;
	case Icon::Warning:
		paint_warning(p, QRectF(1, 1, 14, 14), color);
		break;
	case Icon::Stop:
		p.setPen(Qt::NoPen);
		p.setBrush(color);
		p.drawRoundedRect(QRectF(3, 3, 10, 10), 1.5, 1.5);
		break;
	}
	p.restore();
	if (mark_.isValid()) {
		p.setPen(Qt::NoPen);
		p.setBrush(mark_);
		p.drawEllipse(QPointF(width() - 6, 6), 3, 3);
	}
	if (!caption_.isEmpty()) {
		p.setPen(color);
		p.drawText(QRect(0, (height() + 16 - text_h) / 2 + 3, width(), fontMetrics().height()), Qt::AlignCenter,
			   caption_);
	}
}

DeviceButton::DeviceButton(QWidget *parent) : DockButton(parent)
{
	setCheckable(true);
	setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

void DeviceButton::show_device(const QString &name, const QString &status, const QString &value, const QColor &color,
			       bool filled, bool problem)
{
	const QString meaning = name + ": " + status;
	if (accessibleName() != meaning) {
		setAccessibleName(meaning);
		setToolTip(meaning);
	}
	name_ = name;
	value_ = value;
	color_ = color;
	filled_ = filled;
	problem_ = problem;
	update();
}

void DeviceButton::set_compact(bool compact)
{
	compact_ = compact;
	update();
}

QSize DeviceButton::sizeHint() const
{
	return QSize(96, std::max(compact_ ? 30 : 32, fontMetrics().height() + 12));
}

void DeviceButton::paintEvent(QPaintEvent *)
{
	QPainter p(this);
	paint_ground(p, isChecked() ? ink(0.12) : QColor(Qt::transparent));

	p.setPen(QPen(color_, 2));
	p.setBrush(filled_ ? QBrush(color_) : QBrush(Qt::NoBrush));
	p.drawEllipse(QPointF(13, height() / 2.0), 3, 3);

	QRect area = rect().adjusted(23, 0, -8, 0);
	if (!compact_ && !value_.isEmpty()) {
		const QString value = fontMetrics().elidedText(value_, Qt::ElideRight, area.width() / 2);
		p.setPen(problem_ ? color_ : ink(0.7));
		p.drawText(area, Qt::AlignRight | Qt::AlignVCenter, value);
		area.setRight(area.right() - fontMetrics().horizontalAdvance(value) - 6);
	}
	QFont strong = font();
	strong.setWeight(QFont::DemiBold);
	p.setFont(strong);
	p.setPen(ink(isChecked() ? 1 : 0.8));
	p.drawText(area, Qt::AlignLeft | Qt::AlignVCenter,
		   QFontMetrics(strong).elidedText(name_, Qt::ElideRight, area.width()));
}

SceneTile::SceneTile(QWidget *parent) : DockButton(parent)
{
	setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
	setMaximumHeight(96);
	animation_ = new QTimer(this);
	animation_->setInterval(33);
	connect(animation_, &QTimer::timeout, this, qOverload<>(&QWidget::update));
}

void SceneTile::show_scene(const QString &name, const QString &status, bool on_air, const QString &problem)
{
	const QString meaning = !problem.isEmpty() ? problem : name.isEmpty() ? status : name + ": " + status;
	if (accessibleName() != meaning) {
		setAccessibleName(meaning);
		setToolTip(meaning);
	}
	name_ = name;
	status_ = status;
	on_air_ = on_air;
	problem_ = !problem.isEmpty();
	update();
}

void SceneTile::count_down(double passed, double total)
{
	using std::chrono::steady_clock;
	total_s_ = total;
	since_ = steady_clock::now() -
		 std::chrono::duration_cast<steady_clock::duration>(std::chrono::duration<double>(passed));
	// Nothing moves any more once it is over.
	if (total > 0 && passed < total && isVisible())
		animation_->start();
	else
		animation_->stop();
	update();
}

double SceneTile::passed() const
{
	return std::chrono::duration<double>(std::chrono::steady_clock::now() - since_).count();
}

QString SceneTile::shown_status() const
{
	if (total_s_ <= 0)
		return status_;
	const int left = static_cast<int>(std::ceil(total_s_ - passed()));
	// The next answer from gleem.gg makes the switch.
	return left > 0 ? QString::fromUtf8(obs_module_text("Gleem.Dock.SwitchingIn")).arg(left)
			: QString::fromUtf8(obs_module_text("Gleem.Dock.SwitchingNow"));
}

void SceneTile::showEvent(QShowEvent *event)
{
	DockButton::showEvent(event);
	if (total_s_ > 0)
		animation_->start();
}

void SceneTile::hideEvent(QHideEvent *event)
{
	DockButton::hideEvent(event);
	animation_->stop();
}

QSize SceneTile::sizeHint() const
{
	return QSize(140, 2 * fontMetrics().height() + 20);
}

void SceneTile::paintEvent(QPaintEvent *)
{
	QPainter p(this);
	paint_ground(p, on_air_ ? dock_colors::violet_deep : ink(0.08));

	if (total_s_ > 0) {
		QPainterPath shape;
		shape.addRoundedRect(rect(), 4, 4);
		p.save();
		p.setClipPath(shape);
		p.fillRect(QRectF(0, height() - 4, width() * std::clamp(passed() / total_s_, 0.0, 1.0), 4),
			   dock_colors::orange);
		p.restore();
	}

	QFont strong = font();
	strong.setWeight(QFont::DemiBold);
	const QFontMetrics strong_metrics(strong);
	const int line = fontMetrics().height();
	const QRect area = rect().adjusted(11, 0, -11, 0);
	const int lines = name_.isEmpty() ? 1 : 2;
	int y = (height() - lines * line - (lines - 1) * 3) / 2;
	if (!name_.isEmpty()) {
		p.setFont(strong);
		p.setPen(on_air_ ? QColor(Qt::white) : ink());
		p.drawText(QRect(area.x(), y, area.width(), line), Qt::AlignLeft | Qt::AlignVCenter,
			   strong_metrics.elidedText(name_, Qt::ElideRight, area.width()));
		y += line + 3;
	}
	p.setFont(font());
	p.setPen(problem_ && !on_air_ ? dock_colors::red
		 : on_air_            ? QColor(0xef, 0xe9, 0xff)
		 : total_s_ > 0       ? dock_colors::orange
				      : ink(0.72));
	p.drawText(QRect(area.x(), y, area.width(), line), Qt::AlignLeft | Qt::AlignVCenter,
		   fontMetrics().elidedText(shown_status(), Qt::ElideRight, area.width()));
}

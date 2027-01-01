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

#include "river-view.hpp"

#include <obs-module.h>

#include <QLinearGradient>
#include <QLocale>
#include <QPainter>
#include <QPainterPath>
#include <QStyle>

#include <algorithm>
#include <cmath>
#include <numeric>

namespace {

constexpr int margin = 14;
// Above this a link is shown as weak.
constexpr double weak_loss_pct = 5;
constexpr double max_pixels_per_mbit = 7;

const QColor link_colors[] = {QColor(0xa7, 0x8b, 0xfa), QColor(0xc4, 0xb5, 0xfd), QColor(0x8b, 0x5c, 0xf6)};

QString text(const char *key)
{
	return QString::fromUtf8(obs_module_text(key));
}

QString mbit(double bps)
{
	return QLocale().toString(bps / 1e6, 'f', 1);
}

// A band from the left edge that swings over to another height.
QPainterPath band(double y0, double w0, double y1, double w1, double bend, double end)
{
	const double c = (bend + end) / 2;
	QPainterPath path;
	path.moveTo(0, y0 - w0 / 2);
	path.lineTo(bend, y0 - w0 / 2);
	path.cubicTo(c, y0 - w0 / 2, c, y1 - w1 / 2, end, y1 - w1 / 2);
	path.lineTo(end, y1 + w1 / 2);
	path.cubicTo(c, y1 + w1 / 2, c, y0 + w0 / 2, bend, y0 + w0 / 2);
	path.lineTo(0, y0 + w0 / 2);
	path.closeSubpath();
	return path;
}

// From the end of the river, `w` thick, to the scene: on the right or below.
QPainterPath outflow(QPointF from, double w, QPointF to, double end, bool right)
{
	QPainterPath path;
	path.moveTo(from.x(), from.y() - w / 2);
	if (right) {
		const double c = (from.x() + to.x()) / 2;
		path.cubicTo(c, from.y() - w / 2, c, to.y() - end, to.x(), to.y() - end);
		path.lineTo(to.x(), to.y() + end);
		path.cubicTo(c, to.y() + end, c, from.y() + w / 2, from.x(), from.y() + w / 2);
	} else {
		path.cubicTo(to.x() + end, from.y() - w / 2, to.x() + end, from.y(), to.x() + end, to.y());
		path.lineTo(to.x() - end, to.y());
		path.cubicTo(to.x() - end, from.y() + w / 2, (from.x() + to.x()) / 2, from.y() + w / 2, from.x(),
			     from.y() + w / 2);
	}
	path.closeSubpath();
	return path;
}

// As many links as fit, the smallest ones taken together.
std::vector<IrlLink> bundle(std::vector<IrlLink> links, size_t rows, int &bundled)
{
	bundled = 0;
	if (links.size() <= rows)
		return links;
	std::stable_sort(links.begin(), links.end(), [](const IrlLink &a, const IrlLink &b) {
		return (a.live ? a.bitrate_bps : -1) > (b.live ? b.bitrate_bps : -1);
	});
	IrlLink rest;
	for (size_t i = rows - 1; i < links.size(); i++) {
		rest.live = rest.live || links[i].live;
		rest.bitrate_bps += links[i].live ? links[i].bitrate_bps : 0;
		bundled++;
	}
	links.resize(rows - 1);
	links.push_back(rest);
	return links;
}

} // namespace

RiverView::RiverView(QWidget *parent) : QWidget(parent)
{
	QSizePolicy policy(QSizePolicy::Expanding, QSizePolicy::Expanding);
	setSizePolicy(policy);
	animation_ = new QTimer(this);
	// Slow enough not to be felt next to an encoder.
	animation_->setInterval(66);
	connect(animation_, &QTimer::timeout, this, qOverload<>(&QWidget::update));
	clock_.start();
}

QSize RiverView::sizeHint() const
{
	// No higher than it has to be: it takes what is left.
	return QSize(360, minimumSizeHint().height());
}

QSize RiverView::minimumSizeHint() const
{
	return QSize(1, 3 * (fontMetrics().height() + 18) + 6);
}

void RiverView::show_state(const RiverState &state)
{
	state_ = state;
	outlet_ = state.outlet;

	QStringList parts;
	if (state.streaming)
		parts << mbit(state.bitrate_bps) + " Mbit/s";
	for (const IrlLink &link : state.links) {
		const QString name = link.iface.empty() ? text("Gleem.Dock.Link") : QString::fromStdString(link.iface);
		parts << name + ": " +
				 (link.live ? text("Gleem.Dock.LinkNumbers")
						      .arg(mbit(link.bitrate_bps),
							   QLocale().toString(link.rtt_ms, 'f', 0),
							   QLocale().toString(link.loss_pct, 'f', 1))
					    : text("Gleem.Dock.LinkDown"));
	}
	const QString description = parts.join("\n");
	if (toolTip() != description) {
		setToolTip(description);
		setAccessibleDescription(description);
	}
	update_animation();
	update();
}

void RiverView::showEvent(QShowEvent *event)
{
	QWidget::showEvent(event);
	update_animation();
}

void RiverView::hideEvent(QHideEvent *event)
{
	QWidget::hideEvent(event);
	animation_->stop();
}

void RiverView::update_animation()
{
	const bool flows = state_.current && std::any_of(state_.links.begin(), state_.links.end(),
							 [](const IrlLink &l) { return l.live && l.bitrate_bps > 0; });
	// Zero when the desktop asks for no animations.
	const bool wanted = style()->styleHint(QStyle::SH_Widget_Animation_Duration, nullptr, this) > 0;
	if (flows && wanted && isVisible()) {
		if (!animation_->isActive())
			animation_->start();
	} else {
		animation_->stop();
	}
}

void RiverView::paintEvent(QPaintEvent *)
{
	QPainter p(this);
	p.setRenderHint(QPainter::Antialiasing);
	p.setPen(Qt::NoPen);

	const QColor ink = palette().color(QPalette::WindowText);
	QColor soft = ink;
	soft.setAlphaF(0.72f);
	QColor bed_color = ink;
	bed_color.setAlphaF(0.08f);

	const double w = width();
	const double h = height();
	const int line = fontMetrics().height();

	// Where the stream ends.
	bool right = true;
	QPointF mouth(w, h / 2);
	double river_end = w - 2.5 * margin;
	if (outlet_) {
		const QRect scene(mapFromGlobal(outlet_->mapToGlobal(QPoint(0, 0))), outlet_->size());
		right = scene.left() >= w - 1;
		if (right) {
			mouth = QPointF(w, std::clamp<double>(scene.center().y(), 8, h - 8));
			river_end = w - std::min(80.0, w * 0.16);
		} else {
			mouth = QPointF(scene.right() - std::min(36, scene.width() / 4), h);
			river_end = std::max(w / 2, mouth.x() - 44);
		}
	}
	// Lying flat there is room for a link's every number.
	const double bend = w > 440 ? std::min(230.0, w * 0.42) : w * 0.34;
	const double join = bend + std::min(50.0, w * 0.11);

	// A stream without links it can name still flows in from somewhere.
	std::vector<IrlLink> links = state_.links;
	const bool nameless = links.empty() && state_.streaming && state_.bitrate_bps > 0;
	if (nameless) {
		IrlLink link;
		link.live = true;
		link.bitrate_bps = state_.bitrate_bps;
		links.push_back(link);
	}
	const size_t fit = std::max(1, static_cast<int>(h / (line + 14)));
	int bundled = 0;
	links = bundle(links, fit, bundled);
	const bool dry = links.empty();
	const int rows = dry ? 3 : static_cast<int>(links.size());
	const double row_h = std::min(h / rows, line + 44.0);
	const double top = (h - row_h * rows) / 2;
	const double center = h / 2;

	// One scale for everything, so that the widths can be compared.
	double most = std::max(state_.bitrate_bps, state_.max_bps);
	double history_most = 0;
	for (const BitrateSample &sample : state_.history)
		history_most = std::max(history_most, sample.bps);
	most = std::max(most, history_most) / 1e6;
	double scale = max_pixels_per_mbit;
	const double deepest = std::max(12.0, h - 2.0 * (line + 6));
	if (most > 0)
		scale = std::min(scale, deepest / most);
	double widest = 0;
	double sum = 0;
	for (const IrlLink &link : links) {
		if (!link.live)
			continue;
		widest = std::max(widest, link.bitrate_bps / 1e6);
		sum += link.bitrate_bps;
	}
	if (widest > 0)
		scale = std::min(scale, std::max(4.0, row_h - line - 8) / widest);
	const auto thickness = [scale](double bps) {
		return bps / 1e6 * scale;
	};

	const double bed =
		dry && most <= 0
			? std::min(56.0, deepest)
			: std::max(12.0, thickness(std::max({state_.max_bps, history_most, state_.bitrate_bps})));
	const auto row_y = [&](int i) {
		// Below its label.
		return top + row_h * i + line + 2 + (row_h - line - 6) / 2;
	};
	const auto live_width = [&](const IrlLink &link) {
		return std::max(2.0, thickness(link.bitrate_bps));
	};

	// The riverbed.
	QPainterPath ground;
	ground.setFillRule(Qt::WindingFill);
	for (int i = 0; i < rows; i++) {
		const double at = center + (i - (rows - 1) / 2.0) * bed / rows;
		const bool live = !dry && links[i].live;
		ground = ground.united(
			band(row_y(i), live ? live_width(links[i]) : 8, at, std::min(8.0, bed / rows), bend, join + 1));
	}
	QPainterPath basin;
	basin.addRoundedRect(QRectF(join, center - bed / 2, river_end - join, bed), 2, 2);
	ground = ground.united(basin);
	if (outlet_)
		ground = ground.united(outflow(QPointF(river_end - 1, center), bed, mouth, 7, right));
	p.fillPath(ground, bed_color);

	p.setOpacity(state_.current ? 1 : 0.4);

	// The links, side by side where they join.
	const double flow = thickness(state_.bitrate_bps);
	double y = center - flow / 2;
	QPainterPath currents;
	for (int i = 0; i < rows && !dry; i++) {
		const IrlLink &link = links[i];
		if (!link.live)
			continue;
		const double share = sum > 0 ? flow * link.bitrate_bps / sum : 0;
		const double wide = live_width(link);
		const QColor color = link.loss_pct > weak_loss_pct ? QColor(0xf6, 0xb7, 0x3c)
								   : link_colors[i % std::size(link_colors)];
		QLinearGradient gradient(bend, 0, join, 0);
		gradient.setColorAt(0, color);
		gradient.setColorAt(1, dock_colors::violet);
		p.fillPath(band(row_y(i), wide, y + share / 2, share, bend, join + 0.5), gradient);
		y += share;
		if (link.bitrate_bps > 0) {
			currents.moveTo(4, row_y(i));
			currents.lineTo(bend, row_y(i));
		}
	}

	// The last minutes, now on the left.
	const std::vector<BitrateSample> &history = state_.history;
	const double span = history.empty() ? 0 : history.back().age_s;
	// While it streams, a gap in the past is a thread and not a hole, which
	// would look as if nothing arrived now.
	const double least = state_.bitrate_bps > 0 ? 4 : 0;
	const auto depth = [&](double bps) {
		return std::max(least, thickness(bps));
	};
	const double oldest = history.empty() ? 0 : depth(history.back().bps);
	if (!history.empty() && (history_most > 0 || least > 0)) {
		std::vector<QPointF> shape;
		// What came last still holds.
		shape.emplace_back(join, depth(history.front().bps));
		for (const BitrateSample &sample : history) {
			const double x = span > 0 ? join + sample.age_s / span * (river_end - join) : river_end;
			shape.emplace_back(x, depth(sample.bps));
		}
		QPainterPath river;
		river.moveTo(shape.front().x(), center - shape.front().y() / 2);
		// Soft bends that never swing past a sample.
		const auto bank = [&](double side, auto begin, auto end) {
			for (auto it = begin; std::next(it) != end; ++it) {
				const QPointF a(it->x(), center + side * it->y() / 2);
				const QPointF b(std::next(it)->x(), center + side * std::next(it)->y() / 2);
				const double c = (a.x() + b.x()) / 2;
				river.cubicTo(c, a.y(), c, b.y(), b.x(), b.y());
			}
		};
		bank(-1, shape.begin(), shape.end());
		river.lineTo(shape.back().x(), center + shape.back().y() / 2);
		bank(1, shape.rbegin(), shape.rend());
		river.closeSubpath();
		p.fillPath(river, dock_colors::violet);
	}
	if (outlet_ && oldest > 0) {
		QColor color = dock_colors::violet;
		// Something else is on air.
		if (!state_.on_air)
			color.setAlphaF(0.3f);
		p.fillPath(outflow(QPointF(river_end - 0.5, center), oldest, mouth, 4, right), color);
	}

	if (!currents.isEmpty()) {
		QPen pen(QColor(255, 255, 255, 150), 1.5, Qt::CustomDashLine, Qt::RoundCap);
		// In pen widths.
		pen.setDashPattern({2, 10});
		if (animation_->isActive())
			pen.setDashOffset(-std::fmod(clock_.elapsed() / 1000.0 * 11, 12.0));
		p.strokePath(currents, pen);
	}

	if (state_.min_bps > 0 && !history.empty()) {
		QColor color = history_most > 0 ? QColor(255, 255, 255) : ink;
		color.setAlphaF(0.45f);
		p.setPen(QPen(color, 1, Qt::DotLine));
		for (const double side : {-1.0, 1.0}) {
			const double at = center + side * thickness(state_.min_bps) / 2;
			p.drawLine(QPointF(join + 2, at), QPointF(river_end, at));
		}
	}

	// Broken links.
	for (int i = 0; i < rows && !dry; i++) {
		if (links[i].live)
			continue;
		p.setPen(QPen(dock_colors::red, 2.5, Qt::SolidLine, Qt::RoundCap));
		const QPointF at(bend - 16, row_y(i));
		p.drawLine(at + QPointF(-4.5, -4.5), at + QPointF(4.5, 4.5));
		p.drawLine(at + QPointF(4.5, -4.5), at + QPointF(-4.5, 4.5));
	}

	// The words.
	p.setOpacity(1);
	QFont bold = font();
	bold.setBold(true);
	const QFontMetrics bold_metrics(bold);
	for (int i = 0; i < rows && !dry && !nameless; i++) {
		const IrlLink &link = links[i];
		const bool rest = bundled > 0 && i == rows - 1;
		const double band_top = row_y(i) - (link.live ? live_width(link) : 8) / 2;
		const double label_y = std::max(0.0, band_top - line - 1);
		const double room = bend - margin + 4;

		const QString name = rest                 ? text("Gleem.Dock.MoreLinks").arg(bundled)
				     : link.iface.empty() ? text("Gleem.Dock.Link")
							  : QString::fromStdString(link.iface);
		const QString rate = mbit(link.bitrate_bps);
		const QString rtt = QLocale().toString(link.rtt_ms, 'f', 0) + " ms";
		QStringList choices;
		if (!link.live)
			choices << text("Gleem.Dock.LinkDown");
		else if (rest)
			choices << rate + " Mbit/s" << rate;
		else
			choices << rate + " Mbit/s · " + rtt + " · " + QLocale().toString(link.loss_pct, 'f', 1) + " %"
				<< rate + " · " + rtt << rate;

		// The numbers go first; a long name is cut.
		const int gap = fontMetrics().horizontalAdvance(' ');
		const int short_name = std::min(bold_metrics.horizontalAdvance(name), static_cast<int>(room * 0.55));
		QString numbers = choices.back();
		for (const QString &choice : choices) {
			if (short_name + gap + fontMetrics().horizontalAdvance(choice) <= room) {
				numbers = choice;
				break;
			}
		}
		const int numbers_w = fontMetrics().horizontalAdvance(numbers);
		const QString shown =
			bold_metrics.elidedText(name, Qt::ElideRight, static_cast<int>(room) - gap - numbers_w);
		p.setFont(bold);
		p.setPen(ink);
		p.drawText(QPointF(margin, label_y + bold_metrics.ascent()), shown);
		p.setFont(font());
		p.setPen(!link.live ? dock_colors::red : link.loss_pct > weak_loss_pct ? dock_colors::orange : soft);
		p.drawText(QPointF(margin + bold_metrics.horizontalAdvance(shown) + gap,
				   label_y + fontMetrics().ascent()),
			   numbers);
	}

	if (!history.empty()) {
		p.setPen(soft);
		const QRectF above(join, center - bed / 2 - line - 2, river_end - join, line);
		const QRectF below(join, center + bed / 2 + 2, river_end - join, line);
		if (state_.max_bps > 0) {
			const auto number = [](double bps) {
				return QLocale().toString(bps / 1e6, 'g', 4);
			};
			const QString window =
				text("Gleem.Dock.Window").arg(number(state_.min_bps), number(state_.max_bps));
			p.drawText(above, Qt::AlignRight | Qt::AlignVCenter,
				   fontMetrics().elidedText(window, Qt::ElideRight, static_cast<int>(above.width())));
		}
		const QString now = text("Gleem.Dock.Now");
		const QString ago = span >= 115 ? text("Gleem.Dock.TwoMinutesAgo")
						: text("Gleem.Dock.SecondsAgo").arg(static_cast<int>(span));
		if (span >= 1 && fontMetrics().horizontalAdvance(now + "   " + ago) < below.width()) {
			p.drawText(below, Qt::AlignLeft | Qt::AlignVCenter, now);
			p.drawText(below, Qt::AlignRight | Qt::AlignVCenter, ago);
		}
	}
}

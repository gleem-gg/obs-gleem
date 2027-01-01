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

#include "gleem-dock.hpp"

#include "gleem-account.hpp"
#include "scene-switcher.hpp"
#include "sign-in-dialog.hpp"
#include "switching-dialog.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>

#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QScrollArea>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace {

// Readable on OBS's dark and light themes.
constexpr const char *green = "#2fa84f";
constexpr const char *orange = "#d98324";
constexpr const char *red = "#e5484d";
constexpr const char *gray = "#8b949e";

QString text(const char *key)
{
	return QString::fromUtf8(obs_module_text(key));
}

QLabel *label(QWidget *parent)
{
	auto *label = new QLabel(parent);
	label->setWordWrap(true);
	// Names and errors come from elsewhere.
	label->setTextFormat(Qt::PlainText);
	// A long name must not dictate the dock's width.
	label->setMinimumWidth(1);
	return label;
}

void set_color(QLabel *label, const char *color)
{
	const QString style = color ? QStringLiteral("color: %1;").arg(QLatin1String(color)) : QString();
	if (label->styleSheet() != style)
		label->setStyleSheet(style);
}

void set_note(QLabel *label, const QString &note, const char *color = nullptr)
{
	label->setText(note);
	label->setVisible(!note.isEmpty());
	set_color(label, color);
}

QString mbits(double bps)
{
	return QLocale().toString(bps / 1e6, 'f', 1) + " Mbit/s";
}

QString ms(double value)
{
	return QLocale().toString(value, 'f', 0) + " ms";
}

struct Health {
	const char *text;
	const char *color;
};

// What is wrong, in the order the stream passes through.
Health health_of(const IrlDevice &device)
{
	if (!device.complete)
		return {"Gleem.Health.Unknown", gray};
	if (!device.online)
		return {"Gleem.Health.Offline", gray};
	if (!device.stream)
		return {"Gleem.Health.Idle", gray};
	const IrlStream &stream = *device.stream;
	if (!stream.healthy)
		return {"Gleem.Health.Unknown", gray};
	if (*stream.healthy)
		return {"Gleem.Health.Healthy", green};
	if (stream.state == "starting")
		return {"Gleem.Health.Starting", orange};
	if (stream.state == "stopping")
		return {"Gleem.Health.Stopping", orange};
	if (stream.state != "live")
		return {"Gleem.Health.Error", red};
	if (!stream.encoder_connected)
		return {"Gleem.Health.NoEncoder", red};
	if (std::none_of(stream.links.begin(), stream.links.end(), [](const IrlLink &link) { return link.live; }))
		return {"Gleem.Health.NoLink", red};
	return {"Gleem.Health.NotArriving", red};
}

} // namespace

SidekickPanel::SidekickPanel(QWidget *parent) : QWidget(parent)
{
	name_ = label(this);
	QFont bold = name_->font();
	bold.setBold(true);
	name_->setFont(bold);
	health_ = label(this);
	numbers_ = label(this);
	links_ = label(this);

	auto *layout = new QVBoxLayout(this);
	layout->setContentsMargins(0, 4, 0, 4);
	layout->setSpacing(2);
	layout->addWidget(name_);
	layout->addWidget(health_);
	layout->addWidget(numbers_);
	layout->addWidget(links_);
}

void SidekickPanel::show_device(const IrlDevice &device, bool current)
{
	name_->setText(QString::fromStdString(device.name));

	const Health health = health_of(device);
	QString status = text(health.text);
	if (device.stream && !device.stream->error.empty() && device.stream->healthy != true)
		status += ": " + QString::fromStdString(device.stream->error);
	health_->setText(current ? status : text("Gleem.Dock.LastKnown").arg(status));
	set_color(health_, current ? health.color : gray);

	QStringList numbers;
	QStringList links;
	if (device.stream) {
		numbers << mbits(device.stream->bitrate_bps);
		if (device.stream->rtt_ms > 0)
			numbers << "RTT " + ms(device.stream->rtt_ms);
		for (const IrlLink &link : device.stream->links) {
			QStringList parts{link.iface.empty() ? text("Gleem.Dock.Link")
							     : QString::fromStdString(link.iface)};
			if (link.live) {
				parts << mbits(link.bitrate_bps) << ms(link.rtt_ms)
				      << text("Gleem.Dock.Loss").arg(QLocale().toString(link.loss_pct, 'f', 1));
			} else {
				parts << text("Gleem.Dock.LinkDown");
			}
			links << "• " + parts.join(" · ");
		}
	}
	set_note(numbers_, numbers.join(" · "), current ? nullptr : gray);
	set_note(links_, links.join("\n"), current ? nullptr : gray);
}

GleemDock::GleemDock(QWidget *parent) : QWidget(parent)
{
	// OBS's themes style a dock's body; a QWidget subclass has to opt in.
	setAttribute(Qt::WA_StyledBackground, true);

	auto *scroll = new QScrollArea(this);
	scroll->setWidgetResizable(true);
	scroll->setFrameShape(QFrame::NoFrame);
	scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	auto *outer = new QVBoxLayout(this);
	outer->setContentsMargins(0, 0, 0, 0);
	outer->addWidget(scroll);

	auto *body = new QWidget(scroll);
	scroll->setWidget(body);
	auto *layout = new QVBoxLayout(body);
	layout->setContentsMargins(8, 8, 8, 8);

	account_ = label(body);
	account_button_ = new QPushButton(body);
	auto *account_row = new QHBoxLayout();
	account_row->addWidget(account_, 1);
	account_row->addWidget(account_button_);
	layout->addLayout(account_row);

	auto *devices = new QGroupBox(text("Gleem.Dock.Sidekicks"), body);
	list_ = new QVBoxLayout(devices);
	message_ = label(devices);
	list_->addWidget(message_);
	layout->addWidget(devices);

	auto *switching = new QGroupBox(text("Gleem.Switching.Title"), body);
	auto *switching_layout = new QVBoxLayout(switching);
	switching_ = label(switching);
	switching_note_ = label(switching);
	online_ = new QPushButton(text("Gleem.Switching.Online"), switching);
	offline_ = new QPushButton(text("Gleem.Switching.Offline"), switching);
	pause_ = new QPushButton(switching);
	settings_ = new QPushButton(text("Gleem.Switching.Settings"), switching);
	auto *by_hand = new QHBoxLayout();
	by_hand->addWidget(online_);
	by_hand->addWidget(offline_);
	auto *automatic = new QHBoxLayout();
	automatic->addWidget(pause_);
	automatic->addWidget(settings_);
	switching_layout->addWidget(switching_);
	switching_layout->addWidget(switching_note_);
	switching_layout->addLayout(by_hand);
	switching_layout->addLayout(automatic);
	layout->addWidget(switching);
	layout->addStretch();

	connect(account_button_, &QPushButton::clicked, this, [] { SignInDialog::run(); });
	connect(pause_, &QPushButton::clicked, this, [this] {
		SceneSwitcher::instance().toggle_pause();
		refresh();
	});
	connect(online_, &QPushButton::clicked, this, [] { SceneSwitcher::instance().force(true); });
	connect(offline_, &QPushButton::clicked, this, [] { SceneSwitcher::instance().force(false); });
	connect(settings_, &QPushButton::clicked, this, [] { SwitchingDialog::run(); });

	timer_ = new QTimer(this);
	timer_->setInterval(500);
	connect(timer_, &QTimer::timeout, this, &GleemDock::refresh);
	refresh();
}

GleemDock::~GleemDock()
{
	watch(false);
}

void GleemDock::showEvent(QShowEvent *event)
{
	QWidget::showEvent(event);
	watch(true);
	refresh();
	timer_->start();
}

void GleemDock::hideEvent(QHideEvent *event)
{
	QWidget::hideEvent(event);
	timer_->stop();
	watch(false);
}

// The devices are only asked for while someone looks at them.
void GleemDock::watch(bool on)
{
	if (watching_ == on)
		return;
	watching_ = on;
	if (on)
		GleemAccount::instance().watch();
	else
		GleemAccount::instance().unwatch();
}

void GleemDock::refresh()
{
	refresh_account();
	refresh_devices();
	refresh_switching();
}

void GleemDock::refresh_account()
{
	GleemAccount &account = GleemAccount::instance();
	const AuthMode mode = account.mode();
	account_button_->setVisible(mode != AuthMode::Environment);
	if (mode == AuthMode::Environment) {
		account_->setText(text("Gleem.Account.Rental"));
	} else if (mode == AuthMode::OAuth) {
		const QString name = QString::fromStdString(account.account_name());
		account_->setText(name.isEmpty() ? text("Gleem.Account.SignedIn")
						 : text("Gleem.Account.SignedInAs").arg(name));
		account_button_->setText(text("Gleem.Account.Manage"));
	} else {
		account_->setText(text("Gleem.Account.SignedOut"));
		account_button_->setText(text("Gleem.SignIn.Button"));
	}
}

void GleemDock::refresh_devices()
{
	GleemAccount &account = GleemAccount::instance();
	const bool signed_in = account.signed_in();
	const std::optional<DevicePoll> poll = account.last_poll();
	const bool failed = signed_in && poll && poll->result != FetchResult::Ok;
	const bool current = poll && !failed;
	// After a failure these are the ones from before it.
	const std::vector<IrlDevice> devices = signed_in ? account.devices() : std::vector<IrlDevice>();

	if (!signed_in)
		set_note(message_, text("Gleem.Dock.SignedOut"));
	else if (failed)
		set_note(message_, text("Gleem.Dock.Failed").arg(QString::fromStdString(poll->error)), red);
	else if (!poll)
		set_note(message_, text("Gleem.Status.Loading"));
	else if (devices.empty())
		set_note(message_, text("Gleem.Dock.Empty"));
	else
		set_note(message_, QString());

	for (auto it = panels_.begin(); it != panels_.end();) {
		const bool gone = std::none_of(devices.begin(), devices.end(),
					       [&](const IrlDevice &device) { return device.uuid == it->first; });
		if (gone)
			delete it->second;
		it = gone ? panels_.erase(it) : std::next(it);
	}
	int position = 1;
	for (const IrlDevice &device : devices) {
		SidekickPanel *&panel = panels_[device.uuid];
		if (!panel)
			panel = new SidekickPanel(this);
		if (list_->indexOf(panel) != position) {
			list_->removeWidget(panel);
			list_->insertWidget(position, panel);
			panel->show();
		}
		position++;
		panel->show_device(device, current);
	}
}

void GleemDock::refresh_switching()
{
	const SwitchStatus s = SceneSwitcher::instance().status();
	const bool signed_in = GleemAccount::instance().signed_in();

	QString status;
	const char *color = nullptr;
	if (!s.settings.enabled) {
		status = text("Gleem.Switching.Status.Off");
	} else if (s.blocked || s.paused) {
		status = text("Gleem.Switching.Status.Paused");
		color = orange;
	} else if (!signed_in) {
		status = text("Gleem.Switching.Status.SignedOut");
		color = orange;
	} else if (s.health == StreamHealth::Healthy) {
		status = text("Gleem.Switching.Status.Healthy").arg(QString::fromStdString(s.device_name));
		color = green;
	} else if (s.health == StreamHealth::Unhealthy) {
		status = (s.marked_offline ? text("Gleem.Switching.Status.Switched")
					   : text("Gleem.Switching.Status.Unhealthy").arg(s.unhealthy_s))
				 .arg(QString::fromStdString(s.device_name));
		color = s.marked_offline ? red : orange;
	} else {
		status = text("Gleem.Switching.Status.Unknown");
		color = gray;
	}
	switching_->setText(status);
	set_color(switching_, color);

	if (s.blocked)
		set_note(switching_note_, text("Gleem.Switching.Blocked"), orange);
	else if (!s.missing_scene.empty())
		set_note(switching_note_,
			 text("Gleem.Switching.SceneGone").arg(QString::fromStdString(s.missing_scene)), red);
	else if (s.imported)
		set_note(switching_note_, text("Gleem.Switching.Imported"));
	else if (!s.settings.enabled)
		set_note(switching_note_, text("Gleem.Switching.Hint"));
	else if (s.rtt_too_high && s.health == StreamHealth::Unhealthy)
		set_note(switching_note_, text("Gleem.Switching.HighRtt").arg(s.settings.max_rtt_ms));
	else
		set_note(switching_note_, QString());

	pause_->setText(text(s.paused ? "Gleem.Switching.Resume" : "Gleem.Switching.Pause"));
	pause_->setEnabled(s.settings.enabled && !s.blocked);
	online_->setEnabled(!s.settings.online_scene.empty());
	offline_->setEnabled(!s.settings.offline_scene.empty());
}

void register_gleem_dock()
{
	obs_frontend_add_dock_by_id("gleem-dock", "Gleem", new GleemDock());
}

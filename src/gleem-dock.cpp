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
#include "native-dialog.hpp"
#include "remote-setup.hpp"
#include "scene-switcher.hpp"
#include "sign-in-dialog.hpp"
#include "switching-dialog.hpp"
#include "wheel-guard.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>

#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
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

// What became of a command, and how to show it.
struct Outcome {
	QString text;
	const char *color;
};

Outcome outcome_of(const ControlState &state)
{
	using Phase = ControlState::Phase;
	const QString error = QString::fromStdString(state.error);
	switch (state.phase) {
	case Phase::Sending:
		return {text("Gleem.Control.Sending"), nullptr};
	case Phase::Waiting:
		return {text("Gleem.Control.Waiting"), nullptr};
	case Phase::Worked:
		switch (state.control) {
		case Control::Start:
			return {text("Gleem.Control.Started"), green};
		case Control::Stop:
			return {text("Gleem.Control.Stopped"), green};
		case Control::Restart:
			return {text("Gleem.Control.Restarted"), green};
		case Control::Bitrate:
			return {text("Gleem.Control.BitrateSet"), green};
		}
		break;
	case Phase::Later:
		return {text("Gleem.Control.BitrateLater"), orange};
	case Phase::DeviceOffline:
		return {text("Gleem.Control.DeviceOffline"), red};
	case Phase::MissingScope:
		return {text("Gleem.Control.MissingScope"), red};
	case Phase::NoReply:
		return {text("Gleem.Control.NoReply").arg(error), orange};
	case Phase::NotConfirmed:
		return {text("Gleem.Control.NotConfirmed"), orange};
	case Phase::Failed:
		break;
	}
	return {error.isEmpty() ? text("Gleem.Control.Failed") : text("Gleem.Control.FailedWith").arg(error), red};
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

	controls_ = new QWidget(this);
	start_ = new QPushButton(text("Gleem.Control.Start"), controls_);
	stop_ = new QPushButton(text("Gleem.Control.Stop"), controls_);
	restart_ = new QPushButton(text("Gleem.Control.Restart"), controls_);
	auto *buttons = new QHBoxLayout();
	buttons->addWidget(start_);
	buttons->addWidget(stop_);
	buttons->addWidget(restart_);

	bitrate_ = new QWidget(controls_);
	auto spin = [this](const char *tip) {
		auto *spin = new QSpinBox(bitrate_);
		// The limits gleem.gg sets.
		spin->setRange(500, 50000);
		spin->setSingleStep(500);
		spin->setToolTip(text(tip));
		WheelGuard::install(spin);
		connect(spin, &QSpinBox::valueChanged, this, [this] {
			bitrate_edited_ = true;
			show_controls(device_);
		});
		return spin;
	};
	min_kbps_ = spin("Gleem.Control.MinBitrate");
	max_kbps_ = spin("Gleem.Control.MaxBitrate");
	apply_ = new QPushButton(text("Gleem.Control.Apply"), bitrate_);
	auto *numbers = new QHBoxLayout();
	numbers->addWidget(min_kbps_, 1);
	numbers->addWidget(new QLabel("–", bitrate_));
	numbers->addWidget(max_kbps_, 1);
	numbers->addWidget(apply_);
	auto *bitrate_layout = new QVBoxLayout(bitrate_);
	bitrate_layout->setContentsMargins(0, 0, 0, 0);
	auto *bitrate_label = label(bitrate_);
	bitrate_label->setText(text("Gleem.Control.Bitrate"));
	bitrate_layout->addWidget(bitrate_label);
	bitrate_layout->addLayout(numbers);

	auto *controls_layout = new QVBoxLayout(controls_);
	controls_layout->setContentsMargins(0, 4, 0, 0);
	controls_layout->addLayout(buttons);
	controls_layout->addWidget(bitrate_);
	layout->addWidget(controls_);
	outcome_ = label(this);
	outcome_->hide();
	layout->addWidget(outcome_);

	connect(start_, &QPushButton::clicked, this,
		[this] { SidekickControls::instance().run(device_, Control::Start); });
	connect(stop_, &QPushButton::clicked, this, [this] { ask(Control::Stop); });
	connect(restart_, &QPushButton::clicked, this, [this] { ask(Control::Restart); });
	connect(apply_, &QPushButton::clicked, this, [this] {
		SidekickControls::instance().run(device_, Control::Bitrate, min_kbps_->value(), max_kbps_->value());
	});
}

void SidekickPanel::ask(Control control)
{
	if (question_)
		question_->close();

	const bool stop = control == Control::Stop;
	question_ = new QMessageBox(QMessageBox::Question, text(stop ? "Gleem.Control.Stop" : "Gleem.Control.Restart"),
				    text(stop ? "Gleem.Control.AskStop" : "Gleem.Control.AskRestart")
					    .arg(QString::fromStdString(device_.name)),
				    QMessageBox::Cancel, static_cast<QWidget *>(obs_frontend_get_main_window()));
	question_->setTextFormat(Qt::PlainText);
	question_->setAttribute(Qt::WA_DeleteOnClose);
	// Non-modal for the same reason as the sign-in dialog.
	question_->setWindowModality(Qt::NonModal);
	QPushButton *yes = question_->addButton(text(stop ? "Gleem.Control.Stop" : "Gleem.Control.Restart"),
						QMessageBox::AcceptRole);
	question_->setDefaultButton(QMessageBox::Cancel);
	connect(yes, &QPushButton::clicked, this,
		[this, control] { SidekickControls::instance().run(device_, control); });
	question_->show();
}

void SidekickPanel::show_controls(const IrlDevice &device)
{
	SidekickControls &controls = SidekickControls::instance();
	const std::optional<ControlState> state = controls.state(device.uuid);
	// Stays when the controls go away, as it may say why.
	const Outcome outcome = state ? outcome_of(*state) : Outcome{QString(), nullptr};
	set_note(outcome_, outcome.text, outcome.color);

	const bool shown = GleemAccount::instance().controls();
	controls_->setVisible(shown);
	if (!shown)
		return;

	const bool free = !controls.sending() && !(state && state->busy());
	const bool failed = device.stream && device.stream->state == "error";
	start_->setEnabled(free && device.online && (!device.stream || failed));
	stop_->setEnabled(free && device.online && device.stream);
	restart_->setEnabled(free && device.online && device.stream);

	bitrate_->setVisible(device.max_kbps > 0);
	const bool same = min_kbps_->value() == device.min_kbps && max_kbps_->value() == device.max_kbps;
	if (same)
		bitrate_edited_ = false;
	if (!bitrate_edited_ && !same) {
		const QSignalBlocker block_min(min_kbps_);
		const QSignalBlocker block_max(max_kbps_);
		min_kbps_->setValue(device.min_kbps);
		max_kbps_->setValue(device.max_kbps);
	}
	apply_->setEnabled(free && bitrate_edited_ && min_kbps_->value() <= max_kbps_->value());
}

void SidekickPanel::show_device(const IrlDevice &device, bool current)
{
	device_ = device;
	show_controls(device);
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
	auto *scenes = new QPushButton(text("Gleem.Native.Open"), body);
	layout->addWidget(scenes);
	connect(scenes, &QPushButton::clicked, this, [] { show_native_dialog(); });
	editor_ = label(body);
	layout->addWidget(editor_);

	auto *devices = new QGroupBox(text("Gleem.Dock.Sidekicks"), body);
	list_ = new QVBoxLayout(devices);
	message_ = label(devices);
	list_->addWidget(message_);
	controls_button_ = new QPushButton(devices);
	list_->addWidget(controls_button_);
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
	connect(controls_button_, &QPushButton::clicked, this, [this] {
		GleemAccount &account = GleemAccount::instance();
		// Without the scope for it, approving once more turns them on.
		if (!account.set_controls(!account.controls()))
			SignInDialog::run(true);
		refresh();
	});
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
	watch(Watch::None);
}

void GleemDock::showEvent(QShowEvent *event)
{
	QWidget::showEvent(event);
	watch(Watch::Normal);
	refresh();
	timer_->start();
}

void GleemDock::hideEvent(QHideEvent *event)
{
	QWidget::hideEvent(event);
	timer_->stop();
	watch(Watch::None);
}

// The devices are only asked for while someone looks at them.
void GleemDock::watch(Watch watch)
{
	if (watching_ == watch)
		return;
	if (watching_ != Watch::None)
		GleemAccount::instance().unwatch(watching_ == Watch::Closely);
	if (watch != Watch::None)
		GleemAccount::instance().watch(watch == Watch::Closely);
	watching_ = watch;
}

void GleemDock::refresh()
{
	refresh_account();
	// Nobody should be surprised by what changes in OBS.
	set_note(editor_, RemoteSetup::instance().editor_open() ? text("Gleem.Setup.EditorOpen") : QString(), green);
	refresh_devices();
	refresh_controls_button();
	refresh_switching();
	// See a command's effect soon.
	if (watching_ != Watch::None)
		watch(SidekickControls::instance().waiting() ? Watch::Closely : Watch::Normal);
}

// Only where there is something to control, and never on a rented machine,
// whose token cannot.
void GleemDock::refresh_controls_button()
{
	GleemAccount &account = GleemAccount::instance();
	controls_button_->setVisible(account.mode() == AuthMode::OAuth && !panels_.empty());
	controls_button_->setText(text(account.controls() ? "Gleem.Control.TurnOff" : "Gleem.Control.TurnOn"));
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

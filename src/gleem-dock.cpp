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

#include "dock-buttons.hpp"
#include "gleem-account.hpp"
#include "native-dialog.hpp"
#include "remote-setup.hpp"
#include "scene-switcher.hpp"
#include "sign-in-dialog.hpp"
#include "switching-dialog.hpp"
#include "wheel-guard.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>
#include <obs.hpp>

#include <QApplication>
#include <QBoxLayout>
#include <QClipboard>
#include <QDesktopServices>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QLabel>
#include <QLocale>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <cmath>

namespace {

using std::chrono::steady_clock;

constexpr int wide_from = 620;
constexpr int rail_width = 176;
constexpr int tiles_width = 204;
constexpr auto history_length = std::chrono::minutes(2);
// Nobody asked for longer than this, such as with the dock closed: what was
// before says nothing about the time in between.
constexpr auto history_gap = std::chrono::seconds(20);

QString text(const char *key)
{
	return QString::fromUtf8(obs_module_text(key));
}

QString text(const std::string &value)
{
	return QString::fromStdString(value);
}

// A wrapping QLabel asks for the height it would need in a narrow column, even
// where it is wide. This one leaves that to heightForWidth().
class Words : public QLabel {
public:
	using QLabel::QLabel;

	QSize sizeHint() const override { return QSize(QLabel::sizeHint().width(), line()); }
	QSize minimumSizeHint() const override { return QSize(1, line()); }

private:
	int line() const
	{
		const QMargins margins = contentsMargins();
		return fontMetrics().height() + margins.top() + margins.bottom();
	}
};

QLabel *label(QWidget *parent, bool wrap = true)
{
	QLabel *label = wrap ? new Words(parent) : new QLabel(parent);
	label->setWordWrap(wrap);
	// Names and errors come from elsewhere.
	label->setTextFormat(Qt::PlainText);
	// A long name must not dictate the dock's width.
	label->setMinimumWidth(1);
	return label;
}

// What the theme's buttons look like, in another color.
void tint(QPushButton *button, const char *color, const char *hover)
{
	button->setStyleSheet(
		QStringLiteral("QPushButton:enabled { background-color: %1; border-color: %1; color: white; }"
			       "QPushButton:enabled:hover { background-color: %2; border-color: %2; }"
			       "QPushButton:enabled:focus { border-color: #c4b5fd; }")
			.arg(QLatin1String(color), QLatin1String(hover)));
}

void tint_main(QPushButton *button)
{
	tint(button, "#6d28d9", "#7c3aed");
}

QFont bold(QFont font, double scale = 1)
{
	font.setBold(true);
	if (font.pointSizeF() > 0)
		font.setPointSizeF(font.pointSizeF() * scale);
	else
		font.setPixelSize(static_cast<int>(font.pixelSize() * scale));
	return font;
}

// OBS's themes set the font in pixels on every widget, which beats setFont().
void set_big(QLabel *label, double scale)
{
	label->ensurePolished();
	const QFont font = bold(label->font(), scale);
	label->setStyleSheet(QStringLiteral("font-size: %1px; font-weight: bold;")
				     .arg(font.pixelSize() > 0 ? font.pixelSize() : QFontInfo(font).pixelSize()));
}

QString ms(double value)
{
	return QLocale().toString(value, 'f', 0) + " ms";
}

QString short_number(double value)
{
	return QLocale().toString(value, 'g', 5);
}

// "8", not "8.000", but a window of 2250 kbit/s keeps its digits.
class MbitSpinBox : public QDoubleSpinBox {
public:
	explicit MbitSpinBox(QWidget *parent) : QDoubleSpinBox(parent)
	{
		setDecimals(3);
		// The limits gleem.gg sets.
		setRange(0.5, 50);
		setSingleStep(0.5);
		setMinimumWidth(58);
		WheelGuard::install(this);
	}

	QString textFromValue(double value) const override { return locale().toString(value, 'g', 5); }
};

int kbps(const QDoubleSpinBox *field)
{
	return static_cast<int>(std::lround(field->value() * 1000));
}

struct Health {
	const char *text;
	QColor color;
};

// What is wrong, in the order the stream passes through.
Health health_of(const IrlDevice &device)
{
	if (!device.complete)
		return {"Gleem.Health.Unknown", dock_colors::gray};
	if (!device.online)
		return {"Gleem.Health.Offline", dock_colors::gray};
	if (!device.stream)
		return {"Gleem.Health.Idle", dock_colors::gray};
	const IrlStream &stream = *device.stream;
	if (!stream.healthy)
		return {"Gleem.Health.Unknown", dock_colors::gray};
	if (*stream.healthy)
		return {"Gleem.Health.Healthy", dock_colors::green};
	if (stream.state == "starting")
		return {"Gleem.Health.Starting", dock_colors::orange};
	if (stream.state == "stopping")
		return {"Gleem.Health.Stopping", dock_colors::orange};
	if (stream.state != "live")
		return {"Gleem.Health.Error", dock_colors::red};
	if (!stream.encoder_connected)
		return {"Gleem.Health.NoEncoder", dock_colors::red};
	if (std::none_of(stream.links.begin(), stream.links.end(), [](const IrlLink &link) { return link.live; }))
		return {"Gleem.Health.NoLink", dock_colors::red};
	return {"Gleem.Health.NotArriving", dock_colors::red};
}

// What there is to say, in a few words, and the whole of it for the tooltip.
struct Message {
	QString brief;
	QColor color;
	QString whole;
	bool warning = false;
};

Message done(const char *key)
{
	return {text(key), dock_colors::green};
}

Message problem(const char *brief, const QColor &color, const QString &whole)
{
	return {text(brief), color, whole, true};
}

// What became of a command.
Message outcome_of(const ControlState &state)
{
	using Phase = ControlState::Phase;
	const QString error = text(state.error);
	switch (state.phase) {
	case Phase::Sending:
		return {text("Gleem.Control.Sending")};
	case Phase::Waiting:
		return {text("Gleem.Dock.Brief.Waiting"), QColor(), text("Gleem.Control.Waiting")};
	case Phase::Worked:
		switch (state.control) {
		case Control::Start:
			return done("Gleem.Control.Started");
		case Control::Stop:
			return done("Gleem.Control.Stopped");
		case Control::Restart:
			return done("Gleem.Control.Restarted");
		case Control::Bitrate: {
			Message message = done("Gleem.Dock.Brief.BitrateSet");
			message.whole = text("Gleem.Control.BitrateSet");
			return message;
		}
		}
		break;
	case Phase::Later:
		return problem("Gleem.Dock.Brief.BitrateLater", dock_colors::orange,
			       text("Gleem.Control.BitrateLater"));
	case Phase::DeviceOffline:
		return problem("Gleem.Dock.Brief.DeviceOffline", dock_colors::red, text("Gleem.Control.DeviceOffline"));
	case Phase::MissingScope:
		return problem("Gleem.Dock.Brief.MissingScope", dock_colors::red, text("Gleem.Control.MissingScope"));
	case Phase::NoReply:
		return problem("Gleem.Dock.Brief.NoReply", dock_colors::orange,
			       text("Gleem.Control.NoReply").arg(error));
	case Phase::NotConfirmed:
		return problem("Gleem.Dock.Brief.NotConfirmed", dock_colors::orange,
			       text("Gleem.Control.NotConfirmed"));
	case Phase::Failed:
		break;
	}
	return problem("Gleem.Dock.Brief.Failed", dock_colors::red,
		       error.isEmpty() ? text("Gleem.Control.Failed") : text("Gleem.Control.FailedWith").arg(error));
}

// One or two words for the list.
QString short_health(const IrlDevice &device, const Health &health)
{
	if (!device.complete)
		return QString();
	if (!device.online)
		return text("Gleem.Health.Offline");
	if (!device.stream)
		return text("Gleem.Dock.Value.Ready");
	if (device.stream->state == "starting" && device.stream->healthy != true)
		return text("Gleem.Dock.Value.Starting");
	if (device.stream->state == "stopping" && device.stream->healthy != true)
		return text("Gleem.Dock.Value.Stopping");
	if (health.color == dock_colors::red)
		return text("Gleem.Dock.Value.Problem");
	return QLocale().toString(device.stream->bitrate_bps / 1e6, 'f', 1);
}

QPainterPath spark(QPointF at, double size)
{
	const double inner = size * 0.3;
	QPainterPath path(at + QPointF(0, -size));
	path.lineTo(at + QPointF(inner, -inner));
	path.lineTo(at + QPointF(size, 0));
	path.lineTo(at + QPointF(inner, inner));
	path.lineTo(at + QPointF(0, size));
	path.lineTo(at + QPointF(-inner, inner));
	path.lineTo(at + QPointF(-size, 0));
	path.lineTo(at + QPointF(-inner, -inner));
	path.closeSubpath();
	return path;
}

} // namespace

SignInPage::SignInPage(QWidget *parent) : QWidget(parent)
{
	title_ = label(this);
	title_->setText(text("Gleem.Dock.SignInTitle"));
	set_big(title_, 1.7);
	message_ = label(this);
	code_ = label(this, false);
	set_big(code_, 2.4);
	code_->setTextInteractionFlags(Qt::TextSelectableByMouse);
	primary_ = new QPushButton(this);
	tint_main(primary_);
	copy_ = new QPushButton(text("Gleem.SignIn.CopyCode"), this);
	cancel_ = new QPushButton(text("Gleem.Dock.Cancel"), this);

	buttons_ = new QBoxLayout(QBoxLayout::LeftToRight);
	buttons_->setSpacing(6);
	for (QPushButton *button : {primary_, copy_, cancel_})
		buttons_->addWidget(button, 0, Qt::AlignLeft);
	buttons_->addStretch();

	auto *layout = new QVBoxLayout(this);
	layout->setContentsMargins(20, 12, 20, 12);
	layout->setSpacing(10);
	layout->addStretch();
	layout->addWidget(title_);
	layout->addWidget(message_);
	layout->addWidget(code_);
	layout->addLayout(buttons_);
	layout->addStretch();

	connect(primary_, &QPushButton::clicked, this, [this] {
		const SignInState state = GleemAccount::instance().sign_in_state();
		if (state.phase == SignInState::Phase::Waiting)
			QDesktopServices::openUrl(QUrl(text(state.verification_uri_complete)));
		else
			start();
	});
	connect(copy_, &QPushButton::clicked, this, [this] { QApplication::clipboard()->setText(code_->text()); });
	connect(cancel_, &QPushButton::clicked, this, [this] {
		open_browser_ = false;
		GleemAccount::instance().cancel_sign_in();
		refresh();
	});
}

void SignInPage::start()
{
	open_browser_ = true;
	GleemAccount::instance().start_sign_in();
	refresh();
}

void SignInPage::refresh()
{
	using Phase = SignInState::Phase;
	GleemAccount &account = GleemAccount::instance();
	// The dialog may have started it; it is the same sign-in.
	const SignInState state = account.sign_in_state();
	const bool waiting = state.phase == Phase::Waiting;
	const bool starting = state.phase == Phase::Starting;
	const bool failed = state.phase == Phase::Failed;

	if (waiting && open_browser_) {
		open_browser_ = false;
		QDesktopServices::openUrl(QUrl(text(state.verification_uri_complete)));
	}

	QString message = text("Gleem.Dock.SignInHint");
	if (!account.can_sign_in())
		message = text("Gleem.SignIn.NoClient");
	else if (waiting)
		message = text("Gleem.Dock.CheckCode").arg(text(state.verification_uri));
	else if (starting)
		message = text("Gleem.SignIn.Starting");
	else if (failed)
		message = text(state.error);
	message_->setText(message);
	title_->setVisible(!waiting);
	code_->setVisible(waiting);
	code_->setText(text(state.user_code));
	primary_->setVisible(account.can_sign_in());
	primary_->setEnabled(!starting);
	primary_->setText(text(waiting  ? "Gleem.SignIn.OpenBrowser"
			       : failed ? "Gleem.SignIn.TryAgain"
					: "Gleem.SignIn.Button"));
	copy_->setVisible(waiting);
	cancel_->setVisible(waiting || starting);
	arrange_buttons();
}

// Below each other where they do not fit side by side.
void SignInPage::arrange_buttons()
{
	int needed = 40;
	for (const QPushButton *button : {primary_, copy_, cancel_})
		if (!button->isHidden())
			needed += button->sizeHint().width() + buttons_->spacing();
	buttons_->setDirection(needed <= width() ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
}

double SignInPage::spark_size() const
{
	return std::min({height() * 0.42, width() * 0.22, 110.0});
}

void SignInPage::resizeEvent(QResizeEvent *event)
{
	QWidget::resizeEvent(event);
	// Keeps the words out of the picture.
	message_->setMaximumWidth(std::max(160, static_cast<int>(width() - 20 - spark_size() * 1.7)));
	arrange_buttons();
}

void SignInPage::paintEvent(QPaintEvent *)
{
	QPainter p(this);
	p.setRenderHint(QPainter::Antialiasing);
	QColor color = dock_colors::violet;
	color.setAlphaF(0.22f);
	const double size = spark_size();
	const QPointF at(width() - size * 0.6, height() * 0.45);
	p.fillPath(spark(at, size), color);
	p.fillPath(spark(at + QPointF(-size * 0.75, -size * 0.8), size * 0.25), color);
}

GleemDock::GleemDock(QWidget *parent) : QWidget(parent)
{
	// OBS's themes style a dock's body; a QWidget subclass has to opt in.
	setAttribute(Qt::WA_StyledBackground, true);

	auto *outer = new QVBoxLayout(this);
	outer->setContentsMargins(0, 0, 0, 0);
	outer->setSpacing(0);
	sign_in_ = new SignInPage(this);
	outer->addWidget(sign_in_);

	scroll_ = new QScrollArea(this);
	scroll_->setWidgetResizable(true);
	scroll_->setFrameShape(QFrame::NoFrame);
	scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	outer->addWidget(scroll_);
	body_ = new QWidget(scroll_);
	scroll_->setWidget(body_);
	grid_ = new QGridLayout(body_);
	grid_->setContentsMargins(0, 0, 0, 0);
	grid_->setSpacing(0);

	rail_ = new QWidget(body_);
	rail_layout_ = new QBoxLayout(QBoxLayout::TopToBottom, rail_);
	rail_layout_->setContentsMargins(8, 6, 6, 6);
	rail_layout_->setSpacing(4);
	devices_scroll_ = new QScrollArea(rail_);
	devices_scroll_->setWidgetResizable(true);
	devices_scroll_->setFrameShape(QFrame::NoFrame);
	devices_scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	// It takes the height there is; arrange_devices() sets the least.
	devices_scroll_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored);
	devices_ = new QWidget(devices_scroll_);
	devices_grid_ = new QGridLayout(devices_);
	devices_grid_->setContentsMargins(0, 0, 0, 0);
	devices_grid_->setSpacing(2);
	devices_scroll_->setWidget(devices_);
	rail_layout_->addWidget(devices_scroll_, 1);
	account_ = new StatusLine(false, rail_);
	scenes_ = new IconButton(IconButton::Icon::Scenes, rail_);
	account_button_ = new IconButton(IconButton::Icon::Account, rail_);
	auto *foot = new QHBoxLayout();
	foot->setContentsMargins(0, 0, 0, 0);
	foot->setSpacing(2);
	foot->addWidget(account_, 1);
	foot->addWidget(scenes_);
	foot->addWidget(account_button_);
	rail_layout_->addLayout(foot);
	connect(scenes_, &IconButton::clicked, this, [] { show_native_dialog(); });
	connect(account_button_, &IconButton::clicked, this, &GleemDock::open_account_menu);

	create_head();
	river_ = new RiverView(body_);
	create_switching();

	timer_ = new QTimer(this);
	timer_->setInterval(500);
	connect(timer_, &QTimer::timeout, this, &GleemDock::refresh);
	arrange();
	refresh();
}

GleemDock::~GleemDock()
{
	watch(Watch::None);
}

QWidget *GleemDock::create_head()
{
	head_ = new QWidget(body_);
	head_->setMinimumHeight(50);

	status_row_ = new QWidget(head_);
	rate_ = label(status_row_, false);
	set_big(rate_, 2.2);
	rate_unit_ = label(status_row_, false);
	rate_unit_->setText("Mbit/s");
	rate_unit_->setContentsMargins(0, 0, 8, 0);
	status_ = new StatusLine(true, status_row_);
	detail_ = new StatusLine(false, status_row_);
	turn_on_ = new QPushButton(text("Gleem.Control.TurnOn"), status_row_);
	start_ = new QPushButton(text("Gleem.Dock.StartStream"), status_row_);
	tint_main(start_);
	bitrate_ = new QPushButton(status_row_);
	bitrate_->setToolTip(text("Gleem.Control.Bitrate"));
	restart_ = new IconButton(IconButton::Icon::Restart, status_row_);
	restart_->set_meaning(text("Gleem.Dock.RestartStream"));
	restart_->set_raised(true);
	stop_ = new IconButton(IconButton::Icon::Stop, status_row_);
	stop_->set_meaning(text("Gleem.Dock.StopStream"));
	stop_->set_raised(true);
	auto *words = new QVBoxLayout();
	words->setSpacing(0);
	words->addStretch();
	words->addWidget(status_);
	words->addWidget(detail_);
	words->addStretch();
	auto *status_layout = new QHBoxLayout(status_row_);
	status_layout->setContentsMargins(0, 0, 0, 0);
	status_layout->setSpacing(6);
	status_layout->addWidget(rate_);
	status_layout->addWidget(rate_unit_, 0, Qt::AlignVCenter);
	status_layout->addLayout(words, 1);
	for (QWidget *button : std::initializer_list<QWidget *>{turn_on_, start_, bitrate_, restart_, stop_})
		status_layout->addWidget(button);

	bitrate_row_ = new QWidget(head_);
	lowest_ = new QLabel(text("Gleem.Dock.Lowest"), bitrate_row_);
	highest_ = new QLabel(text("Gleem.Dock.Highest"), bitrate_row_);
	min_ = new MbitSpinBox(bitrate_row_);
	min_->setAccessibleName(text("Gleem.Control.MinBitrate"));
	max_ = new MbitSpinBox(bitrate_row_);
	max_->setAccessibleName(text("Gleem.Control.MaxBitrate"));
	min_->setToolTip(text("Gleem.Control.MinBitrate"));
	max_->setToolTip(text("Gleem.Control.MaxBitrate"));
	lowest_->setBuddy(min_);
	highest_->setBuddy(max_);
	unit_ = new QLabel("Mbit/s", bitrate_row_);
	apply_ = new QPushButton(text("Gleem.Control.Apply"), bitrate_row_);
	tint_main(apply_);
	auto *keep = new QPushButton(text("Gleem.Dock.Cancel"), bitrate_row_);
	auto *fields = new QHBoxLayout();
	fields->setSpacing(6);
	for (QWidget *widget : std::initializer_list<QWidget *>{lowest_, min_, highest_, max_, unit_})
		fields->addWidget(widget);
	fields->addStretch();
	auto *answers = new QHBoxLayout();
	answers->setSpacing(6);
	answers->addWidget(apply_);
	answers->addWidget(keep);
	answers->addStretch();
	bitrate_layout_ = new QBoxLayout(QBoxLayout::LeftToRight, bitrate_row_);
	bitrate_layout_->setContentsMargins(0, 0, 0, 0);
	bitrate_layout_->setSpacing(6);
	bitrate_layout_->addLayout(fields, 1);
	bitrate_layout_->addLayout(answers);

	question_row_ = new QWidget(head_);
	question_ = new StatusLine(true, question_row_);
	consequence_ = new StatusLine(false, question_row_);
	auto *asked = new QVBoxLayout();
	asked->setSpacing(0);
	asked->addStretch();
	asked->addWidget(question_);
	asked->addWidget(consequence_);
	asked->addStretch();
	yes_ = new QPushButton(question_row_);
	auto *no = new QPushButton(text("Gleem.Dock.Cancel"), question_row_);
	auto *question_layout = new QHBoxLayout(question_row_);
	question_layout->setContentsMargins(0, 0, 0, 0);
	question_layout->setSpacing(6);
	question_layout->addLayout(asked, 1);
	question_layout->addWidget(yes_);
	question_layout->addWidget(no);

	auto *layout = new QVBoxLayout(head_);
	layout->setContentsMargins(14, 4, 12, 4);
	layout->addWidget(status_row_);
	layout->addWidget(bitrate_row_);
	layout->addWidget(question_row_);
	bitrate_row_->hide();
	question_row_->hide();

	connect(turn_on_, &QPushButton::clicked, this, &GleemDock::toggle_controls);
	connect(start_, &QPushButton::clicked, this, [this] {
		SidekickControls::instance().run(device_, Control::Start);
		refresh();
	});
	connect(bitrate_, &QPushButton::clicked, this, [this] {
		const QSignalBlocker block_min(min_);
		const QSignalBlocker block_max(max_);
		min_->setValue(device_.min_kbps / 1000.0);
		max_->setValue(device_.max_kbps / 1000.0);
		show_head(Head::Bitrate);
		min_->setFocus();
		min_->selectAll();
	});
	connect(restart_, &IconButton::clicked, this, [this] { show_head(Head::Restart); });
	connect(stop_, &IconButton::clicked, this, [this] { show_head(Head::Stop); });
	for (QDoubleSpinBox *field : {min_, max_})
		connect(field, &QDoubleSpinBox::valueChanged, this, [this] { refresh(); });
	connect(apply_, &QPushButton::clicked, this, [this] {
		SidekickControls::instance().run(device_, Control::Bitrate, kbps(min_), kbps(max_));
		show_head(Head::Status);
	});
	connect(yes_, &QPushButton::clicked, this, [this] {
		SidekickControls::instance().run(device_, head_mode_ == Head::Stop ? Control::Stop : Control::Restart);
		show_head(Head::Status);
	});
	connect(keep, &QPushButton::clicked, this, [this] { show_head(Head::Status); });
	connect(no, &QPushButton::clicked, this, [this] { show_head(Head::Status); });
	return head_;
}

QWidget *GleemDock::create_switching()
{
	switching_head_ = new QWidget(body_);
	auto *title = label(switching_head_);
	title->setText(text("Gleem.Switching.Title"));
	title->setFont(bold(title->font()));
	switching_ = new StatusLine(false, switching_head_);
	pause_ = new IconButton(IconButton::Icon::Pause, switching_head_);
	auto *settings = new IconButton(IconButton::Icon::Settings, switching_head_);
	settings->set_meaning(text("Gleem.Dock.SwitchingSettings"));
	auto *words = new QVBoxLayout();
	words->setSpacing(0);
	words->addStretch();
	words->addWidget(title);
	words->addWidget(switching_);
	words->addStretch();
	auto *head_layout = new QHBoxLayout(switching_head_);
	head_layout->setContentsMargins(0, 4, 12, 4);
	head_layout->setSpacing(2);
	head_layout->addLayout(words, 1);
	head_layout->addWidget(pause_);
	head_layout->addWidget(settings);

	tiles_ = new QWidget(body_);
	online_ = new SceneTile(tiles_);
	offline_ = new SceneTile(tiles_);
	tiles_pause_ = new IconButton(IconButton::Icon::Pause, tiles_);
	tiles_layout_ = new QBoxLayout(QBoxLayout::LeftToRight, tiles_);
	tiles_layout_->addWidget(offline_, 1);
	tiles_layout_->addWidget(tiles_pause_);
	tiles_layout_->addWidget(online_, 1);

	setup_ = new QWidget(body_);
	setup_text_ = label(setup_);
	setup_text_->setText(text("Gleem.Dock.ScenesHint"));
	auto *choose = new QPushButton(text("Gleem.Dock.ChooseScenes"), setup_);
	setup_layout_ = new QBoxLayout(QBoxLayout::TopToBottom, setup_);
	setup_layout_->setSpacing(8);
	setup_layout_->addWidget(setup_text_);
	setup_layout_->addWidget(choose, 0, Qt::AlignLeft | Qt::AlignTop);

	for (IconButton *button : {pause_, tiles_pause_})
		connect(button, &IconButton::clicked, this, [this] {
			const SwitchStatus status = SceneSwitcher::instance().status();
			// A side column has no room for a button of its own for the
			// settings: with nothing to pause, this one leads there.
			if (status.settings.enabled && !status.blocked)
				SceneSwitcher::instance().toggle_pause();
			else
				SwitchingDialog::run();
			refresh();
		});
	connect(settings, &IconButton::clicked, this, [] { SwitchingDialog::run(); });
	connect(choose, &QPushButton::clicked, this, [] { SwitchingDialog::run(); });
	const auto go = [this](bool online) {
		const SwitchSettings settings = SceneSwitcher::instance().settings();
		if ((online ? settings.online_scene : settings.offline_scene).empty())
			SwitchingDialog::run();
		else
			SceneSwitcher::instance().force(online);
		refresh();
	};
	connect(online_, &SceneTile::clicked, this, [go] { go(true); });
	connect(offline_, &SceneTile::clicked, this, [go] { go(false); });
	return tiles_;
}

void GleemDock::show_head(Head head)
{
	head_mode_ = head;
	if (head == Head::Stop || head == Head::Restart) {
		const bool stop = head == Head::Stop;
		const QString name = text(device_.name);
		const QString whole = text(stop ? "Gleem.Control.AskStop" : "Gleem.Control.AskRestart").arg(name);
		question_->show_text(text(stop ? "Gleem.Dock.StopQuestion" : "Gleem.Dock.RestartQuestion").arg(name),
				     QColor(), whole);
		consequence_->show_text(text(stop ? "Gleem.Dock.StopEffect" : "Gleem.Dock.RestartEffect"), QColor(),
					whole);
		yes_->setText(text(stop ? "Gleem.Control.Stop" : "Gleem.Control.Restart"));
		tint(yes_, "#a61b34", "#c02340");
	}
	// The one that goes first, or both make the dock higher for a moment.
	for (const bool show : {false, true}) {
		if ((head == Head::Status) == show)
			status_row_->setVisible(show);
		if ((head == Head::Bitrate) == show)
			bitrate_row_->setVisible(show);
		if ((head == Head::Stop || head == Head::Restart) == show)
			question_row_->setVisible(show);
	}
	refresh();
}

void GleemDock::toggle_controls()
{
	GleemAccount &account = GleemAccount::instance();
	// Without the scope for it, approving once more turns them on.
	if (!account.set_controls(!account.controls()))
		SignInDialog::run(true);
	refresh();
}

void GleemDock::open_account_menu()
{
	GleemAccount &account = GleemAccount::instance();
	QMenu menu(this);
	const QString name = text(account.account_name());
	QAction *who = menu.addAction(account.mode() == AuthMode::Environment ? text("Gleem.Account.Rental")
				      : name.isEmpty()                        ? text("Gleem.Account.SignedIn")
						       : text("Gleem.Account.SignedInAs").arg(name));
	who->setEnabled(false);
	// A rented machine's token cannot control anything.
	if (account.mode() == AuthMode::OAuth) {
		menu.addSeparator();
		menu.addAction(text(account.controls() ? "Gleem.Control.TurnOff" : "Gleem.Control.TurnOn"), this,
			       &GleemDock::toggle_controls);
		menu.addAction(text("Gleem.Account.Manage"), this, [] { SignInDialog::run(); });
	}
	menu.addSeparator();
	menu.addAction(text("Gleem.Dock.SwitchingSettings") + QStringLiteral("…"), this,
		       [] { SwitchingDialog::run(); });
	menu.exec(account_button_->mapToGlobal(QPoint(0, account_button_->height())));
}

void GleemDock::resizeEvent(QResizeEvent *event)
{
	QWidget::resizeEvent(event);
	arrange();
}

void GleemDock::arrange()
{
	const int wide = width() >= wide_from ? 1 : 0;
	const bool tight = width() < 380;
	bitrate_layout_->setDirection(tight ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
	setup_layout_->setDirection(wide || tight ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
	if (wide == wide_) {
		arrange_devices();
		return;
	}
	wide_ = wide;

	for (QWidget *widget : std::initializer_list<QWidget *>{rail_, head_, river_, switching_head_, tiles_, setup_})
		grid_->removeWidget(widget);
	for (int i = 0; i < 3; i++)
		grid_->setColumnStretch(i, 0);
	for (int i = 0; i < 7; i++)
		grid_->setRowStretch(i, 0);

	rail_->setMinimumWidth(wide ? rail_width : 0);
	rail_->setMaximumWidth(wide ? rail_width : QWIDGETSIZE_MAX);
	rail_layout_->setDirection(wide ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
	for (QWidget *widget : std::initializer_list<QWidget *>{switching_head_, tiles_, setup_}) {
		widget->setMinimumWidth(wide ? tiles_width : 0);
		widget->setMaximumWidth(wide ? tiles_width : QWIDGETSIZE_MAX);
	}
	tiles_layout_->setDirection(wide ? QBoxLayout::BottomToTop : QBoxLayout::LeftToRight);
	tiles_layout_->setSpacing(wide ? 10 : 6);
	tiles_layout_->setContentsMargins(wide ? 0 : 12, wide ? 4 : 0, 12, wide ? 14 : 10);
	tiles_->setMaximumHeight(wide ? 220 : 76);
	setup_layout_->setContentsMargins(wide ? 0 : 14, 2, 12, 10);
	setup_layout_->setStretch(0, wide ? 0 : 1);
	setup_layout_->setStretch(1, wide ? 1 : 0);
	unit_->setVisible(wide);
	lowest_->setVisible(wide);
	highest_->setText(wide ? text("Gleem.Dock.Highest") : QStringLiteral("–"));

	if (wide) {
		grid_->addWidget(rail_, 0, 0, 2, 1);
		grid_->addWidget(head_, 0, 1);
		grid_->addWidget(switching_head_, 0, 2);
		grid_->addWidget(river_, 1, 1);
		grid_->addWidget(tiles_, 1, 2);
		grid_->addWidget(setup_, 1, 2);
		grid_->setColumnStretch(1, 1);
		grid_->setRowStretch(1, 1);
	} else {
		grid_->addWidget(rail_, 0, 0);
		grid_->addWidget(head_, 1, 0);
		grid_->addWidget(river_, 2, 0);
		grid_->addWidget(tiles_, 3, 0);
		grid_->addWidget(setup_, 3, 0);
		grid_->setColumnStretch(0, 1);
		grid_->setRowStretch(2, 1);
	}
	columns_ = 0;
	arrange_devices();
	refresh();
}

void GleemDock::arrange_devices()
{
	int columns = 1;
	if (!wide_ && !order_.empty())
		columns = std::clamp<int>((width() - 80) / 84, 1, static_cast<int>(order_.size()));
	if (columns == columns_)
		return;
	columns_ = columns;

	for (int i = 0; i < devices_grid_->columnCount(); i++)
		devices_grid_->setColumnStretch(i, i < columns ? 1 : 0);
	for (int i = 0; i < devices_grid_->rowCount(); i++)
		devices_grid_->setRowStretch(i, 0);
	int at = 0;
	int height = 0;
	for (const std::string &uuid : order_) {
		DeviceButton *button = buttons_[uuid];
		button->set_compact(!wide_);
		devices_grid_->removeWidget(button);
		devices_grid_->addWidget(button, at / columns, at % columns);
		button->show();
		height = button->sizeHint().height();
		at++;
	}
	const int rows = (at + columns - 1) / columns;
	devices_grid_->setRowStretch(rows, 1);
	// Three rows at most, and the rest scrolls.
	const int shown = std::clamp(rows, 1, 3);
	devices_scroll_->setMinimumHeight(wide_ ? 40 : std::max(30, shown * height + (shown - 1) * 2));
	devices_scroll_->setMaximumHeight(wide_ ? QWIDGETSIZE_MAX : devices_scroll_->minimumHeight());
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
	GleemAccount &account = GleemAccount::instance();
	const bool signed_in = account.signed_in();
	if (sign_in_->isHidden() == !signed_in || scroll_->isHidden() == signed_in) {
		(signed_in ? static_cast<QWidget *>(sign_in_) : scroll_)->hide();
		(signed_in ? static_cast<QWidget *>(scroll_) : sign_in_)->show();
	}
	if (signed_in) {
		const QString name = account.mode() == AuthMode::Environment ? text("Gleem.Account.Rental")
									     : text(account.account_name());
		account_->setVisible(wide_);
		// Nobody should be surprised by what changes in OBS.
		const bool editor = RemoteSetup::instance().editor_open();
		const QString connected = text("Gleem.Setup.EditorOpen");
		if (editor)
			account_->show_text(text("Gleem.Dock.Brief.EditorOpen"), dock_colors::green, connected);
		else
			account_->show_text(name);
		scenes_->set_marked(editor ? dock_colors::green : QColor());
		scenes_->set_meaning(editor ? connected + "\n" + text("Gleem.Native.Open") : text("Gleem.Native.Open"));
		account_button_->set_meaning(name.isEmpty() ? text("Gleem.Account.SignedIn") : name);

		const SwitchStatus switching = SceneSwitcher::instance().status();
		refresh_devices(switching);
		refresh_switching(switching);
	} else {
		history_.clear();
		picked_ = false;
		sign_in_->refresh();
	}
	// See a command's effect soon.
	if (watching_ != Watch::None)
		watch(SidekickControls::instance().waiting() ? Watch::Closely : Watch::Normal);
}

void GleemDock::remember(const DevicePoll &poll)
{
	if (poll.sign_in != remembered_sign_in_)
		history_.clear();
	remembered_sign_in_ = poll.sign_in;
	if (poll.result != FetchResult::Ok || poll.at == remembered_)
		return;
	remembered_ = poll.at;
	for (const IrlDevice &device : poll.devices) {
		if (!device.complete)
			continue;
		std::deque<Past> &past = history_[device.uuid];
		if (!past.empty() && poll.at - past.front().at > history_gap)
			past.clear();
		past.push_front({poll.at, device.stream ? device.stream->bitrate_bps : 0});
		// One older than that, so the river reaches its end.
		while (past.size() > 2 && poll.at - past[past.size() - 2].at > history_length)
			past.pop_back();
	}
}

void GleemDock::refresh_devices(const SwitchStatus &switching)
{
	GleemAccount &account = GleemAccount::instance();
	const std::optional<DevicePoll> poll = account.last_poll();
	const bool failed = poll && poll->result != FetchResult::Ok;
	const bool current = poll && !failed;
	// After a failure these are the ones from before it.
	const std::vector<IrlDevice> devices = account.devices();
	if (poll)
		remember(*poll);

	std::vector<std::string> order;
	for (const IrlDevice &device : devices)
		order.push_back(device.uuid);
	if (order != order_) {
		for (auto it = buttons_.begin(); it != buttons_.end();) {
			const bool gone = std::find(order.begin(), order.end(), it->first) == order.end();
			// Later, as this may be its own click.
			if (gone) {
				it->second->hide();
				it->second->deleteLater();
			}
			it = gone ? buttons_.erase(it) : std::next(it);
		}
		for (const std::string &uuid : order) {
			DeviceButton *&button = buttons_[uuid];
			if (button)
				continue;
			button = new DeviceButton(devices_);
			connect(button, &DeviceButton::clicked, this, [this, uuid] {
				picked_ = true;
				if (device_.uuid != uuid) {
					device_ = IrlDevice();
					device_.uuid = uuid;
					show_head(Head::Status);
				} else {
					refresh();
				}
			});
		}
		order_ = order;
		columns_ = 0;
		arrange_devices();
	}

	const auto find = [&](const std::string &uuid) {
		const auto it = std::find_if(devices.begin(), devices.end(),
					     [&](const IrlDevice &device) { return device.uuid == uuid; });
		return it == devices.end() ? nullptr : &*it;
	};
	// Until someone picks one: the one scene switching goes by, or the one
	// that streams. Never away from a question that is open.
	const IrlDevice *device = picked_ || head_mode_ != Head::Status ? find(device_.uuid) : nullptr;
	if (!device) {
		picked_ = false;
		if (!switching.device_uuid.empty())
			device = find(switching.device_uuid);
		const auto streams = std::find_if(devices.begin(), devices.end(),
						  [](const IrlDevice &d) { return d.stream.has_value(); });
		if ((!device || !device->stream) && streams != devices.end())
			device = &*streams;
		if (!device && !devices.empty())
			device = &devices.front();
	}
	const bool same = device && device->uuid == device_.uuid;
	device_ = device ? *device : IrlDevice();
	if (!same && head_mode_ != Head::Status) {
		show_head(Head::Status);
		return;
	}

	for (const IrlDevice &each : devices) {
		const Health health = health_of(each);
		DeviceButton *button = buttons_[each.uuid];
		const bool ready = each.complete && each.online && !each.stream;
		button->show_device(text(each.name),
				    current ? text(health.text) : text("Gleem.Dock.LastKnown").arg(text(health.text)),
				    short_health(each, health),
				    !current ? dock_colors::gray
				    : ready  ? dock_colors::green
					     : health.color,
				    each.stream && each.stream->healthy == true,
				    current && health.color == dock_colors::red);
		button->setChecked(each.uuid == device_.uuid);
	}

	refresh_head(device, current, switching);
	refresh_river(device, current, switching);
}

void GleemDock::refresh_head(const IrlDevice *device, bool current, const SwitchStatus &switching)
{
	GleemAccount &account = GleemAccount::instance();
	const std::optional<DevicePoll> poll = account.last_poll();
	const auto show = [](StatusLine *line, const Message &message) {
		line->show_text(message.brief, message.color, message.whole, message.warning);
	};
	Message unreachable;
	if (poll && !current)
		unreachable = problem("Gleem.Dock.Brief.NoUpdate", dock_colors::red,
				      text("Gleem.Dock.Failed").arg(text(poll->error)));
	if (!device) {
		for (QWidget *widget :
		     std::initializer_list<QWidget *>{rate_, rate_unit_, turn_on_, start_, bitrate_, restart_, stop_})
			widget->hide();
		if (!poll) {
			status_->show_text(text("Gleem.Status.Loading"));
			detail_->show_text(QString());
		} else if (current) {
			status_->show_text(text("Gleem.Dock.NoSidekick"));
			detail_->show_text(text("Gleem.Dock.PairOne"));
		} else {
			status_->show_text(text("Gleem.Dock.Sidekicks"));
			show(detail_, unreachable);
		}
		return;
	}

	const bool failed = device->stream && device->stream->state == "error";
	const bool live = current && device->stream && !failed && device->stream->bitrate_bps > 0;
	rate_->setVisible(live);
	rate_unit_->setVisible(live && width() >= 340);
	if (live)
		rate_->setText(QLocale().toString(device->stream->bitrate_bps / 1e6, 'f', 1));

	const Health health = health_of(*device);
	status_->show_text(current ? text(health.text) : text("Gleem.Dock.LastKnown").arg(text(health.text)),
			   !current                            ? dock_colors::gray
			   : health.color == dock_colors::gray ? QColor()
							       : health.color);

	// What was last asked of it goes first. It stays when the controls go
	// away, as it may say why.
	SidekickControls &controls = SidekickControls::instance();
	const std::optional<ControlState> state = controls.state(device->uuid);
	const bool followed = switching.device_uuid == device->uuid;
	const bool shown = account.controls();
	Message detail;
	if (state) {
		detail = outcome_of(*state);
	} else if (!current) {
		detail = unreachable;
	} else if (!device->complete) {
	} else if (!device->online) {
		detail = {text("Gleem.Dock.OfflineHint"), QColor(), text("Gleem.Dock.OfflineHintWhole")};
	} else if (!device->stream) {
		if (shown)
			detail.brief = text("Gleem.Dock.IdleHint");
	} else if (!device->stream->error.empty() && device->stream->healthy != true) {
		const QString error = text(device->stream->error);
		detail = {error, dock_colors::red, error, true};
	} else if (followed && switching.rtt_too_high) {
		detail = {"RTT " + ms(device->stream->rtt_ms), dock_colors::orange,
			  text("Gleem.Switching.HighRtt").arg(switching.settings.max_rtt_ms), true};
	} else if (followed && switching.running() && switching.health == StreamHealth::Unhealthy &&
		   switching.unhealthy_now_s >= 1) {
		detail.brief = text("Gleem.Dock.UnhealthyFor").arg(static_cast<int>(switching.unhealthy_now_s));
	} else if (device->stream->rtt_ms > 0) {
		detail.brief = "RTT " + ms(device->stream->rtt_ms);
	}
	show(detail_, detail);

	// Only where there is something to control, and never on a rented
	// machine, whose token cannot.
	turn_on_->setVisible(!shown && account.mode() == AuthMode::OAuth);
	const bool free = !controls.sending() && !(state && state->busy());
	start_->setVisible(shown && device->online && (!device->stream || failed));
	start_->setEnabled(free);
	for (IconButton *button : {restart_, stop_}) {
		button->setVisible(shown && device->online && device->stream);
		button->setEnabled(free);
	}
	// Start does the same then, and a side column needs the room.
	if (failed && !wide_)
		restart_->hide();
	bitrate_->setVisible(shown && device->max_kbps > 0);
	bitrate_->setEnabled(free);
	bitrate_->setText(short_number(device->min_kbps / 1000.0) + QStringLiteral("–") +
			  short_number(device->max_kbps / 1000.0) + (wide_ ? " Mbit/s" : ""));
	apply_->setEnabled(free && kbps(min_) <= kbps(max_) &&
			   (kbps(min_) != device->min_kbps || kbps(max_) != device->max_kbps));
	yes_->setEnabled(free);

	// What is asked no longer applies.
	const bool asks = head_mode_ == Head::Stop || head_mode_ == Head::Restart;
	if ((head_mode_ != Head::Status && !shown) || (asks && !(device->online && device->stream)) ||
	    (head_mode_ == Head::Bitrate && device->max_kbps <= 0))
		show_head(Head::Status);
}

void GleemDock::refresh_river(const IrlDevice *device, bool current, const SwitchStatus &switching)
{
	RiverState river;
	river.current = current;
	// Another IRL Sidekick's stream is not what the scenes go by.
	const bool followed = device && (switching.device_uuid.empty() || switching.device_uuid == device->uuid);
	if (followed && !switching.settings.online_scene.empty())
		river.outlet = online_;
	OBSSourceAutoRelease scene = obs_frontend_get_current_scene();
	river.on_air = scene && switching.settings.online_scene == obs_source_get_name(scene);

	if (device) {
		if (device->stream) {
			river.streaming = true;
			river.bitrate_bps = device->stream->bitrate_bps;
			river.links = device->stream->links;
		}
		const bool editing = head_mode_ == Head::Bitrate;
		river.min_bps = editing ? min_->value() * 1e6 : device->min_kbps * 1e3;
		river.max_bps = editing ? max_->value() * 1e6 : device->max_kbps * 1e3;

		const auto past = history_.find(device->uuid);
		if (past != history_.end() && !past->second.empty()) {
			const auto newest = past->second.front().at;
			for (const Past &sample : past->second) {
				const double age = std::chrono::duration<double>(newest - sample.at).count();
				river.history.push_back({std::min(age, 120.0), sample.bps});
			}
			// It reaches back to where the stream started, not to
			// before: what streams now has to arrive at its scene.
			if (river.bitrate_bps > 0)
				while (river.history.size() > 1 && river.history.back().bps <= 0)
					river.history.pop_back();
			// Dry all along: no need to say since when.
			if (!device->stream && std::none_of(river.history.begin(), river.history.end(),
							    [](const BitrateSample &s) { return s.bps > 0; }))
				river.history.clear();
		}
	}
	river_->show_state(river);
}

void GleemDock::refresh_switching(const SwitchStatus &s)
{
	const SwitchSettings &settings = s.settings;
	const bool any_scene = !settings.online_scene.empty() || !settings.offline_scene.empty();

	Message status;
	if (s.blocked) {
		status = problem("Gleem.Dock.Brief.Blocked", dock_colors::orange, text("Gleem.Switching.Blocked"));
	} else if (s.imported) {
		status = problem("Gleem.Dock.Brief.Imported", dock_colors::orange, text("Gleem.Switching.Imported"));
	} else if (!settings.enabled) {
		status.brief = text("Gleem.Switching.Status.Off");
	} else if (s.paused) {
		status = {text("Gleem.Switching.Status.Paused"), dock_colors::orange};
	} else if (s.health == StreamHealth::Unknown) {
		status = {text("Gleem.Dock.Waiting"), QColor(), text("Gleem.Switching.Status.Unknown")};
	} else {
		status.brief = text("Gleem.Dock.Automatic");
	}
	switching_->show_text(status.brief, status.color, status.whole, status.warning);

	const bool can_pause = settings.enabled && !s.blocked;
	const IconButton::Icon icon = s.paused ? IconButton::Icon::Resume : IconButton::Icon::Pause;
	for (IconButton *button : {pause_, tiles_pause_}) {
		button->set_icon(icon);
		button->set_meaning(text(s.paused ? "Gleem.Dock.ResumeSwitching" : "Gleem.Dock.PauseSwitching"));
	}
	pause_->setVisible(can_pause);
	tiles_pause_->setVisible(!wide_);
	switching_head_->setVisible(wide_);
	if (can_pause) {
		tiles_pause_->set_caption(text(s.paused ? "Gleem.Switching.Status.Paused" : "Gleem.Dock.Auto"),
					  s.paused ? dock_colors::orange : QColor());
	} else {
		tiles_pause_->set_icon(status.warning ? IconButton::Icon::Warning : IconButton::Icon::Settings);
		tiles_pause_->set_meaning(status.warning ? status.whole : text("Gleem.Dock.SwitchingSettings"));
		tiles_pause_->set_caption(text(s.blocked    ? "Gleem.Dock.Brief.Stuck"
					       : s.imported ? "Gleem.Dock.Brief.Check"
							    : "Gleem.Switching.Status.Off"),
					  status.color);
	}

	tiles_->setVisible(any_scene);
	setup_->setVisible(!any_scene);
	// A side column has no other place to say it while there are no scenes.
	setup_text_->setText(s.blocked && !wide_ ? status.brief : text("Gleem.Dock.ScenesHint"));
	setup_text_->setToolTip(s.blocked && !wide_ ? status.whole : QString());
	if (!any_scene)
		return;

	OBSSourceAutoRelease scene = obs_frontend_get_current_scene();
	const std::string current = scene ? obs_source_get_name(scene) : "";
	const auto show = [&](SceneTile *tile, const std::string &name, const char *kind, bool counts) {
		const bool on_air = !name.empty() && name == current;
		const bool gone = !name.empty() && name == s.missing_scene;
		tile->show_scene(text(name),
				 name.empty() ? text("Gleem.Switching.ChooseScene")
				 : gone       ? text("Gleem.Dock.Brief.SceneGone")
				 : on_air     ? text("Gleem.Dock.OnAir")
					      : text(kind),
				 on_air, gone ? text("Gleem.Switching.SceneGone").arg(text(name)) : QString());
		tile->count_down(s.unhealthy_now_s, counts && !on_air && !gone ? settings.threshold_s : 0);
	};
	show(online_, settings.online_scene, "Gleem.Switching.Online", false);
	show(offline_, settings.offline_scene, "Gleem.Switching.Offline",
	     s.running() && s.health == StreamHealth::Unhealthy && !s.marked_offline);
}

void register_gleem_dock()
{
	obs_frontend_add_dock_by_id("gleem-dock", "Gleem", new GleemDock());
}

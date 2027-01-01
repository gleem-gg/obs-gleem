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

#include "settings-dialog.hpp"

#include "gleem-account.hpp"
#include "native-dialog.hpp"
#include "remote-setup.hpp"
#include "scene-switcher.hpp"
#include "sign-in-dialog.hpp"
#include "switching-dialog.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>
#include <plugin-support.h>

#include <QCheckBox>
#include <QDialog>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

namespace {

QString text(const char *key)
{
	return QString::fromUtf8(obs_module_text(key));
}

class SettingsDialog : public QDialog {
public:
	explicit SettingsDialog(QWidget *parent) : QDialog(parent, Qt::Dialog)
	{
		setWindowTitle(text("Gleem.Settings.Title"));
		// Non-modal for the same reason as the sign-in dialog.
		setWindowModality(Qt::NonModal);
		setMinimumWidth(480);

		auto *root = new QVBoxLayout(this);
		account_ = section(root, "Gleem.Account.Label", account_button_);
		auto *scenes = section(root, "Gleem.Native.Title", scenes_button_);
		scenes->setText(text("Gleem.Settings.Scenes"));
		scenes_button_->setText(text("Gleem.Settings.Open"));
		setup_ = section(root, "Gleem.Setup.Title", setup_button_);
		pictures_ = new QCheckBox(text("Gleem.Setup.Pictures"), setup_->parentWidget());
		pictures_->setToolTip(text("Gleem.Setup.PicturesHint"));
		setup_->parentWidget()->layout()->addWidget(pictures_);
		switching_ = section(root, "Gleem.Switching.Title", switching_button_);
		switching_button_->setText(text("Gleem.Switching.Settings"));
		root->addStretch();

		auto *version = new QLabel(text("Gleem.Settings.Version").arg(QLatin1String(PLUGIN_VERSION)), this);
		auto *close = new QPushButton(text("Gleem.SignIn.Close"), this);
		auto *bottom = new QHBoxLayout();
		bottom->addWidget(version);
		bottom->addStretch();
		bottom->addWidget(close);
		root->addLayout(bottom);

		connect(account_button_, &QPushButton::clicked, this, [] { SignInDialog::run(); });
		connect(scenes_button_, &QPushButton::clicked, this, [] { show_native_dialog(); });
		connect(setup_button_, &QPushButton::clicked, this, [this] {
			GleemAccount &account = GleemAccount::instance();
			if (account.setup()) {
				RemoteSetup::instance().turn_off();
			} else if (!account.set_setup(true)) {
				// Approving it on gleem.gg turns it on.
				SignInDialog::run(account.signed_in());
			} else {
				RemoteSetup::instance().wake();
			}
			refresh();
		});
		connect(pictures_, &QCheckBox::clicked, this, [](bool on) {
			GleemAccount::instance().set_pictures(on);
			RemoteSetup::instance().wake();
		});
		connect(switching_button_, &QPushButton::clicked, this, [] { SwitchingDialog::run(); });
		connect(close, &QPushButton::clicked, this, &QDialog::reject);

		auto *timer = new QTimer(this);
		connect(timer, &QTimer::timeout, this, [this] { refresh(); });
		timer->start(1000);
		refresh();
	}

private:
	// A titled box with a line of text and a button.
	QLabel *section(QVBoxLayout *root, const char *title, QPushButton *&button)
	{
		auto *box = new QGroupBox(text(title), this);
		auto *label = new QLabel(box);
		label->setWordWrap(true);
		label->setTextFormat(Qt::PlainText);
		button = new QPushButton(box);
		auto *row = new QHBoxLayout();
		auto *column = new QVBoxLayout(box);
		column->addLayout(row);
		row->addWidget(label, 1);
		row->addWidget(button);
		root->addWidget(box);
		return label;
	}

	void refresh()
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
		setup_button_->setVisible(mode != AuthMode::Environment);
		setup_button_->setText(text(account.setup() ? "Gleem.Setup.TurnOff" : "Gleem.Setup.TurnOn"));
		setup_->setText(text(setup_status()));
		pictures_->setVisible(account.setup());
		pictures_->setChecked(account.pictures());
		switching_->setText(text(SceneSwitcher::instance().status().settings.enabled
						 ? "Gleem.Settings.SwitchingOn"
						 : "Gleem.Switching.Status.Off"));
	}

	static const char *setup_status()
	{
		GleemAccount &account = GleemAccount::instance();
		if (account.mode() == AuthMode::Environment)
			return "Gleem.Setup.Rental";
		if (account.setup_refused())
			return "Gleem.Setup.Refused";
		if (RemoteSetup::instance().sending_pictures())
			return "Gleem.Setup.SendingPictures";
		if (RemoteSetup::instance().editor_open())
			return "Gleem.Setup.EditorOpen";
		switch (RemoteSetup::instance().state()) {
		case RemoteSetup::State::Off:
			break;
		case RemoteSetup::State::Connecting:
			return "Gleem.Setup.Connecting";
		case RemoteSetup::State::Connected:
			return "Gleem.Setup.Connected";
		case RemoteSetup::State::Failed:
			return "Gleem.Setup.Failed";
		}
		return "Gleem.Setup.Off";
	}

	QLabel *account_;
	QLabel *setup_;
	QPushButton *setup_button_;
	QCheckBox *pictures_;
	QLabel *switching_;
	QPushButton *account_button_;
	QPushButton *scenes_button_;
	QPushButton *switching_button_;
};

} // namespace

void show_settings_dialog()
{
	static QPointer<SettingsDialog> open;
	if (!open) {
		open = new SettingsDialog(static_cast<QWidget *>(obs_frontend_get_main_window()));
		open->setAttribute(Qt::WA_DeleteOnClose);
	}
	open->show();
	open->raise();
	open->activateWindow();
}

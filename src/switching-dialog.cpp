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

#include "switching-dialog.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

namespace {

QString text(const char *key)
{
	return QString::fromUtf8(obs_module_text(key));
}

// Selects `value`, kept in the list even when it is not there right now.
void select(QComboBox *combo, const QString &value, const QString &missing)
{
	int index = combo->findData(value);
	if (index < 0) {
		combo->addItem(missing, value);
		index = combo->count() - 1;
	}
	combo->setCurrentIndex(index);
}

QComboBox *scene_combo(QWidget *parent, const std::string &selected)
{
	auto *combo = new QComboBox(parent);
	combo->addItem(text("Gleem.Switching.ChooseScene"), QString());
	char **names = obs_frontend_get_scene_names();
	for (char **name = names; name && *name; name++)
		combo->addItem(QString::fromUtf8(*name), QString::fromUtf8(*name));
	bfree(names);
	const QString value = QString::fromStdString(selected);
	select(combo, value, value + " " + text("Gleem.Switching.MissingScene"));
	return combo;
}

} // namespace

SwitchingDialog::SwitchingDialog(QWidget *parent)
	: QDialog(parent, Qt::Dialog),
	  before_(SceneSwitcher::instance().settings())
{
	setWindowTitle(text("Gleem.Switching.Title"));
	setWindowFlags(windowFlags() & ~Qt::WindowContextHelpButtonHint);
	// Non-modal for the same reason as the sign-in dialog.
	setWindowModality(Qt::NonModal);
	setMinimumWidth(460);

	auto *about = new QLabel(text("Gleem.Switching.About"), this);
	about->setWordWrap(true);

	enabled_ = new QCheckBox(text("Gleem.Switching.Enable"), this);
	enabled_->setChecked(before_.enabled);

	device_ = new QComboBox(this);
	device_->addItem(text("Gleem.Switching.FirstDevice"), QString());
	for (const IrlDevice &device : GleemAccount::instance().devices())
		device_->addItem(QString::fromStdString(device.name), QString::fromStdString(device.uuid));
	select(device_, QString::fromStdString(before_.device_uuid),
	       QString::fromStdString(before_.device_uuid).left(8) + "… " + text("Gleem.Switching.MissingDevice"));

	online_ = scene_combo(this, before_.online_scene);
	offline_ = scene_combo(this, before_.offline_scene);

	max_rtt_ = new QSpinBox(this);
	max_rtt_->setRange(0, 60000);
	max_rtt_->setSingleStep(100);
	max_rtt_->setSuffix(" ms");
	max_rtt_->setSpecialValueText(text("Gleem.Switching.AnyRtt"));
	max_rtt_->setValue(before_.max_rtt_ms);

	threshold_ = new QSpinBox(this);
	threshold_->setRange(0, 3600);
	threshold_->setSuffix(" s");
	threshold_->setValue(before_.threshold_s);

	start_paused_ = new QCheckBox(text("Gleem.Switching.StartPaused"), this);
	start_paused_->setChecked(before_.start_paused);

	problem_ = new QLabel(this);
	problem_->setWordWrap(true);

	auto *form = new QFormLayout();
	form->addRow(text("Gleem.Source.Device"), device_);
	form->addRow(text("Gleem.Switching.OnlineScene"), online_);
	form->addRow(text("Gleem.Switching.OfflineScene"), offline_);
	form->addRow(text("Gleem.Switching.MaxRtt"), max_rtt_);
	form->addRow(text("Gleem.Switching.Threshold"), threshold_);
	form->addRow(QString(), start_paused_);

	auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
	ok_ = buttons->button(QDialogButtonBox::Ok);
	connect(buttons, &QDialogButtonBox::accepted, this, [this] {
		save();
		accept();
	});
	connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

	auto *layout = new QVBoxLayout(this);
	layout->addWidget(about);
	layout->addSpacing(8);
	layout->addWidget(enabled_);
	layout->addLayout(form);
	layout->addWidget(problem_);
	layout->addStretch();
	layout->addWidget(buttons);

	connect(enabled_, &QCheckBox::toggled, this, &SwitchingDialog::validate);
	connect(online_, &QComboBox::currentIndexChanged, this, &SwitchingDialog::validate);
	connect(offline_, &QComboBox::currentIndexChanged, this, &SwitchingDialog::validate);
	validate();
}

void SwitchingDialog::run()
{
	static QPointer<SwitchingDialog> open;
	if (!open) {
		open = new SwitchingDialog(static_cast<QWidget *>(obs_frontend_get_main_window()));
		open->setAttribute(Qt::WA_DeleteOnClose);
		open->show();
	}
	open->raise();
	open->activateWindow();
}

void SwitchingDialog::validate()
{
	const QString online = online_->currentData().toString();
	const QString offline = offline_->currentData().toString();
	QString problem;
	if (enabled_->isChecked() && (online.isEmpty() || offline.isEmpty()))
		problem = text("Gleem.Switching.NeedScenes");
	else if (enabled_->isChecked() && online == offline)
		problem = text("Gleem.Switching.SameScenes");
	problem_->setText(problem);
	problem_->setVisible(!problem.isEmpty());
	ok_->setEnabled(problem.isEmpty());
}

void SwitchingDialog::save()
{
	SwitchSettings s = before_;
	s.enabled = enabled_->isChecked();
	s.device_uuid = device_->currentData().toString().toStdString();
	s.online_scene = online_->currentData().toString().toStdString();
	s.offline_scene = offline_->currentData().toString().toStdString();
	s.max_rtt_ms = max_rtt_->value();
	s.threshold_s = threshold_->value();
	s.start_paused = start_paused_->isChecked();
	SceneSwitcher::instance().apply(s);
}

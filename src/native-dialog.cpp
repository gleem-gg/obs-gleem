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

#include "native-dialog.hpp"

#include "gleem-account.hpp"
#include "native-scenes.hpp"
#include "sign-in-dialog.hpp"
#include "slot-source.hpp"
#include "wheel-guard.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>
#include <obs.hpp>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace {

QString text(const char *key)
{
	return QString::fromUtf8(obs_module_text(key));
}

QString from(const std::string &value)
{
	return QString::fromStdString(value);
}

const char *result_key(FetchResult result)
{
	switch (result) {
	case FetchResult::Ok:
		return "Gleem.Native.UpToDate";
	case FetchResult::SignedOut:
		return "Gleem.Overlay.Status.SignedOut";
	case FetchResult::MissingScope:
		return GleemAccount::instance().mode() == AuthMode::Environment ? "Gleem.Overlay.Status.RentalScope"
										: "Gleem.Overlay.Status.MissingScope";
	case FetchResult::NotFound:
	case FetchResult::NoLayout:
		return "Gleem.Native.NotFound";
	case FetchResult::Failed:
		break;
	}
	return "Gleem.Native.Failed";
}

// In a slot's list instead of a source: make a new one.
constexpr const char *new_source = "new";

class NativeDialog : public QDialog {
public:
	explicit NativeDialog(QWidget *parent) : QDialog(parent, Qt::Dialog)
	{
		setWindowTitle(text("Gleem.Native.Title"));
		// Non-modal like the sign-in, and so OBS's own windows can open.
		setWindowModality(Qt::NonModal);
		setMinimumWidth(560);

		overlay_ = new QComboBox(this);
		overlay_->setObjectName("gleemOverlay");
		layout_ = new QComboBox(this);
		layout_->setObjectName("gleemLayout");
		add_ = new QPushButton(text("Gleem.Native.Add"), this);
		add_->setObjectName("gleemAdd");
		list_status_ = new QLabel(this);
		list_status_->setWordWrap(true);
		sign_in_ = new QPushButton(this);

		auto *row = new QHBoxLayout();
		row->addWidget(overlay_, 1);
		row->addWidget(layout_);
		row->addWidget(add_);
		auto *status_row = new QHBoxLayout();
		status_row->addWidget(list_status_, 1);
		status_row->addWidget(sign_in_);
		auto *add_box = new QGroupBox(text("Gleem.Native.AddGroup"), this);
		auto *add_layout = new QVBoxLayout(add_box);
		add_layout->addLayout(row);
		add_layout->addLayout(status_row);

		scene_ = new QComboBox(this);
		scene_->setObjectName("gleemScene");
		update_ = new QPushButton(text("Gleem.Native.Update"), this);
		update_->setToolTip(text("Gleem.Native.UpdateHint"));
		auto *scene_row = new QHBoxLayout();
		scene_row->addWidget(scene_, 1);
		scene_row->addWidget(update_);
		scene_status_ = new QLabel(this);
		scene_status_->setWordWrap(true);
		slots_ = new QGridLayout();
		slots_->setColumnStretch(1, 1);
		linked_ = new QCheckBox(text("Gleem.Native.Linked"), this);
		linked_->setToolTip(text("Gleem.Native.LinkedHint"));
		scenes_box_ = new QGroupBox(text("Gleem.Native.Scenes"), this);
		auto *scenes_layout = new QVBoxLayout(scenes_box_);
		scenes_layout->addLayout(scene_row);
		scenes_layout->addWidget(scene_status_);
		scenes_layout->addLayout(slots_);
		scenes_layout->addWidget(linked_);

		auto *close = new QPushButton(text("Gleem.SignIn.Close"), this);
		auto *buttons = new QHBoxLayout();
		buttons->addStretch();
		buttons->addWidget(close);

		auto *root = new QVBoxLayout(this);
		root->addWidget(add_box);
		root->addWidget(scenes_box_);
		root->addStretch();
		root->addLayout(buttons);

		connect(close, &QPushButton::clicked, this, &QDialog::reject);
		connect(overlay_, &QComboBox::currentIndexChanged, this, [this] { refresh_layouts(); });
		connect(add_, &QPushButton::clicked, this, [this] { add(); });
		connect(sign_in_, &QPushButton::clicked, this,
			[] { SignInDialog::run(GleemAccount::instance().signed_in()); });
		connect(scene_, &QComboBox::currentIndexChanged, this, [this] { refresh_scene(true); });
		connect(update_, &QPushButton::clicked, this, [this] { native_scenes::update_now(selected_scene()); });
		connect(linked_, &QCheckBox::clicked, this,
			[this](bool on) { native_scenes::set_linked(selected_scene(), on); });

		layout_->addItem(text("Gleem.Overlay.Landscape"), "landscape");
		layout_->addItem(text("Gleem.Overlay.Vertical"), "vertical");

		GleemAccount::instance().request_overlays();
		refresh();
		// Lists and states change on other threads and in OBS itself; a
		// look a second is simpler than hearing about each.
		auto *timer = new QTimer(this);
		connect(timer, &QTimer::timeout, this, [this] { refresh(); });
		timer->start(1000);
	}

private:
	std::string selected_scene() const { return scene_->currentData().toString().toStdString(); }

	void refresh()
	{
		refresh_overlays();
		refresh_scenes();
	}

	void refresh_overlays()
	{
		GleemAccount &account = GleemAccount::instance();
		const bool signed_in = account.signed_in();
		const FetchResult result = signed_in ? account.overlays_result() : FetchResult::SignedOut;
		const std::vector<OverlayInfo> overlays = account.overlays();

		if (overlays != overlays_ || overlay_->count() == 0) {
			overlays_ = overlays;
			const QVariant selected = overlay_->currentData();
			const QSignalBlocker block(overlay_);
			overlay_->clear();
			overlay_->addItem(text("Gleem.Overlay.Choose"), "");
			for (const OverlayInfo &overlay : overlays)
				overlay_->addItem(from(overlay.published
							       ? overlay.name
							       : overlay.name + " (" +
									 obs_module_text("Gleem.Overlay.NotPublished") +
									 ")"),
						  from(overlay.id));
			overlay_->setCurrentIndex(std::max(0, overlay_->findData(selected)));
		}
		refresh_layouts();

		QString status;
		if (result == FetchResult::Failed)
			status = text("Gleem.Overlay.Status.ListFailed");
		else if (result != FetchResult::Ok)
			status = text(result_key(result));
		list_status_->setText(status);
		list_status_->setVisible(!status.isEmpty());
		const bool can_fix = account.mode() != AuthMode::Environment &&
				     (result == FetchResult::SignedOut || result == FetchResult::MissingScope);
		sign_in_->setText(text(signed_in ? "Gleem.Overlay.Approve" : "Gleem.SignIn.Button"));
		sign_in_->setVisible(can_fix);
		if (can_fix)
			asked_ = false;
		else if (!asked_) {
			// Just signed in or approved.
			asked_ = true;
			account.request_overlays();
		}
	}

	void refresh_layouts()
	{
		const std::string id = overlay_->currentData().toString().toStdString();
		bool published = false;
		for (const OverlayInfo &overlay : overlays_)
			published = published || (overlay.id == id && overlay.published);
		add_->setEnabled(published);
	}

	void add()
	{
		const std::string id = overlay_->currentData().toString().toStdString();
		for (const OverlayInfo &overlay : overlays_) {
			if (overlay.id != id)
				continue;
			const std::string scene =
				native_scenes::add(id, overlay.name, layout_->currentData().toString().toStdString());
			refresh_scenes();
			scene_->setCurrentIndex(std::max(0, scene_->findData(from(scene))));
			return;
		}
	}

	void refresh_scenes()
	{
		rows_ = native_scenes::list();
		QStringList now;
		for (const native_scenes::SceneRow &row : rows_)
			now << from(row.uuid) << from(row.name);
		if (now != shown_scenes_) {
			shown_scenes_ = now;
			const QVariant selected = scene_->currentData();
			const QSignalBlocker block(scene_);
			scene_->clear();
			for (const native_scenes::SceneRow &row : rows_)
				scene_->addItem(from(row.name), from(row.uuid));
			scene_->setCurrentIndex(std::max(0, scene_->findData(selected)));
		}
		scenes_box_->setVisible(!rows_.empty());
		refresh_scene(false);
	}

	void refresh_scene(bool picked)
	{
		const std::string uuid = selected_scene();
		for (const native_scenes::SceneRow &row : rows_) {
			if (row.uuid != uuid)
				continue;
			scene_status_->setText(row.waiting ? text("Gleem.Native.Loading")
							   : text(result_key(row.result)));
			linked_->setChecked(row.linked);
			refresh_slots(row, picked);
			return;
		}
	}

	// A row per slot: its name, what it shows, and the buttons for that.
	void refresh_slots(const native_scenes::SceneRow &scene, bool picked)
	{
		QStringList now;
		for (const native_scenes::SlotRow &slot : scene.slots) {
			now << from(slot.uuid) << from(slot.name) << from(slot.kind) << from(slot.choice);
			OBSSourceAutoRelease source = obs_get_source_by_uuid(slot.uuid.c_str());
			for (const auto &[choice, name] : slot_choices(source))
				now << from(choice) << from(name);
		}
		if (now == shown_slots_ && !picked)
			return;
		// Not under an open list.
		if (!picked && QApplication::activePopupWidget())
			return;
		shown_slots_ = now;
		while (QLayoutItem *item = slots_->takeAt(0)) {
			if (item->widget())
				item->widget()->deleteLater();
			delete item;
		}
		int line = 0;
		for (const native_scenes::SlotRow &slot : scene.slots)
			add_slot_row(slot, line++);
	}

	static void create(obs_source_t *slot)
	{
		OBSSourceAutoRelease made = create_slot_choice(slot);
		if (made)
			obs_frontend_open_source_properties(made);
	}

	void add_slot_row(const native_scenes::SlotRow &slot, int line)
	{
		OBSSourceAutoRelease source = obs_get_source_by_uuid(slot.uuid.c_str());
		auto *combo = new QComboBox(this);
		combo->setObjectName(from("gleemSlot/" + slot.name));
		WheelGuard::install(combo);
		combo->addItem(text("Gleem.Slot.Nothing"), "");
		const std::string kind = slot_source_kind(slot.kind);
		if (!kind.empty())
			combo->addItem(text("Gleem.Native.NewOf")
					       .arg(QString::fromUtf8(obs_source_get_display_name(
						       obs_get_latest_input_type_id(kind.c_str())))),
				       new_source);
		for (const auto &[choice, name] : slot_choices(source))
			combo->addItem(from(name), from(choice));
		if (!slot.choice.empty() && combo->findData(from(slot.choice)) < 0)
			combo->addItem(text("Gleem.Slot.Missing"), from(slot.choice));
		combo->setCurrentIndex(std::max(0, combo->findData(from(slot.choice))));

		const std::string uuid = slot.uuid;
		connect(combo, &QComboBox::activated, this, [this, combo, uuid] {
			OBSSourceAutoRelease slot_source = obs_get_source_by_uuid(uuid.c_str());
			if (slot_source && combo->currentData().toString() == new_source)
				create(slot_source);
			else if (slot_source)
				set_slot_choice(slot_source, combo->currentData().toString().toStdString());
			QTimer::singleShot(0, this, [this] { refresh_scenes(); });
		});

		// With something chosen the button sets that up, else it makes one.
		auto *button =
			new QPushButton(text(slot.choice.empty() ? "Gleem.Native.New" : "Gleem.Native.SetUp"), this);
		button->setEnabled(!slot.choice.empty() || !kind.empty());
		const std::string choice = slot.choice;
		connect(button, &QPushButton::clicked, this, [this, uuid, choice] {
			OBSSourceAutoRelease slot_source = obs_get_source_by_uuid(uuid.c_str());
			OBSSourceAutoRelease chosen = choice.empty() ? nullptr : obs_get_source_by_uuid(choice.c_str());
			if (chosen)
				obs_frontend_open_source_properties(chosen);
			else if (choice.empty() && slot_source)
				create(slot_source);
			QTimer::singleShot(0, this, [this] { refresh_scenes(); });
		});

		slots_->addWidget(new QLabel(from(slot.name), this), line, 0);
		slots_->addWidget(combo, line, 1);
		slots_->addWidget(button, line, 2);
	}

	QComboBox *overlay_;
	QComboBox *layout_;
	QPushButton *add_;
	QLabel *list_status_;
	QPushButton *sign_in_;
	QGroupBox *scenes_box_;
	QComboBox *scene_;
	QPushButton *update_;
	QLabel *scene_status_;
	QGridLayout *slots_;
	QCheckBox *linked_;

	std::vector<OverlayInfo> overlays_;
	std::vector<native_scenes::SceneRow> rows_;
	QStringList shown_scenes_;
	QStringList shown_slots_;
	bool asked_ = true;
};

} // namespace

void show_native_dialog()
{
	obs_queue_task(
		OBS_TASK_UI,
		[](void *) {
			static QPointer<NativeDialog> open;
			if (!open) {
				open = new NativeDialog(static_cast<QWidget *>(obs_frontend_get_main_window()));
				open->setAttribute(Qt::WA_DeleteOnClose);
			}
			open->show();
			open->raise();
			open->activateWindow();
		},
		nullptr, false);
}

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

#include "scene-menu.hpp"

#include "native-dialog.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>

#include <QAction>
#include <QCoreApplication>
#include <QEvent>
#include <QMenu>

namespace {

/**
 * OBS has no call to extend this menu, and makes a new one on every right
 * click. It is recognised by its first entry: the menu of the main window that
 * starts with OBS's own "Add Scene...". Should OBS change that, the entry is
 * missing and "Gleem scenes" still opens from the dock and the settings.
 */
class SceneMenu : public QObject {
	bool eventFilter(QObject *object, QEvent *event) override
	{
		if (event->type() != QEvent::ActionAdded)
			return false;
		auto *menu = qobject_cast<QMenu *>(object);
		if (!menu || menu->parent() != static_cast<QObject *>(obs_frontend_get_main_window()))
			return false;
		const QList<QAction *> actions = menu->actions();
		if (actions.size() != 1 ||
		    actions.first()->text() !=
			    QString::fromUtf8(obs_frontend_get_locale_string("AddScene")) + QStringLiteral("..."))
			return false;
		// Once OBS is done filling it.
		connect(
			menu, &QMenu::aboutToShow, menu,
			[menu] {
				const QList<QAction *> all = menu->actions();
				auto *add = new QAction(QString::fromUtf8(obs_module_text("Gleem.Native.Menu")), menu);
				connect(add, &QAction::triggered, menu, [] { show_native_dialog(); });
				menu->insertAction(all.size() > 1 ? all.at(1) : nullptr, add);
			},
			Qt::SingleShotConnection);
		return false;
	}
};

SceneMenu *scene_menu = nullptr;

} // namespace

void start_scene_menu()
{
	scene_menu = new SceneMenu();
	qApp->installEventFilter(scene_menu);
}

void stop_scene_menu()
{
	delete scene_menu;
	scene_menu = nullptr;
}

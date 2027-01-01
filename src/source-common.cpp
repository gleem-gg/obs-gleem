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

#include "source-common.hpp"
#include "gleem-account.hpp"
#include "sign-in-dialog.hpp"

#include <cstring>

AudioForwarder::AudioForwarder(obs_source_t *child, obs_source_t *target) : child_(child), target_(target)
{
	thread_ = std::thread(&AudioForwarder::run, this);
	obs_source_add_audio_capture_callback(child_, receive, this);
}

AudioForwarder::~AudioForwarder()
{
	obs_source_remove_audio_capture_callback(child_, receive, this);
	{
		std::lock_guard lock(mutex_);
		stopping_ = true;
	}
	wake_.notify_all();
	thread_.join();
}

void AudioForwarder::run()
{
	const struct audio_output_info *info = audio_output_get_info(obs_get_audio());

	while (true) {
		Chunk chunk;
		{
			std::unique_lock lock(mutex_);
			wake_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
			if (stopping_)
				return;
			chunk = std::move(queue_.front());
			queue_.pop_front();
		}

		struct obs_source_audio audio = {};
		for (size_t i = 0; i < MAX_AUDIO_CHANNELS; i++)
			audio.data[i] = chunk.planes[i].empty()
						? nullptr
						: reinterpret_cast<const uint8_t *>(chunk.planes[i].data());
		audio.frames = chunk.frames;
		audio.timestamp = chunk.timestamp;
		audio.format = AUDIO_FORMAT_FLOAT_PLANAR;
		audio.speakers = info->speakers;
		audio.samples_per_sec = info->samples_per_sec;
		obs_source_output_audio(target_, &audio);
	}
}

void AudioForwarder::receive(void *param, obs_source_t *, const struct audio_data *data, bool muted)
{
	if (muted || data->frames == 0)
		return;

	auto *self = static_cast<AudioForwarder *>(param);
	const size_t channels = audio_output_get_channels(obs_get_audio());

	Chunk chunk;
	chunk.frames = data->frames;
	chunk.timestamp = data->timestamp;
	for (size_t i = 0; i < channels && i < MAX_AUDIO_CHANNELS; i++) {
		if (!data->data[i])
			continue;
		const auto *samples = reinterpret_cast<const float *>(data->data[i]);
		chunk.planes[i].assign(samples, samples + data->frames);
	}

	{
		std::lock_guard lock(self->mutex_);
		// A stalled consumer must not grow without bound: about two seconds.
		if (self->queue_.size() >= 100)
			self->queue_.pop_front();
		self->queue_.push_back(std::move(chunk));
	}
	self->wake_.notify_one();
}

namespace {

bool sign_in_clicked(obs_properties_t *, obs_property_t *, void *)
{
	// The dialog is non-modal; it refreshes the properties when it closes.
	SignInDialog::run();
	return false;
}

} // namespace

obs_property_t *add_info(obs_properties_t *props, const char *name, const char *label, const std::string &value,
			 enum obs_text_info_type type)
{
	obs_property_t *p = obs_properties_add_text(props, name, label, OBS_TEXT_INFO);
	obs_property_set_long_description(p, value.c_str());
	obs_property_text_set_info_type(p, type);
	return p;
}

obs_properties_t *account_group(GleemAccount &account)
{
	obs_properties_t *group = obs_properties_create();
	const char *label = obs_module_text("Gleem.Account.Label");

	switch (account.mode()) {
	case AuthMode::Environment:
		add_info(group, "account", label, obs_module_text("Gleem.Account.Rental"));
		break;
	case AuthMode::OAuth: {
		const std::string name = account.account_name();
		add_info(group, "account", label, name.empty() ? obs_module_text("Gleem.Account.SignedIn") : name);
		obs_properties_add_button2(group, "sign_in", obs_module_text("Gleem.Account.Manage"), sign_in_clicked,
					   nullptr);
		break;
	}
	case AuthMode::None:
		add_info(group, "account", label, obs_module_text("Gleem.Account.SignedOut"), OBS_TEXT_INFO_WARNING);
		obs_properties_add_button2(group, "sign_in", obs_module_text("Gleem.SignIn.Button"), sign_in_clicked,
					   nullptr);
		break;
	}
	return group;
}

void refresh_source_properties(obs_source_t *source)
{
	obs_weak_source_t *weak = obs_source_get_weak_source(source);
	obs_queue_task(
		OBS_TASK_UI,
		[](void *param) {
			auto *weak = static_cast<obs_weak_source_t *>(param);
			if (obs_source_t *strong = obs_weak_source_get_source(weak)) {
				obs_source_update_properties(strong);
				obs_source_release(strong);
			}
			obs_weak_source_release(weak);
		},
		weak, false);
}

void refresh_gleem_properties()
{
	obs_queue_task(
		OBS_TASK_UI,
		[](void *) {
			obs_enum_sources(
				[](void *, obs_source_t *source) {
					const char *id = obs_source_get_unversioned_id(source);
					if (id && strncmp(id, "gleem_", 6) == 0)
						obs_source_update_properties(source);
					return true;
				},
				nullptr);
		},
		nullptr, false);
}

PageBlending::PageBlending() : linear_(gs_get_color_space() != GS_CS_SRGB), previous_(gs_framebuffer_srgb_enabled())
{
	gs_enable_framebuffer_srgb(linear_);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
}

PageBlending::~PageBlending()
{
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(previous_);
}

void PageBlending::set_texture(gs_eparam_t *image, gs_texture_t *texture) const
{
	if (linear_)
		gs_effect_set_texture_srgb(image, texture);
	else
		gs_effect_set_texture(image, texture);
}

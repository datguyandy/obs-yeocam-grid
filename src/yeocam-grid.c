/*
Yeocam Grid
Copyright (C) 2026 Yeocam Grid contributors

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program. If not, see <https://www.gnu.org/licenses/>
*/

/*
 * Yeocam Grid source
 *
 * The grid samples a single per-frame texture with a cached batch of quads.
 * An unchanged full-size solo camera can render directly.
 */

#include "yeocam-grid.h"
#include "yeocam-layout.h"
#include "yeocam-beat.h"

#include <plugin-support.h>
#include <graphics/vec4.h>
#include <graphics/vec2.h>
#include <util/platform.h>
#include <util/threading.h>

#include <stdlib.h>

#define T(s) obs_module_text(s)

#define RESOLVE_INTERVAL_SEC 1.0f
const struct yeocam_preset yeocam_presets[] = {
	{"Preset.Solo", 1, 0, 0, 0},      {"Preset.Duo", 2, 2, 0, 0},    {"Preset.Trio", 3, 3, 0, 0},
	{"Preset.Quad", 4, 2, 0, 0},      {"Preset.Wall", 9, 3, 0, 0},   {"Preset.Strip", 5, 0, 1, 0},
	{"Preset.MirrorDuo", 2, 2, 0, 2}, {"Preset.Party", 16, 4, 0, 2},
};
const int yeocam_preset_count = OBS_COUNTOF(yeocam_presets);

/* Build a complete delta before scheduling the video update. In particular, never
 * expand a preset in a modified callback: OBS has already queued that update. */
void yeocam_apply_preset(obs_source_t *grid, int index)
{
	if (index < 0 || index >= yeocam_preset_count)
		return;
	const struct yeocam_preset *p = &yeocam_presets[index];
	obs_data_t *s = obs_data_create();
	obs_data_set_int(s, S_COUNT, p->count);
	obs_data_set_int(s, S_COLUMNS, p->columns);
	obs_data_set_int(s, S_ROWS, p->rows);
	if (p->count == 1)
		obs_data_set_bool(s, S_ZERO_SOLO, true);
	obs_data_set_int(s, S_MIRROR, p->mirror);
	obs_data_set_int(s, "preset_choice", 0);
	obs_source_update(grid, s);
	obs_data_release(s);
	yeocam_grid_reset_layout(grid);
}

int yeocam_match_preset(obs_data_t *s)
{
	for (int i = 0; i < yeocam_preset_count; i++) {
		const struct yeocam_preset *p = &yeocam_presets[i];
		if (obs_data_get_int(s, S_COUNT) == p->count && obs_data_get_int(s, S_COLUMNS) == p->columns &&
		    obs_data_get_int(s, S_ROWS) == p->rows &&
		    (p->count != 1 || obs_data_get_bool(s, S_ZERO_SOLO) || !obs_data_get_int(s, S_GAP)) &&
		    obs_data_get_int(s, S_MIRROR) == p->mirror)
			return i;
	}
	return -1;
}

struct yeocam_cfg {
	uint32_t count;
	uint32_t columns;
	uint32_t rows;
	uint32_t width;  /* 0 = canvas width */
	uint32_t height; /* 0 = canvas height */
	float gap;
	enum yeocam_fit fit;
	float focus_x, focus_y;
	float zoom;
	enum yeocam_mirror mirror;
	uint32_t bg_color; /* 0xAABBGGRR as stored by OBS colour properties */

	/* Layout sequence */
	struct yeocam_sequence sequence;
	bool invalid_sequence, zero_solo;
	enum yeocam_transition transition;
	float duration;
	bool seq_flip;

	/* Beat sync */
	bool beat_sync;
	uint32_t beats_per_step;
	long silence_reset_ms; /* 0 = never */
};

struct yeocam_grid {
	obs_source_t *self;

	pthread_mutex_t target_lock; /* serialises set_target() between UI and graphics threads */
	pthread_mutex_t lock;
	/* Guarded by lock. */
	obs_weak_source_t *target;
	char *target_name;
	struct yeocam_cfg cfg;
	struct yeocam_playback playback;
	uint64_t frame;

	/* Serialized by the OBS graphics context, including external snapshots. */
	gs_texrender_t *texrender;
	enum gs_color_space tex_space;
	uint64_t texture_frame, layout_frame;
	bool rendering; /* recursion guard */
	struct yeocam_tile tiles[YEOCAM_MAX_TILES];
	uint32_t tile_count;
	gs_vertbuffer_t *vertices;
	bool vertices_dirty;

	/* Only the graphics thread advances the animation. */
	struct yeocam_tile previous[YEOCAM_MAX_TILES];
	uint32_t previous_count;
	struct yeocam_layout_params last_layout;
	float resolve_timer, elapsed;
	bool start_animation, animating;

	/* Cross-thread signals. */
	volatile long beats_pending; /* audio thread -> graphics thread */
	volatile long manual_steps;  /* hotkeys / websocket -> graphics thread */
	volatile bool reset_requested;
	volatile long test_beats;
	volatile long bpm;
	volatile int64_t last_beat_ms, last_test_ms, last_sound_ms;
	volatile long live_count; /* what is on screen, for ListGrids */
	volatile long live_index;
	uint32_t live_length; /* published with count and index under lock */

	/* Beat sync audio. audio_lock serialises attach/detach. */
	pthread_mutex_t audio_lock;
	obs_weak_source_t *audio;
	char *audio_name;        /* audio source from settings; guarded by lock */
	struct yeocam_beat beat; /* audio thread only while attached */
	volatile long param_sensitivity;
	volatile long param_min_interval;
	long applied_sensitivity; /* audio thread only */
	long applied_min_interval;
	uint32_t audio_channels;

	obs_hotkey_id hk_add;
	obs_hotkey_id hk_remove;
	obs_hotkey_id hk_fit;
	obs_hotkey_id hk_anchor;
	obs_hotkey_id hk_next_layout;
	obs_hotkey_id hk_reset_layout;
	obs_hotkey_id hk_beat_sync;
};

/* OBS atomic longs are 32-bit on Windows. Keep elapsed-time arithmetic 64-bit. */
static int64_t now_ms(void)
{
	return (int64_t)(os_gettime_ns() / 1000000ULL);
}

static void set_time(volatile int64_t *dest, int64_t timestamp)
{
#ifdef _WIN32
	_InterlockedExchange64(dest, timestamp);
#else
	__atomic_store_n(dest, timestamp, __ATOMIC_RELAXED);
#endif
}

static int64_t elapsed_ms(volatile int64_t *stamp)
{
#ifdef _WIN32
	const int64_t then = _InterlockedCompareExchange64(stamp, 0, 0);
#else
	const int64_t then = __atomic_load_n(stamp, __ATOMIC_RELAXED);
#endif
	return then > 0 ? now_ms() - then : INT64_MAX;
}

/* ------------------------------------------------------------------------- */
/* Target handling                                                           */

static obs_source_t *get_target(struct yeocam_grid *g)
{
	pthread_mutex_lock(&g->lock);
	obs_source_t *target = obs_weak_source_get_source(g->target);
	pthread_mutex_unlock(&g->lock);
	return target;
}

static void set_target_locked(struct yeocam_grid *g, const char *name);

static void set_target(struct yeocam_grid *g, const char *name)
{
	pthread_mutex_lock(&g->target_lock);
	set_target_locked(g, name);
	pthread_mutex_unlock(&g->target_lock);
}

static void set_target_locked(struct yeocam_grid *g, const char *name)
{
	obs_source_t *source = (name && *name) ? obs_get_source_by_name(name) : NULL;

	if (source && obs_source_removed(source)) {
		obs_source_release(source);
		source = NULL;
	}
	if (source == g->self || (source && yeocam_grid_is_grid(source))) {
		obs_log(LOG_WARNING, "[%s] refusing to tile '%s' (a grid cannot target itself or another grid)",
			obs_source_get_name(g->self), name);
		obs_source_release(source);
		source = NULL;
	}

	obs_source_t *old = get_target(g);
	if (old == source && old) {
		obs_source_release(old);
		obs_source_release(source);
		return;
	}

	/* Keep the old target's activation in sync, so cameras set to
	 * "deactivate when not showing" turn on and off with the grid. */
	if (old)
		obs_source_remove_active_child(g->self, old);

	if (source && !obs_source_add_active_child(g->self, source)) {
		obs_log(LOG_WARNING, "[%s] '%s' would create a render loop, ignoring it", obs_source_get_name(g->self),
			name);
		obs_source_release(source);
		source = NULL;
	}

	pthread_mutex_lock(&g->lock);
	obs_weak_source_release(g->target);
	g->target = source ? obs_source_get_weak_source(source) : NULL;
	if (!g->target_name || !name || strcmp(g->target_name, name) != 0) {
		bfree(g->target_name);
		g->target_name = bstrdup(name ? name : "");
	}
	pthread_mutex_unlock(&g->lock);

	obs_source_release(old);
	obs_source_release(source);
}

/* ------------------------------------------------------------------------- */
/* Beat sync audio                                                           */

static void audio_capture(void *param, obs_source_t *source, const struct audio_data *audio, bool muted)
{
	UNUSED_PARAMETER(source);
	struct yeocam_grid *g = param;

	const long sens = os_atomic_load_long(&g->param_sensitivity);
	const long interval = os_atomic_load_long(&g->param_min_interval);
	if (sens != g->applied_sensitivity || interval != g->applied_min_interval) {
		yeocam_beat_set_params(&g->beat, (int)sens, (int)interval);
		g->applied_sensitivity = sens;
		g->applied_min_interval = interval;
	}

	if (muted) {
		yeocam_beat_skip(&g->beat, audio->frames);
		return;
	}

	const float *channels[2] = {(const float *)audio->data[0], (const float *)audio->data[1]};
	const uint32_t beats = yeocam_beat_process(&g->beat, channels, g->audio_channels, audio->frames);
	if (beats) {
		set_time(&g->last_beat_ms, now_ms());
		os_atomic_store_long(&g->bpm, (long)(g->beat.bpm + 0.5));
	}
	for (uint32_t i = 0; i < beats; i++)
		os_atomic_inc_long(&g->beats_pending);

	if (yeocam_beat_seconds_since_sound(&g->beat) < 0.1)
		set_time(&g->last_sound_ms, now_ms());
}

/* Attaches the beat detector to the named audio source (NULL/"" detaches). */
static void set_audio(struct yeocam_grid *g, const char *name)
{
	pthread_mutex_lock(&g->audio_lock);

	obs_source_t *source = (name && *name) ? obs_get_source_by_name(name) : NULL;
	if (source && (obs_source_removed(source) || (obs_source_get_output_flags(source) & OBS_SOURCE_AUDIO) == 0)) {
		obs_source_release(source);
		source = NULL;
	}

	obs_source_t *old = obs_weak_source_get_source(g->audio);
	if (old && old == source) {
		obs_source_release(old);
		obs_source_release(source);
		pthread_mutex_unlock(&g->audio_lock);
		return;
	}

	/* After remove returns, the old source can no longer be inside audio_capture. */
	if (old)
		obs_source_remove_audio_capture_callback(old, audio_capture, g);

	obs_weak_source_release(g->audio);
	g->audio = NULL;
	set_time(&g->last_beat_ms, 0);
	set_time(&g->last_sound_ms, 0);
	os_atomic_store_long(&g->bpm, 0);
	os_atomic_store_long(&g->beats_pending, 0);

	if (source) {
		audio_t *audio = obs_get_audio();
		size_t channels = audio ? audio_output_get_channels(audio) : 2;
		g->audio_channels = channels >= 2 ? 2 : (uint32_t)channels;
		yeocam_beat_init(&g->beat, audio ? audio_output_get_sample_rate(audio) : 48000);
		g->applied_sensitivity = -1;
		g->applied_min_interval = -1;
		g->audio = obs_source_get_weak_source(source);
		obs_source_add_audio_capture_callback(source, audio_capture, g);
	}

	pthread_mutex_unlock(&g->audio_lock);
	obs_source_release(old);
	obs_source_release(source);
}

static bool audio_attached(struct yeocam_grid *g)
{
	pthread_mutex_lock(&g->audio_lock);
	obs_source_t *source = obs_weak_source_get_source(g->audio);
	pthread_mutex_unlock(&g->audio_lock);
	const bool attached = source && !obs_source_removed(source);
	obs_source_release(source);
	return attached;
}

static bool rename_setting(struct yeocam_grid *g, char **stored, const char *key, const char *prev, const char *next)
{
	if (!*stored || strcmp(*stored, prev) != 0)
		return false;
	bfree(*stored);
	*stored = bstrdup(next);

	obs_data_t *settings = obs_source_get_settings(g->self);
	obs_data_set_string(settings, key, next);
	obs_data_release(settings);
	return true;
}

static void on_source_rename(void *data, calldata_t *cd)
{
	struct yeocam_grid *g = data;
	const char *prev = calldata_string(cd, "prev_name");
	const char *next = calldata_string(cd, "new_name");
	if (!prev || !next)
		return;

	pthread_mutex_lock(&g->lock);
	rename_setting(g, &g->target_name, S_TARGET, prev, next);
	rename_setting(g, &g->audio_name, S_AUDIO, prev, next);
	pthread_mutex_unlock(&g->lock);
}

/* ------------------------------------------------------------------------- */
/* Settings                                                                  */

static long long bounded(obs_data_t *settings, const char *key, long long min, long long max)
{
	const long long value = obs_data_get_int(settings, key);
	return value < min ? min : (value > max ? max : value);
}

static void anchor_to_focus(long long anchor, float *fx, float *fy)
{
	*fx = (float)(anchor % 3) * 0.5f;
	*fy = (float)(anchor / 3) * 0.5f;
}

static void read_cfg(struct yeocam_cfg *c, obs_data_t *s)
{
	c->count = (uint32_t)bounded(s, S_COUNT, 1, 64);
	c->columns = (uint32_t)bounded(s, S_COLUMNS, 0, 16);
	c->rows = (uint32_t)bounded(s, S_ROWS, 0, 16);
	c->width = (uint32_t)bounded(s, S_WIDTH, 0, 8192);
	c->height = (uint32_t)bounded(s, S_HEIGHT, 0, 8192);
	c->gap = (float)bounded(s, S_GAP, 0, 400);
	c->fit = obs_data_get_int(s, S_FIT) == YEOCAM_FIT_FIT ? YEOCAM_FIT_FIT : YEOCAM_FIT_FILL;
	c->zoom = (float)bounded(s, S_ZOOM, 100, 400) / 100.0f;
	c->mirror = (enum yeocam_mirror)bounded(s, S_MIRROR, 0, 2);
	c->bg_color = (uint32_t)obs_data_get_int(s, S_BG_COLOR);

	long long anchor = obs_data_get_int(s, S_ANCHOR);
	if (anchor >= 0 && anchor < YEOCAM_ANCHOR_CUSTOM) {
		anchor_to_focus(anchor, &c->focus_x, &c->focus_y);
	} else {
		c->focus_x = (float)obs_data_get_double(s, S_FOCUS_X) / 100.0f;
		c->focus_y = (float)obs_data_get_double(s, S_FOCUS_Y) / 100.0f;
	}

	c->invalid_sequence = !yeocam_load_sequence(obs_data_get_string(s, S_SEQUENCE), &c->sequence);
	c->zero_solo = obs_data_get_bool(s, S_ZERO_SOLO);
	c->transition = (enum yeocam_transition)bounded(s, S_TRANSITION, 0, YEOCAM_PUNCH);
	c->duration = (float)bounded(s, S_DURATION, 50, 1000) / 1000.0f;
	c->seq_flip = obs_data_get_bool(s, S_SEQ_FLIP);

	c->beat_sync = obs_data_get_bool(s, S_BEAT_SYNC);
	c->beats_per_step = (uint32_t)bounded(s, S_BEATS_PER_STEP, 1, 64);
	c->silence_reset_ms = (long)bounded(s, S_SILENCE_RESET, 0, 30000);
}

static void yeocam_update(void *data, obs_data_t *settings)
{
	struct yeocam_grid *g = data;

	struct yeocam_cfg cfg = {0};
	read_cfg(&cfg, settings);
	const char *audio_name = obs_data_get_string(settings, S_AUDIO);

	pthread_mutex_lock(&g->lock);
	if (g->cfg.beat_sync && !cfg.beat_sync)
		os_atomic_store_bool(&g->reset_requested, true);
	g->cfg = cfg;
	bfree(g->audio_name);
	g->audio_name = bstrdup(audio_name);
	pthread_mutex_unlock(&g->lock);

	os_atomic_store_long(&g->param_sensitivity, (long)obs_data_get_int(settings, S_SENSITIVITY));
	os_atomic_store_long(&g->param_min_interval, (long)obs_data_get_int(settings, S_MIN_INTERVAL));

	set_target(g, obs_data_get_string(settings, S_TARGET));
	set_audio(g, cfg.beat_sync ? audio_name : NULL);
}

static void yeocam_defaults(obs_data_t *settings)
{
	obs_data_set_default_string(settings, S_TARGET, "");
	obs_data_set_default_int(settings, S_COUNT, 4);
	obs_data_set_default_int(settings, S_COLUMNS, 0);
	obs_data_set_default_int(settings, S_ROWS, 0);
	obs_data_set_default_int(settings, S_GAP, 16);
	obs_data_set_default_bool(settings, S_ZERO_SOLO, false);
	obs_data_set_default_int(settings, S_TRANSITION, YEOCAM_CUT);
	obs_data_set_default_int(settings, S_DURATION, 150);
	obs_data_set_default_int(settings, S_WIDTH, 0);
	obs_data_set_default_int(settings, S_HEIGHT, 0);
	obs_data_set_default_int(settings, S_FIT, YEOCAM_FIT_FILL);
	obs_data_set_default_int(settings, S_ANCHOR, YEOCAM_ANCHOR_CENTER);
	obs_data_set_default_double(settings, S_FOCUS_X, 50.0);
	obs_data_set_default_double(settings, S_FOCUS_Y, 50.0);
	obs_data_set_default_int(settings, S_ZOOM, 100);
	obs_data_set_default_int(settings, S_MIRROR, YEOCAM_MIRROR_NONE);
	obs_data_set_default_int(settings, S_BG_COLOR, 0);

	obs_data_set_default_string(settings, S_SEQUENCE, YEOCAM_DEFAULT_SEQUENCE);
	obs_data_set_default_bool(settings, S_SEQ_FLIP, false);
	obs_data_set_default_bool(settings, S_BEAT_SYNC, false);
	obs_data_set_default_string(settings, S_AUDIO, "");
	obs_data_set_default_int(settings, S_SENSITIVITY, 60);
	obs_data_set_default_int(settings, S_BEATS_PER_STEP, 1);
	obs_data_set_default_int(settings, S_MIN_INTERVAL, 250);
	obs_data_set_default_int(settings, S_SILENCE_RESET, 2000);
}

static bool add_audio_source(void *param, obs_source_t *source)
{
	obs_property_t *list = param;
	if ((obs_source_get_output_flags(source) & OBS_SOURCE_AUDIO) == 0)
		return true;
	const char *name = obs_source_get_name(source);
	obs_property_list_add_string(list, name, name);
	return true;
}

static bool add_video_source(void *param, obs_source_t *source)
{
	obs_property_t *list = param;
	if ((obs_source_get_output_flags(source) & OBS_SOURCE_VIDEO) == 0)
		return true;
	if (yeocam_grid_is_grid(source))
		return true;
	const char *name = obs_source_get_name(source);
	obs_property_list_add_string(list, name, name);
	return true;
}

static bool anchor_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *settings)
{
	UNUSED_PARAMETER(p);
	const bool custom = obs_data_get_int(settings, S_ANCHOR) == YEOCAM_ANCHOR_CUSTOM;
	obs_property_set_visible(obs_properties_get(props, S_FOCUS_X), custom);
	obs_property_set_visible(obs_properties_get(props, S_FOCUS_Y), custom);
	return true;
}

static bool layout_modified(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	UNUSED_PARAMETER(p);
	obs_property_t *rows = obs_properties_get(props, S_ROWS);
	obs_property_t *duration = obs_properties_get(props, S_DURATION);
	const bool enabled = obs_data_get_int(s, S_COLUMNS) == 0;
	const bool visible = obs_data_get_int(s, S_TRANSITION) != YEOCAM_CUT;
	const bool changed = obs_property_enabled(rows) != enabled || obs_property_visible(duration) != visible;
	obs_property_set_enabled(rows, enabled);
	obs_property_set_visible(duration, visible);
	return changed;
}

static bool preset_changed(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	UNUSED_PARAMETER(p);
	obs_property_t *apply = obs_properties_get(props, "apply_preset");
	const bool enabled = obs_data_get_int(s, "preset_choice") > 0;
	const bool changed = obs_property_enabled(apply) != enabled;
	obs_property_set_enabled(apply, enabled);
	return changed;
}

static bool apply_selected(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(p);
	struct yeocam_grid *g = data;
	if (!g)
		return false;
	obs_data_t *s = obs_source_get_settings(g->self);
	int choice = (int)bounded(s, "preset_choice", 0, yeocam_preset_count);
	yeocam_apply_preset(g->self, choice - 1);
	obs_properties_apply_settings(props, s);
	obs_data_release(s);
	return true;
}

static bool live_action(obs_properties_t *props, obs_property_t *p, void *data)
{
	UNUSED_PARAMETER(props);
	struct yeocam_grid *g = data;
	if (!g)
		return false;
	const char *name = obs_property_name(p);
	if (strcmp(name, "next_layout") == 0)
		yeocam_grid_next_layout(g->self);
	else if (strcmp(name, "test_beat") == 0)
		yeocam_grid_test_beat(g->self);
	else
		yeocam_grid_reset_layout(g->self);
	return false;
}

static obs_properties_t *yeocam_properties(void *data)
{
	UNUSED_PARAMETER(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	obs_properties_t *layout = obs_properties_create();
	p = obs_properties_add_list(layout, S_TARGET, T("Source"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, T("Source.None"), "");
	obs_enum_sources(add_video_source, p);
	obs_property_set_long_description(p, T("Source.Description"));

	p = obs_properties_add_list(layout, "preset_choice", T("Preset"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_set_long_description(p, T("Preset.Description"));
	obs_property_list_add_int(p, T("Preset.Choose"), 0);
	for (int i = 0; i < yeocam_preset_count; i++)
		obs_property_list_add_int(p, T(yeocam_presets[i].name), i + 1);
	obs_property_set_modified_callback(p, preset_changed);
	obs_properties_add_button2(layout, "apply_preset", T("ApplyPreset"), apply_selected, NULL);
	obs_properties_add_int_slider(layout, S_COUNT, T("Count"), 1, YEOCAM_MAX_TILES, 1);
	p = obs_properties_add_int(layout, S_COLUMNS, T("Columns"), 0, 16, 1);
	obs_property_set_long_description(p, T("Columns.Description"));
	p = obs_properties_add_int(layout, S_ROWS, T("Rows"), 0, 16, 1);
	obs_property_set_long_description(p, T("Rows.Description"));

	p = obs_properties_add_int_slider(layout, S_GAP, T("Gap"), 0, 400, 2);
	obs_property_int_set_suffix(p, " px");
	obs_properties_add_bool(layout, S_ZERO_SOLO, T("ZeroSolo"));
	p = obs_properties_add_list(layout, S_TRANSITION, T("Transition"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, T("Transition.Cut"), YEOCAM_CUT);
	obs_property_list_add_int(p, T("Transition.Slide"), YEOCAM_SLIDE);
	obs_property_list_add_int(p, T("Transition.Pop"), YEOCAM_POP);
	obs_property_list_add_int(p, T("Transition.Punch"), YEOCAM_PUNCH);
	p = obs_properties_add_int_slider(layout, S_DURATION, T("Duration"), 50, 1000, 10);
	obs_property_int_set_suffix(p, " ms");
	obs_properties_add_group(props, "layout_group", T("Layout"), OBS_GROUP_NORMAL, layout);

	obs_properties_t *appearance = obs_properties_create();
	p = obs_properties_add_list(appearance, S_FIT, T("Fit"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, T("Fit.Fill"), YEOCAM_FIT_FILL);
	obs_property_list_add_int(p, T("Fit.Fit"), YEOCAM_FIT_FIT);

	p = obs_properties_add_list(appearance, S_ANCHOR, T("Anchor"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, T("Anchor.TopLeft"), 0);
	obs_property_list_add_int(p, T("Anchor.Top"), 1);
	obs_property_list_add_int(p, T("Anchor.TopRight"), 2);
	obs_property_list_add_int(p, T("Anchor.Left"), 3);
	obs_property_list_add_int(p, T("Anchor.Center"), 4);
	obs_property_list_add_int(p, T("Anchor.Right"), 5);
	obs_property_list_add_int(p, T("Anchor.BottomLeft"), 6);
	obs_property_list_add_int(p, T("Anchor.Bottom"), 7);
	obs_property_list_add_int(p, T("Anchor.BottomRight"), 8);
	obs_property_list_add_int(p, T("Anchor.Custom"), YEOCAM_ANCHOR_CUSTOM);
	obs_property_set_long_description(p, T("Anchor.Description"));
	obs_property_set_modified_callback(p, anchor_modified);

	p = obs_properties_add_float_slider(appearance, S_FOCUS_X, T("FocusX"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");
	p = obs_properties_add_float_slider(appearance, S_FOCUS_Y, T("FocusY"), 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, "%");

	p = obs_properties_add_int_slider(appearance, S_ZOOM, T("Zoom"), 100, 400, 5);
	obs_property_int_set_suffix(p, "%");

	p = obs_properties_add_list(appearance, S_MIRROR, T("Mirror"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, T("Mirror.None"), YEOCAM_MIRROR_NONE);
	obs_property_list_add_int(p, T("Mirror.All"), YEOCAM_MIRROR_ALL);
	obs_property_list_add_int(p, T("Mirror.Alternate"), YEOCAM_MIRROR_ALTERNATE);

	obs_properties_add_color_alpha(appearance, S_BG_COLOR, T("BackgroundColor"));

	obs_properties_add_group(props, "appearance_group", T("Appearance"), OBS_GROUP_NORMAL, appearance);

	/* Layout sequence: what "Next layout" and beat sync step through. */
	obs_properties_t *seq = obs_properties_create();
	p = obs_properties_add_text(seq, S_SEQUENCE, T("Sequence"), OBS_TEXT_DEFAULT);
	obs_property_set_long_description(p, T("Sequence.Description"));
	obs_properties_add_button2(seq, "next_layout", T("Next"), live_action, NULL);
	obs_properties_add_button2(seq, "reset_layout", T("Reset"), live_action, NULL);
	obs_properties_add_button2(seq, "test_beat", T("TestBeat"), live_action, NULL);
	obs_properties_add_bool(seq, S_SEQ_FLIP, T("SequenceFlip"));
	obs_properties_add_group(props, "sequence_group", T("SequenceGroup"), OBS_GROUP_NORMAL, seq);

	/* Beat sync: the checkbox on the group is the S_BEAT_SYNC setting. */
	obs_properties_t *beat = obs_properties_create();
	p = obs_properties_add_list(beat, S_AUDIO, T("AudioSource"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, T("Source.None"), "");
	obs_enum_sources(add_audio_source, p);
	obs_property_set_long_description(p, T("AudioSource.Description"));
	p = obs_properties_add_int_slider(beat, S_SENSITIVITY, T("Sensitivity"), 0, 100, 1);
	obs_property_set_long_description(p, T("Sensitivity.Description"));
	p = obs_properties_add_int(beat, S_BEATS_PER_STEP, T("BeatsPerStep"), 1, 64, 1);
	obs_property_set_long_description(p, T("BeatsPerStep.Description"));
	p = obs_properties_add_int(beat, S_MIN_INTERVAL, T("MinInterval"), 100, 2000, 10);
	obs_property_int_set_suffix(p, " ms");
	obs_property_set_long_description(p, T("MinInterval.Description"));
	p = obs_properties_add_int(beat, S_SILENCE_RESET, T("SilenceReset"), 0, 30000, 100);
	obs_property_int_set_suffix(p, " ms");
	obs_property_set_long_description(p, T("SilenceReset.Description"));
	obs_properties_add_group(props, S_BEAT_SYNC, T("BeatSync"), OBS_GROUP_CHECKABLE, beat);

	obs_properties_t *advanced = obs_properties_create();
	p = obs_properties_add_int(advanced, S_WIDTH, T("Width"), 0, 8192, 1);
	obs_property_set_long_description(p, T("Size.Description"));
	p = obs_properties_add_int(advanced, S_HEIGHT, T("Height"), 0, 8192, 1);
	obs_property_set_long_description(p, T("Size.Description"));

	obs_properties_add_group(props, "advanced_group", T("Advanced"), OBS_GROUP_NORMAL, advanced);
	obs_property_set_modified_callback(obs_properties_get(props, S_COLUMNS), layout_modified);
	obs_property_set_modified_callback(obs_properties_get(props, S_TRANSITION), layout_modified);
	return props;
}

/* ------------------------------------------------------------------------- */
/* Remote actions (hotkeys, obs-websocket)                                   */

bool yeocam_grid_is_grid(obs_source_t *source)
{
	const char *id = obs_source_get_unversioned_id(source);
	return id && strcmp(id, YEOCAM_GRID_ID) == 0;
}

static long long apply_int(obs_source_t *grid, const char *key, long long value)
{
	obs_data_t *delta = obs_data_create();
	obs_data_set_int(delta, key, value);
	obs_source_update(grid, delta);
	obs_data_release(delta);
	return value;
}

static long long get_int(obs_source_t *grid, const char *key)
{
	obs_data_t *settings = obs_source_get_settings(grid);
	long long v = obs_data_get_int(settings, key);
	obs_data_release(settings);
	return v;
}

long long yeocam_grid_set_count(obs_source_t *grid, long long count)
{
	if (count < 1)
		count = 1;
	if (count > YEOCAM_MAX_TILES)
		count = YEOCAM_MAX_TILES;
	return apply_int(grid, S_COUNT, count);
}

long long yeocam_grid_adjust_count(obs_source_t *grid, long long delta)
{
	return yeocam_grid_set_count(grid, get_int(grid, S_COUNT) + delta);
}

long long yeocam_grid_cycle_fit(obs_source_t *grid)
{
	long long fit = get_int(grid, S_FIT) == YEOCAM_FIT_FILL ? YEOCAM_FIT_FIT : YEOCAM_FIT_FILL;
	return apply_int(grid, S_FIT, fit);
}

long long yeocam_grid_set_anchor(obs_source_t *grid, long long anchor)
{
	if (anchor < 0 || anchor > YEOCAM_ANCHOR_CUSTOM)
		anchor = YEOCAM_ANCHOR_CENTER;
	return apply_int(grid, S_ANCHOR, anchor);
}

long long yeocam_grid_cycle_anchor(obs_source_t *grid)
{
	long long anchor = get_int(grid, S_ANCHOR);
	anchor = (anchor >= YEOCAM_ANCHOR_CUSTOM - 1 || anchor < 0) ? 0 : anchor + 1;
	return yeocam_grid_set_anchor(grid, anchor);
}

static struct yeocam_grid *grid_data(obs_source_t *grid)
{
	return yeocam_grid_is_grid(grid) ? obs_obj_get_data(grid) : NULL;
}

void yeocam_grid_next_layout(obs_source_t *grid)
{
	struct yeocam_grid *g = grid_data(grid);
	if (g)
		os_atomic_inc_long(&g->manual_steps);
}

void yeocam_grid_reset_layout(obs_source_t *grid)
{
	struct yeocam_grid *g = grid_data(grid);
	if (g)
		os_atomic_store_bool(&g->reset_requested, true);
}

bool yeocam_grid_beat_sync_enabled(obs_source_t *grid)
{
	obs_data_t *settings = obs_source_get_settings(grid);
	bool on = obs_data_get_bool(settings, S_BEAT_SYNC);
	obs_data_release(settings);
	return on;
}

bool yeocam_grid_set_beat_sync(obs_source_t *grid, bool enabled)
{
	obs_data_t *delta = obs_data_create();
	obs_data_set_bool(delta, S_BEAT_SYNC, enabled);
	obs_source_update(grid, delta);
	obs_data_release(delta);
	if (!enabled)
		yeocam_grid_reset_layout(grid);
	return enabled;
}

bool yeocam_grid_toggle_beat_sync(obs_source_t *grid)
{
	return yeocam_grid_set_beat_sync(grid, !yeocam_grid_beat_sync_enabled(grid));
}

long long yeocam_grid_live_count(obs_source_t *grid)
{
	struct yeocam_grid *g = grid_data(grid);
	return g ? os_atomic_load_long(&g->live_count) : 0;
}

long long yeocam_grid_sequence_index(obs_source_t *grid)
{
	struct yeocam_grid *g = grid_data(grid);
	return g ? os_atomic_load_long(&g->live_index) : -1;
}

void yeocam_grid_test_beat(obs_source_t *grid)
{
	struct yeocam_grid *g = grid_data(grid);
	if (g) {
		const int64_t now = now_ms();
		set_time(&g->last_test_ms, now);
		set_time(&g->last_sound_ms, now);
		os_atomic_inc_long(&g->test_beats);
	}
}

static void layout_size(uint32_t width, uint32_t height, uint32_t *w, uint32_t *h)
{
	struct obs_video_info ovi;
	if ((!width || !height) && !obs_get_video_info(&ovi)) {
		ovi.base_width = 1920;
		ovi.base_height = 1080;
	}
	*w = width ? width : ovi.base_width;
	*h = height ? height : ovi.base_height;
}

/* Report all affected layouts together so the dock stays still on each beat.
 * Checking when the dock polls also covers canvas resizes and hidden grids. */
static bool gap_limited(const struct yeocam_cfg *cfg)
{
	if (!cfg->gap)
		return false;
	uint32_t w, h;
	layout_size(cfg->width, cfg->height, &w, &h);
	struct yeocam_layout_params p = {.out_w = (float)w,
					 .out_h = (float)h,
					 .gap = cfg->gap,
					 .count = cfg->count,
					 .columns = cfg->columns,
					 .rows = cfg->rows};
	if (!(cfg->zero_solo && cfg->count == 1) && yeocam_safe_gap(&p) < cfg->gap)
		return true;
	for (uint32_t i = 0; i < cfg->sequence.length; ++i) {
		const struct yeocam_step *step = &cfg->sequence.steps[i];
		p.count = step->count;
		p.columns = step->columns ? step->columns : cfg->columns;
		p.rows = step->columns ? 0 : cfg->rows;
		if (yeocam_safe_gap(&p) < cfg->gap)
			return true;
	}
	return false;
}

void yeocam_grid_status(obs_source_t *grid, struct yeocam_status *s)
{
	struct yeocam_grid *g = grid_data(grid);
	*s = (struct yeocam_status){0};
	if (!g)
		return;
	pthread_mutex_lock(&g->lock);
	s->length = g->live_length;
	s->count = os_atomic_load_long(&g->live_count);
	s->index = os_atomic_load_long(&g->live_index);
	const struct yeocam_cfg cfg = g->cfg;
	pthread_mutex_unlock(&g->lock);
	s->invalid_sequence = cfg.invalid_sequence;
	const bool enabled = cfg.beat_sync;
	const int64_t ago = elapsed_ms(&g->last_beat_ms);
	s->pulse = (enabled && ago < 150) || elapsed_ms(&g->last_test_ms) < 150;
	s->bpm = enabled && ago < 2000 ? os_atomic_load_long(&g->bpm) : 0;
	s->gap_limited = gap_limited(&cfg);
	obs_source_t *target = get_target(g);
	s->video_missing = !target || obs_source_removed(target);
	s->video_inactive = !s->video_missing && (!obs_source_get_width(target) || !obs_source_get_height(target));
	obs_source_release(target);
	if (enabled) {
		pthread_mutex_lock(&g->audio_lock);
		obs_source_t *audio = obs_weak_source_get_source(g->audio);
		pthread_mutex_unlock(&g->audio_lock);
		s->audio_missing = !audio || obs_source_removed(audio);
		s->muted = audio && obs_source_muted(audio);
		obs_source_release(audio);
	}
}

static void hk_next_layout(void *data, obs_hotkey_id id, obs_hotkey_t *hotkey, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hotkey);
	if (pressed)
		yeocam_grid_next_layout(((struct yeocam_grid *)data)->self);
}

static void hk_reset_layout(void *data, obs_hotkey_id id, obs_hotkey_t *hotkey, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hotkey);
	if (pressed)
		yeocam_grid_reset_layout(((struct yeocam_grid *)data)->self);
}

static void hk_beat_sync(void *data, obs_hotkey_id id, obs_hotkey_t *hotkey, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hotkey);
	if (pressed)
		yeocam_grid_toggle_beat_sync(((struct yeocam_grid *)data)->self);
}

static void hk_add(void *data, obs_hotkey_id id, obs_hotkey_t *hotkey, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hotkey);
	if (pressed)
		yeocam_grid_adjust_count(((struct yeocam_grid *)data)->self, 1);
}

static void hk_remove(void *data, obs_hotkey_id id, obs_hotkey_t *hotkey, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hotkey);
	if (pressed)
		yeocam_grid_adjust_count(((struct yeocam_grid *)data)->self, -1);
}

static void hk_fit(void *data, obs_hotkey_id id, obs_hotkey_t *hotkey, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hotkey);
	if (pressed)
		yeocam_grid_cycle_fit(((struct yeocam_grid *)data)->self);
}

static void hk_anchor(void *data, obs_hotkey_id id, obs_hotkey_t *hotkey, bool pressed)
{
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(hotkey);
	if (pressed)
		yeocam_grid_cycle_anchor(((struct yeocam_grid *)data)->self);
}

/* ------------------------------------------------------------------------- */
/* Lifecycle                                                                 */

static const char *yeocam_get_name(void *type_data)
{
	UNUSED_PARAMETER(type_data);
	return T("YeocamGrid");
}

static void *yeocam_create(obs_data_t *settings, obs_source_t *source)
{
	struct yeocam_grid *g = bzalloc(sizeof(*g));
	g->self = source;
	g->tex_space = GS_CS_SRGB;
	pthread_mutex_init(&g->lock, NULL);
	pthread_mutex_init(&g->target_lock, NULL);
	pthread_mutex_init(&g->audio_lock, NULL);
	g->playback.index = -1;
	g->frame = 1;
	g->live_index = -1;

	signal_handler_connect(obs_get_signal_handler(), "source_rename", on_source_rename, g);

	g->hk_add = obs_hotkey_register_source(source, "YeocamGrid.AddTile", T("Hotkey.AddTile"), hk_add, g);
	g->hk_remove =
		obs_hotkey_register_source(source, "YeocamGrid.RemoveTile", T("Hotkey.RemoveTile"), hk_remove, g);
	g->hk_fit = obs_hotkey_register_source(source, "YeocamGrid.ToggleFit", T("Hotkey.ToggleFit"), hk_fit, g);
	g->hk_anchor =
		obs_hotkey_register_source(source, "YeocamGrid.NextAnchor", T("Hotkey.NextAnchor"), hk_anchor, g);
	g->hk_next_layout =
		obs_hotkey_register_source(source, "YeocamGrid.NextLayout", T("Hotkey.NextLayout"), hk_next_layout, g);
	g->hk_reset_layout = obs_hotkey_register_source(source, "YeocamGrid.ResetLayout", T("Hotkey.ResetLayout"),
							hk_reset_layout, g);
	g->hk_beat_sync = obs_hotkey_register_source(source, "YeocamGrid.ToggleBeatSync", T("Hotkey.ToggleBeatSync"),
						     hk_beat_sync, g);

	yeocam_update(g, settings);
	g->live_count = (long)g->cfg.count;
	g->live_length = g->cfg.sequence.length;
	return g;
}

static void yeocam_destroy(void *data)
{
	struct yeocam_grid *g = data;

	signal_handler_disconnect(obs_get_signal_handler(), "source_rename", on_source_rename, g);

	set_audio(g, NULL);

	obs_source_t *target = get_target(g);
	if (target) {
		obs_source_remove_active_child(g->self, target);
		obs_source_release(target);
	}

	obs_enter_graphics();
	gs_vertexbuffer_destroy(g->vertices);
	gs_texrender_destroy(g->texrender);
	obs_leave_graphics();

	obs_weak_source_release(g->target);
	bfree(g->target_name);
	bfree(g->audio_name);
	pthread_mutex_destroy(&g->lock);
	pthread_mutex_destroy(&g->target_lock);
	pthread_mutex_destroy(&g->audio_lock);
	bfree(g);
}

static void output_size(struct yeocam_grid *g, uint32_t *w, uint32_t *h)
{
	pthread_mutex_lock(&g->lock);
	const uint32_t width = g->cfg.width, height = g->cfg.height;
	pthread_mutex_unlock(&g->lock);
	layout_size(width, height, w, h);
}

static uint32_t yeocam_get_width(void *data)
{
	uint32_t w, h;
	output_size(data, &w, &h);
	return w;
}

static uint32_t yeocam_get_height(void *data)
{
	uint32_t w, h;
	output_size(data, &w, &h);
	return h;
}

/* Advances the layout sequence from beats and manual steps. Graphics thread. */
static void step_sequence(struct yeocam_grid *g, float seconds)
{
	const long pending = os_atomic_set_long(&g->beats_pending, 0);
	const long tests = os_atomic_set_long(&g->test_beats, 0);
	const long manual = os_atomic_set_long(&g->manual_steps, 0);
	const bool reset = os_atomic_set_bool(&g->reset_requested, false);
	pthread_mutex_lock(&g->lock);
	const struct yeocam_cfg *cfg = &g->cfg;
	g->frame++;
	const uint32_t beats = (uint32_t)(tests + (cfg->beat_sync ? pending : 0));
	const bool silent = cfg->beat_sync && cfg->silence_reset_ms > 0 &&
			    elapsed_ms(&g->last_sound_ms) > cfg->silence_reset_ms;
	const int old = g->playback.index;
	const uint32_t taken = g->playback.taken;
	yeocam_advance(&g->playback, cfg->sequence.length, cfg->beats_per_step, beats, (uint32_t)manual, reset, silent);
	const int index = g->playback.index;
	const long count = index < 0 ? (long)cfg->count : (long)cfg->sequence.steps[index].count;
	g->start_animation = old != index || taken != g->playback.taken ||
			     (!reset && beats && cfg->transition == YEOCAM_PUNCH);
	if (g->animating && g->layout_frame == g->frame - 1)
		g->elapsed += seconds;
	g->live_length = cfg->sequence.length;
	os_atomic_store_long(&g->live_index, index);
	os_atomic_store_long(&g->live_count, count);
	pthread_mutex_unlock(&g->lock);
}

static void yeocam_tick(void *data, float seconds)
{
	struct yeocam_grid *g = data;

	step_sequence(g, seconds);

	/* Retry resolving sources that did not exist yet (load order) or were
	 * removed and re-added under the same name. */
	g->resolve_timer += seconds;
	if (g->resolve_timer < RESOLVE_INTERVAL_SEC)
		return;
	g->resolve_timer = 0.0f;

	pthread_mutex_lock(&g->lock);
	char *name = g->target_name && *g->target_name ? bstrdup(g->target_name) : NULL;
	char *audio = g->cfg.beat_sync && g->audio_name && *g->audio_name ? bstrdup(g->audio_name) : NULL;
	pthread_mutex_unlock(&g->lock);

	obs_source_t *target = get_target(g);
	if (name && (!target || obs_source_removed(target)))
		set_target(g, name);
	obs_source_release(target);

	if (audio && !audio_attached(g))
		set_audio(g, audio);

	bfree(name);
	bfree(audio);
}

static void yeocam_enum_active(void *data, obs_source_enum_proc_t enum_callback, void *param)
{
	struct yeocam_grid *g = data;
	obs_source_t *target = get_target(g);
	if (target) {
		enum_callback(g->self, target, param);
		obs_source_release(target);
	}
}

/* ------------------------------------------------------------------------- */
/* Rendering                                                                 */

static const enum gs_color_space preferred_spaces[] = {
	GS_CS_SRGB,
	GS_CS_SRGB_16F,
	GS_CS_709_EXTENDED,
};

static enum gs_color_space yeocam_get_color_space(void *data, size_t count, const enum gs_color_space *preferred)
{
	UNUSED_PARAMETER(count);
	UNUSED_PARAMETER(preferred);

	struct yeocam_grid *g = data;
	enum gs_color_space space = GS_CS_SRGB;
	obs_source_t *target = get_target(g);
	if (target) {
		space = obs_source_get_color_space(target, OBS_COUNTOF(preferred_spaces), preferred_spaces);
		obs_source_release(target);
	}
	return space;
}

/* Picks the default.effect technique that converts from the texture's colour
 * space to the current render target's, matching libobs' own conversions. */
static const char *draw_technique(enum gs_color_space current, enum gs_color_space source, float *multiplier)
{
	*multiplier = 1.0f;

	switch (source) {
	case GS_CS_SRGB:
	case GS_CS_SRGB_16F:
		if (current == GS_CS_709_SCRGB) {
			*multiplier = obs_get_video_sdr_white_level() / 80.0f;
			return "DrawMultiply";
		}
		break;
	case GS_CS_709_EXTENDED:
		if (current == GS_CS_SRGB || current == GS_CS_SRGB_16F)
			return "DrawTonemap";
		if (current == GS_CS_709_SCRGB) {
			*multiplier = obs_get_video_sdr_white_level() / 80.0f;
			return "DrawMultiply";
		}
		break;
	case GS_CS_709_SCRGB:
		if (current == GS_CS_SRGB || current == GS_CS_SRGB_16F) {
			*multiplier = 80.0f / obs_get_video_sdr_white_level();
			return "DrawMultiplyTonemap";
		}
		if (current == GS_CS_709_EXTENDED) {
			*multiplier = 80.0f / obs_get_video_sdr_white_level();
			return "DrawMultiply";
		}
		break;
	}

	return "Draw";
}

static bool render_target_texture(struct yeocam_grid *g, obs_source_t *target, uint32_t sw, uint32_t sh)
{
	const enum gs_color_space space =
		obs_source_get_color_space(target, OBS_COUNTOF(preferred_spaces), preferred_spaces);
	const enum gs_color_format format = gs_get_format_from_space(space);

	if (!g->texrender || gs_texrender_get_format(g->texrender) != format) {
		gs_texrender_destroy(g->texrender);
		g->texrender = gs_texrender_create(format, GS_ZS_NONE);
	}

	gs_texrender_reset(g->texrender);
	if (gs_texrender_begin_with_color_space(g->texrender, sw, sh, space)) {
		struct vec4 clear_color;
		vec4_zero(&clear_color);
		gs_clear(GS_CLEAR_COLOR, &clear_color, 0.0f, 0);
		gs_ortho(0.0f, (float)sw, 0.0f, (float)sh, -100.0f, 100.0f);

		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);

		g->rendering = true;
		obs_source_video_render(target);
		g->rendering = false;

		gs_blend_state_pop();
		gs_texrender_end(g->texrender);
		g->tex_space = space;
		return true;
	}
	return false;
}

static void draw_background(uint32_t color, uint32_t w, uint32_t h)
{
	if ((color >> 24) == 0)
		return;

	gs_effect_t *solid = obs_get_base_effect(OBS_EFFECT_SOLID);
	gs_eparam_t *param = gs_effect_get_param_by_name(solid, "color");

	struct vec4 c;
	vec4_from_rgba_srgb(&c, color);
	gs_effect_set_vec4(param, &c);

	while (gs_effect_loop(solid, "Solid"))
		gs_draw_sprite(NULL, 0, w, h);
}

static void upload_tiles(struct yeocam_grid *g, const struct yeocam_tile *tiles, uint32_t count, float sw, float sh)
{
	if (!g->vertices) {
		struct gs_vb_data *data = gs_vbdata_create();
		data->num = YEOCAM_MAX_TILES * 6;
		data->points = bzalloc(data->num * sizeof(struct vec3));
		data->num_tex = 1;
		data->tvarray = bzalloc(sizeof(struct gs_tvertarray));
		data->tvarray->width = 2;
		data->tvarray->array = bzalloc(data->num * sizeof(struct vec2));
		g->vertices = gs_vertexbuffer_create(data, GS_DYNAMIC);
		if (!g->vertices)
			return;
	}
	struct gs_vb_data *data = gs_vertexbuffer_get_data(g->vertices);
	struct vec2 *uv = data->tvarray->array;
	static const uint8_t corners[] = {0, 1, 2, 2, 1, 3};
	for (uint32_t i = 0; i < count; i++) {
		const struct yeocam_tile *t = &tiles[i];
		for (uint32_t j = 0; j < 6; j++) {
			const bool right = (corners[j] & 1) != 0;
			const bool bottom = (corners[j] & 2) != 0;
			const uint32_t v = 6 * i + j;
			vec3_set(&data->points[v], t->x + (right ? t->w : 0), t->y + (bottom ? t->h : 0), 0);
			vec2_set(&uv[v], (float)(t->sx + (right != t->mirrored ? t->sw : 0)) / sw,
				 (float)(t->sy + (bottom ? t->sh : 0)) / sh);
		}
	}
	gs_vertexbuffer_flush(g->vertices);
}

static bool update_tiles(struct yeocam_grid *g, const struct yeocam_layout_params *lp, const struct yeocam_cfg *cfg)
{
	const struct yeocam_layout_params *old = &g->last_layout;
	const bool resized = old->src_w != lp->src_w || old->src_h != lp->src_h || old->out_w != lp->out_w ||
			     old->out_h != lp->out_h;
	const bool shape = old->count != lp->count || old->columns != lp->columns || old->rows != lp->rows;
	const bool changed = resized || shape || old->gap != lp->gap || old->zoom != lp->zoom ||
			     old->mirror != lp->mirror || old->fit != lp->fit || old->focus_x != lp->focus_x ||
			     old->focus_y != lp->focus_y;
	const bool was_animating = g->animating;
	if (resized || cfg->transition == YEOCAM_CUT) {
		g->animating = false;
	} else if (shape || g->start_animation) {
		g->previous_count = g->tile_count;
		memcpy(g->previous, g->tiles, g->tile_count * sizeof(*g->tiles));
		g->elapsed = 0;
		g->animating = true;
	}
	g->start_animation = false;
	if (!changed && !g->animating && !was_animating)
		return false;
	g->last_layout = *lp;
	g->tile_count = yeocam_layout_compute(lp, g->tiles);
	if (g->animating && g->elapsed < cfg->duration) {
		g->tile_count = yeocam_animate(g->tiles, g->tile_count, g->previous, g->previous_count, cfg->transition,
					       g->elapsed / cfg->duration);
	} else {
		g->animating = false;
		g->previous_count = 0;
	}
	return true;
}

static void yeocam_render(void *data, gs_effect_t *unused)
{
	UNUSED_PARAMETER(unused);
	struct yeocam_grid *g = data;

	if (g->rendering)
		return;

	pthread_mutex_lock(&g->lock);
	obs_source_t *target = obs_weak_source_get_source(g->target);
	struct yeocam_cfg cfg = g->cfg;
	const struct yeocam_playback playback = g->playback;
	const uint64_t frame = g->frame;
	pthread_mutex_unlock(&g->lock);
	if (!target || obs_source_removed(target)) {
		obs_source_release(target);
		return;
	}

	const uint32_t sw = obs_source_get_width(target);
	const uint32_t sh = obs_source_get_height(target);
	if (!sw || !sh) {
		obs_source_release(target);
		return;
	}

	uint32_t ow, oh;
	layout_size(cfg.width, cfg.height, &ow, &oh);

	const int index = playback.index;
	if (index >= 0 && (uint32_t)index < cfg.sequence.length) {
		const struct yeocam_step *step = &cfg.sequence.steps[index];
		cfg.count = step->count;
		if (step->columns) {
			cfg.columns = step->columns;
			cfg.rows = 0;
		}
		if (step->zoom)
			cfg.zoom = (float)step->zoom / 100.0f;
		if (step->mirror >= 0)
			cfg.mirror = (enum yeocam_mirror)step->mirror;
		else if (cfg.seq_flip && (playback.taken % 2) == 1)
			cfg.mirror = cfg.mirror == YEOCAM_MIRROR_NONE ? YEOCAM_MIRROR_ALTERNATE : YEOCAM_MIRROR_NONE;
	} else if (cfg.count == 1 && cfg.zero_solo) {
		cfg.gap = 0;
	}

	const struct yeocam_layout_params lp = {
		.count = cfg.count,
		.columns = cfg.columns,
		.rows = cfg.rows,
		.gap = cfg.gap,
		.out_w = (float)ow,
		.out_h = (float)oh,
		.src_w = (float)sw,
		.src_h = (float)sh,
		.fit = cfg.fit,
		.focus_x = cfg.focus_x,
		.focus_y = cfg.focus_y,
		.zoom = cfg.zoom,
		.mirror = cfg.mirror,
	};
	/* A screenshot can hold the graphics context while the video thread ticks.
	 * Reuse this frame's live tiles or draw a private, static snapshot. */
	const bool live = obs_in_task_thread(OBS_TASK_GRAPHICS);
	if (live) {
		if (frame - g->layout_frame > 1) {
			g->last_layout = (struct yeocam_layout_params){0};
			g->animating = false;
			g->tile_count = 0;
		}
		g->layout_frame = frame;
		if (update_tiles(g, &lp, &cfg))
			g->vertices_dirty = true;
	}
	const bool snapshot = g->layout_frame != frame;
	uint32_t count = g->tile_count;
	if (snapshot) {
		struct yeocam_tile tiles[YEOCAM_MAX_TILES];
		count = yeocam_layout_compute(&lp, tiles);
		if (count)
			upload_tiles(g, tiles, count, lp.src_w, lp.src_h);
		g->vertices_dirty = true;
	}
	if (!count) {
		obs_source_release(target);
		return;
	}
	if (live && !g->animating && cfg.count == 1 && !cfg.gap && cfg.zoom == 1.0f &&
	    cfg.mirror == YEOCAM_MIRROR_NONE && !(cfg.bg_color >> 24) && sw == ow && sh == oh &&
	    gs_get_color_space() ==
		    obs_source_get_color_space(target, OBS_COUNTOF(preferred_spaces), preferred_spaces)) {
		g->rendering = true;
		obs_source_video_render(target);
		g->rendering = false;
		obs_source_release(target);
		return;
	}

	if (!snapshot && (g->vertices_dirty || !g->vertices)) {
		upload_tiles(g, g->tiles, count, lp.src_w, lp.src_h);
		g->vertices_dirty = false;
	}
	if (g->texture_frame != frame && render_target_texture(g, target, sw, sh))
		g->texture_frame = frame;
	obs_source_release(target);
	if (g->texture_frame != frame || !g->vertices)
		return;
	gs_texture_t *tex = gs_texrender_get_texture(g->texrender);
	if (!tex)
		return;

	const bool previous_srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);

	draw_background(cfg.bg_color, ow, oh);

	float multiplier;
	const char *tech = draw_technique(gs_get_color_space(), g->tex_space, &multiplier);

	gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	gs_effect_set_texture_srgb(gs_effect_get_param_by_name(effect, "image"), tex);
	gs_effect_set_float(gs_effect_get_param_by_name(effect, "multiplier"), multiplier);

	gs_load_vertexbuffer(g->vertices);
	gs_load_indexbuffer(NULL);
	while (gs_effect_loop(effect, tech))
		gs_draw(GS_TRIS, 0, count * 6);
	gs_load_vertexbuffer(NULL);

	gs_enable_framebuffer_srgb(previous_srgb);
}

struct obs_source_info yeocam_grid_info = {
	.id = YEOCAM_GRID_ID,
	.type = OBS_SOURCE_TYPE_INPUT,
	.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB,
	.icon_type = OBS_ICON_TYPE_CAMERA,
	.get_name = yeocam_get_name,
	.create = yeocam_create,
	.destroy = yeocam_destroy,
	.update = yeocam_update,
	.get_defaults = yeocam_defaults,
	.get_properties = yeocam_properties,
	.get_width = yeocam_get_width,
	.get_height = yeocam_get_height,
	.video_tick = yeocam_tick,
	.video_render = yeocam_render,
	.enum_active_sources = yeocam_enum_active,
	.video_get_color_space = yeocam_get_color_space,
};

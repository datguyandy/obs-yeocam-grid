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

#include "yeocam-beat.h"

#include <math.h>
#include <string.h>

#define LOWPASS_HZ 150.0f
#define WINDOW_SEC (1.0f / 23.0f)    /* ~43 ms: long enough that noise doesn't look like kicks */
#define ONSET_WINDOWS 4              /* compare against the ~170 ms just before */
#define MIN_HISTORY ONSET_WINDOWS
#define SOUND_FLOOR_POWER 1.0e-5f    /* ~-50 dBFS mean power: below this is "silence" */
#define BEAT_FLOOR_POWER 2.0e-6f     /* bass window must be at least this loud to count */

void yeocam_beat_init(struct yeocam_beat *b, uint32_t sample_rate)
{
	memset(b, 0, sizeof(*b));
	b->sample_rate = sample_rate > 0 ? (float)sample_rate : 48000.0f;
	b->lp_alpha = 1.0f - expf(-2.0f * 3.14159265f * LOWPASS_HZ / b->sample_rate);
	b->win_size = (uint32_t)(b->sample_rate * WINDOW_SEC);
	if (b->win_size < 64)
		b->win_size = 64;
	b->last_beat_time = -1000.0;
	b->last_sound_time = -1000.0;
	yeocam_beat_set_params(b, 60, 250);
}

void yeocam_beat_set_params(struct yeocam_beat *b, int sensitivity, int min_interval_ms)
{
	if (sensitivity < 0)
		sensitivity = 0;
	if (sensitivity > 100)
		sensitivity = 100;
	if (min_interval_ms < 50)
		min_interval_ms = 50;

	/* Required jump over the preceding ~170 ms: 0 -> 5x, 60 -> 2.9x, 100 -> 1.5x */
	b->threshold = 5.0f - (float)sensitivity * 0.035f;
	b->min_interval = (float)min_interval_ms / 1000.0f;
}

/* A rolling median filters isolated extra kicks and missed beats. Take the
 * reciprocal only after smoothing the inter-onset intervals. */
static void update_tempo(struct yeocam_beat *b)
{
	const double interval = b->time - b->last_beat_time;
	if (interval < 0.2 || interval > 1.5) {
		b->interval_count = b->interval_pos = 0;
		b->bpm = 0;
		return;
	}
	const uint32_t capacity = sizeof(b->intervals) / sizeof(b->intervals[0]);
	b->intervals[b->interval_pos] = interval;
	b->interval_pos = (b->interval_pos + 1) % capacity;
	if (b->interval_count < capacity)
		b->interval_count++;
	double sorted[5];
	for (uint32_t i = 0; i < b->interval_count; i++) {
		uint32_t j = i;
		while (j && sorted[j - 1] > b->intervals[i]) {
			sorted[j] = sorted[j - 1];
			j--;
		}
		sorted[j] = b->intervals[i];
	}
	const uint32_t n = b->interval_count;
	const double median = (sorted[(n - 1) / 2] + sorted[n / 2]) / 2.0;
	double total = 0;
	uint32_t kept = 0;
	for (uint32_t i = 0; i < n; i++) {
		if (fabs(sorted[i] - median) <= median * 0.25) {
			total += sorted[i];
			kept++;
		}
	}
	b->bpm = 60.0 / (kept ? total / kept : median);
}

static bool end_window(struct yeocam_beat *b, bool detect)
{
	const float n = (float)b->win_frames;
	const float energy = b->win_bass / n;
	const float full = b->win_full / n;
	bool beat = false;

	if (detect && full > SOUND_FLOOR_POWER)
		b->last_sound_time = b->time;

	if (detect && b->history_count >= MIN_HISTORY) {
		/* Onset: bass energy jumps well above the trough just before it. */
		float sum = 0.0f;
		for (uint32_t i = 0; i < ONSET_WINDOWS; i++)
			sum += b->history[i];
		const float before = sum / (float)ONSET_WINDOWS;

		if (energy > BEAT_FLOOR_POWER && energy > before * b->threshold && energy > b->prev_energy &&
		    b->time - b->last_beat_time >= b->min_interval) {
			update_tempo(b);
			beat = true;
			b->last_beat_time = b->time;
		}
	}

	b->history[b->history_pos] = energy;
	b->history_pos = (b->history_pos + 1) % ONSET_WINDOWS;
	if (b->history_count < ONSET_WINDOWS)
		b->history_count++;

	b->prev_energy = energy;
	b->win_bass = 0.0f;
	b->win_full = 0.0f;
	b->win_frames = 0;
	return beat;
}

uint32_t yeocam_beat_process(struct yeocam_beat *b, const float *const *channels, uint32_t num_channels,
			     uint32_t frames)
{
	if (num_channels == 0 || !channels || !channels[0])
		return 0;
	if (num_channels > 2)
		num_channels = 2; /* front left/right carry the music */
	if (num_channels == 2 && !channels[1])
		num_channels = 1;

	const float a = b->lp_alpha;
	const float scale = 1.0f / (float)num_channels;
	const double dt = 1.0 / b->sample_rate;
	uint32_t beats = 0;

	for (uint32_t i = 0; i < frames; i++) {
		float x = channels[0][i];
		if (num_channels == 2)
			x += channels[1][i];
		x *= scale;

		b->lp1 += a * (x - b->lp1);
		b->lp2 += a * (b->lp1 - b->lp2);

		b->win_bass += b->lp2 * b->lp2;
		b->win_full += x * x;
		b->time += dt;

		if (++b->win_frames >= b->win_size && end_window(b, true))
			beats++;
	}

	return beats;
}

void yeocam_beat_skip(struct yeocam_beat *b, uint32_t frames)
{
	/* Drop any partial onset on mute. Its energy must not advance tempo or
	 * suppress the first audible kick after unmute. Retain the window clock. */
	if (!frames)
		return;
	b->lp1 = b->lp2 = b->win_bass = b->win_full = 0;
	while (frames) {
		const uint32_t left = b->win_size - b->win_frames;
		const uint32_t chunk = frames < left ? frames : left;
		b->time += (double)chunk / b->sample_rate;
		frames -= chunk;
		b->win_frames += chunk;
		if (b->win_frames == b->win_size)
			end_window(b, false);
	}
}

double yeocam_beat_seconds_since_sound(const struct yeocam_beat *b)
{
	return b->time - b->last_sound_time;
}

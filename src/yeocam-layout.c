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

#include "yeocam-layout.h"

#include <math.h>

static float clampf(float v, float lo, float hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static uint32_t to_px(float v, uint32_t max)
{
	if (v <= 0.0f)
		return 0;
	uint32_t r = (uint32_t)(v + 0.5f);
	return r > max ? max : r;
}

static void grid_shape(const struct yeocam_layout_params *p, uint32_t n, uint32_t *cols, uint32_t *rows)
{
	uint32_t c;

	if (p->columns > 0)
		c = p->columns;
	else if (p->rows > 0)
		c = (n + p->rows - 1) / p->rows;
	else
		c = (uint32_t)ceilf(sqrtf((float)n));

	if (c > n)
		c = n;
	if (c < 1)
		c = 1;

	*cols = c;
	*rows = (n + c - 1) / c;
}

float yeocam_safe_gap(const struct yeocam_layout_params *p)
{
	if (!p->count)
		return 0.0f;
	uint32_t cols, rows;
	grid_shape(p, p->count > YEOCAM_MAX_TILES ? YEOCAM_MAX_TILES : p->count, &cols, &rows);
	const float max_x = (p->out_w - (float)cols) / (float)(cols + 1);
	const float max_y = (p->out_h - (float)rows) / (float)(rows + 1);
	return fmaxf(0.0f, fminf(p->gap, floorf(fminf(max_x, max_y))));
}

uint32_t yeocam_layout_compute(const struct yeocam_layout_params *p, struct yeocam_tile *tiles)
{
	uint32_t n = p->count;
	if (n == 0 || p->src_w < 1.0f || p->src_h < 1.0f || p->out_w < 1.0f || p->out_h < 1.0f)
		return 0;
	if (n > YEOCAM_MAX_TILES)
		n = YEOCAM_MAX_TILES;

	uint32_t cols, rows;
	grid_shape(p, n, &cols, &rows);

	const float gap = yeocam_safe_gap(p);
	const float cell_w = (p->out_w - gap * (float)(cols + 1)) / (float)cols;
	const float cell_h = (p->out_h - gap * (float)(rows + 1)) / (float)rows;
	if (cell_w <= 0.0f || cell_h <= 0.0f)
		return 0;

	const float fx = clampf(p->focus_x, 0.0f, 1.0f);
	const float fy = clampf(p->focus_y, 0.0f, 1.0f);
	const float zoom = p->zoom < 1.0f ? 1.0f : p->zoom;
	const float src_aspect = p->src_w / p->src_h;
	const uint32_t src_w = (uint32_t)p->src_w;
	const uint32_t src_h = (uint32_t)p->src_h;

	/* Tile size and the source region it samples are the same for every tile. */
	float tile_w = cell_w, tile_h = cell_h;
	float reg_w, reg_h;

	if (p->fit == YEOCAM_FIT_FIT) {
		if (cell_w / cell_h > src_aspect)
			tile_w = cell_h * src_aspect;
		else
			tile_h = cell_w / src_aspect;
		reg_w = p->src_w;
		reg_h = p->src_h;
	} else {
		const float tile_aspect = cell_w / cell_h;
		if (src_aspect > tile_aspect) {
			reg_h = p->src_h;
			reg_w = p->src_h * tile_aspect;
		} else {
			reg_w = p->src_w;
			reg_h = p->src_w / tile_aspect;
		}
	}

	reg_w /= zoom;
	reg_h /= zoom;

	struct yeocam_tile proto = {0};
	proto.w = tile_w;
	proto.h = tile_h;
	proto.sw = to_px(fmaxf(1.0f, reg_w), src_w);
	proto.sh = to_px(fmaxf(1.0f, reg_h), src_h);
	proto.sx = to_px((p->src_w - (float)proto.sw) * fx, src_w - proto.sw);
	proto.sy = to_px((p->src_h - (float)proto.sh) * fy, src_h - proto.sh);

	/* In fit mode the focus point also aligns the letterboxed tile inside its cell. */
	const float inset_x = p->fit == YEOCAM_FIT_FIT ? (cell_w - tile_w) * fx : 0.0f;
	const float inset_y = p->fit == YEOCAM_FIT_FIT ? (cell_h - tile_h) * fy : 0.0f;

	for (uint32_t i = 0; i < n; i++) {
		const uint32_t r = i / cols;
		const uint32_t k = i % cols;
		const uint32_t in_row = (n - r * cols) < cols ? (n - r * cols) : cols;
		/* Centre an incomplete last row. */
		const float row_offset = (float)(cols - in_row) * (cell_w + gap) * 0.5f;

		struct yeocam_tile *t = &tiles[i];
		*t = proto;
		t->x = gap + row_offset + (float)k * (cell_w + gap) + inset_x;
		t->y = gap + (float)r * (cell_h + gap) + inset_y;
		t->mirrored = p->mirror == YEOCAM_MIRROR_ALL || (p->mirror == YEOCAM_MIRROR_ALTERNATE && (i % 2) == 1);
	}

	return n;
}

static void scale_tile(struct yeocam_tile *tile, float scale)
{
	tile->x += 0.5f * tile->w * (1.0f - scale);
	tile->y += 0.5f * tile->h * (1.0f - scale);
	tile->w *= scale;
	tile->h *= scale;
}

static void punch(struct yeocam_tile *t, float amount)
{
	/* Zoom inside the crop. The destination stays inside the source bounds. */
	const uint32_t dx = (uint32_t)((float)t->sw * amount);
	const uint32_t dy = (uint32_t)((float)t->sh * amount);
	t->sx += dx;
	t->sy += dy;
	t->sw -= 2 * dx;
	t->sh -= 2 * dy;
}

uint32_t yeocam_animate(struct yeocam_tile *tiles, uint32_t count, const struct yeocam_tile *from, uint32_t previous,
			enum yeocam_transition mode, float progress)
{
	if (progress >= 1.0f || mode == YEOCAM_CUT)
		return count;
	progress = fmaxf(0.0f, progress);
	const float remaining = 1.0f - progress;
	const float k = remaining * remaining * remaining;
	if (mode == YEOCAM_PUNCH) {
		for (uint32_t i = 0; i < count; i++)
			punch(&tiles[i], 0.055f * k);
		return count;
	}

	const float weight = mode == YEOCAM_SLIDE ? k : remaining * remaining;
	for (uint32_t i = 0; i < count; i++) {
		struct yeocam_tile *t = &tiles[i];
		if (i < previous) {
			const struct yeocam_tile *a = &from[i];
			t->x += (a->x - t->x) * weight;
			t->y += (a->y - t->y) * weight;
			t->w += (a->w - t->w) * weight;
			t->h += (a->h - t->h) * weight;
			t->sx = (uint32_t)((float)t->sx + ((float)a->sx - (float)t->sx) * weight + 0.5f);
			t->sy = (uint32_t)((float)t->sy + ((float)a->sy - (float)t->sy) * weight + 0.5f);
			t->sw = (uint32_t)((float)t->sw + ((float)a->sw - (float)t->sw) * weight + 0.5f);
			t->sh = (uint32_t)((float)t->sh + ((float)a->sh - (float)t->sh) * weight + 0.5f);
		} else {
			scale_tile(t, 1.0f - weight);
		}
		if (mode == YEOCAM_POP)
			punch(t, 0.24f * progress * remaining);
	}
	/* Retiring tiles remain drawable until the end of the transition. */
	for (uint32_t i = count; i < previous; i++) {
		tiles[i] = from[i];
		scale_tile(&tiles[i], weight);
	}
	return previous > count ? previous : count;
}

/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "yeocam-layout.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YEOCAM_MAX_SEQUENCE 16
#define YEOCAM_DEFAULT_SEQUENCE "2x1, 3x1, 2x2, 3x3"

struct yeocam_step {
	uint32_t count, columns; /* 0 columns inherits the grid shape */
	int zoom, mirror;        /* 0 zoom and -1 mirror inherit the grid */
};

struct yeocam_sequence {
	struct yeocam_step steps[YEOCAM_MAX_SEQUENCE];
	uint32_t length;
};

struct yeocam_playback {
	int index; /* -1 at rest */
	bool automatic;
	uint32_t accumulated, taken;
};

/* Returns false on invalid/truncated input. Retains usable steps for old scenes. */
bool yeocam_parse_sequence(const char *text, struct yeocam_sequence *seq);
/* Empty settings mean defaults. Preserve legacy count/column caps and warn. */
bool yeocam_load_sequence(const char *text, struct yeocam_sequence *seq);
void yeocam_advance(struct yeocam_playback *state, uint32_t length, uint32_t beats_per_step, uint32_t beats,
		    uint32_t manual, bool reset, bool silent);

#ifdef __cplusplus
}
#endif

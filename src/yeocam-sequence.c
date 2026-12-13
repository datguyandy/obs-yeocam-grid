/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "yeocam-sequence.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static const char *skip_space(const char *s)
{
	while (isspace((unsigned char)*s))
		s++;
	return s;
}

static size_t separator_size(const char *p)
{
	if (p[0] == '-' && p[1] == '>')
		return 2;
	if (strncmp(p, "\xe2\x86\x92", 3) == 0)
		return 3;
	const char c = *p;
	return c == ',' || c == ';' || c == '|' || c == '/' || c == '>' || isspace((unsigned char)c) ? 1 : 0;
}

static long read_number(const char **p)
{
	/* strtol also accepts whitespace and signs. A missing suffix must never
	 * consume the next space-separated layout. */
	if (!isdigit((unsigned char)**p))
		return -1;
	char *end;
	long value = strtol(*p, &end, 10);
	*p = end;
	return value;
}

static bool parse_sequence(const char *text, struct yeocam_sequence *seq, bool legacy_limits)
{
	*seq = (struct yeocam_sequence){0};
	bool valid = true;
	const char *p = text ? text : "";
	while (*p) {
		const size_t separator = separator_size(p);
		if (separator) {
			p += separator;
			continue;
		}
		if (seq->length == YEOCAM_MAX_SEQUENCE)
			return false;

		long count = read_number(&p);
		bool usable = count >= 1;
		struct yeocam_step step = {.mirror = -1};
		const char *x = skip_space(p);
		int size = (*x == 'x' || *x == 'X' || *x == '*') ? 1 : (strncmp(x, "\xc3\x97", 2) == 0 ? 2 : 0);
		if (size) {
			p = skip_space(x + size);
			long rows = read_number(&p);
			if (!usable || rows < 1) {
				usable = false;
			} else {
				/* Older scenes capped the product and columns independently.
				 * Check before multiplying, even for strtol overflow. */
				if (count > 16) {
					valid = false;
					usable = legacy_limits;
				}
				step.columns = count > 16 ? 16 : (uint32_t)count;
				count = rows > YEOCAM_MAX_TILES / count ? YEOCAM_MAX_TILES + 1 : count * rows;
			}
		} else if (*p == 'c') {
			/* A capped grid can have a partially filled last row. */
			p++;
			long columns = read_number(&p);
			if (columns < 1 || columns > 16 || columns > count)
				usable = false;
			else
				step.columns = (uint32_t)columns;
		}
		if (count > YEOCAM_MAX_TILES) {
			valid = false;
			usable = usable && legacy_limits;
			count = YEOCAM_MAX_TILES;
		}
		step.count = (uint32_t)count;
		if (*p == '@') {
			p++;
			long zoom = read_number(&p);
			if (zoom < 100 || zoom > 400)
				usable = false;
			else
				step.zoom = (int)zoom;
		}
		if (*p == 'm') {
			p++;
			long mirror = read_number(&p);
			if (mirror < 0 || mirror > 2)
				usable = false;
			else
				step.mirror = (int)mirror;
		}
		/* A bare dash is valid only between adjacent steps, never as a sign. */
		if (usable && *p == '-' && isdigit((unsigned char)p[1])) {
			p++;
		} else if (*p && !separator_size(p)) {
			usable = false;
			while (*p && !separator_size(p))
				p++;
		}
		if (usable)
			seq->steps[seq->length++] = step;
		else
			valid = false;
	}
	return valid && seq->length > 0;
}

bool yeocam_parse_sequence(const char *text, struct yeocam_sequence *seq)
{
	return parse_sequence(text, seq, false);
}

bool yeocam_load_sequence(const char *text, struct yeocam_sequence *seq)
{
	const bool empty = !text || !*skip_space(text);
	const bool valid = parse_sequence(empty ? YEOCAM_DEFAULT_SEQUENCE : text, seq, true);
	if (!seq->length)
		yeocam_parse_sequence(YEOCAM_DEFAULT_SEQUENCE, seq);
	return valid;
}

void yeocam_advance(struct yeocam_playback *state, uint32_t length, uint32_t beats_per_step, uint32_t beats,
		    uint32_t manual, bool reset, bool silent)
{
	if (reset || state->index >= (int)length || !length) {
		*state = (struct yeocam_playback){.index = -1};
		return;
	}

	if (!beats_per_step)
		beats_per_step = 1;
	if (silent && !beats) {
		state->accumulated = 0;
		if (state->automatic)
			*state = (struct yeocam_playback){.index = -1};
	}
	state->accumulated += beats;
	uint32_t steps = manual + state->accumulated / beats_per_step;
	state->accumulated %= beats_per_step;
	if (steps) {
		state->automatic = !manual;
		state->index = (int)(((uint32_t)(state->index + 1) + steps - 1) % length);
		state->taken += steps;
	}
}

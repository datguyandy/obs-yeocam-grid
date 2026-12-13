/* Standalone regression checks. Build with src/yeocam-sequence.c. */
#include "yeocam-sequence.h"

#include <stdio.h>

#define CHECK(test) do { if (!(test)) { printf("failed at %d: %s\n", __LINE__, #test); return 1; } } while (0)

int main(void)
{
	struct yeocam_sequence seq;
	CHECK(yeocam_parse_sequence("3x1, 3 x 1, 3\xc3\x97"
				    "1, 3*1, 3X1",
				    &seq));
	CHECK(seq.length == 5);
	for (unsigned i = 0; i < seq.length; ++i)
		CHECK(seq.steps[i].count == 3 && seq.steps[i].columns == 3);
	CHECK(yeocam_parse_sequence("4, 2x3@125m2, 9m0, 1@400", &seq));
	CHECK(seq.steps[0].columns == 0 && seq.steps[0].mirror == -1 && seq.steps[0].zoom == 0);
	CHECK(seq.steps[1].count == 6 && seq.steps[1].zoom == 125 && seq.steps[1].mirror == 2);
	CHECK(seq.steps[2].mirror == 0 && seq.steps[3].zoom == 400);
	CHECK(!yeocam_parse_sequence("9999999999999999x9999999999999999", &seq));
	CHECK(seq.length == 0);
	CHECK(!yeocam_parse_sequence("20x2, 9x8, 2x+3, +2, 2m-0, 65", &seq) && seq.length == 0);
	CHECK(!yeocam_load_sequence("100, 16x16, 20x2, 3x1, 20x0", &seq) && seq.length == 4);
	CHECK(seq.steps[0].count == 64 && !seq.steps[0].columns);
	CHECK(seq.steps[1].count == 64 && seq.steps[1].columns == 16);
	CHECK(seq.steps[2].count == 40 && seq.steps[2].columns == 16);
	CHECK(seq.steps[3].count == 3 && seq.steps[3].columns == 3);
	CHECK(!yeocam_load_sequence("999999999999999999999x999999999999999999999", &seq));
	CHECK(seq.length == 1 && seq.steps[0].count == 64 && seq.steps[0].columns == 16);
	CHECK(yeocam_parse_sequence("40c16@125m2", &seq) && seq.steps[0].count == 40 && seq.steps[0].columns == 16);
	CHECK(!yeocam_parse_sequence("3c0, 1c2, 40c17, 10c-1", &seq) && !seq.length);
	CHECK(!yeocam_parse_sequence("3m 2 3@ 4", &seq));
	CHECK(seq.length == 2 && seq.steps[0].count == 2 && seq.steps[1].count == 4);
	CHECK(yeocam_parse_sequence("1/2/4-5->6>7", &seq) && seq.length == 6);
	CHECK(yeocam_parse_sequence("2x1 -> 3x1 \xe2\x86\x92 2x2", &seq));
	CHECK(seq.length == 3 && seq.steps[0].count == 2 && seq.steps[1].count == 3 && seq.steps[2].count == 4);
	CHECK(yeocam_load_sequence("2x1\xe2\x86\x92"
				   "3x1->2x2",
				   &seq) &&
	      seq.length == 3);
	CHECK(!yeocam_parse_sequence("-1 -> 2m-0 -> 3", &seq) && seq.length == 1 && seq.steps[0].count == 3);
	CHECK(yeocam_parse_sequence("16x4@400m2", &seq) && seq.steps[0].count == 64);
	CHECK(!yeocam_parse_sequence(", , ;", &seq) && seq.length == 0);
	CHECK(yeocam_load_sequence("  ", &seq) && seq.length == 4);
	CHECK(!yeocam_load_sequence("garbage", &seq) && seq.length == 4);
	CHECK(!yeocam_parse_sequence("0, bad, 3x, -1, 4m3, 4@99, 2", &seq));
	CHECK(seq.length == 1 && seq.steps[0].count == 2);
	CHECK(!yeocam_parse_sequence("1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17", &seq));
	CHECK(seq.length == 16);
	CHECK(!yeocam_parse_sequence(NULL, &seq) && seq.length == 0);

	struct yeocam_playback state = {.index = -1};
	yeocam_advance(&state, 4, 2, 1, 0, false, false);
	CHECK(state.index == -1 && state.accumulated == 1);
	yeocam_advance(&state, 4, 2, 1, 0, false, false);
	CHECK(state.index == 0 && state.automatic);
	yeocam_advance(&state, 4, 2, 2, 1, true, false);
	CHECK(state.index == -1 && state.accumulated == 0 && !state.taken);
	yeocam_advance(&state, 4, 1, 0, 2, false, false);
	CHECK(state.index == 1 && !state.automatic);
	yeocam_advance(&state, 4, 1, 0, 0, false, true);
	CHECK(state.index == 1);
	yeocam_advance(&state, 4, 1, 3, 0, false, false);
	CHECK(state.index == 0 && state.automatic);
	yeocam_advance(&state, 4, 1, 0, 0, false, true);
	CHECK(state.index == -1);
	yeocam_advance(&state, 4, 0, 1, 0, false, false);
	CHECK(state.index == 0);
	yeocam_advance(&state, 4, 1, 1, 1, false, false);
	CHECK(state.index == 2 && !state.automatic);
	yeocam_advance(&state, 2, 1, 0, 0, false, false);
	CHECK(state.index == -1 && state.taken == 0);
	yeocam_advance(&state, 1, 1, 0, 1, false, true);
	yeocam_advance(&state, 1, 1, 1, 0, false, false);
	CHECK(state.index == 0 && state.taken == 2 && state.automatic);
	puts("all sequence checks passed");
	return 0;
}

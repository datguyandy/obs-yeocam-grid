/* SPDX-License-Identifier: GPL-2.0-or-later
 * Isolated libobs/Qt integration check. Uses an in-memory pattern and a muted
 * audio fixture, never the user's OBS process, scene collection or devices. */
#include "yeocam-grid.h"
#include <graphics/vec4.h>
#include <util/platform.h>
#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QImage>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QSpinBox>
#include <QThread>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

QWidget *yeocam_create_dock();
#define EXPECT(x) do { if (!(x)) { printf("FAIL %d %s\n", __LINE__, #x); exit(1); } } while (0)
static lookup_t *lookup;
static bool inactive; /* accessed under the OBS graphics lock */
const char *obs_module_text(const char *key)
{
	const char *out = key;
	text_lookup_getstr(lookup, key, &out);
	return out;
}
extern "C" void obs_log(int, const char *, ...) {}

static void render(void *, gs_effect_t *)
{
	auto effect = obs_get_base_effect(OBS_EFFECT_SOLID);
	vec4 c;
	vec4_set(&c, 1, 0, 0, 1);
	gs_effect_set_vec4(gs_effect_get_param_by_name(effect, "color"), &c);
	while (gs_effect_loop(effect, "Solid"))
		gs_draw_sprite(nullptr, 0, 1920, 1080);
	vec4_set(&c, 0, 1, 0, 1);
	gs_effect_set_vec4(gs_effect_get_param_by_name(effect, "color"), &c);
	while (gs_effect_loop(effect, "Solid"))
		gs_draw_sprite(nullptr, 0, 960, 1080);
}
static void wait(int ms = 100)
{
	QElapsedTimer t;
	t.start();
	while (t.elapsed() < ms) {
		QApplication::processEvents();
		QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
		QThread::msleep(5);
	}
}
static void click(QWidget &w, const char *key)
{
	for (auto *b : w.findChildren<QAbstractButton *>())
		if (b->text() == QString::fromUtf8(obs_module_text(key))) {
			b->click();
			wait();
			return;
		}
	printf("Missing %s\n", key);
	exit(1);
}
static QImage capture(obs_source_t *grid)
{
	obs_enter_graphics();
	auto tex = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	auto stage = gs_stagesurface_create(1920, 1080, GS_RGBA);
	gs_texrender_reset(tex);
	EXPECT(gs_texrender_begin(tex, 1920, 1080));
	vec4 c;
	vec4_zero(&c);
	gs_clear(GS_CLEAR_COLOR, &c, 0, 0);
	gs_ortho(0, 1920, 0, 1080, -100, 100);
	obs_source_video_render(grid);
	gs_texrender_end(tex);
	gs_stage_texture(stage, gs_texrender_get_texture(tex));
	uint8_t *bits;
	uint32_t stride;
	EXPECT(gs_stagesurface_map(stage, &bits, &stride));
	auto result = QImage(bits, 1920, 1080, stride, QImage::Format_RGBA8888).copy();
	gs_stagesurface_unmap(stage);
	gs_stagesurface_destroy(stage);
	gs_texrender_destroy(tex);
	obs_leave_graphics();
	return result;
}
static QImage frame(obs_source_t *grid)
{
	struct Request {
		obs_source_t *grid;
		QImage image;
	} request{grid, {}};
	obs_queue_task(
		OBS_TASK_GRAPHICS,
		[](void *param) {
			auto &r = *static_cast<Request *>(param);
			r.image = capture(r.grid);
		},
		&request, true);
	return request.image;
}
int main(int argc, char **argv)
{
	setvbuf(stdout, nullptr, _IONBF, 0);
	QApplication app(argc, argv);
	EXPECT(argc == 2);
	lookup = text_lookup_create(argv[1]);
	EXPECT(lookup);
	auto renderer = QDir::current().absoluteFilePath("libobs-d3d11.dll").toUtf8();
	EXPECT(obs_startup("en-US", nullptr, nullptr));
	obs_audio_info audio{48000, SPEAKERS_STEREO};
	EXPECT(obs_reset_audio(&audio));
	obs_video_info video{};
	video.graphics_module = renderer.constData();
	video.base_width = video.output_width = 1920;
	video.base_height = video.output_height = 1080;
	video.fps_num = 60;
	video.fps_den = 1;
	video.output_format = VIDEO_FORMAT_NV12;
	video.colorspace = VIDEO_CS_709;
	video.range = VIDEO_RANGE_PARTIAL;
	video.gpu_conversion = true;
	EXPECT(obs_reset_video(&video) == 0);
	obs_source_info test{};
	test.id = "sample_source";
	test.type = OBS_SOURCE_TYPE_INPUT;
	test.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_AUDIO;
	test.get_name = [](void *) {
		return "Test";
	};
	test.create = [](obs_data_t *, obs_source_t *s) {
		return (void *)s;
	};
	test.destroy = [](void *) {
	};
	test.get_width = [](void *) {
		return inactive ? 0U : 1920U;
	};
	test.get_height = [](void *) {
		return 1080U;
	};
	test.video_render = render;
	obs_register_source(&test);
	obs_register_source(&yeocam_grid_info);
	auto cam = obs_source_create("sample_source", "Test pattern", nullptr, nullptr);
	EXPECT(cam);
	auto s = obs_data_create();
	obs_data_set_string(s, S_TARGET, "Test pattern");
	obs_data_set_int(s, S_GAP, 0);
	auto grid = obs_source_create(YEOCAM_GRID_ID, "Test grid", s, nullptr);
	EXPECT(grid);
	EXPECT(yeocam_grid_live_count(grid) == 4);
	obs_set_output_source(0, grid);
	yeocam_apply_preset(grid, 6);
	wait(300);
	QImage img = frame(grid);
	EXPECT(img.pixelColor(120, 500).green() > 230 && img.pixelColor(840, 500).red() > 230 &&
	       img.pixelColor(1080, 500).red() > 230 && img.pixelColor(1800, 500).green() > 230);
	puts("Mirrored duo verified");
	obs_enter_graphics();
	inactive = true;
	yeocam_status status{};
	yeocam_grid_status(grid, &status);
	EXPECT(!status.video_missing && status.video_inactive);
	inactive = false;
	obs_leave_graphics();
	{
		std::unique_ptr<QWidget> view(yeocam_create_dock());
		auto &dock = *view;
		dock.setAttribute(Qt::WA_DontShowOnScreen);
		dock.resize(270, 515);
		dock.show();
		wait();
		auto delta = obs_data_create();
		obs_data_set_int(delta, S_GAP, 18);
		obs_source_update(grid, delta);
		obs_data_release(delta);
		wait();
		click(dock, "Preset.Solo");
		EXPECT(yeocam_grid_live_count(grid) == 1);
		img = frame(grid);
		EXPECT(img.pixelColor(1, 1).green() > 230 && img.pixelColor(1900, 1050).red() > 230);
		click(dock, "Next");
		EXPECT(yeocam_grid_live_count(grid) == 2);
		click(dock, "Reset");
		EXPECT(yeocam_grid_live_count(grid) == 1);
		click(dock, "BeatSync");
		click(dock, "TestBeat");
		EXPECT(yeocam_grid_live_count(grid) == 2);
		auto off = obs_data_create();
		obs_data_set_bool(off, S_BEAT_SYNC, false);
		obs_source_update(grid, off);
		obs_data_release(off);
		wait();
		EXPECT(yeocam_grid_live_count(grid) == 1 && yeocam_grid_sequence_index(grid) == -1);
		auto *props = obs_source_properties(grid);
		EXPECT(props);
		auto settings = obs_source_get_settings(grid);
		EXPECT(obs_data_get_int(settings, S_GAP) == 18 && obs_data_get_bool(settings, S_ZERO_SOLO));
		EXPECT(yeocam_match_preset(settings) == 0);
		// Match OBS ControlChanged ordering and force the graphics tick that used
		// to leave the saved count different from the live count.
		obs_data_set_int(settings, "preset_choice", 3);
		obs_source_update(grid, settings);
		wait();
		obs_property_modified(obs_properties_get(props, "preset_choice"), settings);
		obs_properties_destroy(props);
		props = obs_source_properties(grid);
		EXPECT(obs_property_enabled(obs_properties_get(props, "apply_preset")));
		EXPECT(yeocam_grid_live_count(grid) == 1);
		obs_property_button_clicked(obs_properties_get(props, "apply_preset"), grid);
		wait();
		EXPECT(!obs_property_enabled(obs_properties_get(props, "apply_preset")));
		EXPECT(obs_data_get_int(settings, "preset_choice") == 0);
		EXPECT(obs_data_get_int(settings, S_COLUMNS) == 3 &&
		       !obs_property_enabled(obs_properties_get(props, S_ROWS)));
		EXPECT(obs_data_get_int(settings, S_COUNT) == 3 && yeocam_grid_live_count(grid) == 3);
		EXPECT(obs_data_get_int(settings, S_GAP) == 18 && yeocam_match_preset(settings) == 2);
		EXPECT(!obs_property_modified(obs_properties_get(props, S_GAP), settings));
		EXPECT(!obs_property_modified(obs_properties_get(props, S_SEQUENCE), settings));
		EXPECT(obs_property_visible(obs_properties_get(props, S_DURATION)) == false);
		obs_property_button_clicked(obs_properties_get(props, "next_layout"), grid);
		wait();
		EXPECT(yeocam_grid_sequence_index(grid) == 0);
		obs_property_button_clicked(obs_properties_get(props, "reset_layout"), grid);
		wait();
		EXPECT(yeocam_grid_sequence_index(grid) == -1);
		obs_properties_destroy(props);
		puts("Properties, hot controls and disable reset verified");
		click(dock, "EditSequence");
		auto editor = dock.findChild<QDialog *>();
		EXPECT(editor);
		auto list = editor->findChild<QListWidget *>();
		EXPECT(list && list->count() == 4);
		click(*editor, "Add");
		click(*editor, "Up");
		click(*editor, "OverrideZoom");
		editor->findChildren<QSpinBox *>()[1]->setValue(125);
		editor->findChildren<QComboBox *>()[1]->setCurrentIndex(3);
		EXPECT(list->currentRow() == 3);
		editor->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
		wait();
		printf("Saved sequence: %s\n", obs_data_get_string(settings, S_SEQUENCE));
		EXPECT(strstr(obs_data_get_string(settings, S_SEQUENCE), "2x1@125m2, 3x3"));
		click(dock, "EditSequence");
		editor = dock.findChild<QDialog *>();
		EXPECT(editor);
		auto remote = obs_data_create();
		obs_data_set_string(remote, S_SEQUENCE, "2x1, 3x1");
		obs_source_update(grid, remote);
		obs_data_release(remote);
		wait();
		editor->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
		wait();
		EXPECT(editor->isVisible() && !strcmp(obs_data_get_string(settings, S_SEQUENCE), "2x1, 3x1"));
		editor->reject();
		wait();
		auto legacy = obs_data_create();
		obs_data_set_string(legacy, S_SEQUENCE, "2x1 -> 20x2");
		obs_data_set_int(legacy, S_GAP, 130);
		obs_source_update(grid, legacy);
		wait();
		yeocam_grid_status(grid, &status);
		EXPECT(status.gap_limited && status.invalid_sequence && status.index == -1);
		click(dock, "EditSequence");
		editor = dock.findChild<QDialog *>();
		EXPECT(editor);
		editor->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
		wait();
		EXPECT(!strcmp(obs_data_get_string(settings, S_SEQUENCE), "2x1, 40c16"));
		for (int tiles : {2, 40}) {
			yeocam_grid_next_layout(grid);
			wait();
			yeocam_grid_status(grid, &status);
			EXPECT(status.count == tiles && status.gap_limited && !status.invalid_sequence);
		}
		obs_data_set_string(legacy, S_SEQUENCE, "2x1, 3x1");
		obs_data_set_int(legacy, S_GAP, 18);
		obs_source_update(grid, legacy);
		obs_data_release(legacy);
		yeocam_grid_reset_layout(grid);
		wait();
		yeocam_grid_status(grid, &status);
		EXPECT(!status.gap_limited);
		obs_data_release(settings);
		for (int m = 1; m <= 3; m++) {
			auto edit = obs_data_create();
			obs_data_set_int(edit, S_TRANSITION, m);
			obs_data_set_int(edit, S_DURATION, 100);
			obs_source_update(grid, edit);
			obs_data_release(edit);
			wait();
			yeocam_grid_next_layout(grid);
			wait(50);
			img = frame(grid);
			EXPECT(img.pixelColor(500, 500).alpha() > 230);
			wait(120);
			yeocam_grid_reset_layout(grid);
			wait(200);
		}
		// While hidden the graphics thread still ticks. On return there should
		// be no intermediate triple layout at the centre of a double layout.
		obs_set_output_source(0, nullptr);
		wait();
		auto hidden = obs_data_create();
		obs_data_set_int(hidden, S_TRANSITION, YEOCAM_SLIDE);
		obs_data_set_int(hidden, S_DURATION, 1000);
		obs_source_update(grid, hidden);
		obs_data_release(hidden);
		wait();
		EXPECT(!obs_in_task_thread(OBS_TASK_GRAPHICS));
		EXPECT(capture(grid).pixelColor(960, 500).alpha() > 230);
		yeocam_grid_next_layout(grid);
		// Poll from outside the video thread, just like a screenshot client.
		for (int i = 0; i < 12; ++i) {
			const bool advanced = yeocam_grid_live_count(grid) == 2;
			img = capture(grid);
			if (advanced)
				EXPECT(img.pixelColor(960, 500).alpha() == 0);
		}
		wait(50);
		EXPECT(yeocam_grid_live_count(grid) == 2);
		EXPECT(capture(grid).pixelColor(960, 500).alpha() == 0);
		obs_set_output_source(0, grid);
		img = frame(grid);
		EXPECT(img.pixelColor(960, 500).alpha() == 0);
		yeocam_grid_reset_layout(grid);
		wait();
		puts("Transitions and hidden layout resume checked");
		auto audioSettings = obs_data_create();
		obs_data_set_bool(audioSettings, S_BEAT_SYNC, true);
		obs_data_set_string(audioSettings, S_AUDIO, "Test pattern");
		obs_data_set_int(audioSettings, S_SILENCE_RESET, 350);
		obs_source_update(grid, audioSettings);
		obs_data_release(audioSettings);
		wait();
		float samples[480]{};
		obs_source_audio input{};
		input.format = AUDIO_FORMAT_FLOAT_PLANAR;
		input.speakers = SPEAKERS_STEREO;
		input.samples_per_sec = 48000;
		input.frames = 480;
		input.data[0] = input.data[1] = (const uint8_t *)samples;
		uint64_t start = os_gettime_ns();
		for (int i = 0; i < 225; i++) {
			for (int j = 0; j < 480; j++) {
				double t = ((i % 50) * 480 + j) / 48000.;
				samples[j] = float(.9 * exp(-t * 36) * sin(2 * 3.1415926 * 65 * t));
			}
			input.timestamp = start + uint64_t(i) * 10000000;
			obs_source_output_audio(cam, &input);
			wait(10);
		}
		yeocam_status signal{};
		yeocam_grid_status(grid, &signal);
		printf("verified tempo %ld bpm, step %ld\n", signal.bpm, signal.index);
		EXPECT(signal.bpm >= 110 && signal.bpm <= 130 && signal.index >= 0);
		obs_source_set_muted(cam, true);
		input.timestamp += 10000000;
		obs_source_output_audio(cam, &input);
		wait(450);
		yeocam_grid_status(grid, &signal);
		EXPECT(signal.muted && signal.index == -1);
		obs_source_set_muted(cam, false);
		wait();
		yeocam_grid_status(grid, &signal);
		EXPECT(!signal.muted);
		yeocam_grid_set_beat_sync(grid, false);
		wait();
		puts("verified audio, mute and silence reset");
		click(dock, "EditSequence");
		EXPECT(dock.findChild<QDialog *>()); // dock teardown with an open child
	}
	for (int n : {1, 4, 64}) {
		obs_data_t *d = obs_data_create();
		obs_data_set_int(d, S_COUNT, n);
		obs_data_set_int(d, S_COLUMNS, 0);
		obs_data_set_int(d, S_TRANSITION, 0);
		obs_data_set_int(d, S_GAP, n == 1 ? 0 : 16);
		obs_data_set_int(d, S_MIRROR, 0);
		obs_source_update(grid, d);
		obs_data_release(d);
		wait(200);
		img = frame(grid);
		EXPECT(img.pixelColor(30, 30).alpha() > 230);
	}
	obs_set_output_source(0, nullptr);
	obs_data_release(s);
	obs_source_release(grid);
	obs_source_release(cam);
	obs_wait_for_destroy_queue();
	obs_shutdown();
	text_lookup_destroy(lookup);
	puts("smoke OK");
}

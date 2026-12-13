/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "yeocam-grid.h"

#include <obs-frontend-api.h>
#include <obs.hpp>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QLabel>
#include <QListWidget>
#include <QAbstractItemView>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QShowEvent>
#include <QHideEvent>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QResizeEvent>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTimer>
#include <QToolButton>

namespace {
QString label(const char *key)
{
	return QString::fromUtf8(obs_module_text(key));
}

QString tileLabel(long count)
{
	return count == 1 ? label("Tile") : label("Tiles").arg(count);
}

OBSSourceAutoRelease findGrid(const QByteArray &uuid)
{
	OBSSourceAutoRelease source = uuid.isEmpty() ? nullptr : obs_get_source_by_uuid(uuid.constData());
	if (source && (!yeocam_grid_is_grid(source) || obs_source_removed(source)))
		source = nullptr;
	return source;
}

// Use the renderer's layout maths for both preset icons and the offline editor preview.
QPixmap diagram(const QWidget *widget, int count, int columns, int rows, int mirror, QSize size, int zoom = 100)
{
	yeocam_layout_params layout{};
	layout.count = count;
	layout.columns = columns;
	layout.rows = rows;
	layout.src_w = layout.out_w = static_cast<float>(size.width());
	layout.src_h = layout.out_h = static_cast<float>(size.height());
	layout.mirror = static_cast<yeocam_mirror>(mirror);
	layout.gap = size.width() > 100 ? 3.0f : 1.0f;
	yeocam_tile tiles[YEOCAM_MAX_TILES];
	const auto n = yeocam_layout_compute(&layout, tiles);

	const qreal ratio = widget->devicePixelRatioF();
	QPixmap pixmap(size * ratio);
	pixmap.setDevicePixelRatio(ratio);
	pixmap.fill(Qt::transparent);
	QPainter painter(&pixmap);
	painter.setRenderHint(QPainter::Antialiasing);
	const auto palette = widget->palette();
	painter.setPen(Qt::NoPen);
	for (uint32_t i = 0; i < n; ++i) {
		const auto &t = tiles[i];
		const QRectF rect(t.x, t.y, t.w, t.h);
		painter.setBrush(palette.color(QPalette::ButtonText));
		painter.drawRoundedRect(rect, 1.5, 1.5);
		if (t.w >= 7 && t.h >= 7) {
			if (size.width() > 100) {
				// A cropped subject silhouette makes per-step zoom visible without sampling live video.
				painter.save();
				painter.setClipRect(rect);
				const qreal unit = qMin(rect.width(), rect.height()) * zoom / 100.0;
				const auto center = rect.center() + QPointF((t.mirrored ? 0.08 : -0.08) * unit, 0);
				painter.setBrush(palette.color(QPalette::Window));
				painter.drawEllipse(center - QPointF(0, 0.1 * unit), 0.14 * unit, 0.14 * unit);
				painter.drawEllipse(center + QPointF(0, 0.4 * unit), 0.30 * unit, 0.32 * unit);
				painter.restore();
			}
			const auto corner = t.mirrored ? rect.topRight() : rect.topLeft();
			const qreal d = qMin(t.w, t.h) * 0.44;
			painter.setBrush(palette.color(QPalette::Highlight));
			painter.drawPolygon(
				QPolygonF{corner, corner + QPointF(t.mirrored ? -d : d, 0), corner + QPointF(0, d)});
		}
	}
	return pixmap;
}

QString formatStep(const yeocam_step &step)
{
	QString text = QString::number(step.count);
	if (step.columns)
		text = step.count % step.columns == 0
			       ? QStringLiteral("%1x%2").arg(step.columns).arg(step.count / step.columns)
			       : QStringLiteral("%1c%2").arg(step.count).arg(step.columns);
	if (step.zoom)
		text += QStringLiteral("@%1").arg(step.zoom);
	if (step.mirror >= 0)
		text += QStringLiteral("m%1").arg(step.mirror);
	return text;
}

bool themeChanged(QEvent::Type type)
{
	return type == QEvent::PaletteChange || type == QEvent::StyleChange
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
	       || type == QEvent::DevicePixelRatioChange
#endif
		;
}

class SequenceEditor final : public QDialog {
	QByteArray uuid, original;
	QListWidget *list = new QListWidget;
	QSpinBox *count = new QSpinBox;
	QComboBox *shape = new QComboBox;
	QCheckBox *overrideZoom = new QCheckBox(label("OverrideZoom"));
	QSpinBox *zoom = new QSpinBox;
	QComboBox *mirror = new QComboBox;
	QLabel *preview = new QLabel;
	QPushButton *add = new QPushButton(label("Add"));
	QPushButton *remove = new QPushButton(label("Remove"));
	QPushButton *up = new QPushButton(label("Up"));
	QPushButton *down = new QPushButton(label("Down"));
	QLabel *warning = new QLabel;
	int columns, rows, baseMirror, baseZoom;
	bool alternate;
	bool loading = false;

	void shapes(int selected)
	{
		const QSignalBlocker block(shape);
		shape->clear();
		shape->addItem(label("Inherit"), 0);
		for (int i = 1; i <= 16 && i <= count->value(); ++i)
			if (count->value() % i == 0)
				shape->addItem(QStringLiteral("%1 × %2").arg(i).arg(count->value() / i), i);
			else if (i == selected)
				shape->addItem(label("PartialColumns").arg(i), i);
		shape->setCurrentIndex(qMax(0, shape->findData(selected)));
	}

	void diagrams()
	{
		for (int i = 0; i < list->count(); i++) {
			auto *item = list->item(i);
			yeocam_sequence parsed{};
			if (!yeocam_parse_sequence(item->data(Qt::UserRole).toByteArray().constData(), &parsed))
				continue;
			const auto &s = parsed.steps[0];
			const int cols = s.columns ? static_cast<int>(s.columns) : columns;
			int flip = baseMirror;
			if (s.mirror >= 0)
				flip = s.mirror;
			else if (alternate && i % 2 == 0)
				flip = baseMirror == YEOCAM_MIRROR_NONE ? YEOCAM_MIRROR_ALTERNATE : YEOCAM_MIRROR_NONE;
			item->setIcon(diagram(this, s.count, cols, rows, flip, {36, 21}));
			if (i == list->currentRow())
				preview->setPixmap(diagram(this, s.count, cols, rows, flip, {208, 117},
							   s.zoom ? s.zoom : baseZoom));
		}
	}

	bool event(QEvent *e) override
	{
		const bool handled = QDialog::event(e);
		if (themeChanged(e->type()))
			diagrams();
		return handled;
	}

	void updateItem()
	{
		if (loading || !list->currentItem())
			return;
		yeocam_step s{static_cast<uint32_t>(count->value()), shape->currentData().toUInt(),
			      overrideZoom->isChecked() ? zoom->value() : 0, mirror->currentIndex() - 1};
		zoom->setEnabled(overrideZoom->isChecked());
		auto *item = list->currentItem();
		item->setData(Qt::UserRole, formatStep(s));
		QString name = shape->currentIndex() ? shape->currentText() : tileLabel(s.count);
		if (s.zoom)
			name += QStringLiteral(" · %1%").arg(s.zoom);
		if (s.mirror >= 0)
			name += QStringLiteral(" · ") + mirror->currentText();
		item->setText(name);
		diagrams();
	}

	void select(int index)
	{
		if (index < 0)
			return;
		loading = true;
		yeocam_sequence sequence{};
		yeocam_parse_sequence(list->item(index)->data(Qt::UserRole).toByteArray().constData(), &sequence);
		const auto &step = sequence.steps[0];
		count->setValue(step.count);
		shapes(step.columns);
		overrideZoom->setChecked(step.zoom != 0);
		zoom->setValue(step.zoom ? step.zoom : baseZoom);
		mirror->setCurrentIndex(step.mirror + 1);
		up->setEnabled(index > 0);
		down->setEnabled(index + 1 < list->count());
		remove->setEnabled(list->count() > 1);
		add->setEnabled(list->count() < YEOCAM_MAX_SEQUENCE);
		loading = false;
		updateItem();
	}

	void append(const QString &text)
	{
		auto *item = new QListWidgetItem;
		item->setData(Qt::UserRole, text);
		list->addItem(item);
		list->setCurrentItem(item);
	}

	void moveStep(int delta)
	{
		const int index = list->currentRow();
		if (index < 0 || index + delta < 0 || index + delta >= list->count())
			return;
		auto *item = list->takeItem(index);
		list->insertItem(index + delta, item);
		list->setCurrentItem(item);
		select(index + delta);
	}

	void save()
	{
		auto source = findGrid(uuid);
		if (!source) {
			warning->setText(label("GridGone"));
			warning->show();
			return;
		}
		OBSDataAutoRelease settings = obs_source_get_settings(source);
		if (original != obs_data_get_string(settings, S_SEQUENCE)) {
			warning->setText(label("SequenceChanged"));
			warning->show();
			return;
		}
		QStringList tokens;
		for (int i = 0; i < list->count(); ++i)
			tokens << list->item(i)->data(Qt::UserRole).toString();
		OBSDataAutoRelease delta = obs_data_create();
		obs_data_set_string(delta, S_SEQUENCE, tokens.join(QStringLiteral(", ")).toUtf8().constData());
		obs_source_update(source, delta);
		obs_source_update_properties(source);
		accept();
	}

public:
	SequenceEditor(QWidget *parent, obs_source_t *grid) : QDialog(parent), uuid(obs_source_get_uuid(grid))
	{
		setWindowTitle(label("EditSequence") + QStringLiteral(" — ") +
			       QString::fromUtf8(obs_source_get_name(grid)));
		setAttribute(Qt::WA_DeleteOnClose);
		OBSDataAutoRelease settings = obs_source_get_settings(grid);
		original = obs_data_get_string(settings, S_SEQUENCE);
		columns = static_cast<int>(obs_data_get_int(settings, S_COLUMNS));
		rows = static_cast<int>(obs_data_get_int(settings, S_ROWS));
		baseMirror = static_cast<int>(obs_data_get_int(settings, S_MIRROR));
		baseZoom = static_cast<int>(obs_data_get_int(settings, S_ZOOM));
		alternate = obs_data_get_bool(settings, S_SEQ_FLIP);
		auto *outer = new QVBoxLayout(this);
		auto *body = new QHBoxLayout;
		outer->addLayout(body);
		auto *left = new QVBoxLayout;
		body->addLayout(left, 1);
		left->addWidget(list);
		list->setIconSize({36, 21});
		list->setSpacing(2);
		auto *actions = new QHBoxLayout;
		left->addLayout(actions);
		for (auto *button : {add, remove, up, down}) {
			button->setAutoDefault(false);
			actions->addWidget(button);
		}
		auto *form = new QFormLayout;
		body->addLayout(form);
		preview->setAlignment(Qt::AlignCenter);
		form->addRow(preview);
		preview->setToolTip(label("PreviewNote"));
		count->setRange(1, YEOCAM_MAX_TILES);
		zoom->setRange(100, 400);
		zoom->setSuffix(QStringLiteral("%"));
		for (const char *key : {"Inherit", "Mirror.None", "Mirror.All", "Mirror.Alternate"})
			mirror->addItem(label(key));
		form->addRow(label("Count"), count);
		form->addRow(label("Shape"), shape);
		form->addRow(overrideZoom, zoom);
		form->addRow(label("Mirror"), mirror);
		connect(list, &QListWidget::currentRowChanged, this, &SequenceEditor::select);
		connect(add, &QPushButton::clicked, this, [this] { append(QStringLiteral("2x1")); });
		connect(remove, &QPushButton::clicked, this, [this] {
			delete list->takeItem(list->currentRow());
			select(list->currentRow());
		});
		connect(up, &QPushButton::clicked, this, [this] { moveStep(-1); });
		connect(down, &QPushButton::clicked, this, [this] { moveStep(1); });
		connect(count, &QSpinBox::valueChanged, this, [this] {
			if (!loading) {
				shapes(shape->currentData().toInt());
				updateItem();
			}
		});
		connect(shape, &QComboBox::currentIndexChanged, this, &SequenceEditor::updateItem);
		connect(mirror, &QComboBox::currentIndexChanged, this, &SequenceEditor::updateItem);
		connect(zoom, &QSpinBox::valueChanged, this, &SequenceEditor::updateItem);
		connect(overrideZoom, &QCheckBox::toggled, this, &SequenceEditor::updateItem);

		yeocam_sequence seq{};
		auto *note = new QLabel(label("StudioNote"));
		note->setWordWrap(true);
		outer->addWidget(note);
		warning->setWordWrap(true);
		outer->addWidget(warning);
		if (!yeocam_load_sequence(original.constData(), &seq))
			warning->setText(label("Sequence.Warning"));
		else
			warning->hide();
		for (uint32_t i = 0; i < seq.length; ++i)
			append(formatStep(seq.steps[i]));
		list->setCurrentRow(0);
		select(0);
		auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
		outer->addWidget(buttons);
		connect(buttons, &QDialogButtonBox::accepted, this, &SequenceEditor::save);
		connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
	}
};

class GridDock final : public QScrollArea {
	QComboBox *sources = new QComboBox;
	QLabel *status = new QLabel;
	QLabel *warnings = new QLabel;
	QLabel *tempo = new QLabel;
	QLabel *pulse = new QLabel;
	QCheckBox *sync = new QCheckBox(label("BeatSync"));
	QWidget *controls = new QWidget;
	QList<QToolButton *> presets;
	QGridLayout *tiles = new QGridLayout;
	QGridLayout *actions = new QGridLayout;
	QList<QPushButton *> buttons;
	int presetColumns = 0;
	QTimer timer;
	int ticks = 0;

	OBSSourceAutoRelease grid() const { return findGrid(sources->currentData().toByteArray()); }

	void scan()
	{
		if (sources->view()->isVisible())
			return;
		using Grids = QList<QPair<QString, QByteArray>>;
		Grids grids;
		obs_enum_sources(
			[](void *data, obs_source_t *source) {
				if (yeocam_grid_is_grid(source) && !obs_source_removed(source))
					static_cast<Grids *>(data)->append(
						{QString::fromUtf8(obs_source_get_name(source)),
						 QByteArray(obs_source_get_uuid(source))});
				return true;
			},
			&grids);
		const QSignalBlocker block(sources);
		const QVariant selected = sources->currentData();
		int i = 0;
		for (const auto &entry : grids) {
			if (i == sources->count())
				sources->addItem(entry.first, entry.second);
			else if (sources->itemData(i) != entry.second || sources->itemText(i) != entry.first) {
				sources->setItemData(i, entry.second);
				sources->setItemText(i, entry.first);
			}
			++i;
		}
		while (sources->count() > i)
			sources->removeItem(i);
		sources->setCurrentIndex(grids.isEmpty() ? -1 : qMax(0, sources->findData(selected)));
	}

	void refresh()
	{
		if (ticks++ % 12 == 0)
			scan();
		auto source = grid();
		if (!source && sources->count() > 0) {
			sources->hidePopup();
			scan();
			source = grid();
		}
		controls->setVisible(source != nullptr);
		sources->setVisible(sources->count() > 0);
		if (!source) {
			status->setText(label("NoGrid"));
			return;
		}
		yeocam_status s{};
		yeocam_grid_status(source, &s);
		const QString step = s.index < 0 ? label("Resting") : label("Step").arg(s.index + 1).arg(s.length);
		status->setText(tileLabel(s.count) + QStringLiteral("  ·  ") + step);
		OBSDataAutoRelease settings = obs_source_get_settings(source);
		sync->setChecked(obs_data_get_bool(settings, S_BEAT_SYNC));
		const int active = s.index == -1 ? yeocam_match_preset(settings) : -1;
		for (int i = 0; i < presets.size(); ++i)
			presets[i]->setChecked(i == active);
		const bool listening = sync->isChecked() && !s.audio_missing && !s.muted;
		tempo->setText(s.bpm ? label("BPM").arg(s.bpm) : label("Waiting"));
		tempo->setVisible(listening);
		pulse->setText(s.pulse ? QStringLiteral("●") : QStringLiteral("○"));
		pulse->setVisible(listening || s.pulse);
		QStringList issues;
		if (s.video_missing)
			issues << label("MissingVideo");
		else if (s.video_inactive)
			issues << label("InactiveVideo");
		if (s.audio_missing)
			issues << label("MissingAudio");
		else if (s.muted)
			issues << label("Muted");
		if (!s.video_missing && !s.video_inactive && s.gap_limited)
			issues << label("Gap.Warning");
		if (s.invalid_sequence)
			issues << label("Sequence.Warning");
		warnings->setText(issues.join(QLatin1Char('\n')));
		warnings->setVisible(!issues.isEmpty());
	}

	bool event(QEvent *e) override
	{
		const bool handled = QScrollArea::event(e);
		if (themeChanged(e->type())) {
			for (int i = 0; i < presets.size(); ++i) {
				const auto &p = yeocam_presets[i];
				presets[i]->setIcon(
					diagram(this, p.count, p.columns, p.rows, p.mirror, presets[i]->iconSize()));
			}
			arrange();
		}
		return handled;
	}

	void resizeEvent(QResizeEvent *event) override
	{
		QScrollArea::resizeEvent(event);
		arrange();
	}

	void arrange()
	{
		int width = 0;
		for (auto *preset : presets)
			width = qMax(width, preset->sizeHint().width());
		const int columns = viewport()->width() >= 4 * (width + 8) + 20 ? 4 : 2;
		if (columns == presetColumns)
			return;
		presetColumns = columns;
		for (int i = 0; i < presets.size(); ++i) {
			tiles->removeWidget(presets[i]);
			tiles->addWidget(presets[i], i / columns, i % columns);
		}
		for (int i = 0; i < buttons.size(); ++i) {
			actions->removeWidget(buttons[i]);
			if (columns == 4)
				actions->addWidget(buttons[i], 0, i);
			else
				actions->addWidget(buttons[i], i / 2, i % 2, 1, i == 2 ? 2 : 1);
		}
	}

	void showEvent(QShowEvent *event) override
	{
		QScrollArea::showEvent(event);
		arrange();
		ticks = 0;
		refresh();
		timer.start(80);
	}

	void hideEvent(QHideEvent *event) override
	{
		timer.stop();
		QScrollArea::hideEvent(event);
	}

public:
	GridDock()
	{
		setWidgetResizable(true);
		setFrameShape(QFrame::NoFrame);
		auto *panel = new QWidget;
		setWidget(panel);
		auto *outer = new QVBoxLayout(panel);
		sources->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
		sources->setAccessibleName(label("YeocamGrid"));
		outer->addWidget(sources);
		status->setWordWrap(true);
		auto font = status->font();
		font.setBold(true);
		status->setFont(font);
		outer->addWidget(status);
		outer->addWidget(controls);
		outer->addStretch();
		auto *body = new QVBoxLayout(controls);
		body->setContentsMargins(0, 0, 0, 0);
		body->addLayout(tiles);
		for (int i = 0; i < yeocam_preset_count; ++i) {
			const auto &p = yeocam_presets[i];
			auto *button = new QToolButton;
			button->setText(label(p.name));
			button->setCheckable(true);
			button->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
			button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
			button->setIconSize({42, 24});
			button->setIcon(diagram(this, p.count, p.columns, p.rows, p.mirror, button->iconSize()));
			button->setToolTip(label(p.name) + QStringLiteral(" · ") + tileLabel(p.count));
			tiles->addWidget(button, i / 2, i % 2);
			presets << button;
			connect(button, &QToolButton::clicked, this, [this, i] {
				if (auto source = grid()) {
					for (int j = 0; j < presets.size(); ++j)
						presets[j]->setChecked(j == i);
					yeocam_apply_preset(source, i);
					obs_source_update_properties(source);
				}
			});
		}
		body->addLayout(actions);
		auto action = [this](const char *text, void (*fn)(obs_source_t *)) {
			auto *button = new QPushButton(label(text));
			buttons << button;
			actions->addWidget(button);
			connect(button, &QPushButton::clicked, this, [this, fn] {
				if (auto source = grid())
					fn(source);
			});
		};
		action("Next", yeocam_grid_next_layout);
		action("Reset", yeocam_grid_reset_layout);
		action("TestBeat", yeocam_grid_test_beat);
		auto *audio = new QHBoxLayout;
		audio->addWidget(sync);
		audio->addStretch();
		audio->addWidget(pulse);
		audio->addWidget(tempo);
		body->addLayout(audio);
		connect(sync, &QCheckBox::clicked, this, [this](bool enabled) {
			if (auto source = grid()) {
				yeocam_grid_set_beat_sync(source, enabled);
				obs_source_update_properties(source);
			}
		});
		warnings->setWordWrap(true);
		body->addWidget(warnings);
		auto *options = new QHBoxLayout;
		body->addLayout(options);
		auto *edit = new QPushButton(label("EditSequence"));
		auto *properties = new QPushButton(label("Properties"));
		options->addWidget(edit);
		options->addWidget(properties);
		connect(edit, &QPushButton::clicked, this, [this] {
			if (auto source = grid())
				(new SequenceEditor(this, source))->open();
		});
		connect(properties, &QPushButton::clicked, this, [this] {
			if (auto source = grid())
				obs_frontend_open_source_properties(source);
		});
		setMinimumWidth(230);
		connect(&timer, &QTimer::timeout, this, &GridDock::refresh);
		connect(sources, &QComboBox::currentIndexChanged, this, &GridDock::refresh);
	}
};

constexpr const char *dockId = "yeocam-grid-controls";
QPointer<QWidget> dock;
bool registered = false;

void onEvent(obs_frontend_event event, void *)
{
	if (event == OBS_FRONTEND_EVENT_EXIT)
		yeocam_dock_unregister();
}
} // namespace

QWidget *yeocam_create_dock()
{
	return new GridDock;
}

void yeocam_dock_register(void)
{
	if (registered || !qobject_cast<QApplication *>(QCoreApplication::instance()) ||
	    !obs_frontend_get_main_window())
		return;
	dock = yeocam_create_dock();
	if (!obs_frontend_add_dock_by_id(dockId, obs_module_text("YeocamGrid"), dock)) {
		delete dock.data();
		return;
	}
	obs_frontend_add_event_callback(onEvent, nullptr);
	registered = true;
}

void yeocam_dock_unregister(void)
{
	if (!registered)
		return;
	registered = false;
	obs_frontend_remove_event_callback(onEvent, nullptr);
	if (dock)
		obs_frontend_remove_dock(dockId);
	dock.clear();
}

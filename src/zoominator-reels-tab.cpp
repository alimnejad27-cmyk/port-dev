/* The "Reels" tab of the settings window: adds the Reels sources to the current scene, opens their properties and
 * tries them out, so none of them has to be set up by hand. */
#include "zoominator-internal.hpp"

#include <obs-module.h>
#include <util/config-file.h>

#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <cstring>
#include <vector>

namespace {

struct Item {
	const char *id;    /* source type */
	const char *name;  /* locale key of the source's name */
	const char *about; /* locale key of one line about it */
	const char *tryIt; /* the button in its properties that plays it */
};

constexpr Item kItems[] = {
	{"zoominator_split_overlay", "Split.OverlayName", "Reels.Split.About", "play"},
	{"zoominator_titles", "Title.Name", "Reels.Titles.About", "next"},
	{"zoominator_outro", "Outro.Name", "Reels.Outro.About", "toggle"},
};

QString text(const char *key)
{
	return QString::fromUtf8(obs_module_text(key));
}

/* The first source of a type anywhere in OBS; the caller releases it. */
obs_source_t *findSource(const char *id)
{
	struct Finder {
		const char *id;
		obs_source_t *found;
	} finder{id, nullptr};
	obs_enum_sources(
		[](void *param, obs_source_t *source) {
			auto *f = static_cast<Finder *>(param);
			const char *type = obs_source_get_id(source);
			if (!type || strcmp(type, f->id) != 0)
				return true;
			f->found = obs_source_get_ref(source);
			return false;
		},
		&finder);
	return finder.found;
}

bool inCurrentScene(obs_source_t *source)
{
	obs_source_t *sceneSource = obs_frontend_get_current_scene();
	obs_scene_t *scene = sceneSource ? obs_scene_from_source(sceneSource) : nullptr;
	const bool found = scene && source && find_scene_item_for_source(scene, source);
	obs_source_release(sceneSource);
	return found;
}

/* Adds the source to the current scene (the existing one, or a new one), keeping the split overlay highest. */
void addToScene(const Item &item)
{
	obs_source_t *sceneSource = obs_frontend_get_current_scene();
	obs_scene_t *scene = sceneSource ? obs_scene_from_source(sceneSource) : nullptr;
	if (scene) {
		obs_source_t *source = findSource(item.id);
		if (!source)
			source = obs_source_create(item.id, obs_module_text(item.name), nullptr, nullptr);
		if (source && !find_scene_item_for_source(scene, source))
			obs_scene_add(scene, source);
		obs_source_release(source);

		if (obs_source_t *split = findSource("zoominator_split_overlay")) {
			if (obs_sceneitem_t *top = find_scene_item_for_source(scene, split))
				obs_sceneitem_set_order(top, OBS_ORDER_MOVE_TOP);
			obs_source_release(split);
		}
	}
	obs_source_release(sceneSource);
}

void press(obs_source_t *source, const char *button)
{
	obs_properties_t *props = obs_source_properties(source);
	if (obs_property_t *property = obs_properties_get(props, button))
		obs_property_button_clicked(property, source);
	obs_properties_destroy(props);
}

/* The split transition, if the user added it under Scene Transitions; the caller releases it. */
obs_source_t *findTransition()
{
	obs_frontend_source_list list = {};
	obs_frontend_get_transitions(&list);
	obs_source_t *found = nullptr;
	for (size_t i = 0; i < list.sources.num && !found; ++i) {
		const char *id = obs_source_get_id(list.sources.array[i]);
		if (id && strcmp(id, "zoominator_split_transition") == 0)
			found = obs_source_get_ref(list.sources.array[i]);
	}
	obs_frontend_source_list_free(&list);
	return found;
}

/* The recommended keys for recording: Alt and a digit for what OBS triggers, so that none of them types into the
 * recorded page or counts as typing for the automatic zoom. */
struct ObsKey {
	const char *hotkey; /* the name the hotkey was registered with */
	const char *label;  /* locale key; the Stop Recording one is ours, the rest are the hotkeys' own names */
	int digit;
};

constexpr ObsKey kObsKeys[] = {
	{"zoominator.countdown_record", "Hotkey.StartCountdown", 9},
	{"OBSBasic.StopRecording", "Reels.Keys.Stop", 0},
	{"zoominator_titles.next", "Title.Next", 1},
	{"zoominator_titles.previous", "Title.Previous", 2},
	{"zoominator_titles.hide", "Title.Hide", 3},
	{"zoominator_split_overlay.play", "Split.Play", 4},
	{"zoominator_outro.toggle", "Outro.Toggle", 5},
};

obs_key_t digitKey(int digit)
{
	static constexpr obs_key_t keys[] = {OBS_KEY_0, OBS_KEY_1, OBS_KEY_2, OBS_KEY_3, OBS_KEY_4,
					     OBS_KEY_5, OBS_KEY_6, OBS_KEY_7, OBS_KEY_8, OBS_KEY_9};
	return keys[digit];
}

/* Binds them, replacing what those actions had. Returns the names of the actions OBS does not have yet, which are
 * those of sources that were never added. */
QStringList bindObsKeys()
{
	struct Found {
		obs_hotkey_id id;
		const ObsKey *key;
	};
	std::vector<Found> found;
	obs_enum_hotkeys(
		[](void *param, obs_hotkey_id id, obs_hotkey_t *hotkey) {
			const char *name = obs_hotkey_get_name(hotkey);
			for (const ObsKey &key : kObsKeys)
				if (name && strcmp(name, key.hotkey) == 0)
					static_cast<std::vector<Found> *>(param)->push_back({id, &key});
			return true;
		},
		&found);

	QStringList missing;
	for (const ObsKey &key : kObsKeys) {
		bool bound = false;
		for (const Found &f : found) {
			if (f.key != &key)
				continue;
			obs_key_combination_t combo = {INTERACT_ALT_KEY, digitKey(key.digit)};
			obs_hotkey_load_bindings(f.id, &combo, 1);
			bound = true;
		}
		if (!bound)
			missing << text(key.label);
	}

	/* OBS reads its own hotkeys back from the profile, and writes them there only from its Settings window. */
	if (config_t *profile = obs_frontend_get_profile_config()) {
		config_set_string(profile, "Hotkeys", "OBSBasic.StopRecording",
				  "{\"bindings\":[{\"alt\":true,\"key\":\"OBS_KEY_0\"}]}");
		config_save(profile);
	}
	obs_frontend_save(); /* the sources' and the countdown's keys are saved with the scene collection */
	return missing;
}

QLabel *note(const QString &message, QWidget *parent)
{
	auto *label = new QLabel(message, parent);
	label->setWordWrap(true);
	return label;
}

} // namespace

void ZoominatorDialog::buildReelsTab()
{
	auto *page = new QWidget;
	auto *lay = new QVBoxLayout(page);
	lay->setContentsMargins(20, 16, 20, 20);
	lay->setSpacing(12);
	lay->addWidget(note(text("Reels.Intro"), page));
	auto *keysBox = new QGroupBox(text("Reels.Keys.Title"), page);

	/* Keeps the buttons true when a source is added or removed in OBS while the window is open. */
	auto *timer = new QTimer(page);

	for (const Item &item : kItems) {
		auto *box = new QGroupBox(text(item.name), page);
		auto *v = new QVBoxLayout(box);
		v->addWidget(note(text(item.about), box));
		auto *row = new QHBoxLayout;
		auto *add = new QPushButton(box);
		auto *settings = new QPushButton(text("Reels.Settings"), box);
		auto *test = new QPushButton(text("Reels.Test"), box);
		row->addWidget(add);
		row->addWidget(settings);
		row->addWidget(test);
		row->addStretch(1);
		v->addLayout(row);
		lay->addWidget(box);

		auto refresh = [item, add, settings, test]() {
			obs_source_t *source = findSource(item.id);
			const bool here = inCurrentScene(source);
			obs_source_release(source);
			add->setText(text(here ? "Reels.Added" : "Reels.Add"));
			add->setEnabled(!here);
			settings->setEnabled(here);
			test->setEnabled(here);
		};
		connect(add, &QPushButton::clicked, page, [item, refresh]() {
			addToScene(item);
			refresh();
		});
		connect(settings, &QPushButton::clicked, page, [item]() {
			if (obs_source_t *source = findSource(item.id)) {
				obs_frontend_open_source_properties(source);
				obs_source_release(source);
			}
		});
		connect(test, &QPushButton::clicked, page, [item]() {
			if (obs_source_t *source = findSource(item.id)) {
				press(source, item.tryIt);
				obs_source_release(source);
			}
		});
		connect(timer, &QTimer::timeout, page, [page, refresh]() {
			if (page->isVisible())
				refresh();
		});
		refresh();
	}

	auto *box = new QGroupBox(text("Split.Name"), page);
	auto *v = new QVBoxLayout(box);
	v->addWidget(note(text("Reels.Transition.About"), box));
	auto *row = new QHBoxLayout;
	auto *settings = new QPushButton(text("Reels.Settings"), box);
	row->addWidget(settings);
	row->addStretch(1);
	v->addLayout(row);
	lay->addWidget(box);
	connect(settings, &QPushButton::clicked, page, []() {
		if (obs_source_t *transition = findTransition()) {
			obs_frontend_open_source_properties(transition);
			obs_source_release(transition);
		}
	});
	auto refreshTransition = [settings]() {
		obs_source_t *transition = findTransition();
		settings->setEnabled(transition != nullptr);
		obs_source_release(transition);
	};
	connect(timer, &QTimer::timeout, page, [page, refreshTransition]() {
		if (page->isVisible())
			refreshTransition();
	});
	refreshTransition();

	/* One button for every key used while recording: those of OBS, and the plugin's own on the other tabs. */
	struct PluginKey {
		const char *label;
		QKeySequenceEdit *edit;
		Qt::Key key;
	};
	const PluginKey own[] = {
		{"Reels.Keys.ZoomIn", editManualZoomIn, Qt::Key_X},
		{"Reels.Keys.ZoomOut", editManualZoomOut, Qt::Key_Z},
		{"Reels.Keys.FocusOn", editFocusOn, Qt::Key_W},
		{"Reels.Keys.FocusOff", editFocusOff, Qt::Key_Q},
		{"Reels.Keys.Follow", editFollowToggleHotkey, Qt::Key_C},
	};
	std::vector<PluginKey> pluginKeys(std::begin(own), std::end(own));

	auto *keysLay = new QVBoxLayout(keysBox);
	keysLay->addWidget(note(text("Reels.Keys.About"), keysBox));
	auto *grid = new QGridLayout;
	grid->setColumnStretch(2, 1);
	int line = 0;
	const auto showKey = [&](const char *label, const QString &key) {
		grid->addWidget(new QLabel(text(label), keysBox), line, 0);
		grid->addWidget(new QLabel(QStringLiteral("Alt+") + key, keysBox), line++, 1);
	};
	for (const ObsKey &key : kObsKeys)
		showKey(key.label, QString::number(key.digit));
	for (const PluginKey &key : pluginKeys)
		showKey(key.label, QKeySequence(key.key).toString());
	keysLay->addLayout(grid);
	auto *setKeys = new QPushButton(text("Reels.Keys.Apply"), keysBox);
	auto *keysRow = new QHBoxLayout;
	keysRow->addWidget(setKeys);
	keysRow->addStretch(1);
	keysLay->addLayout(keysRow);
	auto *result = note(QString(), keysBox);
	result->hide();
	keysLay->addWidget(result);
	lay->addWidget(keysBox);

	connect(setKeys, &QPushButton::clicked, this, [this, pluginKeys, result]() {
		/* The key display must not show any of them in the video. */
		const auto hide = [this](Qt::Key key) {
			const int combined = QKeyCombination(Qt::AltModifier, key).toCombined();
			if (!keyIgnoreQt.contains(combined) &&
			    keyIgnoreQt.size() < ZoominatorController::kMaxIgnoredKeys)
				keyIgnoreQt.append(combined);
		};
		for (const ObsKey &key : kObsKeys)
			hide(static_cast<Qt::Key>(Qt::Key_0 + key.digit));
		for (const PluginKey &key : pluginKeys) {
			key.edit->setKeySequence(QKeySequence(QKeyCombination(Qt::AltModifier, key.key)));
			hide(key.key);
		}
		rebuildKeyIgnoreChips();
		applyToController();

		const QStringList missing = bindObsKeys();
		result->setText(missing.isEmpty() ? text("Reels.Keys.Done")
						  : text("Reels.Keys.Missing").arg(missing.join(QStringLiteral("، "))));
		result->show();
	});

	lay->addWidget(note(text("Reels.Hotkeys"), page));
	lay->addStretch(1);
	timer->start(1000);
	auto *scroll = new QScrollArea;
	scroll->setWidget(page);
	scroll->setWidgetResizable(true);
	scroll->setFrameShape(QFrame::NoFrame);
	tabWidget->addTab(scroll, text("Dialog.Tab.Reels"));
}

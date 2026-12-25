/* The "Keys" tab of the settings window: every key used while recording is set here. Those of OBS (countdown,
 * stop, titles, split overlay, outro) are written straight into OBS; the plugin's own are the same settings as on
 * the other tabs. */
#include "zoominator-internal.hpp"

#include <obs-module.h>
#include <util/config-file.h>

#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <cstring>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace {

struct ObsAction {
	const char *hotkey; /* the name the hotkey was registered with */
	const char *label;  /* locale key */
	Qt::Key recommended;
};

constexpr ObsAction kObsActions[] = {
	{"zoominator.countdown_record", "Reels.Keys.Countdown", Qt::Key_9},
	{"OBSBasic.StopRecording", "Reels.Keys.Stop", Qt::Key_0},
	{"zoominator_titles.next", "Title.Next", Qt::Key_1},
	{"zoominator_titles.previous", "Title.Previous", Qt::Key_2},
	{"zoominator_titles.hide", "Title.Hide", Qt::Key_3},
	{"zoominator_split_overlay.play", "Split.Play", Qt::Key_4},
	{"zoominator_outro.toggle", "Outro.Toggle", Qt::Key_5},
};

/* The keys OBS can be given from this tab. */
constexpr std::pair<int, obs_key_t> kKeys[] = {
#define KEY(name) {Qt::Key_##name, OBS_KEY_##name}
	KEY(0),
	KEY(1),
	KEY(2),
	KEY(3),
	KEY(4),
	KEY(5),
	KEY(6),
	KEY(7),
	KEY(8),
	KEY(9),
	KEY(A),
	KEY(B),
	KEY(C),
	KEY(D),
	KEY(E),
	KEY(F),
	KEY(G),
	KEY(H),
	KEY(I),
	KEY(J),
	KEY(K),
	KEY(L),
	KEY(M),
	KEY(N),
	KEY(O),
	KEY(P),
	KEY(Q),
	KEY(R),
	KEY(S),
	KEY(T),
	KEY(U),
	KEY(V),
	KEY(W),
	KEY(X),
	KEY(Y),
	KEY(Z),
	KEY(F1),
	KEY(F2),
	KEY(F3),
	KEY(F4),
	KEY(F5),
	KEY(F6),
	KEY(F7),
	KEY(F8),
	KEY(F9),
	KEY(F10),
	KEY(F11),
	KEY(F12),
	KEY(F13),
	KEY(F14),
	KEY(F15),
	KEY(F16),
#undef KEY
	{Qt::Key_Insert, OBS_KEY_INSERT},
	{Qt::Key_Delete, OBS_KEY_DELETE},
	{Qt::Key_Home, OBS_KEY_HOME},
	{Qt::Key_End, OBS_KEY_END},
	{Qt::Key_PageUp, OBS_KEY_PAGEUP},
	{Qt::Key_PageDown, OBS_KEY_PAGEDOWN},
	{Qt::Key_Space, OBS_KEY_SPACE},
	{Qt::Key_Left, OBS_KEY_LEFT},
	{Qt::Key_Right, OBS_KEY_RIGHT},
	{Qt::Key_Up, OBS_KEY_UP},
	{Qt::Key_Down, OBS_KEY_DOWN},
	{Qt::Key_QuoteLeft, OBS_KEY_ASCIITILDE},
	{Qt::Key_Minus, OBS_KEY_MINUS},
	{Qt::Key_Equal, OBS_KEY_EQUAL},
};

constexpr obs_key_t kNumpad[] = {OBS_KEY_NUM0, OBS_KEY_NUM1, OBS_KEY_NUM2, OBS_KEY_NUM3, OBS_KEY_NUM4,
				 OBS_KEY_NUM5, OBS_KEY_NUM6, OBS_KEY_NUM7, OBS_KEY_NUM8, OBS_KEY_NUM9};

constexpr std::pair<Qt::KeyboardModifier, uint32_t> kModifiers[] = {
	{Qt::ControlModifier, INTERACT_CONTROL_KEY},
	{Qt::AltModifier, INTERACT_ALT_KEY},
	{Qt::ShiftModifier, INTERACT_SHIFT_KEY},
	{Qt::MetaModifier, INTERACT_COMMAND_KEY},
};

QString text(const char *key)
{
	return QString::fromUtf8(obs_module_text(key));
}

/* False when OBS cannot be given that key from here. */
bool toObs(const QKeySequence &seq, obs_key_combination_t &combo)
{
	const QKeyCombination pressed = seq[0];
	const Qt::KeyboardModifiers mods = pressed.keyboardModifiers();
	combo = {0, OBS_KEY_NONE};
	for (const auto &m : kModifiers)
		if (mods & m.first)
			combo.modifiers |= m.second;
	const int key = pressed.key();
	if ((mods & Qt::KeypadModifier) && key >= Qt::Key_0 && key <= Qt::Key_9)
		combo.key = kNumpad[key - Qt::Key_0];
	else
		for (const auto &k : kKeys)
			if (k.first == key)
				combo.key = k.second;
	return combo.key != OBS_KEY_NONE;
}

QKeySequence fromObs(const obs_key_combination_t &combo)
{
	Qt::KeyboardModifiers mods;
	for (const auto &m : kModifiers)
		if (combo.modifiers & m.second)
			mods |= m.first;
	for (int i = 0; i < 10; ++i)
		if (kNumpad[i] == combo.key)
			return QKeySequence(QKeyCombination(mods | Qt::KeypadModifier, Qt::Key(Qt::Key_0 + i)));
	for (const auto &k : kKeys)
		if (k.second == combo.key)
			return QKeySequence(QKeyCombination(mods, Qt::Key(k.first)));
	return QKeySequence();
}

/* All registered instances of an action (a source can exist more than once). */
std::vector<obs_hotkey_id> findHotkeys(const char *name)
{
	struct Finder {
		const char *name;
		std::vector<obs_hotkey_id> ids;
	} finder{name, {}};
	obs_enum_hotkeys(
		[](void *param, obs_hotkey_id id, obs_hotkey_t *hotkey) {
			auto *f = static_cast<Finder *>(param);
			const char *found = obs_hotkey_get_name(hotkey);
			if (found && strcmp(found, f->name) == 0)
				f->ids.push_back(id);
			return true;
		},
		&finder);
	return finder.ids;
}

QKeySequence boundKey(obs_hotkey_id id)
{
	struct Finder {
		obs_hotkey_id id;
		QKeySequence key;
	} finder{id, {}};
	obs_enum_hotkey_bindings(
		[](void *param, size_t, obs_hotkey_binding_t *binding) {
			auto *f = static_cast<Finder *>(param);
			if (obs_hotkey_binding_get_hotkey_id(binding) != f->id)
				return true;
			f->key = fromObs(obs_hotkey_binding_get_key_combination(binding));
			return false;
		},
		&finder);
	return finder.key;
}

/* OBS reads its own hotkeys back from the profile, and writes them there only from its Settings window. */
void saveStopKey(const obs_key_combination_t *combo)
{
	config_t *profile = obs_frontend_get_profile_config();
	if (!profile)
		return;
	obs_data_t *data = obs_data_create();
	obs_data_array_t *bindings = obs_data_array_create();
	if (combo) {
		obs_data_t *binding = obs_data_create();
		obs_data_set_string(binding, "key", obs_key_to_name(combo->key));
		obs_data_set_bool(binding, "control", (combo->modifiers & INTERACT_CONTROL_KEY) != 0);
		obs_data_set_bool(binding, "alt", (combo->modifiers & INTERACT_ALT_KEY) != 0);
		obs_data_set_bool(binding, "shift", (combo->modifiers & INTERACT_SHIFT_KEY) != 0);
		obs_data_set_bool(binding, "command", (combo->modifiers & INTERACT_COMMAND_KEY) != 0);
		obs_data_array_push_back(bindings, binding);
		obs_data_release(binding);
	}
	obs_data_set_array(data, "bindings", bindings);
	config_set_string(profile, "Hotkeys", "OBSBasic.StopRecording", obs_data_get_json(data));
	config_save(profile);
	obs_data_array_release(bindings);
	obs_data_release(data);
}

/* Replaces the keys of an action; an empty sequence removes them. */
bool bindObs(const ObsAction &action, const QKeySequence &seq)
{
	obs_key_combination_t combo = {0, OBS_KEY_NONE};
	if (!seq.isEmpty() && !toObs(seq, combo))
		return false;
	const size_t count = seq.isEmpty() ? 0 : 1;
	for (obs_hotkey_id id : findHotkeys(action.hotkey))
		obs_hotkey_load_bindings(id, &combo, count);
	if (strcmp(action.hotkey, "OBSBasic.StopRecording") == 0)
		saveStopKey(count ? &combo : nullptr);
	obs_frontend_save(); /* the sources' and the countdown's keys are saved with the scene collection */
	return true;
}

/* One line of the tab: an action, the box its key is pressed into and a button that removes the key. */
struct Row {
	QString name;
	QKeySequenceEdit *edit;
	QPushButton *clear;
};

} // namespace

void ZoominatorDialog::buildKeysTab()
{
	auto *page = new QWidget;
	auto *lay = new QVBoxLayout(page);
	lay->setContentsMargins(20, 16, 20, 20);
	lay->setSpacing(12);
	const auto note = [page](const QString &message) {
		auto *label = new QLabel(message, page);
		label->setWordWrap(true);
		return label;
	};
	lay->addWidget(note(text("Reels.Keys.About")));

	auto *grid = new QGridLayout;
	grid->setColumnStretch(1, 1);
	lay->addLayout(grid);
	auto *result = note(QString());
	auto rows = std::make_shared<std::vector<Row>>();

	const auto addRow = [&](const char *label) {
		const Row row{text(label), new QKeySequenceEdit(page), new QPushButton(text("Reels.Keys.Clear"), page)};
		const int line = (int)rows->size();
		grid->addWidget(new QLabel(row.name, page), line, 0);
		grid->addWidget(row.edit, line, 1);
		grid->addWidget(row.clear, line, 2);
		rows->push_back(row);
		/* Only one shortcut fits in the box: a further key press replaces the one already there. */
		QKeySequenceEdit *edit = row.edit;
		connect(edit, &QKeySequenceEdit::keySequenceChanged, edit, [edit](const QKeySequence &seq) {
			if (seq.count() > 1)
				edit->setKeySequence(QKeySequence(seq[seq.count() - 1]));
		});
		return row;
	};

	/* A newly chosen key: hide it from the key display, and say so if another action has it too. */
	const auto taken = [this, rows, result](const QKeySequenceEdit *edit) {
		const QKeySequence seq = edit->keySequence();
		result->clear();
		if (seq.isEmpty())
			return;
		for (const Row &other : *rows)
			if (other.edit != edit && other.edit->keySequence() == seq)
				result->setText(text("Reels.Keys.Twice").arg(other.name));
		const int combined = seq[0].toCombined();
		if (seq[0].keyboardModifiers() && !keyIgnoreQt.contains(combined) &&
		    keyIgnoreQt.size() < ZoominatorController::kMaxIgnoredKeys) {
			keyIgnoreQt.append(combined);
			rebuildKeyIgnoreChips();
		}
	};

	/* The actions OBS triggers. */
	std::vector<std::pair<Row, const ObsAction *>> obsRows;
	for (const ObsAction &action : kObsActions)
		obsRows.emplace_back(addRow(action.label), &action);

	/* The plugin's own keys: a second view of the boxes on the other tabs. */
	struct PluginKey {
		Row row;
		QKeySequenceEdit *original;
		Qt::Key recommended; /* 0: none */
	};
	std::vector<PluginKey> own;
	const auto addOwn = [&](const char *label, QKeySequenceEdit *original, Qt::Key recommended) {
		own.push_back({addRow(label), original, recommended});
	};
	addOwn("Reels.Keys.ZoomIn", editManualZoomIn, Qt::Key_X);
	addOwn("Reels.Keys.ZoomOut", editManualZoomOut, Qt::Key_Z);
	addOwn("Reels.Keys.FocusOn", editFocusOn, Qt::Key_W);
	addOwn("Reels.Keys.FocusOff", editFocusOff, Qt::Key_Q);
	addOwn("Reels.Keys.FocusToggle", editFocusToggle, Qt::Key(0));
	addOwn("Reels.Keys.Follow", editFollowToggleHotkey, Qt::Key_C);

	/* Shows what is set now, without disturbing the box that is being typed into. */
	const std::function<void()> refresh = [obsRows, own]() {
		for (const auto &[row, action] : obsRows) {
			const std::vector<obs_hotkey_id> ids = findHotkeys(action->hotkey);
			row.edit->setEnabled(!ids.empty());
			row.clear->setEnabled(!ids.empty());
			row.edit->setToolTip(ids.empty() ? text("Reels.Keys.NoSource") : QString());
			if (!row.edit->hasFocus()) {
				const QSignalBlocker block(row.edit);
				row.edit->setKeySequence(ids.empty() ? QKeySequence() : boundKey(ids.front()));
			}
		}
		for (const PluginKey &key : own) {
			if (!key.row.edit->hasFocus()) {
				const QSignalBlocker block(key.row.edit);
				key.row.edit->setKeySequence(key.original->keySequence());
			}
		}
	};

	for (const auto &[row, action] : obsRows) {
		QKeySequenceEdit *edit = row.edit;
		const ObsAction *what = action;
		connect(edit, &QKeySequenceEdit::editingFinished, this, [this, edit, what, taken, result, refresh]() {
			const std::vector<obs_hotkey_id> ids = findHotkeys(what->hotkey);
			if (ids.empty() || edit->keySequence().isEmpty() ||
			    edit->keySequence() == boundKey(ids.front()))
				return;
			if (bindObs(*what, edit->keySequence())) {
				taken(edit);
				applyToController();
			} else {
				result->setText(text("Reels.Keys.Unsupported"));
				const QSignalBlocker block(edit);
				edit->setKeySequence(boundKey(ids.front()));
			}
		});
		connect(row.clear, &QPushButton::clicked, this, [edit, what, refresh]() {
			bindObs(*what, QKeySequence());
			edit->clearFocus();
			refresh();
		});
	}
	for (const PluginKey &key : own) {
		QKeySequenceEdit *edit = key.row.edit;
		QKeySequenceEdit *original = key.original;
		connect(edit, &QKeySequenceEdit::editingFinished, this, [this, edit, original, taken]() {
			if (edit->keySequence().isEmpty() || edit->keySequence() == original->keySequence())
				return;
			original->setKeySequence(edit->keySequence());
			taken(edit);
			applyToController();
		});
		connect(key.row.clear, &QPushButton::clicked, this, [this, edit, original]() {
			edit->clear();
			original->clear();
			applyToController();
		});
	}

	auto *recommended = new QPushButton(text("Reels.Keys.Apply"), page);
	auto *buttons = new QHBoxLayout;
	buttons->addWidget(recommended);
	buttons->addStretch(1);
	lay->addLayout(buttons);
	lay->addWidget(result);
	lay->addStretch(1);

	connect(recommended, &QPushButton::clicked, this, [this, obsRows, own, taken, result, refresh]() {
		QStringList missing;
		for (const auto &[row, action] : obsRows) {
			const QKeySequence seq(QKeyCombination(Qt::AltModifier, action->recommended));
			if (findHotkeys(action->hotkey).empty())
				missing << row.name;
			bindObs(*action, seq);
			const QSignalBlocker block(row.edit);
			row.edit->setKeySequence(seq);
			taken(row.edit);
		}
		for (const PluginKey &key : own) {
			if (!key.recommended)
				continue;
			const QKeySequence seq(QKeyCombination(Qt::AltModifier, key.recommended));
			key.original->setKeySequence(seq);
			const QSignalBlocker block(key.row.edit);
			key.row.edit->setKeySequence(seq);
			taken(key.row.edit);
		}
		applyToController();
		refresh();
		result->setText(missing.isEmpty() ? text("Reels.Keys.Done")
						  : text("Reels.Keys.Missing").arg(missing.join(QStringLiteral("، "))));
	});

	/* Sources come and go, and the other tabs have the plugin's keys too. */
	auto *timer = new QTimer(page);
	connect(timer, &QTimer::timeout, page, [page, refresh]() {
		if (page->isVisible())
			refresh();
	});
	timer->start(500);
	refresh();

	auto *scroll = new QScrollArea;
	scroll->setWidget(page);
	scroll->setWidgetResizable(true);
	scroll->setFrameShape(QFrame::NoFrame);
	tabWidget->addTab(scroll, text("Dialog.Tab.Keys"));
}

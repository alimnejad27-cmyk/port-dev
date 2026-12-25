#pragma once

#include <functional>

#include <QDialog>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFrame;
class QHBoxLayout;
class QKeySequenceEdit;
class QLineEdit;
class QLabel;
class QListWidget;
class QPushButton;
class QSlider;
class QSpinBox;
class QTabWidget;
class QVBoxLayout;
struct calldata;

class ZoominatorDialog final : public QDialog {
	Q_OBJECT

public:
	explicit ZoominatorDialog(QWidget *parent = nullptr);

protected:
	void closeEvent(QCloseEvent *event) override;

private slots:
	void refreshLists();
	void applyToController();
	void browseSound(int slot);
	void resetSound(int slot);
	void playSoundPreview(int slot);
	void testZoom();
	void clearHotkey();
	void clearFollowToggleHotkey();
	void chooseMarkerColor();
	void chooseFrameColor(QPushButton *button);
	void setColorButton(QPushButton *button, uint32_t rgba);
	void populateSourcesTab();
	void applyPreset(const QString &id, bool horizontal);
	void savePreset(const QString &id, bool horizontal);
	void rebuildPresetRows();

private:
	void buildUi();
	void buildStartTab();
	void buildZoomTab();
	void buildMouseTab();
	void buildLookTab();
	void buildRecordTab();
	void buildReelsTab(); /* zoominator-reels-tab.cpp */
	void buildKeysTab();  /* zoominator-shortcuts-tab.cpp */
	void buildTargetSection(QWidget *page, QVBoxLayout *lay);
	void buildTriggerSection(QWidget *page, QVBoxLayout *lay);
	void buildZoomSection(QWidget *page, QVBoxLayout *lay);
	void buildMouseFollowSection(QWidget *page, QVBoxLayout *lay);
	void buildCanvasSection(QWidget *page, QVBoxLayout *lay);
	void buildTilt3dSection(QWidget *page, QVBoxLayout *lay);
	void buildCursorHaloSection(QWidget *page, QVBoxLayout *lay);
	void buildFrameSection(QWidget *page, QVBoxLayout *lay);
	void buildCamRingSection(QWidget *page, QVBoxLayout *lay);
	void buildFocusSection(QWidget *page, QVBoxLayout *lay);
	void buildCountdownSection(QWidget *page, QVBoxLayout *lay);
	void buildStatusHudSection(QWidget *page, QVBoxLayout *lay);
	void buildSoundSection(QWidget *page, QVBoxLayout *lay);
	void buildCursorRingSection(QWidget *page, QVBoxLayout *lay);
	void buildKeyDisplaySection(QWidget *page, QVBoxLayout *lay);
	void buildOutputScreenSection(QWidget *page, QVBoxLayout *lay);
	void buildGuideSection(QWidget *page, QVBoxLayout *lay);
	void buildDeveloperSection(QWidget *page, QVBoxLayout *lay);
	void buildPresetsTab();
	void buildSourcesTab();
	void loadFromController();
	void populateSources();
	void updateMarkerColorButton(const QColor &color);
	void updateTriggerRows();

	static void obsSourceChanged(void *data, struct calldata *cd);

	QTabWidget *tabWidget = nullptr;

	QComboBox *cmbSource = nullptr;
	QComboBox *cmbOutputScreen = nullptr;
	QLabel *lblOutputScreenStatus = nullptr;
	QComboBox *cmbMode = nullptr;
	QKeySequenceEdit *editFollowToggleHotkey = nullptr;
	QPushButton *btnClearFollowToggleHotkey = nullptr;
	QCheckBox *chkAutoZoomOut = nullptr;
	QKeySequenceEdit *editManualZoomIn = nullptr;
	QKeySequenceEdit *editManualZoomOut = nullptr;
	QKeySequenceEdit *editFocusToggle = nullptr;
	QKeySequenceEdit *editFocusOn = nullptr;
	QKeySequenceEdit *editFocusOff = nullptr;

	QComboBox *cmbTrigger = nullptr;
	QKeySequenceEdit *editHotkey = nullptr;
	QPushButton *btnClearHotkey = nullptr;
	QComboBox *cmbMouseBtn = nullptr;
	QCheckBox *chkCtrl = nullptr;
	QCheckBox *chkAlt = nullptr;
	QCheckBox *chkShift = nullptr;
	QCheckBox *chkWin = nullptr;
	QWidget *rowAutoWidget = nullptr;
	QWidget *rowManualKeysWidget = nullptr;
	QCheckBox *chkAutoClick = nullptr;
	QCheckBox *chkAutoTyping = nullptr;
	QCheckBox *chkCaretFollow = nullptr;
	QSpinBox *spAutoHold = nullptr;
	QComboBox *cmbEasing = nullptr;
	QCheckBox *chkLeftCtrl = nullptr;
	QCheckBox *chkRightCtrl = nullptr;
	QCheckBox *chkLeftAlt = nullptr;
	QCheckBox *chkRightAlt = nullptr;
	QCheckBox *chkLeftShift = nullptr;
	QCheckBox *chkRightShift = nullptr;
	QCheckBox *chkLeftWin = nullptr;
	QCheckBox *chkRightWin = nullptr;

	QDoubleSpinBox *spZoom = nullptr;
	QSpinBox *spIn = nullptr;
	QSpinBox *spOut = nullptr;
	QComboBox *cmbZoomAnchor = nullptr;
	QDoubleSpinBox *spFollowSpeed = nullptr;
	QSpinBox *spFollowEdgeZone = nullptr;
	QCheckBox *chkCenterFocus = nullptr;
	QCheckBox *chkPortraitCover = nullptr;
	QCheckBox *chkShowCursorMarker = nullptr;
	QCheckBox *chkShowMarkerWhenNotZoomed = nullptr;
	QSpinBox *spMarkerSize = nullptr;
	QSpinBox *spMarkerIdleSize = nullptr;
	QSpinBox *spMarkerOffX = nullptr;
	QSpinBox *spMarkerOffY = nullptr;
	QPushButton *btnMarkerOffReset = nullptr;
	QCheckBox *chkWheelZoom = nullptr;
	QCheckBox *chkIdleFollowX = nullptr;
	QCheckBox *chkTilt3d = nullptr;
	QCheckBox *chkTiltInvert = nullptr;
	QCheckBox *chkTiltInZoom = nullptr;
	QDoubleSpinBox *spTiltX = nullptr;
	QDoubleSpinBox *spTiltY = nullptr;
	QDoubleSpinBox *spTiltPersp = nullptr;
	QVBoxLayout *presetListLay[2] = {nullptr, nullptr};
	QComboBox *cmbWheelMod = nullptr;
	QDoubleSpinBox *spWheelStep = nullptr;
	QDoubleSpinBox *spWheelMax = nullptr;
	QDoubleSpinBox *spWheelExit = nullptr;
	QSpinBox *spMarkerThickness = nullptr;
	QPushButton *btnMarkerColor = nullptr;
	QCheckBox *chkFrame = nullptr;
	QPushButton *btnFrameColor = nullptr;
	QPushButton *btnFrameBg = nullptr;
	QPushButton *btnFrameBg2 = nullptr;
	QCheckBox *chkCamRing = nullptr;
	QComboBox *cmbCamSource = nullptr;
	QPushButton *btnCamColor = nullptr;
	QCheckBox *chkCamShadow = nullptr;
	QPushButton *btnCamShadowColor = nullptr;
	QSpinBox *spCamShadowBlur = nullptr;
	QSpinBox *spCamShadowX = nullptr;
	QSpinBox *spCamShadowY = nullptr;
	QSpinBox *spCamShadowPct = nullptr;
	QSpinBox *spCamRing = nullptr;
	QCheckBox *chkCamRainbow = nullptr;
	QSpinBox *spCamRainbowSec = nullptr;
	QSpinBox *spCamGlow = nullptr;
	QSpinBox *spCamGlowPct = nullptr;
	QSpinBox *spCamCorner = nullptr;
	QSlider *slCamCorner = nullptr;
	QCheckBox *chkCamLayout = nullptr;
	QSpinBox *spCamIdleX = nullptr;
	QSpinBox *spCamIdleY = nullptr;
	QSpinBox *spCamIdleSize = nullptr;
	QSpinBox *spCamZoomX = nullptr;
	QSpinBox *spCamZoomY = nullptr;
	QSpinBox *spCamZoomSize = nullptr;
	QPushButton *btnCamIdleTake = nullptr;
	QPushButton *btnCamZoomTake = nullptr;
	QComboBox *cmbFrameBgMode = nullptr;
	QSpinBox *spFrameBgAngle = nullptr;
	QSpinBox *spFrameBorder = nullptr;
	QSpinBox *spFrameRadius = nullptr;
	QSpinBox *spFrameGlow = nullptr;
	QSpinBox *spFrameGlowPct = nullptr;
	QCheckBox *chkFrameBgRainbow = nullptr;
	QCheckBox *chkFrameBorderRainbow = nullptr;
	QSpinBox *spFrameRainbowSec = nullptr;
	QCheckBox *chkFocus = nullptr;
	QCheckBox *chkFocusWhenNotZoomed = nullptr;
	QSpinBox *spFocusRadius = nullptr;
	QSpinBox *spFocusIdleRadius = nullptr;
	QComboBox *cmbFocusStyle = nullptr;
	std::function<void()> syncFocusFieldsFn;
	QSpinBox *spFocusBlur = nullptr;
	QSpinBox *spFocusDim = nullptr;
	QSpinBox *spFocusCone = nullptr;
	QCheckBox *chkDebug = nullptr;
	QSpinBox *spCountdown = nullptr;
	QCheckBox *chkCountdownDefault = nullptr;
	QCheckBox *chkCursorRing = nullptr;
	QCheckBox *chkCursorRingIdle = nullptr;
	QSpinBox *spCursorRingSize = nullptr;
	QSpinBox *spCursorRingPx = nullptr;
	QPushButton *btnCursorRingColor = nullptr;
	QCheckBox *chkCursorRingRainbow = nullptr;
	QSpinBox *spCursorRingSec = nullptr;
	QCheckBox *chkKeyDisplay = nullptr;
	QCheckBox *chkKeyDisplayAll = nullptr;
	QSpinBox *spKeyDisplaySize = nullptr;
	QSpinBox *spKeyDisplayY = nullptr;
	QDoubleSpinBox *spKeyDisplaySec = nullptr;
	QPushButton *btnKeyDisplayReset = nullptr;
	QPushButton *btnKeyIgnoreAdd = nullptr;
	QHBoxLayout *keyIgnoreChips = nullptr;
	QList<int> keyIgnoreQt;
	void rebuildKeyIgnoreChips();
	QCheckBox *chkGuide = nullptr;
	QSpinBox *spGuideTop = nullptr;
	QSpinBox *spGuideBottom = nullptr;
	QSpinBox *spGuideLeft = nullptr;
	QSpinBox *spGuideRight = nullptr;
	QCheckBox *chkStatusHud = nullptr;
	QComboBox *cmbStatusHudCorner = nullptr;
	QSpinBox *spRecLimit = nullptr;
	QCheckBox *chkSoundEnabled = nullptr;
	QCheckBox *chkSoundOn[4] = {nullptr, nullptr, nullptr, nullptr};
	QLineEdit *editSoundName[4] = {nullptr, nullptr, nullptr, nullptr};
	QSpinBox *spSoundVolume[4] = {nullptr, nullptr, nullptr, nullptr};
	QComboBox *cmbSoundTypingMode = nullptr;

	QListWidget *lstSources = nullptr;

	QLabel *lblStatus = nullptr;
	QPushButton *btnRefresh = nullptr;
	QPushButton *btnApply = nullptr;
	QPushButton *btnTest = nullptr;

	QWidget *rowHotkeyWidget = nullptr;
	QWidget *rowBehaviorWidget = nullptr;
	QWidget *rowMouseWidget = nullptr;
	QWidget *rowModifiersWidget = nullptr;

	bool loading = false;
};

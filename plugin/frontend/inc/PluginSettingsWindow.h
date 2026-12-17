#pragma once

#include <QComboBox>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QTabWidget>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <obs-frontend-api.h>
#include <SourcePartitionSelector.h>
#include <PartitionSettingsWidget.h>
#include <cstdint>
#include <functional>

class PluginSettingsWindow : public QWidget {
	Q_OBJECT
public:
	PluginSettingsWindow() = delete;

	explicit PluginSettingsWindow(QWidget *parent);

	~PluginSettingsWindow() override;

	PluginSettingsWindow(const PluginSettingsWindow &) = delete;

	PluginSettingsWindow(PluginSettingsWindow &&) = delete;

	PluginSettingsWindow &operator=(const PluginSettingsWindow &) = delete;

	PluginSettingsWindow &operator=(const PluginSettingsWindow &&) = delete;

	void prepareForShutdown();
	void setSceneSwitcherEnabled(bool enabled);
	[[nodiscard]] bool isSceneSwitcherEnabled() const;

signals:
	void sceneSwitcherEnabledChanged(bool enabled);

protected:
	void showEvent(QShowEvent *event) override;
	void hideEvent(QHideEvent *event) override;

private slots:
	void onPartitionSelectorValueChanged();
	void onPartitionClicked(int partition);
	void onPartitionFocused(int partition);
	void onPartitionSplitRequested(int partition);
	void onPartitionRemoveRequested(int partition);
	void onMaxBitrateChanged(int maxBitrate);
	void syncPartitionSceneNames();
	void evaluateSceneSwitcher();

private:
	enum class ConnectionMethodId : int { Upnp = 0, Relay = 1, PortForwarding = 2 };

	static constexpr int c_generalTabIndex = 0;
	static constexpr int c_sceneSwitcherTabIndex = 1;
	static constexpr int c_minWindowWidth = 700;
	static constexpr int c_minWindowHeight = 600;
	static constexpr int c_minSelectorWidth = 500;
	static constexpr int c_mainLayoutMargin = 12;
	static constexpr int c_mainLayoutSpacing = 12;
	static constexpr int c_tabLayoutMargin = 10;
	static constexpr int c_tabLayoutSpacing = 10;
	static constexpr int c_groupHorizontalMargin = 10;
	static constexpr int c_groupVerticalMargin = 8;
	static constexpr int c_groupSpacing = 8;
	static constexpr int c_toolbarSpacing = 6;
	static constexpr int c_smallSpacing = 4;
	static constexpr int c_headerMargin = 2;
	static constexpr int c_iconSize = 14;
	static constexpr int c_headerIconBoxSize = 16;
	static constexpr int c_toggleButtonMinWidth = 100;
	static constexpr int c_sourceComboMinWidth = 160;
	static constexpr int c_bitrateLabelMinWidth = 78;
	static constexpr int c_maxBitrateSpinMinWidth = 115;
	static constexpr int c_minBitrateRange = 500;
	static constexpr int c_maxBitrateRange = 1'000'000;
	static constexpr int c_defaultMaxBitrate = 10'000;
	static constexpr int c_maxBitrateStep = 1000;
	static constexpr uint64_t c_bpsToKbpsDivisor = 1000ULL;
	static constexpr uint64_t c_bpsToKbpsRounding = 500ULL;
	static constexpr int c_refreshSourcesDebounceMs = 750;
	static constexpr int c_relaySettingsSaveDebounceMs = 500;
	static constexpr int c_availabilityPollIntervalMs = 1000;
	static constexpr int c_sceneSwitcherSaveDebounceMs = 200;
	static constexpr int c_sceneSwitcherPollIntervalMs = 200;
	static constexpr int c_hintTextAlpha = 165;
	static constexpr int c_bitrateTextAlpha = 175;

	static void onFrontendEvent(obs_frontend_event event, void *data);

	void setFocusedPartition(int partition);
	void saveConnectionSettings();
	void loadSceneSwitcherSettings();
	void scheduleSaveSceneSwitcherSettings();
	void saveSceneSwitcherSettings();
	void refreshQuickIrlSources();
	void updateSceneSwitcherTimerState();
	void refreshCurrentSceneName();
	void updateSceneSwitcherToggleButton() const;
	void refreshIcons() const;

	QTabWidget *m_tabs{nullptr};
	QPushButton *m_sceneSwitcherEnabledButton{nullptr};
	QComboBox *m_sourceComboBox{nullptr};
	QLabel *m_currentBitrateLabel{nullptr};
	QLabel *m_hintLabel{nullptr};
	QLabel *m_partitionsIconLabel{nullptr};
	QLabel *m_partitionsHeaderLabel{nullptr};
	QSpinBox *m_maxBitrateSpinBox{nullptr};
	QToolButton *m_addSplitButton{nullptr};
	QToolButton *m_resetSplitsButton{nullptr};

	SourcePartitionSelector *m_sourcePartitionSelector;
	QScrollArea *m_partitionScrollArea;
	QWidget *m_partitionScrollContent;
	QVBoxLayout *m_partitionSettingsLayout;
	QList<PartitionSettingsWidget *> m_partitionSettings;
	QVBoxLayout *m_mainLayout;
	QTimer *m_refreshSourcesTimer;
	QTimer *m_relaySettingsSaveTimer{nullptr};
	QTimer *m_availabilityTimer{nullptr};
	std::function<void()> m_refreshAvailability;
	QTimer *m_sceneSwitcherSaveTimer;
	QTimer *m_sceneSwitcherTimer;
	QString m_savedConnectionMethod;
	QString m_savedRelayUrl;
	QString m_savedRelayApiKey;
	QString m_selectedSourceName;
	QString m_currentSceneName;
	uint64_t m_sourceEditSignalKey{0};
	int m_focusedPartitionSettings = -1;
	bool m_sceneSwitcherEnabled = false;
	bool m_ignoreHoverFocus = false;
	bool m_loadingSceneSwitcherSettings = false;
	bool m_shutdownPrepared = false;
};

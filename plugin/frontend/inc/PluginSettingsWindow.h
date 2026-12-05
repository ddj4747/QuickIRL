#pragma once

#include <QLabel>
#include <QScrollArea>
#include <QSpinBox>
#include <QTabWidget>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <obs-frontend-api.h>
#include <SourcePartitionSelector.h>
#include <PartitionSettingsWidget.h>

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

protected:
	void hideEvent(QHideEvent *event) override;

private slots:
	void onPartitionSelectorValueChanged();
	void onPartitionClicked(int partition);
	void onPartitionFocused(int partition);
	void onPartitionSplitRequested(int partition);
	void onPartitionRemoveRequested(int partition);
	void onMaxBitrateChanged(int maxBitrate);
	void syncPartitionSceneNames();

private:
	static void onFrontendEvent(obs_frontend_event event, void *data);

	void setFocusedPartition(int partition);
	void saveConnectionSettings();
	void loadSceneSwitcherSettings();
	void scheduleSaveSceneSwitcherSettings();
	void saveSceneSwitcherSettings();
	void refreshIcons() const;

	QTabWidget *m_tabs{nullptr};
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
	QTimer *m_sceneSwitcherSaveTimer;
	QString m_savedConnectionMethod;
	QString m_savedRelayUrl;
	QString m_savedRelayApiKey;
	int m_focusedPartitionSettings = -1;
	bool m_ignoreHoverFocus = false;
	bool m_loadingSceneSwitcherSettings = false;
};

#include <PluginSettingsWindow.h>
#include <PluginFrontend.h>
#include <PluginSource.h>
#include <PortForwardUtils.h>
#include <obs-helpers.h>
#include <plugin-support.h>
#include <QButtonGroup>
#include <QFont>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMetaObject>
#include <QPushButton>
#include <QRadioButton>
#include <QSignalBlocker>
#include <QTabWidget>
#include <QTimer>
#include <obs.h>
#include <algorithm>

PluginSettingsWindow::PluginSettingsWindow(QWidget *parent)
	: QWidget(parent, Qt::Window),
	  m_sourcePartitionSelector(new SourcePartitionSelector(this, 0, c_defaultMaxBitrate)),
	  m_partitionScrollArea(new QScrollArea(this)),
	  m_partitionScrollContent(new QWidget(this)),
	  m_partitionSettingsLayout(new QVBoxLayout(m_partitionScrollContent)),
	  m_mainLayout(new QVBoxLayout(this)),
	  m_refreshSourcesTimer(new QTimer(this)),
	  m_sceneSwitcherSaveTimer(new QTimer(this)),
	  m_sceneSwitcherTimer(new QTimer(this)) {

	setWindowTitle(QStringLiteral("%1 Settings").arg(PLUGIN_DISPLAY_NAME));

	m_mainLayout->setContentsMargins(c_mainLayoutMargin, c_mainLayoutMargin, c_mainLayoutMargin,
					 c_mainLayoutMargin);
	m_mainLayout->setSpacing(c_mainLayoutSpacing);
	m_mainLayout->setAlignment(Qt::AlignTop);

	m_partitionSettingsLayout->setContentsMargins(0, 0, c_smallSpacing, 0);
	m_partitionSettingsLayout->setSpacing(c_groupSpacing);
	m_partitionSettingsLayout->setAlignment(Qt::AlignTop);

	m_partitionScrollArea->setWidget(m_partitionScrollContent);
	m_partitionScrollArea->setWidgetResizable(true);
	m_partitionScrollArea->setFrameShape(QFrame::NoFrame);
	m_partitionScrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

	m_tabs = new QTabWidget(this);
	QWidget *const generalTab = new QWidget(m_tabs);
	QWidget *const sceneSwitcherTab = new QWidget(m_tabs);
	QVBoxLayout *const generalLayout = new QVBoxLayout(generalTab);
	QGroupBox *const connectionGroup = new QGroupBox(QStringLiteral("Connection"), generalTab);
	QVBoxLayout *const connectionLayout = new QVBoxLayout(connectionGroup);
	QButtonGroup *const connectionMethods = new QButtonGroup(connectionGroup);
	QRadioButton *const upnpButton = new QRadioButton(QStringLiteral("UPnP"), connectionGroup);
	QRadioButton *const relayButton = new QRadioButton(QStringLiteral("Relay server"), connectionGroup);
	QRadioButton *const portForwardingButton = new QRadioButton(QStringLiteral("Port forwarding"), connectionGroup);

	connectionMethods->addButton(upnpButton, static_cast<int>(ConnectionMethodId::Upnp));
	connectionMethods->addButton(relayButton, static_cast<int>(ConnectionMethodId::Relay));
	connectionMethods->addButton(portForwardingButton, static_cast<int>(ConnectionMethodId::PortForwarding));
	connectionLayout->addWidget(upnpButton);
	QLabel *const upnpUnavailable =
		new QLabel(QStringLiteral("UPnP is unavailable. Enable it on your router or configure a relay server."),
			   connectionGroup);
	upnpUnavailable->setWordWrap(true);
	connectionLayout->addWidget(upnpUnavailable);
	connectionLayout->addWidget(relayButton);

	QWidget *const relaySettings = new QWidget(connectionGroup);
	QFormLayout *const relayLayout = new QFormLayout(relaySettings);
	QLineEdit *const relayAddress = new QLineEdit(relaySettings);
	QLineEdit *const relayApiKey = new QLineEdit(relaySettings);
	relayAddress->setPlaceholderText(QStringLiteral("https://relay.example.com:8080"));
	relayApiKey->setEchoMode(QLineEdit::Password);
	relayLayout->addRow(QStringLiteral("Relay server URL"), relayAddress);
	relayLayout->addRow(QStringLiteral("Relay API key"), relayApiKey);
	QLabel *const relayPlaybackNotice = new QLabel(
		QStringLiteral(
			"OBS reads relay video over SRT, so the relay's SRT ports must be reachable over UDP (default 8890, and 5001 for SRTLA)."),
		relaySettings);
	relayPlaybackNotice->setWordWrap(true);
	relayLayout->addRow(relayPlaybackNotice);
	connectionLayout->addWidget(relaySettings);
	connectionLayout->addWidget(portForwardingButton);
	QLabel *const manualForwardingUnavailable = new QLabel(
		QStringLiteral("Manual port forwarding is not available yet. Choose UPnP or configure a relay server."),
		connectionGroup);
	manualForwardingUnavailable->setWordWrap(true);
	connectionLayout->addWidget(manualForwardingUnavailable);
	generalLayout->addWidget(connectionGroup);
	generalLayout->addStretch();

	obs_data_t *const settings = PluginFrontend::get()->getSettingsObject();
	m_savedConnectionMethod = QString::fromUtf8(obs_data_get_string(settings, "connectionMethod"));
	m_savedRelayUrl = QString::fromUtf8(obs_data_get_string(settings, "relayServerUrl"));
	m_savedRelayApiKey = QString::fromUtf8(obs_data_get_string(settings, "relayServerApiKey"));
	m_refreshSourcesTimer->setSingleShot(true);
	m_refreshSourcesTimer->setInterval(c_refreshSourcesDebounceMs);
	connect(m_refreshSourcesTimer, &QTimer::timeout, this, &PluginSource::refreshConnections);
	relayAddress->setText(QString::fromUtf8(obs_data_get_string(settings, "relayServerUrl")));
	relayApiKey->setText(QString::fromUtf8(obs_data_get_string(settings, "relayServerApiKey")));

	m_refreshAvailability = [settings, upnpButton, relayButton, portForwardingButton, relaySettings,
				 upnpUnavailable, manualForwardingUnavailable]() {
		if (!PluginFrontend::isRunning()) {
			return;
		}

		const bool available = PortForwarder::isForwardingPossible();
		upnpButton->setEnabled(available);
#ifdef __APPLE__
		upnpUnavailable->setText(
			PortForwarder::isLocalNetworkBlocked()
				? QStringLiteral(
					  "UPnP discovery is blocked by macOS Local Network privacy. Allow OBS under System Settings -> Privacy & Security -> Local Network (retrying automatically), or configure a relay server.")
				: QStringLiteral(
					  "UPnP is unavailable. Enable it on your router, allow Local Network access for OBS, or configure a relay server."));
#endif
		upnpUnavailable->setVisible(!available);

		const bool hasSelection = obs_data_has_user_value(settings, "connectionMethod");
		const QString method = QString::fromUtf8(obs_data_get_string(settings, "connectionMethod"));

		if ((!hasSelection || method == QStringLiteral("upnp")) && available) {
			upnpButton->setChecked(true);
		} else if (method == QStringLiteral("port_forwarding")) {
			portForwardingButton->setChecked(true);
		} else {
			relayButton->setChecked(true);
		}

		relaySettings->setVisible(relayButton->isChecked());
		manualForwardingUnavailable->setVisible(portForwardingButton->isChecked());
	};

	m_refreshAvailability();

	connect(connectionMethods, &QButtonGroup::idClicked, this,
		[this, settings, relaySettings, relayButton, manualForwardingUnavailable](const int id) {
			if (!PluginFrontend::isRunning()) {
				return;
			}

			const auto selectedMethod = static_cast<ConnectionMethodId>(id);
			const char *const method =
				selectedMethod == ConnectionMethodId::Upnp
					? "upnp"
					: (selectedMethod == ConnectionMethodId::Relay ? "relay" : "port_forwarding");
			obs_data_set_string(settings, "connectionMethod", method);
			relaySettings->setVisible(relayButton->isChecked());
			manualForwardingUnavailable->setVisible(selectedMethod == ConnectionMethodId::PortForwarding);
			saveConnectionSettings();
		});
	m_relaySettingsSaveTimer = new QTimer(generalTab);
	m_relaySettingsSaveTimer->setSingleShot(true);
	m_relaySettingsSaveTimer->setInterval(c_relaySettingsSaveDebounceMs);
	connect(m_relaySettingsSaveTimer, &QTimer::timeout, this, [this]() {
		if (PluginFrontend::isRunning()) {
			saveConnectionSettings();
		}
	});

	connect(relayAddress, &QLineEdit::textChanged, this, [this, settings](const QString &text) {
		if (!PluginFrontend::isRunning()) {
			return;
		}

		obs_data_set_string(settings, "relayServerUrl", text.toUtf8().constData());
		m_relaySettingsSaveTimer->start();
	});
	connect(relayApiKey, &QLineEdit::textChanged, this, [this, settings](const QString &text) {
		if (!PluginFrontend::isRunning()) {
			return;
		}

		obs_data_set_string(settings, "relayServerApiKey", text.toUtf8().constData());
		m_relaySettingsSaveTimer->start();
	});
	const auto saveRelaySettings = [this]() {
		m_relaySettingsSaveTimer->stop();
		if (PluginFrontend::isRunning()) {
			saveConnectionSettings();
		}
	};
	connect(relayAddress, &QLineEdit::editingFinished, this, saveRelaySettings);
	connect(relayApiKey, &QLineEdit::editingFinished, this, saveRelaySettings);

	m_availabilityTimer = new QTimer(generalTab);
	m_availabilityTimer->setInterval(c_availabilityPollIntervalMs);
	connect(m_availabilityTimer, &QTimer::timeout, this, [this]() {
		if (m_refreshAvailability) {
			m_refreshAvailability();
		}
	});

	QVBoxLayout *const sceneSwitcherLayout = new QVBoxLayout(sceneSwitcherTab);
	sceneSwitcherLayout->setContentsMargins(c_tabLayoutMargin, c_tabLayoutMargin, c_tabLayoutMargin,
						c_tabLayoutMargin);
	sceneSwitcherLayout->setSpacing(c_tabLayoutSpacing);

	QGroupBox *const switcherControlGroup = new QGroupBox(QStringLiteral("Source & Status"), sceneSwitcherTab);
	QHBoxLayout *const switcherControlLayout = new QHBoxLayout(switcherControlGroup);
	switcherControlLayout->setContentsMargins(c_groupHorizontalMargin, c_groupVerticalMargin,
						  c_groupHorizontalMargin, c_groupVerticalMargin);
	switcherControlLayout->setSpacing(c_groupSpacing);

	m_sceneSwitcherEnabledButton = new QPushButton(QStringLiteral("Disabled"), switcherControlGroup);
	m_sceneSwitcherEnabledButton->setCheckable(true);
	m_sceneSwitcherEnabledButton->setIconSize(QSize(c_iconSize, c_iconSize));
	m_sceneSwitcherEnabledButton->setMinimumWidth(c_toggleButtonMinWidth);
	m_sceneSwitcherEnabledButton->setToolTip(QStringLiteral("Enable or disable automatic scene switching"));

	QLabel *const sourceLabel = new QLabel(QStringLiteral("QuickIRL Source:"), switcherControlGroup);
	m_sourceComboBox = new QComboBox(switcherControlGroup);
	m_sourceComboBox->setIconSize(QSize(c_iconSize, c_iconSize));
	m_sourceComboBox->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	m_sourceComboBox->setMinimumWidth(c_sourceComboMinWidth);
	m_sourceComboBox->setPlaceholderText(QStringLiteral("No QuickIRL sources found"));

	m_currentBitrateLabel = new QLabel(QStringLiteral("—"), switcherControlGroup);
	m_currentBitrateLabel->setMinimumWidth(c_bitrateLabelMinWidth);
	m_currentBitrateLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
	m_currentBitrateLabel->setToolTip(QStringLiteral("Current bitrate of the selected QuickIRL source"));

	switcherControlLayout->addWidget(m_sceneSwitcherEnabledButton);
	switcherControlLayout->addSpacing(c_smallSpacing);
	switcherControlLayout->addWidget(sourceLabel);
	switcherControlLayout->addWidget(m_sourceComboBox, 1);
	switcherControlLayout->addWidget(m_currentBitrateLabel);

	QGroupBox *const rangeGroup = new QGroupBox(QStringLiteral("Bitrate Ranges"), sceneSwitcherTab);
	QVBoxLayout *const rangeGroupLayout = new QVBoxLayout(rangeGroup);
	rangeGroupLayout->setContentsMargins(c_tabLayoutMargin, c_tabLayoutMargin, c_tabLayoutMargin,
					     c_tabLayoutMargin);
	rangeGroupLayout->setSpacing(c_groupSpacing);

	QHBoxLayout *const rangeToolbarLayout = new QHBoxLayout();
	rangeToolbarLayout->setContentsMargins(0, 0, 0, 0);
	rangeToolbarLayout->setSpacing(c_toolbarSpacing);

	m_hintLabel = new QLabel(
		QStringLiteral(
			"Click the slider track to add a split, drag handles to adjust, or right-click to remove."),
		rangeGroup);
	m_hintLabel->setWordWrap(true);

	obs_data_set_default_int(settings, "sceneSwitcherMaxBitrate", c_defaultMaxBitrate);
	const int savedMaxBitrate = std::clamp(static_cast<int>(obs_data_get_int(settings, "sceneSwitcherMaxBitrate")),
					       c_minBitrateRange, c_maxBitrateRange);
	m_sourcePartitionSelector->setMaxValue(savedMaxBitrate);

	QLabel *const maxBitrateLabel = new QLabel(QStringLiteral("Max:"), rangeGroup);
	m_maxBitrateSpinBox = new QSpinBox(rangeGroup);
	m_maxBitrateSpinBox->setRange(c_minBitrateRange, c_maxBitrateRange);
	m_maxBitrateSpinBox->setSingleStep(c_maxBitrateStep);
	m_maxBitrateSpinBox->setSuffix(QStringLiteral(" kbps"));
	m_maxBitrateSpinBox->setKeyboardTracking(false);
	m_maxBitrateSpinBox->setValue(savedMaxBitrate);
	m_maxBitrateSpinBox->setMinimumWidth(c_maxBitrateSpinMinWidth);
	m_maxBitrateSpinBox->setToolTip(QStringLiteral("Maximum bitrate for the scene switcher range"));

	m_addSplitButton = new QToolButton(rangeGroup);
	m_addSplitButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
	m_addSplitButton->setAutoRaise(true);
	m_addSplitButton->setIconSize(QSize(c_iconSize, c_iconSize));
	m_addSplitButton->setText(QStringLiteral("Add Split"));
	m_addSplitButton->setToolTip(QStringLiteral("Split the selected bitrate partition in half"));

	m_resetSplitsButton = new QToolButton(rangeGroup);
	m_resetSplitsButton->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
	m_resetSplitsButton->setAutoRaise(true);
	m_resetSplitsButton->setIconSize(QSize(c_iconSize, c_iconSize));
	m_resetSplitsButton->setText(QStringLiteral("Reset"));
	m_resetSplitsButton->setToolTip(QStringLiteral("Remove all split points"));

	rangeToolbarLayout->addWidget(m_hintLabel, 1);
	rangeToolbarLayout->addWidget(maxBitrateLabel);
	rangeToolbarLayout->addWidget(m_maxBitrateSpinBox);
	rangeToolbarLayout->addSpacing(c_smallSpacing);
	rangeToolbarLayout->addWidget(m_addSplitButton);
	rangeToolbarLayout->addWidget(m_resetSplitsButton);

	rangeGroupLayout->addLayout(rangeToolbarLayout);
	rangeGroupLayout->addWidget(m_sourcePartitionSelector);

	QHBoxLayout *const partitionsHeaderLayout = new QHBoxLayout();
	partitionsHeaderLayout->setContentsMargins(c_headerMargin, c_headerMargin, c_headerMargin, 0);
	partitionsHeaderLayout->setSpacing(c_toolbarSpacing);

	m_partitionsIconLabel = new QLabel(sceneSwitcherTab);
	m_partitionsIconLabel->setFixedSize(c_headerIconBoxSize, c_headerIconBoxSize);
	m_partitionsIconLabel->setAlignment(Qt::AlignCenter);

	m_partitionsHeaderLabel = new QLabel(QStringLiteral("Partitions (1)"), sceneSwitcherTab);
	QFont headerFont = m_partitionsHeaderLabel->font();
	headerFont.setBold(true);
	m_partitionsHeaderLabel->setFont(headerFont);

	partitionsHeaderLayout->addWidget(m_partitionsIconLabel);
	partitionsHeaderLayout->addWidget(m_partitionsHeaderLabel);
	partitionsHeaderLayout->addStretch(1);

	sceneSwitcherLayout->addWidget(switcherControlGroup);
	sceneSwitcherLayout->addWidget(rangeGroup);
	sceneSwitcherLayout->addLayout(partitionsHeaderLayout);
	sceneSwitcherLayout->addWidget(m_partitionScrollArea, 1);

	m_tabs->addTab(generalTab, QStringLiteral("General"));
	m_tabs->addTab(sceneSwitcherTab, QStringLiteral("Scene Switcher"));
	m_mainLayout->addWidget(m_tabs, 1);

	refreshIcons();

	setMinimumWidth(c_minWindowWidth);
	setMinimumHeight(c_minWindowHeight);

	m_sceneSwitcherSaveTimer->setSingleShot(true);
	m_sceneSwitcherSaveTimer->setInterval(c_sceneSwitcherSaveDebounceMs);
	connect(m_sceneSwitcherSaveTimer, &QTimer::timeout, this, &PluginSettingsWindow::saveSceneSwitcherSettings);

	m_sceneSwitcherTimer->setInterval(c_sceneSwitcherPollIntervalMs);
	connect(m_sceneSwitcherTimer, &QTimer::timeout, this, &PluginSettingsWindow::evaluateSceneSwitcher);

	connect(m_sceneSwitcherEnabledButton, &QPushButton::toggled, this,
		&PluginSettingsWindow::setSceneSwitcherEnabled);
	connect(m_sourceComboBox, &QComboBox::currentTextChanged, this, [this](const QString &sourceName) {
		m_selectedSourceName = sourceName;
		scheduleSaveSceneSwitcherSettings();
		evaluateSceneSwitcher();
	});

	connect(m_maxBitrateSpinBox, &QSpinBox::valueChanged, this, &PluginSettingsWindow::onMaxBitrateChanged);
	connect(m_addSplitButton, &QToolButton::clicked, this, [this]() {
		const int target = m_focusedPartitionSettings >= 0 ? m_focusedPartitionSettings : 0;
		onPartitionSplitRequested(target);
	});
	connect(m_resetSplitsButton, &QToolButton::clicked, this, [this]() {
		m_sourcePartitionSelector->clearHandles();
		setFocusedPartition(0);
	});

	connect(m_sourcePartitionSelector, &SourcePartitionSelector::onValuesChanged, this,
		&PluginSettingsWindow::onPartitionSelectorValueChanged);
	connect(m_sourcePartitionSelector, &SourcePartitionSelector::onPartitionClicked, this,
		&PluginSettingsWindow::onPartitionClicked);

	loadSceneSwitcherSettings();
	refreshQuickIrlSources();
	onPartitionClicked(0);

	m_sourcePartitionSelector->setMinimumWidth(c_minSelectorWidth);
	setLayout(m_mainLayout);

	m_sourceEditSignalKey = obs_helpers::connectSourceEditSignals([this](const calldata_t *cd) {
		if (!cd) {
			return;
		}
		auto *source = static_cast<obs_source_t *>(calldata_ptr(cd, "source"));
		if (source) {
			const char *id = obs_source_get_id(source);
			if (!id || strcmp(id, PluginSource::id()) != 0) {
				return;
			}
		}

		const char *prev = calldata_string(cd, "prev_name");
		const char *next = calldata_string(cd, "new_name");
		const QString previousName = prev ? QString::fromUtf8(prev) : QString();
		const QString nextName = next ? QString::fromUtf8(next) : QString();

		QMetaObject::invokeMethod(
			this,
			[this, previousName, nextName]() {
				if (m_shutdownPrepared) {
					return;
				}
				if (!previousName.isEmpty() && !nextName.isEmpty() &&
				    m_selectedSourceName == previousName) {
					m_selectedSourceName = nextName;
					scheduleSaveSceneSwitcherSettings();
				}
				refreshQuickIrlSources();
			},
			Qt::QueuedConnection);
	});

	obs_frontend_add_event_callback(onFrontendEvent, this);
	refreshCurrentSceneName();
	updateSceneSwitcherTimerState();
}

PluginSettingsWindow::~PluginSettingsWindow() {
	prepareForShutdown();
}

void PluginSettingsWindow::prepareForShutdown() {
	if (m_shutdownPrepared) {
		return;
	}
	m_shutdownPrepared = true;

	if (m_availabilityTimer) {
		m_availabilityTimer->stop();
	}
	if (m_refreshSourcesTimer) {
		m_refreshSourcesTimer->stop();
	}
	if (m_relaySettingsSaveTimer && m_relaySettingsSaveTimer->isActive()) {
		m_relaySettingsSaveTimer->stop();
		if (PluginFrontend::isRunning()) {
			saveConnectionSettings();
		}
	}
	if (m_sceneSwitcherTimer) {
		m_sceneSwitcherTimer->stop();
	}
	if (m_sceneSwitcherSaveTimer && m_sceneSwitcherSaveTimer->isActive()) {
		m_sceneSwitcherSaveTimer->stop();
		saveSceneSwitcherSettings();
	}

	obs_helpers::disconnectSourceEditSignals(m_sourceEditSignalKey);
	m_sourceEditSignalKey = 0;
	obs_frontend_remove_event_callback(onFrontendEvent, this);
}

void PluginSettingsWindow::updateSceneSwitcherTimerState() {
	if (!m_sceneSwitcherTimer) {
		return;
	}

	if (!m_shutdownPrepared && (m_sceneSwitcherEnabled || isVisible())) {
		if (!m_sceneSwitcherTimer->isActive()) {
			m_sceneSwitcherTimer->start();
		}
	} else if (m_sceneSwitcherTimer->isActive()) {
		m_sceneSwitcherTimer->stop();
	}
}

void PluginSettingsWindow::refreshCurrentSceneName() {
	if (obs_source_t *const currentScene = obs_frontend_get_current_scene()) {
		const char *const currentName = obs_source_get_name(currentScene);
		m_currentSceneName = currentName ? QString::fromUtf8(currentName) : QString();
		obs_source_release(currentScene);
	} else {
		m_currentSceneName.clear();
	}
}

void PluginSettingsWindow::setSceneSwitcherEnabled(const bool enabled) {
	const bool changed = (m_sceneSwitcherEnabled != enabled);
	m_sceneSwitcherEnabled = enabled;

	if (m_sceneSwitcherEnabledButton) {
		const QSignalBlocker blocker(m_sceneSwitcherEnabledButton);
		m_sceneSwitcherEnabledButton->setChecked(enabled);
	}
	updateSceneSwitcherToggleButton();
	updateSceneSwitcherTimerState();

	if (changed) {
		emit sceneSwitcherEnabledChanged(enabled);
		if (!m_loadingSceneSwitcherSettings) {
			saveSceneSwitcherSettings();
		}
		if (enabled) {
			evaluateSceneSwitcher();
		}
	}
}

bool PluginSettingsWindow::isSceneSwitcherEnabled() const {
	return m_sceneSwitcherEnabled;
}

void PluginSettingsWindow::showEvent(QShowEvent *event) {
	QWidget::showEvent(event);
	if (!m_shutdownPrepared) {
		if (m_refreshAvailability) {
			m_refreshAvailability();
		}
		if (m_availabilityTimer) {
			m_availabilityTimer->start();
		}
	}
	updateSceneSwitcherTimerState();
	evaluateSceneSwitcher();
}

void PluginSettingsWindow::hideEvent(QHideEvent *event) {
	if (m_availabilityTimer) {
		m_availabilityTimer->stop();
	}
	if (m_relaySettingsSaveTimer && m_relaySettingsSaveTimer->isActive()) {
		m_relaySettingsSaveTimer->stop();
		if (PluginFrontend::isRunning()) {
			saveConnectionSettings();
		}
	}
	if (!m_shutdownPrepared && m_refreshSourcesTimer && m_refreshSourcesTimer->isActive()) {
		m_refreshSourcesTimer->stop();
		PluginSource::refreshConnections();
	}
	if (m_sceneSwitcherSaveTimer && m_sceneSwitcherSaveTimer->isActive()) {
		m_sceneSwitcherSaveTimer->stop();
		saveSceneSwitcherSettings();
	}
	QWidget::hideEvent(event);
	updateSceneSwitcherTimerState();
}

void PluginSettingsWindow::onFrontendEvent(const obs_frontend_event event, void *data) {
	auto *window = static_cast<PluginSettingsWindow *>(data);
	if (event == OBS_FRONTEND_EVENT_THEME_CHANGED) {
		window->refreshIcons();
		window->refreshQuickIrlSources();
	} else if (event == OBS_FRONTEND_EVENT_SCENE_CHANGED || event == OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED ||
		   event == OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP ||
		   event == OBS_FRONTEND_EVENT_STUDIO_MODE_ENABLED ||
		   event == OBS_FRONTEND_EVENT_STUDIO_MODE_DISABLED) {
		window->refreshCurrentSceneName();
	} else if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING ||
		   event == OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED) {
		window->refreshCurrentSceneName();
		window->refreshQuickIrlSources();
	}
}

void PluginSettingsWindow::updateSceneSwitcherToggleButton() const {
	if (!m_sceneSwitcherEnabledButton) {
		return;
	}

	m_sceneSwitcherEnabledButton->setText(m_sceneSwitcherEnabled ? QStringLiteral("Enabled")
								     : QStringLiteral("Disabled"));
	if (m_sceneSwitcherEnabled) {
		m_sceneSwitcherEnabledButton->setIcon(QIcon(QStringLiteral(":/res/images/streaming-active.svg")));
	} else {
		m_sceneSwitcherEnabledButton->setIcon(
			QIcon(obs_frontend_is_theme_dark() ? QStringLiteral("theme:Dark/streaming-inactive.svg")
							   : QStringLiteral(":/res/images/streaming-inactive.svg")));
	}
}

void PluginSettingsWindow::refreshIcons() const {
	if (m_tabs) {
		m_tabs->setTabIcon(c_generalTabIndex,
				   obs_helpers::getIconFromPath(QStringLiteral("settings/general.svg")));
		m_tabs->setTabIcon(c_sceneSwitcherTabIndex,
				   obs_helpers::getIconFromPath(QStringLiteral("sources/scene.svg")));
	}
	updateSceneSwitcherToggleButton();
	if (m_addSplitButton) {
		m_addSplitButton->setIcon(obs_helpers::getIconFromPath(QStringLiteral("plus.svg")));
	}
	if (m_resetSplitsButton) {
		m_resetSplitsButton->setIcon(obs_helpers::getIconFromPath(QStringLiteral("revert.svg")));
	}
	if (m_partitionsIconLabel) {
		m_partitionsIconLabel->setPixmap(obs_helpers::getIconFromPath(QStringLiteral("sources/scene.svg"))
							 .pixmap(c_iconSize, c_iconSize));
	}
	if (m_hintLabel) {
		QPalette hintPalette = palette();
		QColor hintColor = hintPalette.color(QPalette::Text);
		hintColor.setAlpha(c_hintTextAlpha);
		hintPalette.setColor(QPalette::WindowText, hintColor);
		m_hintLabel->setPalette(hintPalette);
	}
	if (m_currentBitrateLabel) {
		QPalette bitratePalette = palette();
		QColor mutedColor = bitratePalette.color(QPalette::Text);
		mutedColor.setAlpha(c_bitrateTextAlpha);
		bitratePalette.setColor(QPalette::WindowText, mutedColor);
		m_currentBitrateLabel->setPalette(bitratePalette);
	}
}

void PluginSettingsWindow::refreshQuickIrlSources() {
	if (!m_sourceComboBox) {
		return;
	}

	const QString targetSource = !m_selectedSourceName.isEmpty() ? m_selectedSourceName
								     : m_sourceComboBox->currentText();
	const std::vector<std::string> names = PluginSource::sourceNames();

	{
		const QSignalBlocker blocker(m_sourceComboBox);
		m_sourceComboBox->clear();

		for (const std::string &name : names) {
			const QString qName = QString::fromStdString(name);
			QIcon icon;
			if (obs_source_t *const src = obs_get_source_by_name(name.c_str())) {
				icon = obs_helpers::getIconFromSource(src);
				obs_source_release(src);
			}
			m_sourceComboBox->addItem(icon, qName);
		}

		const int idx = m_sourceComboBox->findText(targetSource);
		if (idx >= 0) {
			m_sourceComboBox->setCurrentIndex(idx);
		} else if (m_sourceComboBox->count() > 0 && m_selectedSourceName.isEmpty()) {
			m_sourceComboBox->setCurrentIndex(0);
		}
	}

	if (m_selectedSourceName.isEmpty() && !m_sourceComboBox->currentText().isEmpty()) {
		m_selectedSourceName = m_sourceComboBox->currentText();
	}

	evaluateSceneSwitcher();
}

void PluginSettingsWindow::evaluateSceneSwitcher() {
	if (m_shutdownPrepared) {
		return;
	}

	const bool visible = isVisible();
	if (!m_sceneSwitcherEnabled && !visible) {
		return;
	}

	if (m_selectedSourceName.isEmpty()) {
		if (visible && m_currentBitrateLabel) {
			m_currentBitrateLabel->setText(QStringLiteral("—"));
		}
		return;
	}

	const std::optional<uint64_t> bitrateBps = PluginSource::bitrateForName(m_selectedSourceName.toStdString());
	if (!bitrateBps.has_value()) {
		if (visible && m_currentBitrateLabel) {
			m_currentBitrateLabel->setText(QStringLiteral("Offline"));
		}
		return;
	}

	const int bitrateKbps = static_cast<int>((*bitrateBps + c_bpsToKbpsRounding) / c_bpsToKbpsDivisor);
	if (visible && m_currentBitrateLabel) {
		m_currentBitrateLabel->setText(QStringLiteral("%1 kbps").arg(bitrateKbps));
	}

	if (!m_sceneSwitcherEnabled || m_partitionSettings.isEmpty()) {
		return;
	}

	const QList<int> splits = m_sourcePartitionSelector->getHandleValues();
	int partitionIndex = 0;
	while (partitionIndex < splits.count() && bitrateKbps >= splits.at(partitionIndex)) {
		++partitionIndex;
	}

	if (partitionIndex < 0 || partitionIndex >= m_partitionSettings.count()) {
		return;
	}

	const QString targetSceneName = m_partitionSettings.at(partitionIndex)->selectedScene();
	if (targetSceneName.isEmpty()) {
		return;
	}

	if (m_currentSceneName == targetSceneName) {
		return;
	}

	obs_source_t *const targetScene = obs_get_source_by_name(targetSceneName.toUtf8().constData());
	if (!targetScene) {
		return;
	}

	if (obs_source_is_scene(targetScene)) {
		obs_frontend_set_current_scene(targetScene);
		refreshCurrentSceneName();
	}
	obs_source_release(targetScene);
}

void PluginSettingsWindow::saveConnectionSettings() {
	obs_data_t *const settings = PluginFrontend::get()->getSettingsObject();
	const QString method = QString::fromUtf8(obs_data_get_string(settings, "connectionMethod"));
	const QString relayUrl = QString::fromUtf8(obs_data_get_string(settings, "relayServerUrl"));
	const QString relayApiKey = QString::fromUtf8(obs_data_get_string(settings, "relayServerApiKey"));
	const bool relayChanged = relayUrl != m_savedRelayUrl || relayApiKey != m_savedRelayApiKey;
	const bool connectionChanged = method != m_savedConnectionMethod ||
				       (relayChanged && (method == QStringLiteral("relay") ||
							 (method.isEmpty() && !PortForwarder::isForwardingPossible())));

	m_savedConnectionMethod = method;
	m_savedRelayUrl = relayUrl;
	m_savedRelayApiKey = relayApiKey;
	PluginFrontend::get()->saveSettingsObject();

	if (connectionChanged && !m_shutdownPrepared) {
		m_refreshSourcesTimer->start();
	}
}

void PluginSettingsWindow::onPartitionSelectorValueChanged() {
	const QList<int> values = m_sourcePartitionSelector->getHandleValues();
	const int maxBitrate = m_sourcePartitionSelector->maxValue();
	const qsizetype targetCount = values.count() + 1;

	while (m_partitionSettings.count() > targetCount) {
		PartitionSettingsWidget *widget = m_partitionSettings.back();
		m_partitionSettingsLayout->removeWidget(widget);
		disconnect(widget, nullptr, this, nullptr);
		m_partitionSettings.pop_back();
		widget->hide();
		widget->deleteLater();
	}

	while (m_partitionSettings.count() < targetCount) {
		const int index = static_cast<int>(m_partitionSettings.count());
		const int min = index == 0 ? 0 : values.at(index - 1);
		const int max = index == values.count() ? maxBitrate : values.at(index);

		auto *card = new PartitionSettingsWidget(m_partitionScrollContent, m_sourcePartitionSelector, index,
							 min, max);
		m_partitionSettings.append(card);

		connect(card, &PartitionSettingsWidget::onPartitionFocused, this,
			&PluginSettingsWindow::onPartitionFocused);
		connect(card, &PartitionSettingsWidget::onSceneChanged, this, [this]() {
			syncPartitionSceneNames();
			scheduleSaveSceneSwitcherSettings();
		});
		connect(card, &PartitionSettingsWidget::onSplitRequested, this,
			&PluginSettingsWindow::onPartitionSplitRequested);
		connect(card, &PartitionSettingsWidget::onRemoveRequested, this,
			&PluginSettingsWindow::onPartitionRemoveRequested);

		m_partitionSettingsLayout->addWidget(card);
	}

	for (qsizetype i = 0; i < m_partitionSettings.count(); ++i) {
		PartitionSettingsWidget *const partition = m_partitionSettings.at(i);
		partition->setIndex(static_cast<int>(i));
		partition->updateValue(maxBitrate);
	}

	if (m_partitionsHeaderLabel) {
		m_partitionsHeaderLabel->setText(QStringLiteral("Partitions (%1)").arg(targetCount));
	}
	if (m_resetSplitsButton) {
		m_resetSplitsButton->setEnabled(!values.isEmpty());
	}

	if (m_focusedPartitionSettings >= m_partitionSettings.count()) {
		m_focusedPartitionSettings = -1;
		setFocusedPartition(static_cast<int>(m_partitionSettings.count()) - 1);
	}

	syncPartitionSceneNames();
	scheduleSaveSceneSwitcherSettings();
}

void PluginSettingsWindow::syncPartitionSceneNames() {
	QStringList sceneNames;
	sceneNames.reserve(m_partitionSettings.count());
	for (const PartitionSettingsWidget *const partition : m_partitionSettings) {
		sceneNames.append(partition->selectedScene());
	}
	m_sourcePartitionSelector->setPartitionSceneNames(sceneNames);
}

void PluginSettingsWindow::setFocusedPartition(const int partition) {
	if (partition < 0 || partition >= m_partitionSettings.count()) {
		return;
	}

	if (partition == m_focusedPartitionSettings) {
		m_partitionSettings.at(partition)->setHighlighted(true);
		m_sourcePartitionSelector->highlightPartition(partition);
		return;
	}

	if (m_focusedPartitionSettings >= 0 && m_focusedPartitionSettings < m_partitionSettings.count()) {
		m_partitionSettings.at(m_focusedPartitionSettings)->setHighlighted(false);
	}

	m_focusedPartitionSettings = partition;
	m_partitionSettings.at(partition)->setHighlighted(true);
	m_sourcePartitionSelector->highlightPartition(partition);
}

void PluginSettingsWindow::onPartitionClicked(const int partition) {
	if (partition < 0 || partition >= m_partitionSettings.count()) {
		return;
	}

	m_ignoreHoverFocus = true;
	setFocusedPartition(partition);
	m_partitionScrollArea->ensureWidgetVisible(m_partitionSettings.at(partition));
	QTimer::singleShot(0, this, [this]() { m_ignoreHoverFocus = false; });
}

void PluginSettingsWindow::onPartitionFocused(const int partition) {
	if (m_ignoreHoverFocus) {
		return;
	}

	setFocusedPartition(partition);
}

void PluginSettingsWindow::onPartitionSplitRequested(const int partition) {
	m_sourcePartitionSelector->addSplitInPartition(partition);
	const int nextFocus = std::clamp(partition + 1, 0, static_cast<int>(m_partitionSettings.count()) - 1);
	onPartitionClicked(nextFocus);
}

void PluginSettingsWindow::onPartitionRemoveRequested(const int partition) {
	const QList<int> values = m_sourcePartitionSelector->getHandleValues();
	if (values.isEmpty()) {
		return;
	}

	if (partition >= 0 && partition < m_partitionSettings.count()) {
		PartitionSettingsWidget *widget = m_partitionSettings.takeAt(partition);
		m_partitionSettingsLayout->removeWidget(widget);
		disconnect(widget, nullptr, this, nullptr);
		widget->hide();
		widget->deleteLater();
		if (m_focusedPartitionSettings == partition) {
			m_focusedPartitionSettings = -1;
		} else if (m_focusedPartitionSettings > partition) {
			--m_focusedPartitionSettings;
		}
	}

	const int handleToRemove = (partition > 0) ? (partition - 1) : 0;
	m_sourcePartitionSelector->removeHandle(handleToRemove);

	const int nextFocus = std::clamp(partition - 1, 0, static_cast<int>(m_partitionSettings.count()) - 1);
	setFocusedPartition(nextFocus);
}

void PluginSettingsWindow::onMaxBitrateChanged(const int maxBitrate) {
	m_sourcePartitionSelector->setMaxValue(maxBitrate);
	saveSceneSwitcherSettings();
}

void PluginSettingsWindow::loadSceneSwitcherSettings() {
	if (!PluginFrontend::isRunning()) {
		onPartitionSelectorValueChanged();
		return;
	}

	m_loadingSceneSwitcherSettings = true;

	obs_data_t *const settings = PluginFrontend::get()->getSettingsObject();

	obs_data_set_default_bool(settings, "sceneSwitcherEnabled", false);
	setSceneSwitcherEnabled(obs_data_get_bool(settings, "sceneSwitcherEnabled"));

	const char *const savedSource = obs_data_get_string(settings, "sceneSwitcherSource");
	if (savedSource && savedSource[0] != '\0') {
		m_selectedSourceName = QString::fromUtf8(savedSource);
	}

	QList<int> splits;
	if (obs_data_array_t *const splitsArray = obs_data_get_array(settings, "sceneSwitcherSplits")) {
		const size_t count = obs_data_array_count(splitsArray);
		splits.reserve(static_cast<qsizetype>(count));
		for (size_t i = 0; i < count; ++i) {
			if (obs_data_t *const item = obs_data_array_item(splitsArray, i)) {
				splits.append(static_cast<int>(obs_data_get_int(item, "value")));
				obs_data_release(item);
			}
		}
		obs_data_array_release(splitsArray);
	}

	if (!splits.isEmpty()) {
		m_sourcePartitionSelector->setHandleValues(splits);
	}

	onPartitionSelectorValueChanged();

	if (obs_data_array_t *const scenesArray = obs_data_get_array(settings, "sceneSwitcherScenes")) {
		const size_t count = obs_data_array_count(scenesArray);
		for (size_t i = 0; i < count && static_cast<qsizetype>(i) < m_partitionSettings.count(); ++i) {
			if (obs_data_t *const item = obs_data_array_item(scenesArray, i)) {
				const char *const scene = obs_data_get_string(item, "scene");
				if (scene && scene[0] != '\0') {
					m_partitionSettings.at(static_cast<qsizetype>(i))
						->setSelectedScene(QString::fromUtf8(scene));
				}
				obs_data_release(item);
			}
		}
		obs_data_array_release(scenesArray);
	}

	syncPartitionSceneNames();
	m_loadingSceneSwitcherSettings = false;
}

void PluginSettingsWindow::scheduleSaveSceneSwitcherSettings() {
	if (m_loadingSceneSwitcherSettings || !PluginFrontend::isRunning()) {
		return;
	}

	m_sceneSwitcherSaveTimer->start();
}

void PluginSettingsWindow::saveSceneSwitcherSettings() {
	if (m_loadingSceneSwitcherSettings || !PluginFrontend::isRunning()) {
		return;
	}

	if (m_sceneSwitcherSaveTimer->isActive()) {
		m_sceneSwitcherSaveTimer->stop();
	}

	obs_data_t *const settings = PluginFrontend::get()->getSettingsObject();
	obs_data_set_bool(settings, "sceneSwitcherEnabled", m_sceneSwitcherEnabled);
	obs_data_set_string(settings, "sceneSwitcherSource", m_selectedSourceName.toUtf8().constData());
	obs_data_set_int(settings, "sceneSwitcherMaxBitrate", m_sourcePartitionSelector->maxValue());

	obs_data_array_t *const splitsArray = obs_data_array_create();
	const QList<int> splits = m_sourcePartitionSelector->getHandleValues();
	for (const int value : splits) {
		obs_data_t *const item = obs_data_create();
		obs_data_set_int(item, "value", value);
		obs_data_array_push_back(splitsArray, item);
		obs_data_release(item);
	}
	obs_data_set_array(settings, "sceneSwitcherSplits", splitsArray);
	obs_data_array_release(splitsArray);

	obs_data_array_t *const scenesArray = obs_data_array_create();
	for (const PartitionSettingsWidget *const partition : m_partitionSettings) {
		obs_data_t *const item = obs_data_create();
		obs_data_set_string(item, "scene", partition->selectedScene().toUtf8().constData());
		obs_data_array_push_back(scenesArray, item);
		obs_data_release(item);
	}
	obs_data_set_array(settings, "sceneSwitcherScenes", scenesArray);
	obs_data_array_release(scenesArray);

	PluginFrontend::get()->saveSettingsObject();
}

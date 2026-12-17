#include <PluginDock.h>
#include <PluginSource.h>
#include <obs-helpers.h>
#include <FrontendEvents.h>
#include <PluginFrontend.h>
#include <EventManager.h>
#include <plugin-support.h>
#include <QFrame>
#include <QMainWindow>
#include <QItemSelectionModel>
#include <QPainter>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QStyle>
#include <util/config-file.h>

#include <algorithm>

const std::string PluginDock::PLUGIN_DOCK_ID = std::string(PLUGIN_NAME) + "_mainDock";
const QString PluginDock::SETTINGS_ICON_PATH = QStringLiteral("settings/general.svg");
const QString PluginDock::WEB_PANEL_ICON_PATH = QStringLiteral("sources/globe.svg");
const QString PluginDock::ARROW_UP_ICON_PATH = QStringLiteral("up.svg");
const QString PluginDock::ARROW_DOWN_ICON_PATH = QStringLiteral("down.svg");

void PluginDock::refreshCachedStatusIcons() {
	m_activeStatusIcon = QIcon(QStringLiteral(":/res/images/streaming-active.svg"));
	m_inactiveStatusIcon = QIcon(obs_frontend_is_theme_dark()
					     ? QStringLiteral("theme:Dark/streaming-inactive.svg")
					     : QStringLiteral(":/res/images/streaming-inactive.svg"));
}

const QIcon &PluginDock::streamStatusIcon(const bool active) const {
	return active ? m_activeStatusIcon : m_inactiveStatusIcon;
}

class PluginDock::SourceRowDelegate final : public QStyledItemDelegate {
public:
	using QStyledItemDelegate::QStyledItemDelegate;

	void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
		QStyleOptionViewItem opt = option;
		initStyleOption(&opt, index);
		opt.text.clear();
		opt.icon = {};
		opt.features &= ~(QStyleOptionViewItem::HasDisplay | QStyleOptionViewItem::HasDecoration);

		if (!opt.widget) {
			return;
		}

		QStyle *style = opt.widget->style();
		style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, opt.widget);

		const QRect statusSection(opt.rect.right() - STATUS_SECTION_WIDTH + 1, opt.rect.top(),
					  STATUS_SECTION_WIDTH, opt.rect.height());
		const QRect content(opt.rect.left() + ROW_MARGIN, opt.rect.top(),
				    std::max(0, statusSection.left() - ROW_SPACING - (opt.rect.left() + ROW_MARGIN)),
				    opt.rect.height());
		const QRect typeRect(content.left(), content.center().y() - ROW_ICON_SIZE / 2, ROW_ICON_SIZE,
				     ROW_ICON_SIZE);
		const QRect statusRect(statusSection.center().x() - ROW_ICON_SIZE / 2 + 1,
				       statusSection.center().y() - ROW_ICON_SIZE / 2, ROW_ICON_SIZE, ROW_ICON_SIZE);
		const QRect textRect(typeRect.right() + ROW_SPACING, content.top(),
				     std::max(0, content.right() - (typeRect.right() + ROW_SPACING)), content.height());

		const QIcon::Mode mode = opt.state.testFlag(QStyle::State_Enabled) ? QIcon::Normal : QIcon::Disabled;
		index.data(TYPE_ICON_ROLE).value<QIcon>().paint(painter, typeRect, Qt::AlignCenter, mode);

		index.data(STATUS_ICON_ROLE).value<QIcon>().paint(painter, statusRect, Qt::AlignCenter, mode);

		const QString elided = opt.fontMetrics.elidedText(index.data(Qt::DisplayRole).toString(),
								  Qt::ElideRight, textRect.width());
		style->drawItemText(painter, textRect, Qt::AlignVCenter | Qt::AlignLeft, opt.palette,
				    opt.state.testFlag(QStyle::State_Enabled), elided,
				    opt.state.testFlag(QStyle::State_Selected) ? QPalette::HighlightedText
									       : QPalette::Text);
	}

	NO_DISCARD QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override {
		const int textWidth = option.fontMetrics.horizontalAdvance(index.data(Qt::DisplayRole).toString());
		const int width =
			ROW_MARGIN + ROW_ICON_SIZE + ROW_SPACING + textWidth + ROW_SPACING + STATUS_SECTION_WIDTH;
		const int height = std::max(option.fontMetrics.height() + ROW_VERTICAL_PADDING, MIN_ROW_HEIGHT);
		return {width, height};
	}
};

void PluginDock::restoreSavedDockLayout() {
	config_t *userConfig = obs_frontend_get_user_config();
	if (!userConfig) {
		return;
	}

	const char *dockStateStr = config_get_string(userConfig, "BasicWindow", "DockState");
	if (!dockStateStr) {
		return;
	}

	auto *mainWindow = static_cast<QMainWindow *>(obs_frontend_get_main_window());
	if (!mainWindow) {
		return;
	}

	const QByteArray dockState = QByteArray::fromBase64(QByteArray(dockStateStr));
	mainWindow->restoreState(dockState);
}

PluginDock::PluginDock(QWidget *parent)
	: QWidget(parent),
	  m_layout(new QVBoxLayout(this)),
	  m_sourcesListWidget(new QListWidget(this)),
	  m_toolbar(new QToolBar(this)),
	  m_statusRefreshTimer(new QTimer(this)),
	  m_sourcesRefreshTimer(new QTimer(this)) {
	refreshCachedStatusIcons();
	m_sourcesRefreshTimer->setSingleShot(true);
	m_sourcesRefreshTimer->setInterval(SOURCES_REFRESH_DEBOUNCE_MS);
	connect(m_sourcesRefreshTimer, &QTimer::timeout, this, &PluginDock::updateSourcesList);

	m_toolbar->addSeparator();

	m_settingsAction = m_toolbar->addAction(obs_helpers::getIconFromPath(SETTINGS_ICON_PATH), "Settings", this,
						&PluginDock::onSettingsClicked);

	m_toolbar->addSeparator();

	m_moveUpSourceAction = m_toolbar->addAction(obs_helpers::getIconFromPath(ARROW_UP_ICON_PATH),
						    "Move Source Upward", this, &PluginDock::onMoveUpSourceClicked);

	m_moveDownSourceAction = m_toolbar->addAction(obs_helpers::getIconFromPath(ARROW_DOWN_ICON_PATH),
						      "Move Source Downward", this,
						      &PluginDock::onMoveDownSourceClicked);
	m_toolbar->addSeparator();

	m_webPanelSettingsAction = m_toolbar->addAction(obs_helpers::getIconFromPath(WEB_PANEL_ICON_PATH), "Web Panel",
							this, &PluginDock::onWebPanelClicked);

	auto *spacer = new QWidget(m_toolbar);
	spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
	m_toolbar->addWidget(spacer);

	m_sceneSwitcherButton = new QPushButton(m_toolbar);
	m_sceneSwitcherButton->setObjectName(QStringLiteral("sceneSwitcherToggleButton"));
	m_sceneSwitcherButton->setCheckable(true);
	m_sceneSwitcherButton->setFlat(true);
	m_sceneSwitcherButton->setIconSize(QSize(SWITCHER_ICON_SIZE, SWITCHER_ICON_SIZE));
	m_sceneSwitcherButton->setIcon(streamStatusIcon(false));
	m_sceneSwitcherButton->setText(QStringLiteral("Disabled"));
	m_sceneSwitcherButton->setToolTip(QStringLiteral("Scene Switcher: Disabled (click to enable)"));
	m_toolbar->addWidget(m_sceneSwitcherButton);

	connect(m_sceneSwitcherButton, &QPushButton::toggled, this, [this](const bool checked) {
		m_sceneSwitcherButton->setIcon(streamStatusIcon(checked));
		m_sceneSwitcherButton->setText(checked ? QStringLiteral("Enabled") : QStringLiteral("Disabled"));
		m_sceneSwitcherButton->setToolTip(
			checked ? QStringLiteral("Scene Switcher: Enabled (click to disable)")
				: QStringLiteral("Scene Switcher: Disabled (click to enable)"));
		emit sceneSwitcherToggled(checked);
	});

	m_moveDownSourceAction->setEnabled(false);
	m_moveUpSourceAction->setEnabled(false);

	m_sourcesListWidget->setSelectionMode(QAbstractItemView::ExtendedSelection);
	m_sourcesListWidget->setIconSize(QSize(LIST_ICON_SIZE, LIST_ICON_SIZE));
	m_sourcesListWidget->setFrameShape(QFrame::NoFrame);
	m_sourcesListWidget->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
	m_sourcesListWidget->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	m_sourcesListWidget->setResizeMode(QListView::Adjust);
	m_sourcesListWidget->setTextElideMode(Qt::ElideRight);
	m_sourcesListWidget->setItemDelegate(new SourceRowDelegate(m_sourcesListWidget));

	setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
	m_layout->setContentsMargins(1, 0, 1, 1);
	m_layout->setSpacing(0);
	m_layout->addWidget(m_sourcesListWidget, 1);
	m_layout->addWidget(m_toolbar, 0);

	m_toolbar->setObjectName("sourcesToolbar");
	m_toolbar->setIconSize(QSize(TOOLBAR_ICON_SIZE, TOOLBAR_ICON_SIZE));
	m_toolbar->setFloatable(false);
	m_toolbar->setMovable(false);
	m_toolbar->setContentsMargins(0, 0, 0, 0);
	m_toolbar->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
	m_toolbar->setFixedHeight(TOOLBAR_HEIGHT);

	setObjectName(PLUGIN_DOCK_ID.c_str());

	setAttribute(Qt::WA_StyledBackground, true);
	setStyleSheet(QString("#%1 {"
			      "  background-color: palette(base);"
			      "  border: 1px solid palette(mid);"
			      "  border-radius: 4px;"
			      "}"
			      "#%1 QListWidget { background: transparent; }"
			      "#sourcesToolbar { background: transparent; border: none; }"
			      "#sceneSwitcherToggleButton {"
			      "  padding: 2px 8px;"
			      "  margin-right: 4px;"
			      "  min-height: 22px;"
			      "  max-height: 24px;"
			      "}")
			      .arg(PLUGIN_DOCK_ID.c_str()));

	if (m_obsDockRegistered = obs_frontend_add_dock_by_id(PLUGIN_DOCK_ID.c_str(), PLUGIN_DISPLAY_NAME, this);
	    !m_obsDockRegistered) {
		obs_log(LOG_WARNING, "failed to register dock '%s'", PLUGIN_DOCK_ID.c_str());
		return;
	}

	restoreSavedDockLayout();

	connect(m_sourcesListWidget, &QListWidget::itemSelectionChanged, this,
		&PluginDock::onSourcesListSelectionChanged);

	connect(m_sourcesListWidget, &QListWidget::itemDoubleClicked, this, [](QListWidgetItem *item) {
		obs_source_t *source = obs_get_source_by_name(item->text().toUtf8().constData());
		if (!source)
			return;
		obs_frontend_open_source_properties(source);
		obs_source_release(source);
	});

	loadSourcesList();

	EventManager::get()->addFrontendEventListener(this);

	obs_frontend_add_event_callback(onFrontendEvent, static_cast<void *>(this));

	m_sourceModificationSignalKey = obs_helpers::connectSourceEditSignals([this](const calldata_t *cd) {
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

		const char *previous = calldata_string(cd, "prev_name");
		const char *next = calldata_string(cd, "new_name");
		const QString previousName = previous ? QString::fromUtf8(previous) : QString();
		const QString nextName = next ? QString::fromUtf8(next) : QString();

		QMetaObject::invokeMethod(
			this,
			[this, previousName, nextName] {
				if (m_detached) {
					return;
				}

				if (!previousName.isEmpty() && !nextName.isEmpty()) {
					const qsizetype index = m_sourcesList.indexOf(previousName);

					if (index >= 0) {
						m_sourcesList[index] = nextName;
						m_sourcesListDirty = true;
					}
				}

				if (!m_sourcesRefreshTimer->isActive()) {
					m_sourcesRefreshTimer->start();
				}
			},
			Qt::QueuedConnection);
	});

	m_statusRefreshTimer->setInterval(STATUS_REFRESH_INTERVAL_MS);
	connect(m_statusRefreshTimer, &QTimer::timeout, this, [this] { updateStatusIcons(); });
	updateStatusTimerState();
}

PluginDock::~PluginDock() {
	detach();
}

void PluginDock::showEvent(QShowEvent *event) {
	QWidget::showEvent(event);
	updateStatusTimerState();
	updateStatusIcons();
}

void PluginDock::hideEvent(QHideEvent *event) {
	QWidget::hideEvent(event);
	updateStatusTimerState();
}

void PluginDock::updateStatusTimerState() {
	if (m_detached || !isVisible() || m_sourcesList.isEmpty()) {
		if (m_statusRefreshTimer->isActive()) {
			m_statusRefreshTimer->stop();
		}
		return;
	}

	if (!m_statusRefreshTimer->isActive()) {
		m_statusRefreshTimer->start();
	}
}

void PluginDock::detach() {
	if (m_detached)
		return;
	m_detached = true;
	m_statusRefreshTimer->stop();
	m_sourcesRefreshTimer->stop();
	obs_helpers::disconnectSourceEditSignals(m_sourceModificationSignalKey);
	m_sourceModificationSignalKey = 0;
	EventManager::get()->removeFrontendEventListener(this);
	obs_frontend_remove_event_callback(onFrontendEvent, static_cast<void *>(this));
}

void PluginDock::prepareForShutdown() {
	updateSourcesList();
	detach();
	saveSourcesList();
}

const QList<QString> &PluginDock::getSourcesList() const {
	return m_sourcesList;
}

bool PluginDock::event(QEvent *event) {
	return QWidget::event(event);
}

void PluginDock::updateSourcesList() {
	if (m_detached) {
		return;
	}

	const QList<QString> previousSources = m_sourcesList;
	m_sourcesListWidget->clear();

	obs_enum_sources(
		[](void *data, obs_source_t *source) -> bool {
			PluginDock *dock = static_cast<PluginDock *>(data);
			if (obs_source_removed(source)) {
				return true;
			}

			const char *id = obs_source_get_id(source);
			if (!id || strcmp(id, PluginSource::id()) != 0) {
				return true;
			}

			const QString name = obs_source_get_name(source);
			if (dock->m_sourcesList.contains(name)) {
				return true;
			}

			dock->m_sourcesList.append(name);
			return true;
		},
		this);

	for (qsizetype i = 0; i < m_sourcesList.size(); i++) {
		const QString &source = m_sourcesList.at(i);
		obs_source_t *sourcePtr = obs_get_source_by_name(source.toUtf8());

		const char *id = sourcePtr ? obs_source_get_id(sourcePtr) : nullptr;
		if (!sourcePtr || obs_source_removed(sourcePtr) || !id || strcmp(id, PluginSource::id()) != 0) {
			if (sourcePtr) {
				obs_source_release(sourcePtr);
			}

			m_sourcesList.removeAt(i);
			i--;
			continue;
		}

		const PluginSource *pluginSource = PluginSource::fromSource(sourcePtr);
		const bool active = pluginSource && pluginSource->active();
		const QIcon statusIcon = streamStatusIcon(active);
		const QIcon typeIcon = obs_helpers::getIconFromSource(sourcePtr);
		const QString name = QString::fromUtf8(obs_source_get_name(sourcePtr));
		if (m_sourcesList.at(i) != name) {
			m_sourcesList[i] = name;
		}

		auto *item = new QListWidgetItem(name, m_sourcesListWidget);
		item->setToolTip(name);
		item->setData(TYPE_ICON_ROLE, typeIcon);
		item->setData(STATUS_ICON_ROLE, statusIcon);
		item->setData(STATUS_ACTIVE_ROLE, active);

		obs_source_release(sourcePtr);
	}

	updateMinimumDockWidth();
	updateStatusTimerState();
	if (m_sourcesListDirty || m_sourcesList != previousSources) {
		m_sourcesListDirty = false;
		saveSourcesList();
	}
}

void PluginDock::updateMinimumDockWidth() {
	int contentWidth = m_toolbar->sizeHint().width();

	if (m_sourcesListWidget->count() > 0) {
		contentWidth = std::max(contentWidth, m_sourcesListWidget->sizeHintForColumn(0));
	}

	const QMargins margins = m_layout->contentsMargins();
	contentWidth += margins.left() + margins.right() + FRAME_BORDER_WIDTH;

	setMinimumWidth(contentWidth);
}

void PluginDock::updateStatusIcons() const {
	if (m_detached) {
		return;
	}

	for (int row = 0; row < m_sourcesListWidget->count(); row++) {
		QListWidgetItem *item = m_sourcesListWidget->item(row);
		obs_source_t *sourcePtr = obs_get_source_by_name(item->text().toUtf8().constData());
		if (!sourcePtr) {
			continue;
		}

		const PluginSource *pluginSource = PluginSource::fromSource(sourcePtr);
		const bool active = pluginSource && pluginSource->active();
		obs_source_release(sourcePtr);

		const QVariant previous = item->data(STATUS_ACTIVE_ROLE);
		if (previous.isValid() && previous.toBool() == active) {
			continue;
		}

		item->setData(STATUS_ACTIVE_ROLE, active);
		item->setData(STATUS_ICON_ROLE, streamStatusIcon(active));
	}
}

void PluginDock::updateActionIcons() const {
	m_settingsAction->setIcon(obs_helpers::getIconFromPath(SETTINGS_ICON_PATH));
	m_moveUpSourceAction->setIcon(obs_helpers::getIconFromPath(ARROW_UP_ICON_PATH));
	m_moveDownSourceAction->setIcon(obs_helpers::getIconFromPath(ARROW_DOWN_ICON_PATH));
	m_webPanelSettingsAction->setIcon(obs_helpers::getIconFromPath(WEB_PANEL_ICON_PATH));
	if (m_sceneSwitcherButton) {
		m_sceneSwitcherButton->setIcon(streamStatusIcon(m_sceneSwitcherButton->isChecked()));
	}
}

void PluginDock::setSceneSwitcherEnabled(const bool enabled) {
	if (!m_sceneSwitcherButton) {
		return;
	}

	const QSignalBlocker blocker(m_sceneSwitcherButton);
	m_sceneSwitcherButton->setChecked(enabled);
	m_sceneSwitcherButton->setIcon(streamStatusIcon(enabled));
	m_sceneSwitcherButton->setText(enabled ? QStringLiteral("Enabled") : QStringLiteral("Disabled"));
	m_sceneSwitcherButton->setToolTip(enabled ? QStringLiteral("Scene Switcher: Enabled (click to disable)")
						  : QStringLiteral("Scene Switcher: Disabled (click to enable)"));
}

void PluginDock::saveSourcesList() {
	obs_log(LOG_INFO, "Saving sources list");

	obs_data_t *settings = PluginFrontend::get()->getSettingsObject();
	obs_data_array_t *obsArray = obs_data_array_create();

	for (const auto &source : m_sourcesList) {
		obs_data_t *item = obs_data_create();
		obs_data_set_string(item, "value", source.toUtf8().constData());
		obs_data_array_push_back(obsArray, item);
		obs_data_release(item);
	}

	obs_data_set_array(settings, "sources", obsArray);
	obs_data_array_release(obsArray);

	PluginFrontend::get()->saveSettingsObject();
}

void PluginDock::loadSourcesList() {
	obs_log(LOG_INFO, "Loading sources list");
	m_sourcesList.clear();

	obs_data_t *settings = PluginFrontend::get()->getSettingsObject();
	obs_data_array_t *obsArray = obs_data_get_array(settings, "sources");
	if (!obsArray) {
		updateSourcesList();
		return;
	}

	const size_t count = obs_data_array_count(obsArray);
	m_sourcesList.resize(static_cast<qsizetype>(count));

	for (size_t i = 0; i < count; i++) {
		obs_data_t *item = obs_data_array_item(obsArray, i);
		const char *str_val = obs_data_get_string(item, "value");
		if (str_val) {
			m_sourcesList[static_cast<qsizetype>(i)] = QString::fromUtf8(str_val);
		}

		obs_data_release(item);
	}

	obs_data_array_release(obsArray);
	updateSourcesList();
}

void PluginDock::onSettingsClicked() {
	if (!PluginFrontend::isRunning()) {
		return;
	}

	PluginFrontend::get()->showSettingsWindow();
}

void PluginDock::onWebPanelClicked() {
	if (!PluginFrontend::isRunning()) {
		return;
	}

	PluginFrontend::get()->showWebPanelWindow();
}

void PluginDock::onSourcesListSelectionChanged() const {
	const QList<QListWidgetItem *> selected = m_sourcesListWidget->selectedItems();
	m_moveDownSourceAction->setEnabled(!selected.empty());
	m_moveUpSourceAction->setEnabled(!selected.empty());
}

void PluginDock::onMoveDownSourceClicked() {
	const QList<QListWidgetItem *> selected = m_sourcesListWidget->selectedItems();
	if (selected.isEmpty()) {
		return;
	}

	QList<QString> selectedNames;
	selectedNames.reserve(selected.size());
	for (const QListWidgetItem *item : selected) {
		selectedNames.append(item->text());
	}

	bool moved = false;
	for (qsizetype index = m_sourcesList.size() - 1; index > 0; --index) {
		if (selectedNames.contains(m_sourcesList[index - 1]) && !selectedNames.contains(m_sourcesList[index])) {
			m_sourcesList.swapItemsAt(index - 1, index);
			moved = true;
		}
	}

	updateSourcesList();
	if (moved) {
		saveSourcesList();
	}

	for (const QString &name : selectedNames) {
		const qsizetype index = m_sourcesList.indexOf(name);
		if (index >= 0) {
			m_sourcesListWidget->setCurrentRow(static_cast<int>(index), QItemSelectionModel::Select);
		}
	}
}

void PluginDock::onFrontendEvent(const obs_frontend_event event, void *data) {
	if (event == OBS_FRONTEND_EVENT_THEME_CHANGED) {
		PluginDock *dock = static_cast<PluginDock *>(data);

		dock->refreshCachedStatusIcons();
		dock->updateSourcesList();
		dock->updateActionIcons();
	}
}

void PluginDock::onMoveUpSourceClicked() {
	const QList<QListWidgetItem *> selected = m_sourcesListWidget->selectedItems();
	if (selected.isEmpty()) {
		return;
	}

	QList<QString> selectedNames;
	selectedNames.reserve(selected.size());
	for (const QListWidgetItem *item : selected) {
		selectedNames.append(item->text());
	}

	bool moved = false;
	for (qsizetype index = 1; index < m_sourcesList.size(); ++index) {
		if (selectedNames.contains(m_sourcesList[index]) && !selectedNames.contains(m_sourcesList[index - 1])) {
			m_sourcesList.swapItemsAt(index, index - 1);
			moved = true;
		}
	}

	updateSourcesList();
	if (moved) {
		saveSourcesList();
	}

	for (const QString &name : selectedNames) {
		const qsizetype index = m_sourcesList.indexOf(name);
		if (index >= 0) {
			m_sourcesListWidget->setCurrentRow(static_cast<int>(index), QItemSelectionModel::Select);
		}
	}
}

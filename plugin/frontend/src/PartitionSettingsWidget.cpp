#include <PartitionSettingsWidget.h>
#include <SourcePartitionSelector.h>
#include <obs-frontend-api.h>
#include <obs-helpers.h>
#include <obs.h>

#include <QFont>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QSignalBlocker>

PartitionSettingsWidget::PartitionSettingsWidget(QWidget *parent, SourcePartitionSelector *selector, const int index,
						 const int min, const int max)
	: QFrame(parent),
	  m_selector(selector),
	  m_headerIconLabel(new QLabel(this)),
	  m_titleLabel(new QLabel(QStringLiteral("Partition %1").arg(index + 1), this)),
	  m_rangeBadgeLabel(new QLabel(this)),
	  m_splitButton(new QToolButton(this)),
	  m_removeButton(new QToolButton(this)),
	  m_minValueLabel(new QLabel(QStringLiteral("From:"), this)),
	  m_maxValueLabel(new QLabel(QStringLiteral("To:"), this)),
	  m_sceneBoxLabel(new QLabel(QStringLiteral("Scene:"), this)),
	  m_headerLayout(new QHBoxLayout()),
	  m_controlsLayout(new QHBoxLayout()),
	  m_mainLayout(new QVBoxLayout(this)),
	  m_minValue(new QSpinBox(this)),
	  m_maxValue(new QSpinBox(this)),
	  m_sceneBox(new QComboBox(this)),
	  m_index(index) {
	setObjectName(QStringLiteral("partitionSettingsCard"));
	setFrameShape(QFrame::NoFrame);
	setAttribute(Qt::WA_StyledBackground, true);
	setStyleSheet(QStringLiteral("#partitionSettingsCard {"
				     "  background-color: palette(base);"
				     "  border: 1px solid palette(mid);"
				     "  border-radius: 4px;"
				     "}"));

	QFont titleFont = m_titleLabel->font();
	titleFont.setBold(true);
	m_titleLabel->setFont(titleFont);

	m_headerIconLabel->setFixedSize(c_headerIconBoxSize, c_headerIconBoxSize);
	m_headerIconLabel->setAlignment(Qt::AlignCenter);

	QPalette badgePalette = m_rangeBadgeLabel->palette();
	QColor mutedColor = badgePalette.color(QPalette::Text);
	mutedColor.setAlpha(c_mutedTextAlpha);
	badgePalette.setColor(QPalette::WindowText, mutedColor);
	m_rangeBadgeLabel->setPalette(badgePalette);

	m_splitButton->setAutoRaise(true);
	m_splitButton->setIconSize(QSize(c_iconSize, c_iconSize));
	m_splitButton->setFixedSize(c_actionButtonSize, c_actionButtonSize);
	m_splitButton->setToolTip(QStringLiteral("Split this partition"));

	m_removeButton->setAutoRaise(true);
	m_removeButton->setIconSize(QSize(c_iconSize, c_iconSize));
	m_removeButton->setFixedSize(c_actionButtonSize, c_actionButtonSize);
	m_removeButton->setToolTip(QStringLiteral("Remove partition"));

	m_headerLayout->setContentsMargins(0, 0, 0, 0);
	m_headerLayout->setSpacing(c_headerSpacing);
	m_headerLayout->addWidget(m_headerIconLabel);
	m_headerLayout->addWidget(m_titleLabel);
	m_headerLayout->addWidget(m_rangeBadgeLabel);
	m_headerLayout->addStretch(1);
	m_headerLayout->addWidget(m_splitButton);
	m_headerLayout->addWidget(m_removeButton);

	m_minValue->setSuffix(QStringLiteral(" kbps"));
	m_maxValue->setSuffix(QStringLiteral(" kbps"));
	m_minValue->setSingleStep(c_bitrateSpinStep);
	m_maxValue->setSingleStep(c_bitrateSpinStep);
	m_minValue->setMinimumWidth(c_bitrateSpinMinWidth);
	m_maxValue->setMinimumWidth(c_bitrateSpinMinWidth);
	m_minValue->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
	m_maxValue->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);

	m_sceneBox->setIconSize(QSize(c_iconSize, c_iconSize));
	m_sceneBox->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	m_sceneBox->setMinimumWidth(c_sceneBoxMinWidth);

	m_controlsLayout->setContentsMargins(0, 0, 0, 0);
	m_controlsLayout->setSpacing(c_controlsSpacing);
	m_controlsLayout->addWidget(m_minValueLabel);
	m_controlsLayout->addWidget(m_minValue);
	m_controlsLayout->addSpacing(c_smallSpacing);
	m_controlsLayout->addWidget(m_maxValueLabel);
	m_controlsLayout->addWidget(m_maxValue);
	m_controlsLayout->addSpacing(c_controlsSpacing);
	m_controlsLayout->addWidget(m_sceneBoxLabel);
	m_controlsLayout->addWidget(m_sceneBox, 1);

	m_mainLayout->setContentsMargins(c_mainMarginLeft, c_mainMarginTop, c_mainMarginRight, c_mainMarginBottom);
	m_mainLayout->setSpacing(c_controlsSpacing);
	m_mainLayout->addLayout(m_headerLayout);
	m_mainLayout->addLayout(m_controlsLayout);

	m_minValue->setRange(0, max);
	m_maxValue->setRange(0, max);
	m_minValue->setValue(min);
	m_maxValue->setValue(max);

	connect(m_minValue, &QSpinBox::valueChanged, this, &PartitionSettingsWidget::onValueChanged);
	connect(m_maxValue, &QSpinBox::valueChanged, this, &PartitionSettingsWidget::onValueChanged);
	connect(m_sceneBox, &QComboBox::currentTextChanged, this, [this](const QString &text) {
		m_selectedScene = text;
		emit onSceneChanged(m_index, text);
	});
	connect(m_splitButton, &QToolButton::clicked, this, [this]() { emit onSplitRequested(m_index); });
	connect(m_removeButton, &QToolButton::clicked, this, [this]() { emit onRemoveRequested(m_index); });

	refreshIcons();
	refreshSceneBox();

	if (index == 0) {
		m_minValue->setDisabled(true);
	}

	if (index == m_selector->getHandleValues().size()) {
		m_maxValue->setDisabled(true);
	}

	obs_frontend_add_event_callback(onFrontendEvent, this);
}

PartitionSettingsWidget::~PartitionSettingsWidget() {
	obs_frontend_remove_event_callback(onFrontendEvent, this);
}

void PartitionSettingsWidget::onFrontendEvent(const obs_frontend_event event, void *data) {
	auto *widget = static_cast<PartitionSettingsWidget *>(data);

	if (event == OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED || event == OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED ||
	    event == OBS_FRONTEND_EVENT_FINISHED_LOADING) {
		widget->refreshSceneBox();
	} else if (event == OBS_FRONTEND_EVENT_THEME_CHANGED) {
		widget->refreshIcons();
		widget->refreshSceneBox();
	}
}

void PartitionSettingsWidget::refreshIcons() const {
	const QIcon sceneIcon = obs_helpers::getIconFromPath(QStringLiteral("sources/scene.svg"));
	m_headerIconLabel->setPixmap(sceneIcon.pixmap(c_iconSize, c_iconSize));
	m_splitButton->setIcon(obs_helpers::getIconFromPath(QStringLiteral("plus.svg")));
	m_removeButton->setIcon(obs_helpers::getIconFromPath(QStringLiteral("trash.svg")));

	QPalette badgePalette = palette();
	QColor mutedColor = badgePalette.color(QPalette::Text);
	mutedColor.setAlpha(c_mutedTextAlpha);
	badgePalette.setColor(QPalette::WindowText, mutedColor);
	m_rangeBadgeLabel->setPalette(badgePalette);
}

void PartitionSettingsWidget::setIndex(const int index) {
	if (m_index == index) {
		return;
	}

	m_index = index;
	m_titleLabel->setText(QStringLiteral("Partition %1").arg(m_index + 1));
}

void PartitionSettingsWidget::updateValue(const int max) const {
	const QList<int> values = m_selector->getHandleValues();
	const qsizetype count = values.size();

	const int from = (m_index == 0) ? 0 : values.at(m_index - 1);
	const int to = (m_index == count) ? max : values.at(m_index);

	const int fromLower = (m_index >= 2) ? values.at(m_index - 2) : 0;
	const int fromUpper = to;

	const int toLower = from;
	const int toUpper = (m_index + 1 < count) ? values.at(m_index + 1) : max;

	{
		const QSignalBlocker minBlocker(m_minValue);
		const QSignalBlocker maxBlocker(m_maxValue);

		m_minValue->setRange(fromLower, fromUpper);
		m_maxValue->setRange(toLower, toUpper);

		m_minValue->setValue(from);
		m_maxValue->setValue(to);
	}

	m_minValue->setDisabled(m_index == 0);
	m_maxValue->setDisabled(m_index == count);

	m_rangeBadgeLabel->setText(QStringLiteral("(%1 - %2 kbps)").arg(from).arg(to));
	m_splitButton->setEnabled((to - from) >= c_minSplittableRange);
	m_removeButton->setEnabled(count > 0);
}

void PartitionSettingsWidget::setHighlighted(const bool highlighted) {
	if (m_highlighted == highlighted) {
		return;
	}

	m_highlighted = highlighted;
	update();
}

void PartitionSettingsWidget::setSelectedScene(const QString &sceneName) {
	m_selectedScene = sceneName;
	const int idx = m_sceneBox->findText(sceneName);
	if (idx >= 0) {
		const QSignalBlocker blocker(m_sceneBox);
		m_sceneBox->setCurrentIndex(idx);
	}
}

QString PartitionSettingsWidget::selectedScene() const {
	if (!m_selectedScene.isEmpty()) {
		return m_selectedScene;
	}
	return m_sceneBox->currentText();
}

void PartitionSettingsWidget::enterEvent(QEnterEvent *event) {
	QFrame::enterEvent(event);
	emit onPartitionFocused(m_index);
}

void PartitionSettingsWidget::mousePressEvent(QMouseEvent *event) {
	emit onPartitionFocused(m_index);
	QFrame::mousePressEvent(event);
}

void PartitionSettingsWidget::paintEvent(QPaintEvent *event) {
	QFrame::paintEvent(event);

	if (!m_highlighted) {
		return;
	}

	QPainter painter(this);
	painter.setRenderHint(QPainter::Antialiasing, true);

	const QColor highlight = palette().color(QPalette::Highlight);
	const QRectF cardRect = QRectF(rect()).adjusted(c_cardInset, c_cardInset, -c_cardInset, -c_cardInset);

	QPainterPath clipPath;
	clipPath.addRoundedRect(cardRect, c_cardBorderRadius, c_cardBorderRadius);

	painter.save();
	painter.setClipPath(clipPath);
	painter.fillRect(QRectF(cardRect.left(), cardRect.top(), c_accentStripWidth, cardRect.height()), highlight);
	painter.restore();

	painter.setPen(QPen(highlight, c_highlightPenWidth));
	painter.setBrush(Qt::NoBrush);
	painter.drawRoundedRect(cardRect, c_cardBorderRadius, c_cardBorderRadius);
}

void PartitionSettingsWidget::onValueChanged() const {
	m_selector->setHandleValue(m_index - 1, m_minValue->value());
	m_selector->setHandleValue(m_index, m_maxValue->value());
}

void PartitionSettingsWidget::refreshSceneBox() {
	const QString previousText = m_sceneBox->currentText();
	const QString targetScene = !m_selectedScene.isEmpty() ? m_selectedScene : previousText;
	const QIcon sceneIcon = obs_helpers::getIconFromPath(QStringLiteral("sources/scene.svg"));

	obs_frontend_source_list sceneList = {};
	obs_frontend_get_scenes(&sceneList);

	{
		const QSignalBlocker blocker(m_sceneBox);
		m_sceneBox->clear();

		for (size_t i = 0; i < sceneList.sources.num; i++) {
			const obs_source_t *source = sceneList.sources.array[i];
			if (source) {
				const char *name = obs_source_get_name(source);
				m_sceneBox->addItem(sceneIcon, QString::fromUtf8(name));
			}
		}

		const int currentIndex = m_sceneBox->findText(targetScene);
		if (currentIndex >= 0) {
			m_sceneBox->setCurrentIndex(currentIndex);
		}
	}

	obs_frontend_source_list_free(&sceneList);

	if (m_selectedScene.isEmpty() && !m_sceneBox->currentText().isEmpty()) {
		m_selectedScene = m_sceneBox->currentText();
	}

	if (m_sceneBox->currentText() != previousText) {
		emit onSceneChanged(m_index, selectedScene());
	}
}

#include <SourcePartitionSelector.h>
#include <obs-helpers.h>

#include <QFontMetrics>
#include <QMainWindow>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPixmap>
#include <QRect>
#include <qevent.h>
#include <algorithm>

QBrush SourcePartitionSelector::makeDiagHatchBrush(const QColor &color, const int lineWidth, const int spacing) {
	const int size = spacing;
	QPixmap pixmap(size, size);
	pixmap.fill(Qt::transparent);

	QPainter p(&pixmap);
	p.setRenderHint(QPainter::Antialiasing, true);
	p.setPen(QPen(color, lineWidth, Qt::SolidLine, Qt::FlatCap));

	p.drawLine(0, 0, size, size);
	p.drawLine(-size, 0, size, size * 2);
	p.drawLine(0, -size, size * 2, size);
	p.end();

	return QBrush(pixmap);
}

SourcePartitionSelector::SourcePartitionSelector(QWidget *parent, const int minValue, const int maxValue)
	: QWidget(parent),
	  m_layout(new QVBoxLayout(this)),
	  m_menu(new QMenu(this)),
	  m_slider(new MultiValueSlider(this, Qt::Horizontal, minValue, maxValue)) {

	setMouseTracking(true);

	m_layout->setContentsMargins(0, BAR_HEIGHT + BAR_SLIDER_GAP, 0, SCALE_HEIGHT);
	m_layout->setSpacing(0);
	m_layout->addWidget(m_slider);

	const int sliderHint = std::max(m_slider->sizeHint().height(), MIN_SLIDER_HEIGHT);
	setMinimumHeight(BAR_HEIGHT + BAR_SLIDER_GAP + sliderHint + SCALE_HEIGHT);
	setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

	m_removeValueAction = m_menu->addAction(QStringLiteral("Remove Split"));
	connect(m_removeValueAction, &QAction::triggered, this, &SourcePartitionSelector::removeSelectedHandle);

	refreshIcons();

	connect(m_slider, &MultiValueSlider::valuesChanged, this, &SourcePartitionSelector::updatePartitions);
	connect(m_slider, &MultiValueSlider::trackPressed, this, &SourcePartitionSelector::onSliderTrackPressed);
	connect(m_slider, &MultiValueSlider::onMouseEnter, this, &SourcePartitionSelector::onSliderMouseEnter);
	connect(m_slider, &MultiValueSlider::onHoveredValueChanged, this,
		&SourcePartitionSelector::onHoveredValueChanged);
	connect(m_slider, &MultiValueSlider::onHandleRightClicked, this,
		&SourcePartitionSelector::onHandleRightClicked);
	connect(m_slider, &MultiValueSlider::onMouseLeave, this, &SourcePartitionSelector::onSliderMouseLeave);

	obs_frontend_add_event_callback(onFrontendEvent, this);
}

SourcePartitionSelector::~SourcePartitionSelector() {
	obs_frontend_remove_event_callback(onFrontendEvent, this);
}

void SourcePartitionSelector::onFrontendEvent(const obs_frontend_event event, void *data) {
	if (event != OBS_FRONTEND_EVENT_THEME_CHANGED) {
		return;
	}

	auto *selector = static_cast<SourcePartitionSelector *>(data);
	selector->refreshIcons();
	selector->update();
}

void SourcePartitionSelector::refreshIcons() {
	m_sceneIcon = obs_helpers::getIconFromPath(QStringLiteral("sources/scene.svg"));
	if (m_removeValueAction) {
		m_removeValueAction->setIcon(obs_helpers::getIconFromPath(QStringLiteral("trash.svg")));
	}
}

QRect SourcePartitionSelector::barRect() const {
	return {0, 0, width(), BAR_HEIGHT};
}

int SourcePartitionSelector::partitionAtPos(const QPointF &pos) const {
	const QRect bar = barRect();
	if (!bar.contains(pos.toPoint())) {
		return -1;
	}

	const int value = m_slider->valueFromPixel(static_cast<int>(pos.x()));
	const QList<int> values = m_slider->values();

	int index = 0;
	while (index < values.count() && value >= values.at(index)) {
		++index;
	}

	return index;
}

void SourcePartitionSelector::highlightPartition(const int partition) {
	if (m_highlightedPartition == partition) {
		return;
	}

	m_highlightedPartition = partition;
	update();
}

void SourcePartitionSelector::setHandleValue(const int index, const int value) const {
	m_slider->setValue(index, value);
}

void SourcePartitionSelector::setHandleValues(const QList<int> &values) {
	m_slider->setValues(values);
	update();
}

void SourcePartitionSelector::addSplitInPartition(const int partitionIndex) {
	const QList<int> values = m_slider->values();
	const int partitionCount = static_cast<int>(values.count()) + 1;
	const int clampedIndex = std::clamp(partitionIndex, 0, partitionCount - 1);

	const int from = (clampedIndex == 0) ? m_slider->getMinValue() : values.at(clampedIndex - 1);
	const int to = (clampedIndex == values.count()) ? m_slider->getMaxValue() : values.at(clampedIndex);

	if (to - from < MIN_SPLIT_SPAN) {
		return;
	}

	const int mid = from + (to - from) / 2;
	m_slider->addValue(mid);
}

void SourcePartitionSelector::removeHandle(const int index) {
	m_slider->removeValue(index);
}

void SourcePartitionSelector::clearHandles() {
	m_slider->clearValues();
}

void SourcePartitionSelector::setMaxValue(const int maxValue) {
	m_slider->setMaxValue(maxValue);
	update();
}

void SourcePartitionSelector::setPartitionSceneNames(const QStringList &sceneNames) {
	if (m_partitionScenes == sceneNames) {
		return;
	}

	m_partitionScenes = sceneNames;
	update();
}

QList<int> SourcePartitionSelector::getHandleValues() const {
	return m_slider->values();
}

int SourcePartitionSelector::minValue() const {
	return m_slider->getMinValue();
}

int SourcePartitionSelector::maxValue() const {
	return m_slider->getMaxValue();
}

void SourcePartitionSelector::paintEvent(QPaintEvent *) {
	QPainter painter(this);
	painter.setRenderHint(QPainter::Antialiasing, true);

	const QPalette pal = palette();
	const QColor baseColor = pal.color(QPalette::Base);
	const QColor borderColor = pal.color(QPalette::Mid);
	const QColor highlight = pal.color(QPalette::Highlight);
	const QColor textColor = pal.color(QPalette::Text);

	QColor mutedText = textColor;
	mutedText.setAlpha(MUTED_TEXT_ALPHA);

	QColor hatchEven = highlight;
	hatchEven.setAlpha(HATCH_EVEN_ALPHA);
	QColor hatchOdd = textColor;
	hatchOdd.setAlpha(HATCH_ODD_ALPHA);
	QColor hatchSelected = highlight;
	hatchSelected.setAlpha(HATCH_SELECTED_ALPHA);

	QColor fillEven = highlight;
	fillEven.setAlpha(FILL_EVEN_ALPHA);
	QColor fillOdd = textColor;
	fillOdd.setAlpha(FILL_ODD_ALPHA);
	QColor fillHovered = highlight;
	fillHovered.setAlpha(FILL_HOVERED_ALPHA);
	QColor fillSelected = highlight;
	fillSelected.setAlpha(FILL_SELECTED_ALPHA);

	QColor dimOverlay = baseColor;
	dimOverlay.setAlpha(DIM_OVERLAY_ALPHA);

	const QBrush hatchBrushEven = makeDiagHatchBrush(hatchEven, HATCH_LINE_WIDTH, HATCH_SPACING);
	const QBrush hatchBrushOdd = makeDiagHatchBrush(hatchOdd, HATCH_LINE_WIDTH, HATCH_SPACING);
	const QBrush hatchBrushSelected = makeDiagHatchBrush(hatchSelected, HATCH_LINE_WIDTH, HATCH_SPACING);

	const QRect bar = barRect();
	const QRectF barF =
		QRectF(bar).adjusted(BAR_BORDER_INSET, BAR_BORDER_INSET, -BAR_BORDER_INSET, -BAR_BORDER_INSET);

	QPainterPath clipPath;
	clipPath.addRoundedRect(barF, BAR_CORNER_RADIUS, BAR_CORNER_RADIUS);

	painter.save();
	painter.setClipPath(clipPath);
	painter.fillRect(bar, baseColor);

	const QList<int> values = m_slider->values();
	const int partitionCount = static_cast<int>(values.count()) + 1;
	const bool hasSelection = m_highlightedPartition >= 0 && m_highlightedPartition < partitionCount;

	QFont titleFont = font();
	titleFont.setPointSizeF(std::max(MIN_TITLE_FONT_PT, titleFont.pointSizeF()));
	QFont selectedTitleFont = titleFont;
	selectedTitleFont.setBold(true);

	QFont subFont = font();
	subFont.setPointSizeF(std::max(MIN_SUB_FONT_PT, subFont.pointSizeF() - SUB_FONT_SIZE_DELTA));

	int selectedX = 0;
	int selectedW = 0;
	int prevX = bar.left();

	for (int i = 0; i < partitionCount; ++i) {
		const int x =
			(i < values.count())
				? std::clamp(
					  m_slider->mapTo(this, QPoint(m_slider->pixelFromValue(values.at(i)), 0)).x(),
					  bar.left(), bar.right() + 1)
				: (bar.right() + 1);
		const int w = std::max(0, x - prevX);
		const QRect segRect(prevX, bar.top(), w, bar.height());
		const bool selected = (i == m_highlightedPartition);
		const bool hovered = (i == m_hoveredPartition);

		if (selected) {
			painter.fillRect(segRect, fillSelected);
			painter.fillRect(segRect, hatchBrushSelected);
			selectedX = prevX;
			selectedW = w;
		} else if (hovered) {
			painter.fillRect(segRect, fillHovered);
			painter.fillRect(segRect, (i % 2 == 0) ? hatchBrushEven : hatchBrushOdd);
		} else if (i % 2 == 0) {
			painter.fillRect(segRect, fillEven);
			painter.fillRect(segRect, hatchBrushEven);
		} else {
			painter.fillRect(segRect, fillOdd);
			painter.fillRect(segRect, hatchBrushOdd);
		}

		if (hasSelection && !selected && !hovered) {
			painter.fillRect(segRect, dimOverlay);
		}

		if (i > 0) {
			painter.setPen(QPen(borderColor, 1));
			painter.drawLine(prevX, bar.top(), prevX, bar.bottom());
		}

		if (w >= MIN_SEGMENT_LABEL_WIDTH) {
			const int fromVal = (i == 0) ? m_slider->getMinValue() : values.at(i - 1);
			const int toVal = (i == values.count()) ? m_slider->getMaxValue() : values.at(i);

			const QString sceneName = (i < m_partitionScenes.count() && !m_partitionScenes.at(i).isEmpty())
							  ? m_partitionScenes.at(i)
							  : QStringLiteral("Partition %1").arg(i + 1);

			const QRect contentRect = segRect.adjusted(SEGMENT_CONTENT_PADDING, SEGMENT_CONTENT_PADDING,
								   -SEGMENT_CONTENT_PADDING, -SEGMENT_CONTENT_PADDING);

			if (contentRect.width() >= MIN_FULL_LABEL_WIDTH) {
				const QFont &useTitleFont = selected ? selectedTitleFont : titleFont;
				painter.setFont(useTitleFont);
				const QFontMetrics titleFm(useTitleFont);

				const int titleLineH = titleFm.height();
				const QFontMetrics subFm(subFont);
				const int subLineH = subFm.height();
				const int totalH = titleLineH + LABEL_LINE_SPACING + subLineH;
				const int startY = contentRect.center().y() - totalH / 2;

				const bool showIcon = !m_sceneIcon.isNull() &&
						      contentRect.width() >= MIN_ICON_LABEL_WIDTH;

				const int textAvailW =
					showIcon ? (contentRect.width() - SCENE_ICON_SIZE - SCENE_ICON_GAP)
						 : contentRect.width();
				const QString elidedTitle =
					titleFm.elidedText(sceneName, Qt::ElideRight, std::max(0, textAvailW));
				const int drawnTextW = titleFm.horizontalAdvance(elidedTitle);
				const int rowTotalW = drawnTextW + (showIcon ? (SCENE_ICON_SIZE + SCENE_ICON_GAP) : 0);
				int curX = contentRect.center().x() - rowTotalW / 2;

				if (showIcon) {
					const QRect iconRect(curX, startY + (titleLineH - SCENE_ICON_SIZE) / 2,
							     SCENE_ICON_SIZE, SCENE_ICON_SIZE);
					m_sceneIcon.paint(&painter, iconRect, Qt::AlignCenter, QIcon::Normal);
					curX += SCENE_ICON_SIZE + SCENE_ICON_GAP;
				}

				painter.setPen(textColor);
				painter.drawText(QRect(curX, startY, drawnTextW + TEXT_WIDTH_PADDING, titleLineH),
						 Qt::AlignVCenter | Qt::AlignLeft, elidedTitle);

				painter.setFont(subFont);
				painter.setPen(mutedText);
				const QString rangeText = QStringLiteral("%1 - %2 kbps").arg(fromVal).arg(toVal);
				const QString elidedRange =
					subFm.elidedText(rangeText, Qt::ElideRight, contentRect.width());
				painter.drawText(QRect(contentRect.left(), startY + titleLineH + LABEL_LINE_SPACING,
						       contentRect.width(), subLineH),
						 Qt::AlignHCenter | Qt::AlignVCenter, elidedRange);
			} else {
				painter.setFont(selected ? selectedTitleFont : titleFont);
				painter.setPen(textColor);
				painter.drawText(contentRect, Qt::AlignCenter, QStringLiteral("#%1").arg(i + 1));
			}
		}

		prevX = x;
	}

	if (hasSelection && selectedW > 0) {
		painter.setPen(QPen(highlight, SELECTED_BORDER_WIDTH));
		painter.setBrush(Qt::NoBrush);
		painter.drawRect(QRect(selectedX, bar.top(), selectedW, bar.height()).adjusted(1, 1, -1, -1));
		painter.fillRect(selectedX, bar.bottom() - SELECTED_ACCENT_HEIGHT + 1, selectedW,
				 SELECTED_ACCENT_HEIGHT, highlight);
	}

	painter.restore();

	painter.setPen(QPen(borderColor, 1));
	painter.setBrush(Qt::NoBrush);
	painter.drawRoundedRect(barF, BAR_CORNER_RADIUS, BAR_CORNER_RADIUS);

	const int scaleTop = m_slider->geometry().bottom() + SCALE_TOP_GAP;
	const int scaleH = std::max(0, height() - scaleTop);
	if (scaleH >= MIN_SCALE_HEIGHT) {
		painter.setFont(subFont);
		painter.setPen(mutedText);
		const QFontMetrics fm(subFont);

		const QString minLabel = QStringLiteral("%1 kbps").arg(m_slider->getMinValue());
		const QString maxLabel = QStringLiteral("%1 kbps").arg(m_slider->getMaxValue());

		const int minLabelW = fm.horizontalAdvance(minLabel);
		const int maxLabelW = fm.horizontalAdvance(maxLabel);

		const QRect minRect(0, scaleTop, minLabelW + TEXT_WIDTH_PADDING, scaleH);
		const QRect maxRect(width() - maxLabelW - TEXT_WIDTH_PADDING, scaleTop, maxLabelW + TEXT_WIDTH_PADDING,
				    scaleH);

		painter.drawText(minRect, Qt::AlignLeft | Qt::AlignVCenter, minLabel);
		painter.drawText(maxRect, Qt::AlignRight | Qt::AlignVCenter, maxLabel);

		int lastDrawnRight = minRect.right() + SCALE_LABEL_GAP;
		const int maxAllowedRight = maxRect.left() - SCALE_LABEL_GAP;

		painter.setPen(textColor);
		for (int i = 0; i < values.count(); ++i) {
			const int val = values.at(i);
			const int handleX = m_slider->mapTo(this, QPoint(m_slider->pixelFromValue(val), 0)).x();
			const QString label = QString::number(val);
			const int labelW = fm.horizontalAdvance(label);
			const int left = handleX - labelW / 2;
			const int right = left + labelW;

			if (left >= lastDrawnRight && right <= maxAllowedRight) {
				painter.drawText(QRect(left, scaleTop, labelW + TEXT_WIDTH_PADDING, scaleH),
						 Qt::AlignCenter, label);
				lastDrawnRight = right + SCALE_LABEL_GAP;
			}
		}
	}
}

void SourcePartitionSelector::mousePressEvent(QMouseEvent *event) {
	if (event->button() != Qt::LeftButton) {
		event->ignore();
		return;
	}

	const int index = partitionAtPos(event->position());
	if (index < 0) {
		event->ignore();
		return;
	}

	emit onPartitionClicked(index);
	event->accept();
}

void SourcePartitionSelector::mouseMoveEvent(QMouseEvent *event) {
	const int hovered = partitionAtPos(event->position());
	if (hovered != m_hoveredPartition) {
		m_hoveredPartition = hovered;
		setCursor(hovered >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
		update();
	}

	QWidget::mouseMoveEvent(event);
}

void SourcePartitionSelector::leaveEvent(QEvent *event) {
	if (m_hoveredPartition != -1) {
		m_hoveredPartition = -1;
		unsetCursor();
		update();
	}

	QWidget::leaveEvent(event);
}

void SourcePartitionSelector::onSliderTrackPressed(const int value) {
	m_slider->addValue(value);
}

void SourcePartitionSelector::updatePartitions() {
	emit onValuesChanged();
	update();
}

void SourcePartitionSelector::onSliderMouseEnter(QEnterEvent *) const {
	m_slider->setCursor(Qt::PointingHandCursor);
}

void SourcePartitionSelector::onSliderMouseLeave(QEvent *) const {
	m_slider->unsetCursor();
}

void SourcePartitionSelector::onHoveredValueChanged(const int value) const {
	m_slider->setCursor(value >= 0 ? Qt::SizeHorCursor : Qt::PointingHandCursor);
}

void SourcePartitionSelector::onHandleRightClicked(const QMouseEvent *event, const int index) {
	m_handleIndex = index;
	m_menu->popup(m_slider->mapToGlobal(event->pos()));
}

void SourcePartitionSelector::removeSelectedHandle() {
	if (m_handleIndex < 0) {
		return;
	}

	const int idx = m_handleIndex;
	m_handleIndex = -1;
	m_slider->removeValue(idx);
}

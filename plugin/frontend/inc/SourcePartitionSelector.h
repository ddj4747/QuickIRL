#pragma once

#include <MultiValueSlider.h>
#include <obs-frontend-api.h>
#include <QBrush>
#include <QColor>
#include <QEnterEvent>
#include <QEvent>
#include <QIcon>
#include <QMenu>
#include <QStringList>
#include <QVBoxLayout>

#ifndef NO_DISCARD
#define NO_DISCARD [[nodiscard]]
#endif

class SourcePartitionSelector : public QWidget {
	Q_OBJECT
public:
	explicit SourcePartitionSelector(QWidget *parent = nullptr, int minValue = DEFAULT_MIN_VALUE,
					 int maxValue = DEFAULT_MAX_VALUE);
	~SourcePartitionSelector() override;

	void highlightPartition(int partition);
	void setHandleValue(int index, int value) const;
	void setHandleValues(const QList<int> &values);
	void addSplitInPartition(int partitionIndex);
	void removeHandle(int index);
	void clearHandles();
	void setMaxValue(int maxValue);
	void setPartitionSceneNames(const QStringList &sceneNames);

	NO_DISCARD QList<int> getHandleValues() const;
	NO_DISCARD int minValue() const;
	NO_DISCARD int maxValue() const;

protected:
	void paintEvent(QPaintEvent *event) override;
	void mousePressEvent(QMouseEvent *event) override;
	void mouseMoveEvent(QMouseEvent *event) override;
	void leaveEvent(QEvent *event) override;

signals:
	void onValuesChanged() const;
	void onPartitionClicked(int partition) const;

private slots:
	void updatePartitions();
	void onSliderTrackPressed(int value);
	void onSliderMouseEnter(QEnterEvent *event) const;
	void onSliderMouseLeave(QEvent *event) const;
	void onHoveredValueChanged(int value) const;
	void onHandleRightClicked(const QMouseEvent *event, int index);
	void removeSelectedHandle();

private:
	static void onFrontendEvent(obs_frontend_event event, void *data);
	static QBrush makeDiagHatchBrush(const QColor &color, int lineWidth = 1, int spacing = 8);
	void refreshIcons();
	NO_DISCARD QRect barRect() const;
	NO_DISCARD int partitionAtPos(const QPointF &pos) const;

	QVBoxLayout *m_layout;
	QMenu *m_menu;
	QAction *m_removeValueAction{nullptr};
	MultiValueSlider *m_slider;
	QIcon m_sceneIcon;
	QStringList m_partitionScenes;
	int m_handleIndex = -1;
	int m_highlightedPartition = -1;
	int m_hoveredPartition = -1;

	static constexpr int DEFAULT_MIN_VALUE = 0;
	static constexpr int DEFAULT_MAX_VALUE = 10000;
	static constexpr int BAR_HEIGHT = 56;
	static constexpr int BAR_SLIDER_GAP = 4;
	static constexpr int SCALE_HEIGHT = 20;
	static constexpr int MIN_SLIDER_HEIGHT = 22;
	static constexpr int MIN_SPLIT_SPAN = 2;
	static constexpr int HATCH_LINE_WIDTH = 1;
	static constexpr int HATCH_SPACING = 8;
	static constexpr int MUTED_TEXT_ALPHA = 165;
	static constexpr int HATCH_EVEN_ALPHA = 42;
	static constexpr int HATCH_ODD_ALPHA = 26;
	static constexpr int HATCH_SELECTED_ALPHA = 90;
	static constexpr int FILL_EVEN_ALPHA = 14;
	static constexpr int FILL_ODD_ALPHA = 8;
	static constexpr int FILL_HOVERED_ALPHA = 26;
	static constexpr int FILL_SELECTED_ALPHA = 46;
	static constexpr int DIM_OVERLAY_ALPHA = 80;
	static constexpr qreal BAR_BORDER_INSET = 0.5;
	static constexpr qreal BAR_CORNER_RADIUS = 4.0;
	static constexpr qreal MIN_TITLE_FONT_PT = 8.0;
	static constexpr qreal MIN_SUB_FONT_PT = 7.5;
	static constexpr qreal SUB_FONT_SIZE_DELTA = 1.0;
	static constexpr int MIN_SEGMENT_LABEL_WIDTH = 26;
	static constexpr int SEGMENT_CONTENT_PADDING = 6;
	static constexpr int MIN_FULL_LABEL_WIDTH = 52;
	static constexpr int MIN_ICON_LABEL_WIDTH = 76;
	static constexpr int LABEL_LINE_SPACING = 2;
	static constexpr int SCENE_ICON_SIZE = 12;
	static constexpr int SCENE_ICON_GAP = 4;
	static constexpr int SELECTED_BORDER_WIDTH = 2;
	static constexpr int SELECTED_ACCENT_HEIGHT = 3;
	static constexpr int SCALE_TOP_GAP = 2;
	static constexpr int MIN_SCALE_HEIGHT = 10;
	static constexpr int SCALE_LABEL_GAP = 8;
	static constexpr int TEXT_WIDTH_PADDING = 2;
};

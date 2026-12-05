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
	explicit SourcePartitionSelector(QWidget *parent = nullptr, int minValue = 0, int maxValue = 10000);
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

	static constexpr int BAR_HEIGHT = 56;
	static constexpr int BAR_SLIDER_GAP = 4;
	static constexpr int SCALE_HEIGHT = 20;
};

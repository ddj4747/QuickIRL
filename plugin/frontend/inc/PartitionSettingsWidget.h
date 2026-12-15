#pragma once

#include <QComboBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QSpinBox>
#include <QToolButton>
#include <QVBoxLayout>
#include <obs-frontend-api.h>

class SourcePartitionSelector;

class PartitionSettingsWidget final : public QFrame {
	Q_OBJECT
public:
	PartitionSettingsWidget() = delete;
	explicit PartitionSettingsWidget(QWidget *parent, SourcePartitionSelector *selector, int index = -1,
					 int min = 0, int max = INT_MAX);
	~PartitionSettingsWidget() override;

	void setIndex(int index);
	void updateValue(int max) const;
	void setHighlighted(bool highlighted);
	void setSelectedScene(const QString &sceneName);
	[[nodiscard]] QString selectedScene() const;

signals:
	void onPartitionFocused(int index) const;
	void onSceneChanged(int index, const QString &sceneName) const;
	void onSplitRequested(int index) const;
	void onRemoveRequested(int index) const;

protected:
	void enterEvent(QEnterEvent *event) override;
	void mousePressEvent(QMouseEvent *event) override;
	void paintEvent(QPaintEvent *event) override;

private:
	static void onFrontendEvent(obs_frontend_event event, void *data);

	void onValueChanged() const;
	void refreshSceneBox();
	void refreshIcons() const;

	SourcePartitionSelector *m_selector;
	QLabel *m_headerIconLabel;
	QLabel *m_titleLabel;
	QLabel *m_rangeBadgeLabel;
	QToolButton *m_splitButton;
	QToolButton *m_removeButton;

	QLabel *m_minValueLabel;
	QLabel *m_maxValueLabel;
	QLabel *m_sceneBoxLabel;

	QHBoxLayout *m_headerLayout;
	QHBoxLayout *m_controlsLayout;
	QVBoxLayout *m_mainLayout;

	QSpinBox *m_minValue;
	QSpinBox *m_maxValue;
	QComboBox *m_sceneBox;

	QString m_selectedScene;
	int m_index;
	bool m_highlighted = false;
};

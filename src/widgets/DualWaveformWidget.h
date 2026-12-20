#pragma once

#include <QWidget>
#include <QVector>
#include <QList>
#include <QPushButton>
#include <QComboBox>
#include <QSpinBox>
#include <QCheckBox>
#include <QLabel>
#include "../conversation/ConversationTypes.h"
#include "../conversation/ConversationPlayer.h"
#include "../conversation/TimelineIndex.h"

namespace OratoV2 {

// Low-level dual-lane synchronized waveform canvas (Me + Assistant under one time ruler).
class DualLaneCanvas : public QWidget {
    Q_OBJECT

public:
    explicit DualLaneCanvas(QWidget *parent = nullptr);

    void setPeaks(const QVector<PeakPair> &mePeaks,
                  const QVector<PeakPair> &assistantPeaks,
                  qint64 durationUs);
    void setCues(const QList<TranscriptCue> &cues);
    void setGaps(const QList<TakeGap> &gaps);
    void setPositionUs(qint64 posUs);
    void setSelectionUs(qint64 startUs, qint64 endUs);
    void clearSelection();
    void setZoom(double z);
    double zoom() const { return m_zoom; }
    void setThrottled(bool throttled) { m_throttled = throttled; }
    void setCaptionsVisible(bool visible) { m_showCaptions = visible; update(); }

    bool hasSelection() const { return m_hasSelection; }
    qint64 selectionStartUs() const { return m_selStartUs; }
    qint64 selectionEndUs() const { return m_selEndUs; }

    void revealIntervalUs(qint64 startUs, qint64 endUs);

signals:
    void seekRequestedUs(qint64 posUs);
    void rangeSelectedUs(qint64 startUs, qint64 endUs);
    void cueClicked(const QString &cueId, qint64 startUs, qint64 endUs);
    void selectionCleared();

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;

private:
    int usToX(qint64 us) const;
    qint64 xToUs(int x) const;
    void drawLane(QPainter &p, int top, int height, const QVector<PeakPair> &peaks,
                  const QColor &color, const QString &label, SpeakerRole role);

    QVector<PeakPair> m_mePeaks;
    QVector<PeakPair> m_assistantPeaks;
    QList<TranscriptCue> m_cues;
    QList<TakeGap> m_gaps;
    qint64 m_durationUs = 0;
    qint64 m_positionUs = 0;
    double m_zoom = 1.0;
    int m_scrollPx = 0;
    bool m_hasSelection = false;
    qint64 m_selStartUs = 0;
    qint64 m_selEndUs = 0;
    bool m_mouseDown = false;
    bool m_dragging = false;
    int m_dragStartX = 0;
    bool m_throttled = false;
    bool m_showCaptions = true;
    static constexpr int kRulerH = 22;
    static constexpr int kLabelW = 72;
};

// Complete Audio View panel: Dual-lane waveform + Both/Me/Assistant + separate Pause playback + speed + loop + context padding.
class DualWaveformWidget : public QWidget {
    Q_OBJECT

public:
    explicit DualWaveformWidget(ConversationPlayer *player, TimelineIndex *timeline, QWidget *parent = nullptr);

    void reloadFromPlayer();
    void refreshCues();
    void revealIntervalUs(qint64 startUs, qint64 endUs);
    void setPositionUs(qint64 posUs);
    void setThrottled(bool throttled) { m_canvas->setThrottled(throttled); }
    void setCaptionsVisible(bool visible) { m_canvas->setCaptionsVisible(visible); }

    bool hasSelection() const { return m_canvas->hasSelection(); }
    qint64 selectionStartUs() const { return m_canvas->selectionStartUs(); }
    qint64 selectionEndUs() const { return m_canvas->selectionEndUs(); }

signals:
    void playPauseRequested();
    void seekRequestedUs(qint64 posUs);
    void rangeSelectedUs(qint64 startUs, qint64 endUs);
    void cueSelected(const QString &cueId);
    void openReviewRequested(const QString &cueId);

private:
    void updateListenModeButtons(ListenMode mode);

    ConversationPlayer *m_player = nullptr;
    TimelineIndex *m_timeline = nullptr;
    DualLaneCanvas *m_canvas = nullptr;

    QPushButton *m_playPauseBtn = nullptr;
    QPushButton *m_bothBtn = nullptr;
    QPushButton *m_meBtn = nullptr;
    QPushButton *m_assistantBtn = nullptr;
    QCheckBox *m_useSentMicCheck = nullptr;
    QLabel *m_timeLabel = nullptr;
    QComboBox *m_speedCombo = nullptr;
    QPushButton *m_loopSelBtn = nullptr;
    QPushButton *m_replaySelBtn = nullptr;
    QPushButton *m_contextBtn = nullptr;
    QSpinBox *m_leadInSpin = nullptr;
    QSpinBox *m_tailSpin = nullptr;
};

} // namespace OratoV2

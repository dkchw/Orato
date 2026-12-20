#include "DualWaveformWidget.h"
#include "FlowLayout.h"
#include <QPainter>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <algorithm>
#include <cmath>

namespace OratoV2 {

DualLaneCanvas::DualLaneCanvas(QWidget *parent)
    : QWidget(parent) {
    setMinimumHeight(175);
    setMouseTracking(true);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

void DualLaneCanvas::setPeaks(const QVector<PeakPair> &mePeaks,
                              const QVector<PeakPair> &assistantPeaks,
                              qint64 durationUs) {
    m_mePeaks = mePeaks;
    m_assistantPeaks = assistantPeaks;
    m_durationUs = durationUs;
    m_scrollPx = 0;
    update();
}

void DualLaneCanvas::setCues(const QList<TranscriptCue> &cues) {
    m_cues = cues;
    update();
}

void DualLaneCanvas::setGaps(const QList<TakeGap> &gaps) {
    m_gaps = gaps;
    update();
}

void DualLaneCanvas::setPositionUs(qint64 posUs) {
    m_positionUs = posUs;
    if (!m_throttled) update();
}

void DualLaneCanvas::setSelectionUs(qint64 startUs, qint64 endUs) {
    if (endUs <= startUs) {
        clearSelection();
        return;
    }
    m_hasSelection = true;
    m_selStartUs = startUs;
    m_selEndUs = endUs;
    update();
}

void DualLaneCanvas::clearSelection() {
    if (m_hasSelection) {
        m_hasSelection = false;
        m_selStartUs = 0;
        m_selEndUs = 0;
        emit selectionCleared();
        update();
    }
}

void DualLaneCanvas::setZoom(double z) {
    m_zoom = std::clamp(z, 1.0, 20.0);
    if (m_zoom <= 1.01) m_scrollPx = 0;
    update();
}

void DualLaneCanvas::revealIntervalUs(qint64 startUs, qint64 endUs) {
    setSelectionUs(startUs, endUs);
    int plotW = std::max(1, width() - kLabelW);
    int totalW = static_cast<int>(plotW * m_zoom);
    if (m_durationUs > 0 && m_zoom > 1.0) {
        int centerX = static_cast<int>(((startUs + endUs) / 2.0 / m_durationUs) * totalW);
        m_scrollPx = std::clamp(centerX - plotW / 2, 0, std::max(0, totalW - plotW));
    }
    update();
}

int DualLaneCanvas::usToX(qint64 us) const {
    if (m_durationUs <= 0) return kLabelW;
    int plotW = std::max(1, width() - kLabelW);
    int totalW = static_cast<int>(plotW * m_zoom);
    return kLabelW + static_cast<int>((static_cast<double>(us) / m_durationUs) * totalW) - m_scrollPx;
}

qint64 DualLaneCanvas::xToUs(int x) const {
    if (m_durationUs <= 0) return 0;
    int plotW = std::max(1, width() - kLabelW);
    int totalW = static_cast<int>(plotW * m_zoom);
    double rel = std::clamp(static_cast<double>(x - kLabelW + m_scrollPx) / totalW, 0.0, 1.0);
    return static_cast<qint64>(std::llround(rel * m_durationUs));
}

void DualLaneCanvas::drawLane(QPainter &p, int top, int height, const QVector<PeakPair> &peaks,
                              const QColor &color, const QString &label, SpeakerRole role) {
    int w = width();
    int cy = top + height / 2;

    // Lane label rail
    p.fillRect(0, top, kLabelW, height, QColor(14, 24, 32));
    p.setPen(color);
    QFont lf = font();
    lf.setBold(true);
    lf.setPointSize(9);
    p.setFont(lf);
    p.drawText(6, top, kLabelW - 8, height, Qt::AlignVCenter | Qt::AlignLeft, label);

    // Center line
    p.setPen(QColor(35, 48, 60));
    p.drawLine(kLabelW, cy, w, cy);

    // Waveform peaks
    if (!peaks.isEmpty() && m_durationUs > 0) {
        int plotW = std::max(1, w - kLabelW);
        int totalW = static_cast<int>(plotW * m_zoom);
        float halfH = (height / 2.0f) * 0.80f;
        p.setPen(color);
        for (int px = 0; px < plotW; ++px) {
            int idx = static_cast<int>((static_cast<qint64>(px + m_scrollPx) * peaks.size()) / std::max(1, totalW));
            if (idx >= 0 && idx < peaks.size()) {
                int y0 = cy - static_cast<int>(peaks[idx].maxVal * halfH);
                int y1 = cy - static_cast<int>(peaks[idx].minVal * halfH);
                if (y0 == y1) { y0 -= 1; y1 += 1; }
                p.drawLine(kLabelW + px, y0, kLabelW + px, y1);
            }
        }
    }

    // Cue overlays (including cancelled received-only tails on Assistant lane!)
    for (const auto &c : m_cues) {
        if (c.role != role) continue;
        int x0 = std::max(kLabelW, usToX(c.startUs));
        int x1 = std::min(w, usToX(c.endUs));
        if (x1 > x0) {
            QColor fill = color;
            fill.setAlpha(30);
            p.fillRect(x0, top + 2, x1 - x0, height - 4, fill);
            QColor border = color;
            border.setAlpha(150);
            p.setPen(border);
            p.drawRect(x0, top + 2, x1 - x0, height - 4);
            if (m_showCaptions && x1 - x0 > 36) {
                QFont cf = font();
                cf.setPointSize(7);
                p.setFont(cf);
                p.setPen(QColor(226, 232, 240));
                QString txt = c.isMissingCaption ? tr("(audio only)") : c.currentText();
                p.drawText(x0 + 4, top + 12, p.fontMetrics().elidedText(txt, Qt::ElideRight, x1 - x0 - 8));
            }
        }
        // Highlight unplayed received-only tail distinctly (never mixed into playback!)
        if (c.interrupted && c.receivedEndUs > c.playedEndUs && c.playedEndUs >= 0) {
            int tx0 = std::max(kLabelW, usToX(c.playedEndUs));
            int tx1 = std::min(w, usToX(c.receivedEndUs));
            if (tx1 > tx0) {
                p.fillRect(tx0, top + 2, std::max(3, tx1 - tx0), height - 4, QBrush(QColor(244, 63, 94, 90), Qt::BDiagPattern));
                p.setPen(QColor(251, 113, 133));
                p.drawRect(tx0, top + 2, std::max(3, tx1 - tx0), height - 4);
            }
        }
    }
}

void DualLaneCanvas::paintEvent(QPaintEvent *) {
    QPainter p(this);
    int w = width(), h = height();
    p.fillRect(0, 0, w, h, QColor(12, 22, 29));

    // Ruler
    p.fillRect(0, 0, w, kRulerH, QColor(18, 32, 42));
    p.setPen(QColor(40, 62, 74));
    p.drawLine(0, kRulerH, w, kRulerH);

    if (m_durationUs > 0) {
        double totalSec = m_durationUs / 1'000'000.0;
        double visSec = totalSec / m_zoom;
        double step = visSec > 600 ? 60.0 : visSec > 120 ? 15.0 : visSec > 30 ? 5.0 : visSec > 10 ? 2.0 : 1.0;
        QFont rf = font(); rf.setPointSize(8); p.setFont(rf);
        for (double sec = 0.0; sec <= totalSec; sec += step) {
            int x = usToX(static_cast<qint64>(sec * 1'000'000.0));
            if (x < kLabelW || x > w) continue;
            p.setPen(QColor(90, 118, 130));
            p.drawLine(x, kRulerH - 6, x, kRulerH);
            p.setPen(QColor(168, 195, 206));
            p.drawText(x + 2, kRulerH - 7, formatDurationUs(static_cast<qint64>(sec * 1'000'000.0), false));
        }
    }

    int bodyH = h - kRulerH;
    int laneH = bodyH / 2;
    drawLane(p, kRulerH, laneH, m_mePeaks, QColor(52, 211, 153), tr("Me"), SpeakerRole::Me);
    p.setPen(QColor(35, 55, 66));
    p.drawLine(0, kRulerH + laneH, w, kRulerH + laneH);
    drawLane(p, kRulerH + laneH, bodyH - laneH, m_assistantPeaks, QColor(251, 191, 36), tr("Assistant"), SpeakerRole::Assistant);

    // Gap shading (paused / muted / recovered / dropped — distinct from silence!)
    for (const auto &g : m_gaps) {
        int gx0 = std::max(kLabelW, usToX(g.startUs));
        int gx1 = std::min(w, usToX(std::max(g.startUs + 100'000, g.endUs)));
        if (gx1 > gx0) {
            QColor gc = (g.reason == "muted") ? QColor(148, 163, 184, 55)
                      : (g.reason == "recovered" || g.reason == "disk_error") ? QColor(239, 68, 68, 65)
                      : QColor(245, 158, 11, 45);
            p.fillRect(gx0, kRulerH, std::max(3, gx1 - gx0), bodyH, gc);
        }
    }

    // Active selection overlay
    if (m_hasSelection && m_durationUs > 0) {
        int x0 = std::max(kLabelW, usToX(m_selStartUs));
        int x1 = std::min(w, usToX(m_selEndUs));
        if (x1 > x0) {
            p.fillRect(x0, kRulerH, x1 - x0, bodyH, QColor(94, 234, 212, 35));
            p.setPen(QPen(QColor(94, 234, 212, 220), 2));
            p.drawLine(x0, kRulerH, x0, h);
            p.drawLine(x1, kRulerH, x1, h);
        }
    }

    // Playhead
    if (m_durationUs > 0) {
        int px = usToX(m_positionUs);
        if (px >= kLabelW && px <= w) {
            p.setPen(QPen(QColor(255, 82, 82), 2));
            p.drawLine(px, 0, px, h);
        }
    }
}

void DualLaneCanvas::mousePressEvent(QMouseEvent *event) {
    if (event->button() == Qt::RightButton) {
        clearSelection();
        return;
    }
    if (event->button() == Qt::LeftButton) {
        m_mouseDown = true;
        m_dragging = false;
        m_dragStartX = event->pos().x();
    }
}

void DualLaneCanvas::mouseMoveEvent(QMouseEvent *event) {
    if (!m_mouseDown) return;
    if (!m_dragging && std::abs(event->pos().x() - m_dragStartX) > 4) {
        m_dragging = true;
    }
    if (m_dragging) {
        qint64 a = xToUs(m_dragStartX);
        qint64 b = xToUs(event->pos().x());
        m_selStartUs = std::min(a, b);
        m_selEndUs = std::max(a, b);
        m_hasSelection = (m_selEndUs > m_selStartUs);
        update();
    }
}

void DualLaneCanvas::mouseReleaseEvent(QMouseEvent *event) {
    if (event->button() != Qt::LeftButton) return;
    if (m_dragging && m_hasSelection) {
        emit rangeSelectedUs(m_selStartUs, m_selEndUs);
    } else {
        qint64 clickedUs = xToUs(event->pos().x());
        emit seekRequestedUs(clickedUs);
        for (const auto &c : m_cues) {
            if (clickedUs >= c.startUs && clickedUs < c.endUs) {
                emit cueClicked(c.cueId, c.startUs, c.endUs);
                break;
            }
        }
    }
    m_mouseDown = false;
    m_dragging = false;
}

void DualLaneCanvas::wheelEvent(QWheelEvent *event) {
    if (event->modifiers() & Qt::ControlModifier) {
        setZoom(event->angleDelta().y() > 0 ? m_zoom * 1.25 : m_zoom / 1.25);
        event->accept();
    } else {
        QWidget::wheelEvent(event);
    }
}

// -----------------------------------------------------------------------------
// DualWaveformWidget
// -----------------------------------------------------------------------------
DualWaveformWidget::DualWaveformWidget(ConversationPlayer *player, TimelineIndex *timeline, QWidget *parent)
    : QWidget(parent)
    , m_player(player)
    , m_timeline(timeline) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(4);

    // Responsive control strip above dual lanes
    auto *bar = new QWidget(this);
    bar->setStyleSheet("background: #10242c; border: 1px solid #204250; border-radius: 6px;");
    auto *flow = new FlowLayout(bar, 4, 6, 4);

    m_playPauseBtn = new QPushButton(tr("Play playback"), bar);
    m_playPauseBtn->setToolTip(tr("Play / Pause saved audio only (does NOT affect live recording or cloud billing)"));
    m_playPauseBtn->setStyleSheet("background: #059669; color: white; font-weight: 700; padding: 4px 10px; border-radius: 4px;");
    connect(m_playPauseBtn, &QPushButton::clicked, this, &DualWaveformWidget::playPauseRequested);
    flow->addWidget(m_playPauseBtn);

    auto makeModeBtn = [&](const QString &lbl, ListenMode mode) {
        auto *b = new QPushButton(lbl, bar);
        b->setCheckable(true);
        connect(b, &QPushButton::clicked, this, [this, mode]() {
            if (m_player) m_player->setListenMode(mode);
            updateListenModeButtons(mode);
        });
        flow->addWidget(b);
        return b;
    };
    m_bothBtn = makeModeBtn(tr("Both"), ListenMode::Both);
    m_meBtn = makeModeBtn(tr("Me"), ListenMode::MeOnly);
    m_assistantBtn = makeModeBtn(tr("Assistant"), ListenMode::AssistantOnly);
    updateListenModeButtons(ListenMode::Both);

    m_useSentMicCheck = new QCheckBox(tr("Sent mic"), bar);
    m_useSentMicCheck->setToolTip(tr("Switch Me lane to cleaned Sent mic track if speaker bleed is present"));
    connect(m_useSentMicCheck, &QCheckBox::toggled, this, [this](bool c) {
        if (m_player) m_player->setUseSentMic(c);
    });
    flow->addWidget(m_useSentMicCheck);

    m_timeLabel = new QLabel("00:00.000 / 00:00.000", bar);
    m_timeLabel->setStyleSheet("font-family: monospace; color: #5eead4; font-weight: 600; padding: 2px 6px;");
    flow->addWidget(m_timeLabel);

    m_speedCombo = new QComboBox(bar);
    for (double sp : {0.5, 0.75, 1.0, 1.25, 1.5, 2.0}) {
        m_speedCombo->addItem(QString("%1x").arg(sp, 0, 'g', 3), sp);
    }
    m_speedCombo->setCurrentIndex(2);
    connect(m_speedCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (m_player) m_player->setPlaybackRate(m_speedCombo->itemData(idx).toDouble());
    });
    flow->addWidget(m_speedCombo);

    m_replaySelBtn = new QPushButton(tr("Replay selection"), bar);
    connect(m_replaySelBtn, &QPushButton::clicked, this, [this]() {
        if (m_player && m_canvas->hasSelection()) {
            m_player->playRangeUs(m_canvas->selectionStartUs(), m_canvas->selectionEndUs(), m_loopSelBtn->isChecked());
        }
    });
    flow->addWidget(m_replaySelBtn);

    m_loopSelBtn = new QPushButton(tr("Loop"), bar);
    m_loopSelBtn->setCheckable(true);
    connect(m_loopSelBtn, &QPushButton::toggled, this, [this](bool c) {
        if (m_player) m_player->setLoopRange(c);
    });
    flow->addWidget(m_loopSelBtn);

    m_contextBtn = new QPushButton(tr("Hear in context"), bar);
    connect(m_contextBtn, &QPushButton::clicked, this, [this]() {
        if (m_player && m_canvas->hasSelection()) {
            m_player->setContextPaddingMs(m_leadInSpin->value() * 1000, m_tailSpin->value() * 1000);
            m_player->playInContextUs(m_canvas->selectionStartUs(), m_canvas->selectionEndUs(), m_loopSelBtn->isChecked());
        }
    });
    flow->addWidget(m_contextBtn);

    m_leadInSpin = new QSpinBox(bar);
    m_leadInSpin->setRange(0, 15); m_leadInSpin->setValue(2); m_leadInSpin->setPrefix("-"); m_leadInSpin->setSuffix("s");
    m_leadInSpin->setToolTip(tr("Context lead-in seconds"));
    flow->addWidget(m_leadInSpin);

    m_tailSpin = new QSpinBox(bar);
    m_tailSpin->setRange(0, 15); m_tailSpin->setValue(2); m_tailSpin->setPrefix("+"); m_tailSpin->setSuffix("s");
    m_tailSpin->setToolTip(tr("Context tail seconds"));
    flow->addWidget(m_tailSpin);

    auto *zoomIn = new QPushButton(tr("Zoom +"), bar);
    connect(zoomIn, &QPushButton::clicked, this, [this]() { m_canvas->setZoom(m_canvas->zoom() * 1.4); });
    flow->addWidget(zoomIn);
    auto *zoomFit = new QPushButton(tr("Fit"), bar);
    connect(zoomFit, &QPushButton::clicked, this, [this]() { m_canvas->setZoom(1.0); });
    flow->addWidget(zoomFit);

    root->addWidget(bar);

    m_canvas = new DualLaneCanvas(this);
    connect(m_canvas, &DualLaneCanvas::seekRequestedUs, this, &DualWaveformWidget::seekRequestedUs);
    connect(m_canvas, &DualLaneCanvas::rangeSelectedUs, this, &DualWaveformWidget::rangeSelectedUs);
    connect(m_canvas, &DualLaneCanvas::cueClicked, this, [this](const QString &cueId, qint64 s, qint64 e) {
        m_canvas->setSelectionUs(s, e);
        emit cueSelected(cueId);
    });
    root->addWidget(m_canvas, 1);

    if (m_player) {
        connect(m_player, &ConversationPlayer::positionChangedUs, this, &DualWaveformWidget::setPositionUs);
        connect(m_player, &ConversationPlayer::playbackStateChanged, this, [this](bool playing, bool) {
            m_playPauseBtn->setText(playing ? tr("Pause playback") : tr("Play playback"));
        });
    }
}

void DualWaveformWidget::updateListenModeButtons(ListenMode mode) {
    auto style = [](bool active) {
        return active ? QStringLiteral("background: #34d399; color: #052e16; font-weight: 800; padding: 4px 10px; border-radius: 4px;")
                      : QStringLiteral("background: #1b343f; color: #e2e8f0; padding: 4px 10px; border-radius: 4px;");
    };
    m_bothBtn->setChecked(mode == ListenMode::Both);
    m_meBtn->setChecked(mode == ListenMode::MeOnly);
    m_assistantBtn->setChecked(mode == ListenMode::AssistantOnly);
    m_bothBtn->setStyleSheet(style(mode == ListenMode::Both));
    m_meBtn->setStyleSheet(style(mode == ListenMode::MeOnly));
    m_assistantBtn->setStyleSheet(style(mode == ListenMode::AssistantOnly));
}

void DualWaveformWidget::reloadFromPlayer() {
    if (!m_player) return;
    auto mePeaks = m_player->loadLanePeaks(TrackKind::Mic, 2400);
    auto asstPeaks = m_player->loadLanePeaks(TrackKind::Rendered, 2400);
    m_canvas->setPeaks(mePeaks, asstPeaks, m_player->durationUs());
    refreshCues();
    setPositionUs(m_player->positionUs());
}

void DualWaveformWidget::refreshCues() {
    if (!m_timeline) return;
    m_canvas->setCues(m_timeline->cues());
    m_canvas->setGaps(m_timeline->gaps());
}

void DualWaveformWidget::revealIntervalUs(qint64 startUs, qint64 endUs) {
    m_canvas->revealIntervalUs(startUs, endUs);
}

void DualWaveformWidget::setPositionUs(qint64 posUs) {
    m_canvas->setPositionUs(posUs);
    qint64 dur = m_player ? m_player->durationUs() : 0;
    m_timeLabel->setText(QString("%1 / %2").arg(formatDurationUs(posUs), formatDurationUs(dur)));
}

} // namespace OratoV2

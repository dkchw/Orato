#pragma once

#include <QWidget>
#include <QLabel>
#include <QPushButton>
#include "../conversation/ConversationController.h"

namespace OratoV2 {

// Persistent stop, status, rate, and timer bar shown across Chat, Audio, and Split views.
class SessionControlBar : public QWidget {
    Q_OBJECT

public:
    explicit SessionControlBar(ConversationController *controller, QWidget *parent = nullptr);

public slots:
    void refresh();
    void showWarning(const QString &text);
    void clearWarning();

signals:
    void resumeRequested();
    void resourcesRequested();
    void continueInNewTakeRequested();
    void retryVoiceRequested();
    void voiceDetailsRequested();

private:
    ConversationController *m_controller = nullptr;

    QLabel *m_stateBadge = nullptr;
    QLabel *m_statusLabel = nullptr;
    QPushButton *m_meterBtn = nullptr;
    QLabel *m_timerLabel = nullptr;

    QPushButton *m_stopReplyBtn = nullptr;
    QPushButton *m_muteMicBtn = nullptr;
    QPushButton *m_voiceOffBtn = nullptr;
    QPushButton *m_captionsOffBtn = nullptr;
    QPushButton *m_stopCloudBtn = nullptr;
    QPushButton *m_endSaveBtn = nullptr;
    QPushButton *m_pauseAllBtn = nullptr;
    QPushButton *m_resumeBtn = nullptr;
    QPushButton *m_continueBtn = nullptr;
    QPushButton *m_retryVoiceBtn = nullptr;
    QPushButton *m_voiceDetailsBtn = nullptr;

    QLabel *m_warningBanner = nullptr;
};

} // namespace OratoV2

#pragma once

#include <QWidget>
#include <QPushButton>
#include <QSplitter>
#include <QStackedWidget>
#include <QLabel>
#include "../conversation/ConversationController.h"
#include "SessionControlBar.h"
#include "ChatView.h"
#include "DualWaveformWidget.h"

namespace OratoV2 {

// Unified Conversation workspace holding ONE persistent ChatView, ONE DualWaveformWidget,
// and ONE SessionControlBar across Chat, Audio, and Split views.
// Switching views NEVER recreates views, resets drafts/timers/scroll, or touches connections/costs!
class ConversationWorkspaceWidget : public QWidget {
    Q_OBJECT

public:
    enum class ViewMode { Chat, Audio, Split };

    explicit ConversationWorkspaceWidget(ConversationController *controller, QWidget *parent = nullptr);

    void setViewMode(ViewMode mode);
    ViewMode viewMode() const { return m_viewMode; }
    void reloadCurrentTake();

    ChatView* chatView() const { return m_chatView; }
    DualWaveformWidget* waveformWidget() const { return m_waveform; }
    SessionControlBar* controlBar() const { return m_controlBar; }

signals:
    void loadDemoRequested();
    void exportRequested();
    void importArchiveRequested();
    void continueInNewTakeRequested();
    void recordRetryRequested(const QString &feedbackId, const QString &cueId);
    void askAiSendRequested(const QString &draft, const QList<QPair<QString, QString>> &context,
                            const QStringList &contextIds, const QString &model, int maxTokens);
    void cloudReviewRequested(const QString &cueId, int revision);
    void syntheticExampleRequested(const QString &feedbackId, const QString &text);
    void settingsRequested();

private:
    bool guardLiveReplay();

    ConversationController *m_controller = nullptr;
    ViewMode m_viewMode = ViewMode::Chat;

    SessionControlBar *m_controlBar = nullptr;
    QPushButton *m_chatBtn = nullptr;
    QPushButton *m_audioBtn = nullptr;
    QPushButton *m_splitBtn = nullptr;

    QSplitter *m_splitter = nullptr;
    ChatView *m_chatView = nullptr;
    DualWaveformWidget *m_waveform = nullptr;
};

} // namespace OratoV2

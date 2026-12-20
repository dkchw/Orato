#pragma once

#include <QWidget>
#include <QPushButton>
#include <QSplitter>
#include <QStackedWidget>
#include <QLabel>
#include <QComboBox>
#include <QCheckBox>
#include <QSpinBox>
#include <QPlainTextEdit>
#include "../conversation/ConversationController.h"
#include "SessionControlBar.h"
#include "ChatView.h"
#include "DualWaveformWidget.h"

namespace OratoV2 {

// Unified Conversation workspace holding:
//  - A quiet Before-First-Start setup panel (creates NO take, device, or request!)
//  - ONE persistent ChatView, ONE DualWaveformWidget, and ONE SessionControlBar across Chat/Audio/Split
// Switching views NEVER recreates views, resets drafts/timers/scroll, or touches connections/costs!
class ConversationWorkspaceWidget : public QWidget {
    Q_OBJECT

public:
    enum class ViewMode { Chat, Audio, Split };

    explicit ConversationWorkspaceWidget(ConversationController *controller, QWidget *parent = nullptr);

    void setViewMode(ViewMode mode);
    ViewMode viewMode() const { return m_viewMode; }
    void reloadCurrentTake();
    void showSetupScreen(const QString &defaultLanguage = QStringLiteral("de"));
    void refreshSetupSummary();
    bool isSetupScreenVisible() const;

    ChatView* chatView() const { return m_chatView; }
    DualWaveformWidget* waveformWidget() const { return m_waveform; }
    SessionControlBar* controlBar() const { return m_controlBar; }

signals:
    void startConversationRequested(const ResumeSelection &selection);
    void localNoteFromSetupRequested(const QString &text);
    void askAiFromSetupRequested(const QString &text);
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
    void testSpeakerRequested();

private:
    bool guardLiveReplay();
    void buildSetupPanel(QWidget *parent);

    ConversationController *m_controller = nullptr;
    ViewMode m_viewMode = ViewMode::Chat;

    QWidget *m_headerBar = nullptr;
    SessionControlBar *m_controlBar = nullptr;
    QPushButton *m_chatBtn = nullptr;
    QPushButton *m_audioBtn = nullptr;
    QPushButton *m_splitBtn = nullptr;
    QPushButton *m_searchBtn = nullptr;
    QPushButton *m_exportBtn = nullptr;
    QAction *m_hideCaptionsAct = nullptr;

    QStackedWidget *m_bodyStack = nullptr;
    QWidget *m_setupPanel = nullptr;
    QComboBox *m_practiceCombo = nullptr;
    QCheckBox *m_captionMySpeechCheck = nullptr;
    QComboBox *m_setupLangCombo = nullptr;
    QLabel *m_setupSummaryLabel = nullptr;
    QLabel *m_setupMissingLabel = nullptr;
    QPushButton *m_runOptsToggle = nullptr;
    QWidget *m_runOptsBox = nullptr;
    QSpinBox *m_setupMinutesSpin = nullptr;
    QSpinBox *m_setupIdleSpin = nullptr;
    QCheckBox *m_setupKeepLocalCheck = nullptr;

    QSplitter *m_splitter = nullptr;
    ChatView *m_chatView = nullptr;
    DualWaveformWidget *m_waveform = nullptr;
};

} // namespace OratoV2

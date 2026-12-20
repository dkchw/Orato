#pragma once

#include <QDialog>
#include <QTabWidget>
#include <QComboBox>
#include <QSpinBox>
#include <QCheckBox>
#include <QLineEdit>
#include <QPushButton>
#include <QLabel>
#include <QRadioButton>
#include "../whisper/WhisperEngine.h"
#include "../whisper/ModelManager.h"
#include "../tts/PocketTTSEngine.h"
#include "../audio/AudioPlayer.h"
#include "../conversation/ConversationController.h"

class ConfigDialog : public QDialog {
    Q_OBJECT

public:
    explicit ConfigDialog(WhisperEngine *whisper,
                          ModelManager *modelManager,
                          PocketTTSEngine *tts,
                          AudioPlayer *player,
                          bool sidebarOnRight,
                          QWidget *parent = nullptr,
                          OratoV2::ConversationController *convController = nullptr);
    ~ConfigDialog() override = default;

    bool isSidebarOnRight() const;
    void openConversationTab();

signals:
    void sidebarDockSideChanged(bool onRight);
    void openModelManagerRequested();

private slots:
    void onTestVoiceClicked();
    void onApplyClicked();

private:
    void setupUi();
    void setupWhisperTab();
    void setupTtsTab();
    void setupWorkspaceTab();
    void setupConversationTab();

    WhisperEngine *m_whisper = nullptr;
    ModelManager *m_modelManager = nullptr;
    PocketTTSEngine *m_tts = nullptr;
    AudioPlayer *m_player = nullptr;
    OratoV2::ConversationController *m_convController = nullptr;
    bool m_sidebarOnRight = false;

    QTabWidget *m_tabWidget = nullptr;

    // Whisper Tab Widgets
    QComboBox *m_whisperModelCombo = nullptr;
    QComboBox *m_whisperLangCombo = nullptr;
    QSpinBox *m_whisperThreadsSpin = nullptr;
    QCheckBox *m_whisperTranslateCheck = nullptr;

    // Pocket TTS Tab Widgets
    QLabel *m_ttsEngineStatusLabel = nullptr;
    QComboBox *m_ttsVoiceCombo = nullptr;
    QLineEdit *m_ttsTestInput = nullptr;
    QPushButton *m_ttsTestBtn = nullptr;
    QLabel *m_ttsTestStatusLabel = nullptr;

    // Workspace Tab Widgets
    QRadioButton *m_dockLeftRadio = nullptr;
    QRadioButton *m_dockRightRadio = nullptr;

    // Conversation & Cloud Tab Widgets
    int m_convTabIndex = -1;
    QLineEdit *m_sophonKeyEdit = nullptr;
    QLineEdit *m_sonioxKeyEdit = nullptr;
    QLineEdit *m_openRouterKeyEdit = nullptr;
    QLabel *m_sophonKeyStatusLabel = nullptr;
    QLabel *m_sonioxKeyStatusLabel = nullptr;
    QLabel *m_openRouterKeyStatusLabel = nullptr;
    QCheckBox *m_saveKeysToKeyringCheck = nullptr;
    QLineEdit *m_sophonEndpointEdit = nullptr;
    QLineEdit *m_sophonModelEdit = nullptr;
    QLineEdit *m_sonioxEndpointEdit = nullptr;
    QLineEdit *m_sonioxModelEdit = nullptr;
    QLineEdit *m_sonioxHintsEdit = nullptr;
    QLineEdit *m_sonioxVocabEdit = nullptr;
    QLineEdit *m_openRouterEndpointEdit = nullptr;
    QLineEdit *m_openRouterModelEdit = nullptr;
    QCheckBox *m_zdrCheck = nullptr;
    QCheckBox *m_denyCollectCheck = nullptr;
    QCheckBox *m_pauseOnLockCheck = nullptr;
    QSpinBox *m_openRouterMaxTokensSpin = nullptr;
};

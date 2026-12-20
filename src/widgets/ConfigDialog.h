#pragma once

#include <QDialog>
#include <QTabWidget>
#include <QComboBox>
#include <QSpinBox>
#include <QDoubleSpinBox>
#include <QCheckBox>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QLabel>
#include <QRadioButton>
#include <QSet>
#include "../whisper/WhisperEngine.h"
#include "../whisper/ModelManager.h"
#include "../tts/PocketTTSEngine.h"
#include "../audio/AudioPlayer.h"
#include "../conversation/ConversationController.h"
#include "../conversation/SecurityUtils.h"
#include "../settings/AppSettings.h"

class ConfigDialog : public QDialog {
    Q_OBJECT

public:
    explicit ConfigDialog(WhisperEngine *whisper,
                          ModelManager *modelManager,
                          PocketTTSEngine *tts,
                          AudioPlayer *player,
                          bool sidebarOnRight,
                          QWidget *parent = nullptr,
                          OratoV2::ConversationController *convController = nullptr,
                          const OratoV2::AppPreferences &initialPrefs = OratoV2::AppPreferences());
    ~ConfigDialog() override = default;

    bool isSidebarOnRight() const;
    OratoV2::AppPreferences preferences() const { return m_prefs; }
    void openConversationTab();
    void openTabByName(const QString &name);

signals:
    void sidebarDockSideChanged(bool onRight);
    void preferencesApplied(const OratoV2::AppPreferences &prefs);
    void openModelManagerRequested();
    void testSpeakerRequested();

private slots:
    void onTestVoiceClicked();
    void onApplyClicked();

private:
    void setupUi();
    void setupAudioTab();
    void setupTranscriptionTab();
    void setupVoiceAndSpeechTab();
    void setupCloudPrivacyTab();
    void setupUsageTab();
    void setupWorkspaceTab();

    WhisperEngine *m_whisper = nullptr;
    ModelManager *m_modelManager = nullptr;
    PocketTTSEngine *m_tts = nullptr;
    AudioPlayer *m_player = nullptr;
    OratoV2::ConversationController *m_convController = nullptr;
    OratoV2::AppPreferences m_prefs;
    bool m_sidebarOnRight = false;

    QTabWidget *m_tabWidget = nullptr;
    int m_cloudTabIndex = -1;

    // Audio Tab
    QComboBox *m_inputDevCombo = nullptr;
    QComboBox *m_outputDevCombo = nullptr;
    QDoubleSpinBox *m_inputGainSpin = nullptr;
    QSpinBox *m_monitorVolSpin = nullptr;

    // Transcription Tab
    QComboBox *m_recordDefaultModeCombo = nullptr;
    QComboBox *m_whisperModelCombo = nullptr;
    QComboBox *m_whisperLangCombo = nullptr;
    QSpinBox *m_whisperThreadsSpin = nullptr;
    QCheckBox *m_whisperTranslateCheck = nullptr;
    QLineEdit *m_sonioxEndpointEdit = nullptr;
    QLineEdit *m_sonioxModelEdit = nullptr;
    QLineEdit *m_sonioxHintsEdit = nullptr;
    QLineEdit *m_sonioxVocabEdit = nullptr;
    QComboBox *m_openRouterSttModelCombo = nullptr;
    QLineEdit *m_openRouterSttEndpointEdit = nullptr;
    QPushButton *m_openRouterSttRefreshBtn = nullptr;
    QLabel *m_openRouterSttStatusLabel = nullptr;

    // Voice & Speech Tab
    QLineEdit *m_sophonEndpointEdit = nullptr;
    QLineEdit *m_sophonModelEdit = nullptr;
    QLineEdit *m_sophonVoiceEdit = nullptr;
    QPlainTextEdit *m_sophonInstructionsEdit = nullptr;
    QLabel *m_ttsEngineStatusLabel = nullptr;
    QComboBox *m_ttsLangCombo = nullptr;
    QComboBox *m_ttsVoiceCombo = nullptr;
    QMap<QString, QString> m_pendingTtsVoiceByLang;
    QLineEdit *m_ttsTestInput = nullptr;
    QPushButton *m_ttsTestBtn = nullptr;
    QLabel *m_ttsTestStatusLabel = nullptr;

    // Cloud & Privacy Tab (deferred credential mutations — Cancel leaves keyring untouched!)
    QLineEdit *m_sophonKeyEdit = nullptr;
    QLineEdit *m_sonioxKeyEdit = nullptr;
    QLineEdit *m_openRouterKeyEdit = nullptr;
    QLabel *m_sophonKeyStatusLabel = nullptr;
    QLabel *m_sonioxKeyStatusLabel = nullptr;
    QLabel *m_openRouterKeyStatusLabel = nullptr;
    QSet<int> m_pendingClearProviders;
    QCheckBox *m_saveKeysToKeyringCheck = nullptr;
    QLineEdit *m_openRouterEndpointEdit = nullptr;
    QLineEdit *m_openRouterModelEdit = nullptr;
    QSpinBox *m_openRouterMaxTokensSpin = nullptr;
    QCheckBox *m_zdrCheck = nullptr;
    QCheckBox *m_denyCollectCheck = nullptr;

    // Workspace Tab
    QComboBox *m_themeCombo = nullptr;
    QSpinBox *m_fontScaleSpin = nullptr;
    QRadioButton *m_dockLeftRadio = nullptr;
    QRadioButton *m_dockRightRadio = nullptr;
    QCheckBox *m_pauseOnLockCheck = nullptr;
};

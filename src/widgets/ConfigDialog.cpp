#include "ConfigDialog.h"
#include "../conversation/OpenRouterSttClient.h"
#include "ConversationDialogs.h"
#include "../conversation/SophonClient.h"
#include "../conversation/SonioxClient.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFormLayout>
#include <QGroupBox>
#include <QMessageBox>
#include <QScrollArea>
#include <QMediaDevices>
#include <QAudioDevice>
#include <QDateTime>
#include <thread>

ConfigDialog::ConfigDialog(WhisperEngine *whisper,
                           ModelManager *modelManager,
                           PocketTTSEngine *tts,
                           AudioPlayer *player,
                           bool sidebarOnRight,
                           QWidget *parent,
                           OratoV2::ConversationController *convController,
                           const OratoV2::AppPreferences &initialPrefs)
    : QDialog(parent)
    , m_whisper(whisper)
    , m_modelManager(modelManager)
    , m_tts(tts)
    , m_player(player)
    , m_convController(convController)
    , m_prefs(initialPrefs)
    , m_sidebarOnRight(sidebarOnRight) {
    m_prefs.sidebarOnRight = sidebarOnRight;
    if (m_convController) {
        m_prefs.applyConversationSettings(m_convController->settings());
    }
    m_pendingTtsVoiceByLang = m_prefs.ttsVoiceByLanguage;

    setWindowTitle(tr("Orato Settings"));
    resize(740, 620);
    setStyleSheet("QDialog { background-color: #0f1013; color: #f8fafc; }");

    setupUi();
}

bool ConfigDialog::isSidebarOnRight() const {
    return m_dockRightRadio ? m_dockRightRadio->isChecked() : m_sidebarOnRight;
}

void ConfigDialog::openConversationTab() {
    if (m_cloudTabIndex >= 0 && m_tabWidget) {
        m_tabWidget->setCurrentIndex(m_cloudTabIndex);
    }
}

void ConfigDialog::openTabByName(const QString &name) {
    if (!m_tabWidget) return;
    for (int i = 0; i < m_tabWidget->count(); ++i) {
        if (m_tabWidget->tabText(i).contains(name, Qt::CaseInsensitive)) {
            m_tabWidget->setCurrentIndex(i);
            return;
        }
    }
}

void ConfigDialog::setupUi() {
    auto *mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(14, 12, 14, 12);
    mainLayout->setSpacing(10);

    auto *headerLabel = new QLabel(tr("Orato Settings"), this);
    headerLabel->setStyleSheet("font-size: 16px; font-weight: 700; color: #818cf8;");
    mainLayout->addWidget(headerLabel);

    m_tabWidget = new QTabWidget(this);
    setupAudioTab();
    setupTranscriptionTab();
    setupVoiceAndSpeechTab();
    setupCloudPrivacyTab();
    setupUsageTab();
    setupWorkspaceTab();
    mainLayout->addWidget(m_tabWidget, 1);

    auto *btnRow = new QHBoxLayout();
    btnRow->addStretch();

    auto *cancelBtn = new QPushButton(tr("Cancel"), this);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    btnRow->addWidget(cancelBtn);

    auto *applyBtn = new QPushButton(tr("Apply & Save"), this);
    applyBtn->setStyleSheet("background-color: #4f46e5; color: white; font-weight: 700; padding: 6px 16px;");
    connect(applyBtn, &QPushButton::clicked, this, &ConfigDialog::onApplyClicked);
    btnRow->addWidget(applyBtn);

    mainLayout->addLayout(btnRow);
}

void ConfigDialog::setupAudioTab() {
    auto *tab = new QWidget(this);
    auto *layout = new QVBoxLayout(tab);
    layout->setContentsMargins(14, 14, 14, 14);
    layout->setSpacing(12);

    auto *devGroup = new QGroupBox(tr("Devices & Levels"), tab);
    auto *form = new QFormLayout(devGroup);

    m_inputDevCombo = new QComboBox(devGroup);
    m_inputDevCombo->addItem(tr("System default microphone"), QString());
    for (const auto &d : QMediaDevices::audioInputs()) {
        m_inputDevCombo->addItem(d.description(), QString::fromUtf8(d.id()));
    }
    int inIdx = m_inputDevCombo->findData(m_prefs.inputDeviceId);
    if (inIdx >= 0) m_inputDevCombo->setCurrentIndex(inIdx);
    form->addRow(tr("Microphone:"), m_inputDevCombo);

    m_outputDevCombo = new QComboBox(devGroup);
    m_outputDevCombo->addItem(tr("System default output"), QString());
    for (const auto &d : QMediaDevices::audioOutputs()) {
        m_outputDevCombo->addItem(d.description(), QString::fromUtf8(d.id()));
    }
    int outIdx = m_outputDevCombo->findData(m_prefs.outputDeviceId);
    if (outIdx >= 0) m_outputDevCombo->setCurrentIndex(outIdx);
    form->addRow(tr("Output device:"), m_outputDevCombo);

    m_inputGainSpin = new QDoubleSpinBox(devGroup);
    m_inputGainSpin->setRange(0.2, 4.0);
    m_inputGainSpin->setSingleStep(0.1);
    m_inputGainSpin->setSuffix("x");
    m_inputGainSpin->setValue(m_prefs.inputGain);
    form->addRow(tr("Capture gain (sent/analysis):"), m_inputGainSpin);

    m_monitorVolSpin = new QSpinBox(devGroup);
    m_monitorVolSpin->setRange(0, 100);
    m_monitorVolSpin->setSuffix("%");
    m_monitorVolSpin->setValue(m_prefs.monitorVolumePercent);
    form->addRow(tr("Playback / monitor volume:"), m_monitorVolSpin);

    auto *testBtn = new QPushButton(tr("Test local speaker ($0)"), devGroup);
    connect(testBtn, &QPushButton::clicked, this, &ConfigDialog::testSpeakerRequested);
    form->addRow(QString(), testBtn);
    layout->addWidget(devGroup);

    auto *guide = new QLabel(
        tr("<b>Headphones recommended:</b> For live voice calls, use headphones to keep speaker output out of your microphone. "
           "Original Conversation microphone tracks are archived pre-gain so review stays clean."),
        tab);
    guide->setWordWrap(true);
    guide->setStyleSheet("background-color: #1a1c23; border: 1px solid #272a34; padding: 10px; border-radius: 6px; font-size: 12px;");
    layout->addWidget(guide);
    layout->addStretch();

    m_tabWidget->addTab(tab, QIcon(":/icons/mic.svg"), tr("Audio"));
}

void ConfigDialog::setupTranscriptionTab() {
    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto *tab = new QWidget(scroll);
    auto *layout = new QVBoxLayout(tab);
    layout->setContentsMargins(14, 14, 14, 14);
    layout->setSpacing(12);

    auto *defGroup = new QGroupBox(tr("Record Mode Default"), tab);
    auto *defForm = new QFormLayout(defGroup);
    m_recordDefaultModeCombo = new QComboBox(defGroup);
    m_recordDefaultModeCombo->addItem(tr("Whisper · local after recording"), static_cast<int>(OratoV2::RecordTranscriptionMode::WhisperLocal));
    m_recordDefaultModeCombo->addItem(tr("Soniox · live cloud"), static_cast<int>(OratoV2::RecordTranscriptionMode::SonioxLive));
    m_recordDefaultModeCombo->addItem(tr("OpenRouter · cloud after recording"), static_cast<int>(OratoV2::RecordTranscriptionMode::OpenRouterStt));
    m_recordDefaultModeCombo->addItem(tr("Off (record audio only)"), static_cast<int>(OratoV2::RecordTranscriptionMode::Off));
    int rmIdx = m_recordDefaultModeCombo->findData(static_cast<int>(m_prefs.recordTranscriptionMode));
    if (rmIdx >= 0) m_recordDefaultModeCombo->setCurrentIndex(rmIdx);
    defForm->addRow(tr("Default transcription:"), m_recordDefaultModeCombo);

    m_whisperLangCombo = new QComboBox(defGroup);
    m_whisperLangCombo->addItem(tr("German (de)"), "de");
    m_whisperLangCombo->addItem(tr("English (en)"), "en");
    m_whisperLangCombo->addItem(tr("Auto Detect (auto)"), "auto");
    m_whisperLangCombo->addItem(tr("French (fr)"), "fr");
    m_whisperLangCombo->addItem(tr("Spanish (es)"), "es");
    m_whisperLangCombo->addItem(tr("Italian (it)"), "it");
    m_whisperLangCombo->addItem(tr("Portuguese (pt)"), "pt");
    m_whisperLangCombo->addItem(tr("Vietnamese (vi)"), "vi");
    int lIdx = m_whisperLangCombo->findData(m_prefs.defaultLanguage);
    if (lIdx >= 0) m_whisperLangCombo->setCurrentIndex(lIdx);
    defForm->addRow(tr("Default language:"), m_whisperLangCombo);
    layout->addWidget(defGroup);

    auto *whisperGroup = new QGroupBox(tr("Whisper.cpp (Local)"), tab);
    auto *wForm = new QFormLayout(whisperGroup);
    auto *modelRow = new QHBoxLayout();
    m_whisperModelCombo = new QComboBox(whisperGroup);
    auto models = m_modelManager ? m_modelManager->installedModels() : QList<InstalledModel>{};
    for (const auto &m : models) {
        m_whisperModelCombo->addItem(m.name, m.filePath);
    }
    if (models.isEmpty()) m_whisperModelCombo->addItem(tr("(No models installed)"), QString());
    QString activeModel = m_prefs.whisperModelPath.isEmpty() && m_whisper ? m_whisper->modelPath() : m_prefs.whisperModelPath;
    int mIdx = m_whisperModelCombo->findData(activeModel);
    if (mIdx >= 0) m_whisperModelCombo->setCurrentIndex(mIdx);
    modelRow->addWidget(m_whisperModelCombo, 1);
    auto *mgrBtn = new QPushButton(tr("Manage Models…"), whisperGroup);
    connect(mgrBtn, &QPushButton::clicked, this, [this]() { emit openModelManagerRequested(); });
    modelRow->addWidget(mgrBtn);
    wForm->addRow(tr("Model:"), modelRow);

    int maxThreads = std::max(1, static_cast<int>(std::thread::hardware_concurrency()));
    m_whisperThreadsSpin = new QSpinBox(whisperGroup);
    m_whisperThreadsSpin->setRange(1, maxThreads);
    m_whisperThreadsSpin->setValue(m_prefs.whisperThreads > 0 ? m_prefs.whisperThreads : (m_whisper ? m_whisper->threads() : std::max(1, maxThreads - 1)));
    wForm->addRow(tr("CPU Threads:"), m_whisperThreadsSpin);

    m_whisperTranslateCheck = new QCheckBox(tr("Translate speech to English"), whisperGroup);
    m_whisperTranslateCheck->setChecked(m_prefs.whisperTranslateToEnglish || (m_whisper && m_whisper->translate()));
    wForm->addRow(QString(), m_whisperTranslateCheck);
    layout->addWidget(whisperGroup);

    auto *orSttGroup = new QGroupBox(tr("OpenRouter Speech-to-Text (Cloud After Recording)"), tab);
    auto *orSttForm = new QFormLayout(orSttGroup);
    auto *orModelRow = new QHBoxLayout();
    m_openRouterSttModelCombo = new QComboBox(orSttGroup);
    m_openRouterSttModelCombo->setEditable(true);
    for (const auto &slug : OratoV2::OpenRouterSttClient::presetModels()) {
        m_openRouterSttModelCombo->addItem(slug, slug);
    }
    if (!m_prefs.openRouterSttModel.trimmed().isEmpty() &&
        m_openRouterSttModelCombo->findText(m_prefs.openRouterSttModel.trimmed()) < 0) {
        m_openRouterSttModelCombo->addItem(m_prefs.openRouterSttModel.trimmed(), m_prefs.openRouterSttModel.trimmed());
    }
    m_openRouterSttModelCombo->setCurrentText(m_prefs.openRouterSttModel);
    orModelRow->addWidget(m_openRouterSttModelCombo, 1);
    m_openRouterSttRefreshBtn = new QPushButton(tr("Refresh Models"), orSttGroup);
    orModelRow->addWidget(m_openRouterSttRefreshBtn);
    orSttForm->addRow(tr("Model:"), orModelRow);

    m_openRouterSttEndpointEdit = new QLineEdit(m_prefs.openRouterSttEndpoint, orSttGroup);
    orSttForm->addRow(tr("Endpoint override:"), m_openRouterSttEndpointEdit);

    m_openRouterSttStatusLabel = new QLabel(
        tr("Uses OPENROUTER_API_KEY and Cloud & Privacy policy (ZDR / data collection). Audio is split into <=45s WAV chunks."),
        orSttGroup);
    m_openRouterSttStatusLabel->setStyleSheet("color: #94a3b8; font-size: 11px;");
    m_openRouterSttStatusLabel->setWordWrap(true);
    orSttForm->addRow(QString(), m_openRouterSttStatusLabel);

    connect(m_openRouterSttRefreshBtn, &QPushButton::clicked, this, [this]() {
        auto *client = new OratoV2::OpenRouterSttClient(nullptr, this);
        m_openRouterSttRefreshBtn->setEnabled(false);
        m_openRouterSttStatusLabel->setText(tr("Fetching public STT catalog from OpenRouter…"));
        connect(client, &OratoV2::OpenRouterSttClient::modelsDiscovered, this, [this, client](const QList<OratoV2::SttModelInfo> &list) {
            const QString keep = m_openRouterSttModelCombo->currentText().trimmed();
            m_openRouterSttModelCombo->clear();
            for (const auto &preset : OratoV2::OpenRouterSttClient::presetModels()) {
                m_openRouterSttModelCombo->addItem(preset, preset);
            }
            for (const auto &info : list) {
                if (m_openRouterSttModelCombo->findData(info.id) < 0) {
                    m_openRouterSttModelCombo->addItem(info.id, info.id);
                }
            }
            if (!keep.isEmpty()) m_openRouterSttModelCombo->setCurrentText(keep);
            m_openRouterSttStatusLabel->setText(tr("Loaded %1 public STT model(s) from OpenRouter.").arg(list.size()));
            m_openRouterSttRefreshBtn->setEnabled(true);
            client->deleteLater();
        });
        connect(client, &OratoV2::OpenRouterSttClient::modelsFetchFailed, this, [this, client](const QString &err) {
            m_openRouterSttStatusLabel->setText(err);
            m_openRouterSttRefreshBtn->setEnabled(true);
            client->deleteLater();
        });
        client->fetchAvailableModels(OratoV2::OpenRouterSttClient::deriveModelsEndpoint(m_openRouterSttEndpointEdit->text()));
    });
    layout->addWidget(orSttGroup);

    auto *sonioxGroup = new QGroupBox(tr("Soniox Live Captions (Advanced)"), tab);
    auto *sForm = new QFormLayout(sonioxGroup);
    m_sonioxModelEdit = new QLineEdit(m_prefs.sonioxModel, sonioxGroup);
    m_sonioxHintsEdit = new QLineEdit(m_prefs.sonioxLanguageHints.join(", "), sonioxGroup);
    m_sonioxVocabEdit = new QLineEdit(m_prefs.sonioxVocabulary.join(", "), sonioxGroup);
    m_sonioxEndpointEdit = new QLineEdit(m_prefs.sonioxEndpoint, sonioxGroup);
    sForm->addRow(tr("Model:"), m_sonioxModelEdit);
    sForm->addRow(tr("Language hints:"), m_sonioxHintsEdit);
    sForm->addRow(tr("Vocabulary terms:"), m_sonioxVocabEdit);
    sForm->addRow(tr("Endpoint override:"), m_sonioxEndpointEdit);
    layout->addWidget(sonioxGroup);
    layout->addStretch();

    scroll->setWidget(tab);
    m_tabWidget->addTab(scroll, QIcon(":/icons/cpu.svg"), tr("Transcription"));
}

void ConfigDialog::setupVoiceAndSpeechTab() {
    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto *tab = new QWidget(scroll);
    auto *layout = new QVBoxLayout(tab);
    layout->setContentsMargins(14, 14, 14, 14);
    layout->setSpacing(12);

    auto *sophonGroup = new QGroupBox(tr("Sophon Realtime Voice"), tab);
    auto *sForm = new QFormLayout(sophonGroup);
    m_sophonModelEdit = new QLineEdit(m_prefs.sophonModel, sophonGroup);
    m_sophonVoiceEdit = new QLineEdit(m_prefs.sophonVoice, sophonGroup);
    m_sophonVoiceEdit->setPlaceholderText(tr("Leave blank for server default (e.g. chelsie or custom clone name)"));
    m_sophonEndpointEdit = new QLineEdit(m_prefs.sophonEndpoint, sophonGroup);
    m_sophonInstructionsEdit = new QPlainTextEdit(m_prefs.sophonInstructions, sophonGroup);
    m_sophonInstructionsEdit->setMaximumHeight(68);
    sForm->addRow(tr("Model:"), m_sophonModelEdit);
    sForm->addRow(tr("Voice:"), m_sophonVoiceEdit);
    sForm->addRow(tr("Practice instructions:"), m_sophonInstructionsEdit);
    sForm->addRow(tr("Endpoint override:"), m_sophonEndpointEdit);
    layout->addWidget(sophonGroup);

    auto *ttsGroup = new QGroupBox(tr("Pocket TTS (Local Synthetic Examples)"), tab);
    auto *tLay = new QVBoxLayout(ttsGroup);
    m_ttsEngineStatusLabel = new QLabel(ttsGroup);
    if (m_tts && m_tts->isAvailable()) {
        m_ttsEngineStatusLabel->setText(tr("<span style='color:#34d399; font-weight:bold;'>Ready (starts on demand)</span>"));
    } else {
        m_ttsEngineStatusLabel->setText(tr("<span style='color:#fbbf24; font-weight:bold;'>Pocket TTS executable not found</span>"));
    }
    tLay->addWidget(m_ttsEngineStatusLabel);

    auto *vForm = new QFormLayout();
    m_ttsLangCombo = new QComboBox(ttsGroup);
    m_ttsLangCombo->addItem(tr("German"), "de");
    m_ttsLangCombo->addItem(tr("English"), "en");
    m_ttsLangCombo->addItem(tr("French"), "fr");
    m_ttsLangCombo->addItem(tr("Spanish"), "es");
    m_ttsLangCombo->addItem(tr("Italian"), "it");
    m_ttsLangCombo->addItem(tr("Portuguese"), "pt");
    vForm->addRow(tr("Language:"), m_ttsLangCombo);

    m_ttsVoiceCombo = new QComboBox(ttsGroup);
    if (m_tts) {
        for (const auto &v : m_tts->availableVoices()) {
            m_ttsVoiceCombo->addItem(QString("%1 (%2)").arg(v.displayName, v.language.toUpper()), v.id);
        }
    }
    auto syncVoiceForLang = [this]() {
        const QString lang = m_ttsLangCombo->currentData().toString();
        const QString preferred = OratoV2::AppSettingsStore::preferredTtsVoice(
            [&]() { auto p = m_prefs; p.ttsVoiceByLanguage = m_pendingTtsVoiceByLang; return p; }(), lang);
        int idx = m_ttsVoiceCombo->findData(preferred);
        if (idx >= 0) m_ttsVoiceCombo->setCurrentIndex(idx);
    };
    connect(m_ttsLangCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, syncVoiceForLang);
    connect(m_ttsVoiceCombo, QOverload<int>::of(&QComboBox::activated), this, [this]() {
        m_pendingTtsVoiceByLang[m_ttsLangCombo->currentData().toString()] = m_ttsVoiceCombo->currentData().toString();
    });
    syncVoiceForLang();
    vForm->addRow(tr("Preferred voice:"), m_ttsVoiceCombo);
    tLay->addLayout(vForm);

    auto *testRow = new QHBoxLayout();
    m_ttsTestInput = new QLineEdit(tr("Hello! Welcome to Orato."), ttsGroup);
    testRow->addWidget(m_ttsTestInput, 1);
    m_ttsTestBtn = new QPushButton(tr("Test Voice"), ttsGroup);
    connect(m_ttsTestBtn, &QPushButton::clicked, this, &ConfigDialog::onTestVoiceClicked);
    testRow->addWidget(m_ttsTestBtn);
    tLay->addLayout(testRow);

    m_ttsTestStatusLabel = new QLabel(ttsGroup);
    m_ttsTestStatusLabel->setStyleSheet("color: #818cf8; font-size: 11px;");
    tLay->addWidget(m_ttsTestStatusLabel);

    layout->addWidget(ttsGroup);
    layout->addStretch();

    scroll->setWidget(tab);
    m_tabWidget->addTab(scroll, QIcon(":/icons/volume.svg"), tr("Voice & Speech"));
}

void ConfigDialog::setupCloudPrivacyTab() {
    auto *scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto *tab = new QWidget(scroll);
    auto *layout = new QVBoxLayout(tab);
    layout->setContentsMargins(14, 14, 14, 14);
    layout->setSpacing(10);

    QString buildStatus = OratoV2::SophonClient::isCompiledIn()
        ? tr("<span style='color:#34d399; font-weight:bold;'>Cloud WebSocket support: ENABLED (ORATO_ENABLE_CLOUD=ON)</span>")
        : tr("<span style='color:#fbbf24; font-weight:bold;'>Cloud WebSocket support: DISABLED in this build (local-only + HTTPS OpenRouter)</span>");
    auto *stLabel = new QLabel(buildStatus, tab);
    stLabel->setWordWrap(true);
    layout->addWidget(stLabel);

    auto *keyBox = new QGroupBox(tr("API Keys (Session Memory or Desktop Keyring — changes wait for Apply & Save)"), tab);
    auto *kLay = new QFormLayout(keyBox);
    kLay->setSpacing(8);

    auto addKeyRow = [&](const QString &label,
                         OratoV2::SecretStore::Provider provider,
                         QLineEdit *&editOut,
                         QLabel *&statusOut) {
        auto *rowWrap = new QVBoxLayout();
        rowWrap->setSpacing(2);
        auto *inputRow = new QHBoxLayout();
        editOut = new QLineEdit(keyBox);
        editOut->setEchoMode(QLineEdit::Password);
        editOut->setClearButtonEnabled(true);
        editOut->setPlaceholderText(
            tr("Enter key (blank keeps current; env: %1)").arg(OratoV2::SecretStore::envVarName(provider)));
        inputRow->addWidget(editOut, 1);

        auto *showBtn = new QPushButton(tr("Show"), keyBox);
        showBtn->setCheckable(true);
        showBtn->setFixedWidth(54);
        connect(showBtn, &QPushButton::toggled, this, [editOut, showBtn](bool checked) {
            editOut->setEchoMode(checked ? QLineEdit::Normal : QLineEdit::Password);
            showBtn->setText(checked ? tr("Hide") : tr("Show"));
        });
        inputRow->addWidget(showBtn);

        // Defer credential removal until Apply & Save so Cancel leaves keyring untouched (Phase 6)!
        auto *clearBtn = new QPushButton(tr("Clear"), keyBox);
        clearBtn->setFixedWidth(54);
        connect(clearBtn, &QPushButton::clicked, this, [this, editOut, statusOut, provider]() {
            editOut->clear();
            m_pendingClearProviders.insert(static_cast<int>(provider));
            statusOut->setText(tr("Pending removal on Apply & Save"));
        });
        inputRow->addWidget(clearBtn);

        statusOut = new QLabel(OratoV2::SecretStore::keySourceDescription(provider), keyBox);
        statusOut->setStyleSheet("color: #94a3b8; font-size: 11px;");
        rowWrap->addLayout(inputRow);
        rowWrap->addWidget(statusOut);
        kLay->addRow(label, rowWrap);
    };

    addKeyRow(tr("Sophon:"), OratoV2::SecretStore::Provider::Sophon, m_sophonKeyEdit, m_sophonKeyStatusLabel);
    addKeyRow(tr("Soniox:"), OratoV2::SecretStore::Provider::Soniox, m_sonioxKeyEdit, m_sonioxKeyStatusLabel);
    addKeyRow(tr("OpenRouter:"), OratoV2::SecretStore::Provider::OpenRouter, m_openRouterKeyEdit, m_openRouterKeyStatusLabel);

    const bool hasKeyring = OratoV2::SecretStore::isKeyringToolAvailable();
    m_saveKeysToKeyringCheck = new QCheckBox(
        hasKeyring
            ? tr("Save entered keys to desktop keyring (secret-tool)")
            : tr("Save entered keys to desktop keyring (unavailable: secret-tool not installed — session memory only)"),
        keyBox);
    m_saveKeysToKeyringCheck->setEnabled(hasKeyring);
    m_saveKeysToKeyringCheck->setChecked(hasKeyring && m_prefs.saveKeysToKeyring);
    kLay->addRow(QString(), m_saveKeysToKeyringCheck);
    layout->addWidget(keyBox);

    auto *orGroup = new QGroupBox(tr("OpenRouter Text & Review Privacy"), tab);
    auto *orForm = new QFormLayout(orGroup);
    m_openRouterModelEdit = new QLineEdit(m_prefs.openRouterModel, orGroup);
    m_openRouterMaxTokensSpin = new QSpinBox(orGroup);
    m_openRouterMaxTokensSpin->setRange(64, 4096);
    m_openRouterMaxTokensSpin->setValue(m_prefs.openRouterMaxOutputTokens);
    m_openRouterEndpointEdit = new QLineEdit(m_prefs.openRouterEndpoint, orGroup);
    m_zdrCheck = new QCheckBox(tr("Require Zero Data Retention (ZDR) — fail closed"), orGroup);
    m_zdrCheck->setChecked(m_prefs.openRouterRequireZdr);
    m_denyCollectCheck = new QCheckBox(tr("Deny data collection — fail closed"), orGroup);
    m_denyCollectCheck->setChecked(m_prefs.openRouterDenyDataCollection);
    orForm->addRow(tr("Model:"), m_openRouterModelEdit);
    orForm->addRow(tr("Max output tokens:"), m_openRouterMaxTokensSpin);
    orForm->addRow(tr("Endpoint override:"), m_openRouterEndpointEdit);
    orForm->addRow(m_zdrCheck);
    orForm->addRow(m_denyCollectCheck);
    layout->addWidget(orGroup);
    layout->addStretch();

    scroll->setWidget(tab);
    m_cloudTabIndex = m_tabWidget->addTab(scroll, QIcon(":/icons/settings.svg"), tr("Cloud & Privacy"));
}

void ConfigDialog::setupUsageTab() {
    auto *tab = new QWidget(this);
    auto *layout = new QVBoxLayout(tab);
    layout->setContentsMargins(14, 14, 14, 14);
    layout->setSpacing(12);

    auto *summary = new QLabel(tab);
    summary->setWordWrap(true);
    if (m_convController && m_convController->budget()) {
        auto snap = m_convController->budget()->snapshot(m_convController->takeId(), m_convController->activeServices(), m_convController->activeRunElapsedSeconds());
        summary->setText(tr("<b>App-wide Spending Ledger</b><br>"
                            "Monthly limit: <b>%1</b> · Reported: %2 · Pending: %3 · Reserved: %4 · Spendable: <b>%5</b><br>"
                            "Fresh installs default to <b>$0.00</b> paid allowance. Estimates never guarantee provider invoices.")
                             .arg(OratoV2::formatMicroUsd(snap.monthlyLimitMicroUsd),
                                  OratoV2::formatMicroUsd(snap.reportedMicroUsd),
                                  OratoV2::formatMicroUsd(snap.pendingMicroUsd),
                                  OratoV2::formatMicroUsd(snap.reservedMicroUsd),
                                  OratoV2::formatMicroUsd(snap.spendableMicroUsd)));
    } else {
        summary->setText(tr("Spending ledger unavailable."));
    }
    summary->setStyleSheet("background: #102a34; border: 1px solid #265161; padding: 12px; border-radius: 6px; font-size: 12px;");
    layout->addWidget(summary);

    auto *openBtn = new QPushButton(tr("Open Full Usage, Limits & Diagnostics…"), tab);
    openBtn->setEnabled(m_convController != nullptr);
    connect(openBtn, &QPushButton::clicked, this, [this]() {
        if (!m_convController) return;
        OratoV2::ResourcesDialog dlg(m_convController, this);
        dlg.exec();
    });
    layout->addWidget(openBtn);
    layout->addStretch();

    m_tabWidget->addTab(tab, tr("Usage & Limits"));
}

void ConfigDialog::setupWorkspaceTab() {
    auto *tab = new QWidget(this);
    auto *layout = new QVBoxLayout(tab);
    layout->setContentsMargins(14, 14, 14, 14);
    layout->setSpacing(12);

    auto *uiGroup = new QGroupBox(tr("Appearance & Layout"), tab);
    auto *uiForm = new QFormLayout(uiGroup);
    m_themeCombo = new QComboBox(uiGroup);
    m_themeCombo->addItem(tr("Dark theme"), "dark");
    m_themeCombo->addItem(tr("Light theme"), "light");
    int tIdx = m_themeCombo->findData(m_prefs.theme);
    if (tIdx >= 0) m_themeCombo->setCurrentIndex(tIdx);
    uiForm->addRow(tr("Theme:"), m_themeCombo);

    m_fontScaleSpin = new QSpinBox(uiGroup);
    m_fontScaleSpin->setRange(80, 160);
    m_fontScaleSpin->setSuffix("%");
    m_fontScaleSpin->setValue(m_prefs.fontScalePercent);
    uiForm->addRow(tr("Font scale:"), m_fontScaleSpin);

    m_dockLeftRadio = new QRadioButton(tr("Dock Sessions Panel on Left"), uiGroup);
    m_dockRightRadio = new QRadioButton(tr("Dock Sessions Panel on Right"), uiGroup);
    if (m_sidebarOnRight) m_dockRightRadio->setChecked(true);
    else m_dockLeftRadio->setChecked(true);
    uiForm->addRow(m_dockLeftRadio);
    uiForm->addRow(m_dockRightRadio);

    m_pauseOnLockCheck = new QCheckBox(tr("Pause capture and paid streams on lock, suspend, or exit"), uiGroup);
    m_pauseOnLockCheck->setChecked(m_prefs.pauseOnLockOrSuspend);
    uiForm->addRow(m_pauseOnLockCheck);
    layout->addWidget(uiGroup);

    auto *shortcuts = new QLabel(
        tr("<b>Keyboard Shortcuts:</b> <code>Space</code> Play/Pause · <code>R</code> Replay sentence/range · "
           "<code>Ctrl+B</code> Toggle Sessions sidebar · <code>Enter</code> Save private note (Shift+Enter newline; IME-safe). "
           "Shortcuts never fire while typing in text fields."),
        tab);
    shortcuts->setWordWrap(true);
    shortcuts->setStyleSheet("background-color: #1a1c23; border: 1px solid #272a34; padding: 10px; border-radius: 6px; font-size: 11px;");
    layout->addWidget(shortcuts);
    layout->addStretch();

    m_tabWidget->addTab(tab, QIcon(":/icons/dock.svg"), tr("Workspace"));
}

void ConfigDialog::onTestVoiceClicked() {
    if (!m_tts || !m_player) return;
    QString text = m_ttsTestInput->text().trimmed();
    if (text.isEmpty()) return;

    const QString lang = m_ttsLangCombo ? m_ttsLangCombo->currentData().toString() : m_prefs.defaultLanguage;
    const QString voice = m_ttsVoiceCombo ? m_ttsVoiceCombo->currentData().toString() : m_tts->defaultVoiceForLanguage(lang);
    QString outPath = QString("/tmp/orato_test_voice_%1.wav").arg(QDateTime::currentMSecsSinceEpoch());

    m_ttsTestBtn->setEnabled(false);
    m_ttsTestStatusLabel->setText(tr("Synthesizing voice (%1)…").arg(lang));

    auto conn = std::make_shared<QMetaObject::Connection>();
    *conn = connect(m_tts, &PocketTTSEngine::generationCompleted, this, [this, outPath, conn](const QString &path) {
        m_ttsTestBtn->setEnabled(true);
        m_ttsTestStatusLabel->setText(tr("Playing test speech…"));
        m_player->setSource(path);
        m_player->play();
        QObject::disconnect(*conn);
    });

    auto errConn = std::make_shared<QMetaObject::Connection>();
    *errConn = connect(m_tts, &PocketTTSEngine::generationFailed, this, [this, errConn](const QString &err) {
        m_ttsTestBtn->setEnabled(true);
        m_ttsTestStatusLabel->setText(tr("Test failed: %1").arg(err));
        QObject::disconnect(*errConn);
    });

    // Use the ACTUAL selected language instead of hardcoded "german" (Phase 6)!
    m_tts->generateSpeech(text, outPath, lang, voice);
}

void ConfigDialog::onApplyClicked() {
    // 1. Apply pending credential clears & new entries ONLY on Apply & Save (Cancel leaves keyring untouched!)
    QStringList keyringWarnings;
    const bool useKeyring = m_saveKeysToKeyringCheck && m_saveKeysToKeyringCheck->isEnabled() && m_saveKeysToKeyringCheck->isChecked();
    auto applyKey = [&](OratoV2::SecretStore::Provider provider, const QString &name, QLineEdit *edit) {
        if (!edit) return;
        const QString val = edit->text().trimmed();
        edit->clear();
        if (val.isEmpty()) {
            if (m_pendingClearProviders.contains(static_cast<int>(provider))) {
                OratoV2::SecretStore::clearRuntimeOverride(provider);
                if (OratoV2::SecretStore::isKeyringToolAvailable()) {
                    OratoV2::SecretStore::removeFromKeyring(provider);
                }
            }
            return;
        }
        if (useKeyring) {
            QString err;
            if (OratoV2::SecretStore::storeInKeyring(provider, val, &err)) {
                OratoV2::SecretStore::clearRuntimeOverride(provider);
            } else {
                OratoV2::SecretStore::setRuntimeOverride(provider, val);
                keyringWarnings.append(tr("%1: %2 (kept in session memory instead)").arg(name, err));
            }
        } else {
            OratoV2::SecretStore::setRuntimeOverride(provider, val);
        }
    };
    applyKey(OratoV2::SecretStore::Provider::Sophon, tr("Sophon"), m_sophonKeyEdit);
    applyKey(OratoV2::SecretStore::Provider::Soniox, tr("Soniox"), m_sonioxKeyEdit);
    applyKey(OratoV2::SecretStore::Provider::OpenRouter, tr("OpenRouter"), m_openRouterKeyEdit);
    if (!keyringWarnings.isEmpty()) {
        QMessageBox::warning(this, tr("Keyring Unavailable"), keyringWarnings.join('\n'));
    }

    // 2. Update unified AppPreferences snapshot
    if (m_inputDevCombo) {
        m_prefs.inputDeviceId = m_inputDevCombo->currentData().toString();
        m_prefs.inputDeviceName = m_inputDevCombo->currentText();
    }
    if (m_outputDevCombo) {
        m_prefs.outputDeviceId = m_outputDevCombo->currentData().toString();
        m_prefs.outputDeviceName = m_outputDevCombo->currentText();
    }
    if (m_inputGainSpin) m_prefs.inputGain = static_cast<float>(m_inputGainSpin->value());
    if (m_monitorVolSpin) m_prefs.monitorVolumePercent = m_monitorVolSpin->value();

    if (m_recordDefaultModeCombo) {
        m_prefs.recordTranscriptionMode = static_cast<OratoV2::RecordTranscriptionMode>(m_recordDefaultModeCombo->currentData().toInt());
    }
    if (m_whisperLangCombo) m_prefs.defaultLanguage = m_whisperLangCombo->currentData().toString();
    if (m_whisperModelCombo && !m_whisperModelCombo->currentData().toString().isEmpty()) {
        m_prefs.whisperModelPath = m_whisperModelCombo->currentData().toString();
    }
    if (m_whisperThreadsSpin) m_prefs.whisperThreads = m_whisperThreadsSpin->value();
    if (m_whisperTranslateCheck) m_prefs.whisperTranslateToEnglish = m_whisperTranslateCheck->isChecked();

    m_prefs.sophonEndpoint = m_sophonEndpointEdit->text().trimmed();
    m_prefs.sophonModel = m_sophonModelEdit->text().trimmed();
    m_prefs.sophonVoice = m_sophonVoiceEdit->text().trimmed();
    m_prefs.sophonInstructions = m_sophonInstructionsEdit->toPlainText().trimmed();
    m_prefs.sonioxEndpoint = m_sonioxEndpointEdit->text().trimmed();
    m_prefs.sonioxModel = m_sonioxModelEdit->text().trimmed();
    m_prefs.sonioxLanguageHints.clear();
    for (const auto &h : m_sonioxHintsEdit->text().split(',', Qt::SkipEmptyParts)) m_prefs.sonioxLanguageHints.append(h.trimmed());
    m_prefs.sonioxVocabulary.clear();
    for (const auto &v : m_sonioxVocabEdit->text().split(',', Qt::SkipEmptyParts)) m_prefs.sonioxVocabulary.append(v.trimmed());
    m_prefs.ttsVoiceByLanguage = m_pendingTtsVoiceByLang;

    m_prefs.openRouterEndpoint = m_openRouterEndpointEdit->text().trimmed();
    m_prefs.openRouterModel = m_openRouterModelEdit->text().trimmed();
    if (m_openRouterSttModelCombo) m_prefs.openRouterSttModel = m_openRouterSttModelCombo->currentText().trimmed();
    if (m_openRouterSttEndpointEdit) m_prefs.openRouterSttEndpoint = m_openRouterSttEndpointEdit->text().trimmed();
    m_prefs.openRouterMaxOutputTokens = m_openRouterMaxTokensSpin->value();
    m_prefs.openRouterRequireZdr = m_zdrCheck->isChecked();
    m_prefs.openRouterDenyDataCollection = m_denyCollectCheck->isChecked();
    m_prefs.saveKeysToKeyring = useKeyring;

    if (m_themeCombo) m_prefs.theme = m_themeCombo->currentData().toString();
    if (m_fontScaleSpin) m_prefs.fontScalePercent = m_fontScaleSpin->value();
    if (m_pauseOnLockCheck) m_prefs.pauseOnLockOrSuspend = m_pauseOnLockCheck->isChecked();

    bool newOnRight = isSidebarOnRight();
    m_prefs.sidebarOnRight = newOnRight;
    if (newOnRight != m_sidebarOnRight) {
        m_sidebarOnRight = newOnRight;
        emit sidebarDockSideChanged(m_sidebarOnRight);
    }

    // 3. Apply live to Whisper, ConversationController, and persist non-secret preferences!
    if (m_whisper) {
        if (!m_prefs.whisperModelPath.isEmpty()) m_whisper->setModelPath(m_prefs.whisperModelPath);
        m_whisper->setLanguage(m_prefs.defaultLanguage);
        m_whisper->setThreads(m_prefs.whisperThreads);
        m_whisper->setTranslate(m_prefs.whisperTranslateToEnglish);
    }
    if (m_convController) {
        m_convController->setSettings(m_prefs.toConversationSettings());
    }
    OratoV2::AppSettingsStore::save(m_prefs);
    emit preferencesApplied(m_prefs);

    accept();
}

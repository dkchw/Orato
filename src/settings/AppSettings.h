#pragma once

#include <QString>
#include <QStringList>
#include <QMap>
#include <QSettings>
#include "../conversation/ConversationController.h"

namespace OratoV2 {

enum class RecordTranscriptionMode {
    WhisperLocal,
    SonioxLive,
    OpenRouterStt,
    Off
};

QString toString(RecordTranscriptionMode m);
RecordTranscriptionMode recordTranscriptionModeFromString(const QString &s);

// Versioned, non-secret application settings store (backed by QSettings).
// NEVER persists API keys, Authorization headers, or reconnect tokens!
struct AppPreferences {
    int schemaVersion = 1;

    // Audio
    QString inputDeviceId;
    QString inputDeviceName;
    QString outputDeviceId;
    QString outputDeviceName;
    float inputGain = 1.8f;
    int monitorVolumePercent = 100;

    // Transcription
    RecordTranscriptionMode recordTranscriptionMode = RecordTranscriptionMode::WhisperLocal;
    QString defaultLanguage = QStringLiteral("de");
    QString whisperModelPath;
    int whisperThreads = 0; // 0 = auto
    bool whisperTranslateToEnglish = false;
    QString sonioxEndpoint = QStringLiteral("wss://stt-rt.soniox.com/transcribe-websocket");
    QString sonioxModel = QStringLiteral("stt-rt-v6");
    QStringList sonioxLanguageHints = {QStringLiteral("de"), QStringLiteral("en"), QStringLiteral("vi")};
    QStringList sonioxVocabulary;

    // Voice & Speech
    QString sophonEndpoint = QStringLiteral("wss://api.adventists.ai/sophon/v1/realtime");
    QString sophonModel = QStringLiteral("sophon-realtime-v2");
    QString sophonVoice; // empty = server default (avoids sending undocumented literal)
    QString sophonInstructions = QStringLiteral("You are a friendly, patient language conversation partner.");
    QMap<QString, QString> ttsVoiceByLanguage; // e.g. "de" -> "juergen"

    // Cloud & Privacy (non-secret policy only!)
    QString openRouterEndpoint = QStringLiteral("https://openrouter.ai/api/v1/chat/completions");
    QString openRouterModel = QStringLiteral("deepseek/deepseek-v4.1-flash-1214");
    QString openRouterSttEndpoint = QStringLiteral("https://openrouter.ai/api/v1/audio/transcriptions");
    QString openRouterSttModel = QStringLiteral("openai/whisper-large-v3-turbo");
    int openRouterMaxOutputTokens = 600;
    bool openRouterRequireZdr = true;
    bool openRouterDenyDataCollection = true;
    bool saveKeysToKeyring = false; // preference only; keyring holds actual secrets

    // Workspace & Safety
    QString theme = QStringLiteral("dark"); // "dark" | "light"
    int fontScalePercent = 100;
    bool sidebarOnRight = false;
    int sidebarWidth = 280;
    int recordLayoutIndex = 0; // 0 = stacked, 1 = side-by-side, 2 = tabs
    bool pauseOnLockOrSuspend = true;

    ConversationSettings toConversationSettings() const;
    void applyConversationSettings(const ConversationSettings &cfg);
};

class AppSettingsStore {
public:
    static AppPreferences load(const QString &iniOverridePath = QString());
    static bool save(const AppPreferences &prefs, const QString &iniOverridePath = QString());
    static QString preferredTtsVoice(const AppPreferences &prefs, const QString &language);
};

} // namespace OratoV2

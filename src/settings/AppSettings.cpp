#include "AppSettings.h"
#include <algorithm>

namespace OratoV2 {

QString toString(RecordTranscriptionMode m) {
    switch (m) {
        case RecordTranscriptionMode::WhisperLocal: return QStringLiteral("whisper_local");
        case RecordTranscriptionMode::SonioxLive: return QStringLiteral("soniox_live");
        case RecordTranscriptionMode::OpenRouterStt: return QStringLiteral("openrouter_stt");
        case RecordTranscriptionMode::Off: return QStringLiteral("off");
    }
    return QStringLiteral("whisper_local");
}

RecordTranscriptionMode recordTranscriptionModeFromString(const QString &s) {
    if (s == "soniox_live") return RecordTranscriptionMode::SonioxLive;
    if (s == "openrouter_stt") return RecordTranscriptionMode::OpenRouterStt;
    if (s == "off") return RecordTranscriptionMode::Off;
    return RecordTranscriptionMode::WhisperLocal;
}

ConversationSettings AppPreferences::toConversationSettings() const {
    ConversationSettings cfg;
    cfg.sophonEndpoint = sophonEndpoint;
    cfg.sophonModel = sophonModel;
    cfg.sophonVoice = sophonVoice;
    cfg.sophonInstructions = sophonInstructions;
    cfg.sonioxEndpoint = sonioxEndpoint;
    cfg.sonioxModel = sonioxModel;
    cfg.sonioxLanguageHints = sonioxLanguageHints;
    cfg.sonioxVocabulary = sonioxVocabulary;
    cfg.openRouterEndpoint = openRouterEndpoint;
    cfg.openRouterModel = openRouterModel;
    cfg.openRouterRequireZdr = openRouterRequireZdr;
    cfg.openRouterDenyDataCollection = openRouterDenyDataCollection;
    cfg.openRouterMaxOutputTokens = openRouterMaxOutputTokens;
    cfg.defaultLanguage = defaultLanguage;
    cfg.pauseOnLockOrSuspend = pauseOnLockOrSuspend;
    return cfg;
}

void AppPreferences::applyConversationSettings(const ConversationSettings &cfg) {
    sophonEndpoint = cfg.sophonEndpoint;
    sophonModel = cfg.sophonModel;
    sophonVoice = cfg.sophonVoice;
    sophonInstructions = cfg.sophonInstructions;
    sonioxEndpoint = cfg.sonioxEndpoint;
    sonioxModel = cfg.sonioxModel;
    sonioxLanguageHints = cfg.sonioxLanguageHints;
    sonioxVocabulary = cfg.sonioxVocabulary;
    openRouterEndpoint = cfg.openRouterEndpoint;
    openRouterModel = cfg.openRouterModel;
    openRouterRequireZdr = cfg.openRouterRequireZdr;
    openRouterDenyDataCollection = cfg.openRouterDenyDataCollection;
    openRouterMaxOutputTokens = cfg.openRouterMaxOutputTokens;
    defaultLanguage = cfg.defaultLanguage;
    pauseOnLockOrSuspend = cfg.pauseOnLockOrSuspend;
}

static QSettings openSettings(const QString &iniOverridePath) {
    if (!iniOverridePath.isEmpty()) {
        return QSettings(iniOverridePath, QSettings::IniFormat);
    }
    return QSettings(QStringLiteral("OratoStudio"), QStringLiteral("Orato"));
}

AppPreferences AppSettingsStore::load(const QString &iniOverridePath) {
    AppPreferences p;
    QSettings s = openSettings(iniOverridePath);
    p.schemaVersion = s.value("schemaVersion", 1).toInt();

    p.inputDeviceId = s.value("audio/inputDeviceId").toString();
    p.inputDeviceName = s.value("audio/inputDeviceName").toString();
    p.outputDeviceId = s.value("audio/outputDeviceId").toString();
    p.outputDeviceName = s.value("audio/outputDeviceName").toString();
    p.inputGain = std::clamp(s.value("audio/inputGain", 1.8).toFloat(), 0.2f, 4.0f);
    p.monitorVolumePercent = std::clamp(s.value("audio/monitorVolumePercent", 100).toInt(), 0, 100);

    p.recordTranscriptionMode = recordTranscriptionModeFromString(s.value("transcription/recordMode", "whisper_local").toString());
    p.defaultLanguage = s.value("transcription/defaultLanguage", "de").toString();
    p.whisperModelPath = s.value("transcription/whisperModelPath").toString();
    p.whisperThreads = std::max(0, s.value("transcription/whisperThreads", 0).toInt());
    p.whisperTranslateToEnglish = s.value("transcription/whisperTranslate", false).toBool();
    p.sonioxEndpoint = s.value("transcription/sonioxEndpoint", p.sonioxEndpoint).toString();
    p.sonioxModel = s.value("transcription/sonioxModel", p.sonioxModel).toString();
    if (s.contains("transcription/sonioxLanguageHints")) {
        p.sonioxLanguageHints = s.value("transcription/sonioxLanguageHints").toStringList();
    }
    p.sonioxVocabulary = s.value("transcription/sonioxVocabulary").toStringList();

    p.sophonEndpoint = s.value("voice/sophonEndpoint", p.sophonEndpoint).toString();
    p.sophonModel = s.value("voice/sophonModel", p.sophonModel).toString();
    p.sophonVoice = s.value("voice/sophonVoice", QString()).toString();
    p.sophonInstructions = s.value("voice/sophonInstructions", p.sophonInstructions).toString();
    s.beginGroup("voice/ttsByLang");
    for (const auto &k : s.childKeys()) {
        p.ttsVoiceByLanguage[k] = s.value(k).toString();
    }
    s.endGroup();

    p.openRouterEndpoint = s.value("cloud/openRouterEndpoint", p.openRouterEndpoint).toString();
    p.openRouterModel = s.value("cloud/openRouterModel", p.openRouterModel).toString();
    p.openRouterSttEndpoint = s.value("transcription/openRouterSttEndpoint", p.openRouterSttEndpoint).toString();
    p.openRouterSttModel = s.value("transcription/openRouterSttModel", p.openRouterSttModel).toString();
    p.openRouterMaxOutputTokens = std::clamp(s.value("cloud/openRouterMaxOutputTokens", 600).toInt(), 64, 4096);
    p.openRouterRequireZdr = s.value("cloud/openRouterRequireZdr", true).toBool();
    p.openRouterDenyDataCollection = s.value("cloud/openRouterDenyDataCollection", true).toBool();
    p.saveKeysToKeyring = s.value("cloud/saveKeysToKeyring", false).toBool();

    p.theme = s.value("workspace/theme", "dark").toString();
    p.fontScalePercent = std::clamp(s.value("workspace/fontScalePercent", 100).toInt(), 80, 160);
    p.sidebarOnRight = s.value("workspace/sidebarOnRight", false).toBool();
    p.sidebarWidth = std::clamp(s.value("workspace/sidebarWidth", 280).toInt(), 220, 600);
    p.recordLayoutIndex = std::clamp(s.value("workspace/recordLayoutIndex", 0).toInt(), 0, 2);
    p.pauseOnLockOrSuspend = s.value("workspace/pauseOnLockOrSuspend", true).toBool();

    return p;
}

bool AppSettingsStore::save(const AppPreferences &p, const QString &iniOverridePath) {
    QSettings s = openSettings(iniOverridePath);
    s.setValue("schemaVersion", p.schemaVersion);

    s.setValue("audio/inputDeviceId", p.inputDeviceId);
    s.setValue("audio/inputDeviceName", p.inputDeviceName);
    s.setValue("audio/outputDeviceId", p.outputDeviceId);
    s.setValue("audio/outputDeviceName", p.outputDeviceName);
    s.setValue("audio/inputGain", static_cast<double>(p.inputGain));
    s.setValue("audio/monitorVolumePercent", p.monitorVolumePercent);

    s.setValue("transcription/recordMode", toString(p.recordTranscriptionMode));
    s.setValue("transcription/defaultLanguage", p.defaultLanguage);
    s.setValue("transcription/whisperModelPath", p.whisperModelPath);
    s.setValue("transcription/whisperThreads", p.whisperThreads);
    s.setValue("transcription/whisperTranslate", p.whisperTranslateToEnglish);
    s.setValue("transcription/sonioxEndpoint", p.sonioxEndpoint);
    s.setValue("transcription/sonioxModel", p.sonioxModel);
    s.setValue("transcription/sonioxLanguageHints", p.sonioxLanguageHints);
    s.setValue("transcription/sonioxVocabulary", p.sonioxVocabulary);

    s.setValue("voice/sophonEndpoint", p.sophonEndpoint);
    s.setValue("voice/sophonModel", p.sophonModel);
    s.setValue("voice/sophonVoice", p.sophonVoice);
    s.setValue("voice/sophonInstructions", p.sophonInstructions);
    s.remove("voice/ttsByLang");
    s.beginGroup("voice/ttsByLang");
    for (auto it = p.ttsVoiceByLanguage.constBegin(); it != p.ttsVoiceByLanguage.constEnd(); ++it) {
        s.setValue(it.key(), it.value());
    }
    s.endGroup();

    s.setValue("cloud/openRouterEndpoint", p.openRouterEndpoint);
    s.setValue("cloud/openRouterModel", p.openRouterModel);
    s.setValue("transcription/openRouterSttEndpoint", p.openRouterSttEndpoint);
    s.setValue("transcription/openRouterSttModel", p.openRouterSttModel);
    s.setValue("cloud/openRouterMaxOutputTokens", p.openRouterMaxOutputTokens);
    s.setValue("cloud/openRouterRequireZdr", p.openRouterRequireZdr);
    s.setValue("cloud/openRouterDenyDataCollection", p.openRouterDenyDataCollection);
    s.setValue("cloud/saveKeysToKeyring", p.saveKeysToKeyring);

    s.setValue("workspace/theme", p.theme);
    s.setValue("workspace/fontScalePercent", p.fontScalePercent);
    s.setValue("workspace/sidebarOnRight", p.sidebarOnRight);
    s.setValue("workspace/sidebarWidth", p.sidebarWidth);
    s.setValue("workspace/recordLayoutIndex", p.recordLayoutIndex);
    s.setValue("workspace/pauseOnLockOrSuspend", p.pauseOnLockOrSuspend);

    s.sync();
    return s.status() == QSettings::NoError;
}

QString AppSettingsStore::preferredTtsVoice(const AppPreferences &prefs, const QString &language) {
    QString key = language.trimmed().toLower();
    if (key == "german") key = "de";
    else if (key == "english") key = "en";
    else if (key == "french") key = "fr";
    else if (key == "spanish") key = "es";
    else if (key == "italian") key = "it";
    else if (key == "portuguese") key = "pt";
    auto it = prefs.ttsVoiceByLanguage.constFind(key);
    if (it != prefs.ttsVoiceByLanguage.constEnd() && !it.value().isEmpty()) {
        return it.value();
    }
    if (key == "de") return QStringLiteral("juergen");
    if (key == "fr") return QStringLiteral("estelle");
    if (key == "es") return QStringLiteral("lola");
    if (key == "it") return QStringLiteral("giovanni");
    if (key == "pt") return QStringLiteral("rafael");
    return QStringLiteral("alba");
}

} // namespace OratoV2

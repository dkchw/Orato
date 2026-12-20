#include "SecurityUtils.h"
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QSaveFile>
#include <QMutex>
#include <QMutexLocker>
#include <QMap>
#include <QSet>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

namespace OratoV2 {
namespace SecurityUtils {

bool isSensitiveKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    static const QStringList sensitiveTokens = {
        "authorization", "proxy-authorization", "api_key", "apikey", "api-key",
        "x-api-key", "secret", "token", "reconnect_token", "reconnect_url",
        "cookie", "set-cookie", "password", "passwd", "bearer", "signature",
        "sig", "signed_url", "signedurl", "access_key", "private_key",
        "client_secret", "credential", "auth_header", "session_token"
    };
    for (const auto &tok : sensitiveTokens) {
        if (k == tok || k.contains(tok)) {
            // Allow safe non-secret token counters like "inputTokens", "outputTokens", "cachedTokens", "max_tokens"
            if (k.contains("tokens") || k == "max_tokens" || k == "token_count" ||
                k == "prompt_tokens" || k == "completion_tokens" || k == "total_tokens" ||
                k == "cached_tokens" || k == "input_tokens" || k == "output_tokens") {
                return false;
            }
            return true;
        }
    }
    return false;
}

QString redactSecrets(const QString &input) {
    if (input.isEmpty()) return input;
    QString out = input;

    // Bearer tokens
    static const QRegularExpression bearerRe(QStringLiteral(R"((Bearer\s+)[A-Za-z0-9\-._~+/=]{6,})"),
                                             QRegularExpression::CaseInsensitiveOption);
    out.replace(bearerRe, QStringLiteral("\\1[REDACTED]"));

    // Common API key formats (sk-or-..., sk-..., snx-..., etc.)
    static const QRegularExpression keyPrefixRe(QStringLiteral(R"(\b(sk-or-v1-|sk-or-|sk-|snx-|sophon-|key_)[A-Za-z0-9\-_]{8,}\b)"),
                                                QRegularExpression::CaseInsensitiveOption);
    out.replace(keyPrefixRe, QStringLiteral("[REDACTED_KEY]"));

    // Signed URL query parameters
    static const QRegularExpression querySecretRe(
        QStringLiteral(R"(([?&](?:api_key|apikey|token|reconnect_token|sig|signature|access_token|auth|key)=)[^&\s"']+)"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(querySecretRe, QStringLiteral("\\1[REDACTED]"));

    return out;
}

QJsonArray sanitizeJsonArray(const QJsonArray &arr) {
    QJsonArray out;
    for (const auto &v : arr) {
        if (v.isObject()) {
            out.append(sanitizeJson(v.toObject()));
        } else if (v.isArray()) {
            out.append(sanitizeJsonArray(v.toArray()));
        } else if (v.isString()) {
            out.append(redactSecrets(v.toString()));
        } else {
            out.append(v);
        }
    }
    return out;
}

QJsonObject sanitizeJson(const QJsonObject &obj, const QStringList &whitelistKeys) {
    QJsonObject out;
    QSet<QString> allowed;
    for (const auto &wk : whitelistKeys) allowed.insert(wk);

    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        const QString &key = it.key();
        if (!allowed.isEmpty() && !allowed.contains(key)) {
            continue;
        }
        if (isSensitiveKey(key)) {
            out[key] = QStringLiteral("[REDACTED]");
            continue;
        }
        const QJsonValue &val = it.value();
        // Never persist raw base64 audio payloads in journals/logs
        const QString lk = key.toLower();
        if (val.isString() && (lk == "audio" || lk == "delta" || lk == "pcm" || lk == "audio_base64")
            && val.toString().size() > 256) {
            out[key] = QStringLiteral("[AUDIO_OMITTED_BYTES:%1]").arg(val.toString().size());
            continue;
        }
        if (val.isObject()) {
            out[key] = sanitizeJson(val.toObject());
        } else if (val.isArray()) {
            out[key] = sanitizeJsonArray(val.toArray());
        } else if (val.isString()) {
            out[key] = redactSecrets(val.toString());
        } else {
            out[key] = val;
        }
    }
    return out;
}

bool isSafeArchiveEntryName(const QString &entryName) {
    if (entryName.isEmpty()) return false;
    if (entryName.contains(QChar('\0'))) return false;
    if (entryName.startsWith('/') || entryName.startsWith('\\')) return false;
    if (entryName.contains('\\')) return false;
    // Windows drive prefix check
    if (entryName.size() >= 2 && entryName[1] == ':' && entryName[0].isLetter()) return false;

    const QStringList parts = entryName.split('/', Qt::SkipEmptyParts);
    if (parts.isEmpty()) return false;
    for (const auto &part : parts) {
        if (part == "." || part == "..") return false;
    }
    return true;
}

bool isSafeRelativePath(const QString &baseDir, const QString &relativePath) {
    if (!isSafeArchiveEntryName(relativePath)) return false;
    QFileInfo baseInfo(baseDir);
    QString canonicalBase = baseInfo.canonicalFilePath();
    if (canonicalBase.isEmpty()) {
        canonicalBase = QDir::cleanPath(QDir(baseDir).absolutePath());
    }
    QString candidate = QDir::cleanPath(canonicalBase + "/" + relativePath);
    if (!candidate.startsWith(canonicalBase + "/") && candidate != canonicalBase) {
        return false;
    }
    // Check existing path components for symlinks escaping baseDir
    QFileInfo candInfo(candidate);
    if (candInfo.exists() || candInfo.isSymLink()) {
        if (candInfo.isSymLink()) {
            QString target = candInfo.canonicalFilePath();
            if (target.isEmpty() || (!target.startsWith(canonicalBase + "/") && target != canonicalBase)) {
                return false;
            }
        } else {
            QString canonicalCand = candInfo.canonicalFilePath();
            if (!canonicalCand.startsWith(canonicalBase + "/") && canonicalCand != canonicalBase) {
                return false;
            }
        }
    }
    return true;
}

QString sha256Bytes(const QByteArray &data) {
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

QString sha256File(const QString &filePath) {
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash hasher(QCryptographicHash::Sha256);
    if (!hasher.addData(&f)) return {};
    return QString::fromLatin1(hasher.result().toHex());
}

bool ensurePrivateDir(const QString &dirPath) {
    QDir d;
    if (!d.exists(dirPath)) {
        if (!d.mkpath(dirPath)) return false;
    }
    ::chmod(QFile::encodeName(dirPath).constData(), 0700);
    return true;
}

bool writeFileAtomic(const QString &filePath, const QByteArray &data, bool ownerOnly, QString *errorOut) {
    QFileInfo fi(filePath);
    if (!ensurePrivateDir(fi.absolutePath())) {
        if (errorOut) *errorOut = QStringLiteral("Failed to create parent directory: %1").arg(fi.absolutePath());
        return false;
    }
    QString tmpPath = filePath + QStringLiteral(".tmp.%1").arg(getpid());
    QByteArray encTmp = QFile::encodeName(tmpPath);
    int fd = ::open(encTmp.constData(), O_WRONLY | O_CREAT | O_TRUNC, ownerOnly ? 0600 : 0644);
    if (fd < 0) {
        if (errorOut) *errorOut = QStringLiteral("open failed for %1").arg(tmpPath);
        return false;
    }
    const char *ptr = data.constData();
    ssize_t remaining = data.size();
    while (remaining > 0) {
        ssize_t n = ::write(fd, ptr, static_cast<size_t>(remaining));
        if (n < 0) {
            if (errno == EINTR) continue;
            int savedErr = errno;
            ::close(fd);
            ::unlink(encTmp.constData());
            if (errorOut) *errorOut = QStringLiteral("write failed (%1) for %2").arg(QString::fromLocal8Bit(strerror(savedErr)), filePath);
            return false;
        }
        ptr += n;
        remaining -= n;
    }
    if (::fsync(fd) != 0) {
        int savedErr = errno;
        ::close(fd);
        ::unlink(encTmp.constData());
        if (errorOut) *errorOut = QStringLiteral("fsync failed (%1) for %2").arg(QString::fromLocal8Bit(strerror(savedErr)), filePath);
        return false;
    }
    ::close(fd);
    if (ownerOnly) {
        ::chmod(encTmp.constData(), 0600);
    }
    if (::rename(encTmp.constData(), QFile::encodeName(filePath).constData()) != 0) {
        int savedErr = errno;
        ::unlink(encTmp.constData());
        if (errorOut) *errorOut = QStringLiteral("rename failed (%1) for %2").arg(QString::fromLocal8Bit(strerror(savedErr)), filePath);
        return false;
    }
    // fsync parent dir for rename durability
    int dirFd = ::open(QFile::encodeName(fi.absolutePath()).constData(), O_RDONLY);
    if (dirFd >= 0) {
        ::fsync(dirFd);
        ::close(dirFd);
    }
    return true;
}

bool appendLineDurable(const QString &filePath, const QByteArray &lineUtf8, bool ownerOnly, bool fsyncNow, QString *errorOut) {
    QFileInfo fi(filePath);
    if (!ensurePrivateDir(fi.absolutePath())) {
        if (errorOut) *errorOut = QStringLiteral("Failed to create parent directory: %1").arg(fi.absolutePath());
        return false;
    }
    QByteArray enc = QFile::encodeName(filePath);
    int fd = ::open(enc.constData(), O_WRONLY | O_CREAT | O_APPEND, ownerOnly ? 0600 : 0644);
    if (fd < 0) {
        if (errorOut) *errorOut = QStringLiteral("open failed for %1").arg(filePath);
        return false;
    }
    QByteArray buf = lineUtf8;
    if (!buf.endsWith('\n')) buf.append('\n');
    const char *ptr = buf.constData();
    ssize_t remaining = buf.size();
    while (remaining > 0) {
        ssize_t n = ::write(fd, ptr, static_cast<size_t>(remaining));
        if (n < 0) {
            if (errno == EINTR) continue;
            int savedErr = errno;
            ::close(fd);
            if (errorOut) *errorOut = QStringLiteral("append write failed (%1) for %2").arg(QString::fromLocal8Bit(strerror(savedErr)), filePath);
            return false;
        }
        ptr += n;
        remaining -= n;
    }
    if (fsyncNow) {
        if (::fsync(fd) != 0) {
            int savedErr = errno;
            ::close(fd);
            if (errorOut) *errorOut = QStringLiteral("fsync failed (%1) for %2").arg(QString::fromLocal8Bit(strerror(savedErr)), filePath);
            return false;
        }
    }
    ::close(fd);
    return true;
}

uint32_t crc32Update(uint32_t crc, const uint8_t *data, size_t len) {
    static uint32_t table[256];
    static bool initialized = false;
    if (!initialized) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int j = 0; j < 8; ++j) {
                c = (c & 1) ? (0xEDB88320U ^ (c >> 1)) : (c >> 1);
            }
            table[i] = c;
        }
        initialized = true;
    }
    crc = ~crc;
    for (size_t i = 0; i < len; ++i) {
        crc = table[(crc ^ data[i]) & 0xFFU] ^ (crc >> 8);
    }
    return ~crc;
}

uint32_t crc32Bytes(const QByteArray &data) {
    return crc32Update(0U, reinterpret_cast<const uint8_t*>(data.constData()), static_cast<size_t>(data.size()));
}

QStringList scanForSecrets(const QString &rootDir, const QStringList &extraForbiddenLiterals) {
    QStringList hits;
    static const QStringList textSuffixes = {".json", ".jsonl", ".md", ".txt", ".vtt", ".csv", ".log"};
    static const QRegularExpression secretPattern(
        QStringLiteral(R"((Bearer\s+[A-Za-z0-9\-._~+/=]{10,})|(sk-or-[A-Za-z0-9\-_]{10,})|(reconnect_token"\s*:\s*"(?!\[REDACTED\])[^"]{6,}))"),
        QRegularExpression::CaseInsensitiveOption);

    QDirIterator it(rootDir, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        QString path = it.next();
        bool isText = false;
        for (const auto &suf : textSuffixes) {
            if (path.endsWith(suf, Qt::CaseInsensitive)) {
                isText = true;
                break;
            }
        }
        if (!isText) continue;
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) continue;
        QString content = QString::fromUtf8(f.readAll());
        for (const auto &lit : extraForbiddenLiterals) {
            if (!lit.isEmpty() && content.contains(lit)) {
                hits.append(QStringLiteral("%1: contains forbidden literal").arg(path));
            }
        }
        auto m = secretPattern.match(content);
        if (m.hasMatch()) {
            hits.append(QStringLiteral("%1: matches secret pattern").arg(path));
        }
    }
    return hits;
}

} // namespace SecurityUtils

// -----------------------------------------------------------------------------
// SecretStore (Runtime env / desktop keyring — never persisted in plain files)
// -----------------------------------------------------------------------------
namespace {
QMutex g_secretMutex;
QMap<SecretStore::Provider, QString> g_runtimeKeys;
}

QString SecretStore::envVarName(Provider p) {
    switch (p) {
        case Provider::Sophon: return QStringLiteral("SOPHON_API_KEY");
        case Provider::Soniox: return QStringLiteral("SONIOX_API_KEY");
        case Provider::OpenRouter: return QStringLiteral("OPENROUTER_API_KEY");
    }
    return {};
}

QString SecretStore::keyringAccount(Provider p) {
    switch (p) {
        case Provider::Sophon: return QStringLiteral("sophon");
        case Provider::Soniox: return QStringLiteral("soniox");
        case Provider::OpenRouter: return QStringLiteral("openrouter");
    }
    return {};
}

QString SecretStore::getKey(Provider p) {
    {
        QMutexLocker lock(&g_secretMutex);
        auto it = g_runtimeKeys.constFind(p);
        if (it != g_runtimeKeys.constEnd() && !it.value().isEmpty()) {
            return it.value();
        }
    }
    QString envVal = qEnvironmentVariable(envVarName(p).toUtf8().constData());
    if (!envVal.trimmed().isEmpty()) {
        return envVal.trimmed();
    }
    if (isKeyringToolAvailable()) {
        QProcess proc;
        proc.start("secret-tool", {"lookup", "service", "orato", "account", keyringAccount(p)});
        if (proc.waitForFinished(1500) && proc.exitCode() == 0) {
            QString val = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
            if (!val.isEmpty()) return val;
        }
    }
    return {};
}

bool SecretStore::hasKey(Provider p) {
    return !getKey(p).isEmpty();
}

QString SecretStore::keySourceDescription(Provider p) {
    {
        QMutexLocker lock(&g_secretMutex);
        auto it = g_runtimeKeys.constFind(p);
        if (it != g_runtimeKeys.constEnd() && !it.value().isEmpty()) {
            return QStringLiteral("Runtime memory (session only)");
        }
    }
    if (!qEnvironmentVariable(envVarName(p).toUtf8().constData()).trimmed().isEmpty()) {
        return QStringLiteral("Environment variable (%1)").arg(envVarName(p));
    }
    if (isKeyringToolAvailable()) {
        QProcess proc;
        proc.start("secret-tool", {"lookup", "service", "orato", "account", keyringAccount(p)});
        if (proc.waitForFinished(1500) && proc.exitCode() == 0 &&
            !QString::fromUtf8(proc.readAllStandardOutput()).trimmed().isEmpty()) {
            return QStringLiteral("Desktop keyring (service=orato, account=%1)").arg(keyringAccount(p));
        }
    }
    return QStringLiteral("Not configured");
}

void SecretStore::setRuntimeOverride(Provider p, const QString &key) {
    QMutexLocker lock(&g_secretMutex);
    g_runtimeKeys[p] = key.trimmed();
}

void SecretStore::clearRuntimeOverride(Provider p) {
    QMutexLocker lock(&g_secretMutex);
    g_runtimeKeys.remove(p);
}

void SecretStore::clearAllRuntimeOverrides() {
    QMutexLocker lock(&g_secretMutex);
    g_runtimeKeys.clear();
}

bool SecretStore::isKeyringToolAvailable() {
    return !QStandardPaths::findExecutable("secret-tool").isEmpty();
}

bool SecretStore::storeInKeyring(Provider p, const QString &key, QString *errorOut) {
    if (!isKeyringToolAvailable()) {
        if (errorOut) *errorOut = QStringLiteral("secret-tool is not available on this system. Use environment variable %1 or runtime override.").arg(envVarName(p));
        return false;
    }
    QProcess proc;
    proc.start("secret-tool", {"store",
                               "--label", QStringLiteral("Orato %1 API Key").arg(keyringAccount(p)),
                               "service", "orato",
                               "account", keyringAccount(p)});
    if (!proc.waitForStarted(1500)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to launch secret-tool.");
        return false;
    }
    proc.write(key.trimmed().toUtf8());
    proc.closeWriteChannel();
    if (!proc.waitForFinished(3000) || proc.exitCode() != 0) {
        if (errorOut) *errorOut = QStringLiteral("secret-tool returned error.");
        return false;
    }
    return true;
}

bool SecretStore::removeFromKeyring(Provider p) {
    if (!isKeyringToolAvailable()) return false;
    QProcess proc;
    proc.start("secret-tool", {"clear", "service", "orato", "account", keyringAccount(p)});
    return proc.waitForFinished(2000) && proc.exitCode() == 0;
}

} // namespace OratoV2

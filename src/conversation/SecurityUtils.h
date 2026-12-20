#pragma once

#include <QString>
#include <QStringList>
#include <QByteArray>
#include <QJsonObject>
#include <QJsonArray>

namespace OratoV2 {
namespace SecurityUtils {

// Returns true if key name represents a credential / secret / signed URL / cookie
bool isSensitiveKey(const QString &key);

// Redacts bearer tokens, API keys, signed query params, and secrets from free text
QString redactSecrets(const QString &input);

// Recursively sanitizes JSON: strips sensitive keys, replaces base64 audio payloads,
// redacts secret values, and optionally enforces an explicit key whitelist.
QJsonObject sanitizeJson(const QJsonObject &obj, const QStringList &whitelistKeys = {});
QJsonArray sanitizeJsonArray(const QJsonArray &arr);

// Safe relative path check: rejects absolute paths, '..', backslashes, null bytes,
// drive prefixes, and symlinks escaping baseDir.
bool isSafeRelativePath(const QString &baseDir, const QString &relativePath);
bool isSafeArchiveEntryName(const QString &entryName);

// SHA-256 checksums (lowercase hex)
QString sha256Bytes(const QByteArray &data);
QString sha256File(const QString &filePath);

// Owner-only private directory (0700) and atomic fsync'd file writes (0600)
bool ensurePrivateDir(const QString &dirPath);
bool writeFileAtomic(const QString &filePath, const QByteArray &data, bool ownerOnly = true, QString *errorOut = nullptr);
bool appendLineDurable(const QString &filePath, const QByteArray &lineUtf8, bool ownerOnly = true, bool fsyncNow = false, QString *errorOut = nullptr);

// CRC-32 (IEEE 802.3) for ZIP64 archives
uint32_t crc32Update(uint32_t crc, const uint8_t *data, size_t len);
uint32_t crc32Bytes(const QByteArray &data);

// Scan a directory tree for planted/leaked secret patterns (used in export & tests)
QStringList scanForSecrets(const QString &rootDir, const QStringList &extraForbiddenLiterals = {});

} // namespace SecurityUtils

// Runtime-only API credential resolver (env vars + desktop keyring via secret-tool)
// Never persists secrets to disk files, manifests, logs, or Nix store.
class SecretStore {
public:
    enum class Provider { Sophon, Soniox, OpenRouter };

    static QString envVarName(Provider p);
    static QString keyringAccount(Provider p);
    static QString getKey(Provider p);
    static bool hasKey(Provider p);
    static QString keySourceDescription(Provider p);

    // Optional runtime-only session override (in-memory only, never serialized)
    static void setRuntimeOverride(Provider p, const QString &key);
    static void clearRuntimeOverride(Provider p);
    static void clearAllRuntimeOverrides();

    // Optional keyring storage using libsecret's `secret-tool` if available on system
    static bool isKeyringToolAvailable();
    static bool storeInKeyring(Provider p, const QString &key, QString *errorOut = nullptr);
    static bool removeFromKeyring(Provider p);
};

} // namespace OratoV2

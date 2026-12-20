#include "ResourceMonitor.h"
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QStorageInfo>
#include <QDateTime>
#include <unistd.h>
#include <thread>

namespace OratoV2 {

ResourceMonitor::ResourceMonitor(QObject *parent)
    : QObject(parent) {
    connect(&m_timer, &QTimer::timeout, this, [this]() {
        sampleNow();
    });
}

ResourceMonitor::~ResourceMonitor() {
    stop();
}

void ResourceMonitor::setArchiveDirectory(const QString &dirPath) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_archiveDir = dirPath;
}

void ResourceMonitor::addNetworkBytes(qint64 uploadDelta, qint64 downloadDelta) {
    if (uploadDelta > 0) m_netUpload.fetch_add(uploadDelta);
    if (downloadDelta > 0) m_netDownload.fetch_add(downloadDelta);
}

void ResourceMonitor::start(int intervalMs) {
    m_timer.start(std::max(250, intervalMs));
    sampleNow();
}

void ResourceMonitor::stop() {
    m_timer.stop();
}

void ResourceMonitor::setSimulatedLoadForTest(bool active, double cpuPct, qint64 rssBytes, qint64 freeDiskBytes) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_simActive = active;
    m_simCpu = cpuPct;
    m_simRss = rssBytes;
    m_simFreeDisk = freeDiskBytes;
}

double ResourceMonitor::readProcessCpuPercent() {
    QFile f(QStringLiteral("/proc/self/stat"));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return 0.0;
    QByteArray line = f.readAll();
    int closeParen = line.lastIndexOf(')');
    if (closeParen < 0) return 0.0;
    QList<QByteArray> fields = line.mid(closeParen + 2).split(' ');
    if (fields.size() < 15) return 0.0;
    quint64 utime = fields[11].toULongLong();
    quint64 stime = fields[12].toULongLong();
    quint64 totalTicks = utime + stime;
    qint64 nowMs = QDateTime::currentMSecsSinceEpoch();

    if (m_prevWallMs <= 0) {
        m_prevProcTicks = totalTicks;
        m_prevWallMs = nowMs;
        return 0.0;
    }
    qint64 deltaMs = nowMs - m_prevWallMs;
    if (deltaMs <= 0) return 0.0;
    quint64 deltaTicks = totalTicks >= m_prevProcTicks ? (totalTicks - m_prevProcTicks) : 0;
    m_prevProcTicks = totalTicks;
    m_prevWallMs = nowMs;

    long clkTck = ::sysconf(_SC_CLK_TCK);
    if (clkTck <= 0) clkTck = 100;
    double cpuSec = static_cast<double>(deltaTicks) / static_cast<double>(clkTck);
    double wallSec = static_cast<double>(deltaMs) / 1000.0;
    int cores = std::max(1u, std::thread::hardware_concurrency());
    return std::min(100.0, (cpuSec / wallSec) * 100.0 / cores);
}

qint64 ResourceMonitor::readProcessRssBytes() {
    QFile f(QStringLiteral("/proc/self/status"));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return 0;
    while (!f.atEnd()) {
        QByteArray line = f.readLine();
        if (line.startsWith("VmRSS:")) {
            QList<QByteArray> parts = line.mid(6).trimmed().split(' ');
            if (!parts.isEmpty()) {
                return parts[0].toLongLong() * 1024LL;
            }
        }
    }
    return 0;
}

qint64 ResourceMonitor::computeDirSize(const QString &dirPath) const {
    if (dirPath.isEmpty() || !QDir(dirPath).exists()) return 0;
    qint64 total = 0;
    QDirIterator it(dirPath, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        total += it.fileInfo().size();
    }
    return total;
}

ResourceSnapshot ResourceMonitor::sampleNow() {
    ResourceSnapshot s;
    QString dirCopy;
    bool sim = false;
    double simCpu = 0;
    qint64 simRss = 0;
    qint64 simFreeDisk = -1;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        dirCopy = m_archiveDir;
        sim = m_simActive;
        simCpu = m_simCpu;
        simRss = m_simRss;
        simFreeDisk = m_simFreeDisk;
    }

    s.cpuPercent = sim ? simCpu : readProcessCpuPercent();
    s.rssBytes = sim && simRss > 0 ? simRss : readProcessRssBytes();
    s.networkUploadBytes = m_netUpload.load();
    s.networkDownloadBytes = m_netDownload.load();
    s.droppedBlocks = m_droppedBlocks.load();
    s.waveformQueueDepth = m_queueDepth.load();
    s.diskFloorBytes = m_diskFloorBytes;
    s.writeRateBytesPerSec = m_writeRateBytesPerSec;

    if (!dirCopy.isEmpty()) {
        s.archiveSizeBytes = computeDirSize(dirCopy);
        QStorageInfo info(dirCopy);
        if (info.isValid() && info.isReady()) {
            s.freeDiskBytes = info.bytesAvailable();
        }
    }
    if (sim && simFreeDisk >= 0) {
        s.freeDiskBytes = simFreeDisk;
    }

    if (s.freeDiskBytes > 0 && s.writeRateBytesPerSec > 0) {
        qint64 usable = std::max<qint64>(0, s.freeDiskBytes - s.diskFloorBytes);
        s.projectedRemainingSec = usable / s.writeRateBytesPerSec;
    }

    // Load shedding policy: shed waveform redraws first under high CPU/RAM/queue pressure
    s.throttleRedraws = (s.cpuPercent >= 75.0) || (s.rssBytes >= 1024LL * 1024 * 1024) || (s.waveformQueueDepth > 80);
    s.diskCritical = (s.freeDiskBytes > 0 && s.freeDiskBytes <= s.diskFloorBytes * 2);

    if (s.freeDiskBytes > 0 && s.freeDiskBytes <= s.diskFloorBytes) {
        s.constrainedResource = QStringLiteral("disk");
    } else if (s.diskCritical) {
        s.constrainedResource = QStringLiteral("disk_low");
    } else if (s.cpuPercent >= 75.0) {
        s.constrainedResource = QStringLiteral("cpu");
    } else if (s.rssBytes >= 1024LL * 1024 * 1024) {
        s.constrainedResource = QStringLiteral("ram");
    } else if (s.droppedBlocks > 0) {
        s.constrainedResource = QStringLiteral("queue");
    } else {
        s.constrainedResource = QStringLiteral("ok");
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_latest = s;
    }
    if (s.throttleRedraws != m_prevThrottled) {
        m_prevThrottled = s.throttleRedraws;
        emit redrawThrottleChanged(s.throttleRedraws);
    }
    if (s.diskCritical) {
        emit diskFloorApproaching(s.freeDiskBytes, s.projectedRemainingSec);
    }
    emit snapshotUpdated(s);
    return s;
}

ResourceSnapshot ResourceMonitor::latest() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_latest;
}

} // namespace OratoV2

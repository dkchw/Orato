#pragma once

#include <QObject>
#include <QString>
#include <QTimer>
#include <atomic>
#include <mutex>

namespace OratoV2 {

struct ResourceSnapshot {
    double cpuPercent = 0.0;
    qint64 rssBytes = 0;
    qint64 networkUploadBytes = 0;
    qint64 networkDownloadBytes = 0;
    qint64 droppedBlocks = 0;
    qint64 archiveSizeBytes = 0;
    qint64 freeDiskBytes = 0;
    qint64 diskFloorBytes = 512LL * 1024 * 1024;
    qint64 writeRateBytesPerSec = 0;
    qint64 projectedRemainingSec = -1; // -1 = unknown
    int waveformQueueDepth = 0;
    bool throttleRedraws = false;      // true under high CPU/RAM load
    bool diskCritical = false;
    QString constrainedResource;       // "ok", "cpu", "ram", "disk", "network"
};

// Background-friendly process/disk/network resource monitor.
// Under load, sets throttleRedraws so UI sheds waveform redraws before risking audio!
class ResourceMonitor : public QObject {
    Q_OBJECT

public:
    explicit ResourceMonitor(QObject *parent = nullptr);
    ~ResourceMonitor() override;

    void setArchiveDirectory(const QString &dirPath);
    void setDiskFloorBytes(qint64 floorBytes) { m_diskFloorBytes = floorBytes; }
    void setEstimatedWriteRate(qint64 bytesPerSec) { m_writeRateBytesPerSec = bytesPerSec; }

    void addNetworkBytes(qint64 uploadDelta, qint64 downloadDelta);
    void setDroppedBlocks(qint64 dropped) { m_droppedBlocks.store(dropped); }
    void setQueueDepth(int depth) { m_queueDepth.store(depth); }

    void start(int intervalMs = 2000);
    void stop();

    ResourceSnapshot sampleNow();
    ResourceSnapshot latest() const;

    // Test hooks for mocked load conditions
    void setSimulatedLoadForTest(bool active, double cpuPct = 0.0, qint64 rssBytes = 0, qint64 freeDiskBytes = -1);

signals:
    void snapshotUpdated(const ResourceSnapshot &snap);
    void redrawThrottleChanged(bool throttled);
    void diskFloorApproaching(qint64 freeBytes, qint64 projectedRemainingSec);

private:
    double readProcessCpuPercent();
    qint64 readProcessRssBytes();
    qint64 computeDirSize(const QString &dirPath) const;

    QTimer m_timer;
    QString m_archiveDir;
    qint64 m_diskFloorBytes = 512LL * 1024 * 1024; // 512 MB default floor
    qint64 m_writeRateBytesPerSec = 224000;        // ~48k+16k+24k*2 mono s16le continuous estimate

    std::atomic<qint64> m_netUpload{0};
    std::atomic<qint64> m_netDownload{0};
    std::atomic<qint64> m_droppedBlocks{0};
    std::atomic<int> m_queueDepth{0};

    quint64 m_prevProcTicks = 0;
    qint64 m_prevWallMs = 0;
    bool m_prevThrottled = false;

    bool m_simActive = false;
    double m_simCpu = 0.0;
    qint64 m_simRss = 0;
    qint64 m_simFreeDisk = -1;

    mutable std::mutex m_mutex;
    ResourceSnapshot m_latest;
};

} // namespace OratoV2

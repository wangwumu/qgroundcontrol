#include "LinkRxStats.h"

#include <QtCore/QStringList>

namespace {

/// 与 `LinkRxStats::Outcome` **同序**的中文短词（顺序 = 输出顺序）。
const char* const kOutcomeLabels[] = {
    "解密成功", "防重放拒绝", "解密失败", "畸形帧", "未授权设备", "无密钥", "未知报文",
};
static_assert(sizeof(kOutcomeLabels) / sizeof(kOutcomeLabels[0]) == LinkRxStats::kOutcomeCount,
              "Outcome 枚举与文案表长度不一致：新增结果时两处一起加");

int outcomeIndex(LinkRxStats::Outcome outcome)
{
    return static_cast<int>(outcome);
}

}  // namespace

void LinkRxStats::noteDatagram(const QString& linkName, qint64 bytes)
{
    const QMutexLocker locker(&_mutex);
    if (!_everReceived) {
        _everReceived = true;
        _windowStartedAt = QDateTime::currentDateTime();
    }
    // 链路名为空时用占位名：要能看出「有字节但不知道哪条链路」，而不是悄悄并入别的链路。
    _datagramsByLink[linkName.isEmpty() ? QStringLiteral("?") : linkName] += 1;
    _datagramBytes += bytes;
}

void LinkRxStats::noteEncryptedFrame()
{
    const QMutexLocker locker(&_mutex);
    _encryptedFrames += 1;
}

void LinkRxStats::noteOutcome(Outcome outcome)
{
    const QMutexLocker locker(&_mutex);
    _outcomes[outcomeIndex(outcome)] += 1;
}

void LinkRxStats::noteParseError()
{
    const QMutexLocker locker(&_mutex);
    _parseErrors += 1;
}

void LinkRxStats::noteUplinkFrame()
{
    const QMutexLocker locker(&_mutex);
    _uplinkFrames += 1;
}

void LinkRxStats::noteDownlinkHeartbeat(const QDateTime& now)
{
    const QMutexLocker locker(&_mutex);
    if (!_everReceived) {
        _everReceived = true;
        _windowStartedAt = now;
    }
    _lastDownlinkHeartbeatAt = now;
}

QString LinkRxStats::summary(const QDateTime& now)
{
    const QMutexLocker locker(&_mutex);
    if (!_everReceived) {
        return QString();
    }

    if (!_windowStartedAt.isValid()) {
        _windowStartedAt = now;
    }
    const double windowSeconds = _windowStartedAt.msecsTo(now) / 1000.0;
    _windowStartedAt = now;

    // 各链路的数据报条数（按名字排序，保证同一状态两行摘要逐字可比）。
    qint64 datagramCount = 0;
    QStringList links;
    links.reserve(_datagramsByLink.size());
    for (auto it = _datagramsByLink.cbegin(); it != _datagramsByLink.cend(); ++it) {
        datagramCount += it.value();
        links << QStringLiteral("%1 %2").arg(it.key()).arg(it.value());
    }
    links.sort();

    QStringList outcomes;
    outcomes.reserve(kOutcomeCount);
    for (int i = 0; i < kOutcomeCount; ++i) {
        outcomes << QStringLiteral("%1 %2").arg(QString::fromUtf8(kOutcomeLabels[i])).arg(_outcomes[i]);
    }

    const QString heartbeatAge =
        _lastDownlinkHeartbeatAt.isValid()
            ? QStringLiteral("%1 秒").arg(QString::number(_lastDownlinkHeartbeatAt.msecsTo(now) / 1000.0, 'f', 1))
            : QStringLiteral("—");

    QString line = QStringLiteral(
                       "收帧统计：近 %1 秒 数据报 %2 条（%3 字节；%4）/ 加密帧 %5；%6；标准帧解析失败 %7；上行帧 "
                       "%8；下行心跳 距今 %9")
                       .arg(QString::number(windowSeconds, 'f', 1))
                       .arg(datagramCount)
                       .arg(_datagramBytes)
                       .arg(links.isEmpty() ? QStringLiteral("无") : links.join(QStringLiteral("、")))
                       .arg(_encryptedFrames)
                       .arg(outcomes.join(QStringLiteral("、")))
                       .arg(_parseErrors)
                       .arg(_uplinkFrames)
                       .arg(heartbeatAge);

    _datagramsByLink.clear();
    _datagramBytes = 0;
    _encryptedFrames = 0;
    for (qint64& v : _outcomes) {
        v = 0;
    }
    _parseErrors = 0;
    _uplinkFrames = 0;

    return line;
}

void LinkRxStats::reset()
{
    const QMutexLocker locker(&_mutex);
    _everReceived = false;
    _windowStartedAt = QDateTime();
    _datagramsByLink.clear();
    _datagramBytes = 0;
    _encryptedFrames = 0;
    for (qint64& v : _outcomes) {
        v = 0;
    }
    _parseErrors = 0;
    _uplinkFrames = 0;
    _lastDownlinkHeartbeatAt = QDateTime();
}

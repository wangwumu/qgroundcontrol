#pragma once

#include <QtCore/QDateTime>
#include <QtCore/QHash>
#include <QtCore/QMutex>
#include <QtCore/QString>

/// 加密链路收帧统计（2026-11-24 现场排障用）。
///
/// 在此之前，飞行事件日志只在**状态变化**时留痕：「下行静默 17–18 秒」只能从
/// 「心跳中断 N 秒后恢复」间接看出，而那条线分不清三种情形——
///   ① 线上的字节根本没进来（丢在网络/对端）；
///   ② 进来了但被防重放/密钥/设备闸拦下；
///   ③ 解出来了但标准解析器没收（畸形帧）。
/// 本类按层收窄地记这三层，供每 10 秒一行的摘要使用：
///   数据报（按链路名分开）→ 加密帧 / 解密成功 → 解析失败 + 下行心跳年龄。
/// 其中「下行心跳年龄」与状态栏红绿灯同源（红绿灯读 `CryptoController::uplinkTier()`，
/// 判据就是这条心跳的年龄），所以日志与灯能直接对照。
///
/// 线程：`note*` 可能来自链路线程，`summary` 来自 GUI 线程 —— 内部有锁。
class LinkRxStats
{
public:
    /// 加密帧的处理结果。**枚举顺序即摘要里的输出顺序**，文案表见 .cc 的
    /// `kOutcomeLabels`（`static_assert` 钉住两者长度一致）；新增分支时两处一起加。
    enum class Outcome
    {
        DecryptOk,       ///< 解密 + 认证通过
        ReplayRejected,  ///< 防重放水位拦下（含加密心跳无新鲜 GPS UTC 的情况）
        DecryptFailed,   ///< 解密/认证/密钥绑定失败
        MalformedFrame,  ///< 载荷块 < counter(8)+deviceID(4)+tag(16)
        Unauthorized,    ///< 名册/密钥都不认这台设备
        NoKey,           ///< 授权闸放行但本地没有该设备的密钥（密钥拉取未完成/已释放）
        UnknownMessage,  ///< 帧头 msgid 无 crc_extra 表项
    };
    static constexpr int kOutcomeCount = 7;

    void noteDatagram(const QString& linkName, qint64 bytes);
    void noteEncryptedFrame();
    void noteOutcome(Outcome outcome);
    void noteParseError();
    void noteUplinkFrame();
    /// 记录一条**解密成功的下行加密心跳**：「心跳年龄」以此为准。
    void noteDownlinkHeartbeat(const QDateTime& now = QDateTime::currentDateTime());

    /// 生成一行摘要并清零窗口计数；心跳年龄按 `now` 重算（不受清零影响）。
    ///
    /// 本进程从未收到过任何数据报时返回空串（不写盘）：QGC 只是一直开着、
    /// 没连任何链路时不该每 10 秒往事件日志里写一行全零。
    /// 一旦收过数据报，**全零窗口也会写**——断流窗口里那行「数据报 0」正是要看的。
    QString summary(const QDateTime& now = QDateTime::currentDateTime());

    /// 清空全部状态（含「收过数据报」标记与心跳基准）。仅供测试使用。
    void reset();

private:
    mutable QMutex _mutex;

    bool _everReceived = false;
    QDateTime _windowStartedAt;
    QHash<QString, qint64> _datagramsByLink;
    qint64 _datagramBytes = 0;
    qint64 _encryptedFrames = 0;
    qint64 _outcomes[kOutcomeCount] = {};
    qint64 _parseErrors = 0;
    qint64 _uplinkFrames = 0;
    QDateTime _lastDownlinkHeartbeatAt;
};

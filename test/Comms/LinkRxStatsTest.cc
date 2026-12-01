#include "LinkRxStatsTest.h"

#include <QtCore/QDateTime>

#include "LinkRxStats.h"

using Outcome = LinkRxStats::Outcome;

// ---------------------------------------------------------------------------
// 窗口生命周期
// ---------------------------------------------------------------------------

// 本进程没收到过任何数据报时不得写行：否则 QGC 空开着也会每 10 秒往事件日志里写全零。
void LinkRxStatsTest::_silentBeforeFirstDatagram_test()
{
    LinkRxStats stats;
    QVERIFY(stats.summary().isEmpty());
}

// 一旦收过数据报，**全零窗口也要写**——断流时那行「数据报 0」正是要看的证据。
void LinkRxStatsTest::_zeroWindowStillWrittenAfterActivity_test()
{
    LinkRxStats stats;
    const QDateTime t0 = QDateTime::currentDateTime();
    stats.noteDatagram(QStringLiteral("link_mavp2p"), 100);
    (void) stats.summary(t0);

    const QString idle = stats.summary(t0.addSecs(10));
    QVERIFY2(!idle.isEmpty(), "断流窗口必须仍然落一行");
    QVERIFY2(idle.contains(QStringLiteral("数据报 0 条")), qPrintable(idle));
}

void LinkRxStatsTest::_windowResetsAfterSummary_test()
{
    LinkRxStats stats;
    const QDateTime t0 = QDateTime::currentDateTime();
    stats.noteDatagram(QStringLiteral("L"), 10);
    stats.noteEncryptedFrame();
    stats.noteOutcome(Outcome::DecryptOk);

    const QString first = stats.summary(t0);
    QVERIFY2(first.contains(QStringLiteral("加密帧 1")), qPrintable(first));

    // 同一窗口再取一次：计数已清零，但「收到过数据报」的状态保留 ⇒ 仍有一行。
    const QString second = stats.summary(t0.addSecs(10));
    QVERIFY2(second.contains(QStringLiteral("加密帧 0")), qPrintable(second));
    QVERIFY2(second.contains(QStringLiteral("近 10.0 秒")), qPrintable(second));
}

// ---------------------------------------------------------------------------
// 计数正确性
// ---------------------------------------------------------------------------

void LinkRxStatsTest::_datagramsCountedPerLink_test()
{
    LinkRxStats stats;
    const QDateTime t0 = QDateTime::currentDateTime();
    stats.noteDatagram(QStringLiteral("link_b"), 40);
    stats.noteDatagram(QStringLiteral("link_a"), 60);
    stats.noteDatagram(QStringLiteral("link_a"), 60);

    const QString line = stats.summary(t0);
    QVERIFY2(line.contains(QStringLiteral("数据报 3 条")), qPrintable(line));
    QVERIFY2(line.contains(QStringLiteral("160 字节")), qPrintable(line));
    // 按链路名分开计数，且排序稳定：link_a 在前。
    const int a = line.indexOf(QStringLiteral("link_a 2"));
    const int b = line.indexOf(QStringLiteral("link_b 1"));
    QVERIFY2(a >= 0 && b >= 0 && a < b, qPrintable(line));
}

void LinkRxStatsTest::_outcomesCountedWithChineseLabels_test()
{
    LinkRxStats stats;
    const QDateTime t0 = QDateTime::currentDateTime();
    stats.noteDatagram(QStringLiteral("L"), 1);
    stats.noteOutcome(Outcome::DecryptOk);
    stats.noteOutcome(Outcome::DecryptOk);
    stats.noteOutcome(Outcome::ReplayRejected);
    stats.noteOutcome(Outcome::DecryptFailed);
    stats.noteOutcome(Outcome::MalformedFrame);
    stats.noteOutcome(Outcome::Unauthorized);
    stats.noteOutcome(Outcome::NoKey);
    stats.noteOutcome(Outcome::UnknownMessage);

    const QString line = stats.summary(t0);
    QVERIFY2(line.contains(QStringLiteral("解密成功 2")), qPrintable(line));
    QVERIFY2(line.contains(QStringLiteral("防重放拒绝 1")), qPrintable(line));
    QVERIFY2(line.contains(QStringLiteral("解密失败 1")), qPrintable(line));
    QVERIFY2(line.contains(QStringLiteral("畸形帧 1")), qPrintable(line));
    QVERIFY2(line.contains(QStringLiteral("未授权设备 1")), qPrintable(line));
    QVERIFY2(line.contains(QStringLiteral("无密钥 1")), qPrintable(line));
    QVERIFY2(line.contains(QStringLiteral("未知报文 1")), qPrintable(line));
}

void LinkRxStatsTest::_parseErrorsAndUplinkCounted_test()
{
    LinkRxStats stats;
    const QDateTime t0 = QDateTime::currentDateTime();
    stats.noteDatagram(QStringLiteral("L"), 1);
    stats.noteParseError();
    stats.noteParseError();
    stats.noteUplinkFrame();

    const QString line = stats.summary(t0);
    QVERIFY2(line.contains(QStringLiteral("标准帧解析失败 2")), qPrintable(line));
    QVERIFY2(line.contains(QStringLiteral("上行帧 1")), qPrintable(line));
}

// ---------------------------------------------------------------------------
// 心跳年龄（与状态栏红绿灯同源）
// ---------------------------------------------------------------------------

void LinkRxStatsTest::_heartbeatAgeReported_test()
{
    LinkRxStats stats;
    const QDateTime t0 = QDateTime::currentDateTime();
    stats.noteDatagram(QStringLiteral("L"), 1);

    // 还没收到过心跳：用「—」而不是 0，0 会被读成「刚刚收到」。
    const QString beforeHeartbeat = stats.summary(t0);
    QVERIFY2(beforeHeartbeat.contains(QStringLiteral("下行心跳 距今 —")), qPrintable(beforeHeartbeat));

    stats.noteDownlinkHeartbeat(t0);
    const QString line = stats.summary(t0.addMSecs(2500));
    QVERIFY2(line.contains(QStringLiteral("下行心跳 距今 2.5 秒")), qPrintable(line));
}

void LinkRxStatsTest::_resetClearsHeartbeatAge_test()
{
    LinkRxStats stats;
    const QDateTime t0 = QDateTime::currentDateTime();
    stats.noteDownlinkHeartbeat(t0);
    stats.reset();
    QVERIFY2(stats.summary(t0.addSecs(5)).isEmpty(), "reset 后回到「从未收到」静默态");
}

// ---------------------------------------------------------------------------
// 文案纪律
// ---------------------------------------------------------------------------

// 界面/日志不得出现裸枚举名（仓内规则：用户可见文案一律中文短词）。
void LinkRxStatsTest::_noRawEnumInSummary_test()
{
    LinkRxStats stats;
    const QDateTime t0 = QDateTime::currentDateTime();
    stats.noteDatagram(QStringLiteral("L"), 1);
    for (int i = 0; i < LinkRxStats::kOutcomeCount; ++i) {
        stats.noteOutcome(static_cast<Outcome>(i));
    }

    const QString line = stats.summary(t0);
    for (const char* raw : {"DecryptOk", "ReplayRejected", "DecryptFailed", "MalformedFrame", "Unauthorized", "NoKey",
                            "UnknownMessage"}) {
        QVERIFY2(!line.contains(QString::fromLatin1(raw)), qPrintable(line));
    }
}

UT_REGISTER_TEST(LinkRxStatsTest, TestLabel::Unit)

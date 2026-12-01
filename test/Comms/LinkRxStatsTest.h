#pragma once

#include "UnitTest.h"

class LinkRxStatsTest : public UnitTest
{
    Q_OBJECT

private slots:
    // 窗口生命周期
    void _silentBeforeFirstDatagram_test();
    void _zeroWindowStillWrittenAfterActivity_test();
    void _windowResetsAfterSummary_test();

    // 计数正确性
    void _datagramsCountedPerLink_test();
    void _outcomesCountedWithChineseLabels_test();
    void _parseErrorsAndUplinkCounted_test();

    // 心跳年龄（与状态栏红绿灯同源）
    void _heartbeatAgeReported_test();
    void _resetClearsHeartbeatAge_test();

    // 文案纪律：摘要里不得出现裸枚举名
    void _noRawEnumInSummary_test();
};

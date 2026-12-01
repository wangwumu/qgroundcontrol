#pragma once

/// 设备状态（mavlink_devices v1，61129.0/mavlink_devices/03）的地面站侧缓存与查询调度。
///
/// 数据来源两条下行消息（加密链路，NORMAL/GCS 实例）：
///   · 80010 DEVICE_NOTIFY（v1 只有 SUMMARY）：29 类 × 3-bit 位图 + manifest 版本；
///   · 80012 DEVICE_QUERY_RESP：按 (query_id, device_code) 分页返回的实例记录。
///
/// 本类负责：
///   · 解析 SUMMARY、检测 manifest 变化（清缓存）与 notify_seq 跳变；
///   · 按需/按变化发起 80011 查询（加密上行咽喉，走 Vehicle::sendMessageOnLinkThreadSafe）；
///   · 拼页、3 s 超时、页间一致性校验、失败退避重试；
///   · 把位图翻译成界面可用的行（名称/分组/类别查 `device_catalog.json`，文案单点，
///     QML 不写裸枚举 —— 01 §6.5）。
///
/// 纯解析/拼装部分做成 static/无 Vehicle 依赖，单测直接构造 mavlink_message_t 喂进来。

#include <QtCore/QByteArray>
#include <QtCore/QHash>
#include <QtCore/QList>
#include <QtCore/QLoggingCategory>
#include <QtCore/QObject>
#include <QtCore/QTimer>
#include <QtCore/QVariantList>
#include <QtQmlIntegration/QtQmlIntegration>

#include "MAVLinkLib.h"

class Vehicle;

Q_DECLARE_LOGGING_CATEGORY(DeviceStatusManagerLog)

class DeviceStatusManager : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("")

public:
    /// 一条 SUMMARY（80010 type=0）解析结果。
    struct Summary {
        QByteArray devStatus;       ///< 11 B 位图（29 类 × 3 bit，bit 3k 起）
        quint32 manifestVersion = 0;
        quint32 timestampMs    = 0; ///< PX4 启动后毫秒
        quint16 seq            = 0;
        quint8  flags          = 0;
    };

    /// 一页 80012 的响应头（15 B）。
    struct ResponseHeader {
        quint8  count           = 0;
        quint8  deviceCode      = 0;
        quint8  result          = 0;
        quint8  classStatus     = 0;
        quint8  recordFormatVer = 0;
        quint8  recordSize      = 0;
        quint32 timestampMs     = 0;
        quint16 queryId         = 0;
        quint8  pageIndex       = 0;
        quint8  pageCount       = 0;
        quint8  pageRecords     = 0;
    };

    /// 一条实例记录（只取公共头；类别专属字段 v1 不解码，界面看状态与时间）。
    struct Record {
        quint8  instance = 0;
        quint8  status   = 0;
        quint8  flags    = 0;
        quint32 tsMs     = 0;
    };

    explicit DeviceStatusManager(Vehicle* vehicle, QObject* parent = nullptr);
    ~DeviceStatusManager() override;

    Q_PROPERTY(bool summaryReceived   READ summaryReceived   NOTIFY summaryChanged)
    Q_PROPERTY(bool manifestConfigured READ manifestConfigured NOTIFY summaryChanged)
    Q_PROPERTY(uint manifestVersion   READ manifestVersion   NOTIFY summaryChanged)
    Q_PROPERTY(int  summaryAgeSec     READ summaryAgeSec     NOTIFY summaryChanged)
    Q_PROPERTY(bool summaryStale      READ summaryStale      NOTIFY summaryChanged)
    Q_PROPERTY(QVariantList devices   READ devices           NOTIFY devicesChanged)

    bool summaryReceived()    const { return _haveSummary; }
    bool manifestConfigured() const { return _haveSummary && (_manifestVersion != 0); }
    uint manifestVersion()    const { return _manifestVersion; }
    int  summaryAgeSec()      const { return _summaryAgeSec; }
    bool summaryStale()       const { return _haveSummary && (_summaryAgeSec > kSummaryStaleSec); }

    /// 界面行：只含已安装类别（`000` 隐藏，01 §6.5），按 catalog 的 bit 升序。
    /// 每行 map：code/key/name/group/category/statusCode/statusText/statusLevel/
    ///           recordCount/queryState/records(list of map)
    /// `key` 是 catalog 里的英文键（`gyro`/`battery`…）；图标按 `<编号>-<key>.svg`
    /// 拼路径（`/res/device_icons/`），故界面需要它，**不**在 catalog 里另设 icon 字段。
    QVariantList devices() const;

    /// 重新查询全部已安装类别（界面「刷新」按钮；PX4 侧限速 ≤10 次/s，队列按 100 ms 节流）。
    Q_INVOKABLE void refreshAll();
    /// 查询单个类别（`instance=0xFF` 全部实例）。
    Q_INVOKABLE void queryDeviceClass(int code);

    /// 消息入口（Vehicle::_handleMessage 分发）。
    void handleNotify(const mavlink_message_t& message);
    void handleQueryResponse(const mavlink_message_t& message);

    // ---- 纯解析（单测入口）----

    /// 解析 80010 SUMMARY；非 SUMMARY（type!=0）或不足 23 B 返回 false。
    static bool parseSummary(const uint8_t* payload, int payloadLen, Summary* out);
    /// 解析 80012 响应头；不足 15 B 返回 false。
    static bool parseResponseHeader(const uint8_t* payload, int payloadLen, ResponseHeader* out);
    /// 记录公共头（A/B 型前 7 字节同构：instance/status/flags/timestamp_ms）。
    static Record parseRecordCommon(const uint8_t* record);
    /// 类别目录：记录长度与格式版本（02 §2）。未知类别返回 false。
    static bool classLayout(int code, int* recordSize, int* formatVer);

    /// 3-bit 状态码 → 界面文案/等级（文案单点，QML 不写裸码）。
    /// statusText 需要 H/C 类别（同一个 100 在 H/C 下含义不同，01 §2.1），故查目录。
    QString statusText(int code, int status) const;
    static QString statusLevel(int code, int status);
    /// 保留码（001/010/011）按 100 处理（01 §2.5）。
    static int normalizeStatus(int status);
    /// 3-bit 位图取值（bit 从 0 起；保留码按 100 归一）。位图不足 11 B 时返回 0。
    static int classStatusFromBitmap(const QByteArray& devStatus, int bit);

    /// 失败退避（03 §6.2：1 s → 2 s → 5 s，之后保持 5 s）。`failedAttempts` 是
    /// **刚失败的那次尝试**的序号（首次尝试为 0），返回下一次重试前的等待毫秒数。
    static int retryBackoffMs(int failedAttempts);

    /// 单测用：缩短分页超时（默认 3000 ms，03 §5.4）。
    void setPageTimeoutMs(int ms) { _pageTimeoutMs = ms; }

    /// 单测用：登记一条在途查询。无载具时 `_sendQuery` 不会真正发送，也就不会产生
    /// `ActiveQuery`；验证「迟到响应须被丢弃」需要先造出在途状态。
    void trackActiveQueryForTest(int code, quint16 queryId, int attempts = 0);

signals:
    void summaryChanged();
    void devicesChanged();
    /// 一个类别的查询**终结**（成功拼页完成，或重试耗尽后放弃）。分页未凑齐时不发，
    /// 界面据此判断「多页组合完成后再弹框」。自动兜底查询（关键类）也会发。
    /// 成功时 `_records` 已写入，界面可直接从 `devices()` 取该类别的最新行。
    void classQueryFinished(int code, bool ok);

private slots:
    void _uiTick();
    void _queryTick();

private:
    struct CatalogEntry {
        int     code         = 0;
        QString key;         ///< catalog 英文键，图标文件名用它（`001-gyro.svg`）
        QString name;
        QString group;
        QString category;    ///< H / C
        int     bit          = -1;
        int     maxInstances = 1;
    };

    struct Burst {
        qint64 createdMs   = 0;
        quint8 count       = 0;
        quint8 recordSize  = 0;
        quint8 formatVer   = 0;
        quint8 classStatus = 0;
        quint8 pageCount   = 0;
        QHash<quint8, QByteArray> pages;
    };

    struct ActiveQuery {
        int    code       = 0;
        int    attempts   = 0;
        qint64 sentAtMs   = 0;
    };

    void _handleSummary(const QByteArray& payload);
    void _finishBurst(quint16 queryId, quint8 code);
    void _dropBurst(quint32 key, const QString& reason, bool retry);
    /// `delayMs > 0` 表示失败重试：该类别在此时刻之前不会被 `_queryTick` 取走
    /// （退避，03 §6.2）；已排队不影响其他类别先发。
    void _enqueueQuery(int code, int delayMs = 0);
    void _sendQuery(int code, int attempts);
    void _sweepBursts();
    void _clearRecords();
    void _scheduleKeyClassQueries();

    const CatalogEntry* _catalogEntry(int code) const;

    static quint32 burstKey(quint16 queryId, quint8 code) { return (static_cast<quint32>(queryId) << 8) | code; }

    static constexpr int kSummaryStaleSec = 5;   ///< SUMMARY 1 Hz；>5 s 视为过期
    static constexpr int kQueryIntervalMs = 100; ///< PX4 查询限速 ≤10 次/s
    static constexpr int kMaxRetries      = 2;   ///< 丢页/内部错误后的重试次数（新 query_id）

    Vehicle* _vehicle = nullptr;

    QList<CatalogEntry> _catalog;            ///< 按 bit 升序

    // SUMMARY
    bool        _haveSummary       = false;
    QByteArray  _devStatus;                  ///< 11 B 位图
    quint32     _manifestVersion   = 0;
    quint16     _lastSeq           = 0;
    qint64      _lastSummaryMs     = 0;
    int         _summaryAgeSec     = 0;

    // 记录缓存（按类别）
    QHash<int, QList<Record>> _records;
    QHash<int, QString>       _queryError;   ///< 最近一次查询失败原因（界面提示）

    // 查询调度
    QList<int>            _queryQueue;       ///< 待发类别
    QHash<int, qint64>    _retryNotBefore;  ///< 类别 → 可再次下发的最早时刻（失败退避）
    QHash<int, int>       _retryAttempts;   ///< 重试计数（按类别；入队时带出）
    QHash<quint16, ActiveQuery> _activeQueries;
    QHash<quint32, Burst> _bursts;
    quint16               _nextQueryId = 1;
    int                   _pageTimeoutMs = 3000;

    QTimer _uiTimer;       ///< 1 s：SUMMARY 年龄 + 关键类兜底
    QTimer _queryTimer;    ///< 100 ms：发查询 + 扫超时
};

#pragma once

#include <functional>
#include <memory>

#include <QtCore/QElapsedTimer>
#include <QtCore/QFile>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QSharedPointer>
#include <QtCore/QTime>
#include <QtCore/QTimer>
#include <QtCore/QVariantList>
#include <QtPositioning/QGeoCoordinate>
#include <QtQmlIntegration/QtQmlIntegration>

#include <array>
#include <atomic>

#include "Crypto/DeviceID.h"   // MAVLinkCrypto::DeviceID：加密链路的载具身份键
#include "QGCMAVLink.h"
#include "VehicleFactGroup.h"
#include "VehicleSigningController.h"  // Q_PROPERTY needs the full QObject type for moc/QML metatype registration
#include "VehicleTypes.h"

class Actuators;
class HealthAndArmingCheckReport;
class MAVLinkStreamConfig;
class QGCMapCircle;
class QJsonDocument;
class QmlObjectListModel;
class SysStatusSensorInfo;
class VehicleLinkManager;
class AutoPilotPlugin;
class BatteryFactGroupListModel;
class EscStatusFactGroupListModel;
class GimbalController;
class RadioStatusFactGroup;
class TerrainFactGroup;
class VehicleClockFactGroup;
class VehicleDistanceSensorFactGroup;
class VehicleEFIFactGroup;
class VehicleEstimatorStatusFactGroup;
class VehicleGeneratorFactGroup;
class VehicleGPS2FactGroup;
class VehicleGPSFactGroup;
class VehicleGPSAggregateFactGroup;
class VehicleHygrometerFactGroup;
class VehicleLocalPositionFactGroup;
class VehicleLocalPositionSetpointFactGroup;
class VehicleRPMFactGroup;
class VehicleSetpointFactGroup;
class VehicleTemperatureFactGroup;
class VehicleVibrationFactGroup;
class VehicleWindFactGroup;
class Autotune;
class ComponentInformationManager;
class MAVLinkEventManager;
class FirmwarePlugin;
class DeviceStatusManager;
class FTPManager;
class GeoFenceManager;
class ImageProtocolManager;
class StatusTextHandler;
class InitialConnectStateMachine;
class LinkInterface;
class MAVLinkLogManager;
class MavCommandQueue;
class MessageIntervalManager;
class MissionItem;
class MissionManager;
class ParameterManager;
class RequestMessageCoordinator;
class QGCCameraManager;
class RallyPointManager;
class RemoteIDManager;
class RequestMessageTest;
class RetryableRequestMessageStateTest;
class SendMavCommandWithHandlerTest;
class SendMavCommandWithSignallingTest;
class StandardModes;
class TerrainAtCoordinateQuery;
class TerrainQueryCoordinator;
class TerrainProtocolHandler;
class TrajectoryPoints;
class VehicleObjectAvoidance;
class VehicleSupports;

class Vehicle : public VehicleFactGroup, public VehicleTypes
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("")
    Q_MOC_INCLUDE("Actuators.h")
    Q_MOC_INCLUDE("AutoPilotPlugin.h")
    Q_MOC_INCLUDE("Autotune.h")
    Q_MOC_INCLUDE("DeviceStatusManager.h")
    Q_MOC_INCLUDE("GimbalController.h")
    Q_MOC_INCLUDE("LinkInterface.h")
    Q_MOC_INCLUDE("MAVLinkLogManager.h")
    Q_MOC_INCLUDE("MissionManager.h")
    Q_MOC_INCLUDE("ParameterManager.h")
    Q_MOC_INCLUDE("QGCMapCircle.h")
    Q_MOC_INCLUDE("QmlObjectListModel.h")
    Q_MOC_INCLUDE("RemoteIDManager.h")
    Q_MOC_INCLUDE("TrajectoryPoints.h")
    Q_MOC_INCLUDE("VehicleLinkManager.h")
    Q_MOC_INCLUDE("VehicleObjectAvoidance.h")
    Q_MOC_INCLUDE("VehicleSupports.h")

    friend class InitialConnectStateMachine;
    friend class VehicleLinkManager;
    friend class FactGroupListModel;                // Allow call _addFactGroup
#ifdef QGC_UNITTEST_BUILD
    friend class SendMavCommandWithSignallingTest;  // Unit test
    friend class SendMavCommandWithHandlerTest;     // Unit test
    friend class RequestMessageTest;                // Unit test
    friend class RetryableRequestMessageStateTest;  // Unit test
#endif
    friend class GimbalController;                  // Allow GimbalController to call _addFactGroup

public:
    /// deviceID：本载具在加密链路上的设备标识，由心跳携带（未加密路径为 kInvalidDeviceID）。
    /// 它同时是**帧归属判据** —— 本场地 17 架同 sysid=150，vehicleId 不足以区分谁是谁。
    Vehicle(LinkInterface*          link,
            int                     vehicleId,
            int                     defaultComponentId,
            MAV_AUTOPILOT           firmwareType,
            MAV_TYPE                vehicleType,
            MAVLinkCrypto::DeviceID deviceID = MAVLinkCrypto::kInvalidDeviceID,
            QObject*                parent = nullptr);

    // Pass these into the offline constructor to create an offline vehicle which tracks the offline vehicle settings.
    // Keep these as valid enum values to avoid UBSan failures on enum loads/comparisons.
    // Use ENUM_END sentinels — no real component should report these values.
    static const MAV_AUTOPILOT    MAV_AUTOPILOT_TRACK = MAV_AUTOPILOT_ENUM_END;
    static const MAV_TYPE         MAV_TYPE_TRACK = MAV_TYPE_ENUM_END;

    // The following is used to create a disconnected Vehicle for use while offline editing.
    Vehicle(MAV_AUTOPILOT           firmwareType,
            MAV_TYPE                vehicleType,
            QObject*                parent = nullptr);

    ~Vehicle();

    enum CheckList {
        CheckListNotSetup = 0,
        CheckListPassed,
        CheckListFailed,
    };
    Q_ENUM(CheckList)

    Q_PROPERTY(int                  id                          READ id                                                             CONSTANT)
    Q_PROPERTY(AutoPilotPlugin*     autopilotPlugin             MEMBER _autopilotPlugin                                             CONSTANT)
    Q_PROPERTY(QGeoCoordinate       coordinate                  READ coordinate                                                     NOTIFY coordinateChanged)
    Q_PROPERTY(QGeoCoordinate       homePosition                READ homePosition                                                   NOTIFY homePositionChanged)
    Q_PROPERTY(QGeoCoordinate       armedPosition               READ armedPosition                                                  NOTIFY armedPositionChanged)
    Q_PROPERTY(bool                 armed                       READ armed                      WRITE setArmedShowError             NOTIFY armedChanged)
    Q_PROPERTY(bool                 autoDisarm                  READ autoDisarm                                                     NOTIFY autoDisarmChanged)
    Q_PROPERTY(bool                 flightModeSetAvailable      READ flightModeSetAvailable                                         CONSTANT)
    Q_PROPERTY(QStringList          flightModes                 READ flightModes                                                    NOTIFY flightModesChanged)
    Q_PROPERTY(QString              flightMode                  READ flightMode                 WRITE setFlightMode                 NOTIFY flightModeChanged)
    Q_PROPERTY(TrajectoryPoints*    trajectoryPoints            MEMBER _trajectoryPoints                                            CONSTANT)
    Q_PROPERTY(QmlObjectListModel*  cameraTriggerPoints         READ cameraTriggerPoints                                            CONSTANT)
    Q_PROPERTY(float                latitude                    READ latitude                                                       NOTIFY coordinateChanged)
    Q_PROPERTY(float                longitude                   READ longitude                                                      NOTIFY coordinateChanged)
    Q_PROPERTY(bool                 px4Firmware                 READ px4Firmware                                                    NOTIFY firmwareTypeChanged)
    Q_PROPERTY(bool                 apmFirmware                 READ apmFirmware                                                    NOTIFY firmwareTypeChanged)
    Q_PROPERTY(bool                 soloFirmware                READ soloFirmware               WRITE setSoloFirmware               NOTIFY soloFirmwareChanged)
    Q_PROPERTY(bool                 genericFirmware             READ genericFirmware                                                CONSTANT)
    Q_PROPERTY(uint                 messagesReceived            READ messagesReceived                                               NOTIFY messagesReceivedChanged)
    Q_PROPERTY(uint                 messagesSent                READ messagesSent                                                   NOTIFY messagesSentChanged)
    Q_PROPERTY(uint                 messagesLost                READ messagesLost                                                   NOTIFY messagesLostChanged)
    Q_PROPERTY(bool                 airship                     READ airship                                                        NOTIFY vehicleTypeChanged)
    Q_PROPERTY(bool                 fixedWing                   READ fixedWing                                                      NOTIFY vehicleTypeChanged)
    Q_PROPERTY(bool                 multiRotor                  READ multiRotor                                                     NOTIFY vehicleTypeChanged)
    Q_PROPERTY(bool                 vtol                        READ vtol                                                           NOTIFY vehicleTypeChanged)
    /// 当前 VTOL 状态（`MAV_VTOL_STATE_*`），由 `EXTENDED_SYS_STATE.vtol_state` 驱动。
    ///
    /// ‼️ 与上面那几个 `NOTIFY vehicleTypeChanged` 的属性**根本不同**：那些读的是机体
    ///    `MAV_TYPE`，对一个 VTOL 机体是**恒定**的（`QGCMAVLink::vehicleClass()` 把
    ///    `MAV_TYPE_VTOL_*` 全归 `VehicleClassVTOL`，与 `VehicleClassMultiRotor` 不相交）
    ///    ⇒ `multiRotor()` 对 VTOL 机体**恒为 false**，无论它当前在旋翼档还是固定翼档。
    ///    本属性随转换过程变化，是唯一能回答「转换完成了没」的字段。
    Q_PROPERTY(int                  vtolState                   READ vtolState                                                      NOTIFY vtolStateChanged)
    Q_PROPERTY(bool                 rover                       READ rover                                                          NOTIFY vehicleTypeChanged)
    Q_PROPERTY(bool                 sub                         READ sub                                                            NOTIFY vehicleTypeChanged)
    Q_PROPERTY(VehicleSupports*     supports                    READ supports                                                       CONSTANT)
    Q_PROPERTY(QString              prearmError                 READ prearmError                WRITE setPrearmError                NOTIFY prearmErrorChanged)
    Q_PROPERTY(int                  motorCount                  READ motorCount                                                     CONSTANT)
    Q_PROPERTY(bool                 coaxialMotors               READ coaxialMotors                                                  CONSTANT)
    Q_PROPERTY(bool                 xConfigMotors               READ xConfigMotors                                                  CONSTANT)
    Q_PROPERTY(bool                 isOfflineEditingVehicle     READ isOfflineEditingVehicle                                        CONSTANT)
    Q_PROPERTY(int                  sensorsPresentBits          READ sensorsPresentBits                                             NOTIFY sensorsPresentBitsChanged)
    Q_PROPERTY(int                  sensorsEnabledBits          READ sensorsEnabledBits                                             NOTIFY sensorsEnabledBitsChanged)
    Q_PROPERTY(int                  sensorsHealthBits           READ sensorsHealthBits                                              NOTIFY sensorsHealthBitsChanged)
    Q_PROPERTY(int                  sensorsUnhealthyBits        READ sensorsUnhealthyBits                                           NOTIFY sensorsUnhealthyBitsChanged) ///< Combination of enabled and health
    Q_PROPERTY(QString              missionFlightMode           READ missionFlightMode                                              CONSTANT)
    Q_PROPERTY(QString              pauseFlightMode             READ pauseFlightMode                                                CONSTANT)
    Q_PROPERTY(QString              rtlFlightMode               READ rtlFlightMode                                                  CONSTANT)
    Q_PROPERTY(QString              smartRTLFlightMode          READ smartRTLFlightMode                                             CONSTANT)
    Q_PROPERTY(QString              landFlightMode              READ landFlightMode                                                 CONSTANT)
    Q_PROPERTY(QString              takeControlFlightMode       READ takeControlFlightMode                                          CONSTANT)
    Q_PROPERTY(QString              followFlightMode            READ followFlightMode                                               CONSTANT)
    Q_PROPERTY(QString              motorDetectionFlightMode    READ motorDetectionFlightMode                                       CONSTANT)
    Q_PROPERTY(QString              stabilizedFlightMode        READ stabilizedFlightMode                                           CONSTANT)
    Q_PROPERTY(QString              firmwareTypeString          READ firmwareTypeString                                             NOTIFY firmwareTypeChanged)
    Q_PROPERTY(QString              vehicleTypeString           READ vehicleTypeString                                              NOTIFY vehicleTypeChanged)
    Q_PROPERTY(QString              vehicleImageOpaque          READ vehicleImageOpaque                                             CONSTANT)
    Q_PROPERTY(QString              vehicleImageOutline         READ vehicleImageOutline                                            CONSTANT)
    Q_PROPERTY(QVariantList         toolIndicators              READ toolIndicators                                                 NOTIFY toolIndicatorsChanged)
    Q_PROPERTY(bool              initialPlanRequestComplete     READ initialPlanRequestComplete                                     NOTIFY initialPlanRequestCompleteChanged)
    Q_PROPERTY(QString              hobbsMeter                  READ hobbsMeter                                                     NOTIFY hobbsMeterChanged)
    Q_PROPERTY(bool                 inFwdFlight                 READ inFwdFlight                                                    NOTIFY inFwdFlightChanged)
    Q_PROPERTY(bool                 vtolInFwdFlight             READ vtolInFwdFlight            WRITE setVtolInFwdFlight            NOTIFY vtolInFwdFlightChanged)
    Q_PROPERTY(quint64              mavlinkSentCount            READ mavlinkSentCount                                               NOTIFY mavlinkStatusChanged)
    Q_PROPERTY(quint64              mavlinkReceivedCount        READ mavlinkReceivedCount                                           NOTIFY mavlinkStatusChanged)
    Q_PROPERTY(quint64              mavlinkLossCount            READ mavlinkLossCount                                               NOTIFY mavlinkStatusChanged)
    Q_PROPERTY(float                mavlinkLossPercent          READ mavlinkLossPercent                                             NOTIFY mavlinkStatusChanged)
    Q_PROPERTY(GimbalController*    gimbalController            READ gimbalController                                               CONSTANT)
    Q_PROPERTY(bool                 hasGripper                  READ hasGripper                                                     NOTIFY hasGripperChanged)
    Q_PROPERTY(bool                 isROIEnabled                READ isROIEnabled                                                   NOTIFY isROIEnabledChanged)
    Q_PROPERTY(CheckList            checkListState              READ checkListState             WRITE setCheckListState             NOTIFY checkListStateChanged)
    Q_PROPERTY(bool                 readyToFlyAvailable         READ readyToFlyAvailable                                            NOTIFY readyToFlyAvailableChanged)  ///< true: readyToFly signalling is available on this vehicle
    Q_PROPERTY(bool                 readyToFly                  READ readyToFly                                                     NOTIFY readyToFlyChanged)
    Q_PROPERTY(QObject*             sysStatusSensorInfo         READ sysStatusSensorInfo                                            CONSTANT)
    Q_PROPERTY(bool                 allSensorsHealthy           READ allSensorsHealthy                                              NOTIFY allSensorsHealthyChanged)    //< true: all sensors in SYS_STATUS reported as healthy
    Q_PROPERTY(bool                 requiresGpsFix              READ requiresGpsFix                                                 NOTIFY requiresGpsFixChanged)
    Q_PROPERTY(double               loadProgress                READ loadProgress                                                   NOTIFY loadProgressChanged)
    Q_PROPERTY(bool                 initialConnectComplete      READ isInitialConnectComplete                                       NOTIFY initialConnectComplete)

    // The following properties relate to Orbit status
    Q_PROPERTY(bool             orbitActive     READ orbitActive        NOTIFY orbitActiveChanged)
    Q_PROPERTY(QGCMapCircle*    orbitMapCircle  READ orbitMapCircle     CONSTANT)

    // Vehicle state used for guided control
    Q_PROPERTY(bool     flying                  READ flying                                         NOTIFY flyingChanged)       ///< Vehicle is flying
    Q_PROPERTY(bool     landing                 READ landing                                        NOTIFY landingChanged)      ///< Vehicle is in landing pattern (DO_LAND_START)
    Q_PROPERTY(bool     guidedMode              READ guidedMode                 WRITE setGuidedMode NOTIFY guidedModeChanged)   ///< Vehicle is in Guided mode and can respond to guided commands
    Q_PROPERTY(QString  gotoFlightMode          READ gotoFlightMode                                 CONSTANT)                   ///< Flight mode vehicle is in while performing goto
    Q_PROPERTY(bool     haveMRSpeedLimits       READ haveMRSpeedLimits                              NOTIFY haveMRSpeedLimChanged)
    Q_PROPERTY(bool     haveFWSpeedLimits       READ haveFWSpeedLimits                              NOTIFY haveFWSpeedLimChanged)

    Q_PROPERTY(ParameterManager*        parameterManager    READ parameterManager   CONSTANT)
    /// 机上任务进度（2026-11-07）。QML 侧「继续完成航线任务」要读 `currentIndex` 记
    /// `mission_seq`（设计稿《应急情况处理》§5.1）。此前 `missionManager()` 只是普通 C++
    /// getter、QML 够不到——**不要**改成本属性之外的第二条通路（如 Vehicle 上另开一个
    /// `int missionCurrentIndex`），那会造出两个会漂移的判据点。
    Q_PROPERTY(MissionManager*          missionManager      READ missionManager     CONSTANT)
    Q_PROPERTY(VehicleLinkManager*      vehicleLinkManager  READ vehicleLinkManager CONSTANT)
    Q_PROPERTY(VehicleObjectAvoidance*  objectAvoidance     READ objectAvoidance    CONSTANT)
    Q_PROPERTY(Autotune*                autotune            READ autotune           CONSTANT)
    Q_PROPERTY(RemoteIDManager*         remoteIDManager     READ remoteIDManager    CONSTANT)
    /// 设备状态（80010/80012，mavlink_devices v1）：位图、分页记录与查询入口。
    Q_PROPERTY(DeviceStatusManager*     deviceStatus        READ deviceStatus       CONSTANT)

    // FactGroup object model properties

    Q_PROPERTY(FactGroup*           vehicle         READ vehicleFactGroup           CONSTANT)
    Q_PROPERTY(FactGroup*           gps             READ gpsFactGroup               CONSTANT)
    Q_PROPERTY(FactGroup*           gps2            READ gps2FactGroup              CONSTANT)
    Q_PROPERTY(FactGroup*           gpsAggregate    READ gpsAggregateFactGroup      CONSTANT)
    Q_PROPERTY(FactGroup*           wind            READ windFactGroup              CONSTANT)
    Q_PROPERTY(FactGroup*           vibration       READ vibrationFactGroup         CONSTANT)
    Q_PROPERTY(FactGroup*           temperature     READ temperatureFactGroup       CONSTANT)
    Q_PROPERTY(FactGroup*           clock           READ clockFactGroup             CONSTANT)
    Q_PROPERTY(FactGroup*           setpoint        READ setpointFactGroup          CONSTANT)
    Q_PROPERTY(FactGroup*           estimatorStatus READ estimatorStatusFactGroup   CONSTANT)
    Q_PROPERTY(FactGroup*           terrain         READ terrainFactGroup           CONSTANT)
    Q_PROPERTY(FactGroup*           distanceSensors READ distanceSensorFactGroup    CONSTANT)
    Q_PROPERTY(FactGroup*           localPosition   READ localPositionFactGroup     CONSTANT)
    Q_PROPERTY(FactGroup*           localPositionSetpoint READ localPositionSetpointFactGroup CONSTANT)
    Q_PROPERTY(FactGroup*           hygrometer      READ hygrometerFactGroup        CONSTANT)
    Q_PROPERTY(FactGroup*           generator       READ generatorFactGroup         CONSTANT)
    Q_PROPERTY(FactGroup*           efi             READ efiFactGroup               CONSTANT)
    Q_PROPERTY(FactGroup*           radioStatus     READ radioStatusFactGroup       CONSTANT)
    Q_PROPERTY(Actuators*           actuators       READ actuators                  CONSTANT)

    // Dynamic FactGroupListModel properties
    Q_PROPERTY(QmlObjectListModel*  batteries       READ batteries                  CONSTANT)
    Q_PROPERTY(QmlObjectListModel*  escs            READ escs                       CONSTANT)

    Q_PROPERTY(int      firmwareMajorVersion        READ firmwareMajorVersion       NOTIFY firmwareVersionChanged)
    Q_PROPERTY(int      firmwareMinorVersion        READ firmwareMinorVersion       NOTIFY firmwareVersionChanged)
    Q_PROPERTY(int      firmwarePatchVersion        READ firmwarePatchVersion       NOTIFY firmwareVersionChanged)
    Q_PROPERTY(int      firmwareVersionType         READ firmwareVersionType        NOTIFY firmwareVersionChanged)
    Q_PROPERTY(QString  firmwareVersionTypeString   READ firmwareVersionTypeString  NOTIFY firmwareVersionChanged)
    Q_PROPERTY(int      firmwareCustomMajorVersion  READ firmwareCustomMajorVersion NOTIFY firmwareCustomVersionChanged)
    Q_PROPERTY(int      firmwareCustomMinorVersion  READ firmwareCustomMinorVersion NOTIFY firmwareCustomVersionChanged)
    Q_PROPERTY(int      firmwareCustomPatchVersion  READ firmwareCustomPatchVersion NOTIFY firmwareCustomVersionChanged)
    Q_PROPERTY(QString  gitHash                     READ gitHash                    NOTIFY gitHashChanged)
    Q_PROPERTY(quint64  vehicleUID                  READ vehicleUID                 NOTIFY vehicleUIDChanged)
    Q_PROPERTY(QString  vehicleUIDStr               READ vehicleUIDStr              NOTIFY vehicleUIDChanged)

    Q_PROPERTY(VehicleSigningController* signingController READ signingController CONSTANT)

    /// Resets link status counters
    Q_INVOKABLE void resetCounters  ();

    Q_INVOKABLE void virtualTabletJoystickValue(double roll, double pitch, double yaw, double thrust);

    /// Command vehicle to return to launch
    Q_INVOKABLE void guidedModeRTL(bool smartRTL);

    /// Command vehicle to land at current location
    Q_INVOKABLE void guidedModeLand();

    /// Command vehicle to takeoff from current location
    Q_INVOKABLE void guidedModeTakeoff(double altitudeRelative);

    /// @return The minimum takeoff altitude (relative) for guided takeoff.
    Q_INVOKABLE double minimumTakeoffAltitudeMeters();

    /// @return Maximum horizontal speed multirotor.
    Q_INVOKABLE double maximumHorizontalSpeedMultirotorMetersSecond();

    /// @return Maximum equivalent airspeed.
    Q_INVOKABLE double maximumEquivalentAirspeed();

    /// @return Minimum equivalent airspeed.
    Q_INVOKABLE double minimumEquivalentAirspeed();

    /// Command vehicle to move to specified location (altitude is ignored)
    /// @return true: goto command accepted, false: goto failed
    Q_INVOKABLE bool guidedModeGotoLocation(const QGeoCoordinate& gotoCoord, double forwardFlightLoiterRadius = 0.0f);

    /// Command vehicle to change altitude
    ///     @param altitudeChange If > 0, go up by amount specified, if < 0, go down by amount specified
    ///     @param pauseVehicle true: pause vehicle prior to altitude change
    Q_INVOKABLE void guidedModeChangeAltitude(double altitudeChange, bool pauseVehicle);

    /// Command vehicle to change yaw
    ///     @param coordinate to rotate towards
    Q_INVOKABLE void guidedModeChangeHeading(const QGeoCoordinate &headingCoord);

    /// Command vehicle to change groundspeed
    ///     @param groundspeed Target horizontal groundspeed
    Q_INVOKABLE void guidedModeChangeGroundSpeedMetersSecond(double groundspeed);
    /// Command vehicle to change equivalent airspeed
    ///     @param airspeed Target equivalent airspeed
    Q_INVOKABLE void guidedModeChangeEquivalentAirspeedMetersSecond(double airspeed);

    /// Command vehicle to orbit given center point
    ///     @param centerCoord Orbit around this point
    ///     @param radius Distance from vehicle to centerCoord
    ///     @param amslAltitude Desired vehicle altitude
    Q_INVOKABLE void guidedModeOrbit(const QGeoCoordinate& centerCoord, double radius, double amslAltitude);

    /// Command vehicle to keep given point as ROI
    ///     @param centerCoord ROI coordinates
    Q_INVOKABLE void guidedModeROI(const QGeoCoordinate& centerCoord);
    Q_INVOKABLE void stopGuidedModeROI();

    /// Command vehicle to pause at current location. If vehicle supports guide mode, vehicle will be left
    /// in guided mode after pause.
    Q_INVOKABLE void pauseVehicle();

    /// Command vehicle to kill all motors no matter what state
    Q_INVOKABLE void emergencyStop();

    /// Command vehicle to abort landing
    Q_INVOKABLE void abortLanding(double climbOutAltitude);

    /// Command vichecle to deploy landing gear
    Q_INVOKABLE void landingGearDeploy();

    /// Command vichecle to retract landing gear
    Q_INVOKABLE void landingGearRetract();

    Q_INVOKABLE void startTakeoff();

    Q_INVOKABLE void startMission();

    /// Alter the current mission item on the vehicle
    Q_INVOKABLE void setCurrentMissionSequence(int seq);

    /// Reboot vehicle
    Q_INVOKABLE void rebootVehicle();

    Q_INVOKABLE void sendPlan(QString planFile);
    Q_INVOKABLE void setEstimatorOrigin(const QGeoCoordinate& centerCoord);

    /// Fallback for setEstimatorOrigin which sends the deprecated SET_GPS_GLOBAL_ORIGIN message.
    void setEstimatorOrigin_SET_GPS_GLOBAL_ORIGIN(const QGeoCoordinate& centerCoord);

    /// Used to check if running current version is equal or higher than the one being compared.
    //  returns 1 if current > compare, 0 if current == compare, -1 if current < compare
    Q_INVOKABLE int versionCompare(const QString& compare) const;
    Q_INVOKABLE int versionCompare(int major, int minor, int patch) const;

    /// Test motor
    ///     @param motor Motor number, 1-based
    ///     @param percent 0-no power, 100-full power
    ///     @param timeoutSec Disabled motor after this amount of time
    Q_INVOKABLE void motorTest(int motor, int percent, int timeoutSecs, bool showError);

    enum PIDTuningTelemetryMode {
        ModeDisabled,
        ModeRateAndAttitude,
        ModeVelocityAndPosition,
        ModeAltitudeAndAirspeed,
    };
    Q_ENUM(PIDTuningTelemetryMode)

    Q_INVOKABLE void setPIDTuningTelemetryMode(PIDTuningTelemetryMode mode);

    Q_INVOKABLE void forceArm           ();

    /// Sends PARAM_MAP_RC message to vehicle
    Q_INVOKABLE void sendParamMapRC(const QString& paramName, double scale, double centerValue, int tuningID, double minValue, double maxValue);

    /// Clears all PARAM_MAP_RC settings from vehicle
    Q_INVOKABLE void clearAllParamMapRC(void);

    /// Removes the vehicle from the system
    Q_INVOKABLE void closeVehicle();

    /// Trigger camera using MAV_CMD_DO_DIGICAM_CONTROL command
    Q_INVOKABLE void triggerSimpleCamera(void);

    /// Set home from flight map coordinate
    Q_INVOKABLE void doSetHome(const QGeoCoordinate& coord);

    Q_INVOKABLE QVariant expandedToolbarIndicatorSource(const QString& indicatorName);

    bool    isInitialConnectComplete() const;
    QString gotoFlightMode          () const;

    VehicleSupports* supports() { return _vehicleSupports; }
    bool    hasGripper              () const;
    bool haveMRSpeedLimits() const { return _multirotor_speed_limits_available; }
    bool haveFWSpeedLimits() const { return _fixed_wing_airspeed_limits_available; }

    // Property accessors

    QGeoCoordinate coordinate() { return _coordinate; }
    QGeoCoordinate armedPosition    () { return _armedPosition; }

    qreal getInitialGCSPressure() const { return _initialGCSPressure; }
    qreal getInitialGCSTemperature() const { return _initialGCSTemperature; }
    void setInitialGCSPressure(qreal pressure) { _initialGCSPressure = pressure; }
    void setInitialGCSTemperature(qreal temperature) { _initialGCSTemperature = temperature; }

    void updateFlightDistance(double distance);

    void sendJoystickDataThreadSafe (float roll, float pitch, float yaw, float thrust, quint16 buttons, quint16 buttons2, float pitchExtension, float rollExtension, float aux1, float aux2, float aux3, float aux4, float aux5, float aux6);
    /// Sends RC_CHANNELS_OVERRIDE for joystick aux axes mapped to RC channels 5–10 only.
    static constexpr int kAuxRcOverrideChannelCount = 6; ///< Number of RC channels overridden (channels 5–10)
    void sendJoystickAuxRcOverrideThreadSafe(const std::array<uint16_t, kAuxRcOverrideChannelCount> &channelValues, const std::array<bool, kAuxRcOverrideChannelCount> &channelEnabled, bool useRcOverride);

    // Property accesors
    int id() const{ return _systemID; }
    int compId() const{ return _compID; }
    /// 该载具的 MAVLink deviceID（加密链路设备标识）；0 = 未走加密链路（kInvalidDeviceID）。
    /// OpsView 起飞门控用它把后端任务上的无人机（`task.device_id`）对应到本地载具 ——
    /// 「**这架**飞机的明文心跳是否已送到 QGC」的判据；同时也是帧归属判据（见 _processMavlinkMessage）。
    /// ⚠️ 现由构造期随心跳存入的 `_deviceID` **直接返回**，不再反查
    /// `CryptoController::deviceIDForSystemID()` —— 反查以 sysid 为键，而本场地 17 架同
    /// sysid=150，多架并存时反查只能返回「最后一架学到的那一个」，谁也不是。
    Q_INVOKABLE uint deviceID() const;
    MAV_AUTOPILOT firmwareType() const { return _firmwareType; }
    MAV_TYPE vehicleType() const { return _vehicleType; }
    QGCMAVLink::VehicleClass_t vehicleClass(void) const { return QGCMAVLink::vehicleClass(_vehicleType); }
    Q_INVOKABLE QString vehicleClassInternalName() const;

    /// Sends a message to the specified link
    /// @return true: message sent, false: Link no longer connected
    bool sendMessageOnLinkThreadSafe(LinkInterface* link, mavlink_message_t message);

    /// Sends the specified messages multiple times to the vehicle in order to attempt to
    /// guarantee that it makes it to the vehicle.
    void sendMessageMultiple(mavlink_message_t message);

    /// Provides access to AutoPilotPlugin for this vehicle.
    AutoPilotPlugin* autopilotPlugin() { return _autopilotPlugin; }

    /// Provides access to the Firmware Plugin for this Vehicle
    FirmwarePlugin* firmwarePlugin() { return _firmwarePlugin; }


    QGeoCoordinate homePosition();

    bool armed              () const{ return _armed; }
    void setArmed           (bool armed, bool showError);
    void setArmedShowError  (bool armed) { setArmed(armed, true); }

    bool flightModeSetAvailable             ();
    QStringList flightModes                 ();
    QString flightMode                      () const;
    void setFlightMode                      (const QString& flightMode);

    /// 与 `Q_PROPERTY(flightMode WRITE setFlightMode)` 同一条发送路径，但**返回是否真的
    /// 发出了报文**。
    ///
    /// 为什么需要：`setFlightMode()` 返回 void，且有两处**静默失败**——模式名不在当前固件的
    /// 模式表（非 PX4 固件的 `missionFlightMode()` 是空串，必走这条），以及真正发帧前
    /// primary link 已消失。调用方若用属性写入，两处都无从发现，会把"一个字节都没发"当成
    /// "指令已下发"（RESUME 的抑制期/失败提示就会建立在这个谎报上）。
    ///
    /// @return false 表示**一个字节都没发**；调用方必须把它变成用户可见的失败。
    Q_INVOKABLE bool setFlightModeChecked   (const QString& flightMode);

    bool airship() const;

    void pairRX(int rxType, int rxSubType);

    bool fixedWing() const;
    bool multiRotor() const;
    bool vtol() const;
    bool rover() const;
    bool sub() const;
    bool spacecraft() const;



    void setGuidedMode(bool guidedMode);

    QString prearmError() const { return _prearmError; }
    void setPrearmError(const QString& prearmError);

    QmlObjectListModel* cameraTriggerPoints ();

    //-- Mavlink Logging
    void startMavlinkLog();
    void stopMavlinkLog();

    /// Requests the specified data stream from the vehicle
    ///     @param stream Stream which is being requested
    ///     @param rate Rate at which to send stream in Hz
    ///     @param sendMultiple Send multiple time to guarantee Vehicle reception
    void requestDataStream(MAV_DATA_STREAM stream, uint16_t rate, bool sendMultiple = true);

    // The follow method are used to turn on/off the tracking of settings updates for firmware/vehicle type on offline vehicles.
    void trackFirmwareVehicleTypeChanges(void);
    void stopTrackingFirmwareVehicleTypeChanges(void);

    float           latitude                    () { return static_cast<float>(_coordinate.latitude()); }
    float           longitude                   () { return static_cast<float>(_coordinate.longitude()); }
    bool            px4Firmware                 () const { return _firmwareType == MAV_AUTOPILOT_PX4; }
    bool            apmFirmware                 () const { return _firmwareType == MAV_AUTOPILOT_ARDUPILOTMEGA; }
    bool            genericFirmware             () const { return !px4Firmware() && !apmFirmware(); }
    uint            messagesReceived            () const{ return _messagesReceived; }
    uint            messagesSent                () const{ return _messagesSent; }
    uint            messagesLost                () const{ return _messagesLost; }
    bool            flying                      () const { return _flying; }
    bool            landing                     () const { return _landing; }
    bool            guidedMode                  () const;
    bool            inFwdFlight                 () const;
    bool            vtolInFwdFlight             () const { return _vtolInFwdFlight; }
    /// 见 `vtolState` 的 Q_PROPERTY 注释。默认 `MAV_VTOL_STATE_UNDEFINED`（0）
    /// 是**诚实的**「还不知道」—— 不要让它等于 `MAV_VTOL_STATE_MC`。
    int             vtolState                   () const { return _vtolState; }
    uint8_t         baseMode                    () const { return _base_mode; }
    uint32_t        customMode                  () const { return _custom_mode; }
    /// Custom mode used for health/arming-check mode-group lookups: prefers the
    /// user-intention mode reported via CURRENT_MODE, falling back to HEARTBEAT.
    uint32_t        effectiveCustomMode         () const { return _has_custom_mode_user_intention ? _custom_mode_user_intention : _custom_mode; }
    bool            isOfflineEditingVehicle     () const { return _offlineEditingVehicle; }
    int             sensorsPresentBits          () const { return static_cast<int>(_onboardControlSensorsPresent); }
    int             sensorsEnabledBits          () const { return static_cast<int>(_onboardControlSensorsEnabled); }
    int             sensorsHealthBits           () const { return static_cast<int>(_onboardControlSensorsHealth); }
    int             sensorsUnhealthyBits        () const { return static_cast<int>(_onboardControlSensorsUnhealthy); }
    QString         missionFlightMode           () const;
    QString         pauseFlightMode             () const;
    QString         rtlFlightMode               () const;
    QString         smartRTLFlightMode          () const;
    QString         landFlightMode              () const;
    QString         takeControlFlightMode       () const;
    QString         followFlightMode            () const;
    QString         motorDetectionFlightMode    () const;
    QString         stabilizedFlightMode        () const;
    double          defaultCruiseSpeed          () const { return _defaultCruiseSpeed; }
    double          defaultHoverSpeed           () const { return _defaultHoverSpeed; }
    QString         firmwareTypeString          () const;
    QString         vehicleTypeString           () const;
    bool            autoDisarm                  ();
    bool            orbitActive                 () const { return _orbitActive; }
    QGCMapCircle*   orbitMapCircle              () { return _orbitMapCircle.get(); }
    bool            readyToFlyAvailable         () const{ return _readyToFlyAvailable; }
    bool            readyToFly                  () const{ return _readyToFly; }
    bool            allSensorsHealthy           () const{ return _allSensorsHealthy; }
    QObject*        sysStatusSensorInfo         ();
    bool            requiresGpsFix              () const { return static_cast<bool>(_onboardControlSensorsPresent & MAV_SYS_STATUS_SENSOR_GPS); }
    bool            hilMode                     () const { return _base_mode & MAV_MODE_FLAG_HIL_ENABLED; }
    Actuators*      actuators                   () const { return _actuators; }
    VehicleSigningController* signingController() { return _signingController; }
    const VehicleSigningController* signingController() const { return _signingController; }

    void startCalibration   (QGCMAVLink::CalibrationType calType);
    void stopCalibration    (bool showError);

    void startUAVCANBusConfig(void);
    void stopUAVCANBusConfig(void);

    FactGroup* vehicleFactGroup             () { return _vehicleFactGroup; }
    FactGroup* gpsFactGroup                 ();
    FactGroup* gps2FactGroup                ();
    FactGroup* gpsAggregateFactGroup        ();
    FactGroup* windFactGroup                ();
    FactGroup* vibrationFactGroup           ();
    FactGroup* temperatureFactGroup         ();
    FactGroup* clockFactGroup               ();
    FactGroup* setpointFactGroup            ();
    FactGroup* distanceSensorFactGroup      ();
    FactGroup* localPositionFactGroup       ();
    FactGroup* localPositionSetpointFactGroup();
    FactGroup* estimatorStatusFactGroup     ();
    FactGroup* terrainFactGroup             ();
    FactGroup* hygrometerFactGroup          ();
    FactGroup* generatorFactGroup           ();
    FactGroup* efiFactGroup                 ();
    FactGroup* radioStatusFactGroup         ();
    FactGroup* rpmFactGroup                 ();

    QmlObjectListModel* batteries           ();
    QmlObjectListModel* escs                ();

    MissionManager*                 missionManager      () { return _missionManager; }
    GeoFenceManager*                geoFenceManager     () { return _geoFenceManager; }
    RallyPointManager*              rallyPointManager   () { return _rallyPointManager; }
    ParameterManager*               parameterManager    () { return _parameterManager; }
    ParameterManager*               parameterManager    () const { return _parameterManager; }
    VehicleLinkManager*             vehicleLinkManager  () { return _vehicleLinkManager; }
    FTPManager*                     ftpManager          () { return _ftpManager; }
    ComponentInformationManager*    compInfoManager     () { return _componentInformationManager; }
    VehicleObjectAvoidance*         objectAvoidance     () { return _objectAvoidance; }
    Autotune*                       autotune            () const { return _autotune; }
    RemoteIDManager*                remoteIDManager     () { return _remoteIDManager; }
    DeviceStatusManager*            deviceStatus        () { return _deviceStatusManager; }

    static void showCommandAckError(const mavlink_command_ack_t& ack);

    /// Sends the specified MAV_CMD to the vehicle. If no Ack is received command will be retried. If a sendMavCommand is already in progress
    /// the command will be queued and sent when the previous command completes.
    ///     @param compId Component to send to.
    ///     @param command MAV_CMD to send
    ///     @param showError true: Display error to user if command failed, false:  no error shown
    /// Signals: mavCommandResult on success or failure
    void sendMavCommand(int compId, MAV_CMD command, bool showError, float param1 = 0.0f, float param2 = 0.0f, float param3 = 0.0f, float param4 = 0.0f, float param5 = 0.0f, float param6 = 0.0f, float param7 = 0.0f);
    void sendMavCommandDelayed(int compId, MAV_CMD command, bool showError, int milliseconds, float param1 = 0.0f, float param2 = 0.0f, float param3 = 0.0f, float param4 = 0.0f, float param5 = 0.0f, float param6 = 0.0f, float param7 = 0.0f);
    void sendMavCommandInt(int compId, MAV_CMD command, MAV_FRAME frame, bool showError, float param1, float param2, float param3, float param4, double param5, double param6, float param7);

    ///
    /// \brief isMavCommandPending
    ///     Query whether the specified MAV_CMD is in queue to be sent or has
    /// already been sent but whose reply has not yet been received and whose
    /// timeout has not yet expired.
    ///
    ///     Or, said another way: if you call `sendMavCommand(compId, command, true, ...)`
    /// will an error be shown because you (or another part of QGC) has already
    /// sent that command?
    ///
    /// \param targetCompId
    /// \param command
    /// \return
    ///
    bool isMavCommandPending(int targetCompId, MAV_CMD command);

    /// Same as sendMavCommand but available from Qml.
    Q_INVOKABLE void sendCommand(int compId, int command, bool showError, double param1 = 0.0, double param2 = 0.0, double param3 = 0.0, double param4 = 0.0, double param5 = 0.0, double param6 = 0.0, double param7 = 0.0);

    static QString mavCmdResultFailureCodeToString(MavCmdResultFailureCode_t failureCode);

    // MavCmdProgressHandler, MavCmdResultHandler, MavCmdAckHandlerInfo_t are inherited from VehicleTypes.

    /// Sends the command and calls the callback with the result
    void sendMavCommandWithHandler(
        const MavCmdAckHandlerInfo_t* ackHandlerInfo,   ///> nullptr to signale no handlers
        int compId, MAV_CMD command,
        float param1 = 0.0f, float param2 = 0.0f, float param3 = 0.0f, float param4 = 0.0f, float param5 = 0.0f, float param6 = 0.0f, float param7 = 0.0f);

    /// Sends the command and calls the callback with the result
    ///     @param resultHandler    Callback for result, nullptr for no callback
    ///     @param resultHandleData Opaque data passed through callback
    void sendMavCommandIntWithHandler(
        const MavCmdAckHandlerInfo_t* ackHandlerInfo,   ///> nullptr to signale no handlers
        int compId, MAV_CMD command, MAV_FRAME frame,
        float param1 = 0.0f, float param2 = 0.0f, float param3 = 0.0f, float param4 = 0.0f, double param5 = 0.0f, double param6 = 0.0f, float param7 = 0.0f);

    /// Sends the command and calls the fallback lambda function in
    /// case the command is MAV_RESULT_UNSUPPORTED
    void sendMavCommandWithLambdaFallback(
        std::function<void()> lambda,
        int compId, MAV_CMD command,
        bool showError,
        float param1 = 0.0f, float param2 = 0.0f, float param3 = 0.0f, float param4 = 0.0f, float param5 = 0.0f, float param6 = 0.0f, float param7 = 0.0f);

    /// Sends the command as a COMMAND_INT and calls the fallback lambda function in
    /// case the command is MAV_RESULT_UNSUPPORTED
    void sendMavCommandIntWithLambdaFallback(
        std::function<void()> lambda,
        int compId, MAV_CMD command, MAV_FRAME frame,
        bool showError,
        float param1 = 0.0f, float param2 = 0.0f, float param3 = 0.0f, float param4 = 0.0f, double param5 = 0.0, double param6 = 0.0, float param7 = 0.0f);


    static QString requestMessageResultHandlerFailureCodeToString(RequestMessageResultHandlerFailureCode_t failureCode);

    // RequestMessageResultHandler is inherited from VehicleTypes.

    /// Requests the vehicle to send the specified message. Will retry a number of times.
    ///     @param resultHandler Callback for result
    ///     @param resultHandlerData Opaque data passed back to resultHandler
    void requestMessage(RequestMessageResultHandler resultHandler, void* resultHandlerData, int compId, int messageId, float param1 = 0.0f, float param2 = 0.0f, float param3 = 0.0f, float param4 = 0.0f, float param5 = 0.0f);

    int firmwareMajorVersion() const { return _firmwareMajorVersion; }
    int firmwareMinorVersion() const { return _firmwareMinorVersion; }
    int firmwarePatchVersion() const { return _firmwarePatchVersion; }
    int firmwareVersionType() const { return _firmwareVersionType; }
    int firmwareCustomMajorVersion() const { return _firmwareCustomMajorVersion; }
    int firmwareCustomMinorVersion() const { return _firmwareCustomMinorVersion; }
    int firmwareCustomPatchVersion() const { return _firmwareCustomPatchVersion; }
    int firmwareBoardVendorId() const { return _firmwareBoardVendorId; }
    int firmwareBoardProductId() const { return _firmwareBoardProductId; }
    QString firmwareVersionTypeString() const;
    void setFirmwareVersion(int majorVersion, int minorVersion, int patchVersion, FIRMWARE_VERSION_TYPE versionType = FIRMWARE_VERSION_TYPE_OFFICIAL);
    void setFirmwareCustomVersion(int majorVersion, int minorVersion, int patchVersion);
    // versionNotSetValue inherited from VehicleTypes

    QString gitHash() const { return _gitHash; }
    quint64 vehicleUID() const { return _uid; }
    QString vehicleUIDStr();

    bool soloFirmware() const { return _soloFirmware; }
    void setSoloFirmware(bool soloFirmware);

    int defaultComponentId() const{ return _defaultComponentId; }

    /// Sets the default component id for an offline editing vehicle
    void setOfflineEditingDefaultComponentId(int defaultComponentId);

    /// @return -1 = Unknown, Number of motors on vehicle
    int motorCount();

    /// @return true: Motors are coaxial like an X8 config, false: Quadcopter for example
    bool coaxialMotors();

    /// @return true: X confiuration, false: Plus configuration
    bool xConfigMotors();

    /// @return Firmware plugin instance data associated with this Vehicle
    class FirmwarePluginInstanceData* firmwarePluginInstanceData() { return _firmwarePluginInstanceData; }

    /// Sets the firmware plugin instance data associated with this Vehicle. This object will be parented to the Vehicle
    /// and destroyed when the vehicle goes away.
    void setFirmwarePluginInstanceData(FirmwarePluginInstanceData* firmwarePluginInstanceData);

    QString vehicleImageOpaque  () const;
    QString vehicleImageOutline () const;

    const QVariantList&         toolIndicators();

    bool capabilitiesKnown      () const { return _capabilityBitsKnown; }
    uint64_t capabilityBits     () const { return _capabilityBits; }    // Change signalled by capabilityBitsChanged

    QString                     hobbsMeter          ();

    /// The vehicle is responsible for making the initial request for the Plan.
    /// @return: true: initial request is complete, false: initial request is still in progress;
    bool initialPlanRequestComplete() const { return _initialPlanRequestComplete; }

    void forceInitialPlanRequestComplete();

    void _setFlying(bool flying);
    void _setLanding(bool landing);
    void _setHomePosition(QGeoCoordinate& homeCoord);

    /// Vehicle is about to be deleted
    void prepareDelete();

    /// Delete gimbal controller, handy for RequestMessageTest.cc, otherwise gimbal controller message requests will mess with this test
    void deleteGimbalController();

    quint64     mavlinkSentCount        () const{ return _mavlinkSentCount; }        /// Calculated total number of messages sent to us
    quint64     mavlinkReceivedCount    () const{ return _mavlinkReceivedCount; }    /// Total number of sucessful messages received
    quint64     mavlinkLossCount        () const{ return _mavlinkLossCount; }        /// Total number of lost messages
    float       mavlinkLossPercent      () const{ return _mavlinkLossPercent; }      /// Running loss rate

    bool        isROIEnabled            () const{ return _isROIEnabled; }

    CheckList   checkListState          () { return _checkListState; }
    void        setCheckListState       (CheckList cl)  { _checkListState = cl; emit checkListStateChanged(); }

    double loadProgress                 () const { return _loadProgress; }

    void setActuatorsMetadata(uint8_t compid, const QString& metadataJsonFileName, const QJsonDocument& metadataJson);

    GimbalController* gimbalController  () { return _gimbalController; }

public slots:
    void setVtolInFwdFlight                 (bool vtolInFwdFlight);
    void _offlineFirmwareTypeSettingChanged (QVariant varFirmwareType); // Should only be used by MissionControler to set firmware from Plan file
    void _offlineVehicleTypeSettingChanged  (QVariant varVehicleType);  // Should only be used by MissionController to set vehicle type from Plan file
    Q_INVOKABLE void sendGripperAction(GRIPPER_ACTIONS gripperOption);
    /// ⚠️ **当前树里没有生产调用方**（降落统一链 §9.8 走 `startVtolLandingMission`）。
    ///    本函数与下面这段说明保留原样，描述的是它**自己**仍会做的事；
    ///    「so the caller can …」那句针对的调用方（旧「切 Hold → 转 MC → RTL」链）已退役。
    ///
    /// Switches to Hold and commands a VTOL back-transition to multirotor.
    /// Re-issuing RTL while already in RTL is the same navigator mode, so on_activation() never
    /// runs and the RTL state machine is not restarted. Leaving RTL first is what makes the
    /// later RTL re-entry take the multirotor path (MOVE_TO_LOITER -> LAND, skipping the
    /// LOITER_DOWN state, which stalls on a 5 cm acceptance margin in fixed-wing).
    /// @return false when nothing was sent (no Hold mode for this firmware), so the caller can
    ///         surface a visible failure instead of waiting for a transition that will not happen.
    ///         Also: no `vtol()` precondition — non-VTOL airframes must not call this (2026-09-29).
    Q_INVOKABLE bool hoverAndTransitionToMultirotor();

    /// 走降落端统一链（设计稿 §9.8.4）的 ③④ 步：上传两航点
    /// `[WAYPOINT@进近点, VTOL_LAND@机位]`，上传成功后切自动任务模式（PX4 上是 `AUTO_MISSION`）。
    /// 此后由 PX4 自主完成飞回与降落，QGC 不再发任何指令。
    ///
    /// ‼️ 高度取**调用这一刻**的 `altitudeRelative()`（相对 home，米），进近点与机位两点同值。
    ///    依据 §9.7 的三次 SITL 实测：三次都取「上传时飞机的相对高度」，全部成功落地。
    ///
    /// 结果一律经 `vtolLandingMissionFinished` 回报 —— **不静默**。
    /// `ok == false` 时 `message` 是可直接展示给用户的失败原因。
    ///
    /// @return false ＝ **一个字节都没发**（参数闸没过）。调用方必须把它变成可见失败，
    ///         不许当成功继续等落地 —— 那会让操作员看着一架不会动的飞机。
    Q_INVOKABLE bool startVtolLandingMission(double approachLat, double approachLon,
                                             double slotLat, double slotLon);

    /// 组出一条降落航线：`[占位项, WAYPOINT@进近点, VTOL_LAND@机位]`。
    ///
    /// ‼️ **第 0 项是占位、在 PX4 路径上必被删掉**：PX4 的 `sendHomePositionToVehicle()` 返回
    ///    false（源码注释逐字「PX4 stack does not want home position sent in the first position.
    ///    Subsequent sequence numbers must be adjusted.」）⇒ `PlanManager::writeMissionItems`
    ///    取 `skipFirstItem = true` ⇒ `delete missionItems[0]`，其余项 `setSequenceNumber(seq - 1)`。
    ///    **不垫这一项，两航点会被删成单航点 `VTOL_LAND`**，PX4 在 `FeasibilityChecker` 里以
    ///    `navigator_mis_starts_w_landing2` 拒收 —— 而上传层**仍回 `MISSION_ACK = 0`**，
    ///    界面无痕、飞机不动（设计稿 §9.5.2 / §9.5.10）。
    ///
    /// 调用方取得返回列表里各项的所有权。
    static QList<MissionItem*> createVtolLandingMissionItems(double approachLat, double approachLon,
                                                             double slotLat, double slotLon,
                                                             double altRel);

signals:
    void coordinateChanged              (QGeoCoordinate coordinate);
    void mavlinkMessageReceived         (const mavlink_message_t& message);
    void homePositionChanged            (const QGeoCoordinate& homePosition);
    void armedPositionChanged();
    void armedChanged                   (bool armed);
    void flightModeChanged              (const QString& flightMode);
    void flyingChanged                  (bool flying);
    void landingChanged                 (bool landing);
    void guidedModeChanged              (bool guidedMode);
    void inFwdFlightChanged             ();
    void vtolInFwdFlightChanged         (bool vtolInFwdFlight);
    /// 载荷为 `MAV_VTOL_STATE_*` 原始值。**不要**改成 `bool`：`TRANSITION_TO_MC`(2)
    /// 与 `MC`(3) 必须可区分，否则"正在转"会被当成"转完了"（发出回航的时机就错了）。
    void vtolStateChanged               (int vtolState);
    /// 降落航线（统一链 ③④ 步）的结果。`ok == false` 时 `message` 为可直接展示的失败原因。
    void vtolLandingMissionFinished       (bool ok, const QString& message);
    void prearmErrorChanged             (const QString& prearmError);
    void soloFirmwareChanged            (bool soloFirmware);
    void defaultCruiseSpeedChanged      (double cruiseSpeed);
    void defaultHoverSpeedChanged       (double hoverSpeed);
    void firmwareTypeChanged            ();
    void vehicleTypeChanged             ();
    void hobbsMeterChanged              ();
    void capabilitiesKnownChanged       (bool capabilitiesKnown);
    void initialPlanRequestCompleteChanged(bool initialPlanRequestComplete);
    void capabilityBitsChanged          (uint64_t capabilityBits);
    void toolIndicatorsChanged          ();
    void checkListStateChanged          ();
    void longitudeChanged               ();
    void currentConfigChanged           ();
    void autoDisarmChanged              ();
    void flightModesChanged             ();
    void sensorsPresentBitsChanged      (int sensorsPresentBits);
    void sensorsEnabledBitsChanged      (int sensorsEnabledBits);
    void sensorsHealthBitsChanged       (int sensorsHealthBits);
    void sensorsUnhealthyBitsChanged    (int sensorsUnhealthyBits);
    void orbitActiveChanged             (bool orbitActive);
    void readyToFlyAvailableChanged     (bool readyToFlyAvailable);
    void readyToFlyChanged              (bool readyToFy);
    void allSensorsHealthyChanged       (bool allSensorsHealthy);
    void requiresGpsFixChanged          ();
    void haveMRSpeedLimChanged          ();
    void haveFWSpeedLimChanged          ();
    void hasGripperChanged              ();

    void firmwareVersionChanged         ();
    void firmwareCustomVersionChanged   ();
    void gitHashChanged                 (QString hash);
    void vehicleUIDChanged              ();
    void loadProgressChanged            (float value);

    /// Raw RC channel values coming from RC_CHANNELS message
    ///     @param channelValues The current raw values for rc channels
    void rcChannelsRawChanged(QVector<int> channelValues);

    /// Filtered RC channel values coming from RC_CHANNELS message: clamped 1000:2000
    ///     @param channelValues The clamped values for rc channels
    void rcChannelsClampedChanged(QVector<int> channelValues);

    /// New SERVO output values coming from SERVO_OUTPUT_RAW message
    ///     @param servoValues The current servo output values in microseconds (0-15 -> SERVO1..SERVO16). Invalid values are -1.
    void servoOutputsChanged(QVector<int> servoValues);

    // Mavlink Log Download
    void mavlinkLogData                 (Vehicle* vehicle, uint8_t target_system, uint8_t target_component, uint16_t sequence, uint8_t first_message, QByteArray data, bool acked);

    /// Signalled in response to usage of sendMavCommand
    ///     @param vehicleId        Vehicle which command was sent to
    ///     @param targetComponent  Component which command was sent to
    ///     @param command          Command which was sent
    ///     @param ackResult        MAV_RESULT returned in ack
    ///     @param failureCode      More detailed failure code Vehicle::MavCmdResultFailureCode_t
    void mavCommandResult               (int vehicleId, int targetComponent, int command, int ackResult, int failureCode);

    // MAVlink Serial Data
    void mavlinkSerialControl           (uint8_t device, uint8_t flags, uint16_t timeout, uint32_t baudrate, QByteArray data);

    void mavlinkStatusChanged           ();

    void isROIEnabledChanged            ();
    void roiCoordChanged                (const QGeoCoordinate& centerCoord);
    void initialConnectComplete         ();

    void sensorsParametersResetAck      (bool success);

    void logEntry                       (uint32_t time_utc, uint32_t size, uint16_t id, uint16_t num_logs, uint16_t last_log_num);
    void logData                        (uint32_t ofs, uint16_t id, uint8_t count, const uint8_t* data);

private slots:
    /// deviceID：本帧来源设备，随信号携带（mavlink_message_t 是第三方结构体，装不进去）。
    void _mavlinkMessageReceived            (LinkInterface* link, mavlink_message_t message,
                                             MAVLinkCrypto::DeviceID deviceID);
    /// 加密心跳 EXT 注入的合成遥测（经 MAVLinkProtocol::telemetryInjected 到达）。
    /// 消费遥测（FactGroup/各 handler），但绕过 seq/丢包统计（合成消息 seq 取自 QGC 发送侧，非车辆序列）。
    /// ⚠️ 这条分发同样要带 deviceID：EXT 遥测含**异常位**，不带就会串到错误的载具。
    void _syntheticTelemetryReceived        (LinkInterface* link, const mavlink_message_t& message,
                                             MAVLinkCrypto::DeviceID deviceID);
    void _sendMessageMultipleNext           ();
    void _parametersReady                   (bool parametersReady);
    void _handleFlightModeChanged           (const QString& flightMode);
    void _announceArmedChanged              (bool armed);
    void _offlineCruiseSpeedSettingChanged  (QVariant value);
    void _offlineHoverSpeedSettingChanged   (QVariant value);
    void _prearmErrorTimeout                ();
    void _firstMissionLoadComplete          ();
    void _firstGeoFenceLoadComplete         ();
    void _firstRallyPointLoadComplete       ();
    void _clearCameraTriggerPoints          ();
    void _updateDistanceHeadingHome         ();
    void _updateMissionItemIndex            ();
    void _updateHeadingToNextWP             ();
    void _updateDistanceHeadingGCS          ();
    void _updateHomepoint                   ();
    void _updateHobbsMeter                  ();
    void _vehicleParamLoaded                (bool ready);
    void _sendQGCTimeToVehicle              ();
    void _mavlinkMessageStatus              (int uasId, uint64_t totalSent, uint64_t totalReceived, uint64_t totalLoss, float lossPercent);
    void _orbitTelemetryTimeout             ();
    void _updateFlightTime                  ();
    void _gotProgressUpdate                 (float progressValue);

private:
    void _activeVehicleChanged          (Vehicle* newActiveVehicle);
    /// 统一消息处理：synthetic=true 时为本地注入的合成遥测（跳过 link 活性/计数/seq 统计）。
    void _processMavlinkMessage         (LinkInterface* link, mavlink_message_t message, bool synthetic,
                                         MAVLinkCrypto::DeviceID deviceID);
    void _handlePing                    (LinkInterface* link, mavlink_message_t& message);
    void _handleHomePosition            (mavlink_message_t& message);
    void _handleHeartbeat               (mavlink_message_t& message);
    void _handleCurrentMode             (mavlink_message_t& message);
    void _handleRCChannels              (mavlink_message_t& message);
    void _handleBatteryStatus           (mavlink_message_t& message);
    void _handleSysStatus               (mavlink_message_t& message);
    void _handleExtendedSysState        (mavlink_message_t& message);
    void _handleCommandAck              (mavlink_message_t& message);
    void _handleGpsRawInt               (mavlink_message_t& message);
    void _handleGlobalPositionInt       (mavlink_message_t& message);
    void _handleHighLatency             (mavlink_message_t& message);
    void _handleHighLatency2            (mavlink_message_t& message);
    void _handleOrbitExecutionStatus    (const mavlink_message_t& message);
    void _handleGimbalOrientation       (const mavlink_message_t& message);
    void _handleObstacleDistance        (const mavlink_message_t& message);
    void _handleFenceStatus             (const mavlink_message_t& message);

    // ArduPilot dialect messages
#if !defined(QGC_NO_ARDUPILOT_DIALECT)
    void _handleCameraFeedback          (const mavlink_message_t& message);
#endif
    void _handleCameraImageCaptured     (const mavlink_message_t& message);
    void _handleCommandLong             (const mavlink_message_t& message);
    void _missionManagerError           (int errorCode, const QString& errorMsg);
    void _geoFenceManagerError          (int errorCode, const QString& errorMsg);
    void _rallyPointManagerError        (int errorCode, const QString& errorMsg);
    void _say                           (const QString& text);
    QString _vehicleIdSpeech            ();
    void _handleMavlinkLoggingData      (mavlink_message_t& message);
    void _handleMavlinkLoggingDataAcked (mavlink_message_t& message);
    void _ackMavlinkLogData             (uint16_t sequence);
    void _commonInit                    (LinkInterface* link);
    void _setupAutoDisarmSignalling     ();
    void _setCapabilities               (uint64_t capabilityBits);
    void _updateArmed                   (bool armed);
    bool _apmArmingNotRequired          ();
    void _initializeCsv                 ();
    void _writeCsvLine                  ();
    void _flightTimerStart              ();
    void _flightTimerStop               ();
    void _setMessageInterval            (int messageId, int rate);
    bool setFlightModeCustom            (const QString& flightMode, uint8_t* base_mode, uint32_t* custom_mode);
    QString _formatMavCommand           (MAV_CMD command, float param1);

    static void _rebootCommandResultHandler(void* resultHandlerData, int compId, const mavlink_command_ack_t& ack, MavCmdResultFailureCode_t failureCode);

    // The following methods should only be called by unit tests
    void _deleteGimbalController();
    void _deleteCameraManager();

    /// Called by VehicleLinkManager when all links are removed.
    /// Stops command processing timers to prevent callbacks during vehicle destruction.
    void _stopCommandProcessing();

    int     _systemID;                    ///< Mavlink system id
    int     _defaultComponentId;
    /// 加密链路的设备标识；**帧归属判据**（_systemID 在同 sysid 多机下不可用）。未加密 = 0。
    MAVLinkCrypto::DeviceID _deviceID = MAVLinkCrypto::kInvalidDeviceID;
    bool    _offlineEditingVehicle = false; ///< true: This Vehicle is a "disconnected" vehicle for ui use while offline editing

    MAV_AUTOPILOT       _firmwareType;
    MAV_TYPE            _vehicleType;
    FirmwarePlugin*     _firmwarePlugin = nullptr;
    class FirmwarePluginInstanceData*            _firmwarePluginInstanceData = nullptr;
    AutoPilotPlugin*    _autopilotPlugin = nullptr;
    bool                _soloFirmware = false;

    QTimer              _csvLogTimer;
    QFile               _csvLogFile;

    bool _isActiveVehicle = false;

    QGeoCoordinate  _coordinate;
    QGeoCoordinate  _homePosition;
    QGeoCoordinate  _armedPosition;

    qreal           _initialGCSPressure = 0.;
    qreal           _initialGCSTemperature = 0.;

    bool            _flying = false;
    bool            _landing = false;
    bool            _vtolInFwdFlight = false;
    /// `MAV_VTOL_STATE_UNDEFINED`(0) ⇒ 尚未收到过 `EXTENDED_SYS_STATE`。
    /// 保持 0 是刻意的：`vtolTransitionDone()` 只认 `MAV_VTOL_STATE_MC`，
    /// 把初值写成 MC 会让「还没收到遥测」被误判成「已切换完成」。
    int             _vtolState = 0;
    uint32_t        _onboardControlSensorsPresent = 0;
    uint32_t        _onboardControlSensorsEnabled = 0;
    uint32_t        _onboardControlSensorsHealth = 0;
    uint32_t        _onboardControlSensorsUnhealthy = 0;
    bool            _gpsRawIntMessageAvailable              = false;
    bool            _gps2RawMessageAvailable                = false;
    bool            _globalPositionIntMessageAvailable      = false;
    bool            _cameraImageCapturedMessageAvailable    = false;
    double          _defaultCruiseSpeed = qQNaN();
    double          _defaultHoverSpeed = qQNaN();
    bool            _capabilityBitsKnown                    = false;
    uint64_t        _capabilityBits                         = 0;
    CheckList       _checkListState                         = CheckListNotSetup;
    bool            _readyToFlyAvailable                    = false;
    bool            _readyToFly                             = false;
    bool            _allSensorsHealthy                      = true;
    VehicleSigningController* _signingController            = nullptr;
    std::atomic<bool> _joystickAuxRcOverrideActive           = false;

    std::unique_ptr<SysStatusSensorInfo> _sysStatusSensorInfo;


    QString             _prearmError;
    QTimer              _prearmErrorTimer;
    static const int    _prearmErrorTimeoutMSecs = 35 * 1000;   ///< Take away prearm error after 35 seconds

    bool                _initialPlanRequestComplete = false;

    ParameterManager*               _parameterManager               = nullptr;
    ComponentInformationManager*    _componentInformationManager    = nullptr;
    VehicleObjectAvoidance*         _objectAvoidance                = nullptr;
    Autotune*                       _autotune                       = nullptr;
    GimbalController*               _gimbalController               = nullptr;
    VehicleSupports*                _vehicleSupports                = nullptr;

    bool    _armed = false;         ///< true: vehicle is armed
    uint8_t _base_mode = 0;     ///< base_mode from HEARTBEAT
    uint32_t _custom_mode = 0;  ///< custom_mode from HEARTBEAT
    uint32_t _custom_mode_user_intention = 0;  ///< custom_mode_user_intention from CURRENT_MODE
    bool _has_custom_mode_user_intention = false;
    QString _lastAnnouncedFlightMode;

    /// Used to store a message being sent by sendMessageMultiple
    typedef struct {
        mavlink_message_t   message;    ///< Message to send multiple times
        int                 retryCount; ///< Number of retries left
    } SendMessageMultipleInfo_t;

    QList<SendMessageMultipleInfo_t> _sendMessageMultipleList;    ///< List of messages being sent multiple times

    static const int _sendMessageMultipleRetries = 5;
    static const int _sendMessageMultipleIntraMessageDelay = 500;

    QTimer  _sendMultipleTimer;
    int     _nextSendMessageMultipleIndex = 0;

    QElapsedTimer                   _flightTimer;
    QTimer                          _flightTimeUpdater;
    TrajectoryPoints*               _trajectoryPoints = nullptr;
    std::unique_ptr<QmlObjectListModel> _cameraTriggerPoints;
    //QMap<QString, ADSBVehicle*>     _trafficVehicleMap;

    bool _allLinksRemovedSent = false; ///< true: allLinkRemoved signal already sent one time

    uint                _messagesReceived = 0;
    uint                _messagesSent = 0;
    uint                _messagesLost = 0;
    uint8_t             _messageSeq = 0;
    uint8_t             _compID = 0;
    bool                _heardFrom = false;

    bool                _isROIEnabled   = false;
\
    bool _checkLatestStableFWDone = false;
    int _firmwareMajorVersion = versionNotSetValue;
    int _firmwareMinorVersion = versionNotSetValue;
    int _firmwarePatchVersion = versionNotSetValue;
    int _firmwareCustomMajorVersion = versionNotSetValue;
    int _firmwareCustomMinorVersion = versionNotSetValue;
    int _firmwareCustomPatchVersion = versionNotSetValue;
    FIRMWARE_VERSION_TYPE _firmwareVersionType = FIRMWARE_VERSION_TYPE_OFFICIAL;

    // Vendor and Product as reported from the first autopilot version message
    // during the initial connect. They may be zero eg ArduPilot SITL reports 0
    // by default.
    uint16_t       _firmwareBoardVendorId = 0;
    uint16_t       _firmwareBoardProductId = 0;


    QString _gitHash;
    quint64 _uid = 0;

    uint64_t    _mavlinkSentCount       = 0;
    uint64_t    _mavlinkReceivedCount   = 0;
    uint64_t    _mavlinkLossCount       = 0;
    float       _mavlinkLossPercent     = 0.0f;

    float       _loadProgress           = 0.0f;

    QMap<QString, QTime> _noisySpokenPrearmMap; ///< Used to prevent PreArm messages from being spoken too often

    // Orbit status values
    bool            _orbitActive = false;
    std::unique_ptr<QGCMapCircle> _orbitMapCircle;
    QTimer          _orbitTelemetryTimer;
    static const int _orbitTelemetryTimeoutMsecs = 3000; // No telemetry for this amount and orbit will go inactive

    std::unique_ptr<MAVLinkStreamConfig> _mavlinkStreamConfig;

    MavCommandQueue*            _mavCmdQueue    = nullptr;
    RequestMessageCoordinator*  _reqMsgCoord    = nullptr;

public:
    /// Ack timeout used in unit tests — kept on Vehicle for source-compat with
    /// existing tests (mirrors MavCommandQueue::kTestAckTimeoutMs).
    static constexpr int _mavCommandMaxRetryCount    = 3;
    static constexpr int kTestMavCommandAckTimeoutMs = 500;
    static constexpr int kTestMavCommandMaxWaitMs    = kTestMavCommandAckTimeoutMs * _mavCommandMaxRetryCount * 2;

    /// Test-only helper: forwards to MavCommandQueue::findEntryIndex.
    int  _findMavCommandListEntryIndex(int targetCompId, MAV_CMD command);

    QMap<uint8_t /* batteryId */, uint8_t /* MAV_BATTERY_CHARGE_STATE_OK */> _lowestBatteryChargeStateAnnouncedMap;

    float _altitudeTuningOffset = qQNaN(); // altitude offset, so the plotted value is around 0

    // these flags are used to determine if the speed change action from fly view should be shown
    bool _multirotor_speed_limits_available = false;
    bool _fixed_wing_airspeed_limits_available = false;

    // FactGroup facts

    const QString _vehicleFactGroupName =            QStringLiteral("vehicle");
    const QString _gpsFactGroupName =                QStringLiteral("gps");
    const QString _gps2FactGroupName =               QStringLiteral("gps2");
    const QString _gpsAggregateFactGroupName =       QStringLiteral("gpsAggregate");
    const QString _windFactGroupName =               QStringLiteral("wind");
    const QString _vibrationFactGroupName =          QStringLiteral("vibration");
    const QString _temperatureFactGroupName =        QStringLiteral("temperature");
    const QString _clockFactGroupName =              QStringLiteral("clock");
    const QString _setpointFactGroupName =           QStringLiteral("setpoint");
    const QString _distanceSensorFactGroupName =     QStringLiteral("distanceSensor");
    const QString _localPositionFactGroupName =      QStringLiteral("localPosition");
    const QString _localPositionSetpointFactGroupName = QStringLiteral("localPositionSetpoint");
    const QString _estimatorStatusFactGroupName =    QStringLiteral("estimatorStatus");
    const QString _terrainFactGroupName =            QStringLiteral("terrain");
    const QString _hygrometerFactGroupName =         QStringLiteral("hygrometer");
    const QString _generatorFactGroupName =          QStringLiteral("generator");
    const QString _efiFactGroupName =                QStringLiteral("efi");
    const QString _rpmFactGroupName =                QStringLiteral("rpm");
    const QString _radioStatusFactGroupName =        QStringLiteral("radioStatus");

    VehicleFactGroup*               _vehicleFactGroup;
    VehicleGPSFactGroup*                _gpsFactGroup               = nullptr;
    VehicleGPS2FactGroup*               _gps2FactGroup              = nullptr;
    VehicleGPSAggregateFactGroup*       _gpsAggregateFactGroup      = nullptr;
    VehicleWindFactGroup*               _windFactGroup              = nullptr;
    VehicleVibrationFactGroup*          _vibrationFactGroup         = nullptr;
    VehicleTemperatureFactGroup*        _temperatureFactGroup       = nullptr;
    VehicleClockFactGroup*              _clockFactGroup             = nullptr;
    VehicleSetpointFactGroup*           _setpointFactGroup          = nullptr;
    VehicleDistanceSensorFactGroup*     _distanceSensorFactGroup    = nullptr;
    VehicleLocalPositionFactGroup*      _localPositionFactGroup     = nullptr;
    VehicleLocalPositionSetpointFactGroup* _localPositionSetpointFactGroup = nullptr;
    VehicleEstimatorStatusFactGroup*    _estimatorStatusFactGroup   = nullptr;
    VehicleHygrometerFactGroup*         _hygrometerFactGroup        = nullptr;
    VehicleGeneratorFactGroup*          _generatorFactGroup         = nullptr;
    VehicleEFIFactGroup*                _efiFactGroup               = nullptr;
    VehicleRPMFactGroup*                _rpmFactGroup               = nullptr;
    TerrainFactGroup*                   _terrainFactGroup           = nullptr;
    RadioStatusFactGroup*               _radioStatusFactGroup       = nullptr;

    // Live SERVO_OUTPUT_RAW values (microseconds). Indexed 0..15 -> SERVO1..SERVO16.
    QVector<int>                       _servoOutputRawValues = QVector<int>(16, -1);

    // Dynamic FactGroups
    BatteryFactGroupListModel*          _batteryFactGroupListModel  = nullptr;
    EscStatusFactGroupListModel*        _escStatusFactGroupListModel = nullptr;

    TerrainProtocolHandler* _terrainProtocolHandler = nullptr;

    MissionManager*                 _missionManager             = nullptr;
    /// 降落航线事务的**代次**。每次进 `startVtolLandingMission` 递增；两个一次性 lambda
    /// 各捕获自己的代次、回调首行比对 —— 目的是让**上一次遗留的残连接**失效，
    /// 而**不是**去 `disconnect` 它（那个写法会连带断开 `Vehicle.cc:248` / `:251`
    /// 两条既有连接，见 `.cc` 里那段 ⛔ 注释）。
    quint64 _vtolLandGen = 0;
    GeoFenceManager*                _geoFenceManager            = nullptr;
    RallyPointManager*              _rallyPointManager          = nullptr;
    VehicleLinkManager*             _vehicleLinkManager         = nullptr;
    FTPManager*                     _ftpManager                 = nullptr;
    InitialConnectStateMachine*     _initialConnectStateMachine = nullptr;
    Actuators*                      _actuators                  = nullptr;
    RemoteIDManager*                _remoteIDManager            = nullptr;
    DeviceStatusManager*            _deviceStatusManager        = nullptr;
    StandardModes*                  _standardModes              = nullptr;

    // All terrain query workflows (doSetHome, ROI, altAboveTerrain) live in the coordinator.
    TerrainQueryCoordinator*    _terrainQueryCoordinator = nullptr;

public:
    int32_t getMessageRate(uint8_t compId, uint16_t msgId);
    void setMessageRate(uint8_t compId, uint16_t msgId, int32_t rate);

signals:
    // Re-emitted from MessageIntervalManager so existing consumers keep working.
    void mavlinkMsgIntervalsChanged(uint8_t compid, uint16_t msgId, int32_t rate);

private:
    MessageIntervalManager* _messageIntervalManager = nullptr;

/*---------------------------------------------------------------------------*/
/*===========================================================================*/
/*                         ardupilotmega Dialect                             */
/*===========================================================================*/
public:
    Q_INVOKABLE void flashBootloader();

    /// Command vehicle to Enable/Disable Motor Interlock
    Q_INVOKABLE void motorInterlock(bool enable);

/*---------------------------------------------------------------------------*/
/*===========================================================================*/
/*                         CONTROL STATUS HANDLER                            */
/*===========================================================================*/
public:
    Q_INVOKABLE void startTimerRevertAllowTakeover();
    Q_INVOKABLE void requestOperatorControl(bool allowOverride, int requestTimeoutSecs = 0);

private:
    void _handleControlStatus(const mavlink_message_t& message);
    void _handleCommandRequestOperatorControl(const mavlink_command_long_t commandLong);
    static void _requestOperatorControlAckHandler(void* resultHandlerData, int compId, const mavlink_command_ack_t& ack, MavCmdResultFailureCode_t failureCode);

    Q_PROPERTY(uint8_t gcsMain                               READ gcsMain                               NOTIFY gcsControlStatusChanged)
    Q_PROPERTY(bool    gcsControlStatusFlags_SystemManager   READ gcsControlStatusFlags_SystemManager   NOTIFY gcsControlStatusChanged)
    Q_PROPERTY(bool    gcsControlStatusFlags_TakeoverAllowed READ gcsControlStatusFlags_TakeoverAllowed NOTIFY gcsControlStatusChanged)
    Q_PROPERTY(bool    firstControlStatusReceived            READ firstControlStatusReceived            NOTIFY gcsControlStatusChanged)
    Q_PROPERTY(int     operatorControlTakeoverTimeoutMsecs   READ operatorControlTakeoverTimeoutMsecs   CONSTANT)
    Q_PROPERTY(int     requestOperatorControlRemainingMsecs  READ requestOperatorControlRemainingMsecs  CONSTANT)
    Q_PROPERTY(bool    sendControlRequestAllowed             READ sendControlRequestAllowed             NOTIFY sendControlRequestAllowedChanged)

    uint8_t gcsMain() const { return _gcsMain; }
    bool    gcsControlStatusFlags_SystemManager() const { return _gcsControlStatusFlags_SystemManager; }
    bool    gcsControlStatusFlags_TakeoverAllowed() const { return _gcsControlStatusFlags_TakeoverAllowed; }
    bool    firstControlStatusReceived() const { return _firstControlStatusReceived; }
    int     operatorControlTakeoverTimeoutMsecs() const;
    int     requestOperatorControlRemainingMsecs() const { return _timerRequestOperatorControl.remainingTime(); }
    bool    sendControlRequestAllowed() const { return _sendControlRequestAllowed; }
    void    requestOperatorControlStartTimer(int requestTimeoutMsecs);

    uint8_t _gcsMain = 0;
    uint8_t _gcsControlStatusFlags = 0;
    bool    _gcsControlStatusFlags_SystemManager = 0;
    bool    _gcsControlStatusFlags_TakeoverAllowed = 0;
    bool    _firstControlStatusReceived = false;
    QTimer  _timerRevertAllowTakeover;
    QTimer  _timerRequestOperatorControl;
    bool    _sendControlRequestAllowed = true;

signals:
    void gcsControlStatusChanged();
    void requestOperatorControlReceived(int sysIdRequestingControl, int allowTakeover, int requestTimeoutSecs);
    void sendControlRequestAllowedChanged(bool sendControlRequestAllowed);

/*===========================================================================*/
/*                         STATUS TEXT HANDLER                               */
/*===========================================================================*/
private:
    Q_PROPERTY(bool    messageTypeNone    READ messageTypeNone    NOTIFY messageTypeChanged)
    Q_PROPERTY(bool    messageTypeNormal  READ messageTypeNormal  NOTIFY messageTypeChanged)
    Q_PROPERTY(bool    messageTypeWarning READ messageTypeWarning NOTIFY messageTypeChanged)
    Q_PROPERTY(bool    messageTypeError   READ messageTypeError   NOTIFY messageTypeChanged)
    Q_PROPERTY(int     messageCount       READ messageCount       NOTIFY messageCountChanged)
    Q_PROPERTY(QString formattedMessages  READ formattedMessages  NOTIFY formattedMessagesChanged)
    /// 机载告警（`STATUSTEXT`）的**结构化**列表，供 QML 消费（航线监控员设计文档 §6.1 路 B）。
    /// 元素为 `QVariantMap`：`{componentid:int, severity:int, text:QString, timestamp:QString}`
    /// （`timestamp` 是 ISO8601 **UTC** 字符串，定宽到毫秒）。
    /// ‼️ 与上一行的 `formattedMessages` **不是**一回事：那是个 `QString`，把所有历史消息
    ///    `prepend` 拼成一整串、severity 用内联宏 `<#E>`/`<#I>`/`<#N>` 编码
    ///    ⇒ **拿不到 `componentid`、也拿不到时间**。那是单机用法
    ///    （`VehicleMessageList.qml`）；监控员要**跨机聚合**，用的是本属性。
    /// ⚠️ 转发**数据**，而不是取消注释下面那行、把 `StatusTextHandler*` 交给 QML：本头文件
    ///    只**前向声明**了那个类，裸指针要过 MOC 对不完整类型的处理；而 QML 那边其实
    ///    一个字都不需要认识它。
    Q_PROPERTY(QVariantList statusTextMessages READ statusTextMessages NOTIFY statusTextMessagesChanged)

    // Q_PROPERTY(StatusTextHandler *statusTextHandler READ statusTextHandler NOTIFY statusTextHandlerChanged)

public:
    Q_INVOKABLE void resetAllMessages();
    Q_INVOKABLE void resetErrorLevelMessages();
    Q_INVOKABLE void clearMessages();

    bool messageTypeNone() const;
    bool messageTypeNormal() const;
    bool messageTypeWarning() const;
    bool messageTypeError() const;
    int messageCount() const;
    QString formattedMessages() const;
    QVariantList statusTextMessages() const;

    // StatusTextHandler* statusTextHandler() { return m_statusTextHandler; }

signals:
    void textMessageReceived(int sysid, int componentid, int severity, QString text, QString description);

    void messagesReceivedChanged();
    void messagesSentChanged();
    void messagesLostChanged();
    void messageTypeChanged();
    void messageCountChanged();
    void formattedMessagesChanged();
    void statusTextMessagesChanged();
    void newFormattedMessage(QString formattedMessage);

    // void statusTextHandlerChanged();

private slots:
    void _onStatusTextFromEvent(uint8_t compid, int severity, const QString &text, const QString &description);
    void _textMessageReceived(MAV_COMPONENT componentid, MAV_SEVERITY severity, QString text, QString description);
    void _errorMessageReceived(QString message);

private:
    void _createStatusTextHandler();

    StatusTextHandler *m_statusTextHandler = nullptr;

/*---------------------------------------------------------------------------*/
/*===========================================================================*/
/*                        Image Protocol Manager                             */
/*===========================================================================*/
private:
    Q_PROPERTY(uint flowImageIndex READ flowImageIndex NOTIFY flowImageIndexChanged)

public:
    uint32_t flowImageIndex() const;

signals:
    void flowImageIndexChanged();

private:
    void _createImageProtocolManager();
    void _createSigningController();

    ImageProtocolManager *_imageProtocolManager = nullptr;

/*---------------------------------------------------------------------------*/
/*===========================================================================*/
/*                         MAVLink Log Manager                               */
/*===========================================================================*/
private:
    Q_PROPERTY(MAVLinkLogManager *mavlinkLogManager READ mavlinkLogManager NOTIFY mavlinkLogManagerChanged)

public:
    MAVLinkLogManager *mavlinkLogManager() const;

signals:
    void mavlinkLogManagerChanged();

private:
    void _createMAVLinkLogManager();

    MAVLinkLogManager *_mavlinkLogManager = nullptr;

/*---------------------------------------------------------------------------*/
/*===========================================================================*/
/*                             Camera Manager                                */
/*===========================================================================*/
private:
    Q_MOC_INCLUDE("QGCCameraManager.h")
    Q_PROPERTY(QGCCameraManager *cameraManager READ cameraManager NOTIFY cameraManagerChanged)
    Q_PROPERTY(QVariantList staticCameraList READ staticCameraList CONSTANT)

public:
    QGCCameraManager *cameraManager() { return _cameraManager; }
    const QVariantList &staticCameraList() const;

signals:
    void cameraManagerChanged();

private:
    void _createCameraManager();

    QGCCameraManager *_cameraManager = nullptr;

/*---------------------------------------------------------------------------*/
/*===========================================================================*/
/*                          MAVLinkEventsManager                             */
/*===========================================================================*/
private:
    Q_MOC_INCLUDE("HealthAndArmingCheckReport.h")
    Q_PROPERTY(HealthAndArmingCheckReport* healthAndArmingCheckReport READ healthAndArmingCheckReport CONSTANT)

public:
    HealthAndArmingCheckReport* healthAndArmingCheckReport();

    void setEventsMetadata(uint8_t compid, const QString& metadataJsonFileName);

private:
    void _createMAVLinkEventManager();
    void _handleEventMessage(const mavlink_message_t& msg);
    bool _healthAndArmingChecksSupported(uint8_t compid);

    std::unique_ptr<MAVLinkEventManager> _eventManager;
};

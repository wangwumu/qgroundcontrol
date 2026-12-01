# ============================================================================
# Vehicle Module
# Core vehicle state management and MAVLink communication
# ============================================================================

target_sources(${CMAKE_PROJECT_NAME}
    PRIVATE
        Autotune.cpp
        Autotune.h
        DeviceRecordDecoder.cc
        DeviceRecordDecoder.h
        DeviceStatusManager.cc
        DeviceStatusManager.h
        FTPController.cc
        FTPController.h
        FTPManager.cc
        FTPManager.h
        InitialConnectStateMachine.cc
        InitialConnectStateMachine.h
        MavCommandQueue.cc
        MavCommandQueue.h
        MAVLinkLogManager.cc
        MAVLinkLogManager.h
        MessageIntervalManager.cc
        MessageIntervalManager.h
        MultiVehicleManager.cc
        MultiVehicleManager.h
        RemoteIDManager.cc
        RemoteIDManager.h
        RequestMessageCoordinator.cc
        RequestMessageCoordinator.h
        StandardModes.cc
        StandardModes.h
        TerrainProtocolHandler.cc
        TerrainProtocolHandler.h
        TerrainQueryCoordinator.cc
        TerrainQueryCoordinator.h
        TrajectoryPoints.cc
        TrajectoryPoints.h
        Vehicle.cc
        Vehicle.h
        VehicleLinkManager.cc
        VehicleLinkManager.h
        VehicleObjectAvoidance.cc
        VehicleObjectAvoidance.h
        VehicleSigningController.cc
        VehicleSigningController.h
        VehicleSupports.cc
        VehicleSupports.h
        VehicleTypes.h
)

# 设备静态目录（01 §5.4 的 device_catalog.json）：名称/分组/H-C 类别/位序的唯一来源。
# 由 dc 工具生成后拷入本仓；DeviceStatusManager 从 :/json/Vehicle/device_catalog.json 读取。
qt_add_resources(${CMAKE_PROJECT_NAME} json_vehicle_device_catalog
    PREFIX "/json/Vehicle"
    FILES device_catalog.json
)

target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

add_subdirectory(Actuators)
add_subdirectory(ComponentInformation)
add_subdirectory(FactGroups)
add_subdirectory(VehicleSetup)

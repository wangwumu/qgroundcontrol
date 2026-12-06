import QtQuick
import QtQuick.Layouts

import QGroundControl
import QGroundControl.Controls

GPSIndicator {
    // ‼️ 不要重新声明 `_activeVehicle`：基类已把它绑到可注入的 `vehicle` 上，
    //    派生类再声明一次会把注入值遮蔽掉（多机下又回到 activeVehicle）。
    property bool showIndicator: !_activeVehicle && _rtkConnected

    property bool   _rtkConnected:  QGroundControl.gpsRtk.connected.value
}

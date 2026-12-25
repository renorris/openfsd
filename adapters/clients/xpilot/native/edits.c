/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The changes to the client's screens, as our own text put beside short anchors in its files. They are
 * applied in memory, all or none (rcc.c). The first character of a state message from the glue is U+0001, the
 * second the phase: 0 offline, 1 connecting, 2 online, 3 reconnecting, 4 closed: the adapter has not said that it is ready,
 * or it stopped. In 4 the connect window does not open, and closes if it is open; asking again (disconnectFromNetwork)
 * brings either phase 0 or the sentence why not. */
#include "rcc.h"

#define MAIN "Resources/Views/MainWindow.qml"
#define CONN "Resources/Views/ConnectWindow.qml"
#define TOOL "Resources/Components/Toolbar.qml"
#define FIELD "Resources/Controls/CustomTextField.qml"
#define SETW "Resources/Views/SettingsWindow.qml"
#define SETN "Resources/Views/Settings/SettingsNetwork.qml"
#define RADIO "Resources/Components/RadioStack.qml"

const ui_edit UI_EDITS[] = {
    /* ---- the main window ---- */
    {MAIN, "title: \"xPilot\"", NULL, ED_REPLACE, "title: \"xPilot - @NET@\""},
    {MAIN, "property bool towerviewConnection: false", NULL, ED_AFTER,
     "\n    property string openfsdState: \"Starting\""
     "\n    property int openfsdPhase: 4"
     "\n    property bool openfsdVoiceTold: false\n"},
    {MAIN, "id: toolbarContainer", NULL, ED_AFTER,
     "\n            Text {"
     "\n                anchors.left: parent.left"
     "\n                anchors.right: parent.right"
     "\n                anchors.bottom: parent.bottom"
     "\n                anchors.leftMargin: 12"
     "\n                anchors.rightMargin: 12"
     "\n                anchors.bottomMargin: 6"
     "\n                text: \"@NET@: \" + mainWindow.openfsdState"
     "\n                textFormat: Text.PlainText"
     "\n                elide: Text.ElideRight"
     "\n                font.pixelSize: 12"
     "\n                renderType: Text.NativeRendering"
     "\n                Component.onCompleted: networkManager.disconnectFromNetwork()"
     "\n                color: mainWindow.openfsdPhase === 2 ? \"#8fd694\" : mainWindow.openfsdPhase === 0 ? \"#b9c2c7\" : \"#f0c674\""
     "\n            }"},
    {MAIN, "function onServerMessageReceived(message) {", NULL, ED_AFTER,
     "\n            if (message.charCodeAt(0) === 1) {"
     "\n                mainWindow.openfsdPhase = message.charCodeAt(1) - 48"
     "\n                mainWindow.openfsdState = message.substring(2)"
     "\n                return"
     "\n            }"},
    {MAIN, "function createCslDownloadWindow() {", NULL, ED_AFTER,
     "\n        appendMessage(\"To install aircraft models, start xPilot by itself (not from the openfsd app) and enter .downloadcsl there.\", Enum.MessageType.Error)"
     "\n        return"},
    {MAIN, "message.linkify()", NULL, ED_REPLACE,
     "String(message).replace(/&/g, \"&amp;\").replace(/</g, \"&lt;\").replace(/>/g, \"&gt;\").linkify()"},
    {MAIN, "Name: ${name}", NULL, ED_REPLACE,
     "Name: ${name.replace(/&/g, \"&amp;\").replace(/</g, \"&lt;\").replace(/>/g, \"&gt;\")}"},
    {MAIN, "MicrophoneCalibrated = false", NULL, ED_REPLACE, "MicrophoneCalibrated = true"},

    /* ---- the connect window ---- */
    {CONN, "height: 200", NULL, ED_REPLACE, "height: 240"},
    {CONN, "id: popup", NULL, ED_AFTER, "\n    property int openfsdPhase: mainWindow.openfsdPhase"
     "\n    onOpenfsdPhaseChanged: if (openfsdPhase === 4) close()"
     "\n    onOpened: txtCallsign.openfsdFocus()"},
    {CONN, "rows: 4", NULL, ED_REPLACE,
     "rows: 5"
     "\n        Keys.onReturnPressed: openfsdConnect.clicked(null)"
     "\n        Keys.onEnterPressed: openfsdConnect.clicked(null)"
     "\n"
     "\n        Text {"
     "\n            Layout.row: 0"
     "\n            Layout.column: 0"
     "\n            Layout.columnSpan: 3"
     "\n            Layout.fillWidth: true"
     "\n            Layout.preferredHeight: 26"
     "\n            verticalAlignment: Text.AlignTop"
     "\n            text: \"@NET@  \\u00b7  @NAME@ (@CID@)\""
     "\n            textFormat: Text.PlainText"
     "\n            elide: Text.ElideRight"
     "\n            font.pixelSize: 13"
     "\n            color: \"#555555\""
     "\n            renderType: Text.NativeRendering"
     "\n            ToolTip {"
     "\n                visible: openfsdWho.containsMouse"
     "\n                text: \"Change in the openfsd app\""
     "\n                delay: 400"
     "\n                x: parent.width - width"
     "\n                y: -4"
     "\n            }"
     "\n            MouseArea {"
     "\n                id: openfsdWho"
     "\n                anchors.fill: parent"
     "\n                hoverEnabled: true"
     "\n            }"
     "\n        }"},
    {CONN, "text: \"Connect to VATSIM\"", NULL, ED_REPLACE, "text: \"Connect\""},
    {CONN, "id: blueButton", "MouseArea {", ED_AFTER, "\n                    id: openfsdConnect"},
    {FIELD, "property bool initializing: true", NULL, ED_AFTER,
     "\n\n    function openfsdFocus() {"
     "\n        textField.forceActiveFocus()"
     "\n        textField.selectAll()"
     "\n    }"},

    /* ---- the toolbar ---- */
    {TOOL, "\"Disconnect\" : \"Connect\"", NULL, ED_REPLACE,
     "\"Disconnect\" : mainWindow.openfsdPhase === 1 ? \"Cancel\" : \"Connect\""},
    {TOOL, "id: btnConnectMouseArea", "if(networkConnected) {", ED_BEFORE,
     "if(mainWindow.openfsdPhase === 4) {"
     "\n                        networkManager.disconnectFromNetwork()"
     "\n                        if(mainWindow.openfsdPhase === 4) return"
     "\n                    }"
     "\n                    if(mainWindow.openfsdPhase === 1) {"
     "\n                        networkManager.disconnectFromNetwork()"
     "\n                        return"
     "\n                    }"
     "\n                    "},
    {TOOL, "id: btnFlightPlan\r\n", NULL, ED_AFTER, "            visible: false\r\n"},

    /* ---- the radios: there is no voice to route or to transmit ---- */
    {RADIO, "function onPttPressed() {", NULL, ED_AFTER,
     "\n            if (networkConnected && !mainWindow.openfsdVoiceTold) {"
     "\n                mainWindow.openfsdVoiceTold = true"
     "\n                appendMessage(\"Voice is not available on this network. Please use text.\", Enum.MessageType.Error)"
     "\n            }"
     "\n            return"},
    {RADIO, "id: com1Rx", "TransparentButton {", ED_AFTER, "\n            visible: false"},
    {RADIO, "id: com2Rx", "TransparentButton {", ED_AFTER, "\n            visible: false"},

    /* ---- the settings ---- */
    {SETW, "audio.settingsWindowOpened()", NULL, ED_REPLACE, ""},
    {SETW, "text: \"Audio\"", NULL, ED_AFTER, "\n                visible: false\n                height: 0"},
    {SETN, "spacing: 10", NULL, ED_AFTER,
     "\n"
     "\n        Repeater {"
     "\n            model: [[\"Network\", \"@NET@\"], [\"Name\", \"@NAME@\"], [\"CID\", \"@CID@\"]]"
     "\n            Column {"
     "\n                spacing: 3"
     "\n                Text { text: modelData[0]; color: \"#555555\"; font.pixelSize: 13; renderType: Text.NativeRendering }"
     "\n                Text { text: modelData[1]; textFormat: Text.PlainText; color: \"#000000\"; font.pixelSize: 13; renderType: Text.NativeRendering }"
     "\n            }"
     "\n        }"
     "\n        Text {"
     "\n            Layout.preferredWidth: 480"
     "\n            Layout.topMargin: 10"
     "\n            text: \"Change these in the openfsd app. Settings you change here apply to sessions started from it; xPilot started by itself keeps its own.\""
     "\n            wrapMode: Text.Wrap"
     "\n            color: \"#555555\""
     "\n            font.pixelSize: 13"
     "\n            renderType: Text.NativeRendering"
     "\n        }"},
    {SETN, "id: vatsimId", NULL, ED_AFTER, "\n            visible: false"},
    {SETN, "id: vatsimPassword", NULL, ED_AFTER, "\n            visible: false"},
    {SETN, "id: realName", NULL, ED_AFTER, "\n            visible: false"},
    {SETN, "id: homeAirport", NULL, ED_AFTER, "\n            visible: false"},
    {SETN, "id: networkServerList", NULL, ED_AFTER, "\n            visible: false"},
};
const size_t UI_NEDITS = sizeof UI_EDITS / sizeof UI_EDITS[0];

/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The changes to the client's screens, as our own text put beside short anchors in its files. They are
 * applied in memory, all or none (rcc.c). The first character of a state message from the glue is U+0001, the
 * second the phase: 0 offline, 1 connecting, 2 online, 3 reconnecting, 4 closed: the adapter has not said that it is ready,
 * or it stopped. In 4 the connect window does not open, and closes if it is open; asking again (disconnectFromNetwork)
 * brings either phase 0 or the sentence why not.
 * What a person reads there is in locale/: @WORDS@ in capitals stand for it (UI_WORDS, and rcc.h).
 *
 * A message that begins with U+0002 is about voice: '1' or '0' for whether this network has it, a digit for the radios that
 * transmit (1 COM1, 2 COM2), '1' or '0' for whether the sound page is of use, and a text for the state line. Without voice
 * none comes, and the client looks as it does on a network without voice: no sound page, no switches beside the radios. */
#include "rcc.h"
#include "text/adapters.h"
#include "text/xpilot.h"

#define MAIN "Resources/Views/MainWindow.qml"
#define CONN "Resources/Views/ConnectWindow.qml"
#define TOOL "Resources/Components/Toolbar.qml"
#define FIELD "Resources/Controls/CustomTextField.qml"
#define SETW "Resources/Views/SettingsWindow.qml"
#define SETA "Resources/Views/Settings/SettingsAudio.qml"
#define SETN "Resources/Views/Settings/SettingsNetwork.qml"
#define RADIO "Resources/Components/RadioStack.qml"

const ui_word UI_WORDS[] = {
    {"@STARTING@", TR(xpilot_state_starting)},
    {"@MODELS@", TR(xpilot_message_models)},
    {"@CHANGE@", TR(adapters_account_change)},
    {"@CONNECT@", TR(xpilot_window_connect)},
    {"@CANCEL@", TR(xpilot_window_cancel)},
    {"@NOVOICE@", TR(xpilot_message_no_voice)},
    {"@LNET@", TR(xpilot_window_network)},
    {"@LNAME@", TR(xpilot_window_name)},
    {"@LCID@", TR(xpilot_window_cid)},
    {"@SETTINGS@", TR(xpilot_window_settings)},
};
const size_t UI_NWORDS = sizeof UI_WORDS / sizeof UI_WORDS[0];

const ui_edit UI_EDITS[] = {
    /* ---- the main window ---- */
    {MAIN, "title: \"xPilot\"", NULL, ED_REPLACE, "title: \"xPilot - @NET@\""},
    {MAIN, "property bool towerviewConnection: false", NULL, ED_AFTER,
     "\n    property string openfsdState: \"@STARTING@\""
     "\n    property int openfsdPhase: 4"
     "\n    property bool openfsdVoice: false"
     "\n    property int openfsdTx: 0"
     "\n    property bool openfsdSound: false"
     "\n    property string openfsdVoiceText: \"\""
     "\n    property bool openfsdVoiceTold: false\n"},
    {MAIN, "id: toolbarContainer", NULL, ED_AFTER,
     "\n            Text {"
     "\n                anchors.left: parent.left"
     "\n                anchors.right: parent.right"
     "\n                anchors.bottom: parent.bottom"
     "\n                anchors.leftMargin: 12"
     "\n                anchors.rightMargin: 12"
     "\n                anchors.bottomMargin: 6"
     "\n                text: \"@NET@: \" + mainWindow.openfsdState + (mainWindow.openfsdVoiceText !== \"\" ? \"  \\u00b7  \" + mainWindow.openfsdVoiceText : \"\")"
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
     "\n            }"
     "\n            if (message.charCodeAt(0) === 2) {"
     "\n                mainWindow.openfsdVoice = message.charAt(1) === \"1\""
     "\n                mainWindow.openfsdTx = message.charCodeAt(2) - 48"
     "\n                mainWindow.openfsdSound = message.charAt(3) === \"1\""
     "\n                mainWindow.openfsdVoiceText = message.substring(4)"
     "\n                return"
     "\n            }"},
    {MAIN, "function createCslDownloadWindow() {", NULL, ED_AFTER,
     "\n        appendMessage(\"@MODELS@\", Enum.MessageType.Error)"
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
     "\n                text: \"@CHANGE@\""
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
    {CONN, "text: \"Connect to VATSIM\"", NULL, ED_REPLACE, "text: \"@CONNECT@\""},
    {CONN, "id: blueButton", "MouseArea {", ED_AFTER, "\n                    id: openfsdConnect"},
    {FIELD, "property bool initializing: true", NULL, ED_AFTER,
     "\n\n    function openfsdFocus() {"
     "\n        textField.forceActiveFocus()"
     "\n        textField.selectAll()"
     "\n    }"},

    /* ---- the toolbar ---- */
    {TOOL, "\"Disconnect\" : \"Connect\"", NULL, ED_REPLACE,
     "\"Disconnect\" : mainWindow.openfsdPhase === 1 ? \"@CANCEL@\" : \"Connect\""},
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

    /* ---- the radios: TX is lit while the own voice really goes out, not when the key is down ---- */
    {RADIO, "function onPttPressed() {", NULL, ED_AFTER,
     "\n            if (networkConnected && !mainWindow.openfsdVoice && !mainWindow.openfsdVoiceTold) {"
     "\n                mainWindow.openfsdVoiceTold = true"
     "\n                appendMessage(\"@NOVOICE@\", Enum.MessageType.Error)"
     "\n            }"
     "\n            return"},
    {RADIO, "networkConnected && isCom1Tx", NULL, ED_REPLACE, "networkConnected && (mainWindow.openfsdTx & 1) !== 0"},
    {RADIO, "networkConnected && isCom2Tx", NULL, ED_REPLACE, "networkConnected && (mainWindow.openfsdTx & 2) !== 0"},
    {RADIO, "id: com1Rx", "TransparentButton {", ED_AFTER, "\n            visible: mainWindow.openfsdSound"},
    {RADIO, "id: com2Rx", "TransparentButton {", ED_AFTER, "\n            visible: mainWindow.openfsdSound"},

    /* ---- the settings ---- */
    {SETW, "audio.settingsWindowOpened()", NULL, ED_REPLACE, ""},
    /* Its height is reset, not set, when it is shown: the bar centres an entry that has a height of its own, at the top. */
    {SETW, "text: \"Audio\"", NULL, ED_AFTER, "\n                visible: mainWindow.openfsdSound"
     "\n                height: mainWindow.openfsdSound ? undefined : 0"},
    /* The microphone is open while this page is in front, for its meter, and not for the whole window. */
    {SETA, "property bool inputDeviceChanged: false", NULL, ED_AFTER,
     "\n    onVisibleChanged: if (visible && mainWindow.openfsdSound) audio.settingsWindowOpened(); else audio.settingsWindowClosed()"},
    {SETA, "id: switchSplitComChannels", NULL, ED_AFTER, "\n                    visible: false"}, /* the voices are not in stereo */
    {SETN, "spacing: 10", NULL, ED_AFTER,
     "\n"
     "\n        Repeater {"
     "\n            model: [[\"@LNET@\", \"@NET@\"], [\"@LNAME@\", \"@NAME@\"], [\"@LCID@\", \"@CID@\"]]"
     "\n            Column {"
     "\n                spacing: 3"
     "\n                Text { text: modelData[0]; color: \"#555555\"; font.pixelSize: 13; renderType: Text.NativeRendering }"
     "\n                Text { text: modelData[1]; textFormat: Text.PlainText; color: \"#000000\"; font.pixelSize: 13; renderType: Text.NativeRendering }"
     "\n            }"
     "\n        }"
     "\n        Text {"
     "\n            Layout.preferredWidth: 480"
     "\n            Layout.topMargin: 10"
     "\n            text: \"@SETTINGS@\""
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

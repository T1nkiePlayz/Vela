import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Dialogs
import QtQuick.Window

ApplicationWindow {
    id: window

    property string appearanceMode: "system"
    property string pendingAccountRemovalId: ""
    readonly property bool darkMode: appearanceMode === "mocha"
                                           || (appearanceMode === "system"
                                               && systemPalette.window.hslLightness < 0.5)
    readonly property color ink: darkMode ? "#cdd6f4" : (appearanceMode === "system" ? systemPalette.text : "#20212a")
    readonly property color secondaryText: darkMode ? "#bac2de" : "#42424d"
    readonly property color muted: darkMode ? "#a6adc8" : (appearanceMode === "system" ? systemPalette.mid : "#858591")
    readonly property color line: darkMode ? "#45475a" : (appearanceMode === "system" ? systemPalette.midlight : "#ececf1")
    readonly property color accent: darkMode ? "#cba6f7" : "#7057d9"
    readonly property color accentSoft: darkMode ? "#313244" : "#f0edff"
    readonly property color surface: darkMode ? "#1e1e2e" : (appearanceMode === "system" ? systemPalette.window : "#ffffff")
    readonly property color sidebarSurface: darkMode ? "#181825" : (appearanceMode === "system" ? systemPalette.base : "#fafafd")
    readonly property color inputSurface: darkMode ? "#313244" : (appearanceMode === "system" ? systemPalette.alternateBase : "#f6f6f9")
    readonly property color hoverSurface: darkMode ? "#313244" : (appearanceMode === "system" ? systemPalette.alternateBase : "#fafafd")

    readonly property var selected: mailbox.selectedMessage
    readonly property string selectedBody: selected.fullBodyLoaded
                                           ? selected.fullBody
                                           : (selected.body || "")

    width: 1440
    height: 920
    minimumWidth: 1020
    minimumHeight: 680
    visible: true
    title: "Vela"
    onClosing: function (close) {
        if (tray.closeToTray && tray.available) {
            close.accepted = false
            window.hide()
            window.releaseResources()
            tray.trimMemory()
        }
    }
    color: surface
    font.family: "Adwaita Sans"
    font.pixelSize: 13

    SystemPalette {
        id: systemPalette
        colorGroup: SystemPalette.Active
    }

    function folderTitle(folder) {
        switch (folder) {
        case "inbox": return "Inbox"
        case "starred": return "Starred"
        case "sent": return "Sent"
        case "drafts": return "Drafts"
        case "all": return "All mail"
        case "snoozed": return "Snoozed"
        case "archive": return "Archive"
        case "trash": return "Trash"
        case "junk": return "Junk"
        default: return "Inbox"
        }
    }

    function gmailAuthorizationLabel(status) {
        switch (status) {
        case "authorized": return "Gmail authorization is stored in the desktop keyring; sync is ready."
        case "authorizing": return "Waiting for Google account verification…"
        case "checking": return "Checking authorization in the desktop keyring…"
        case "not-authorized": return "Not authorized; authorize Gmail to enable sync."
        case "unavailable": return "The desktop keyring could not be checked; authorization status is unknown."
        default: return "Authorization status has not been checked."
        }
    }

    Shortcut {
        sequence: "Ctrl+N"
        onActivated: composeDialog.open()
    }

    Shortcut {
        sequence: "Ctrl+K"
        onActivated: searchField.forceActiveFocus()
    }

    RowLayout {
        anchors.fill: parent
        spacing: 0

        Rectangle {
            Layout.preferredWidth: 238
            Layout.fillHeight: true
            color: sidebarSurface

            ColumnLayout {
                anchors.fill: parent
                anchors.leftMargin: 20
                anchors.rightMargin: 16
                spacing: 0

                RowLayout {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 76
                    spacing: 11

                    Rectangle {
                        width: 34
                        height: 34
                        radius: 11
                        color: accent

                        Text {
                            anchors.centerIn: parent
                            text: "v"
                            color: "white"
                            font.pixelSize: 22
                            font.weight: Font.DemiBold
                        }
                    }

                    Text {
                        text: "vela"
                        color: ink
                        font.pixelSize: 22
                        font.weight: Font.DemiBold
                        font.letterSpacing: -0.8
                    }

                    Item { Layout.fillWidth: true }
                }

                Button {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 44
                    text: "  ＋    Compose"
                    font.pixelSize: 13
                    font.weight: Font.DemiBold
                    palette.buttonText: "white"
                    background: Rectangle {
                        radius: 12
                        color: parent.down ? (darkMode ? "#b4befe" : "#6047c8") : accent
                    }
                    onClicked: composeDialog.open()
                }

                Item { Layout.preferredHeight: 25 }

                Text {
                    Layout.leftMargin: 10
                    text: "MAIL"
                    color: muted
                    font.pixelSize: 10
                    font.weight: Font.Bold
                    font.letterSpacing: 1.5
                }

                Item { Layout.preferredHeight: 9 }

                Repeater {
                    model: [
                        { key: "inbox", label: "Inbox", icon: "▣" },
                        { key: "starred", label: "Starred", icon: "☆" },
                        { key: "snoozed", label: "Snoozed", icon: "☾" },
                        { key: "sent", label: "Sent", icon: "↗" },
                        { key: "drafts", label: "Drafts", icon: "▤" },
                        { key: "archive", label: "Archive", icon: "▥" },
                        { key: "trash", label: "Trash", icon: "✕" },
                        { key: "junk", label: "Junk", icon: "⚠" },
                        { key: "all", label: "All mail", icon: "▱" }
                    ]

                    delegate: ItemDelegate {
                        required property var modelData
                        Layout.fillWidth: true
                        Layout.preferredHeight: 40
                        highlighted: mailbox.folder === modelData.key
                        leftPadding: 11
                        rightPadding: 11

                        background: Rectangle {
                            radius: 10
                            color: parent.highlighted ? accentSoft : (parent.hovered ? hoverSurface : "transparent")
                        }

                        contentItem: RowLayout {
                            spacing: 12

                            Text {
                                text: modelData.icon
                                color: highlighted ? accent : muted
                                font.pixelSize: 16
                                Layout.preferredWidth: 19
                                horizontalAlignment: Text.AlignHCenter
                            }

                            Text {
                                text: modelData.label
                                color: highlighted ? accent : secondaryText
                                font.pixelSize: 13
                                font.weight: highlighted ? Font.DemiBold : Font.Normal
                                Layout.fillWidth: true
                            }

                            Text {
                                visible: mailbox.unreadForFolder(modelData.key) > 0
                                text: mailbox.unreadForFolder(modelData.key)
                                color: highlighted ? accent : muted
                                font.pixelSize: 11
                                font.weight: Font.DemiBold
                            }
                        }

                        onClicked: mailbox.setFolder(modelData.key)
                    }
                }

                Item { Layout.preferredHeight: 28 }

                RowLayout {
                    Layout.fillWidth: true
                    Layout.leftMargin: 10
                    Text {
                        text: "ACCOUNTS"
                        color: muted
                        font.pixelSize: 10
                        font.weight: Font.Bold
                        font.letterSpacing: 1.5
                        Layout.fillWidth: true
                    }
                    ToolButton {
                        text: "+"
                        implicitWidth: 28
                        implicitHeight: 28
                        font.pixelSize: 18
                        palette.buttonText: muted
                        Accessible.name: "Manage accounts"
                        ToolTip.visible: hovered
                        ToolTip.text: "Manage accounts"
                        onClicked: accountDialog.open()
                    }
                }

                Item { Layout.preferredHeight: 11 }

                Repeater {
                    model: accountManager.accounts

                    delegate: RowLayout {
                        required property var modelData
                        Layout.fillWidth: true
                        Layout.preferredHeight: 47
                        spacing: 10

                        Rectangle {
                            width: 30
                            height: 30
                            radius: 10
                            color: modelData.provider === "gmail" ? "#edb990" : "#8bb7a5"

                            Text {
                                anchors.centerIn: parent
                                text: modelData.provider === "gmail" ? "G" : "P"
                                color: "white"
                                font.pixelSize: 12
                                font.weight: Font.DemiBold
                            }
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2
                            Text {
                                text: modelData.displayName || modelData.email
                                color: secondaryText
                                font.pixelSize: 12
                                font.weight: Font.Medium
                                elide: Text.ElideRight
                                Layout.fillWidth: true
                            }
                            Text {
                                text: (modelData.provider === "gmail" ? "Gmail" : "PurelyMail")
                                      + (modelData.provider === "purelymail"
                                         ? " · " + modelData.fromIdentities.length + " sender identities"
                                         : "")
                                color: muted
                                font.pixelSize: 10
                                elide: Text.ElideRight
                                Layout.fillWidth: true
                            }
                        }

                        Rectangle {
                            width: 7
                            height: 7
                            radius: 4
                            color: modelData.authorized ? "#a6e3a1" : muted
                        }
                    }
                }

                Text {
                    visible: accountManager.accounts.length === 0
                    Layout.leftMargin: 10
                    text: "No accounts configured"
                    color: muted
                    font.pixelSize: 11
                }

                Item { Layout.fillHeight: true }

                Button {
                    Layout.fillWidth: true
                    flat: true
                    text: "⚙   Settings"
                    palette.buttonText: muted
                    onClicked: settingsDialog.open()
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 86
                    Layout.bottomMargin: 14
                    radius: 13
                    color: darkMode ? "#313244" : "#f1effb"

                    ColumnLayout {
                        anchors.fill: parent
                        anchors.margins: 12
                        spacing: 5

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 7
                            Rectangle {
                                width: 7
                                height: 7
                                radius: 4
                                color: "#9b87ed"
                            }
                            Text {
                                text: "Local preview"
                                color: darkMode ? "#cba6f7" : "#53458f"
                                font.pixelSize: 11
                                font.weight: Font.DemiBold
                            }
                        }
                        Text {
                            text: "Mail sync runs every minute while Vela is open. Preview messages are removed after adding an account."
                            color: muted
                            font.pixelSize: 10
                            wrapMode: Text.WordWrap
                            Layout.fillWidth: true
                        }
                    }
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            color: surface

            ColumnLayout {
                anchors.fill: parent
                spacing: 0

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 72
                    color: surface

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 25
                        anchors.rightMargin: 25
                        spacing: 14

                        Rectangle {
                            Layout.preferredWidth: 310
                            Layout.preferredHeight: 38
                            radius: 11
                            color: inputSurface
                            border.width: searchField.activeFocus ? 1 : 0
                            border.color: darkMode ? "#585b70" : "#cfc6f4"

                            RowLayout {
                                anchors.fill: parent
                                anchors.leftMargin: 12
                                anchors.rightMargin: 10
                                spacing: 8
                                Text { text: "⌕"; color: muted; font.pixelSize: 19 }
                                TextField {
                                    id: searchField
                                    placeholderText: "Search messages"
                                    background: null
                                    color: ink
                                    placeholderTextColor: muted
                                    font.pixelSize: 12
                                    Layout.fillWidth: true
                                    onTextChanged: mailbox.setSearchText(text)
                                }
                                Text {
                                    text: "Ctrl K"
                                    color: muted
                                    font.pixelSize: 10
                                }
                            }
                        }

                        Item { Layout.fillWidth: true }

                        Text {
                            text: syncManager.status
                            color: muted
                            font.pixelSize: 11
                            elide: Text.ElideRight
                            Layout.maximumWidth: 250
                        }

                        Button {
                            text: syncManager.busy ? "Syncing…" : "Sync now"
                            enabled: !syncManager.busy && accountManager.accounts.length > 0
                            Accessible.name: "Synchronize mail now"
                            onClicked: syncManager.syncNow()
                        }

                        ToolButton {
                            text: "◐"
                            font.pixelSize: 16
                            palette.buttonText: muted
                            Accessible.name: "Appearance"
                            ToolTip.visible: hovered
                            ToolTip.text: "Appearance"
                            onClicked: appearanceMenu.open()

                            Menu {
                                id: appearanceMenu
                                MenuItem {
                                    text: "Use system theme"
                                    checkable: true
                                    checked: appearanceMode === "system"
                                    onTriggered: appearanceMode = "system"
                                }
                                MenuItem {
                                    text: "Light"
                                    checkable: true
                                    checked: appearanceMode === "light"
                                    onTriggered: appearanceMode = "light"
                                }
                                MenuItem {
                                    text: "Catppuccin Mocha"
                                    checkable: true
                                    checked: appearanceMode === "mocha"
                                    onTriggered: appearanceMode = "mocha"
                                }
                            }
                        }

                        Rectangle {
                            width: 31
                            height: 31
                            radius: 11
                            color: "#e7d0bc"
                            Text {
                                anchors.centerIn: parent
                                text: "A"
                                color: "#805f48"
                                font.pixelSize: 12
                                font.weight: Font.DemiBold
                            }
                        }
                    }

                    Rectangle {
                        anchors.bottom: parent.bottom
                        width: parent.width
                        height: 1
                        color: line
                    }
                }

                RowLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    spacing: 0

                    Rectangle {
                        Layout.preferredWidth: 380
                        Layout.fillHeight: true
                        color: surface

                        ColumnLayout {
                            anchors.fill: parent
                            spacing: 0

                            RowLayout {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 82
                                Layout.leftMargin: 23
                                Layout.rightMargin: 22
                                spacing: 8

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 4
                                    Text {
                                        text: folderTitle(mailbox.folder)
                                        color: ink
                                        font.pixelSize: 21
                                        font.weight: Font.DemiBold
                                        font.letterSpacing: -0.5
                                    }
                                    Text {
                                        text: mailbox.visibleCount + (mailbox.visibleCount === 1 ? " message" : " messages")
                                        color: muted
                                        font.pixelSize: 11
                                    }
                                }

                                Button {
                                    text: "⋯"
                                    flat: true
                                    font.pixelSize: 20
                                    implicitWidth: 34
                                    implicitHeight: 34
                                    palette.buttonText: muted
                                }
                            }

                            Rectangle { Layout.fillWidth: true; height: 1; color: line }

                            ListView {
                                id: messageList
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                clip: true
                                model: mailbox
                                spacing: 2
                                boundsBehavior: Flickable.StopAtBounds

                                ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                                delegate: ItemDelegate {
                                    id: messageDelegate
                                    required property string messageId
                                    required property string sender
                                    required property string address
                                    required property string initials
                                    required property string subject
                                    required property string preview
                                    required property string time
                                    required property string avatarColor
                                    required property bool unread
                                    required property bool starred
                                    required property int threadCount
                                    required property string threadKey

                                    width: messageList.width
                                    height: 103
                                    leftPadding: 22
                                    rightPadding: 18
                                    highlighted: selected.threadKey === threadKey

                                    background: Rectangle {
                                        anchors.fill: parent
                                        anchors.leftMargin: 10
                                        anchors.rightMargin: 10
                                        anchors.topMargin: 2
                                        anchors.bottomMargin: 2
                                        radius: 11
                                        color: messageDelegate.highlighted ? accentSoft : (messageDelegate.hovered ? hoverSurface : "transparent")
                                    }

                                    contentItem: RowLayout {
                                        spacing: 11

                                        Rectangle {
                                            Layout.alignment: Qt.AlignTop
                                            Layout.topMargin: 8
                                            width: 36
                                            height: 36
                                            radius: 13
                                            color: avatarColor
                                            Text {
                                                anchors.centerIn: parent
                                                text: initials
                                                color: "white"
                                                font.pixelSize: 11
                                                font.weight: Font.DemiBold
                                            }
                                        }

                                        ColumnLayout {
                                            Layout.fillWidth: true
                                            Layout.alignment: Qt.AlignTop
                                            Layout.topMargin: 7
                                            spacing: 5

                                            RowLayout {
                                                Layout.fillWidth: true
                                                spacing: 5
                                                Text {
                                                    text: sender
                                                    color: unread ? ink : secondaryText
                                                    font.pixelSize: 12
                                                    font.weight: unread ? Font.DemiBold : Font.Medium
                                                    elide: Text.ElideRight
                                                    Layout.fillWidth: true
                                                }
                                                Rectangle {
                                                    visible: threadCount > 1
                                                    implicitWidth: countLabel.implicitWidth + 10
                                                    implicitHeight: 15
                                                    radius: 7
                                                    color: accentSoft
                                                    Text {
                                                        id: countLabel
                                                        anchors.centerIn: parent
                                                        text: threadCount
                                                        color: accent
                                                        font.pixelSize: 9
                                                        font.weight: Font.DemiBold
                                                    }
                                                }
                                                Text {
                                                    text: time
                                                    color: muted
                                                    font.pixelSize: 10
                                                }
                                            }

                                            Text {
                                                text: subject
                                                color: unread ? ink : secondaryText
                                                font.pixelSize: 11
                                                font.weight: unread ? Font.DemiBold : Font.Medium
                                                elide: Text.ElideRight
                                                Layout.fillWidth: true
                                            }

                                            Text {
                                                text: preview
                                                color: muted
                                                font.pixelSize: 10
                                                lineHeight: 1.3
                                                wrapMode: Text.Wrap
                                                maximumLineCount: 2
                                                elide: Text.ElideRight
                                                Layout.fillWidth: true
                                            }
                                        }

                                        Button {
                                            Layout.alignment: Qt.AlignTop
                                            Layout.topMargin: 1
                                            implicitWidth: 24
                                            implicitHeight: 24
                                            padding: 0
                                            flat: true
                                            text: starred ? "★" : "☆"
                                            font.pixelSize: 15
                                            palette.buttonText: starred ? (darkMode ? "#f9e2af" : "#d7a646") : muted
                                            onClicked: mailbox.toggleStar(messageId)
                                        }
                                    }

                                    onClicked: mailbox.openMessage(messageId)
                                }

                                Text {
                                    anchors.centerIn: parent
                                    visible: messageList.count === 0
                                    text: searchField.text.length > 0 ? "No messages match your search" : "Nothing here yet"
                                    color: muted
                                    font.pixelSize: 12
                                }
                            }
                        }

                        Rectangle {
                            anchors.right: parent.right
                            width: 1
                            height: parent.height
                            color: line
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        color: surface

                        ColumnLayout {
                            visible: selected.messageId !== undefined
                            anchors.fill: parent
                            anchors.leftMargin: 34
                            anchors.rightMargin: 34
                            spacing: 0

                            RowLayout {
                                Layout.fillWidth: true
                                Layout.preferredHeight: 66
                                spacing: 7

                                Text {
                                    text: "INBOX"
                                    color: accent
                                    font.pixelSize: 10
                                    font.weight: Font.Bold
                                    font.letterSpacing: 1
                                }
                                Text { text: "·"; color: muted }
                                Text {
                                    text: "Today"
                                    color: muted
                                    font.pixelSize: 11
                                }
                                Item { Layout.fillWidth: true }
                                ToolButton {
                                    visible: selected.messageFolder === "drafts"
                                    text: "✎ Edit draft"
                                    palette.buttonText: accent
                                    onClicked: openDraft(selected.messageId)
                                }
                                ToolButton {
                                    visible: selected.messageFolder === "drafts"
                                    text: "Discard"
                                    palette.buttonText: muted
                                    onClicked: mailbox.deleteDraft(selected.messageId)
                                }
                                ToolButton {
                                    text: "↶"
                                    font.pixelSize: 19
                                    palette.buttonText: muted
                                    ToolTip.visible: hovered
                                    ToolTip.text: "Reply"
                                }
                                ToolButton {
                                    text: "⋯"
                                    font.pixelSize: 19
                                    palette.buttonText: muted
                                    ToolTip.visible: hovered
                                    ToolTip.text: "More actions"
                                }
                            }

                            Rectangle { Layout.fillWidth: true; height: 1; color: line }
                            Item { Layout.preferredHeight: 29 }

                            Text {
                                text: selected.subject || ""
                                color: ink
                                font.pixelSize: 25
                                font.weight: Font.DemiBold
                                font.letterSpacing: -0.6
                                wrapMode: Text.Wrap
                                Layout.fillWidth: true
                            }

                            Item { Layout.preferredHeight: 22 }

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 12

                                Rectangle {
                                    width: 42
                                    height: 42
                                    radius: 15
                                    color: selected.avatarColor || accent
                                    Text {
                                        anchors.centerIn: parent
                                        text: selected.initials || ""
                                        color: "white"
                                        font.pixelSize: 12
                                        font.weight: Font.DemiBold
                                    }
                                }

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 4
                                    Text {
                                        text: selected.sender || ""
                                        color: ink
                                        font.pixelSize: 12
                                        font.weight: Font.DemiBold
                                    }
                                    Text {
                                        text: selected.address ? "to me  ·  " + selected.address : "Draft"
                                        color: muted
                                        font.pixelSize: 10
                                        elide: Text.ElideRight
                                        Layout.fillWidth: true
                                    }
                                }

                                Text {
                                    text: selected.time || ""
                                    color: muted
                                    font.pixelSize: 10
                                }

                                ToolButton {
                                    visible: Boolean(selected.messageId)
                                    text: "✉"
                                    ToolTip.visible: hovered
                                    ToolTip.text: selected.unread ? "Mark as read" : "Mark as unread"
                                    palette.buttonText: muted
                                    onClicked: mailbox.toggleRead(selected.messageId)
                                }

                                ToolButton {
                                    visible: Boolean(selected.messageId) && selected.messageFolder === "inbox"
                                        && mailbox.unsubscribeInfo(selected.messageId).available === true
                                    text: "⊖"
                                    ToolTip.visible: hovered
                                    ToolTip.text: "Unsubscribe and mute sender"
                                    palette.buttonText: muted
                                    onClicked: {
                                        var u = mailbox.unsubscribeInfo(selected.messageId)
                                        if (u.oneClick) {
                                            unsubscriber.oneClick(u.https)
                                        } else {
                                            Qt.openUrlExternally(u.https || u.mailto)
                                        }
                                        muteSender()
                                    }
                                }

                                ToolButton {
                                    visible: Boolean(selected.messageId) && selected.messageFolder === "inbox"
                                    text: "🔕"
                                    ToolTip.visible: hovered
                                    ToolTip.text: "Mute sender (auto-archive future mail)"
                                    palette.buttonText: muted
                                    onClicked: muteSender()
                                }

                                ToolButton {
                                    visible: Boolean(selected.messageId) && selected.messageFolder === "inbox"
                                    text: "🔇"
                                    ToolTip.visible: hovered
                                    ToolTip.text: "Mute thread (archive it and any new replies)"
                                    palette.buttonText: muted
                                    onClicked: {
                                        mailbox.muteThread(selected.messageId)
                                        ToolTip.show("Thread muted — replies will skip your inbox", 4000)
                                    }
                                }

                                ToolButton {
                                    visible: Boolean(selected.messageId) && selected.messageFolder === "inbox"
                                    text: "☾"
                                    ToolTip.visible: hovered
                                    ToolTip.text: "Snooze"
                                    palette.buttonText: muted
                                    onClicked: snoozeMenu.popup()
                                    Menu {
                                        id: snoozeMenu
                                        MenuItem { text: "Later today (3 hours)"; onTriggered: mailbox.snooze(selected.messageId, Date.now() + 3 * 3600000) }
                                        MenuItem { text: "This evening 6 pm"; onTriggered: mailbox.snooze(selected.messageId, laterTime("evening")) }
                                        MenuItem { text: "Tomorrow 8 am"; onTriggered: mailbox.snooze(selected.messageId, laterTime("morning")) }
                                        MenuItem { text: "Monday 8 am"; onTriggered: mailbox.snooze(selected.messageId, laterTime("monday")) }
                                        MenuItem { text: "Un-snooze"; onTriggered: mailbox.snooze(selected.messageId, 0) }
                                    }
                                }

                                ToolButton {
                                    visible: Boolean(selected.messageId)
                                    text: "▥"
                                    ToolTip.visible: hovered
                                    ToolTip.text: "Archive"
                                    palette.buttonText: muted
                                    onClicked: mailbox.archiveThread(selected.messageId)
                                }

                                ToolButton {
                                    visible: Boolean(selected.messageId)
                                    text: "🗑"
                                    ToolTip.visible: hovered
                                    ToolTip.text: "Move to trash"
                                    palette.buttonText: muted
                                    onClicked: mailbox.trashThread(selected.messageId)
                                }

                                ToolButton {
                                    text: selected.starred ? "★" : "☆"
                                    font.pixelSize: 17
                                    palette.buttonText: selected.starred ? (darkMode ? "#f9e2af" : "#d7a646") : muted
                                    onClicked: mailbox.toggleStar(selected.messageId)
                                }
                            }

                            Item { Layout.preferredHeight: 29 }

                            readonly property var richInfo: {
                                try { return selected.insights ? JSON.parse(selected.insights) : null }
                                catch (e) { return null }
                            }
                            readonly property int blockedCount: richInfo && richInfo.blockedImages ? richInfo.blockedImages : 0
                            readonly property bool hasHtml: richInfo !== null && Boolean(richInfo.html)
                            property bool htmlOn: true
                            property bool imagesOnce: false
                            readonly property string senderDomain: trustedSenders.domainOf(selected.address || "")
                            readonly property bool senderTrusted: {
                                trustedSenders.userDomains // re-evaluate when the list changes
                                return trustedSenders.isTrusted(selected.address || "")
                            }
                            readonly property bool imagesAllowed: imagesOnce || senderTrusted
                            readonly property string currentId: selected.messageId || ""
                            onCurrentIdChanged: { imagesOnce = false; threadOpen = false; showQuoted = false }

                            property var thread: {
                                mailbox.visibleCount // refresh when the mailbox changes
                                return selected.messageId ? mailbox.threadMessages(selected.messageId) : []
                            }
                            property bool threadOpen: false

                            Rectangle {
                                visible: parent.thread.length > 1
                                Layout.fillWidth: true
                                implicitHeight: threadCol.implicitHeight + 16
                                radius: 10
                                color: accentSoft
                                ColumnLayout {
                                    id: threadCol
                                    anchors.fill: parent
                                    anchors.margins: 8
                                    spacing: 4
                                    Text {
                                        text: (parent.parent.parent.threadOpen ? "\u25BE " : "\u25B8 ")
                                              + "Conversation \u00B7 " + parent.parent.parent.thread.length + " messages"
                                        color: accent
                                        font.pixelSize: 11
                                        font.weight: Font.DemiBold
                                        MouseArea {
                                            anchors.fill: parent
                                            cursorShape: Qt.PointingHandCursor
                                            onClicked: parent.parent.parent.parent.threadOpen = !parent.parent.parent.parent.threadOpen
                                        }
                                    }
                                    Repeater {
                                        model: parent.parent.parent.threadOpen ? parent.parent.parent.thread : []
                                        delegate: Text {
                                            required property var modelData
                                            Layout.fillWidth: true
                                            text: (modelData.current ? "\u25CF " : "   ") + modelData.sender + "  \u00B7  "
                                                  + modelData.time + "  \u00B7  " + modelData.preview
                                            color: modelData.unread ? ink : secondaryText
                                            font.pixelSize: 11
                                            font.weight: modelData.unread || modelData.current ? Font.DemiBold : Font.Normal
                                            elide: Text.ElideRight
                                            MouseArea {
                                                anchors.fill: parent
                                                cursorShape: Qt.PointingHandCursor
                                                onClicked: mailbox.openMessage(parent.modelData.messageId)
                                            }
                                        }
                                    }
                                }
                            }

                            RowLayout {
                                visible: parent.hasHtml
                                Layout.fillWidth: true
                                spacing: 10
                                Text {
                                    text: parent.parent.htmlOn
                                          ? "Formatted (sanitized" + (parent.parent.blockedCount > 0
                                              ? ", " + parent.parent.blockedCount + " image(s) "
                                                + (parent.parent.imagesAllowed ? "shown)" : "blocked)") : ")")
                                          : "Plain text"
                                    color: muted
                                    font.pixelSize: 11
                                }
                                Button {
                                    flat: true
                                    visible: parent.parent.htmlOn && parent.parent.blockedCount > 0
                                             && !parent.parent.imagesAllowed
                                    text: "Load images"
                                    onClicked: parent.parent.imagesOnce = true
                                }
                                Button {
                                    flat: true
                                    visible: parent.parent.senderDomain !== "" && !parent.parent.senderTrusted
                                    text: "Always trust " + parent.parent.senderDomain
                                    onClicked: trustedSenders.add(parent.parent.senderDomain)
                                }
                                Button {
                                    flat: true
                                    text: parent.parent.htmlOn ? "Show plain text" : "Show formatted"
                                    onClicked: parent.parent.htmlOn = !parent.parent.htmlOn
                                }
                            }

                            property bool showQuoted: false
                            readonly property var quoteSplit: splitQuoted(selectedBody)

                            Text {
                                visible: !parent.hasHtml || !parent.htmlOn
                                text: parent.showQuoted ? selectedBody : parent.quoteSplit.main
                                color: secondaryText
                                font.pixelSize: 13
                                lineHeight: 1.55
                                wrapMode: Text.Wrap
                                textFormat: Text.PlainText
                                Layout.fillWidth: true
                            }

                            Button {
                                visible: (!parent.hasHtml || !parent.htmlOn) && parent.quoteSplit.quotedLines > 0
                                flat: true
                                text: parent.showQuoted ? "Hide quoted text"
                                      : "\u22EF Show " + parent.quoteSplit.quotedLines + " quoted lines"
                                onClicked: parent.showQuoted = !parent.showQuoted
                            }

                            Text {
                                visible: parent.hasHtml && parent.htmlOn
                                text: !parent.hasHtml ? ""
                                      : (parent.imagesAllowed && parent.richInfo && parent.richInfo.htmlWithImages
                                         ? parent.richInfo.htmlWithImages : parent.richInfo.html)
                                color: secondaryText
                                linkColor: accent
                                font.pixelSize: 13
                                wrapMode: Text.Wrap
                                textFormat: Text.RichText
                                Layout.fillWidth: true
                                onLinkActivated: link => { linkConfirm.target = link; linkConfirm.open() }
                            }

                            Text {
                                visible: Boolean(selected.accountId)
                                         && !selected.fullBodyLoaded
                                         && !selected.bodyError
                                text: selected.bodyLoading
                                      ? "Loading full message…"
                                      : "Showing a message preview."
                                color: muted
                                font.pixelSize: 10
                                Layout.topMargin: 12
                            }

                            RowLayout {
                                visible: Boolean(selected.bodyError)
                                Layout.fillWidth: true
                                Layout.topMargin: 12

                                Text {
                                    text: selected.bodyError || ""
                                    color: "#e78284"
                                    font.pixelSize: 10
                                    wrapMode: Text.Wrap
                                    Layout.fillWidth: true
                                }

                                Button {
                                    visible: Boolean(selected.fullBodySupported)
                                    text: "Retry"
                                    onClicked: mailbox.retryFullBody(selected.messageId)
                                }
                            }

                            ColumnLayout {
                                id: insightsPanel
                                readonly property var info: {
                                    try { return selected.insights ? JSON.parse(selected.insights) : null }
                                    catch (e) { return null }
                                }
                                visible: info !== null
                                Layout.fillWidth: true
                                Layout.topMargin: 14
                                spacing: 6

                                Repeater {
                                    model: insightsPanel.info ? insightsPanel.info.warnings : []
                                    delegate: Rectangle {
                                        Layout.fillWidth: true
                                        implicitHeight: warnText.implicitHeight + 14
                                        radius: 8
                                        color: Qt.rgba(0.91, 0.51, 0.52, 0.14)
                                        border.width: 1
                                        border.color: Qt.rgba(0.91, 0.51, 0.52, 0.45)
                                        Text {
                                            id: warnText
                                            anchors.fill: parent
                                            anchors.margins: 7
                                            text: "⚠  " + modelData
                                            color: "#e78284"
                                            font.pixelSize: 11
                                            wrapMode: Text.Wrap
                                            textFormat: Text.PlainText
                                        }
                                    }
                                }

                                Text {
                                    readonly property var auth: insightsPanel.info ? insightsPanel.info.auth : ({})
                                    visible: Boolean(auth.spf || auth.dkim || auth.dmarc)
                                    text: "Sender checks:  SPF " + (auth.spf || "–") + "  ·  DKIM "
                                          + (auth.dkim || "–") + "  ·  DMARC " + (auth.dmarc || "–")
                                    color: muted
                                    font.pixelSize: 10
                                }

                                Repeater {
                                    model: insightsPanel.info && insightsPanel.info.attachments
                                           ? insightsPanel.info.attachments : []
                                    delegate: RowLayout {
                                        id: attRow
                                        property string state: ""
                                        Layout.fillWidth: true
                                        spacing: 8
                                        Text {
                                            text: "📎  " + modelData.name + "  ·  "
                                                  + Math.max(1, Math.round(modelData.size / 1024)) + " KB"
                                            color: secondaryText
                                            font.pixelSize: 11
                                            elide: Text.ElideMiddle
                                            textFormat: Text.PlainText
                                            Layout.fillWidth: true
                                        }
                                        Text {
                                            visible: attRow.state.length > 0
                                            text: attRow.state
                                            color: attRow.state.startsWith("Saved") ? "#a6d189" : "#e78284"
                                            font.pixelSize: 10
                                            elide: Text.ElideMiddle
                                            Layout.maximumWidth: 260
                                        }
                                        Button {
                                            flat: true
                                            text: "Save"
                                            enabled: attRow.state !== "Saving…" && modelData.id !== undefined
                                            onClicked: {
                                                attRow.state = "Saving…"
                                                syncManager.saveAttachment(selected.messageId, selected.accountId,
                                                                           selected.remoteId, String(modelData.id),
                                                                           modelData.name)
                                            }
                                        }
                                        Connections {
                                            target: syncManager
                                            function onAttachmentSaved(messageId, attachmentId, path, error) {
                                                if (messageId !== selected.messageId
                                                    || attachmentId !== String(modelData.id)) {
                                                    return
                                                }
                                                attRow.state = error.length > 0 ? error : "Saved to " + path
                                            }
                                        }
                                    }
                                }

                                Text {
                                    visible: insightsPanel.info && insightsPanel.info.links.length > 0
                                    text: insightsPanel.info
                                          ? insightsPanel.info.links.length + " link(s) → "
                                            + Array.from(new Set(insightsPanel.info.links.map(l => l.host))).slice(0, 4).join(", ")
                                          : ""
                                    color: muted
                                    font.pixelSize: 10
                                    elide: Text.ElideRight
                                    Layout.fillWidth: true
                                }

                                Button {
                                    visible: insightsPanel.info && insightsPanel.info.unsubscribe.length > 0
                                    text: "Unsubscribe…"
                                    flat: true
                                    onClicked: Qt.openUrlExternally(insightsPanel.info.unsubscribe)
                                }
                            }

                            Item { Layout.fillHeight: true }

                            RowLayout {
                                Layout.fillWidth: true
                                Layout.bottomMargin: 25
                                spacing: 9

                                Button {
                                    text: "↶    Reply"
                                    implicitHeight: 38
                                    leftPadding: 16
                                    rightPadding: 16
                                    palette.buttonText: secondaryText
                                    background: Rectangle {
                                        radius: 10
                                        color: parent.hovered ? hoverSurface : surface
                                        border.width: 1
                                        border.color: line
                                    }
                                    onClicked: {
                                        composeReplyTo = selected.messageId || ""
                                        composeTo.text = selected.address || ""
                                        composeSubject.text = selected.subject
                                            ? (/^re:/i.test(selected.subject) ? selected.subject : "Re: " + selected.subject) : ""
                                        composeFormatter.setPlain(composeBody.textDocument, "\n\nOn " + (selected.time || "") + ", "
                                            + (selected.sender || selected.address || "") + " wrote:\n"
                                            + selectedBody.split("\n").map(l => "> " + l).join("\n"))
                                        composeBody.cursorPosition = 0
                                        composeDialog.open()
                                    }
                                }
                                Button {
                                    text: "Forward"
                                    implicitHeight: 38
                                    leftPadding: 15
                                    rightPadding: 15
                                    palette.buttonText: secondaryText
                                    background: Rectangle {
                                        radius: 10
                                        color: parent.hovered ? hoverSurface : surface
                                        border.width: 1
                                        border.color: line
                                    }
                                    onClicked: {
                                        composeSubject.text = selected.subject
                                            ? (/^fwd?:/i.test(selected.subject) ? selected.subject : "Fwd: " + selected.subject) : ""
                                        composeFormatter.setPlain(composeBody.textDocument, "\n\n---------- Forwarded message ----------\nFrom: "
                                            + (selected.sender || "") + " <" + (selected.address || "") + ">\nSubject: "
                                            + (selected.subject || "") + "\n\n" + selectedBody)
                                        composeBody.cursorPosition = 0
                                        composeDialog.open()
                                    }
                                }
                            }
                        }

                        ColumnLayout {
                            visible: selected.messageId === undefined
                            anchors.centerIn: parent
                            spacing: 10
                            Text {
                                Layout.alignment: Qt.AlignHCenter
                                text: "✦"
                                color: "#d8d1f6"
                                font.pixelSize: 34
                            }
                            Text {
                                text: "A little room to breathe"
                                color: "#777783"
                                font.pixelSize: 13
                            }
                            Text {
                                text: "Choose a message to read"
                                color: "#a2a2ad"
                                font.pixelSize: 11
                                Layout.alignment: Qt.AlignHCenter
                            }
                        }
                    }
                }
            }
        }
    }

    // Splits a plain-text body into the new text and the quoted history that follows it.
    function splitQuoted(body) {
        var lines = (body || "").split("\n")
        for (var i = 1; i < lines.length; ++i) {
            var l = lines[i]
            var isQuote = /^\s*>/.test(l)
                || /^On .+wrote:\s*$/.test(l)
                || /^-{2,}\s*(Original Message|Forwarded message)/i.test(l)
            if (isQuote) {
                var main = lines.slice(0, i).join("\n").replace(/\s+$/, "")
                if (main.length === 0) break
                return { main: main, quotedLines: lines.length - i }
            }
        }
        return { main: body || "", quotedLines: 0 }
    }

    function muteSender() {
        if (!selected.address) return
        ruleBook.add("Muted: " + selected.address, "from", selected.address, "archive")
        mailbox.archive(selected.messageId)
        ToolTip.show("Muted " + selected.address + " — future mail is archived", 4000)
    }

    Connections {
        target: unsubscriber
        function onFinished(ok, message) { ToolTip.show(message, 4000) }
    }

    property bool composeBusy: false
    property string composePendingId: ""
    property double composeScheduledAt: 0
    property string composeDraftId: ""
    property string composeReplyTo: ""
    property bool composeSkipDraft: false
    property var scheduledSends: []

    function refreshScheduled() { scheduledSends = mailbox.scheduledSends() }
    Component.onCompleted: refreshScheduled()
    Timer { interval: 30000; running: scheduledSends.length > 0; repeat: true; onTriggered: refreshScheduled() }

    function composeHasContent() {
        return composeTo.text.trim().length > 0 || composeSubject.text.trim().length > 0
            || composeFormatter.plain(composeBody.textDocument).trim().length > 0
    }

    function saveCurrentDraft() {
        var choice = composeFrom.model[composeFrom.currentIndex]
        composeDraftId = mailbox.saveDraft({
            id: composeDraftId, accountId: choice ? choice.accountId : "", to: composeTo.text,
            cc: composeCc.text, bcc: composeBcc.text, subject: composeSubject.text,
            plain: composeFormatter.plain(composeBody.textDocument),
            html: composeFormatter.html(composeBody.textDocument)})
        if (choice && composeDraftId.length > 0)
            syncManager.pushDraft(choice.accountId, composeDraftId, choice.address, composeTo.text,
                                  composeCc.text, composeBcc.text, composeSubject.text,
                                  composeFormatter.plain(composeBody.textDocument),
                                  composeFormatter.html(composeBody.textDocument))
    }

    function openDraft(id) {
        var d = mailbox.loadDraft(id)
        if (!d.id) return
        composeDraftId = d.id
        composeTo.text = d.to
        composeCc.text = d.cc
        composeBcc.text = d.bcc
        composeDialog.showCc = d.cc.length > 0 || d.bcc.length > 0
        composeSubject.text = d.subject
        if (d.html && d.html.length > 0)
            composeFormatter.setHtml(composeBody.textDocument, d.html)
        else
            composeFormatter.setPlain(composeBody.textDocument, d.plain)
        for (var i = 0; i < composeFrom.model.length; ++i)
            if (composeFrom.model[i].accountId === d.accountId) composeFrom.currentIndex = i
        composeDialog.open()
    }

    function resetCompose() {
        if (composeDraftId.length > 0) {
            mailbox.deleteDraft(composeDraftId)
            composeDraftId = ""
        }
        composeSkipDraft = true
        composeBusy = false
        composePendingId = ""
        composeScheduledAt = 0
        composeReplyTo = ""
        composeDialog.close()
        composeTo.clear()
        composeCc.clear()
        composeBcc.clear()
        composeSubject.clear()
        composeBody.clear()
        composeDialog.attachments = []
        composeStatus.text = ""
    }

    function submitCompose(sendAt) {
        var choice = composeFrom.model[composeFrom.currentIndex]
        composeBusy = true
        composeScheduledAt = sendAt
        composeStatus.text = sendAt > 0 ? "Scheduling…" : "Sending…"
        var rh = composeReplyTo ? mailbox.replyHeaders(composeReplyTo) : ({})
        syncManager.sendMail(choice.accountId, choice.address, composeTo.text, composeCc.text, composeBcc.text,
                             composeSubject.text,
                             composeFormatter.plain(composeBody.textDocument),
                             composeDialog.attachments,
                             composeFormatter.html(composeBody.textDocument), sendAt,
                             rh.inReplyTo || "", rh.references || "")
    }

    function laterTime(kind) {
        var d = new Date()
        if (kind === "hour") {
            d.setTime(d.getTime() + 3600 * 1000)
        } else if (kind === "evening") {
            d.setHours(18, 0, 0, 0)
            if (d.getTime() < Date.now() + 60000) d.setDate(d.getDate() + 1)
        } else if (kind === "morning") {
            d.setDate(d.getDate() + 1)
            d.setHours(8, 0, 0, 0)
        } else if (kind === "monday") {
            d.setDate(d.getDate() + ((8 - d.getDay()) % 7 || 7))
            d.setHours(8, 0, 0, 0)
        }
        return d.getTime()
    }

    Connections {
        target: syncManager
        function onMailSendStateChanged(id, state, error) {
            Qt.callLater(refreshScheduled)
            if (!composeBusy)
                return
            if (state === "sent") {
                resetCompose()
            } else if (state === "cancelled") {
                composeBusy = false
                composePendingId = ""
                composeStatus.text = "Send cancelled — your message is still here."
            } else if (state === "sending") {
                composePendingId = ""
                composeStatus.text = "Sending…"
            } else if (state === "failed") {
                composeBusy = false
                composePendingId = ""
                composeStatus.text = "Not sent: " + error
            } else if (state === "uncertain") {
                composeBusy = false
                composeStatus.text = "Delivery unknown (" + error + ") — check your Sent folder before resending."
            } else if (state === "queued" && error.length === 0 && composeScheduledAt > 0) {
                resetCompose()
            } else if (state === "queued" && error.length === 0) {
                composePendingId = id
                composeStatus.text = syncManager.undoSendSeconds > 0
                    ? "Sending in " + syncManager.undoSendSeconds + " s…" : "Sending…"
            } else if (state === "queued" && error.length > 0) {
                composeStatus.text = "Temporary problem, retrying: " + error
            }
        }
    }

    Dialog {
        id: linkConfirm
        property string target: ""
        title: "Open this link?"
        modal: true
        anchors.centerIn: Overlay.overlay
        width: Math.min(460, window.width - 40)
        standardButtons: Dialog.Open | Dialog.Cancel
        onAccepted: Qt.openUrlExternally(target)
        Text {
            width: parent.width
            text: linkConfirm.target
            color: ink
            wrapMode: Text.WrapAnywhere
            font.pixelSize: 12
        }
    }

    Dialog {
        id: settingsDialog
        title: "Settings"
        modal: true
        anchors.centerIn: Overlay.overlay
        width: Math.min(420, window.width - 40)
        standardButtons: Dialog.Close
        height: Math.min(560, window.height - 40)
        readonly property var intervals: [15, 30, 60, 120, 300, 900, 1800, 3600]
        readonly property var labels: ["15 seconds", "30 seconds", "1 minute", "2 minutes", "5 minutes",
                                       "15 minutes", "30 minutes", "1 hour"]
        ColumnLayout {
            anchors.fill: parent
            spacing: 14
            Text {
                text: "Check for new mail"
                color: ink
                font.pixelSize: 12
                font.weight: Font.DemiBold
            }
            ComboBox {
                Layout.fillWidth: true
                model: settingsDialog.labels
                currentIndex: Math.max(0, settingsDialog.intervals.indexOf(syncManager.checkIntervalSeconds))
                onActivated: syncManager.checkIntervalSeconds = settingsDialog.intervals[currentIndex]
            }
            Text {
                text: "How often the background process looks for new mail. Shorter is faster but uses more battery and network."
                color: muted
                font.pixelSize: 10
                wrapMode: Text.Wrap
                Layout.fillWidth: true
            }
            Switch {
                text: "Close to tray"
                enabled: tray.available
                checked: tray.closeToTray
                onToggled: tray.closeToTray = checked
            }
            Text {
                text: tray.available
                    ? "Keep the window in the system tray when closed. The background process syncs either way; the tray menu can quit just the window or stop background sync too."
                    : "No system tray host was found (KDE has one built in; GNOME needs the AppIndicator extension), so closing the window quits it. Vela keeps looking and enables this when a tray appears."
                color: muted
                font.pixelSize: 10
                wrapMode: Text.Wrap
                Layout.fillWidth: true
            }
            Text {
                text: "Undo send window"
                color: ink
                font.pixelSize: 12
                font.weight: Font.DemiBold
            }
            ComboBox {
                Layout.fillWidth: true
                readonly property var secs: [0, 5, 10, 20, 30, 60]
                model: ["Off", "5 seconds", "10 seconds", "20 seconds", "30 seconds", "60 seconds"]
                currentIndex: Math.max(0, secs.indexOf(syncManager.undoSendSeconds))
                onActivated: syncManager.undoSendSeconds = secs[currentIndex]
            }
            Switch {
                text: "Run in the background at login"
                checked: syncManager.autostartEnabled
                onToggled: syncManager.autostartEnabled = checked
            }
            Text {
                text: "Trusted senders (images load automatically)"
                color: ink
                font.pixelSize: 12
                font.weight: Font.DemiBold
            }
            RowLayout {
                Layout.fillWidth: true
                TextField {
                    id: trustField
                    Layout.fillWidth: true
                    placeholderText: "example.com"
                    onAccepted: addTrust.clicked()
                }
                Button {
                    id: addTrust
                    text: "Add"
                    onClicked: { if (trustedSenders.add(trustField.text)) trustField.clear() }
                }
            }
            ListView {
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(contentHeight, 90)
                clip: true
                model: trustedSenders.userDomains
                delegate: RowLayout {
                    width: ListView.view.width
                    Text { text: modelData; color: secondaryText; font.pixelSize: 12; Layout.fillWidth: true }
                    ToolButton { text: "✕"; onClicked: trustedSenders.remove(modelData) }
                }
            }
            Text {
                text: "Also trusted by default: " + trustedSenders.defaultDomains.slice(0, 12).join(", ") + " and other large providers."
                color: muted
                font.pixelSize: 10
                wrapMode: Text.Wrap
                Layout.fillWidth: true
            }
            Text {
                text: "Rules (applied to new mail as it arrives)"
                color: ink
                font.pixelSize: 12
                font.weight: Font.DemiBold
            }
            RowLayout {
                Layout.fillWidth: true
                Text { text: "Match"; color: secondaryText; font.pixelSize: 12 }
                ComboBox {
                    id: ruleMatch
                    readonly property var keys: ["all", "any"]
                    model: ["all conditions", "any condition"]
                }
                Item { Layout.fillWidth: true }
                Button {
                    text: "+ Condition"
                    enabled: ruleConditions.count < 8
                    onClicked: ruleConditions.append({field: 0, op: 0, value: ""})
                }
            }
            ListModel { id: ruleConditions; ListElement { field: 0; op: 0; value: "" } }
            Repeater {
                model: ruleConditions
                delegate: RowLayout {
                    Layout.fillWidth: true
                    ComboBox {
                        readonly property var keys: ["from", "subject", "body", "any"]
                        model: ["From", "Subject", "Body", "Anything"]
                        currentIndex: field
                        onActivated: ruleConditions.setProperty(index, "field", currentIndex)
                    }
                    ComboBox {
                        readonly property var keys: ["contains", "not", "is", "starts"]
                        model: ["contains", "does not contain", "is", "starts with"]
                        currentIndex: op
                        onActivated: ruleConditions.setProperty(index, "op", currentIndex)
                    }
                    TextField {
                        Layout.fillWidth: true
                        placeholderText: "text"
                        text: value
                        onTextEdited: ruleConditions.setProperty(index, "value", text)
                    }
                    ToolButton {
                        text: "\u2715"
                        visible: ruleConditions.count > 1
                        onClicked: ruleConditions.remove(index)
                    }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                Text { text: "Then"; color: secondaryText; font.pixelSize: 12 }
                CheckBox { id: actRead; text: "Mark read" }
                CheckBox { id: actStar; text: "Star" }
                CheckBox { id: actArchive; text: "Archive" }
                CheckBox { id: actTrash; text: "Trash" }
                Item { Layout.fillWidth: true }
                Button {
                    id: addRule
                    text: "Add rule"
                    onClicked: {
                        var fields = ["from", "subject", "body", "any"]
                        var ops = ["contains", "not", "is", "starts"]
                        var conds = []
                        for (var i = 0; i < ruleConditions.count; ++i) {
                            var c = ruleConditions.get(i)
                            conds.push({field: fields[c.field], op: ops[c.op], text: c.value})
                        }
                        var acts = []
                        if (actRead.checked) acts.push("read")
                        if (actStar.checked) acts.push("star")
                        if (actArchive.checked) acts.push("archive")
                        if (actTrash.checked) acts.push("trash")
                        if (ruleBook.addRule("", ruleMatch.keys[ruleMatch.currentIndex], conds, acts)) {
                            ruleConditions.clear()
                            ruleConditions.append({field: 0, op: 0, value: ""})
                        }
                    }
                }
            }
            ListView {
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(contentHeight, 120)
                clip: true
                model: ruleBook.rules
                delegate: RowLayout {
                    width: ListView.view.width
                    Switch { checked: modelData.enabled; onToggled: ruleBook.setEnabled(index, checked) }
                    Text {
                        text: modelData.conditions.map(function (c) {
                                  return c.field + " " + c.op + " \u201c" + c.text + "\u201d"
                              }).join(modelData.match === "any" ? " OR " : " AND ")
                              + " \u2192 " + modelData.actions.join(", ")
                        color: secondaryText
                        font.pixelSize: 12
                        elide: Text.ElideRight
                        Layout.fillWidth: true
                    }
                    ToolButton { text: "\u2715"; onClicked: ruleBook.remove(index) }
                }
            }
        }
    }

    Rectangle {
        visible: scheduledSends.length > 0
        z: 50
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 16
        width: Math.min(460, parent.width - 32)
        height: schedCol.implicitHeight + 16
        radius: 12
        color: surface
        border.width: 1
        border.color: line
        Column {
            id: schedCol
            anchors.fill: parent
            anchors.margins: 8
            spacing: 4
            Repeater {
                model: scheduledSends
                delegate: RowLayout {
                    width: schedCol.width
                    Text {
                        text: "Scheduled \u2022 " + (modelData.subject || "(no subject)") + " \u2022 "
                              + new Date(modelData.at).toLocaleString(Qt.locale(), Locale.ShortFormat)
                        color: ink
                        font.pixelSize: 11
                        elide: Text.ElideRight
                        Layout.fillWidth: true
                    }
                    Button {
                        text: "Reschedule"
                        flat: true
                        onClicked: rescheduleMenu.popup()
                        Menu {
                            id: rescheduleMenu
                            MenuItem { text: "In 1 hour"; onTriggered: { syncManager.rescheduleSend(modelData.id, Date.now() + 3600000); Qt.callLater(refreshScheduled) } }
                            MenuItem { text: "This evening 6 pm"; onTriggered: { syncManager.rescheduleSend(modelData.id, laterTime("evening")); Qt.callLater(refreshScheduled) } }
                            MenuItem { text: "Tomorrow 8 am"; onTriggered: { syncManager.rescheduleSend(modelData.id, laterTime("morning")); Qt.callLater(refreshScheduled) } }
                            MenuItem { text: "Monday 8 am"; onTriggered: { syncManager.rescheduleSend(modelData.id, laterTime("monday")); Qt.callLater(refreshScheduled) } }
                        }
                    }
                    Button {
                        text: "Cancel"
                        flat: true
                        onClicked: {
                            syncManager.undoSend(modelData.id)
                            Qt.callLater(refreshScheduled)
                        }
                    }
                }
            }
        }
    }

    Dialog {
        id: composeDialog
        property var attachments: []
        property bool showCc: false
        onClosed: {
            if (composeSkipDraft) { composeSkipDraft = false; return }
            if (!composeBusy && composeHasContent()) saveCurrentDraft()
        }
        modal: true
        anchors.centerIn: Overlay.overlay
        width: Math.min(570, window.width - 40)
        padding: 0
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        background: Rectangle {
            radius: 17
            color: surface
            border.width: 1
            border.color: line
        }

        contentItem: ColumnLayout {
            spacing: 0

            RowLayout {
                Layout.fillWidth: true
                Layout.preferredHeight: 55
                Layout.leftMargin: 22
                Layout.rightMargin: 14
                Text {
                    text: "New message"
                    color: ink
                    font.pixelSize: 15
                    font.weight: Font.DemiBold
                    Layout.fillWidth: true
                }
                ToolButton {
                    text: "×"
                    font.pixelSize: 18
                    palette.buttonText: muted
                    onClicked: composeDialog.close()
                }
            }

            Rectangle { Layout.fillWidth: true; height: 1; color: line }

            ComboBox {
                id: composeFrom
                Layout.fillWidth: true
                Layout.leftMargin: 22
                Layout.rightMargin: 22
                Layout.preferredHeight: 43
                textRole: "label"
                model: {
                    var out = []
                    var accounts = accountManager.accounts
                    for (var i = 0; i < accounts.length; ++i) {
                        var ids = accounts[i].fromIdentities && accounts[i].fromIdentities.length
                                  ? accounts[i].fromIdentities : [accounts[i].email]
                        for (var j = 0; j < ids.length; ++j)
                            out.push({ label: ids[j], address: ids[j], accountId: accounts[i].id,
                                       isDefault: ids[j] === accounts[i].defaultFrom })
                    }
                    return out
                }
                onModelChanged: {
                    for (var i = 0; i < model.length; ++i)
                        if (model[i].isDefault) { currentIndex = i; return }
                }
            }
            Rectangle { Layout.fillWidth: true; height: 1; color: line }

            TextField {
                id: composeTo
                Layout.fillWidth: true
                Layout.leftMargin: 22
                Layout.rightMargin: 22
                Layout.preferredHeight: 43
                placeholderText: "To"
                background: null
                color: ink
                font.pixelSize: 12
                inputMethodHints: Qt.ImhEmailCharactersOnly
                property var suggestions: []
                readonly property int tokenStart: Math.max(text.lastIndexOf(","), text.lastIndexOf(";")) + 1
                onTextChanged: {
                    const token = text.substring(tokenStart).trim()
                    suggestions = activeFocus && token.length >= 2 ? mailbox.suggestContacts(token) : []
                }
                onActiveFocusChanged: if (!activeFocus) suggestions = []
                Keys.onPressed: function(event) {
                    if (event.key === Qt.Key_Tab && suggestions.length > 0) {
                        pickSuggestion(suggestions[0].address)
                        event.accepted = true
                    }
                }
                function pickSuggestion(address) {
                    text = text.substring(0, tokenStart).replace(/\s+$/, "") + (tokenStart > 0 ? " " : "")
                            + address + ", "
                    suggestions = []
                    cursorPosition = text.length
                }
                Popup {
                    y: parent.height
                    width: parent.width
                    padding: 4
                    visible: composeTo.suggestions.length > 0
                    focus: false
                    closePolicy: Popup.NoAutoClose
                    background: Rectangle { radius: 8; color: surface; border.width: 1; border.color: line }
                    contentItem: Column {
                        Repeater {
                            model: composeTo.suggestions
                            delegate: ItemDelegate {
                                width: parent.width
                                height: 30
                                text: (modelData.name && modelData.name !== modelData.address
                                       ? modelData.name + "  " : "") + "<" + modelData.address + ">"
                                onClicked: composeTo.pickSuggestion(modelData.address)
                            }
                        }
                    }
                }
            }
            Rectangle { Layout.fillWidth: true; height: 1; color: line }

            TextField {
                id: composeCc
                visible: composeDialog.showCc
                Layout.fillWidth: true
                Layout.leftMargin: 22
                Layout.rightMargin: 22
                Layout.preferredHeight: visible ? 43 : 0
                placeholderText: "Cc"
                background: null
                color: ink
                font.pixelSize: 12
                inputMethodHints: Qt.ImhEmailCharactersOnly
            }
            Rectangle { visible: composeDialog.showCc; Layout.fillWidth: true; height: 1; color: line }
            TextField {
                id: composeBcc
                visible: composeDialog.showCc
                Layout.fillWidth: true
                Layout.leftMargin: 22
                Layout.rightMargin: 22
                Layout.preferredHeight: visible ? 43 : 0
                placeholderText: "Bcc"
                background: null
                color: ink
                font.pixelSize: 12
                inputMethodHints: Qt.ImhEmailCharactersOnly
            }
            Rectangle { visible: composeDialog.showCc; Layout.fillWidth: true; height: 1; color: line }

            TextField {
                id: composeSubject
                Layout.fillWidth: true
                Layout.leftMargin: 22
                Layout.rightMargin: 22
                Layout.preferredHeight: 43
                placeholderText: "Subject"
                background: null
                color: ink
                font.pixelSize: 12
            }
            Rectangle { Layout.fillWidth: true; height: 1; color: line }

            Row {
                Layout.leftMargin: 16
                Layout.topMargin: 6
                spacing: 2
                ToolButton { text: "B"; font.bold: true; ToolTip.text: "Bold"; ToolTip.visible: hovered
                    onClicked: composeFormatter.toggleBold(composeBody.textDocument, composeBody.selectionStart, composeBody.selectionEnd) }
                ToolButton { text: "I"; font.italic: true; ToolTip.text: "Italic"; ToolTip.visible: hovered
                    onClicked: composeFormatter.toggleItalic(composeBody.textDocument, composeBody.selectionStart, composeBody.selectionEnd) }
                ToolButton { text: "U"; font.underline: true; ToolTip.text: "Underline"; ToolTip.visible: hovered
                    onClicked: composeFormatter.toggleUnderline(composeBody.textDocument, composeBody.selectionStart, composeBody.selectionEnd) }
                ToolButton { text: "\u2022"; ToolTip.text: "Bulleted list"; ToolTip.visible: hovered
                    onClicked: composeFormatter.toggleList(composeBody.textDocument, composeBody.cursorPosition) }
                ToolButton { text: "\ud83d\udd17"; ToolTip.text: "Link selected text"; ToolTip.visible: hovered
                    enabled: composeBody.selectionStart !== composeBody.selectionEnd
                    onClicked: linkRow.visible = !linkRow.visible }
            }
            RowLayout {
                id: linkRow
                visible: false
                Layout.leftMargin: 20
                Layout.rightMargin: 20
                TextField {
                    id: linkField
                    Layout.fillWidth: true
                    placeholderText: "https://example.com"
                    onAccepted: applyLink.clicked()
                }
                Button {
                    id: applyLink
                    text: "Apply"
                    onClicked: {
                        if (composeFormatter.setLink(composeBody.textDocument, composeBody.selectionStart,
                                                     composeBody.selectionEnd, linkField.text)) {
                            linkField.clear()
                            linkRow.visible = false
                        }
                    }
                }
            }

            TextArea {
                id: composeBody
                Layout.fillWidth: true
                Layout.preferredHeight: 230
                Layout.leftMargin: 16
                Layout.rightMargin: 16
                Layout.topMargin: 10
                Layout.bottomMargin: 4
                placeholderText: "Write something thoughtful…"
                textFormat: TextEdit.RichText
                background: null
                color: ink
                font.pixelSize: 12
                wrapMode: TextEdit.Wrap
            }

            Flow {
                visible: composeDialog.attachments.length > 0
                Layout.fillWidth: true
                Layout.leftMargin: 20
                Layout.rightMargin: 20
                spacing: 6
                Repeater {
                    model: composeDialog.attachments
                    delegate: Rectangle {
                        radius: 8
                        color: accentSoft
                        implicitHeight: 26
                        implicitWidth: chipRow.implicitWidth + 14
                        Row {
                            id: chipRow
                            anchors.centerIn: parent
                            spacing: 6
                            Text {
                                text: "📎 " + decodeURIComponent(String(modelData).split("/").pop())
                                color: ink
                                font.pixelSize: 11
                            }
                            Text {
                                text: "✕"
                                color: muted
                                font.pixelSize: 11
                                MouseArea {
                                    anchors.fill: parent
                                    onClicked: {
                                        var a = composeDialog.attachments.slice()
                                        a.splice(index, 1)
                                        composeDialog.attachments = a
                                    }
                                }
                            }
                        }
                    }
                }
            }

            FileDialog {
                id: attachDialog
                title: "Attach files"
                fileMode: FileDialog.OpenFiles
                onAccepted: composeDialog.attachments =
                    composeDialog.attachments.concat(selectedFiles.map(f => f.toString()))
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.preferredHeight: 62
                Layout.leftMargin: 20
                Layout.rightMargin: 20
                ToolButton {
                    text: "Cc"
                    checkable: true
                    checked: composeDialog.showCc
                    ToolTip.text: "Show Cc and Bcc"
                    ToolTip.visible: hovered
                    onClicked: composeDialog.showCc = checked
                }
                ToolButton {
                    text: "📎"
                    ToolTip.text: "Attach files (15 MB max)"
                    ToolTip.visible: hovered
                    onClicked: attachDialog.open()
                }
                Text {
                    id: composeStatus
                    text: composeFrom.count === 0 ? "Add an account to send mail." : ""
                    color: muted
                    font.pixelSize: 10
                    Layout.fillWidth: true
                }
                Button {
                    visible: composePendingId.length > 0
                    text: "Undo"
                    flat: true
                    onClicked: syncManager.undoSend(composePendingId)
                }
                Button {
                    id: composeSend
                    text: composeBusy ? "Sending…" : "Send"
                    enabled: !composeBusy && composeFrom.count > 0 && composeTo.text.trim().length > 0
                             && composeSubject.text.trim().length > 0
                             && composeBody.length > 0 && composeBody.getText(0, composeBody.length).trim().length > 0
                    implicitHeight: 36
                    leftPadding: 17
                    rightPadding: 17
                    palette.buttonText: "white"
                    background: Rectangle {
                        radius: 10
                        color: parent.enabled ? (parent.down ? (darkMode ? "#b4befe" : "#6047c8") : accent) : (darkMode ? "#45475a" : "#c8c3dc")
                    }
                    onClicked: submitCompose(0)
                }
                Button {
                    text: "\u25be"
                    flat: true
                    enabled: composeSend.enabled
                    ToolTip.text: "Send later"
                    ToolTip.visible: hovered
                    onClicked: laterMenu.popup()
                    Menu {
                        id: laterMenu
                        MenuItem { text: "In 1 hour"; onTriggered: submitCompose(laterTime("hour")) }
                        MenuItem { text: "This evening, 6 pm"; onTriggered: submitCompose(laterTime("evening")) }
                        MenuItem { text: "Tomorrow, 8 am"; onTriggered: submitCompose(laterTime("morning")) }
                        MenuItem { text: "Monday, 8 am"; onTriggered: submitCompose(laterTime("monday")) }
                    }
                }

                Dialog {
                    id: accountDialog
                    modal: true
                    anchors.centerIn: Overlay.overlay
                    width: Math.min(680, window.width - 40)
                    height: Math.min(700, window.height - 50)
                    padding: 18
                    title: "Accounts"
                    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
                    onOpened: accountManager.refreshAuthorizationStatus()
                    background: Rectangle {
                        radius: 17
                        color: surface
                        border.width: 1
                        border.color: line
                    }

                    contentItem: ScrollView {
                        clip: true
                        contentWidth: availableWidth

                        ColumnLayout {
                            width: accountDialog.width - 40
                            spacing: 14

                            Text {
                                text: "Account setup"
                                color: ink
                                font.pixelSize: 19
                                font.weight: Font.DemiBold
                            }
                            Text {
                                Layout.fillWidth: true
                                text: "Gmail refresh tokens and PurelyMail mailbox passwords are stored in the desktop keyring. Vela fetches recent Inbox mail over HTTPS/TLS."
                                color: muted
                                font.pixelSize: 11
                                wrapMode: Text.WordWrap
                            }
                            Text {
                                Layout.fillWidth: true
                                visible: accountManager.lastError.length > 0
                                text: accountManager.lastError
                                color: "#f38ba8"
                                font.pixelSize: 11
                                wrapMode: Text.WordWrap
                            }

                            Repeater {
                                model: accountManager.accounts

                                delegate: Rectangle {
                                    id: accountCard
                                    required property var modelData
                                    Layout.fillWidth: true
                                    implicitHeight: details.implicitHeight + 24
                                    radius: 12
                                    color: inputSurface

                                    ColumnLayout {
                                        id: details
                                        anchors.fill: parent
                                        anchors.margins: 12
                                        spacing: 8

                                        RowLayout {
                                            Layout.fillWidth: true
                                            Text {
                                                Layout.fillWidth: true
                                                text: accountCard.modelData.displayName
                                                      ? accountCard.modelData.displayName + " · " + accountCard.modelData.email
                                                      : accountCard.modelData.email
                                                color: ink
                                                font.pixelSize: 12
                                                font.weight: Font.DemiBold
                                                elide: Text.ElideRight
                                            }
                                            Button {
                                                text: "Remove"
                                                flat: true
                                                palette.buttonText: "#f38ba8"
                                                enabled: accountCard.modelData.authorizationStatus !== "authorizing"
                                                onClicked: {
                                                    window.pendingAccountRemovalId = accountCard.modelData.id
                                                    removeAccountDialog.open()
                                                }
                                            }
                                        }

                                        Text {
                                            text: accountCard.modelData.provider === "gmail"
                                                  ? window.gmailAuthorizationLabel(
                                                        accountCard.modelData.authorizationStatus)
                                                  : "PurelyMail Inbox sync uses IMAP over TLS."
                                            color: muted
                                            font.pixelSize: 10
                                            wrapMode: Text.WordWrap
                                        }

                                        RowLayout {
                                            visible: accountCard.modelData.provider === "gmail"
                                            Layout.fillWidth: true
                                            TextField {
                                                id: gmailClientId
                                                Layout.fillWidth: true
                                                text: accountCard.modelData.oauthClientId
                                                placeholderText: "Google OAuth desktop client ID"
                                                background: Rectangle {
                                                    radius: 8
                                                    color: surface
                                                    border.color: line
                                                    border.width: 1
                                                }
                                                color: ink
                                                font.pixelSize: 11
                                                selectByMouse: true
                                            }
                                            Button {
                                                text: "Authorize"
                                                enabled: gmailClientId.text.trim().length > 0
                                                         && !accountManager.gmailAuthorizationInProgress
                                                onClicked: accountManager.authorizeGmail(
                                                               accountCard.modelData.id, gmailClientId.text.trim())
                                            }
                                            Button {
                                                visible: accountCard.modelData.authorizationStatus === "authorizing"
                                                text: "Cancel"
                                                onClicked: accountManager.cancelGmailAuthorization(
                                                               accountCard.modelData.id)
                                            }
                                        }

                                        ColumnLayout {
                                            visible: accountCard.modelData.provider === "purelymail"
                                            Layout.fillWidth: true
                                            spacing: 6

                                            Text {
                                                text: "From identities"
                                                color: secondaryText
                                                font.pixelSize: 10
                                                font.weight: Font.DemiBold
                                            }

                                            Repeater {
                                                model: accountCard.modelData.fromIdentities
                                                delegate: RowLayout {
                                                    required property string modelData
                                                    Layout.fillWidth: true
                                                    Text {
                                                        Layout.fillWidth: true
                                                        text: modelData === accountCard.modelData.defaultFrom
                                                              ? modelData + " · default"
                                                              : modelData
                                                        color: secondaryText
                                                        font.pixelSize: 10
                                                    }
                                                    Button {
                                                        visible: modelData !== accountCard.modelData.defaultFrom
                                                        text: "Make default"
                                                        flat: true
                                                        onClicked: accountManager.setDefaultFrom(
                                                                       accountCard.modelData.id, modelData)
                                                    }
                                                    Button {
                                                        visible: modelData.toLowerCase()
                                                                 !== accountCard.modelData.email.toLowerCase()
                                                        text: "Remove"
                                                        flat: true
                                                        palette.buttonText: muted
                                                        onClicked: accountManager.removeSenderIdentity(
                                                                       accountCard.modelData.id, modelData)
                                                    }
                                                }
                                            }

                                            RowLayout {
                                                Layout.fillWidth: true
                                                TextField {
                                                    id: purelyMailPassword
                                                    Layout.fillWidth: true
                                                    placeholderText: "Mailbox or app password"
                                                    echoMode: TextInput.Password
                                                    background: Rectangle {
                                                        radius: 8
                                                        color: surface
                                                        border.color: line
                                                        border.width: 1
                                                    }
                                                    color: ink
                                                    font.pixelSize: 11
                                                    selectByMouse: true
                                                }
                                                Button {
                                                    text: "Save securely"
                                                    enabled: purelyMailPassword.text.length > 0
                                                    onClicked: {
                                                        if (accountManager.savePurelyMailPassword(
                                                                    accountCard.modelData.id,
                                                                    purelyMailPassword.text)) {
                                                            purelyMailPassword.clear()
                                                            syncManager.syncNow()
                                                        }
                                                    }
                                                }
                                            }

                                            RowLayout {
                                                Layout.fillWidth: true
                                                TextField {
                                                    id: senderIdentityField
                                                    Layout.fillWidth: true
                                                    placeholderText: "Additional sender address"
                                                    background: Rectangle {
                                                        radius: 8
                                                        color: surface
                                                        border.color: line
                                                        border.width: 1
                                                    }
                                                    color: ink
                                                    font.pixelSize: 11
                                                    inputMethodHints: Qt.ImhEmailCharactersOnly
                                                }
                                                Button {
                                                    text: "Add identity"
                                                    enabled: senderIdentityField.text.trim().length > 0
                                                    onClicked: {
                                                        if (accountManager.addSenderIdentity(
                                                                    accountCard.modelData.id,
                                                                    senderIdentityField.text.trim()))
                                                            senderIdentityField.clear()
                                                    }
                                                }
                                            }
                                        }
                                    }
                                }
                            }

                            Rectangle {
                                Layout.fillWidth: true
                                implicitHeight: addAccountForm.implicitHeight + 24
                                radius: 12
                                color: inputSurface

                                ColumnLayout {
                                    id: addAccountForm
                                    anchors.fill: parent
                                    anchors.margins: 12
                                    spacing: 8
                                    Text {
                                        text: "Add account"
                                        color: ink
                                        font.pixelSize: 12
                                        font.weight: Font.DemiBold
                                    }
                                    ComboBox {
                                        id: providerChoice
                                        Layout.fillWidth: true
                                        model: ["Gmail", "PurelyMail"]
                                    }
                                    TextField {
                                        id: accountEmail
                                        Layout.fillWidth: true
                                        placeholderText: "Account email address"
                                        background: Rectangle {
                                            radius: 8
                                            color: surface
                                            border.color: line
                                            border.width: 1
                                        }
                                        color: ink
                                        font.pixelSize: 11
                                        inputMethodHints: Qt.ImhEmailCharactersOnly
                                    }
                                    TextField {
                                        id: accountDisplayName
                                        Layout.fillWidth: true
                                        placeholderText: "Display name (optional)"
                                        background: Rectangle {
                                            radius: 8
                                            color: surface
                                            border.color: line
                                            border.width: 1
                                        }
                                        color: ink
                                        font.pixelSize: 11
                                    }
                                    TextField {
                                        id: newAccountClientId
                                        visible: providerChoice.currentIndex === 0
                                        Layout.fillWidth: true
                                        placeholderText: "Google OAuth desktop client ID"
                                        background: Rectangle {
                                            radius: 8
                                            color: surface
                                            border.color: line
                                            border.width: 1
                                        }
                                        color: ink
                                        font.pixelSize: 11
                                        selectByMouse: true
                                    }
                                    Button {
                                        text: "Save account"
                                        enabled: accountEmail.text.trim().length > 0
                                        onClicked: {
                                            const provider = providerChoice.currentIndex === 0 ? "gmail" : "purelymail"
                                            const accountId = accountManager.addAccount(
                                                        provider, accountEmail.text.trim(),
                                                        accountDisplayName.text.trim(),
                                                        newAccountClientId.text.trim())
                                            if (accountId.length > 0) {
                                                accountEmail.clear()
                                                accountDisplayName.clear()
                                                if (provider === "gmail" && newAccountClientId.text.trim().length > 0)
                                                    accountManager.authorizeGmail(accountId, newAccountClientId.text.trim())
                                            }
                                        }

                                    }
                                }
                            }
                        }
                    }

                    Dialog {
                        id: removeAccountDialog
                        modal: true
                        anchors.centerIn: Overlay.overlay
                        width: Math.min(420, window.width - 40)
                        title: "Remove account?"
                        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
                        background: Rectangle {
                            radius: 15
                            color: surface
                            border.width: 1
                            border.color: line
                        }
                        contentItem: ColumnLayout {
                            spacing: 12
                            Text {
                                Layout.fillWidth: true
                                text: "This removes the account settings and any Vela-stored credentials (including a Gmail refresh token or PurelyMail mailbox password). It does not delete mail from the provider."
                                color: ink
                                font.pixelSize: 12
                                wrapMode: Text.WordWrap
                            }
                            Text {
                                Layout.fillWidth: true
                                text: "Previously synchronized messages remain in Vela's local cache after account removal. Cache management and purge controls are not available yet."
                                color: muted
                                font.pixelSize: 11
                                wrapMode: Text.WordWrap
                            }
                            RowLayout {
                                Layout.alignment: Qt.AlignRight
                                Button {
                                    text: "Keep account"
                                    onClicked: removeAccountDialog.close()
                                }
                                Button {
                                    text: "Remove account"
                                    palette.buttonText: "#f38ba8"
                                    onClicked: {
                                        accountManager.removeAccount(window.pendingAccountRemovalId)
                                        window.pendingAccountRemovalId = ""
                                        removeAccountDialog.close()
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

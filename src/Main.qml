import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

ApplicationWindow {
    id: win
    width: 720
    height: 760
    minimumWidth: 520
    minimumHeight: 400
    visible: true
    title: "Omatranscribe"
    color: theme.background

    Material.theme: theme.light ? Material.Light : Material.Dark
    Material.accent: theme.accent
    Material.background: theme.background
    Material.foreground: theme.foreground

    readonly property bool rightToLeft: Qt.application.layoutDirection === Qt.RightToLeft
    readonly property color quiet: theme.colors.light_foreground || theme.foreground
    readonly property color wrong: theme.colors.red || theme.foreground
    readonly property bool done: backend.stage === "Done"
    // A short word on what just happened, gone after a moment.
    property string notice: ""
    property bool leaving: false

    function start() {
        if (startButton.enabled && !backend.running)
            backend.start(urlField.text)
    }
    function stageText() {
        switch (backend.stage) {
        case "LookingUp": return qsTr("Looking up the video")
        case "Downloading": return qsTr("Downloading")
        case "FetchingModel": return qsTr("Downloading the speech models, just this once")
        case "Preparing": return qsTr("Preparing the sound")
        case "Transcribing": return qsTr("Transcribing")
        case "FindingSpeakers": return qsTr("Telling the speakers apart")
        case "Done": return qsTr("Done")
        case "Failed": return qsTr("That didn't work")
        case "Cancelled": return qsTr("Stopped")
        }
        return ""
    }
    function resultText() {
        if (!backend.canStart)
            return backend.transcript ? qsTr("Pick at least one format for the transcript.") : qsTr("Pick at least one.")
        if (backend.transcript && backend.video)
            return qsTr("Saves the video with sound and the transcript.")
        if (backend.transcript)
            return backend.keepAudio ? qsTr("Saves the audio and the transcript.") : qsTr("Saves only the transcript.")
        if (backend.audio && backend.video)
            return qsTr("Saves the video with sound.")
        return backend.video ? qsTr("Saves the video without sound.") : qsTr("Saves only the audio.")
    }
    function modelName(key) {
        switch (key) {
        case "whisper": return "Whisper turbo"
        case "parakeet": return "Parakeet Ultra"
        }
        return qsTr("Speaker recognition")
    }
    function modelNote(key) {
        switch (key) {
        case "whisper": return qsTr("Most complete, 100 languages")
        case "parakeet": return qsTr("Twice as fast, 25 languages")
        }
        return qsTr("Tells up to 8 voices apart")
    }
    function number(value) {
        return value.toLocaleString(Qt.locale(translator.language), 'f', 0)
    }
    function fileName(path) {
        return path.substring(path.lastIndexOf("/") + 1)
    }

    // The link field has the keyboard most of the time, so nothing here is a
    // bare letter.
    Shortcut { sequence: "Ctrl+Return"; onActivated: win.start() }
    Shortcut { sequence: "Ctrl+1"; enabled: !backend.running; onActivated: backend.transcript = !backend.transcript }
    Shortcut { sequence: "Ctrl+2"; enabled: !backend.running; onActivated: backend.audio = !backend.audio }
    Shortcut { sequence: "Ctrl+3"; enabled: !backend.running; onActivated: backend.video = !backend.video }
    Shortcut { sequence: "Ctrl+D"; enabled: !backend.running; onActivated: backend.chooseFolder() }
    Shortcut { sequence: "Ctrl+M"; onActivated: modelsDialog.opened ? modelsDialog.close() : modelsDialog.open() }
    Shortcut { sequence: "Ctrl+O"; onActivated: backend.openTranscript() }
    Shortcut { sequence: "Ctrl+Shift+O"; onActivated: backend.openFolder() }
    Shortcut { sequence: "Ctrl+Shift+C"; onActivated: backend.copyTranscript() }
    Shortcut { sequence: "Escape"; enabled: backend.running && !stopDialog.visible; onActivated: stopDialog.ask(false) }
    Shortcut { sequence: "F1"; onActivated: help.opened ? help.close() : help.open() }
    Shortcut { sequence: "Ctrl+?"; onActivated: help.opened ? help.close() : help.open() }
    Shortcut { sequence: "Ctrl+W"; onActivated: win.close() }
    Shortcut { sequence: "Ctrl+Q"; onActivated: win.close() }

    onClosing: (close) => {
        if (backend.running && !win.leaving) {
            close.accepted = false
            stopDialog.ask(true)
        }
    }

    Timer { id: noticeTimer; interval: 4000; onTriggered: win.notice = "" }
    Connections {
        target: backend
        function onCopied() { win.notice = qsTr("Copied"); noticeTimer.restart() }
        function onNamed() { win.notice = qsTr("Saved in the transcript"); noticeTimer.restart() }
        function onProblem(message) { win.notice = message; noticeTimer.restart() }
    }

    // A caption that reads on the accent, whatever color the theme gives it.
    component AccentButton: Button {
        id: accentButton
        highlighted: true
        Material.roundedScale: theme.radius
        contentItem: Label {
            text: accentButton.text
            font: accentButton.font
            color: theme.accentForeground
            opacity: accentButton.enabled ? 1 : 0.6
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
    }
    component PlainButton: Button {
        flat: true
        Material.roundedScale: theme.radius
        Material.foreground: theme.accent
    }

    component Choice: ComboBox {
        id: choice
        // The field's own height, so a row of these and checkboxes lines up.
        implicitHeight: 40
        topInset: 0
        bottomInset: 0
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: "transparent"
            border.color: choice.activeFocus ? theme.accent : theme.colors.selection || theme.foreground
            radius: Math.min(4, theme.radius)
        }
        popup.background: Rectangle {
            color: theme.colors.lighter_background || theme.background
            border.color: theme.colors.selection || theme.foreground
            radius: Math.min(4, theme.radius)
        }
    }

    // Right-to-left languages mirror the window; the Translator sets the
    // application's layout direction.
    Flickable {
        anchors.fill: parent
        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true
        // A tiled window can be lower than a long title and its warnings need.
        contentHeight: Math.max(height, content.implicitHeight + 64)
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar {}

        ColumnLayout {
            id: content
            y: 32
            height: parent.height - 64
            anchors.horizontalCenter: parent.horizontalCenter
            width: Math.min(600, win.width - 64)
            spacing: 12

            TextField {
                id: urlField
                objectName: "urlField"
                Layout.fillWidth: true
                placeholderText: qsTr("Link to a video")
                text: initialUrl
                focus: true
                enabled: !backend.running
                selectByMouse: true
                inputMethodHints: Qt.ImhUrlCharactersOnly
                // A link reads left to right in every language.
                horizontalAlignment: TextInput.AlignLeft
                onAccepted: win.start()
            }

            RowLayout {
                // A checkbox pads its box; this lines it up with the field.
                Layout.leftMargin: -8
                spacing: 20
                enabled: !backend.running

                CheckBox {
                    objectName: "transcriptBox"
                    text: qsTr("Transcript")
                    checked: backend.transcript
                    onToggled: backend.transcript = checked
                }
                CheckBox {
                    objectName: "audioBox"
                    text: qsTr("Audio")
                    // The transcript is made from it.
                    enabled: !backend.transcript
                    checked: backend.audio
                    onToggled: backend.audio = checked
                }
                CheckBox {
                    objectName: "videoBox"
                    text: qsTr("Video")
                    checked: backend.video
                    onToggled: backend.video = checked
                }
                Item { Layout.fillWidth: true }
                CheckBox {
                    objectName: "keepAudioBox"
                    text: qsTr("Keep the audio file")
                    visible: backend.transcript && !backend.video
                    checked: backend.keepAudio
                    onToggled: backend.keepAudio = checked
                }
            }

            Label {
                objectName: "resultText"
                Layout.fillWidth: true
                text: win.resultText()
                color: win.quiet
                wrapMode: Text.Wrap
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 12
                visible: backend.transcript
                enabled: !backend.running

                Choice {
                    objectName: "modelChoice"
                    Layout.fillWidth: true
                    Layout.minimumWidth: 150
                    readonly property list<string> keys: ["whisper", "parakeet"]
                    model: keys.map(key => win.modelName(key) + " · " + win.modelNote(key))
                    displayText: win.modelName(backend.model)
                    popup.width: Math.max(width, 420)
                    currentIndex: keys.indexOf(backend.model)
                    onActivated: index => backend.model = keys[index]
                    Accessible.name: qsTr("Speech model")
                }
                CheckBox {
                    objectName: "speakersBox"
                    text: qsTr("Tell speakers apart")
                    checked: backend.speakers
                    onToggled: backend.speakers = checked
                }
                PlainButton {
                    objectName: "modelsButton"
                    text: qsTr("Models…")
                    onClicked: modelsDialog.open()
                }
            }

            RowLayout {
                Layout.leftMargin: -8
                spacing: 20
                visible: backend.transcript
                enabled: !backend.running

                CheckBox {
                    objectName: "markdownBox"
                    text: "Markdown"
                    checked: backend.markdown
                    onToggled: backend.markdown = checked
                }
                CheckBox {
                    objectName: "textBox"
                    text: "TXT"
                    checked: backend.text
                    onToggled: backend.text = checked
                }
                CheckBox {
                    objectName: "subtitlesBox"
                    text: "SRT"
                    checked: backend.subtitles
                    onToggled: backend.subtitles = checked
                }
                Item { Layout.fillWidth: true }
                CheckBox {
                    objectName: "timestampsBox"
                    text: qsTr("Timestamps")
                    // Subtitles can't be without.
                    enabled: backend.markdown || backend.text
                    checked: backend.timestamps
                    onToggled: backend.timestamps = checked
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 12
                visible: backend.video || (backend.audio && (!backend.transcript || backend.keepAudio))
                enabled: !backend.running

                Choice {
                    objectName: "resolutionChoice"
                    Layout.fillWidth: true
                    Layout.minimumWidth: 150
                    visible: backend.video
                    readonly property list<int> lines: [720, 1080, 1440, 2160, 0]
                    model: lines.map(each => each ? qsTr("Up to %1p").arg(each) : qsTr("Best resolution"))
                    currentIndex: lines.indexOf(backend.maxResolution)
                    onActivated: index => backend.maxResolution = lines[index]
                    Accessible.name: qsTr("Resolution")
                }
                CheckBox {
                    objectName: "compatibleBox"
                    Layout.leftMargin: backend.video ? 0 : -8
                    // The endings of the files it makes.
                    text: qsTr("Plays on any device (%1)").arg(backend.video ? "MP4" : "M4A")
                    checked: backend.compatible
                    onToggled: backend.compatible = checked
                }
                Item { Layout.fillWidth: !backend.video }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                enabled: !backend.running

                Label { text: qsTr("Save to"); color: win.quiet }
                Label {
                    objectName: "folder"
                    Layout.fillWidth: true
                    text: backend.shortPath(backend.outputDirectory)
                    elide: Text.ElideMiddle
                }
                PlainButton {
                    text: qsTr("Change…")
                    onClicked: backend.chooseFolder()
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 16

                AccentButton {
                    id: startButton
                    objectName: "startButton"
                    text: qsTr("Start")
                    visible: !backend.running
                    enabled: backend.canStart && urlField.text.trim() !== ""
                    onClicked: win.start()
                }
                PlainButton {
                    objectName: "stopButton"
                    text: qsTr("Stop")
                    visible: backend.running
                    onClicked: stopDialog.ask(false)
                }
                Label {
                    objectName: "modelNotice"
                    Layout.fillWidth: true
                    visible: backend.missingMegabytes > 0 && !backend.running
                    text: qsTr("Downloads the speech models first, once (%1 MB).").arg(win.number(backend.missingMegabytes))
                    color: win.quiet
                    wrapMode: Text.Wrap
                }
            }

            // What the job is doing, and then what came of it.
            Rectangle {
                objectName: "job"
                Layout.fillWidth: true
                Layout.topMargin: 8
                Layout.preferredHeight: jobColumn.implicitHeight + 40
                Layout.maximumHeight: Layout.preferredHeight
                visible: backend.stage !== "Idle"
                color: theme.colors.lighter_background || theme.background
                radius: theme.radius

                ColumnLayout {
                    id: jobColumn
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.margins: 20
                    spacing: 10

                    Label {
                        objectName: "jobTitle"
                        Layout.fillWidth: true
                        visible: text !== ""
                        text: backend.title
                        textFormat: Text.PlainText
                        font.pixelSize: 18
                        elide: Text.ElideRight
                        maximumLineCount: 2
                        wrapMode: Text.Wrap
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        Label {
                            objectName: "stageText"
                            Layout.fillWidth: true
                            text: win.stageText()
                            color: backend.stage === "Failed" ? win.wrong : win.done ? theme.accent : win.quiet
                            elide: Text.ElideRight
                        }
                        Label {
                            visible: backend.running && backend.progress >= 0
                            text: qsTr("%1%").arg(win.number(Math.floor(backend.progress * 100)))
                            color: win.quiet
                        }
                    }
                    ProgressBar {
                        objectName: "progress"
                        Layout.fillWidth: true
                        visible: backend.running
                        indeterminate: backend.progress < 0
                        value: Math.max(0, backend.progress)
                    }
                    Label {
                        objectName: "failure"
                        Layout.fillWidth: true
                        visible: backend.stage === "Failed"
                        text: backend.failure
                        textFormat: Text.PlainText
                        wrapMode: Text.Wrap
                        maximumLineCount: 6
                        elide: Text.ElideRight
                    }
                    Repeater {
                        model: win.done ? backend.warnings : []
                        delegate: Label {
                            required property string modelData
                            Layout.fillWidth: true
                            text: modelData
                            color: theme.colors.yellow || theme.foreground
                            wrapMode: Text.Wrap
                        }
                    }
                    Repeater {
                        model: win.done ? [...backend.transcriptPaths, backend.mediaPath].filter(path => path !== "") : []
                        delegate: Label {
                            required property string modelData
                            Layout.fillWidth: true
                            text: win.fileName(modelData)
                            textFormat: Text.PlainText
                            color: win.quiet
                            elide: Text.ElideMiddle
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        visible: win.done
                        spacing: 8

                        PlainButton {
                            objectName: "openButton"
                            text: qsTr("Open transcript")
                            visible: backend.transcriptPaths.length > 0
                            onClicked: backend.openTranscript()
                        }
                        PlainButton {
                            objectName: "copyButton"
                            text: qsTr("Copy transcript")
                            visible: backend.transcriptPaths.length > 0
                            onClicked: backend.copyTranscript()
                        }
                        PlainButton {
                            text: qsTr("Open folder")
                            onClicked: backend.openFolder()
                        }
                        Item { Layout.fillWidth: true }
                    }

                    // Who is who, with something each one says to tell by.
                    Label {
                        objectName: "voicesHint"
                        Layout.fillWidth: true
                        Layout.topMargin: 8
                        visible: voices.count > 0
                        text: qsTr("Name the speakers. Two with the same name become one.")
                        color: win.quiet
                        wrapMode: Text.Wrap
                    }
                    Repeater {
                        id: voices
                        // The count, so a change doesn't rebuild the field someone is in.
                        model: win.done ? backend.voices.length : 0
                        delegate: RowLayout {
                            id: voice
                            required property int index
                            readonly property var details: backend.voices[index] || { name: "", share: 0, sample: "" }
                            Layout.fillWidth: true
                            spacing: 12

                            TextField {
                                id: nameField
                                objectName: "voiceName" + voice.index
                                Layout.preferredWidth: 170
                                implicitHeight: 40
                                topPadding: 8
                                bottomPadding: 8
                                text: voice.details.name
                                selectByMouse: true
                                maximumLength: 60
                                Accessible.name: qsTr("Name of the speaker")
                                onActiveFocusChanged: if (activeFocus) selectAll()
                                onEditingFinished: {
                                    if (text !== voice.details.name)
                                        backend.nameVoice(voice.index, text)
                                    // Typing ended the binding; the name may have been tidied.
                                    text = Qt.binding(() => voice.details.name)
                                }
                            }
                            Label {
                                Layout.preferredWidth: 40
                                horizontalAlignment: Text.AlignRight
                                text: qsTr("%1%").arg(win.number(Math.round(voice.details.share * 100)))
                                color: win.quiet
                            }
                            Label {
                                Layout.fillWidth: true
                                text: voice.details.sample
                                textFormat: Text.PlainText
                                color: win.quiet
                                elide: Text.ElideRight
                            }
                        }
                    }
                }
            }

            Label {
                objectName: "notice"
                Layout.fillWidth: true
                visible: text !== ""
                text: win.notice
                textFormat: Text.PlainText
                color: theme.accent
                wrapMode: Text.Wrap
            }

            Item { Layout.fillHeight: true }

            Label {
                Layout.fillWidth: true
                text: qsTr("F1 shows the shortcuts")
                color: win.quiet
                font.pixelSize: 12
                horizontalAlignment: Text.AlignHCenter
            }
        }
    }

    // Dismissing it keeps the job going, so nothing is lost by accident.
    Dialog {
        id: stopDialog
        objectName: "stopDialog"
        property bool closing: false
        function ask(windowIsClosing) {
            closing = windowIsClosing
            open()
        }
        anchors.centerIn: Overlay.overlay
        modal: true
        Overlay.modal: Rectangle { color: "#99000000" }
        padding: 24
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }
        Connections {
            target: backend
            // The job can end while the question is up.
            function onJobChanged() { if (!backend.running) stopDialog.close() }
        }

        ColumnLayout {
            spacing: 20
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label {
                Layout.preferredWidth: 380
                text: stopDialog.closing
                      ? qsTr("Still working. Go on in the background? You'll get a notification when it's done.")
                      : qsTr("Stop? Files that are already finished stay in the folder.")
                wrapMode: Text.Wrap
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                spacing: 8

                PlainButton {
                    objectName: "confirmStop"
                    text: qsTr("Stop")
                    Material.foreground: win.wrong
                    onClicked: {
                        const closing = stopDialog.closing
                        stopDialog.close()
                        backend.cancel()
                        if (closing) {
                            win.leaving = true
                            win.close()
                        }
                    }
                }
                AccentButton {
                    objectName: "goOn"
                    text: qsTr("Keep going")
                    focus: true
                    onClicked: {
                        const closing = stopDialog.closing
                        stopDialog.close()
                        if (closing) {
                            win.leaving = true
                            win.close()
                        }
                    }
                }
            }
        }
    }

    Dialog {
        id: modelsDialog
        objectName: "modelsDialog"
        anchors.centerIn: Overlay.overlay
        modal: true
        Overlay.modal: Rectangle { color: "#99000000" }
        padding: 24
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }

        ColumnLayout {
            spacing: 16
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label { text: qsTr("Speech models"); font.pixelSize: 18 }
            Label {
                Layout.preferredWidth: 430
                text: qsTr("They run on this machine. A transcript downloads those it needs by itself.")
                color: win.quiet
                wrapMode: Text.Wrap
            }
            Repeater {
                model: backend.models.length
                delegate: RowLayout {
                    id: entry
                    required property int index
                    readonly property var details: backend.models[index]
                    Layout.fillWidth: true
                    spacing: 16

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 2
                        // A layout grows no wider than what is in it may.
                        Label { Layout.fillWidth: true; text: win.modelName(entry.details.key) }
                        Label {
                            Layout.fillWidth: true
                            text: win.modelNote(entry.details.key)
                            color: win.quiet
                            font.pixelSize: 12
                        }
                    }
                    Label {
                        text: entry.details.downloading ? qsTr("%1%").arg(win.number(Math.floor(backend.modelProgress * 100)))
                                                        : qsTr("%1 MB").arg(win.number(entry.details.megabytes))
                        color: win.quiet
                    }
                    PlainButton {
                        objectName: "model-" + entry.details.key
                        Layout.preferredWidth: 130
                        enabled: !backend.running
                        text: entry.details.downloading ? qsTr("Stop") : entry.details.present ? qsTr("Remove") : qsTr("Download")
                        onClicked: {
                            if (entry.details.downloading)
                                backend.cancelModelDownload()
                            else if (entry.details.present)
                                backend.removeModel(entry.details.key)
                            else
                                backend.downloadModel(entry.details.key)
                        }
                    }
                }
            }
            PlainButton {
                Layout.alignment: Qt.AlignRight
                text: qsTr("Close")
                focus: true
                onClicked: modelsDialog.close()
            }
        }
    }

    Popup {
        id: help
        objectName: "help"
        anchors.centerIn: Overlay.overlay
        modal: true
        Overlay.modal: Rectangle { color: "#99000000" }
        focus: true
        padding: 24
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }

        ColumnLayout {
            spacing: 8
            // A popup is not an Item and doesn't inherit the window's
            // mirroring, so its content opts in.
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Repeater {
                model: [
                    { keys: "Enter", action: qsTr("Start") },
                    { keys: "Esc", action: qsTr("Stop") },
                    { keys: "Ctrl+1", action: qsTr("Transcript on or off") },
                    { keys: "Ctrl+2", action: qsTr("Audio on or off") },
                    { keys: "Ctrl+3", action: qsTr("Video on or off") },
                    { keys: "Ctrl+D", action: qsTr("Change the folder") },
                    { keys: "Ctrl+M", action: qsTr("Speech models") },
                    { keys: "Ctrl+O", action: qsTr("Open transcript") },
                    { keys: "Ctrl+Shift+C", action: qsTr("Copy transcript") },
                    { keys: "Ctrl+Shift+O", action: qsTr("Open folder") },
                    { keys: "F1", action: qsTr("Show or hide the shortcuts") },
                    { keys: "Ctrl+Q", action: qsTr("Quit") }
                ]
                delegate: RowLayout {
                    required property var modelData
                    spacing: 24

                    Label {
                        Layout.preferredWidth: 110
                        text: modelData.keys
                        color: theme.accent
                        font.bold: true
                    }
                    Label { text: modelData.action }
                }
            }
        }
    }
}

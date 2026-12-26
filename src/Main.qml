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
    readonly property bool done: backend.stage === "Done"
    // The link leads to several videos, and these are the ones to choose from.
    readonly property bool listShown: backend.listed && (backend.list.total > 0 || backend.stage === "Listing")
    // Then the choices are made, and the list needs their place.
    readonly property bool working: backend.running && backend.listProgress.count > 0
    // The list below is still that of the link above it.
    readonly property bool listed: backend.listed && backend.list.total > 0
                                   && backend.isListed(urlField.text, playlistBox.visible && playlistBox.checked)
    // It is about the user's own files. All there is to get of those is a
    // transcript, whatever is chosen for links.
    readonly property bool local: backend.isLocal(urlField.text) || (backend.listOfFiles && urlField.text.trim() === "")
    readonly property bool transcript: win.local || backend.transcript
    readonly property bool canStart: win.local ? backend.markdown || backend.text || backend.subtitles : backend.canStart
    // A short word on what just happened, gone after a moment.
    property string notice: ""
    property bool leaving: false

    function start() {
        if (startButton.enabled && !backend.running)
            backend.start(urlField.text, playlistBox.visible && playlistBox.checked)
        // With no link there is only one thing to go on with.
        else if (unfinished.visible && urlField.text.trim() === "")
            backend.resume()
    }
    function stop() {
        // A list that is long enough already is there to use.
        if (backend.stage === "Listing")
            backend.cancel()
        else
            stopDialog.ask(false)
    }
    function stageText() {
        switch (backend.stage) {
        case "LookingUp": return qsTr("Looking up the link")
        case "Pausing": return qsTr("A short pause, so that YouTube doesn't block")
        case "Offline": return qsTr("No connection, trying again soon")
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
        if (!win.canStart)
            return win.transcript ? qsTr("Pick at least one format for the transcript.") : qsTr("Pick at least one.")
        if (win.local)
            return qsTr("Saves only the transcript. Your own files stay as they are.")
        if (backend.transcript && backend.video)
            return qsTr("Saves the video with sound and the transcript.")
        if (backend.transcript)
            return backend.keepAudio ? qsTr("Saves the audio and the transcript.") : qsTr("Saves only the transcript.")
        if (backend.audio && backend.video)
            return qsTr("Saves the video with sound.")
        return backend.video ? qsTr("Saves the video without sound.") : qsTr("Saves only the audio.")
    }
    function loginNote() {
        switch (backend.loginState) {
        // Of interest to who just looked for one.
        case "Nowhere": return loginChoice.activeFocus ? qsTr("No browser is signed in to YouTube.") : ""
        case "Checking": return qsTr("Checking the login")
        case "Good": return qsTr("Signed in. YouTube can suspend an account that downloads a lot, so a list starts a video every 10 seconds at most.")
        case "Bad": return backend.loginProblem
        }
        return ""
    }
    function sectionName(name) {
        switch (name) {
        case "videos": return qsTr("Videos")
        case "streams": return qsTr("Live")
        case "shorts": return qsTr("Shorts")
        }
        return name
    }
    // What came of a list, like "12 saved · 1 didn't work".
    function summary(progress) {
        const parts = []
        if (progress.saved > 0)
            parts.push(qsTr("%Ln saved", "", progress.saved))
        if (progress.skipped > 0)
            parts.push(qsTr("%Ln already there", "", progress.skipped))
        if (progress.failed > 0)
            parts.push(qsTr("%Ln didn't work", "", progress.failed))
        return parts.join(" · ")
    }
    // Roughly, because it is a guess.
    function timeLeft(ms) {
        const minutes = ms / 60000
        if (minutes < 1)
            return qsTr("less than a minute left")
        if (minutes < 57.5)
            return qsTr("about %1 min left").arg(win.number(minutes < 10 ? Math.ceil(minutes) : Math.round(minutes / 5) * 5))
        const tens = Math.round(minutes / 10)
        const hours = Math.floor(tens / 6)
        if (minutes >= 600 || tens % 6 === 0)
            return qsTr("about %1 h left").arg(win.number(minutes >= 600 ? Math.round(minutes / 60) : hours))
        return qsTr("about %1 h %2 min left").arg(win.number(hours)).arg(win.number(tens % 6 * 10))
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
    Shortcut { sequence: "Ctrl+1"; enabled: !backend.running && !win.local; onActivated: backend.transcript = !backend.transcript }
    Shortcut { sequence: "Ctrl+2"; enabled: !backend.running && !win.local; onActivated: backend.audio = !backend.audio }
    Shortcut { sequence: "Ctrl+3"; enabled: !backend.running && !win.local; onActivated: backend.video = !backend.video }
    Shortcut { sequence: "Ctrl+D"; enabled: !backend.running; onActivated: backend.chooseFolder() }
    Shortcut { sequence: "Ctrl+L"; enabled: !backend.running; onActivated: backend.chooseFiles() }
    Shortcut {
        sequence: "Ctrl+B"
        enabled: !backend.running && !win.local
        onActivated: {
            loginChoice.forceActiveFocus()
            loginChoice.popup.open()
        }
    }
    Shortcut { sequence: "Ctrl+M"; onActivated: modelsDialog.opened ? modelsDialog.close() : modelsDialog.open() }
    Shortcut { sequence: "Ctrl+O"; onActivated: backend.openTranscript() }
    Shortcut { sequence: "Ctrl+Shift+O"; onActivated: backend.openFolder() }
    Shortcut { sequence: "Ctrl+Shift+C"; onActivated: backend.copyTranscript() }
    Shortcut {
        sequence: "Escape"
        // It closes what is open first.
        enabled: backend.running && ![stopDialog, searchDialog, joinDialog, voicesDialog, modelsDialog, help].some(each => each.visible)
        onActivated: win.stop()
    }
    Shortcut { sequence: "Ctrl+Shift+F"; onActivated: searchDialog.opened ? searchDialog.close() : searchDialog.open() }
    Shortcut { sequence: "Ctrl+J"; enabled: joinButton.visible; onActivated: joinDialog.opened ? joinDialog.close() : joinDialog.open() }
    Shortcut { sequence: "Ctrl+R"; enabled: win.listShown && !backend.running; onActivated: backend.reload() }
    Shortcut { sequence: "Ctrl+F"; enabled: win.listShown; onActivated: filterField.forceActiveFocus() }
    Shortcut { sequence: "Ctrl+N"; enabled: win.listShown; onActivated: videos.nameSpeakers() }
    Shortcut { sequence: "F1"; onActivated: help.opened ? help.close() : help.open() }
    Shortcut { sequence: "Ctrl+?"; onActivated: help.opened ? help.close() : help.open() }
    Shortcut { sequence: "Ctrl+W"; onActivated: win.close() }
    Shortcut { sequence: "Ctrl+Q"; onActivated: win.close() }

    onClosing: (close) => {
        if (backend.stage === "Listing") {
            backend.cancel()
        } else if (backend.running && !win.leaving) {
            close.accepted = false
            stopDialog.ask(true)
        }
    }

    Timer { id: noticeTimer; interval: 4000; onTriggered: win.notice = "" }
    Connections {
        target: backend
        function onTaken(link, playlist) {
            urlField.text = link
            playlistBox.checked = playlist
            urlField.forceActiveFocus()
        }
        function onCopied() { win.notice = qsTr("Copied"); noticeTimer.restart() }
        function onNamed() { win.notice = qsTr("Saved in the transcript"); noticeTimer.restart() }
        function onNamedInAll(count) {
            win.notice = count > 0 ? qsTr("Named in %Ln more transcripts", "", count) : qsTr("No other transcript has an unnamed main voice")
            noticeTimer.restart()
        }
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
        Material.foreground: theme.accentText
    }

    component Choice: ComboBox {
        id: choice
        // The field's own height, so a row of these and checkboxes lines up.
        implicitHeight: 40
        topInset: 0
        bottomInset: 0
        Material.roundedScale: theme.radius
        // Material's own is a text field, which cuts a long text off.
        contentItem: Label {
            leftPadding: choice.mirrored ? 0 : 16
            rightPadding: choice.mirrored ? 16 : 0
            text: choice.displayText
            textFormat: Text.PlainText
            font: choice.font
            color: choice.enabled ? theme.foreground : theme.quietText
            opacity: choice.enabled ? 1 : 0.6
            elide: Text.ElideRight
            horizontalAlignment: Text.AlignLeft
            verticalAlignment: Text.AlignVCenter
        }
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

    // Who is who, with something each one says to tell by.
    component VoiceNames: ColumnLayout {
        id: voiceNames
        property bool shown: true
        Layout.fillWidth: true
        visible: voices.count > 0
        spacing: 10

        Label {
            objectName: "voicesHint"
            Layout.fillWidth: true
            text: qsTr("Name the speakers. Two with the same name become one.")
            color: theme.quietText
            wrapMode: Text.Wrap
        }
        Repeater {
            id: voices
            // The count, so a change doesn't rebuild the field someone is in.
            model: voiceNames.shown ? backend.voices.length : 0
            delegate: RowLayout {
                id: voice
                required property int index
                readonly property var details: backend.voices[index] || { name: "", share: 0, sample: "" }
                Layout.fillWidth: true
                spacing: 12

                TextField {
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
                    text: qsTr("%1%").arg(Math.round(voice.details.share * 100).toLocaleString(Qt.locale(translator.language), 'f', 0))
                    color: theme.quietText
                }
                Label {
                    Layout.fillWidth: true
                    text: voice.details.sample
                    textFormat: Text.PlainText
                    color: theme.quietText
                    elide: Text.ElideRight
                }
            }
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

            // A list that was cut off, by a shutdown say.
            Rectangle {
                id: unfinished
                objectName: "unfinished"
                readonly property var details: backend.unfinished
                Layout.fillWidth: true
                Layout.bottomMargin: 8
                Layout.preferredHeight: unfinishedColumn.implicitHeight + 32
                visible: details.count > 0 && !backend.running && !win.listShown
                color: theme.colors.lighter_background || theme.background
                radius: theme.radius

                ColumnLayout {
                    id: unfinishedColumn
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.leftMargin: 20
                    anchors.rightMargin: 8
                    spacing: 4

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 0
                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 4
                            Label {
                                Layout.fillWidth: true
                                text: unfinished.details.title || ""
                                textFormat: Text.PlainText
                                horizontalAlignment: Text.AlignLeft
                                elide: Text.ElideRight
                            }
                            Label {
                                objectName: "unfinishedText"
                                Layout.fillWidth: true
                                text: unfinished.visible ? (unfinished.details.files ? qsTr("Not finished: %1 of %2 files are done") : qsTr("Not finished: %1 of %2 videos are done"))
                                                           .arg(win.number(unfinished.details.done)).arg(win.number(unfinished.details.count)) : ""
                                color: theme.quietText
                                wrapMode: Text.Wrap
                            }
                        }
                        PlainButton {
                            objectName: "resumeButton"
                            text: qsTr("Continue")
                            onClicked: backend.resume()
                        }
                        PlainButton {
                            objectName: "dismissButton"
                            text: qsTr("Dismiss")
                            Material.foreground: theme.quietText
                            onClicked: backend.dismissUnfinished()
                        }
                    }
                    Label {
                        objectName: "unfinishedLogin"
                        Layout.fillWidth: true
                        Layout.rightMargin: 12
                        visible: (unfinished.details.login || "") !== "" && backend.login === ""
                        text: qsTr("It used the YouTube login from %1. If the videos need it, choose it again first.").arg(unfinished.details.login || "")
                        color: theme.quietText
                        wrapMode: Text.Wrap
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 12

                TextField {
                    id: urlField
                    objectName: "urlField"
                    Layout.fillWidth: true
                    placeholderText: backend.isLocal(text) ? qsTr("Your own file or folder") : qsTr("Link to a video, playlist or channel")
                    focus: true
                    enabled: !backend.running
                    selectByMouse: true
                    inputMethodHints: Qt.ImhUrlCharactersOnly
                    // A link reads left to right in every language.
                    horizontalAlignment: TextInput.AlignLeft
                    onAccepted: win.start()
                }
                // Whose eyes the link is seen with.
                Choice {
                    id: loginChoice
                    objectName: "loginChoice"
                    Layout.preferredWidth: 200
                    Layout.preferredHeight: urlField.height
                    visible: !win.working && !win.local
                    enabled: !backend.running
                    model: [qsTr("Without a login"), ...backend.logins.map(login => login.label)]
                    currentIndex: backend.logins.findIndex(login => login.key === backend.login) + 1
                    onActivated: index => backend.login = index > 0 ? backend.logins[index - 1].key : ""
                    popup.width: Math.max(width, 280)
                    popup.x: win.rightToLeft ? 0 : width - popup.width
                    Accessible.name: qsTr("YouTube login")
                    // Browsers are looked at only now, and again each time.
                    Connections {
                        target: loginChoice.popup
                        function onAboutToShow() { backend.findLogins() }
                    }
                }
            }
            Label {
                objectName: "loginNote"
                Layout.fillWidth: true
                visible: text !== "" && !win.working && !win.local
                text: win.loginNote()
                textFormat: Text.PlainText
                color: backend.loginState === "Bad" ? theme.failureText : theme.quietText
                wrapMode: Text.Wrap
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                visible: !win.working && (!win.listShown || win.local)
                enabled: !backend.running

                Label {
                    objectName: "filesHint"
                    Layout.fillWidth: true
                    text: qsTr("Or drop your own files here")
                    color: theme.quietText
                    elide: Text.ElideRight
                }
                PlainButton {
                    objectName: "filesButton"
                    text: qsTr("Choose files…")
                    onClicked: backend.chooseFiles()
                }
            }

            // What was made of this one before.
            RowLayout {
                id: before
                objectName: "before"
                Layout.fillWidth: true
                spacing: 8
                readonly property var details: {
                    backend.historyRevision
                    return backend.doneBefore(urlField.text)
                }
                // What came of it just now is said below.
                readonly property bool justNow: win.done && !backend.listed && backend.isCurrent(urlField.text)
                visible: details.day !== undefined && !justNow && !backend.running && !win.listed && !(playlistBox.visible && playlistBox.checked)

                Label {
                    objectName: "beforeText"
                    Layout.fillWidth: true
                    text: !before.visible ? ""
                          : !before.details.formats ? qsTr("There is no speech in it, so there is no transcript.")
                          : before.details.folder ? qsTr("Done before, on %1, in %2").arg(before.details.day + " (" + before.details.formats + ")").arg(before.details.folder)
                                                  : qsTr("Done before, on %1").arg(before.details.day + " (" + before.details.formats + ")")
                    textFormat: Text.PlainText
                    horizontalAlignment: Text.AlignLeft
                    color: theme.accentText
                    wrapMode: Text.Wrap
                }
                PlainButton {
                    objectName: "beforeButton"
                    text: qsTr("Open")
                    visible: (before.details.folder || "") !== ""
                    onClicked: backend.openDoneBefore(urlField.text)
                }
            }

            // A link copied while watching a playlist means either.
            CheckBox {
                id: playlistBox
                objectName: "playlistBox"
                Layout.leftMargin: -8
                visible: backend.isInPlaylist(urlField.text)
                enabled: !backend.running
                text: qsTr("The whole playlist, not just this video")
            }

            RowLayout {
                // A checkbox pads its box; this lines it up with the field.
                Layout.leftMargin: -8
                // The widest row, which would push the others out of a narrow window.
                spacing: win.width < 600 ? 8 : 20
                visible: !win.local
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
                color: theme.quietText
                wrapMode: Text.Wrap
            }

            GridLayout {
                Layout.fillWidth: true
                columnSpacing: 12
                rowSpacing: 4
                visible: win.transcript && !win.working
                readonly property bool narrow: width < 500
                columns: narrow ? 2 : 3
                enabled: !backend.running

                Choice {
                    objectName: "modelChoice"
                    Layout.fillWidth: true
                    Layout.preferredWidth: 150
                    readonly property list<string> keys: ["whisper", "parakeet"]
                    model: [...keys.map(key => win.modelName(key) + " · " + win.modelNote(key)), qsTr("Manage the models…")]
                    displayText: win.modelName(backend.model)
                    popup.width: Math.max(width, 420)
                    currentIndex: keys.indexOf(backend.model)
                    onActivated: index => {
                        if (index < keys.length) {
                            backend.model = keys[index]
                        } else {
                            currentIndex = Qt.binding(() => keys.indexOf(backend.model))
                            modelsDialog.open()
                        }
                    }
                    Accessible.name: qsTr("Speech model")
                }
                Choice {
                    objectName: "languageChoice"
                    Layout.fillWidth: true
                    Layout.preferredWidth: 190
                    // Those the model knows; the first few letters lead to one.
                    readonly property var languages: backend.languages(backend.model, translator.language)
                    readonly property int chosen: languages.findIndex(language => language.code === backend.language) + 1
                    model: [qsTr("Automatic language"), ...languages.map(language => language.name)]
                    // Other languages take the place of the chosen one.
                    onModelChanged: currentIndex = Qt.binding(() => chosen)
                    currentIndex: chosen
                    onActivated: index => backend.language = index > 0 ? languages[index - 1].code : ""
                    popup.width: Math.max(width, 240)
                    Accessible.name: qsTr("Language spoken")
                }
                CheckBox {
                    objectName: "speakersBox"
                    Layout.columnSpan: parent.narrow ? 2 : 1
                    Layout.leftMargin: parent.narrow ? -8 : 0
                    text: qsTr("Tell speakers apart")
                    checked: backend.speakers
                    onToggled: backend.speakers = checked
                }
            }

            RowLayout {
                Layout.leftMargin: -8
                spacing: 20
                visible: win.transcript && !win.working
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
                visible: !win.working && !win.local && (backend.video || (backend.audio && (!backend.transcript || backend.keepAudio)))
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

                Label { text: qsTr("Save to"); color: theme.quietText }
                Label {
                    objectName: "folder"
                    Layout.fillWidth: true
                    text: backend.shortPath(win.listed && backend.listFolder || backend.outputDirectory)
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
                    text: !win.listed ? qsTr("Start")
                          : win.local ? qsTr("Start %Ln files", "", backend.list.ticked)
                                      : qsTr("Start %Ln videos", "", backend.list.ticked)
                    visible: !backend.running
                    enabled: win.canStart && (win.listed ? backend.list.ticked > 0 : urlField.text.trim() !== "")
                    onClicked: win.start()
                }
                PlainButton {
                    objectName: "stopButton"
                    text: qsTr("Stop")
                    visible: backend.running
                    onClicked: win.stop()
                }
                Label {
                    objectName: "modelNotice"
                    Layout.fillWidth: true
                    visible: backend.missingMegabytes > 0 && !backend.running
                    text: qsTr("Downloads the speech models first, once (%1 MB).").arg(win.number(backend.missingMegabytes))
                    color: theme.quietText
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
                visible: !["Idle", "Listing", "Listed"].includes(backend.stage)
                color: theme.colors.lighter_background || theme.background
                radius: theme.radius

                ColumnLayout {
                    id: jobColumn
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.margins: 20
                    spacing: 10

                    // All of the list, and below it the video it is at.
                    RowLayout {
                        Layout.fillWidth: true
                        visible: win.working && backend.listProgress.count > 1
                        Label {
                            objectName: "totalText"
                            Layout.fillWidth: true
                            text: (win.local ? qsTr("File %1 of %2") : qsTr("Video %1 of %2")).arg(win.number(backend.listProgress.position + 1)).arg(win.number(backend.listProgress.count))
                                  + (backend.listProgress.failed > 0 ? " · " + qsTr("%Ln didn't work", "", backend.listProgress.failed) : "")
                            elide: Text.ElideRight
                        }
                        Label {
                            objectName: "totalLeft"
                            text: qsTr("%1%").arg(win.number(Math.floor(totalProgress.value * 100)))
                                  + (backend.listProgress.left >= 0 ? " · " + win.timeLeft(backend.listProgress.left) : "")
                            color: theme.quietText
                        }
                    }
                    ProgressBar {
                        id: totalProgress
                        objectName: "totalProgress"
                        Layout.fillWidth: true
                        Layout.bottomMargin: 8
                        visible: win.working && backend.listProgress.count > 1
                        value: backend.listProgress.count > 0 ? backend.listProgress.position / backend.listProgress.count : 0
                    }
                    Label {
                        objectName: "jobTitle"
                        Layout.fillWidth: true
                        // A list that ended has its name below.
                        visible: text !== "" && (win.working || !win.listShown)
                        text: backend.title
                        textFormat: Text.PlainText
                        horizontalAlignment: Text.AlignLeft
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
                            color: backend.stage === "Failed" ? theme.failureText : win.done ? theme.accentText : theme.quietText
                            elide: Text.ElideRight
                        }
                        Label {
                            visible: backend.running && backend.progress >= 0
                            text: qsTr("%1%").arg(win.number(Math.floor(backend.progress * 100)))
                            color: theme.quietText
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
                    Label {
                        objectName: "summary"
                        Layout.fillWidth: true
                        visible: text !== "" && !backend.running
                        text: backend.listProgress.count > 0 ? win.summary(backend.listProgress) : ""
                        color: theme.quietText
                        wrapMode: Text.Wrap
                    }
                    Repeater {
                        model: win.done ? backend.warnings : []
                        delegate: Label {
                            required property string modelData
                            Layout.fillWidth: true
                            text: modelData
                            color: theme.warningText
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
                            color: theme.quietText
                            elide: Text.ElideMiddle
                        }
                    }
                    RowLayout {
                        Layout.fillWidth: true
                        visible: win.done || (!backend.running && backend.listProgress.count > 0)
                        spacing: 8

                        PlainButton {
                            objectName: "openButton"
                            text: backend.listProgress.count > 0 ? qsTr("Open overview") : qsTr("Open transcript")
                            visible: backend.transcriptPaths.length > 0 || backend.listProgress.index !== ""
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

                    VoiceNames {
                        Layout.topMargin: 8
                        shown: win.done && !win.listShown
                    }
                }
            }

            // The videos of a playlist or channel, to pick from and then to follow.
            Rectangle {
                id: listCard
                objectName: "listCard"
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.topMargin: 8
                // Seven rows and what is above them; more when the window is taller.
                Layout.minimumHeight: listColumn.implicitHeight + 40
                Layout.preferredHeight: listColumn.implicitHeight + 40
                visible: win.listShown
                color: theme.colors.lighter_background || theme.background
                radius: theme.radius

                ColumnLayout {
                    id: listColumn
                    anchors.fill: parent
                    anchors.margins: 20
                    spacing: 8

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 12
                        Label {
                            objectName: "listTitle"
                            Layout.fillWidth: true
                            text: backend.listTitle || qsTr("Loading the list")
                            textFormat: Text.PlainText
                            // Said outright, so that a mirrored window turns it around too.
                            horizontalAlignment: Text.AlignLeft
                            font.pixelSize: 18
                            elide: Text.ElideRight
                        }
                        Label {
                            text: backend.listOfFiles ? qsTr("%Ln files", "", backend.list.total) : qsTr("%Ln videos", "", backend.list.total)
                            color: theme.quietText
                        }
                        PlainButton {
                            id: joinButton
                            objectName: "joinButton"
                            text: qsTr("One file…")
                            visible: backend.list.done > 0 && win.transcript
                            onClicked: joinDialog.open()
                        }
                        PlainButton {
                            objectName: "reloadButton"
                            text: qsTr("Reload")
                            visible: !backend.running
                            onClicked: backend.reload()
                        }
                    }
                    ProgressBar {
                        objectName: "listLoading"
                        Layout.fillWidth: true
                        visible: backend.stage === "Listing"
                        indeterminate: true
                    }
                    Label {
                        objectName: "listIncomplete"
                        Layout.fillWidth: true
                        visible: backend.listIncomplete
                        text: qsTr("Loading broke off, so videos may be missing here. Reload to try again.")
                        color: theme.warningText
                        wrapMode: Text.Wrap
                    }
                    RowLayout {
                        Layout.leftMargin: -8
                        spacing: 12
                        visible: sections.count > 1
                        enabled: !backend.running

                        Repeater {
                            id: sections
                            model: backend.list.sections.length
                            delegate: CheckBox {
                                required property int index
                                readonly property var details: backend.list.sections[index] || { name: "", count: 0, ticked: 0 }
                                objectName: "section-" + details.name
                                text: win.sectionName(details.name) + " · " + win.number(details.count)
                                tristate: true
                                checkState: [Qt.Unchecked, Qt.PartiallyChecked, Qt.Checked][details.ticked]
                                nextCheckState: () => checkState === Qt.Checked ? Qt.Unchecked : Qt.Checked
                                onClicked: {
                                    backend.list.tickSection(index, checkState === Qt.Checked)
                                    // Not all may be there to tick.
                                    checkState = Qt.binding(() => [Qt.Unchecked, Qt.PartiallyChecked, Qt.Checked][details.ticked])
                                }
                            }
                        }
                    }
                    GridLayout {
                        Layout.fillWidth: true
                        columnSpacing: 12
                        rowSpacing: 8
                        // The filter gets a line of its own in a narrow window.
                        readonly property bool narrow: width < 500
                        columns: narrow ? 2 : 3

                        TextField {
                            id: filterField
                            objectName: "filterField"
                            Layout.columnSpan: parent.narrow ? 2 : 1
                            Layout.fillWidth: true
                            implicitHeight: 40
                            topPadding: 8
                            bottomPadding: 8
                            placeholderText: activeFocus || text ? "" : qsTr("Filter by title")
                            Accessible.name: qsTr("Filter by title")
                            text: backend.list.filter
                            selectByMouse: true
                            onTextEdited: backend.list.filter = text
                            onAccepted: videos.forceActiveFocus()
                            Keys.onEscapePressed: event => {
                                event.accepted = text !== ""
                                backend.list.filter = ""
                            }
                        }
                        Choice {
                            objectName: "finishedChoice"
                            Layout.fillWidth: parent.narrow
                            Layout.preferredWidth: 190
                            // As in VideoList::Finished.
                            model: [qsTr("Finished: in place"), qsTr("Finished: at the end"), qsTr("Finished: hidden")]
                            currentIndex: backend.list.finished
                            onActivated: index => backend.list.finished = index
                            Accessible.name: qsTr("What is finished")
                        }
                        Choice {
                            objectName: "tickChoice"
                            Layout.fillWidth: parent.narrow
                            Layout.preferredWidth: 150
                            enabled: !backend.running
                            readonly property list<int> counts: [10, 25, 50, 100]
                            // Those are left alone by all the others.
                            readonly property bool offersBefore: backend.list.before > 0
                            model: [qsTr("All"), qsTr("None"), ...counts.map(each => qsTr("The first %1").arg(each)),
                                    ...(offersBefore ? [qsTr("Those done before")] : [])]
                            currentIndex: -1
                            displayText: qsTr("Select")
                            Accessible.name: qsTr("Select")
                            onActivated: index => {
                                if (index === counts.length + 2)
                                    backend.list.tickBefore()
                                else
                                    backend.list.tickFirst(index === 0 ? backend.list.total : index === 1 ? 0 : counts[index - 2])
                                currentIndex = -1
                            }
                        }
                    }
                    ListView {
                        id: videos
                        objectName: "videos"
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        Layout.leftMargin: -8
                        Layout.rightMargin: -8
                        implicitHeight: 7 * 36
                        clip: true
                        model: backend.list
                        boundsBehavior: Flickable.StopAtBounds
                        activeFocusOnTab: true
                        keyNavigationEnabled: true
                        ScrollBar.vertical: ScrollBar {}
                        Keys.onSpacePressed: backend.list.toggle(currentIndex)
                        Keys.onReturnPressed: win.start()

                        function nameSpeakers() {
                            if (count > 0)
                                voicesDialog.show(currentIndex)
                        }

                        Label {
                            objectName: "noVideos"
                            anchors.fill: parent
                            visible: videos.count === 0 && backend.list.total > 0
                            text: backend.list.filter ? qsTr("Nothing goes by that title.") : qsTr("All of these are finished.")
                            color: theme.quietText
                            wrapMode: Text.Wrap
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }

                        // Follows the work along.
                        Connections {
                            target: backend.list
                            function onCurrentRowChanged() {
                                if (backend.list.currentRow >= 0)
                                    videos.positionViewAtIndex(backend.list.currentRow, ListView.Contain)
                            }
                        }

                        delegate: Rectangle {
                            id: row
                            required property int index
                            required property string title
                            required property string duration
                            required property bool ticked
                            required property int videoState
                            required property string note
                            required property int speakers
                            required property string formats
                            required property string file
                            // As in VideoList::State.
                            readonly property bool before: videoState === 5
                            readonly property bool open: videoState === 0 || videoState === 3 || before
                            readonly property bool there: videoState === 1
                            readonly property bool working: videoState === 2
                            readonly property bool failed: videoState === 3

                            objectName: "video" + index
                            width: ListView.view.width
                            height: Math.max(36, texts.implicitHeight + 10)
                            radius: Math.min(4, theme.radius)
                            color: "transparent"
                            border.width: videos.activeFocus && videos.currentIndex === index ? 1 : 0
                            border.color: theme.accent

                            MouseArea {
                                anchors.fill: parent
                                enabled: row.there || (row.open && !backend.running)
                                cursorShape: enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
                                onClicked: {
                                    videos.currentIndex = row.index
                                    if (row.there)
                                        backend.openVideo(row.index)
                                    else
                                        backend.list.toggle(row.index)
                                }
                            }
                            RowLayout {
                                anchors.fill: parent
                                anchors.rightMargin: 14
                                spacing: 4

                                CheckBox {
                                    Layout.preferredWidth: 40
                                    // Its own height would push the row's text down.
                                    Layout.preferredHeight: 36
                                    visible: !row.there && !row.working
                                    enabled: row.open && !backend.running
                                    checked: row.ticked
                                    focusPolicy: Qt.NoFocus
                                    Accessible.name: row.title
                                    onClicked: backend.list.toggle(row.index)
                                }
                                Label {
                                    Layout.preferredWidth: 40
                                    visible: row.there
                                    text: "✓"
                                    color: theme.accentText
                                    font.bold: true
                                    horizontalAlignment: Text.AlignHCenter
                                }
                                BusyIndicator {
                                    Layout.preferredWidth: 40
                                    Layout.preferredHeight: 28
                                    visible: row.working
                                    running: visible
                                }
                                ColumnLayout {
                                    id: texts
                                    Layout.fillWidth: true
                                    spacing: 0
                                    Label {
                                        Layout.fillWidth: true
                                        text: row.title
                                        textFormat: Text.PlainText
                                        horizontalAlignment: Text.AlignLeft
                                        color: (row.open && !row.before) || row.working ? theme.foreground : theme.quietText
                                        elide: Text.ElideRight
                                    }
                                    Label {
                                        Layout.fillWidth: true
                                        visible: text !== ""
                                        text: row.note
                                        textFormat: Text.PlainText
                                        horizontalAlignment: Text.AlignLeft
                                        color: row.failed ? theme.failureText : theme.quietText
                                        font.pixelSize: 12
                                        elide: Text.ElideRight
                                    }
                                }
                                // In which formats it was ever saved.
                                Label {
                                    objectName: "formatsOf" + row.index
                                    Layout.leftMargin: 8
                                    visible: text !== ""
                                    text: row.formats
                                    color: theme.quietText
                                    font.pixelSize: 12
                                }
                                Label {
                                    objectName: "speakersOf" + row.index
                                    Layout.leftMargin: 8
                                    visible: row.there && row.speakers > 1
                                    text: qsTr("Speakers")
                                    color: theme.accentText
                                    Accessible.role: Accessible.Button
                                    Accessible.onPressAction: voicesDialog.show(row.index)
                                    MouseArea {
                                        anchors.fill: parent
                                        anchors.margins: -8
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: {
                                            videos.currentIndex = row.index
                                            voicesDialog.show(row.index)
                                        }
                                    }
                                }
                                // Its files are in another folder.
                                Label {
                                    objectName: "fileOf" + row.index
                                    Layout.leftMargin: 8
                                    visible: row.before && row.file !== ""
                                    text: qsTr("Open")
                                    color: theme.accentText
                                    Accessible.role: Accessible.Button
                                    Accessible.onPressAction: backend.openVideo(row.index)
                                    MouseArea {
                                        anchors.fill: parent
                                        anchors.margins: -8
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: {
                                            videos.currentIndex = row.index
                                            backend.openVideo(row.index)
                                        }
                                    }
                                }
                                Label {
                                    Layout.leftMargin: row.there && row.speakers > 1 ? 12 : 8
                                    text: row.there ? qsTr("Open") : row.duration
                                    color: row.there ? theme.accentText : theme.quietText
                                }
                            }
                        }
                    }
                }
            }

            Item { Layout.fillHeight: true; visible: !win.listShown }

            RowLayout {
                Layout.fillWidth: true
                PlainButton {
                    objectName: "searchButton"
                    Layout.leftMargin: -12
                    text: qsTr("Search transcripts")
                    onClicked: searchDialog.open()
                }
                Item { Layout.fillWidth: true }
                Label {
                    text: qsTr("F1 shows the shortcuts")
                    color: theme.quietText
                    font.pixelSize: 12
                }
            }
        }
    }

    // Takes files and folders from a file manager, and links from a browser.
    DropArea {
        id: dropArea
        objectName: "dropArea"
        anchors.fill: parent
        enabled: !backend.running
        // Never as a move, which some file managers follow up by deleting.
        onEntered: drag => {
            if (drag.hasUrls)
                drag.accept(Qt.CopyAction)
            else
                drag.accepted = false
        }
        onDropped: drop => {
            drop.accept(Qt.CopyAction)
            backend.take(drop.urls.map(url => String(url)))
        }

        Rectangle {
            objectName: "dropHint"
            anchors.fill: parent
            anchors.margins: 12
            visible: dropArea.containsDrag
            color: Qt.alpha(theme.background, 0.92)
            border.color: theme.accent
            border.width: 2
            radius: Math.min(12, theme.radius)

            Label {
                anchors.centerIn: parent
                width: Math.min(implicitWidth, parent.width - 48)
                text: qsTr("Drop files, a folder or a link")
                font.pixelSize: 18
                color: theme.accentText
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
            }
        }
    }

    // Over the rest, because a list can be longer than the window.
    Rectangle {
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 16
        width: Math.min(notice.implicitWidth + 32, parent.width - 32)
        height: notice.implicitHeight + 20
        // The dialog has it too.
        visible: win.notice !== "" && !voicesDialog.visible && !joinDialog.visible
        color: theme.colors.lighter_background || theme.background
        border.color: theme.accent
        radius: Math.min(8, theme.radius)

        Label {
            id: notice
            objectName: "notice"
            anchors.centerIn: parent
            width: parent.width - 32
            text: win.notice
            textFormat: Text.PlainText
            color: theme.accentText
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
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
                    Material.foreground: theme.failureText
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

    // Where something is said, in every transcript there is.
    Dialog {
        id: searchDialog
        objectName: "searchDialog"
        anchors.centerIn: Overlay.overlay
        width: Math.min(760, win.width - 32)
        height: win.height - 48
        modal: true
        Overlay.modal: Rectangle { color: "#99000000" }
        padding: 24
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }
        onOpened: {
            backend.search.refresh()
            searchField.forceActiveFocus()
            searchField.selectAll()
        }

        contentItem: ColumnLayout {
            spacing: 12
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            TextField {
                id: searchField
                objectName: "searchField"
                Layout.fillWidth: true
                placeholderText: qsTr("Search transcripts")
                selectByMouse: true
                text: backend.search.text
                onTextEdited: backend.search.text = text
                onAccepted: if (results.count > 0) results.forceActiveFocus()
                Keys.onDownPressed: if (results.count > 0) results.forceActiveFocus()
            }
            Label {
                objectName: "searchStatus"
                Layout.fillWidth: true
                text: backend.search.text.trim().length < 2 ? qsTr("Finds the paragraphs that have all of these words, or a phrase in quotes.")
                      : backend.search.busy ? qsTr("Searching")
                      : backend.search.passages === 0 ? qsTr("Nobody says that.")
                      : qsTr("%Ln passages", "", backend.search.passages) + " · " + qsTr("%Ln transcripts", "", backend.search.transcripts)
                        + (backend.search.passages > results.count ? " · " + qsTr("The first %1").arg(win.number(results.count)) : "")
                color: theme.quietText
                wrapMode: Text.Wrap
            }
            ListView {
                id: results
                objectName: "results"
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.leftMargin: -8
                Layout.rightMargin: -8
                clip: true
                model: backend.search
                boundsBehavior: Flickable.StopAtBounds
                activeFocusOnTab: true
                keyNavigationEnabled: true
                ScrollBar.vertical: ScrollBar {}
                Keys.onReturnPressed: backend.search.open(currentIndex)
                Keys.onUpPressed: event => {
                    if (currentIndex > 0)
                        event.accepted = false
                    else
                        searchField.forceActiveFocus()
                }

                delegate: Item {
                    id: result
                    required property int index
                    required property string title
                    required property string published
                    required property string time
                    required property string speaker
                    required property string passage
                    required property bool playable

                    objectName: "result" + index
                    width: ListView.view.width
                    height: resultColumn.implicitHeight

                    ColumnLayout {
                        id: resultColumn
                        width: parent.width
                        spacing: 0

                        RowLayout {
                            Layout.fillWidth: true
                            Layout.topMargin: result.index > 0 ? 16 : 0
                            Layout.bottomMargin: 4
                            Layout.leftMargin: 8
                            Layout.rightMargin: 14
                            visible: result.title !== ""
                            spacing: 12
                            Label {
                                Layout.fillWidth: true
                                text: result.title
                                textFormat: Text.PlainText
                                horizontalAlignment: Text.AlignLeft
                                font.bold: true
                                elide: Text.ElideRight
                            }
                            Label {
                                visible: text !== ""
                                text: result.published
                                color: theme.quietText
                                font.pixelSize: 12
                            }
                            Label {
                                objectName: "transcriptOf" + result.index
                                // Where the passages lead there themselves, it needs no other way.
                                visible: result.playable
                                text: qsTr("Transcript")
                                color: theme.accentText
                                Accessible.role: Accessible.Button
                                Accessible.onPressAction: backend.search.openTranscript(result.index)
                                MouseArea {
                                    anchors.fill: parent
                                    anchors.margins: -8
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: backend.search.openTranscript(result.index)
                                }
                            }
                        }
                        Rectangle {
                            objectName: "passage" + result.index
                            Layout.fillWidth: true
                            Layout.preferredHeight: passageRow.implicitHeight + 12
                            radius: Math.min(4, theme.radius)
                            color: passageArea.containsMouse ? theme.colors.lighter_background || theme.background : "transparent"
                            border.width: results.activeFocus && results.currentIndex === result.index ? 1 : 0
                            border.color: theme.accent
                            Accessible.role: Accessible.Button
                            Accessible.name: result.time
                            Accessible.onPressAction: backend.search.open(result.index)

                            MouseArea {
                                id: passageArea
                                anchors.fill: parent
                                hoverEnabled: true
                                cursorShape: Qt.PointingHandCursor
                                onClicked: {
                                    results.currentIndex = result.index
                                    backend.search.open(result.index)
                                }
                            }
                            RowLayout {
                                id: passageRow
                                anchors.left: parent.left
                                anchors.right: parent.right
                                anchors.verticalCenter: parent.verticalCenter
                                anchors.leftMargin: 8
                                anchors.rightMargin: 14
                                spacing: 12
                                Label {
                                    Layout.alignment: Qt.AlignTop
                                    Layout.preferredWidth: 64
                                    visible: text !== ""
                                    text: result.time
                                    color: theme.accentText
                                }
                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: 0
                                    Label {
                                        Layout.fillWidth: true
                                        visible: text !== ""
                                        text: result.speaker
                                        textFormat: Text.PlainText
                                        horizontalAlignment: Text.AlignLeft
                                        color: theme.quietText
                                        font.pixelSize: 12
                                        elide: Text.ElideRight
                                    }
                                    Label {
                                        Layout.fillWidth: true
                                        text: result.passage
                                        textFormat: Text.StyledText
                                        horizontalAlignment: Text.AlignLeft
                                        wrapMode: Text.Wrap
                                    }
                                }
                            }
                        }
                    }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                Label {
                    Layout.fillWidth: true
                    visible: results.count > 0
                    text: qsTr("A click opens the video at that point.")
                    color: theme.quietText
                    font.pixelSize: 12
                    wrapMode: Text.Wrap
                }
                Item { Layout.fillWidth: true; visible: results.count === 0 }
                PlainButton {
                    text: qsTr("Close")
                    onClicked: searchDialog.close()
                }
            }
        }
    }

    // All of a list's transcripts in as few files as a service takes.
    Dialog {
        id: joinDialog
        objectName: "joinDialog"
        readonly property bool saved: backend.joiner.saved.length > 0
        function measure() { backend.joiner.measure(backend.listFolder, joinTimestamps.checked) }
        anchors.centerIn: Overlay.overlay
        width: Math.min(520, win.width - 32)
        modal: true
        Overlay.modal: Rectangle { color: "#99000000" }
        padding: 24
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }
        onAboutToShow: measure()

        contentItem: ColumnLayout {
            spacing: 16
            LayoutMirroring.enabled: win.rightToLeft
            LayoutMirroring.childrenInherit: true

            Label { text: qsTr("All in one file"); font.pixelSize: 18 }
            Label {
                Layout.fillWidth: true
                text: qsTr("For AI services that don't take many files. An agent on this machine is better off with the folder and its overview.")
                color: theme.quietText
                wrapMode: Text.Wrap
            }
            Choice {
                id: joinChoice
                objectName: "joinChoice"
                Layout.fillWidth: true
                enabled: !backend.joiner.busy && !joinDialog.saved
                // The numbers are estimates.
                model: backend.joiner.choices.map(each => each.most === 0
                       ? qsTr("One file, about %1 tokens").arg(win.number(Number(each.tokens.toPrecision(2))))
                       : qsTr("Up to %1 tokens each: %Ln files", "", each.files).arg(win.number(each.most)))
                onModelChanged: currentIndex = 0
                Accessible.name: qsTr("Size of the files")
            }
            CheckBox {
                id: joinTimestamps
                objectName: "joinTimestamps"
                Layout.leftMargin: -8
                text: qsTr("Timestamps")
                checked: true
                enabled: !backend.joiner.busy && !joinDialog.saved
                onToggled: joinDialog.measure()
            }
            Label {
                objectName: "joinStatus"
                Layout.fillWidth: true
                text: win.notice !== "" ? win.notice
                      : backend.joiner.busy ? qsTr("A moment")
                      : joinDialog.saved ? qsTr("Saved as %Ln files:", "", backend.joiner.saved.length) + "\n" + backend.joiner.saved[0]
                      : backend.joiner.transcripts === 0 ? qsTr("There are no transcripts in Markdown or TXT.")
                      : qsTr("%Ln transcripts", "", backend.joiner.transcripts)
                textFormat: Text.PlainText
                color: joinDialog.saved ? theme.accentText : theme.quietText
                wrapMode: Text.Wrap
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                spacing: 8
                PlainButton {
                    text: qsTr("Close")
                    onClicked: joinDialog.close()
                }
                AccentButton {
                    objectName: "joinSave"
                    text: joinDialog.saved ? qsTr("Open folder") : qsTr("Save")
                    enabled: !backend.joiner.busy && backend.joiner.transcripts > 0
                    focus: true
                    onClicked: {
                        if (joinDialog.saved)
                            backend.openFolder()
                        else
                            backend.joiner.save(backend.joiner.choices[joinChoice.currentIndex].most)
                    }
                }
            }
        }
    }

    // The speakers of one video in the list.
    Dialog {
        id: voicesDialog
        objectName: "voicesDialog"
        function show(row) {
            backend.showVoices(row)
            if (backend.voices.length > 0) {
                open()
            } else {
                win.notice = qsTr("There is no transcript with several speakers.")
                noticeTimer.restart()
            }
        }
        anchors.centerIn: Overlay.overlay
        width: Math.min(640, win.width - 32)
        modal: true
        Overlay.modal: Rectangle { color: "#99000000" }
        padding: 24
        Material.roundedScale: theme.radius
        background: Rectangle {
            color: theme.background
            border.color: theme.colors.selection
            radius: theme.radius
        }

        contentItem: Flickable {
            implicitHeight: Math.min(contentHeight, win.height - 80)
            contentHeight: voicesColumn.implicitHeight
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}

            ColumnLayout {
                id: voicesColumn
                width: parent.width
                spacing: 16
                LayoutMirroring.enabled: win.rightToLeft
                LayoutMirroring.childrenInherit: true

                Label {
                    Layout.fillWidth: true
                    text: backend.voicesTitle
                    textFormat: Text.PlainText
                    horizontalAlignment: Text.AlignLeft
                    font.pixelSize: 18
                    elide: Text.ElideRight
                    maximumLineCount: 2
                    wrapMode: Text.Wrap
                }
                VoiceNames { shown: voicesDialog.visible }
                // A channel has one voice in most of its videos.
                Label {
                    Layout.fillWidth: true
                    Layout.topMargin: 8
                    visible: nameInAllButton.visible
                    text: qsTr("%1 may be the main voice of other transcripts in this list too. The name goes to whoever has none yet and says at least twice as much as any other.").arg(backend.mainName)
                    textFormat: Text.PlainText
                    color: theme.quietText
                    wrapMode: Text.Wrap
                }
                PlainButton {
                    id: nameInAllButton
                    objectName: "nameInAllButton"
                    Layout.leftMargin: -12
                    visible: backend.mainName !== ""
                    enabled: !backend.namingAll
                    text: backend.namingAll ? qsTr("Naming") : qsTr("Name %1 in all finished transcripts").arg(backend.mainName.replace(/&/g, "&&"))
                    onClicked: backend.nameInAll()
                }
                RowLayout {
                    Layout.fillWidth: true
                    Label {
                        Layout.fillWidth: true
                        text: win.notice
                        textFormat: Text.PlainText
                        color: theme.accentText
                        wrapMode: Text.Wrap
                    }
                    PlainButton {
                        text: qsTr("Close")
                        onClicked: voicesDialog.close()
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
                color: theme.quietText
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
                            color: theme.quietText
                            font.pixelSize: 12
                        }
                    }
                    Label {
                        text: entry.details.downloading ? qsTr("%1%").arg(win.number(Math.floor(backend.modelProgress * 100)))
                                                        : qsTr("%1 MB").arg(win.number(entry.details.megabytes))
                        color: theme.quietText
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
                    { keys: "Ctrl+L", action: qsTr("Choose files of your own") },
                    { keys: "Ctrl+1", action: qsTr("Transcript on or off") },
                    { keys: "Ctrl+2", action: qsTr("Audio on or off") },
                    { keys: "Ctrl+3", action: qsTr("Video on or off") },
                    { keys: "Ctrl+D", action: qsTr("Change the folder") },
                    { keys: "Ctrl+B", action: qsTr("Use the YouTube login of a browser") },
                    { keys: "Ctrl+M", action: qsTr("Speech models") },
                    { keys: "Ctrl+F", action: qsTr("Filter the list") },
                    { keys: "Ctrl+R", action: qsTr("Reload the list") },
                    { keys: "Ctrl+Shift+F", action: qsTr("Search transcripts") },
                    { keys: "Ctrl+J", action: qsTr("All transcripts of the list in one file") },
                    { keys: "Ctrl+N", action: qsTr("Name the speakers of the entry chosen in the list") },
                    { keys: "Space", action: qsTr("Tick an entry in the list") },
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
                        color: theme.accentText
                        font.bold: true
                    }
                    Label { text: modelData.action }
                }
            }
        }
    }
}

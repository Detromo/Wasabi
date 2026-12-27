# Recorder

Voice recorder and small music player in one retro window, with five skins. Records to WAV files named by date and time; plays WAV, MP3, FLAC and OGG.

- **REC** starts recording and saves when pressed again. Pause works too; the clock leaves pauses out.
- **PL** opens the playlist: the recordings folder, or any folder you browse to.
- Right-click the main window to choose the microphone. The CLIP light means the sound was too loud; click it to reset.
- **GAIN** is the microphone level in Windows (the same one as in Settings > Sound); click the percentage to mute. While you talk normally, the MIC bar should reach about two thirds or more without lighting CLIP. If it stays low at 100%, the microphone itself is weak or blocked.
- **Ctrl+Alt+R** starts and stops recording from any program while Recorder is open, even minimized. Recorder comes to the front to show it, but your typing stays where it was. Right-click the main window to pick other keys or turn this off.
- Click **1x** to change the playback speed, 0.75x to 2x. Voices keep their normal pitch.
- Click the spectrum to switch to a waveform, or off. Double-click the title bar to shrink the window to a strip.

## Skins

Press **SKIN** in the title bar (or K) to open the selector, click a skin to use it, and press SKIN again to hide the selector. Your choice is remembered, and you can switch while playing or recording.

Glass Classic (the default), Black Glass, Frosted Glass, Liquid Metal, and Winamp Classic, the original flat look. All artwork is drawn by the program itself.

## Keys

| Key | Action |
|---|---|
| Space | Play / pause; also pauses a recording |
| R | Record / stop and save |
| Media keys | Play/pause, stop, previous, next, while this window is active |
| Left / Right | Back / forward 5 seconds |
| Shift+Left / Right | Move 0.1 second, or less when zoomed in |
| Home | Back to the start |
| Ctrl+Left / Right | Previous / next track |
| [ / ] | Slower / faster |
| N (or Ctrl+B) | Add a bookmark, or remove the one here; also while recording |
| , / . | Previous / next bookmark |
| Ctrl+Up / Down, M | Volume, mute |
| Z X C V B | Previous, play, pause, stop, next |
| Up / Down, Page Up / Down, Enter | Choose in the playlist, play |
| Ctrl+F, Ctrl+O | Find, open a folder |
| F2, Delete | Rename; move to the Recycle Bin, after a question |
| I, O, S (or Ctrl+S), Esc | Clip: mark start, mark end, save, clear |
| Ctrl+X | Save a copy without the marked section |
| + / - | Zoom the CUT panel |
| K | Show / hide the skin selector |
| Ctrl+T | Always on top |

Playback is locked while recording. The file being recorded cannot be renamed or deleted.

## Cutting out a clip

1. Select or play a file and press **CUT** to see its waveform.
2. Drag the left and right bars to the start and end. Dragging across the waveform marks a new section.
3. Zoom in with the mouse wheel to place a bar exactly; Shift+wheel or the strip at the bottom moves sideways. **FIT CLIP** shows the marked section, **ALL** the whole file.
4. Press **SAVE CLIP**. The clip is saved beside the original as `<name> clip.wav`. The original file is never changed.

**CUT OUT** does the opposite: it saves everything except the marked section, as `<name> cut.wav`. Use it to drop a cough or a long pause.

**BOOST**, when lit, makes saved files as loud as possible without distortion and softens the cut edges. Background noise gets louder too.

While playing, the marked section repeats, and moving a bar plays from it: the left bar from the start, the right bar the last 1.5 seconds. Click the waveform to move the playhead. A bar left at the edge keeps everything up to there. I, O and S also work without the panel. The waveform is drawn to fill the panel, so its height does not show how loud a file is.

## Bookmarks

Press N to mark a moment while recording or playing. Bookmarks show as blue ticks on the seek bar and the waveform; `,` and `.` jump between them. They follow a file when you rename it here, and carry over into clips. They are lost if you rename or move the file elsewhere, or delete it.

## Install

Needs a Python that comes with Tk 9, such as 3.15 from python.org, and internet the first time. To check yours: `py -3 -c "import tkinter; print(tkinter.TkVersion)"`. No administrator rights. From the repo root:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File recorder\install.ps1
```

[install.ps1](install.ps1) creates `venv\` in this folder from [requirements.txt](requirements.txt), and a "Recorder" desktop shortcut. After updating the repo, run it again.

## Settings

Recordings go to `Documents\Recordings`. To change that, set `RECORDINGS_DIR` in the `.env` file at the repo root (see [.env.example](../.env.example)) and reopen the recorder.

Window position, folder, volume, microphone and the other choices are kept in `%APPDATA%\Workstation\recorder.json`. Delete it to start fresh. Bookmarks are in `bookmarks.json` beside it.

## "No microphone"

Turn the microphone on in Settings > Privacy & security > Microphone, including "Let desktop apps access your microphone". The laptop script `05-user.ps1` turns it off unless `CAMERA_MIC_OFF=false`.

## Uninstall

Delete the desktop shortcut and the `venv` folder. For the settings and bookmarks too, delete `recorder.json` and `bookmarks.json` in `%APPDATA%\Workstation`. Recordings are not touched.

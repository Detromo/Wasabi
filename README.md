# Wasabi

Voice recorder and small music player in one retro window, with five skins. Records to WAV files named by date and time; plays WAV, MP3, FLAC and OGG.

- **REC** starts recording and saves when pressed again. Pause works too; the clock leaves pauses out.
- While recording, the taskbar says PAUSED when paused and MUTED when the microphone is muted in Windows; the window says to click **MUTE**. If a recording fails, the window comes to the front without taking your typing and says why until you click it or press a key in it.
- **PL** opens the playlist: the recordings folder, or any folder you browse to.
- Right-click the main window to choose the microphone. The CLIP light means the sound was too loud; click it to reset.
- **GAIN** is the microphone level in Windows (the same one as in Settings > Sound); click the percentage to mute. While you talk normally, the MIC bar should reach about two thirds or more without lighting CLIP. If it stays low at 100%, the microphone itself is weak or blocked.
- **Ctrl+Alt+R** starts and stops recording from any program while the program is open, even minimized. It comes to the front to show it, but your typing stays where it was. Right-click the main window to pick other keys or turn this off.
- Click **1x** to change the playback speed, 0.75x to 2x. Voices keep their normal pitch.
- Click the spectrum to switch to a waveform, or off. Double-click the title bar to shrink the window to a strip.

## Skins

Press **SKIN** in the title bar (or K) to open the selector, click a skin to use it, and press SKIN again to hide the selector. Your choice is remembered, and you can switch while playing or recording.

Glass Classic (the default), Black Glass, Frosted Glass, Liquid Metal, and Winamp Classic, the original flat look. All artwork is drawn by the program itself.

## Equalizer

Press **EQ** in the title bar (or E) to open it. Ten sliders make low to high sounds louder or softer, up to 12 dB each way. Moving one switches the equalizer on; double-click it to put it back to 0. To type an exact level, double-click the number above a slider and press Enter; Esc cancels.

- **ON** switches the equalizer on or off and keeps your sliders. It keeps working while the panel is closed.
- **FLAT** puts all sliders back to 0.
- The last button lists the presets: Flat, Voice, Bass, Treble and Loudness. It says CUSTOM when you have set your own.

It changes only what you hear: recordings and saved clips stay as they are. Raising a band turns everything else down a little to prevent distortion, so turn VOL up if it gets too quiet.

## Keys

| Key | Action |
|---|---|
| Space | Play / pause; also pauses a recording |
| R | Record / stop and save |
| Media keys | Play/pause, stop, previous, next, while this window is active; ignored while recording |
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
| E | Show / hide the equalizer |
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

## Native version

[native/](native) is Wasabi itself: the same recorder as one small Windows program that needs no Python. The older Python version is still here and is called Recorder. Wasabi uses the same settings, bookmarks and recordings, so you can switch either way; run only one at a time. It adds:

- M4A/AAC, WMA and AIFF files, M3U playlists and a queue
- Lists of your own: add files with L or **LIST**, drop them on the list, or drag tracks into another order. The list and the queue are kept when you close the program; a playlist file you opened changes only when you save it
- Several tracks at once: Ctrl+click, Shift+click or Ctrl+A, then queue them, take them off the list, delete them or drag them
- Undo for changes to the list, including opening another one. Deleted files come back from the Recycle Bin instead
- Dropping files on the window, "Open with" in Explorer, and "Add to Wasabi" when you right-click music files (on Windows 11 under "Show more options"). It adds them to the list and the queue without starting to play
- Artist and title from the file's tags
- No gap between tracks, and even loudness (ReplayGain) for files that carry it
- A choice of output device, balance, and a preamp in the equalizer
- Media keys that work from any program, and the song with its buttons in the Windows volume flyout and on the lock screen. Turn both off by right-clicking the main window. While recording they do nothing, so a headset button cannot pause or end a recording by accident; Space, the window's buttons and the taskbar preview still work
- A short fade when you pause or stop; right-click the main window to turn it off
- Opens where you left off: the last track is selected and Play goes on from the same place
- The track's name in the taskbar, and previous, play and next under its preview
- Stop after this track, time left (click the clock), and going to a typed time
- The mouse wheel changes the volume anywhere on the main panel, and moves 5 seconds on the seek bar
- The window holds on to screen edges when you drag it there
- Folders open with their subfolders; turn that off under **LIST**
- Sorting by name, date, title, album and track, or folder, either way round, and taking missing files off the list, under **LIST**
- Your own equalizer sounds: set the levels, click the preset button and choose "Save these levels as"

| Key (native version) | Action |
|---|---|
| J, F3 or Ctrl+F | Find, from anywhere, in names, titles, artists and albums; several words narrow it down. Enter plays, Shift+Enter adds to the queue |
| Ctrl+J | Go to a time, such as 1:23 or 1:02:03 |
| Ctrl+V | Stop after this track |
| Q | Add the selected tracks to the queue, or take them out |
| L | Add files to the list |
| Ctrl+A, Shift+Up / Down | Select all, select more |
| Ctrl+Delete | Take the selected tracks off the list; the files stay |
| Ctrl+Z | Undo the last change to the list; again: redo |

Install it from the repo root. No administrator rights:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File recorder\native\install.ps1
```

This adds a "Wasabi" desktop shortcut. The "Recorder" shortcut to the Python version stays. To undo it, run the same command with `-Uninstall`. If `Wasabi.exe` is missing it is built first, which needs LLVM-MinGW: `winget install MartinStorsjo.LLVM-MinGW.UCRT`. After changing the source, run `native\build.ps1`.

If sound starts many seconds late just after you open it, Windows is slow to open the speaker. Leave Wasabi open: it keeps the speaker ready, so later starts are immediate.

## Install (Python version)

Needs a Python that comes with Tk 9, such as 3.15 from python.org, and internet the first time. To check yours: `py -3 -c "import tkinter; print(tkinter.TkVersion)"`. No administrator rights. From the repo root:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File recorder\install.ps1
```

[install.ps1](install.ps1) creates `venv\` in this folder from [requirements.txt](requirements.txt), and a "Recorder" desktop shortcut. After updating the repo, run it again.

## Settings

Recordings go to `Documents\Recordings`. To change that, set `RECORDINGS_DIR` in the `.env` file at the repo root (see [.env.example](../.env.example)) and reopen the recorder.

Window position, folder, volume, equalizer, microphone and the other choices are kept in `%APPDATA%\Workstation\recorder.json`. Delete it to start fresh. Bookmarks are in `bookmarks.json` beside it, and your own list and queue in `list.m3u8` and `queue.m3u8`.

## "No microphone"

Turn the microphone on in Settings > Privacy & security > Microphone, including "Let desktop apps access your microphone". The laptop script `05-user.ps1` turns it off unless `CAMERA_MIC_OFF=false`.

## Uninstall

Delete the desktop shortcut and the `venv` folder. For the settings and bookmarks too, delete `recorder.json` and `bookmarks.json` in `%APPDATA%\Workstation`. Recordings are not touched.

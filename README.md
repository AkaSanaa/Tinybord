# TinyBoard

A small Windows soundboard that mixes your microphone, app sound and audio clips into one virtual microphone.

```
Mic + ticked apps + clips -> CABLE Input -> CABLE Output -> Discord / game
```

## Requirements
- Windows 10 (version 2004 or later) or Windows 11, 64-bit
- [VB-CABLE](https://vb-audio.com/Cable/) (free virtual audio driver; restart after installing)

## Setup
1. Install VB-CABLE and restart your PC.
2. Open `TinyBoard2.exe`.
3. Choose your microphone, and set **Send to** to `CABLE Input`.
4. Set **I hear clips on** to your headphones (or **Nothing**).
5. In Discord or your game, set the microphone to `CABLE Output`.
6. Turn off noise suppression there, or it may cut out music.

Keep your Windows default output on your headphones, not on the cable.

## Use
- **App sound:** play something in the app, press **Refresh**, then click each app to highlight it.
- **All PC sound:** captures your whole default output and overrides single apps. It includes other people's voices, so they may hear an echo. Never use it when **Send to** is that same output (feedback howl).
- **Clips:** press **Add files** or drag in MP3, WAV or FLAC (not OGG). Double-click or press **Play**.
- **Hotkeys:** `Ctrl+Alt+1` to `9` play the first nine clips. `Ctrl+Alt+0` stops all clips.
- **Sliders:** set mic, app and clip volume.

## Limits
- A browser is captured as a whole, including all tabs.
- Clips are held in memory (about 23 MB per minute) and cut off at 10 minutes.
- The clip list is saved next to the app. Device choices, ticks and volumes are not.

## Troubleshooting
| Problem | Try |
|---|---|
| Friends hear nothing | Check **Send to** and the Discord microphone setting |
| Microphone failed | Allow microphone access for desktop apps in Windows privacy settings |
| App missing from list | Make sure its window is open, then press **Refresh** |
| App sound error code | Note the code and your Windows version |
| Hotkey does nothing | Another program may be using it |

## Safety
- The app is unsigned, so antivirus or SmartScreen may flag it. Do not turn protection off; check the source and build it yourself.
- No anti-cheat vendor has approved it. Check your game's rules first.

## Build from source
With MSYS2 and its MinGW-w64 compiler, run in the source folder:

```
g++ -O2 -s -static -municode -mwindows TinyBoard.cpp -o TinyBoard2.exe -lcomctl32 -lcomdlg32 -lshell32 -lole32 -lgdi32 -lwinmm -luuid
```

| File | Purpose |
|---|---|
| `TinyBoard.cpp` | The app |
| `miniaudio.h` | Audio library by David Reid (licence at the end of the file) |

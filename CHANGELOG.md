# Changelog

## 1.9.9

- Moved from `SDL_Renderer` to [OpenGL](https://www.opengl.org/)
- Removed Marker tool from drawing because i didnt like it
- Added `DEBUG_THEME` define (default 0/false)
- Added [glad](./thirdparty/glad/glad.h)
- Added <kbd>Ctrl+Shift+Plus</kbd> and <kbd>Ctrl+Shift+Minus</kbd> to zoom in/out by 1%
- Fixed few bugs with HMENU and with playing files that arent 1080p

## 1.9.8

- Made AV-Sync parameters (audio queue target, AV-sync delay cap, and FPS cap) to be derived from device parameters not hardcoded
- Removed `SDL_RENDERER_PRESENTVSYNC` flag from `SDL_CreateRenderer` and made the frame cap manual
- Hopefully made the decoding faster with these changes

## 1.9.7

- Added `ALLOW_CTRL_Q_ON_WINDOWS` define (default 0/false)
- Tried to fix ambient glow on dark frames
  - Added `AMBIENT_GLOW_ASCALE` (default 140.0) and `AMBIENT_GLOW_AMAX` (default 180.0)
- Added subtitle [*marquee*](https://en.wikipedia.org/wiki/Marquee_(structure)) to fix the overflow issue when the subtitle name was too long
- Added `DEBUG_SAVE_STATE` define (default 1/true)
- Added highlighting for currently pressed key in `Keyboard Shortcuts` (<kbd>?</kbd>)
- Added `Scroll Up` and `Scroll Down` (<kbd>Alt+Up/Down</kbd>) to kbds
- Made the `KMOD_GUI` say `Win` on windows instead of `Super` (it isnt used anyway)
- Moved default theme into [default.h](./assets/themes/default.h) and removed the `template.h` theme
- Added `LICENSE.Iosevka.md` to distribution
- Fixed custom theme selector to not crash

## 1.9.6

- Added support for MOV files
- Added `--force` flag to force playback of the file
- Added `AMBIENT_GLOW_ALPHA` to themes (default 255)
- Replaced `Iosevka-Regular.ttc` with [Iosevka-Regular.ttf](./assets/Iosevka-Regular.ttf)
- Fixed issues with `SAVE_FILE` define
- Removed unused `USE_THEMES` define from config
- Fixed issues with fonts on distribute

## 1.9.5

- Fixed bugs in [renderer.c](./source/renderer.c) with `vr_seek` being used incorrectly in many functions
- Renamed `USE_SAVE_IN_SAVE_FILE` -> `USE_PAUSE_IN_SAVE_FILE`
- United `h` and `w` and `window_h` and `window_w` into `win_h` and `win_w`
- Added dirty flag for recent files sanitization
- Added caching for right time (duration)
- Fixed kbd overlay from HMENU not working
- Changed <kbd>Alt+Up/Down</kbd> to <kbd>Shift+Up/Down</kbd> (for volume by 1%)
- Fixed <kbd>Alt+C</kbd> not cycling subtitles and added shift mod for this to cycle in the oposite direction

## 1.9.4

- Fixed current time (left time) overflowing after the end of the media
- Fixed a bug with subtitles having the wrong position that was introduced in [1.9.3](#193)
- Fixed the mouse going hidden when typing in text input
- Added <kbd>Alt+I</kbd> and <kbd>Alt+B</kbd> for setting custom color and brush size accordingly
- Added [parse_color.h](./thirdparty/parse_color.h) (its *technically* second party)
- *hopefully* fixed the focusing issue
- Finally fixed the issue with `-/+5s` sometimes not skipping and just going back to the start of the packet
- Fixed a bug with subtitles shifting the time a little every time the sub track switched

## 1.9.3

- Fixed icon path on windows
- Fixed possible issues with audio passthrough
- Fixed crashing with corupted files
- Fixed subtitle rerendering the same text over and over on the CPU without caching
- Fixed subtitles not rendering for the first packet after switching to different subs track

## 1.9.2

- Fixed bugs with distribution
- Added `installed_version` to registry on windows to install new version right when launched
- Made the save file have a hash table index so indexing files is faster now

## 1.9.1

- Fixed a bug with window position
- Fixed a bug with audio os passthrough

## 1.9.0

- Added `Audio OS Passthrough` for supported codecs (AC3, EAC3, DTS and TrueHD) on supported platforms (windows and linux)
- Added `Night Mode` audio compressor to suppress loud peaks and keep dialogue audible at low volume
- Added `Blackout Mode` to black out other monitors with borderless windows when fullscreen
  - When `BLACKOUT_MODE_TURN_OFF_MONITOR` is on in [config.h](./source/config.h) it turns the monitors off instead (experimental)
- Added `Ambient Glow` ambilight effect that samples edge colors from the video frame and projects a smooth gradient glow onto the letterbox bars
- Added `SetThreadExecutionState` to prevent the system from sleeping while amp is running on windows
- Made the recent files have an icon

## 1.8.3

- Fixed distribution to have a loader `./amp.exe` which loads `./dll/amp.exe`
- Fixed `assets` path issues for distribution
- Added probe for HW decoding to check for failure, if yes fallbacks to SW decoding
- Added <kbd>Ctrl+Q</kbd> for exiting the application for non-windows

## 1.8.2

- Made next/prev media faster
- Made next/prev media to keep the subtitle/audio settings same if they have the same tracks
- Fixed path issues
- Added <kbd>Alt+Mouse Scroll</kbd> for zooming in for draw mode
- Added [github workflows](./.github/workflows/) for building and auto releases
- Updated [nob.c](./nob.c) to support MacOS (stupid ahh os tim cook cannot make his own os work) and fixed a bug with SSE enabling
- Fixed `distribute` mode copying some DLLs that weren't needed

## 1.8.1

- Added dirty rects and merging for marker in drawing mode
- Fixed eraser lagging
- Fixed canvas clearing not pushing to undo stack
- I forgot to update version in config sorry

## 1.8.0

- Replaced `Font` with `Themes` in the hamburger menu
- Added [template.h](assets/themes/template.h)
- Changed how fonts work in themes (now its just a single `FONT` define)
- Made themes persistent (added them to `Global` in saving)
- Updated [amp.rc](assets/amp.rc)
- Added timestamp to `-i`
- Fixed marker to be FASTER (really fast now it uses a better approach)
- Added <kbd>?</kbd> for keyboard shortcuts overlay (may be used later to add custom kbds)
- Added `Keyboard shortcuts` to HMENU
- Added <kbd>Alt+S</kbd> for custom speed
- Made `Drawing` menu items disable/enable based on the drawing toggle

## 1.7.0

- Added runtime themes ([theme.c](source/theme.c))
  - `--theme <name|path>` uses the theme
  - `--themes` lists the avaible themes
  - The theme files are in the style of header files
- Added that on windows amp now registers itself for `.mkv` and `.mp4` files as a player
- On first start it also creates an `amp.lnk`
- Added `--reregister` and `--unregister` flags for windows
- Added [amp.rc](assets/amp.rc) for windows properties
- Added [ht.h](thirdparty/ht.h)
- Added `--audio-driver <driver>` for setting the audio driver
- Fixed:
  - Added `--log-file` to help, was missing before
  - Fixed an issue when sometimes it would not focus the window after `tinyfd_openFileDialog` (again, but it was less often)

## 1.6.0

- Added drawing mode, toggle with <kbd>P</kbd> ([drawing.c](source/drawing.c)) 
  - After entering you can draw on the current frame
  - Tools: Pen, Eraser, Marker (contrast), Line, Rectangle, Circle, Filled Rectangle, Filled Circle; to select any of these either use HMENU or press the key with the index + 1 of it (for example 1 for Pen, 3 for Marker)
  - Marker tool draws the contrast color to the pixel underneath (very slow, even with simd+O3)
  - After pressing <kbd>E</kbd> (or <kbd>F3</kbd>) it asks to export the current frame with the drawings
  - You can export *only* the drawing with using shift with the export key (<kbd>Shift+E</kbd>)
  - You can use undo/redo (<kbd>Ctrl+Z</kbd> <kbd>Ctrl+Y</kbd>), different history than the default playback undo/redo
  - Clear canvas with <kbd>Ctrl+N</kbd>
- Added screenshot (<kbd>F2</kbd>), you can export as: png, jpg, bmp and tga
- Replaced `mconsole` with `mwindows` and added `attach_console_if_present` ([stackoverflow question](https://stackoverflow.com/questions/78920322/redirect-standard-output-to-console-in-gui-application))
- Added [stb_image_write.h](thirdparty/stb_image_write.h) for writing the screenshot/draw export image
- Added palette colors to config.h themes
- Fixed an issue when sometimes it would not focus the window after `tinyfd_openFileDialog`
- Added `distribute` mode, which creates a `dist.zip` file in root for it to distribute (windows only)

## 1.5.2

- Fixed bug with audio not playing on linux
- Fixed not compiling on linux

## 1.5.1

- Fixed a bug with next and prev media not working sometimes (path issues)
- Fixed a bug where the cursor would not hide while playing

## 1.5.0

- Added more encodings to the `subtitle_normalize_to_utf8` function
- Added <kbd>+</kbd> and <kbd>-</kbd> for shifting subtitles by 1 millisecond
- Added <kbd>Shift+Plus</kbd> and <kbd>Shift+Minus</kbd> for shifting subtitles by 100 milliseconds
- Fixed double free in `load_media_file`
- Fixed a bug where pausing a file with no audio stream would not do anything
- Added `Zoom` submenu to `View`
- Added <kbd>Ctrl+Plus</kbd> and <kbd>Ctrl+Minus</kbd> for zooming in and out
- Added <kbd>Ctrl+Alt+Z</kbd> to reset zoom
- Added <kbd>Ctrl+0</kbd> to reset zoom, aspect ratio and resolution

## 1.4.3

- Added flash text for unsupported file type when file is opened
- Fixed the old prev frame implementation and made it work repeatedly for any amount of frames

## 1.4.2

- Updated volume so `200%` sounds closer to 2x of `100%`
- Fixed subtitles not updating while the Windows HMENU is open
- Fixed a bunch of memory leaks

## 1.4.1

- Changed in Windows HMENU to show <kbd>Shift+Alt+A</kbd> and <kbd>Shift+Alt+R</kbd> for resetting aspect ratio and resolution to original/video values
- Added <kbd>Shift+Alt+S</kbd> for aspect ratio stretch to window
- Fixed AV logging errors when checking if a file is supported
- Moved `TextInput` from [main.c](source/main.c) to [text.c](source/text.c)
- Fixed `seek_and_preview_if_paused` to actually do what it says, was broken since [1.2.0](#120), because of the deinterlacing filter

## 1.4.0

- Added <kbd>[</kbd> and <kbd>]</kbd> for jumping to the previous and next bookmark/chapter.
- Added <kbd>Ctrl+R</kbd> to reload the current video file from disk
- Added logging for `vr_load` total time
- Added <kbd>Home</kbd> and <kbd>End</kbd> keys for jumping to the beginning and end of the video.
- Added `Aspect Ratio` submenu to `View` menu with options for aspect ratio override:
  - `Original` (default): use the original aspect ratio of the video
  - `Stretch to Window`: stretch the video to fill the window, ignoring the original aspect ratio
  - `Custom`: open a dialog to enter custom aspect ratio values
  - `1:1`, `4:3`, `16:9`, `21:9`: common aspect ratios
- Added `Custom` to the Resolution submenu
- Added <kbd>Alt+A</kbd> to open the custom aspect ratio dialog
- Added <kbd>Alt+R</kbd> to open the custom resolution dialog
- Added <kbd>Shift+Alt+A</kbd> to reset aspect ratio override to original
- Added <kbd>Shift+Alt+R</kbd> to reset desired resolution to the video resolution
- Fixed a bug where the HW Cache would be cleared on save
- Fixed a bug where loading a new file wouldnt load its saved settings and instead start from start with default settings

## 1.3.0

- Switched add bookmark from <kbd>m</kbd> to <kbd>b</kbd>
- Added mute toggle to <kbd>m</kbd>
- Extended history handling with bookmark changes and volume changes
- Rearanged Windows HMENU
  - Moved volume controls to their own submenu
  - Added menu items for setting volume to specific values (0%, 100%, 200%)
  - Added bookmark submenu
- Added <kbd>Shift+b</kbd> to delete the closest bookmark
- Added <kbd>Ctrl+1</kbd> for volume set to 100% and <kbd>Ctrl+2</kbd> for 200%
- Fixed many bugs with double free and unchecked `realloc`

## 1.2.3

- Fixed a bug where per-file saved volume wouldn't load and always defaulted to 100%.
- Fixed subtitle timing bug where subtitles appeared ~250 ms earlier than they should due to using `vr_get_time` instead of `vr_get_video_time`.

## 1.2.2

- Fixed an issue where no hardware decoder was selected when HEVC profile 2 (10-bit) was detected and the user chose `auto` or `accel`, even if other hardware options were available. Now only vaapi is skipped for HEVC profile 2 while other hardware options are still tried.
- Changed behavior of `auto` and `accel`:
  - `auto` now selects from all options.
  - `accel` only selects from hardware options; if none are available, a warning is logged and decoding falls back to software.
- Updated help message spacing and documentation for the new `hw` options.

## 1.2.1

- Fixed vaapi on Unix
- Fixed path issues in [libavfilter/](thirdparty/libavfilter)
- Updated links in [README.md](README.md) for `SDL2_ttf` and `Nob`

## 1.2.0

- Added bookmarks
- Fixed scaling issue (moire patterns) by switching to LANCZOS from BILINEAR
- Added deinterlacing

## 1.1.0

- Added save data layout to recover from an old version save file
- Fixed bugs:
  - `+5` returning to the same timestamp instead of moving 5 seconds forward
  - the subtitle bug: after changing subtitles it plays until the end of the current packet then frame freezes and audio plays
  - `vr_get_time` returning the wrong time
  - more little bugs like with `AVERROR(EAGAIN)`

## 1.0.0

- Initial release.
- Added basic playback for MKV and MP4 media files.
- Support for ASS and SRT subtitles.
- Added per-file save data for settings.
- Hardware and software decoding.
- Compile-time themes.
- Recent files list.

# MacView

A native Windows viewer for Macs on your network. It uses the Mac's built-in Screen Sharing
in its High Performance mode: hardware-encoded HEVC video at up to 60 fps, with sound.
Nothing is installed on the Mac.

## Requirements

- **Mac:** Apple silicon, macOS 14 or later, *System Settings > General > Sharing > Screen Sharing* on,
  and your user allowed there. (Remote Login is SSH, a different switch.)
- **PC:** Windows 10/11 and an NVIDIA RTX 20-series card or newer (4:4:4 HEVC decoding).
- **Network:** TCP 5900 to the Mac; UDP 5900 and 5901 between the two. Wired Ethernet is best for video.

## Use

Download the zip from [Releases](https://github.com/oscur/MacView/releases/latest), unpack it and run `MacView.exe` (or build it, see below). It is not signed, so
Windows may warn about an unknown publisher the first time. Then click **Add a Mac**, and enter its IP address and the user name and password you use on it.
Leave *Save this Mac* ticked and it joins **Your Macs** once it has connected: from then on, one click on it connects.
The dots beside a Mac (or a right-click) edit or remove it. Screen size, full screen and the Ctrl key are set per Mac.

If a saved IP address stops answering, MacView looks for the Mac that announces that address on your network, connects to it
by name and saves the name instead.

**Full screen** shows only the Mac: no title bar, no taskbar. Rest the pointer on the middle of the top edge and a small
bar appears with mute, minimize, exit full screen and disconnect; it goes away with the pointer.

**Copying files.** Drag files or folders from Windows onto the Mac's desktop, a folder or a Finder window.
The other way, drag them in the Mac out past the edge of the MacView window and drop them on the PC's desktop, a folder
or a program. In full screen there may be no edge to cross: Ctrl+Alt+Enter goes back to a window, even in mid-drag.
Links (aliases made with `ln -s`, shortcuts to folders) are left out, and characters Windows does not allow in names become `_`.
Files from the Mac pass through `%TEMP%\MacView files`, which is emptied of anything over a day old when the app starts.

| Keys | |
|---|---|
| Ctrl+Alt+Enter, or the maximize button | full screen on / off |
| Ctrl+Alt+M | minimize, giving the keyboard back to Windows |
| Ctrl+Alt+Q | disconnect |

Alt is Command, the Windows key is Option, Ctrl is Control. A checkbox makes Ctrl act as Command instead.
Mute is in the window's system menu (click the title bar icon). Text copied on either side can be pasted on the other.

While you are connected the Mac's own screen goes blank, its windows move to a virtual display and its
sound plays on this PC. That is how Apple's High Performance mode works. Only one viewer can use it at a time.

## If something goes wrong

The log is `%LOCALAPPDATA%\MacView\macview.log`, rewritten each time the app starts. It holds no passwords or typed keys.
Connections and problems are always logged. Tick *Show and log frame rate and delay* on the first page to also have those
figures in the title bar and, every second while video plays, in the log.

If the graphics driver has a fault, a saved Mac is reconnected by itself.

## Security

You sign in with Apple's Diffie-Hellman account login (type 30); the password is encrypted, and everything after
sign-in is encrypted too. The login does not prove the Mac's identity, so use it on networks you trust or
through a VPN, and do not open port 5900 to the internet. Saved passwords are in Windows Credential Manager.

## Build and test

Needs the Visual Studio C++ build tools and Windows SDK, nothing else.

    build.cmd          builds build\MacView.exe
    build.cmd tests    also builds build\unit.exe and build\e2e.exe

`unit.exe` checks the cryptography, inflate, sound decoder and file messages against known answers. `e2e.exe` streams real
encrypted HEVC and AAC-ELD from a simulated Mac on this PC and checks frame pacing, colours, input, loss recovery and
file copies in both directions while video plays.

## Layout

| File | |
|---|---|
| `src/session.*` | sign-in, encrypted control connection, display setup, UDP receive |
| `src/bonjour.*` | finding a Mac by name when its address stops answering |
| `src/media_proto.*` | media offer, SRTP, RTCP, HEVC packets |
| `src/nvdec.*`, `src/render.*` | GPU decoding, frame pacing, drawing |
| `src/aac_eld.*`, `src/audio.*` | sound decoding and playback |
| `src/files.*` | copying files to and from the Mac |
| `src/drag.*` | Windows drag and drop |
| `src/macview.ico` | the icon, made from `tools/icon.jpg` by `tools/make_icon.py` |
| `src/ui.*` | the dark theme: colours and drawing |
| `src/main.cpp` | windows, saved Macs, keyboard, mouse, clipboard |

## License

MacView is under the [MIT license](LICENSE), except `src/aac_tables.h`, which comes from FFmpeg and stays under the LGPL 2.1 or later.
Other sources and their licenses are in [THIRD-PARTY.md](THIRD-PARTY.md). Not affiliated with Apple.

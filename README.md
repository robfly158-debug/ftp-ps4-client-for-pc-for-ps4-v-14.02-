# PS4 FTP Studio (PC + Android)

Replaces the old `ftp_client.exe` (v1.0b/v1.0c). Download from [Releases](../../releases):

- **Windows:** `PS4FTPStudio.exe`. A single file with nothing to install; settings are saved in `ps4ftpstudio.ini` next to it.
- **Android:** `PS4FTPStudio.apk`. Enable "Install unknown apps" for your browser or file manager, then open the APK.

A FileZilla-style FTP client for a jailbroken PS4 (GoldHEN FTP on port 2121, or the ftps4 payload on port 1337). It also has:

- **Games / fPKG**: scans your installed games, and builds an fPKG of the running game straight onto the PS4 with one click.
- **Live Memory**: a scanner and editor for the memory of a running game, using the ps4debug payload.
- **Cheats**: uploads GoldHEN cheats and game patches from zips or folders into the right folders.
- **Payload**: sends .bin and .elf files to the bin loader (GoldHEN uses port 9090).

It's a single `PS4FTPStudio.exe`. Nothing needs installing. Settings are saved in `ps4ftpstudio.ini` next to the exe.

## Why it doesn't drop the connection like FileZilla
| FileZilla problem with PS4 | What this client does |
|---|---|
| Opens extra connections for transfers. The PS4 FTP servers handle this badly. | Uses **one** control connection, and every operation goes through it in order. |
| Hangs on a dead socket | Every send and receive has a timeout (15 s by default, set in Settings). |
| Gives up after a disconnect | Reconnects automatically with backoff (1, 2, 3, 5 … s, up to 8 attempts). |
| Starts big files over | **Resumes** downloads and uploads with REST after a reconnect. |
| Idle connection gets dropped | Sends a NOOP keepalive every 20 s and reconnects quietly if it fails. |
| Sends ABOR, which the PS4 ignores, so the server stalls | Cancelling drops the connection and opens a clean new one instead. |
| PS4 sends a wrong IP in its PASV reply | Always uses the IP you connected to for data connections. |
| UI freezes or crashes | All network work runs on worker threads, and the UI only reads thread-safe copies. |

## Files tab
- PC files on the left, PS4 files on the right, transfer queue and log at the bottom.
- Double-click a file to transfer it. You can also drag between the panes, or drag files from Windows Explorer onto the window.
- Right-click for download, upload, rename, delete, new folder and copy path. Folders transfer recursively.
- The bookmark buttons jump to `/data`, `/user/app`, `/data/pkg`, `/mnt/usb0` and similar folders.

## Games / fPKG tab
1. Connect, then click **Scan PS4 games**. It reads each game's title, icon, content ID, version and whether an update is installed.
2. **Start the game on the PS4.** While a game runs, its decrypted files are mounted at `/mnt/sandbox/pfsmnt/CUSAxxxxx-app0`. GoldHEN 2.x's FTP automatically decrypts eboot.bin and the .sprx files as they download.
3. Click **Build fPKG onto PS4**. The app copies the game to a temporary folder on your PC (with the installed update merged in), fake-signs it, builds the fPKG, saves it to `/data/pkg` on the PS4, checks its size and then removes the temporary files. If it is interrupted, click it again and it continues. Your PC needs free space for about twice the game's size while it runs.
   - On the PS4, install it from GoldHEN → Package Installer.
   - Settings → fPKG builder changes the PS4 folder, for example to a USB drive.
   - **Build on PC** does the same but keeps the game files and the fPKG in `fpkg_work\CUSAxxxxx`.
4. After **Build on PC**, click **Install fPKG**:
   - **RPI**: open *Remote Package Installer* on the PS4. This app serves the pkg from your PC over HTTP (port 8090), sends the install request and shows progress.
   - **FTP**: uploads to `/data/pkg`. Then on the PS4 go to GoldHEN → Package Installer.

   You can also install any .pkg using the field at the top of the tab.

The PKG builder (PkgTool from LibOrbisPkg) and the fake-signer are built into the Windows version. To use your own instead, set them in Settings → fPKG builder. Building is not available on Android.
- For RPI installs: allow the exe through Windows Firewall so the PS4 can download from your PC.

## Live Memory tab
Use **A- / A+** (top right) to make all text bigger or smaller.

1. Connect FTP. The bar under the Host box shows **Now playing: <title>**. Click **Open live memory**.
   - The app attaches to the game process (`eboot.bin`) automatically and sends `ps4debug.bin` first if needed (set its path under *ps4debug setup*).
2. **Find a value** (guided):
   - Name it (e.g. "Money") and pick **A number I can see** or **A bar or hidden value**.
   - For a number: type it exactly as shown and press **Search**. Change it in the game, type the new number and press **Search again**, until it says **Found it!**
   - For a bar: press **Start**, change the bar in the game, then press **It went UP**, **It went DOWN** or **It didn't change**.
   - If nothing matches, try **Number type: Decimal**.
3. **My values**: shows each value large and live.
   - Type a number and press **Set**, or use the quick buttons (99, 999, 99999, 9999999).
   - Tick **Lock** to keep the value fixed.
   - **Save list** / **Load list** keep your values per game.
4. **Memory viewer**: click any byte. The right-hand panel shows it as every number type, with **+ Add** to put it in My values.
5. **Memory map**: searches skip code, screen buffers and system libraries by default.
6. **Advanced scan**: the full Cheat Engine-style scanner for experienced users.

## Cheats tab
1. Connect, then add your files: **Add zip / file**, **Add folder**, or drop them on the window. On Android, select them in the Files tab and use **Add selection from Files tab**. Zips inside zips work too.
2. Files are sorted by type into `/user/data/GoldHEN/`: `.json`, `.shn` and `.mc4` go to `cheats/<type>/`, and patch `.xml` files go to `patches/xml/`. Anything not named after a title ID is ignored.
3. If several files share a name (e.g. a patch with "On" and "Off" versions), pick one in the **From** column. The most recently added archive is the default. Picking a version applies it to that archive's other files too.
4. Optional: filter by title ID to upload cheats for one game only.
5. Click **Upload**. Files that are already up to date are skipped, replaced files are saved in `cheat_backups` next to the exe first, and sizes are checked at the end.

Then turn the cheats or patches on in GoldHEN on the PS4. Patches need the Game Patch plugin.

## Building from source
```bash
./build.sh
```
This cross-compiles with MinGW-w64. Dear ImGui is in `third_party/`. Download SDL2 2.30.9 (`SDL2-devel-2.30.9-mingw.tar.gz` from libsdl.org) and extract it into `third_party/` first.

The Android build is in `android/` (see `android/build.sh`). The code is in `src/`:

| File | Contents |
|---|---|
| `ftp.*` | FTP protocol |
| `session.*` | Worker thread, reconnect and resume |
| `games.*` | Game scan, dump, GP4, PKG build, HTTP server and installer |
| `cheats.*` | Cheat and patch uploader |
| `fself.*` | Fake-signs decrypted executables |
| `ps4debug.*` and `scanner.*` | Memory tools |
| `main.cpp` | UI |


License: GPL-3.0 (see LICENSE). Uses Dear ImGui (MIT), SDL2 (zlib), stb_image (public domain) and PkgTool from LibOrbisPkg (LGPL-3.0, see `third_party/pkgtool`).

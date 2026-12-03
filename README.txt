FTP Client for Windows (unofficial port of cy33hc/ps4-ftp-client 1.0.8, GPL-3.0)

Run ftp_client.exe. Keep the assets folder next to it.

Click a field         edit it
Click a folder        open it
Right-click           actions menu (upload, download, delete, rename, new folder, properties)
Ctrl+click            mark / unmark several items (Insert also works)
F1 / F2               jump to local / remote pane
F10                   actions menu

Server must be an IPv4 address, not a hostname. Plain FTP only (no FTPS/SFTP).
Settings, including passwords in plain text, are saved to config.ini next to the exe.
Language: set "language" in config.ini to a file name from assets\langs.

v1.0c fixes
- A failed or cancelled download no longer wipes the file you already had
- Cancel now stops the current file, not only the next one
- Long file names are no longer cut off (this also broke folder delete)
- Failed folder delete on the PS4 is now reported
- Symlinks no longer show as "name -> target"
- A failed size check no longer drops the connection
- Fixed trailing-slash folder paths, possible crashes after a dropped connection and long-path overflows

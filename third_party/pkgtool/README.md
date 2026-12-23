PkgTool.exe is PkgTool from LibOrbisPkg (LGPL-3.0, see LICENSE.txt), with speed.patch applied (faster
hashing and encryption, same output), built for .NET Framework 4.8
so it runs on Windows 10/11 without installing anything. It is embedded in PS4FTPStudio.exe.

Source: https://github.com/OpenOrbis/LibOrbisPkg commit 92a4e7f8e5914cb06b52ba3ae6b0675da438a051

Rebuild: apply speed.patch with `git apply`, then `dotnet build PkgTool.csproj -c Release -p:LopSrc=/path/to/LibOrbisPkg -o out`

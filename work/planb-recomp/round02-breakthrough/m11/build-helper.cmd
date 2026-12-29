@echo off
setlocal EnableExtensions
set "ROOT=%~dp0.."
set "OUT=%ROOT%\build-windows-x64\m11"
if not exist "%OUT%" mkdir "%OUT%"
where cl.exe >nul 2>nul
if not errorlevel 1 goto compile
rem The Build Tools installation lives under Program Files (x86) on most hosts
rem and under Program Files on a few; try both before giving up.
set "VCVARS="
if exist "%ProgramFiles(x86)%\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%ProgramFiles(x86)%\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not defined VCVARS if exist "%ProgramFiles%\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not defined VCVARS if exist "%ProgramFiles%\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
if not defined VCVARS exit /b 91
call "%VCVARS%"
if errorlevel 1 exit /b 91
rem vcvars64 on this host leaves the Windows SDK headers out of INCLUDE; the
rem main host build script already patches that up, so do the same here.
rem Appending is harmless when the paths are already present.
set "SDK=C:\Program Files (x86)\Windows Kits\10"
set "SDKVER=10.0.26100.0"
set "INCLUDE=%INCLUDE%;%SDK%\Include\%SDKVER%\ucrt;%SDK%\Include\%SDKVER%\shared;%SDK%\Include\%SDKVER%\um"
set "LIB=%LIB%;%SDK%\Lib\%SDKVER%\ucrt\x64;%SDK%\Lib\%SDKVER%\um\x64"
:compile
pushd "%OUT%" || exit /b 92
cl.exe /nologo /O2 /LD /utf-8 "%~dp0rewrite_bridge.c" "%ROOT%\b04_horizontal.c" /link /OUT:m11_horizontal.dll
set "RESULT=%ERRORLEVEL%"
popd
exit /b %RESULT%

@echo off
setlocal EnableExtensions
set "GITEXE="
set "T14_ACCESS_FLAGS="
if "%B04_T14_ACCESS%"=="1" set "T14_ACCESS_FLAGS=/DB04_T14_ACCESS=1"
if "%B04_T14_COST%"=="1" set "T14_ACCESS_FLAGS=%T14_ACCESS_FLAGS% /DB04_T14_COST=1"
if "%B04_T14_BGRA%"=="1" set "T14_ACCESS_FLAGS=%T14_ACCESS_FLAGS% /DB04_T14_BGRA=1"
for %%G in (git.exe) do set "GITEXE=%%~$PATH:G"
rem B04 postinit Windows x64 build: probe + shared report + generated C + host.
set "ROOT=%~dp0.."
set "OUT=%ROOT%\build-windows-x64"
set "LOGS=%ROOT%\logs"
set "VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
set "SDK=C:\Program Files (x86)\Windows Kits\10"
set "SDKVER=10.0.26100.0"
if not exist "%LOGS%" mkdir "%LOGS%"
if not exist "%OUT%" mkdir "%OUT%"
set "PATH=%SystemRoot%\System32;%SystemRoot%;%SystemRoot%\System32\Wbem;%SystemRoot%\System32\WindowsPowerShell\v1.0"
call "%VCVARS%" > "%LOGS%\windows-x64-vcvars.log" 2>&1
if errorlevel 1 exit /b 91
if not defined INCLUDE goto add_sdk
echo %INCLUDE% | findstr /I /C:"Windows Kits" >nul
if errorlevel 1 goto add_sdk
goto sdk_done
:add_sdk
set "INCLUDE=%INCLUDE%;%SDK%\Include\%SDKVER%\ucrt;%SDK%\Include\%SDKVER%\shared;%SDK%\Include\%SDKVER%\um"
set "LIB=%LIB%;%SDK%\Lib\%SDKVER%\ucrt\x64;%SDK%\Lib\%SDKVER%\um\x64"
:sdk_done
where cl.exe > "%LOGS%\windows-x64-where-cl.txt" 2>&1
cl.exe 2>&1 | findstr /C:"Version" > "%LOGS%\windows-x64-cl-version.txt"
cd /d "%OUT%"
rem PLANB-55: stamp the exact tree being compiled into the loading overlay.
set "GITSHA=unknown"
set "GITDIRTY="
if defined GITEXE for /f "delims=" %%H in ('cmd /c ""%GITEXE%" -C "%ROOT%" rev-parse --short=8 HEAD" 2^>nul') do set "GITSHA=%%H"
if defined GITEXE for /f "delims=" %%S in ('cmd /c ""%GITEXE%" -C "%ROOT%" status --porcelain" 2^>nul') do set "GITDIRTY=-dirty"
> "%OUT%\b04_build_id.h" echo #ifndef B04_BUILD_ID
>> "%OUT%\b04_build_id.h" echo #define B04_BUILD_ID "planb56-%GITSHA%%GITDIRTY%"
>> "%OUT%\b04_build_id.h" echo #endif
type "%OUT%\b04_build_id.h" > "%LOGS%\windows-x64-build-id.txt"
echo cl /nologo /W3 /O2 %T14_ACCESS_FLAGS% /Zi /FImath.h /c /I"%OUT%" /I"%ROOT%" /I"%ROOT%\host" /I"%ROOT%\generated" /I"%ROOT%\zlib" "%ROOT%\b04_probe.c" "%ROOT%\b04_report.c" "%ROOT%\b04_horizontal.c" "%ROOT%\generated\startup_lifted.c" "%ROOT%\host\windows_main.c" "%ROOT%\host\m15_1.c" "%ROOT%\stb\b04_font_stb.c" "%ROOT%\stb\b04_image_stb.c" "%ROOT%\zlib\adler32.c" "%ROOT%\zlib\crc32.c" "%ROOT%\zlib\inflate.c" "%ROOT%\zlib\inffast.c" "%ROOT%\zlib\inftrees.c" "%ROOT%\zlib\uncompr.c" "%ROOT%\zlib\zutil.c" "%ROOT%\zlib_stub.c" "%ROOT%\vorbis\stb_vorbis.c" "%ROOT%\host\t27_img_prefetch.c" > "%LOGS%\windows-x64-commands.txt"
cl /nologo /W3 /O2 %T14_ACCESS_FLAGS% /Zi /FImath.h /c /I"%OUT%" /I"%ROOT%" /I"%ROOT%\host" /I"%ROOT%\generated" /I"%ROOT%\zlib" "%ROOT%\b04_probe.c" "%ROOT%\b04_report.c" "%ROOT%\b04_horizontal.c" "%ROOT%\generated\startup_lifted.c" "%ROOT%\host\windows_main.c" "%ROOT%\host\m15_1.c" "%ROOT%\host\script_vm\pack\pack.c" "%ROOT%\host\script_vm\pack\instance.c" "%ROOT%\host\script_vm\record\command_record.c" "%ROOT%\host\script_vm\reference\ref_trace.c" "%ROOT%\host\script_vm\vm\vm.c" "%ROOT%\host\script_vm\runtime\t39_runtime.c" "%ROOT%\host\script_vm\runtime\t18_preflight.c" "%ROOT%\host\script_vm\runtime\t18_telemetry.c" "%ROOT%\host\script_vm\runtime\t39_fast_eval.c" "%ROOT%\host\script_vm\runtime\t39_var_cache.c" "%ROOT%\host\script_vm\runtime\t39_native_lookup.c" "%ROOT%\host\script_vm\runtime\t39_native_objpath.c" "%ROOT%\host\script_vm\runtime\t39_ar52_dispatch.c" "%ROOT%\host\script_vm\engine_ui\t18_wait_input.c" "%ROOT%\host\script_vm\engine_ui\t18_display_adapter.c" "%ROOT%\stb\b04_font_stb.c" "%ROOT%\stb\b04_image_stb.c" "%ROOT%\zlib\adler32.c" "%ROOT%\zlib\crc32.c" "%ROOT%\zlib\inflate.c" "%ROOT%\zlib\inffast.c" "%ROOT%\zlib\inftrees.c" "%ROOT%\zlib\uncompr.c" "%ROOT%\zlib\zutil.c" "%ROOT%\zlib_stub.c" "%ROOT%\vorbis\stb_vorbis.c" "%ROOT%\host\t27_img_prefetch.c" > "%LOGS%\windows-x64-compile.log" 2>&1
if errorlevel 1 exit /b 92
echo link /nologo /DEBUG /INCREMENTAL:NO /SUBSYSTEM:CONSOLE /STACK:67108864 /OUT:b04-postinit-host.exe b04_probe.obj b04_report.obj b04_horizontal.obj startup_lifted.obj windows_main.obj m15_1.obj b04_font_stb.obj b04_image_stb.obj adler32.obj crc32.obj inflate.obj inffast.obj inftrees.obj uncompr.obj zutil.obj zlib_stub.obj stb_vorbis.obj t27_img_prefetch.obj user32.lib gdi32.lib winmm.lib >> "%LOGS%\windows-x64-commands.txt"
link /nologo /DEBUG /INCREMENTAL:NO /SUBSYSTEM:CONSOLE /STACK:67108864 /OUT:b04-postinit-host.exe b04_probe.obj b04_report.obj b04_horizontal.obj startup_lifted.obj windows_main.obj m15_1.obj pack.obj instance.obj command_record.obj ref_trace.obj vm.obj t39_runtime.obj t18_preflight.obj t18_telemetry.obj t39_fast_eval.obj t39_var_cache.obj t39_native_lookup.obj t39_native_objpath.obj t39_ar52_dispatch.obj t18_wait_input.obj t18_display_adapter.obj b04_font_stb.obj b04_image_stb.obj adler32.obj crc32.obj inflate.obj inffast.obj inftrees.obj uncompr.obj zutil.obj zlib_stub.obj stb_vorbis.obj t27_img_prefetch.obj user32.lib gdi32.lib winmm.lib > "%LOGS%\windows-x64-link.log" 2>&1
if errorlevel 1 exit /b 93
certutil -hashfile b04-postinit-host.exe SHA256 > "%LOGS%\windows-x64-exe-sha256.txt"
certutil -hashfile "%ROOT%\generated\startup_lifted.c" SHA256 > "%LOGS%\windows-x64-generated-c-sha256.txt"
certutil -hashfile "%ROOT%\generated\b04_layout.h" SHA256 > "%LOGS%\windows-x64-generated-h-sha256.txt"
certutil -hashfile "%ROOT%\b04_probe.c" SHA256 > "%LOGS%\windows-x64-probe-c-sha256.txt"
certutil -hashfile "%ROOT%\b04_probe.h" SHA256 > "%LOGS%\windows-x64-probe-h-sha256.txt"
certutil -hashfile "%ROOT%\b04_report.c" SHA256 > "%LOGS%\windows-x64-report-c-sha256.txt"
certutil -hashfile "%ROOT%\b04_horizontal.c" SHA256 > "%LOGS%\windows-x64-horizontal-c-sha256.txt"
certutil -hashfile "%ROOT%\b04_horizontal.h" SHA256 > "%LOGS%\windows-x64-horizontal-h-sha256.txt"
certutil -hashfile "%ROOT%\b04_report.h" SHA256 > "%LOGS%\windows-x64-report-h-sha256.txt"
exit /b 0

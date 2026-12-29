@echo off
setlocal EnableExtensions
set "GITEXE="
for %%G in (git.exe) do set "GITEXE=%%~$PATH:G"
rem B04 postinit ARM64 NRO build: same generated C/layout as Windows x64.
set "ROOT=%~dp0.."
set "OUT=%ROOT%\build-switch"
set "LOGS=%ROOT%\logs"
set "DK=D:\muramasa-android-port\work\toolchain-mirror\extracted\opt\devkitpro"
set "GCC=%DK%\devkitA64\bin\aarch64-none-elf-gcc.exe"
set "READELF=%DK%\devkitA64\bin\aarch64-none-elf-readelf.exe"
set "OBJDUMP=%DK%\devkitA64\bin\aarch64-none-elf-objdump.exe"
set "NACPTOOL=%DK%\tools\bin\nacptool.exe"
set "ELF2NRO=%DK%\tools\bin\elf2nro.exe"
if not exist "%LOGS%" mkdir "%LOGS%"
if not exist "%OUT%" mkdir "%OUT%"
cd /d "%OUT%"
set "DEVKITPRO=%DK%"
set "DEVKITA64=%DK%\devkitA64"
set "PATH=%DK%\devkitA64\bin;%DK%\tools\bin;%PATH%"
"%GCC%" --version > "%LOGS%\nro-gcc-version.txt" 2>&1
set "SRC=%ROOT%\b04_probe.c %ROOT%\b04_report.c %ROOT%\b04_horizontal.c %ROOT%\generated\startup_lifted.c %ROOT%\host\switch_main.c %ROOT%\host\m15_1.c %ROOT%\host\script_vm\pack\pack.c %ROOT%\host\script_vm\pack\instance.c %ROOT%\host\script_vm\record\command_record.c %ROOT%\host\script_vm\reference\ref_trace.c %ROOT%\host\script_vm\vm\vm.c %ROOT%\host\script_vm\runtime\t39_runtime.c %ROOT%\host\script_vm\runtime\t18_preflight.c %ROOT%\host\script_vm\runtime\t18_telemetry.c %ROOT%\host\script_vm\runtime\t39_fast_eval.c %ROOT%\host\script_vm\runtime\t39_var_cache.c %ROOT%\host\script_vm\runtime\t39_native_lookup.c %ROOT%\host\script_vm\runtime\t39_native_objpath.c %ROOT%\host\script_vm\runtime\t39_ar52_dispatch.c %ROOT%\host\script_vm\engine_ui\t18_wait_input.c %ROOT%\host\script_vm\engine_ui\t18_display_adapter.c %ROOT%\stb\b04_font_stb.c %ROOT%\stb\b04_image_stb.c %ROOT%\zlib\adler32.c %ROOT%\zlib\crc32.c %ROOT%\zlib\inflate.c %ROOT%\zlib\inffast.c %ROOT%\zlib\inftrees.c %ROOT%\zlib\uncompr.c %ROOT%\zlib\zutil.c %ROOT%\zlib_stub.c %ROOT%\vorbis\stb_vorbis.c %ROOT%\host\t27_img_prefetch.c"
rem Opt in with B04_GPU=1. FSR1_DIR must contain AMD's two FSR1 headers.
set "T14_ACCESS_FLAGS="
if "%B04_T14_ACCESS%"=="1" set "T14_ACCESS_FLAGS=-DB04_T14_ACCESS=1"
if "%B04_T14_COST%"=="1" set "T14_ACCESS_FLAGS=%T14_ACCESS_FLAGS% -DB04_T14_COST=1"
set "GPU_FLAGS="
set "GPU_LIBS="
rem B04_WITH_DEKO3D=1 is accepted as an alias so a caller can name the
rem dependency instead of the backend.
if "%B04_WITH_DEKO3D%"=="1" set "B04_GPU=1"
if not "%B04_GPU%"=="1" goto gpu_done
if not defined UAM_EXE set "UAM_EXE=%DK%\tools\bin\uam.exe"
rem PYTHON overrides the interpreter used for the shader embedder, so a build
rem host without python.exe on PATH can still produce the B04_GPU NRO.
if not defined PYTHON set "PYTHON=python"
if defined FSR1_DIR goto gpu_fsr
"%PYTHON%" "%ROOT%\host\gpu\build_shaders.py" --uam "%UAM_EXE%" --out "%OUT%\gpu"
if errorlevel 1 exit /b 96
goto gpu_link
:gpu_fsr
"%PYTHON%" "%ROOT%\host\gpu\build_shaders.py" --uam "%UAM_EXE%" --out "%OUT%\gpu" --fsr "%FSR1_DIR%"
if errorlevel 1 exit /b 96
:gpu_link
set "GPU_FLAGS=-DB04_GPU=1 -I%OUT%\gpu -I%DK%\portlibs\switch\include -L%DK%\portlibs\switch\lib"
set "GPU_LIBS=-ldeko3d -lstdc++"
set "SRC=%SRC% %ROOT%\host\gpu\gpu.c"
:gpu_done
rem PLANB-55: stamp the exact tree being compiled into the loading overlay.
set "GITSHA=unknown"
set "GITDIRTY="
if defined GITEXE for /f "delims=" %%H in ('cmd /c ""%GITEXE%" -C "%ROOT%" rev-parse --short=8 HEAD" 2^>nul') do set "GITSHA=%%H"
if defined GITEXE for /f "delims=" %%S in ('cmd /c ""%GITEXE%" -C "%ROOT%" status --porcelain" 2^>nul') do set "GITDIRTY=-dirty"
> "%OUT%\b04_build_id.h" echo #ifndef B04_BUILD_ID
>> "%OUT%\b04_build_id.h" echo #define B04_BUILD_ID "planb56-%GITSHA%%GITDIRTY%"
>> "%OUT%\b04_build_id.h" echo #endif
type "%OUT%\b04_build_id.h" > "%LOGS%\nro-build-id.txt"
echo "%GCC%" -std=c11 -O2 %T14_ACCESS_FLAGS% -fno-semantic-interposition -include math.h -D__SWITCH__ -fPIE -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -I"%OUT%" -I"%ROOT%" -I"%ROOT%\host" -I"%ROOT%\generated" -I"%ROOT%\zlib" -I"%DK%\libnx\include" -specs="%DK%\libnx\switch.specs" -L"%DK%\libnx\lib" %GPU_FLAGS% %SRC% %GPU_LIBS% -lm -lnx -o b04-postinit.nro > "%LOGS%\nro-commands.txt"
"%GCC%" -std=c11 -O2 %T14_ACCESS_FLAGS% -fno-semantic-interposition -include math.h -D__SWITCH__ -fPIE -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -I"%OUT%" -I"%ROOT%" -I"%ROOT%\host" -I"%ROOT%\generated" -I"%ROOT%\zlib" -I"%DK%\libnx\include" -specs="%DK%\libnx\switch.specs" -L"%DK%\libnx\lib" %GPU_FLAGS% %SRC% %GPU_LIBS% -lm -lnx -o b04-postinit.elf > "%LOGS%\nro-compile-link.log" 2>&1
if errorlevel 1 exit /b 92
echo "%NACPTOOL%" --create "B04 postinit" "B route" "1.0" "b04-postinit.nacp" >> "%LOGS%\nro-commands.txt"
"%NACPTOOL%" --create "B04 postinit" "B route" "1.0" "b04-postinit.nacp" > "%LOGS%\nro-nacp.log" 2>&1
if errorlevel 1 exit /b 93
echo "%ELF2NRO%" b04-postinit.elf b04-postinit.nro --nacp=b04-postinit.nacp >> "%LOGS%\nro-commands.txt"
"%ELF2NRO%" b04-postinit.elf b04-postinit.nro --nacp=b04-postinit.nacp > "%LOGS%\nro-elf2nro.log" 2>&1
if errorlevel 1 exit /b 94
"%READELF%" -h b04-postinit.elf > "%LOGS%\nro-readelf-header.txt" 2>&1
"%OBJDUMP%" -f b04-postinit.elf > "%LOGS%\nro-objdump-file.txt" 2>&1
rem PLANB-49: refuse to pack an .nro whose TLS image no longer hides
rem compiler-TLS offsets 54/408 from Ryujinx KThread.GetThreadName().
rem Locate a Python 3 without assuming the caller's PATH has one.
set "PY="
for %%P in (python.exe) do if not defined PY if not "%%~$PATH:P"=="" set "PY=%%~$PATH:P"
if not defined PY if exist "%LOCALAPPDATA%\Programs\Python\Python312\python.exe" set "PY=%LOCALAPPDATA%\Programs\Python\Python312\python.exe"
if not defined PY if exist "%SystemDrive%\actions-runner\tools\python312\python.exe" set "PY=%SystemDrive%\actions-runner\tools\python312\python.exe"
if not defined PY goto tlsguard_skip
"%PY%" "%ROOT%\b04_check_tls_guard.py" b04-postinit.elf > "%LOGS%\nro-tlsguard.txt" 2>&1
if errorlevel 1 goto tlsguard_fail
type "%LOGS%\nro-tlsguard.txt"
goto tlsguard_done
:tlsguard_skip
echo TLSGUARD_SKIPPED no-python > "%LOGS%\nro-tlsguard.txt"
type "%LOGS%\nro-tlsguard.txt"
:tlsguard_done
"%SystemRoot%\System32\certutil.exe" -hashfile b04-postinit.elf SHA256 > "%LOGS%\nro-elf-sha256.txt"
"%SystemRoot%\System32\certutil.exe" -hashfile b04-postinit.nacp SHA256 > "%LOGS%\nro-nacp-sha256.txt"
"%SystemRoot%\System32\certutil.exe" -hashfile b04-postinit.nro SHA256 > "%LOGS%\nro-nro-sha256.txt"
"%SystemRoot%\System32\certutil.exe" -hashfile "%ROOT%\b04_horizontal.c" SHA256 > "%LOGS%\nro-horizontal-c-sha256.txt"
"%SystemRoot%\System32\certutil.exe" -hashfile "%ROOT%\b04_horizontal.h" SHA256 > "%LOGS%\nro-horizontal-h-sha256.txt"
"%SystemRoot%\System32\certutil.exe" -hashfile "%ROOT%\generated\startup_lifted.c" SHA256 > "%LOGS%\nro-generated-c-sha256.txt"
"%SystemRoot%\System32\certutil.exe" -hashfile "%ROOT%\generated\b04_layout.h" SHA256 > "%LOGS%\nro-generated-h-sha256.txt"
exit /b 0

:tlsguard_fail
type "%LOGS%\nro-tlsguard.txt"
exit /b 95

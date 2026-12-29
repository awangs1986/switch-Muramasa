@echo off
setlocal EnableExtensions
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
set "SRC=%ROOT%\b04_probe.c %ROOT%\b04_report.c %ROOT%\generated\startup_lifted.c %ROOT%\host\switch_main.c %ROOT%\zlib\adler32.c %ROOT%\zlib\crc32.c %ROOT%\zlib\inflate.c %ROOT%\zlib\inffast.c %ROOT%\zlib\inftrees.c %ROOT%\zlib\uncompr.c %ROOT%\zlib\zutil.c %ROOT%\zlib_stub.c"
echo "%GCC%" -std=c11 -O2 -include math.h -D__SWITCH__ -DB04_ACTUAL_THREAD_DEFAULT=1 -fPIE -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -I"%ROOT%" -I"%ROOT%\host" -I"%ROOT%\generated" -I"%ROOT%\zlib" -I"%DK%\libnx\include" -specs="%DK%\libnx\switch.specs" -L"%DK%\libnx\lib" %SRC% -lm -lnx -o b04-postinit.nro > "%LOGS%\nro-commands.txt"
"%GCC%" -std=c11 -O2 -include math.h -D__SWITCH__ -DB04_ACTUAL_THREAD_DEFAULT=1 -fPIE -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -I"%ROOT%" -I"%ROOT%\host" -I"%ROOT%\generated" -I"%ROOT%\zlib" -I"%DK%\libnx\include" -specs="%DK%\libnx\switch.specs" -L"%DK%\libnx\lib" %SRC% -lm -lnx -o b04-postinit.elf > "%LOGS%\nro-compile-link.log" 2>&1
if errorlevel 1 exit /b 92
echo "%NACPTOOL%" --create "B04 postinit" "B route" "1.0" "b04-postinit.nacp" >> "%LOGS%\nro-commands.txt"
"%NACPTOOL%" --create "B04 postinit" "B route" "1.0" "b04-postinit.nacp" > "%LOGS%\nro-nacp.log" 2>&1
if errorlevel 1 exit /b 93
echo "%ELF2NRO%" b04-postinit.elf b04-postinit.nro --nacp=b04-postinit.nacp >> "%LOGS%\nro-commands.txt"
"%ELF2NRO%" b04-postinit.elf b04-postinit.nro --nacp=b04-postinit.nacp > "%LOGS%\nro-elf2nro.log" 2>&1
if errorlevel 1 exit /b 94
"%READELF%" -h b04-postinit.elf > "%LOGS%\nro-readelf-header.txt" 2>&1
"%OBJDUMP%" -f b04-postinit.elf > "%LOGS%\nro-objdump-file.txt" 2>&1
"%SystemRoot%\System32\certutil.exe" -hashfile b04-postinit.elf SHA256 > "%LOGS%\nro-elf-sha256.txt"
"%SystemRoot%\System32\certutil.exe" -hashfile b04-postinit.nacp SHA256 > "%LOGS%\nro-nacp-sha256.txt"
"%SystemRoot%\System32\certutil.exe" -hashfile b04-postinit.nro SHA256 > "%LOGS%\nro-nro-sha256.txt"
"%SystemRoot%\System32\certutil.exe" -hashfile "%ROOT%\generated\startup_lifted.c" SHA256 > "%LOGS%\nro-generated-c-sha256.txt"
"%SystemRoot%\System32\certutil.exe" -hashfile "%ROOT%\generated\b04_layout.h" SHA256 > "%LOGS%\nro-generated-h-sha256.txt"
exit /b 0

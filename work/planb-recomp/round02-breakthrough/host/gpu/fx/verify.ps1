param([Parameter(Mandatory=$true)][string]$Sdk)
$ErrorActionPreference='Stop'
$root=Join-Path $PSScriptRoot ('check-'+[guid]::NewGuid().ToString('N'))
$oldDkp=$env:DEVKITPRO
Push-Location $PSScriptRoot
try {
$env:DEVKITPRO=$Sdk.Replace("\","/")
python -B prepare.py --out $root --uam "$Sdk/tools/bin/uam.exe"
if($LASTEXITCODE){throw 'Preparation failed'}
Set-Location $root
$kits='C:\Program Files (x86)\Windows Kits\10'
$ver='10.0.26100.0'
$vcvars='C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat'
if((Test-Path verify.exe) -or (Test-Path verify.obj)){throw 'Use a fresh directory'}
& $env:ComSpec /d /c "call `"$vcvars`" >nul && cl /nologo /std:c++17 /EHsc /O2 /W3 /utf-8 /WX /I`"$kits\Include\$ver\ucrt`" /I`"$kits\Include\$ver\um`" /I`"$kits\Include\$ver\shared`" /I`"$kits\Include\$ver\winrt`" /I. ..\verify.cpp /link /LIBPATH:`"$kits\Lib\$ver\ucrt\x64`" /LIBPATH:`"$kits\Lib\$ver\um\x64`""
if($LASTEXITCODE){throw 'Host build failed'}
& .\verify.exe
if($LASTEXITCODE){throw "D3D11 differential failed $LASTEXITCODE"}

Push-Location negative
try {
    $neg = & $env:ComSpec /d /c "..\verify.exe 2>&1"
    if ($LASTEXITCODE -ne 3 -or "$neg" -notmatch 'DIFF tag=417AA6-mask-BGR .*lane=3') {throw "Negative control failed: $neg"}
    Write-Output 'PASS negative control detected alpha error'
} finally { Pop-Location }
$module=[IO.File]::ReadAllBytes((Join-Path $root 'effects.dksh'))
Set-Content -Encoding Ascii -Path module.inc -Value ('static const unsigned char module[]={' + ($module -join ',') + '};')
& "$Sdk/devkitA64/bin/aarch64-none-elf-g++.exe" -std=gnu++17 -Werror -O2 -fno-strict-aliasing -fno-exceptions -fno-rtti -D__SWITCH__ -fPIE "-march=armv8-a+crc+crypto" "-mtune=cortex-a57" "-mtp=soft" -I. "-I$Sdk/libnx/include" "-specs=$Sdk/libnx/switch.specs" "-L$Sdk/libnx/lib" "-I$Sdk/portlibs/switch/include" "-L$Sdk/portlibs/switch/lib" ../switch_replay.cpp -ldeko3d -lm -lnx -o fx-replay.elf
if($LASTEXITCODE){throw 'ARM64 build failed'}
& "$Sdk/tools/bin/elf2nro.exe" fx-replay.elf fx-replay.nro
if($LASTEXITCODE){throw 'elf2nro failed'}
Get-FileHash fx-replay.nro | Format-List
Write-Output "Artifacts $root"
} finally { $env:DEVKITPRO=$oldDkp; Pop-Location }
exit 0

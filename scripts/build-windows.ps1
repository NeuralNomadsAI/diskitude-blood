# Builds dist\diskitude-blood.exe. Needs `blood` and `clang` on PATH, and the Windows SDK for mt.exe.
$ErrorActionPreference = 'Stop'
Set-Location "$PSScriptRoot\.."
New-Item -ItemType Directory dist -Force | Out-Null
$exe = 'dist\diskitude-blood.exe'
blood --no-color build diskitude.main -o $exe
if ($LASTEXITCODE) { exit $LASTEXITCODE }

# Administrators get the UAC prompt (reading the NTFS table needs it); standard users do not.
$mt = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin\*\x64\mt.exe" | Sort-Object FullName | Select-Object -Last 1
if (!$mt) { throw 'mt.exe not found: install the Windows SDK' }
$manifest = "$exe.manifest"
& $mt.FullName -nologo "-inputresource:$exe;#1" "-out:$manifest"
$text = Get-Content $manifest -Raw
if ($text -notmatch 'level="asInvoker"') { throw 'unexpected manifest in the executable' }
$text.Replace('level="asInvoker"', 'level="highestAvailable"') | Set-Content $manifest
& $mt.FullName -nologo -manifest $manifest "-outputresource:$exe;#1"
$failed = $LASTEXITCODE
Remove-Item $manifest
exit $failed

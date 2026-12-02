<#
  MultiFever3 spike: zbiera wyniki do folderu spike_out. Tylko odczyt plikow gry, zapis wylacznie do -OutDir.

  Uzycie (PowerShell):
    # raz, dla czystej kopii gry (exe + dll):
    .\collect.ps1 -GameDir "F:\Transport Fever 3 - MultiFever3"
    # po KAZDYM uruchomieniu gry z modem (przed kolejnym startem, bo stdout.txt jest nadpisywany):
    .\collect.ps1 -UserDataDir "C:\Users\<nazwa>\AppData\Roaming\Transport Fever 3" -Run 1
  Jesli polityka wykonywania blokuje skrypt:
    powershell -ExecutionPolicy Bypass -File .\collect.ps1 ...
#>
param(
  [string]$GameDir,
  [string]$UserDataDir,
  [string]$Run = "1",
  [string]$OutDir = ".\spike_out"
)

$ErrorActionPreference = "Stop"
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

if ($GameDir) {
  $exe = Join-Path $GameDir "TransportFever3.exe"
  $info = @()
  if (Test-Path $exe) {
    $info += "exe: $exe"
    $info += "sha256: " + (Get-FileHash $exe -Algorithm SHA256).Hash
    $vi = (Get-Item $exe).VersionInfo
    $info += ($vi | Format-List * | Out-String)
  } else {
    $info += "BRAK TransportFever3.exe w $GameDir"
  }
  $info | Set-Content (Join-Path $OutDir "exe_info.txt")

  Get-ChildItem $GameDir -Recurse -File -Filter *.dll |
    Select-Object FullName, Length | Format-Table -AutoSize | Out-String -Width 400 |
    Set-Content (Join-Path $OutDir "dlls.txt")

  Get-ChildItem $GameDir -Recurse -File |
    Where-Object { $_.Name -like "*.tl" } |
    Select-Object FullName, Length | Format-Table -AutoSize | Out-String -Width 400 |
    Set-Content (Join-Path $OutDir "tealdef_files.txt")

  Get-ChildItem $GameDir -Depth 2 |
    Select-Object FullName, Length | Format-Table -AutoSize | Out-String -Width 400 |
    Set-Content (Join-Path $OutDir "tree_depth2.txt")

  Write-Host "Zapisano exe_info.txt, dlls.txt, tealdef_files.txt, tree_depth2.txt w $OutDir"
}

if ($UserDataDir) {
  $stdout = Join-Path $UserDataDir "crash_dump\stdout.txt"
  if (Test-Path $stdout) {
    $lines = Select-String -Path $stdout -Pattern "MF3PROBE|mf3_spike|rror|WARNING" |
      ForEach-Object { $_.Line }
    $lines | Set-Content (Join-Path $OutDir "run_${Run}_probe.txt")
    Copy-Item $stdout (Join-Path $OutDir "run_${Run}_stdout_full.txt") -Force
    $n = ($lines | Where-Object { $_ -like "*MF3PROBE*" }).Count
    Write-Host "Run ${Run}: $n linii MF3PROBE -> $OutDir\run_${Run}_probe.txt"
    if ($n -eq 0) { Write-Host "UWAGA: brak linii MF3PROBE (mod nie zaladowany albo inny plik logu)." }
  } else {
    Write-Host "Nie znaleziono $stdout. Sprawdz -UserDataDir (folder z crash_dump)."
  }
}

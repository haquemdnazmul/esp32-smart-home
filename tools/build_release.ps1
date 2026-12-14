# Build the firmware and put the files for the web installer (install.html) into firmware/bin.
# Usage (PowerShell, from the repo folder):   powershell -ExecutionPolicy Bypass -File tools\build_release.ps1
# Optional: -Upload COM10   also flashes a connected ESP32 after building.
param([string]$Upload = "")
$ErrorActionPreference = "Stop"
$repo   = Split-Path -Parent $PSScriptRoot
$sketch = Join-Path $repo "firmware\ESP32_Smart_Home"
$binDir = Join-Path $repo "firmware\bin"
$fqbn   = "esp32:esp32:esp32:PartitionScheme=huge_app"
$build  = "C:\Users\Public\esp32_release_build"     # ASCII-only path (the ESP32 linker breaks on non-English folder names)

# arduino-cli: the one bundled with Arduino IDE 2, or one on PATH
$cli = Join-Path $env:LOCALAPPDATA "Programs\Arduino IDE\resources\app\lib\backend\resources\arduino-cli.exe"
if (-not (Test-Path $cli)) { $cli = (Get-Command arduino-cli -ErrorAction Stop).Source }

# If the Arduino data folder path has non-ASCII characters, reach it through a temporary drive letter
$data = Join-Path $env:LOCALAPPDATA "Arduino15"
$subst = $null
if ($data -match '[^\x00-\x7F]') {
  foreach ($d in 'X','Y','W','V') { if (-not (Test-Path "${d}:\")) { $subst = "${d}:"; break } }
  subst $subst $env:LOCALAPPDATA
  $env:ARDUINO_DIRECTORIES_DATA = "$subst\Arduino15"
}

try {
  python (Join-Path $repo "tools\embed_app.py")
  & $cli compile --fqbn $fqbn --build-path $build $sketch
  if ($LASTEXITCODE -ne 0) { throw "compile failed" }

  $ver = (Select-String -Path (Join-Path $sketch "ESP32_Smart_Home.ino") -Pattern 'FW_VERSION\s*=\s*"([^"]+)"').Matches[0].Groups[1].Value
  New-Item -ItemType Directory -Force $binDir | Out-Null
  Copy-Item "$build\ESP32_Smart_Home.ino.bootloader.bin" "$binDir\bootloader.bin" -Force
  Copy-Item "$build\ESP32_Smart_Home.ino.partitions.bin" "$binDir\partitions.bin" -Force
  Copy-Item "$build\boot_app0.bin" "$binDir\boot_app0.bin" -Force
  Copy-Item "$build\ESP32_Smart_Home.ino.bin" "$binDir\esp32-smart-home.bin" -Force

  # Separate parts (not one merged image) so an update keeps the settings stored in NVS.
  $manifest = [ordered]@{
    name = "ESP32 Smart Home"; version = $ver; new_install_prompt_erase = $true
    builds = @(@{ chipFamily = "ESP32"; parts = @(
      @{ path = "bin/bootloader.bin";       offset = 4096 },
      @{ path = "bin/partitions.bin";       offset = 32768 },
      @{ path = "bin/boot_app0.bin";        offset = 57344 },
      @{ path = "bin/esp32-smart-home.bin"; offset = 65536 }) })
  }
  $json = $manifest | ConvertTo-Json -Depth 6
  [IO.File]::WriteAllText((Join-Path $repo "firmware\manifest.json"), $json, (New-Object Text.UTF8Encoding $false))
  Write-Host "Firmware $ver ready in firmware\bin (+ firmware\manifest.json)"

  if ($Upload) {
    & $cli upload -p $Upload --fqbn $fqbn --input-dir $build $sketch
    if ($LASTEXITCODE -ne 0) { throw "upload failed" }
  }
} finally {
  if ($subst) { subst $subst /D }
}

# SPDX-License-Identifier: LicenseRef-PolyForm-Strict-1.0.0
# Puts the licence texts and versions of the FFmpeg and adb we ship into the package.
# Stops the build when one is missing (THIRD_PARTY_NOTICES.md section 2.1).
param(
    [Parameter(Mandatory)][string]$Ffmpeg,
    [Parameter(Mandatory)][string]$Adb,
    [Parameter(Mandatory)][string]$Out
)
$ErrorActionPreference = "Stop"

# FFmpeg builds keep LICENSE and README.txt next to the program or one folder up, beside bin\.
$FfDir = Split-Path -Parent $Ffmpeg
$FfDirs = @($FfDir, (Split-Path -Parent $FfDir))
function Find-Beside([string]$Name, [string[]]$Dirs, [string]$Tool) {
    foreach ($d in $Dirs) {
        $p = Join-Path $d $Name
        if (Test-Path $p -PathType Leaf) { return $p }
    }
    throw "$Name is missing beside $Tool, so this copy can't be shipped. Use a full download of it."
}
$FfLicense = Find-Beside "LICENSE" $FfDirs $Ffmpeg
$FfReadme = Find-Beside "README.txt" $FfDirs $Ffmpeg   # names the exact source commit
$AdbNotice = Find-Beside "NOTICE.txt" @(Split-Path -Parent $Adb) $Adb

New-Item -ItemType Directory -Force -Path $Out | Out-Null
& $Ffmpeg -version | Set-Content (Join-Path $Out "ffmpeg-version.txt") -Encoding ASCII
if ($LASTEXITCODE) { throw "$Ffmpeg -version failed" }
& $Adb version | Where-Object { $_ -notmatch "^Installed as" } | Set-Content (Join-Path $Out "adb-version.txt") -Encoding ASCII
if ($LASTEXITCODE) { throw "$Adb version failed" }
Copy-Item $FfLicense (Join-Path $Out "ffmpeg-LICENSE.txt") -Force
Copy-Item $FfReadme (Join-Path $Out "ffmpeg-README.txt") -Force
Copy-Item $AdbNotice (Join-Path $Out "platform-tools-NOTICE.txt") -Force

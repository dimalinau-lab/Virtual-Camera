# Package Release Script for VirtualCamNative
param (
    [string]$Version = "3.3.0",
    [switch]$BuildInstaller = $false
)

$ErrorActionPreference = "Stop"
$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$BinDir = Join-Path $ScriptDir "bin"
$OutputDir = Join-Path $ScriptDir "installer_output"

if (-not (Test-Path $OutputDir)) {
    New-Item -ItemType Directory -Path $OutputDir | Out-Null
}

Write-Host "==================================================" -ForegroundColor Cyan
Write-Host "   VirtualCam Packaging Engine v$Version" -ForegroundColor Cyan
Write-Host "==================================================" -ForegroundColor Cyan

# 1. Verify binaries
$RequiredBinaries = @("VirtualCam.exe", "VirtualCam.dll", "VirtualCam32.dll")
foreach ($bin in $RequiredBinaries) {
    $p = Join-Path $BinDir $bin
    if (-not (Test-Path $p)) {
        Write-Error "Required binary not found: $p"
    }
}

# 2. Stage files for Hot-Swap ZIP
$TempStage = Join-Path $env:TEMP ("vcn_stage_" + [System.Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $TempStage | Out-Null

try {
    Write-Host "`n[1/3] Creating Hot-Swap Update ZIP archive..." -ForegroundColor Yellow
    
    $Exclude = @("*.pdb", "*.txt", "*.log", "*.zip", "*.old", "*.old_*", "*.pending", "NativeMFVirtualCam.dll", "VirtualCamTests.exe", "config.json", "unins*", "VC_redist*", "Release")
    Get-ChildItem -Path $BinDir -Exclude $Exclude | ForEach-Object {
        Copy-Item -Path $_.FullName -Destination $TempStage -Recurse -Force
    }
    # Strip unused FFmpeg CLI tools & unused libraries if present in staged ffmpeg/
    $StagedFfmpeg = Join-Path $TempStage "ffmpeg"
    if (Test-Path $StagedFfmpeg) {
        Get-ChildItem -Path $StagedFfmpeg -File | Where-Object {
            $_.Name -notmatch '^(avcodec|avutil|swscale|swresample)-.*\.dll$'
        } | Remove-Item -Force -ErrorAction SilentlyContinue
    }

    # Duplicate VirtualCam.exe as VirtualCamNative.exe for backward compatibility
    Copy-Item (Join-Path $BinDir "VirtualCam.exe") (Join-Path $TempStage "VirtualCamNative.exe") -Force

    # Stage release notes for in-app "What's New" & post-update dialog
    $NotesCandidates = @(
        (Join-Path $ScriptDir "RELEASE_NOTES_v$Version.md"),
        (Join-Path $ScriptDir "RELEASE_NOTES.md")
    )
    foreach ($nc in $NotesCandidates) {
        if (Test-Path $nc) {
            Copy-Item $nc (Join-Path $TempStage "RELEASE_NOTES.md") -Force
            Copy-Item $nc (Join-Path $BinDir "RELEASE_NOTES.md") -Force
            break
        }
    }

    $ZipPath = Join-Path $OutputDir "VirtualCam_Update.zip"
    if (Test-Path $ZipPath) {
        Remove-Item -Path $ZipPath -Force
    }

    $TarExe = Join-Path $env:SystemRoot "System32\tar.exe"
    if (Test-Path $TarExe) {
        Push-Location $TempStage
        try {
            & $TarExe -a -c -f $ZipPath *
            if ($LASTEXITCODE -ne 0) { throw "tar.exe failed with exit code $LASTEXITCODE" }
        } finally {
            Pop-Location
        }
    } else {
        Compress-Archive -Path "$TempStage\*" -DestinationPath $ZipPath -CompressionLevel Optimal
    }

    # Duplicate ZIP with all supported naming patterns
    Copy-Item $ZipPath (Join-Path $OutputDir "VirtualCamNative_Update.zip") -Force
    Copy-Item $ZipPath (Join-Path $OutputDir "VirtualCam-v$Version.zip") -Force

    # Standalone binaries in installer_output
    Copy-Item (Join-Path $BinDir "VirtualCam.exe") (Join-Path $OutputDir "VirtualCam.exe") -Force
    Copy-Item (Join-Path $BinDir "VirtualCam.exe") (Join-Path $OutputDir "VirtualCamNative.exe") -Force

    $zipItem = Get-Item $ZipPath
    $zipMb = [Math]::Round(($zipItem.Length / 1048576), 2)
    $zipHash = (Get-FileHash $ZipPath -Algorithm SHA256).Hash

    Write-Host "   -> Hot-Swap ZIP created: $ZipPath" -ForegroundColor Green
    Write-Host "   -> Size: $zipMb MB ($($zipItem.Length) bytes)" -ForegroundColor Green
    Write-Host "   -> SHA256: $zipHash" -ForegroundColor DarkGray
}
finally {
    if (Test-Path $TempStage) {
        Remove-Item -Path $TempStage -Recurse -Force -ErrorAction SilentlyContinue
    }
}

# 3. Optional Inno Setup Compiler check (skipped by default for Hot-Swap purity)
if ($BuildInstaller) {
    Write-Host "`n[2/3] Checking Inno Setup Compiler..." -ForegroundColor Yellow
    $InnoCompilers = @(
        "D:\Inno Setup 6\ISCC.exe",
        "C:\Program Files (x86)\Inno Setup 6\ISCC.exe",
        "C:\Program Files\Inno Setup 6\ISCC.exe"
    )

    $IsccPath = $null
    foreach ($path in $InnoCompilers) {
        if (Test-Path $path) {
            $IsccPath = $path
            break
        }
    }

    if ($IsccPath) {
        Write-Host "   -> Building full installer via $IsccPath..." -ForegroundColor Cyan
        $IssFile = Join-Path $ScriptDir "installer.iss"
        & $IsccPath "/DMyAppVersion=$Version" $IssFile
        if ($LASTEXITCODE -ne 0) { throw "ISCC.exe failed with exit code $LASTEXITCODE" }
        $InstallerExe = Join-Path $OutputDir "VirtualCam_Setup_v$Version.exe"
        if (Test-Path $InstallerExe) {
            $instItem = Get-Item $InstallerExe
            $instMb = [Math]::Round(($instItem.Length / 1048576), 2)
            Write-Host "   -> Full installer created: $InstallerExe ($instMb MB)" -ForegroundColor Green

            $LegacyInstaller = Join-Path $OutputDir "VirtualCamNative_Setup_v$Version.exe"
            Copy-Item $InstallerExe $LegacyInstaller -Force
        }
    } else {
        throw "Inno Setup (ISCC.exe) not found, cannot build installer with -BuildInstaller."
    }
} else {
    Write-Host "`n[2/3] Full installer compilation skipped (Hot-Swap mode)." -ForegroundColor Gray
}

# 4. Stage Android APK
Write-Host "`n[3/3] Packaging Android APK..." -ForegroundColor Yellow
$ApkCandidates = @(
    (Join-Path $ScriptDir "VirtualCam-v$Version.apk"),
    (Join-Path $BinDir "VirtualCam-v$Version.apk"),
    (Join-Path $ScriptDir "android\VirtualCam-v$Version.apk"),
    (Join-Path $ScriptDir "android\app\build\outputs\apk\release\app-release.apk")
)

$TargetApk = Join-Path $OutputDir "VirtualCam-v$Version.apk"
$CopiedApk = $false
foreach ($apk in $ApkCandidates) {
    if (Test-Path $apk) {
        Copy-Item -Path $apk -Destination $TargetApk -Force
        $apkItem = Get-Item $TargetApk
        $apkMb = [Math]::Round(($apkItem.Length / 1048576), 2)
        Write-Host "   -> Android APK staged: $TargetApk ($apkMb MB)" -ForegroundColor Green
        $CopiedApk = $true
        break
    }
}
if (-not $CopiedApk) {
    $fallbackApk = Get-ChildItem -Path $BinDir -Filter "VirtualCam-v*.apk" -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 1
    if ($fallbackApk) {
        $TargetApk = Join-Path $OutputDir $fallbackApk.Name
        Copy-Item -Path $fallbackApk.FullName -Destination $TargetApk -Force
        $apkMb = [Math]::Round(($fallbackApk.Length / 1048576), 2)
        Write-Host "   -> Android APK staged (latest): $TargetApk ($apkMb MB)" -ForegroundColor Green
        $CopiedApk = $true
    }
}

if (-not $CopiedApk) {
    Write-Host "   -> Android APK not found. APK packaging skipped." -ForegroundColor DarkYellow
}

# 5. Generate SHA256SUMS.txt
$SumFile = Join-Path $OutputDir "SHA256SUMS.txt"
$SumList = [System.Collections.Generic.List[string]]::new()
$TargetFiles = @(
    "VirtualCam_Setup_v$Version.exe",
    "VirtualCam_Update.zip",
    "VirtualCam-v$Version.zip",
    "VirtualCam-v$Version.apk",
    "VirtualCamNative_Setup_v$Version.exe",
    "VirtualCamNative_Update.zip",
    "VirtualCam.exe",
    "VirtualCamNative.exe"
)

foreach ($tf in $TargetFiles) {
    $tfPath = Join-Path $OutputDir $tf
    if (Test-Path $tfPath) {
        $hash = (Get-FileHash $tfPath -Algorithm SHA256).Hash.ToLowerInvariant()
        $SumList.Add("$hash  $tf")
    }
}

[System.IO.File]::WriteAllLines($SumFile, $SumList, [System.Text.UTF8Encoding]::new($false))
Write-Host "`n   -> SHA256SUMS.txt updated with $($SumList.Count) checksums." -ForegroundColor Green

Write-Host "`n==================================================" -ForegroundColor Cyan
Write-Host "   Packaging completed successfully!" -ForegroundColor Cyan
Write-Host "==================================================" -ForegroundColor Cyan

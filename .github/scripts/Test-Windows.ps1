# The Windows setup program checked the way a person meets it: it is run, the files are looked for where
# OBS Studio reads them, and then a real OBS Studio is started with the plugin in it. The plugin presses
# its own button once (STORMCLIP_SELFTEST) and this reads OBS's log and the profile files. It is
# scripts/selftest-macos.sh for Windows, and it runs on a machine that is thrown away afterwards, so it
# uses the machine's own OBS settings folder.
[CmdletBinding()]
param(
    # The OBS Studio versions to start: the oldest the plugin supports and the newest it was tried with.
    [string[]] $ObsVersions = @('31.1.1', '33.0.3')
)

$ErrorActionPreference = 'Stop'

if ( $env:CI -eq $null ) {
    throw "Test-Windows.ps1 changes this machine's OBS settings: it runs on a CI machine only."
}

$ProjectRoot = Resolve-Path -Path "$PSScriptRoot/../.."
$BuildSpec = Get-Content -Path "${ProjectRoot}/buildspec.json" -Raw | ConvertFrom-Json
$Name = $BuildSpec.name
$Installer = "${ProjectRoot}\release\${Name}-$($BuildSpec.version)-windows-x64-Installer.exe"
$ZipArchive = "${ProjectRoot}\release\${Name}-$($BuildSpec.version)-windows-x64.zip"
$Installed = "${env:ProgramData}\obs-studio\plugins\${Name}"
$Work = Join-Path $env:RUNNER_TEMP "stormclip-selftest"
$script:Failed = $false

function Check {
    param([string] $What, [bool] $Ok)
    if ( $Ok ) { Write-Host "ok    ${What}" } else { Write-Host "FAIL  ${What}"; $script:Failed = $true }
}

# Every pattern is found in the file.
function Check-File {
    param([string] $What, [string] $File, [string[]] $Patterns)
    $Text = if ( Test-Path -Path $File ) { Get-Content -Path $File -Raw } else { '' }
    $Ok = $Text -ne ''
    foreach ( $Pattern in $Patterns ) {
        if ( $Text -notmatch $Pattern ) { $Ok = $false }
    }
    Check $What $Ok
}

Write-Host "::group::Run the setup program"
if ( ! ( Test-Path -Path $Installer ) ) { throw "No setup program at ${Installer}. Package the plugin first." }
New-Item -ItemType Directory -Force -Path $Work | Out-Null
$Setup = Start-Process -FilePath $Installer -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', "/LOG=${Work}\setup.log" -Wait -PassThru
Get-Content -Path "${Work}\setup.log" -ErrorAction SilentlyContinue | Select-Object -Last 15
Write-Host "::endgroup::"
Check "the setup program finished without an error" ($Setup.ExitCode -eq 0)
Check "the plugin is where OBS Studio looks for it" (Test-Path -Path "${Installed}\bin\64bit\${Name}.dll")
Check "its texts came with it" (Test-Path -Path "${Installed}\data\locale\en-US.ini")
Check "the licence came with it" (Test-Path -Path "${Installed}\LICENSE.txt")
Check "debug files stayed out" (@(Get-ChildItem -Path $Installed -Recurse -Filter '*.pdb').Count -eq 0)
Check "it can be removed again" (@(Get-ChildItem -Path $Installed -Filter 'unins*.exe').Count -eq 1)

if ( Test-Path -Path $ZipArchive ) {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $Zip = [System.IO.Compression.ZipFile]::OpenRead($ZipArchive)
    try {
        $Entries = @($Zip.Entries | ForEach-Object { $_.FullName })
        Check "the Windows zip includes LICENSE.txt" (($Entries -match 'LICENSE\.txt$').Count -ge 1)
        Check "the Windows zip excludes debug pdb files" (($Entries -match '\.pdb$').Count -eq 0)
    } finally {
        $Zip.Dispose()
    }
}

# OBS Studio needs Media Foundation, which a Windows Server does not have until it is asked for.
if ( Get-Command Get-WindowsFeature -ErrorAction SilentlyContinue ) {
    if ( ! ( Get-WindowsFeature -Name Server-Media-Foundation ).Installed ) {
        Write-Host "::group::Add Media Foundation"
        Install-WindowsFeature -Name Server-Media-Foundation | Format-List Success, RestartNeeded, ExitCode
        Write-Host "::endgroup::"
    }
}

foreach ( $ObsVersion in $ObsVersions ) {
    Write-Host ""
    Write-Host "OBS Studio ${ObsVersion}"
    $Obs = Join-Path $Work "obs-${ObsVersion}"
    $Zip = Join-Path $Work "obs-${ObsVersion}.zip"
    Invoke-WebRequest -Uri "https://github.com/obsproject/obs-studio/releases/download/${ObsVersion}/OBS-Studio-${ObsVersion}-Windows-x64.zip" -OutFile $Zip
    Expand-Archive -Path $Zip -DestinationPath $Obs -Force

    # Fresh settings for each OBS: OBS's default Simple mode, 1440p output, conflicting overrides,
    # and a dummy service.json to verify stream settings carry over untouched.
    $Config = "${env:APPDATA}\obs-studio"
    if ( Test-Path -Path $Config ) { Rename-Item -Path $Config -NewName "obs-studio-before-${ObsVersion}" }
    $Seed = "${Config}\basic\profiles\Untitled"
    $Frames = Join-Path $Work "frames-${ObsVersion}"
    New-Item -ItemType Directory -Force -Path $Seed, $Frames | Out-Null
    New-Item -ItemType File -Force -Path (Join-Path $Frames '.stormclip-selftest') | Out-Null
    Set-Content -Path "${Config}\user.ini" -Value @"
[General]
FirstRun=true
ConfirmOnExit=false

[Basic]
Profile=Untitled
ProfileDir=Untitled
ConfigOnNewProfile=true
"@
    Set-Content -Path "${Seed}\basic.ini" -Value @"
[General]
Name=Untitled

[Output]
Mode=Simple

[SimpleOutput]
VBitrate=8000
ABitrate=320

[Stream1]
EnableMultitrackVideo=true

[AdvOut]
Encoder=obs_x264
TrackIndex=1
Track1Bitrate=320
RescaleFilter=1
RescaleRes=2560x1440

[Video]
BaseCX=2560
BaseCY=1440
OutputCX=2560
OutputCY=1440
FPSType=0
FPSCommon=30
"@
    Set-Content -Path "${Seed}\service.json" -Value '{"type":"rtmp_custom","settings":{"server":"rtmp://example.invalid/live","key":"selftest-dummy-key"}}'
    Set-Content -Path "${Seed}\streamEncoder.json" -Value '{"rate_control":"VBR","bitrate":8000,"keyint_sec":0,"bf":2}'

    $env:STORMCLIP_SELFTEST = $Frames
    # OBS finds its own files from the folder it is started in.
    # Leave the main window visible on CI so CloseMainWindow() can deliver WM_CLOSE cleanly.
    $Process = Start-Process -FilePath "${Obs}\bin\64bit\obs64.exe" -WorkingDirectory "${Obs}\bin\64bit" -PassThru `
        -ArgumentList '--multi', '--disable-updater', '--disable-missing-files-check'

    $Log = $null
    foreach ( $Second in 1..120 ) {
        $Log = Get-ChildItem -Path "${Config}\logs" -Filter '*.txt' -ErrorAction SilentlyContinue | Select-Object -First 1
        if ( $Log -and ( Select-String -Path $Log.FullName -Pattern 'selftest done' -Quiet ) ) { break }
        if ( $Process.HasExited ) { break }
        Start-Sleep -Seconds 1
    }
    $GracefulExit = $false
    if ( ! $Process.HasExited ) {
        $Process.Refresh()
        if ( $Process.CloseMainWindow() ) {
            $GracefulExit = $Process.WaitForExit(15000) -and ($Process.ExitCode -eq 0)
        }
        if ( ! $Process.HasExited ) { Stop-Process -Id $Process.Id -Force }
    } else {
        $GracefulExit = ($Process.ExitCode -eq 0)
    }
    $LogFile = if ( $Log ) { $Log.FullName } else { "${Work}\no-log" }

    if ( $Log ) {
        Select-String -Path $LogFile -Pattern '\[stormclip\]' | Where-Object { $_.Line -notmatch 'selftest frame' } | ForEach-Object { $_.Line -replace '^[0-9:.]+ ', '' }
    }

    $Made = "${Config}\basic\profiles\StormClip"
    $FrameFiles = @(Get-ChildItem -Path $Frames -Filter 'frame-*.png' -ErrorAction SilentlyContinue)
    Check "every frame of the change was drawn" ($FrameFiles.Count -ge 40)
    $NoteSeq = @(if ( $Log ) {
        Select-String -Path $LogFile -Pattern 'selftest frame \d+: .*note=(\d+)px' | ForEach-Object { [int]$_.Matches[0].Groups[1].Value }
    })
    $NoteHeights = @($NoteSeq | Select-Object -Unique)
    $SmoothAnimation = $false
    if ( $NoteSeq.Count -ge 2 ) {
        $StartHeight = $NoteSeq[0]
        $EndHeight = $NoteSeq[-1]
        $Span = [Math]::Abs($EndHeight - $StartHeight)
        $MaxStep = 0
        for ( $i = 1; $i -lt $NoteSeq.Count; $i++ ) {
            $Step = [Math]::Abs($NoteSeq[$i] - $NoteSeq[$i - 1])
            if ( $Step -gt $MaxStep ) { $MaxStep = $Step }
        }
        $Low = [Math]::Min($StartHeight, $EndHeight)
        $High = [Math]::Max($StartHeight, $EndHeight)
        $IntermediateCount = @($NoteHeights | Where-Object { $_ -gt $Low -and $_ -lt $High }).Count
        $SmoothAnimation = ($Span -gt 0) -and ($IntermediateCount -ge 2) -and ($MaxStep -lt $Span)
    }
    $FirstFrame = Join-Path $Frames 'frame-00.png'
    $LastFrame = Join-Path $Frames 'frame-39.png'
    $FramesDiffer = (Test-Path $FirstFrame) -and (Test-Path $LastFrame) -and ((Get-FileHash $FirstFrame).Hash -ne (Get-FileHash $LastFrame).Hash)
    Check "the dock animated smoothly across frames ($($NoteHeights.Count) distinct note heights)" ($SmoothAnimation -and $FramesDiffer)
    Check-File "the plugin loaded" $LogFile '\[stormclip\] loaded'
    Check "OBS exited cleanly" $GracefulExit
    Check-File "the plugin unloaded cleanly on exit" $LogFile '\[stormclip\] unloaded'
    Check-File "the dock was shown on this first run" $LogFile 'first run: the dock is shown'
    Check-File "and that was noted, so it is not forced open again" "${Config}\plugin_config\${Name}\dock-shown" '1'
    Check-File "the StormClip profile is in use and holds the preset" $LogFile 'selftest after: profile=StormClip matches=1'
    Check-File "it streams in Advanced mode with overrides disabled" "${Made}\basic.ini" '(?m)^Mode=Advanced\r?$', '(?m)^EnableMultitrackVideo=false\r?$', '(?m)^RescaleFilter=0\r?$'
    Check-File "its encoder file holds CBR, 6000 kbps, 2s keyint, High profile and B-frames off" "${Made}\streamEncoder.json" '"rate_control": *"CBR"', '"bitrate": *6000', '"keyint_sec": *2', '"profile": *"high"', '("bf": *0|"bframes": *(0|false))'
    Check-File "a 1440p output became 1080p" "${Made}\basic.ini" '(?m)^OutputCX=1920\r?$', '(?m)^OutputCY=1080\r?$'
    Check-File "the audio track is 160 kbps" "${Made}\basic.ini" '(?m)^Track1Bitrate=160\r?$'
    Check-File "the stream service carried over to StormClip" "${Made}\service.json" 'rtmp://example\.invalid/live', 'selftest-dummy-key'
    Check-File "OBS itself holds the new encoder settings, not only the files" $LogFile 'selftest live encoder: id=\S+ rate_control=CBR bitrate=6000 keyint_sec=2 profile=high (bf=0|.*bframes=0)'
    Check-File "the profile it started from still has its own settings" "${Seed}\basic.ini" '(?m)^Mode=Simple\r?$', '(?m)^OutputCY=1440\r?$'
    Check-File "the profile it started from still has its own encoder file" "${Seed}\streamEncoder.json" '8000'
    Check-File "the profile it started from still has its own stream service" "${Seed}\service.json" 'selftest-dummy-key'

    # What OBS wrote, for whoever reads a failed run.
    Write-Host "::group::OBS Studio ${ObsVersion} log"
    if ( $Log ) { Get-Content -Path $LogFile } else { Write-Host "OBS Studio wrote no log." }
    Write-Host "::endgroup::"
    Rename-Item -Path $Config -NewName "obs-studio-after-${ObsVersion}"
}

if ( $script:Failed ) { exit 1 }

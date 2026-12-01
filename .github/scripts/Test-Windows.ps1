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

    # Fresh settings for each OBS: one profile that is nothing like the preset (software encoder,
    # 8000 kbps, a 1440p output), the same one the Mac test starts from.
    $Config = "${env:APPDATA}\obs-studio"
    if ( Test-Path -Path $Config ) { Rename-Item -Path $Config -NewName "obs-studio-before-${ObsVersion}" }
    $Seed = "${Config}\basic\profiles\Untitled"
    $Frames = Join-Path $Work "frames-${ObsVersion}"
    New-Item -ItemType Directory -Force -Path $Seed, $Frames | Out-Null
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
Mode=Advanced

[AdvOut]
Encoder=obs_x264
TrackIndex=1
Track1Bitrate=320

[Video]
BaseCX=2560
BaseCY=1440
OutputCX=2560
OutputCY=1440
FPSType=0
FPSCommon=30
"@
    Set-Content -Path "${Seed}\streamEncoder.json" -Value '{"rate_control":"VBR","bitrate":8000,"keyint_sec":0,"bf":2}'

    $env:STORMCLIP_SELFTEST = $Frames
    # OBS finds its own files from the folder it is started in.
    $Process = Start-Process -FilePath "${Obs}\bin\64bit\obs64.exe" -WorkingDirectory "${Obs}\bin\64bit" -PassThru `
        -ArgumentList '--multi', '--minimize-to-tray', '--disable-updater', '--disable-missing-files-check'

    $Log = $null
    foreach ( $Second in 1..120 ) {
        $Log = Get-ChildItem -Path "${Config}\logs" -Filter '*.txt' -ErrorAction SilentlyContinue | Select-Object -First 1
        if ( $Log -and ( Select-String -Path $Log.FullName -Pattern 'selftest done' -Quiet ) ) { break }
        if ( $Process.HasExited ) { break }
        Start-Sleep -Seconds 1
    }
    if ( ! $Process.HasExited ) { Stop-Process -Id $Process.Id -Force }
    $LogFile = if ( $Log ) { $Log.FullName } else { "${Work}\no-log" }

    if ( $Log ) {
        Select-String -Path $LogFile -Pattern '\[stormclip\]' | Where-Object { $_.Line -notmatch 'selftest frame' } | ForEach-Object { $_.Line -replace '^[0-9:.]+ ', '' }
    }

    $Made = "${Config}\basic\profiles\StormClip"
    Check "every frame of the change was drawn" (@(Get-ChildItem -Path $Frames -Filter 'frame-*.png' -ErrorAction SilentlyContinue).Count -ge 40)
    Check-File "the plugin loaded" $LogFile '\[stormclip\] loaded'
    Check-File "the dock was shown on this first run" $LogFile 'first run: the dock is shown'
    Check-File "the StormClip profile is in use and holds the preset" $LogFile 'selftest after: profile=StormClip matches=1'
    Check-File "it streams in Advanced mode" "${Made}\basic.ini" '(?m)^Mode=Advanced\r?$'
    Check-File "its encoder file holds the preset" "${Made}\streamEncoder.json" '"bitrate": *6000', '"keyint_sec": *2'
    Check-File "a 1440p output became 1080p" "${Made}\basic.ini" '(?m)^OutputCX=1920\r?$', '(?m)^OutputCY=1080\r?$'
    Check-File "the audio track is 160 kbps" "${Made}\basic.ini" '(?m)^Track1Bitrate=160\r?$'
    Check-File "OBS itself holds the new encoder settings, not only the files" $LogFile 'selftest live encoder: id=\S+ bitrate=6000 keyint_sec=2'
    Check-File "the profile it started from still has its own settings" "${Seed}\basic.ini" '(?m)^Encoder=obs_x264\r?$', '(?m)^OutputCY=1440\r?$'
    Check-File "the profile it started from still has its own encoder file" "${Seed}\streamEncoder.json" '8000'

    # What OBS wrote, for whoever reads a failed run.
    Write-Host "::group::OBS Studio ${ObsVersion} log"
    if ( $Log ) { Get-Content -Path $LogFile } else { Write-Host "OBS Studio wrote no log." }
    Write-Host "::endgroup::"
    Rename-Item -Path $Config -NewName "obs-studio-after-${ObsVersion}"
}

if ( $script:Failed ) { exit 1 }

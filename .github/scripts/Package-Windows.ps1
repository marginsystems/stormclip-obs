[CmdletBinding()]
param(
    [ValidateSet('x64')]
    [string] $Target = 'x64',
    [ValidateSet('Debug', 'RelWithDebInfo', 'Release', 'MinSizeRel')]
    [string] $Configuration = 'RelWithDebInfo'
)

$ErrorActionPreference = 'Stop'

if ( $DebugPreference -eq 'Continue' ) {
    $VerbosePreference = 'Continue'
    $InformationPreference = 'Continue'
}

if ( $env:CI -eq $null ) {
    throw "Package-Windows.ps1 requires CI environment"
}

if ( ! ( [System.Environment]::Is64BitOperatingSystem ) ) {
    throw "Packaging script requires a 64-bit system to build and run."
}

if ( $PSVersionTable.PSVersion -lt '7.2.0' ) {
    Write-Warning 'The packaging script requires PowerShell Core 7. Install or upgrade your PowerShell version: https://aka.ms/pscore6'
    exit 2
}

function Package {
    trap {
        Write-Error $_
        exit 2
    }

    $ScriptHome = $PSScriptRoot
    $ProjectRoot = Resolve-Path -Path "$PSScriptRoot/../.."
    $BuildSpecFile = "${ProjectRoot}/buildspec.json"

    $UtilityFunctions = Get-ChildItem -Path $PSScriptRoot/utils.pwsh/*.ps1 -Recurse

    foreach( $Utility in $UtilityFunctions ) {
        Write-Debug "Loading $($Utility.FullName)"
        . $Utility.FullName
    }

    $BuildSpec = Get-Content -Path ${BuildSpecFile} -Raw | ConvertFrom-Json
    $ProductName = $BuildSpec.name
    $ProductVersion = $BuildSpec.version

    $OutputName = "${ProductName}-${ProductVersion}-windows-${Target}"

    $RemoveArgs = @{
        ErrorAction = 'SilentlyContinue'
        Path = @(
            "${ProjectRoot}/release/${ProductName}-*-windows-*.zip"
            "${ProjectRoot}/release/${ProductName}-*-windows-*.exe"
        )
    }

    Remove-Item @RemoveArgs

    Log-Group "Archiving ${ProductName}..."
    $ZipStage = Join-Path ([System.IO.Path]::GetTempPath()) ("${OutputName}-zip-" + [guid]::NewGuid().ToString('N'))
    try {
        $StagePlugin = Join-Path $ZipStage $ProductName
        Copy-Item -Path "${ProjectRoot}/release/${Configuration}/${ProductName}" -Destination $StagePlugin -Recurse -Force
        Get-ChildItem -Path $StagePlugin -Recurse -Filter '*.pdb' | Remove-Item -Force
        Copy-Item -Path "${ProjectRoot}/LICENSE" -Destination (Join-Path $StagePlugin 'LICENSE.txt') -Force
        $CompressArgs = @{
            Path = $StagePlugin
            CompressionLevel = 'Optimal'
            DestinationPath = "${ProjectRoot}/release/${OutputName}.zip"
            Verbose = ($Env:CI -ne $null)
        }
        Compress-Archive -Force @CompressArgs
    } finally {
        Remove-Item -Path $ZipStage -Recurse -Force -ErrorAction SilentlyContinue
    }

    Log-Group "Building the ${ProductName} setup program..."
    $Iscc = "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe"
    if ( ! ( Test-Path -Path $Iscc ) ) {
        # The runner image usually has Inno Setup; one that does not gets it here.
        Invoke-External choco install innosetup --no-progress --yes
    }
    $IsccArgs = @(
        "/DAppVersion=${ProductVersion}"
        "/DPackageDir=${ProjectRoot}\release\${Configuration}"
        "/DSourceRoot=${ProjectRoot}"
        "/O${ProjectRoot}\release"
        "/F${OutputName}-Installer"
        "${ProjectRoot}\cmake\windows\resources\installer.iss"
    )
    Invoke-External $Iscc @IsccArgs
    Log-Group
}

Package

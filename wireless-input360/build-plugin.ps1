param(
    [Parameter(Mandatory)] [string] $XdkRoot
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath $XdkRoot).Path
$xdk = Join-Path $root 'XDK'
$targets = Join-Path $root 'MSBuild\Microsoft.Cpp\v4.0'
$output = Join-Path (Split-Path -Parent $PSScriptRoot) 'build\WirelessInput360'
$msbuild = Join-Path $env:WINDIR 'Microsoft.NET\Framework\v4.0.30319\MSBuild.exe'
$project = Join-Path $PSScriptRoot 'plugin\WirelessInput360.vcxproj'
$localTargets = Join-Path $PSScriptRoot 'xdk-local-build.targets'

foreach ($path in @($xdk, $targets, $msbuild)) {
    if (-not (Test-Path -LiteralPath $path)) { throw "Required build path is missing: $path" }
}

$env:XEDK = $xdk
$env:PATH = "$(Join-Path $xdk 'bin\win32');$env:PATH"
Push-Location (Split-Path -Parent $project)
try {
    & $msbuild $project /t:Build /m:1 /nologo `
        '/p:Configuration=Release Retail' '/p:Platform=Xbox 360' '/p:PlatformToolset=2010-01' `
        "/p:VCTargetsPath=$targets\\" "/p:XDKInstallDir=$xdk\\" "/p:Xbox360InstallDir=$xdk\\" `
        "/p:OutDir=$output\\" "/p:IntDir=$output\obj\\" "/p:ProgramDatabaseFile=$output\WirelessInput360.pdb" `
        "/p:ForceImportAfterCppTargets=$localTargets" /v:minimal
    if ($LASTEXITCODE -ne 0) { throw "MSBuild failed with exit code $LASTEXITCODE" }
} finally {
    Pop-Location
}

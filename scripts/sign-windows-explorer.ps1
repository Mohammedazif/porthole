# Run with the Windows SDK tools on PATH after packaging a build configured
# with PORTHOLE_EXPLORER_PUBLISHER set to the signing certificate's subject.
param(
    [Parameter(Mandatory = $true)][string] $Manifest,
    [Parameter(Mandatory = $true)][string] $Payload,
    [Parameter(Mandatory = $true)][ValidatePattern('^[0-9a-fA-F]{40}$')][string] $CertificateThumbprint
)

$ErrorActionPreference = 'Stop'
$manifestPath = (Resolve-Path -LiteralPath $Manifest).Path
$payloadPath = (Resolve-Path -LiteralPath $Payload).Path
$certificate = Get-Item "Cert:\CurrentUser\My\$CertificateThumbprint"
[xml] $identity = Get-Content -LiteralPath $manifestPath -Raw -Encoding UTF8
if ($identity.Package.Identity.Publisher -cne $certificate.Subject -or !$certificate.HasPrivateKey) {
    throw 'Use the signing certificate whose subject matches the generated package manifest.'
}
foreach ($binary in 'porthole.exe', 'porthole-explorer.dll') {
    if (!(Test-Path -LiteralPath (Join-Path $payloadPath $binary) -PathType Leaf)) {
        throw "Missing Windows payload file $binary."
    }
}
$package = Join-Path $payloadPath 'Porthole.Explorer.msix'
if (Test-Path -LiteralPath $package) {
    throw 'Use a payload that does not already contain an Explorer package.'
}

$staging = Join-Path ([IO.Path]::GetTempPath()) ('porthole-explorer-' + [guid]::NewGuid())
New-Item -ItemType Directory -Path $staging | Out-Null
try {
    $manifestDir = (New-Item -ItemType Directory -Path (Join-Path $staging 'manifest')).FullName
    Copy-Item -LiteralPath $manifestPath -Destination (Join-Path $manifestDir 'AppxManifest.xml')
    $stagedPackage = Join-Path $staging 'Porthole.Explorer.msix'
    & makeappx.exe pack /nv /d $manifestDir /p $stagedPackage
    if ($LASTEXITCODE -ne 0) { throw 'MakeAppx could not create the Explorer package.' }
    & signtool.exe sign /fd SHA256 /sha1 $CertificateThumbprint $stagedPackage
    if ($LASTEXITCODE -ne 0) { throw 'SignTool could not sign the Explorer package.' }

    Add-Type -AssemblyName System.Drawing
    $art = Join-Path (Split-Path $PSScriptRoot) 'branding\porthole\app-icons\desktop\porthole-app-256.png'
    $image = [Drawing.Image]::FromFile($art)
    try {
        $assets = (New-Item -ItemType Directory -Force -Path (Join-Path $payloadPath 'explorer-assets')).FullName
        foreach ($asset in @(
            @{ Name = 'StoreLogo.png'; Size = 50 }
            @{ Name = 'Square44x44Logo.png'; Size = 44 }
            @{ Name = 'Square150x150Logo.png'; Size = 150 }
        )) {
            $icon = [Drawing.Bitmap]::new($image, $asset.Size, $asset.Size)
            try { $icon.Save((Join-Path $assets $asset.Name), [Drawing.Imaging.ImageFormat]::Png) }
            finally { $icon.Dispose() }
        }
    } finally { $image.Dispose() }
    Move-Item -LiteralPath $stagedPackage -Destination $package
} finally {
    Remove-Item -LiteralPath $staging -Recurse -Force
}

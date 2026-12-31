[CmdletBinding()]
param([switch]$SkipBuild)
$ErrorActionPreference='Stop'
if(!$SkipBuild){ & "$PSScriptRoot\build.ps1" -Test }
Add-Type -AssemblyName System.IO.Compression.FileSystem
Add-Type -AssemblyName System.IO.Compression
$dist=Join-Path $PSScriptRoot 'dist'
$bin=Join-Path $PSScriptRoot 'build\native'
$vendor=Join-Path $PSScriptRoot '.cache\vendor'
[void][IO.Directory]::CreateDirectory($dist)

function Write-SeedZip([string]$Name, [hashtable]$Files) {
    $target=Join-Path $dist $Name
    $stream=[IO.File]::Open($target,[IO.FileMode]::Create)
    try {
        $zip=[IO.Compression.ZipArchive]::new($stream,[IO.Compression.ZipArchiveMode]::Create)
        try {
            foreach ($entry in ($Files.Keys | Sort-Object)){
                [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip,$Files[$entry],$entry,[IO.Compression.CompressionLevel]::Optimal)
            }
        } finally { $zip.Dispose() }
    } finally { $stream.Dispose() }
}
$package=@{
    'LICENSE'="$PSScriptRoot\LICENSE"
    'RELEASE.md'="$PSScriptRoot\RELEASE.md"
    'LICENSES/Han-OFL.txt'="$PSScriptRoot\native\fonts\OFL.txt"
    'LICENSES/tcc-COPYING.txt'="$PSScriptRoot\native\docs\tcc-COPYING.txt"
    'LICENSES/miniz.txt'="$vendor\miniz-3.0.2\LICENSE"
    'SOURCES/tcc-0.9.27.tar.bz2'="$vendor\tcc-0.9.27.tar.bz2"
    'LICENSES/mbedtls.txt'="$vendor\mbedtls-mbedtls-3.6.8\LICENSE"
    'LICENSES/yyjson.txt'="$vendor\yyjson-0.13.0\LICENSE"
    'LICENSES/NOTICE.txt'="$PSScriptRoot\native\docs\NOTICE.txt"
}
# Plain text for the classic Simplified Chinese Notepad.
$guide=[IO.File]::ReadAllText("$PSScriptRoot\native\docs\start.txt") -replace "\r?\n", "\r\n"
$gbk=[Text.Encoding]::GetEncoding(936)
if($gbk.GetString($gbk.GetBytes($guide)) -cne $guide){throw 'Cannot encode START.txt as GBK.'}
[IO.File]::WriteAllText("$bin\START.txt",$guide,$gbk)
$package['START.txt']="$bin\START.txt"
foreach ($v in 'XP','98'){
    $name="AlwaysOnAI-$v.exe"
    Copy-Item -LiteralPath "$bin\$name" -Destination "$dist\$name" -Force
    $package[$name]="$dist\$name"
}
Write-SeedZip 'AlwaysOnAI-native.zip' $package

# Native project, regression tests and pinned inputs for an offline build.
$source=@{}
foreach($name in 'LICENSE','README.md','README.en.md','RELEASE.md','docs/xp-chat.png','docs/xp-settings.png','docs/xp-sheet.png','build.ps1','release.ps1','rebuild.cmd','.gitignore','.gitattributes'){
    $source[$name]=Join-Path $PSScriptRoot $name
}
foreach($file in (Get-ChildItem -LiteralPath "$PSScriptRoot\native" -File -Recurse)){
    if ($file.Extension -in '.c','.h','.rc','.def','.ps1','.md','.txt','.py','.deflate'){
        $source[$file.FullName.Substring($PSScriptRoot.Length+1).Replace('\','/')]=$file.FullName
    }
}
foreach($name in 'native-loop.ps1','native-ui.ps1','native-cert.ps1','native-delegate.ps1','native-context.ps1'){
    $source["tests/$name"]="$PSScriptRoot\tests\$name"
}
foreach($name in 'mbed-source.tar.gz','yyjson.zip','roots.pem','miniz.zip','tcc-0.9.27-win32-bin.zip','tcc-0.9.27.tar.bz2'){
    $source[".cache/vendor/$name"]="$vendor\$name"
}
Write-SeedZip 'AlwaysOnAI-C-source.zip' $source
$hashes=foreach($name in 'AlwaysOnAI-XP.exe','AlwaysOnAI-98.exe','AlwaysOnAI-native.zip','AlwaysOnAI-C-source.zip'){
    $file=Get-Item -LiteralPath "$dist\$name"
    Write-Host "$name  $($file.Length) bytes"
    ((Get-FileHash -Algorithm SHA256 -LiteralPath $file.FullName).Hash.ToLowerInvariant() + '  ' + $name)
}
$hashes | Set-Content -Encoding ASCII -LiteralPath "$dist\SHA256SUMS.txt"

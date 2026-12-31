param(
    [Parameter(Mandatory=$true)][string]$Vendor,
    [Parameter(Mandatory=$true)][string]$OutDir
)
$ErrorActionPreference='Stop'
Add-Type -AssemblyName System.IO.Compression
$path=(Get-Item -LiteralPath (Join-Path $Vendor 'tcc-0.9.27-win32-bin.zip')).FullName
$dest=$ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutDir)
[void][IO.Directory]::CreateDirectory($dest)

# Keep the archive open from verification through packing. No archive path is
# ever used as a local filename on the build host.
$zip=$null
$source=[IO.File]::OpenRead($path)
try {
    if ((Get-FileHash -InputStream $source -Algorithm SHA256).Hash -ne '02E2BFE8C272A549B15E4BFA4507BD7E05304692AF1761DB6C1E8E88AF675651') {
        throw 'Unexpected TinyCC win32 archive.'
    }
    $source.Position=0
    $zip=[IO.Compression.ZipArchive]::new($source,[IO.Compression.ZipArchiveMode]::Read)
    $dirs=@{}
    $files=[ordered]@{}
    $total=0
    foreach ($entry in $zip.Entries) {
        $p=$entry.FullName
        # The full release uses plain ASCII components and one extension per
        # file. Reject absolute paths, dots in directories and device names.
        if ($p -cnotmatch '\Atcc/(?:[a-zA-Z0-9_-]+/)*(?:[a-zA-Z0-9_-]+\.[a-zA-Z0-9]+)?\z' -or
            $p -match '/(?:con|aux|nul|prn|com[0-9]|lpt[0-9])[./]') {
            throw "Unexpected TinyCC path: $p"
        }
        if ($p.EndsWith('/')) {continue}
        $name=$p.Substring(4).Replace('/','\')
        if (!$entry.Length -or $files.Contains($name)) {throw "Empty or duplicate TinyCC file: $p"}
        $files.Add($name,$entry)
        $total+=$entry.Length
        for ($dir=[IO.Path]::GetDirectoryName($name); $dir; $dir=[IO.Path]::GetDirectoryName($dir)) {
            $dirs[$dir]=$true
        }
    }
    if ($files.Count -ne 99) {throw 'Incomplete TinyCC package.'}

    # One raw DEFLATE stream in the same order as the size table. Emit
    # directory entries first, with parents preceding their children.
    $header=@(
        "#define PACKED_RAW_SIZE $($total)u"
        'static const struct { const TCHAR *name; DWORD size; } cc_files[] = {'
        foreach ($dir in ($dirs.Keys | Sort-Object { $_.Split('\').Length }, { $_ })) {
            '    {_T("'+$dir.Replace('\','\\')+'"),0},'
        }
        foreach ($name in $files.Keys) {
            '    {_T("'+$name.Replace('\','\\')+'"),'+$files[$name].Length+'},'
        }
        '};'
    )
    $buffer=[IO.MemoryStream]::new()
    $deflate=[IO.Compression.DeflateStream]::new($buffer,[IO.Compression.CompressionLevel]::Optimal)
    try {
        foreach ($entry in $files.Values) {
            $part=$entry.Open()
            try {$part.CopyTo($deflate)} finally {$part.Dispose()}
        }
    } finally {$deflate.Dispose()}
    [IO.File]::WriteAllBytes((Join-Path $dest 'compiler.bin'),$buffer.ToArray())
    [IO.File]::WriteAllLines((Join-Path $dest 'compiler_pack.h'),[string[]]$header,[Text.Encoding]::ASCII)
} finally {
    if ($zip) {$zip.Dispose()}
    $source.Dispose()
}

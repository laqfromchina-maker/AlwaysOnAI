[CmdletBinding()]
param([switch]$Test,[switch]$Rebuild,[switch]$DepsOnly,[switch]$Live)
$ErrorActionPreference='Stop'
$root=Split-Path -Parent $PSScriptRoot
$vendor=Join-Path $root '.cache\vendor'
$out=Join-Path $root 'build\native'
$objs=Join-Path $out 'obj'
foreach ($dir in @($vendor,$out,$objs)){[void][IO.Directory]::CreateDirectory($dir)}
function Get-SeedDependency($Name,$Url,$Digest,$Folder) {
    $file=Join-Path $vendor $Name
    if (!(Test-Path -LiteralPath $file)) {
        & curl.exe -q -fSL --proto '=https' --proto-redir '=https' --retry 2 --max-time 180 -o "$file.part" $Url
        if ($LASTEXITCODE -or (Get-FileHash -LiteralPath "$file.part").Hash -ne $Digest) {throw "Download failed: $Name"}
        Move-Item -LiteralPath "$file.part" -Destination $file
    }
    if ((Get-FileHash -LiteralPath $file).Hash -ne $Digest){throw "Hash mismatch: $Name"}
    if ($Folder -and ($Rebuild -or !(Test-Path -LiteralPath "$vendor\$Folder"))) {
        & tar.exe -xf $file -C $vendor
        if ($LASTEXITCODE){throw "Extraction failed: $file"}
    }
}
$mb='mbedtls-mbedtls-3.6.8'
$yy='yyjson-0.13.0'
$mz='miniz-3.0.2'
Get-SeedDependency tcc-0.9.27-win32-bin.zip 'https://download.savannah.gnu.org/releases/tinycc/tcc-0.9.27-win32-bin.zip' '02E2BFE8C272A549B15E4BFA4507BD7E05304692AF1761DB6C1E8E88AF675651' $null
Get-SeedDependency tcc-0.9.27.tar.bz2 'https://download.savannah.gnu.org/releases/tinycc/tcc-0.9.27.tar.bz2' 'DE23AF78FCA90CE32DFF2DD45B3432B2334740BB9BB7B05BF60FDBFC396CEB9C' $null
Get-SeedDependency miniz.zip 'https://codeload.github.com/richgel999/miniz/zip/refs/tags/3.0.2' '1B4FAC7144A64D8D26C4642C25BD5B237599071EAF7C12FC6EAFF294AF31E931' $mz
& "$PSScriptRoot\pack-tcc.ps1" -Vendor $vendor -OutDir $objs
Set-Content -LiteralPath "$objs\miniz_export.h" -Encoding ASCII -Value '#define MINIZ_EXPORT'
Get-SeedDependency mbed-source.tar.gz 'https://codeload.github.com/Mbed-TLS/mbedtls/tar.gz/refs/tags/mbedtls-3.6.8' '245C192DB137C25224B02F72C06F77144D1F2F29823648A022E20FC159B45260' $mb
Get-SeedDependency yyjson.zip 'https://codeload.github.com/ibireme/yyjson/zip/refs/tags/0.13.0' 'FE8E0136947CF0066794A602FFC25CB50FCE0EC756B1458A8225AB12AE557F6B' $yy
Get-SeedDependency roots.pem 'https://curl.se/ca/cacert-2026-12-03.pem' 'E356A5219F234DA64B8589947E3A6F1ED9FC0906358C8D354D804BF3C0FF2F12' $null

$locator = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $locator -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs) { throw 'Install Visual Studio x86 C tools and Windows SDK on the build host.' }
$tools=(Get-ChildItem -LiteralPath "$vs\VC\Tools\MSVC" -Directory | Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1).FullName
$bin="$tools\bin\Hostx64\x86"
$sdk=(Get-ItemProperty -LiteralPath 'HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots').KitsRoot10
$version=(Get-ChildItem -LiteralPath "$sdk\Include" -Directory | Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1).Name
$inc="$sdk\Include\$version"
$rc="$sdk\bin\$version\x86\rc.exe"
$cc=@('/nologo','/TC','/c','/utf-8','/O1','/GS','/Gy','/Gw','/Zl','/arch:IA32','/D_CRT_SECURE_NO_WARNINGS','/D_NO_CRT_STDIO_INLINE','/D_WIN32_WINNT=0x0500','/DWINVER=0x0500',
      '/Oi','/FIoptions.h','/DYYJSON_DISABLE_FILE=1','/DYYJSON_DISABLE_NON_STANDARD=1','/DYYJSON_DISABLE_UTILS=1','/DYYJSON_DISABLE_INCR_READER=1',
      "/I$PSScriptRoot","/I$vendor\$mb\include","/I$vendor\$yy\src","/I$tools\include","/I$inc\shared","/I$inc\um","/I$inc\ucrt")
$cc+=@('/DSEED_C',"/I$objs","/I$vendor\$mz",'/DMINIZ_NO_STDIO','/DMINIZ_NO_TIME','/DMINIZ_NO_ZLIB_APIS')
$ld=@('/nologo','/NODEFAULTLIB','/INCREMENTAL:NO','/OPT:REF','/OPT:ICF','/MANIFEST:NO','/MACHINE:X86','/ENTRY:seed_entry','/DYNAMICBASE','/NXCOMPAT',
      "/LIBPATH:$tools\lib\x86","/LIBPATH:$sdk\Lib\$version\um\x86","$objs\legacy.lib",'libcmt.lib','user32.lib','kernel32.lib','advapi32.lib','wsock32.lib','shell32.lib','ole32.lib')
$ld+=@('comdlg32.lib','gdi32.lib')
Push-Location -LiteralPath $objs
try {
    & "$bin\lib.exe" /nologo /machine:X86 "/def:$PSScriptRoot\legacy.def" /out:legacy.lib
    if($LASTEXITCODE){throw 'Cannot generate system C import library.'}
    & $rc /nologo /c65001 /i $vendor /i $objs /i $PSScriptRoot /fo cert.res "$PSScriptRoot\cert.rc"
    if($LASTEXITCODE){throw 'Certificate resource failed.'}
    # The precompiled x86 CRT startup can use SSE2 even in /arch:IA32 applications.
    # Compile the installed toolset's own stack-cookie initializer for our CPU target.
    $gs="$tools\crt\src\vcruntime\gs_support.c"
    if(!(Test-Path -LiteralPath $gs)){throw 'Install the C runtime sources with the MSVC toolset.'}
    & "$bin\cl.exe" @cc /W2 $gs
    if($LASTEXITCODE){throw 'Building /GS initialization for IA32 failed.'}
    $fingerprint=$tools + $version + (Get-FileHash -LiteralPath "$PSScriptRoot\tls_config.h").Hash + (Get-FileHash -LiteralPath "$PSScriptRoot\options.h").Hash + (Get-FileHash -LiteralPath "$PSScriptRoot\build.ps1").Hash
    if ($Rebuild -or !(Test-Path .\deps.lib) -or !(Test-Path .\deps.id) -or (Get-Content .\deps.id) -ne $fingerprint) {
        $names='aes asn1parse asn1write base64 bignum_core bignum_mod_raw bignum_mod bignum block_cipher chacha20 chachapoly cipher_wrap cipher constant_time ctr_drbg ecdh ecdsa ecp_curves_new ecp_curves ecp gcm md oid pem pk_ecc pk_wrap pk pkparse platform_util platform poly1305 rsa_alt_helpers rsa sha256 sha512 ssl_ciphersuites ssl_client ssl_msg ssl_tls ssl_tls12_client x509_crt x509'
        $files=@("$vendor\$yy\src\yyjson.c")+@($names.Split(' ') | ForEach-Object {"$vendor\$mb\library\$_.c"})
        $files+=@("$vendor\$mz\miniz.c","$vendor\$mz\miniz_tinfl.c","$vendor\$mz\miniz_tdef.c","$vendor\$mz\miniz_zip.c","$vendor\$mb\library\pkcs5.c")
        & "$bin\cl.exe" @cc /DNDEBUG /MP4 /W2 @files
        if($LASTEXITCODE){throw 'TLS or JSON build failed.'}
        $libfiles=$files | ForEach-Object { [IO.Path]::GetFileNameWithoutExtension($_)+'.obj' }
        & "$bin\lib.exe" /nologo /out:deps.lib @libfiles
        if($LASTEXITCODE){throw 'Static library build failed.'}
        Set-Content -LiteralPath deps.id -Value $fingerprint -Encoding ASCII
    }
    if($DepsOnly){return}
    & $rc /nologo /c65001 /i $PSScriptRoot /fo app.res "$PSScriptRoot\app.rc"
    if($LASTEXITCODE){throw 'Dialog resources failed.'}
    foreach($variant in @('XP','98')) {
        $flags=@('/W3','/WX')
        if($variant -eq 'XP'){ $flags+=@('/DUNICODE','/D_UNICODE') }
        $files=@(Get-ChildItem -LiteralPath $PSScriptRoot -Filter '*.c' -File | ForEach-Object {$_.FullName})
        & "$bin\cl.exe" @cc @flags @files
        if ($LASTEXITCODE){throw "Failed to compile $variant"}
        $mod=@('gs_support.obj')+@($files | ForEach-Object {[IO.Path]::GetFileNameWithoutExtension($_)+'.obj'})
        $exe="$out\AlwaysOnAI-$variant.exe"
        & "$bin\link.exe" @ld /SUBSYSTEM:WINDOWS,5.01 "/OUT:$exe" @mod deps.lib cert.res app.res
        if($LASTEXITCODE){throw "Failed to link $variant"}
        $image=[IO.File]::ReadAllBytes($exe)
        $header=[BitConverter]::ToInt32($image,60)+24
        if([BitConverter]::ToUInt16($image,$header) -ne 0x10b -or [BitConverter]::ToUInt16($image,$header-20) -ne 0x14c -or
           [BitConverter]::ToUInt32($image,$header+208) -ne 0){throw 'Expected native x86 PE32 without managed runtime'}
        # MSVC cannot target a subsystem below 5.01. Correct the two fields on this unsigned image.
        foreach($offset in 40,48){
            if([BitConverter]::ToUInt32($image,$header+$offset) -ne 0x10005){throw 'Unexpected version'}
            [BitConverter]::GetBytes([int]$(if($variant -eq 'XP'){5}else{4})).CopyTo($image,$header+$offset)
        }
        [IO.File]::WriteAllBytes($exe,$image)
        $imports=& "$bin\dumpbin.exe" /nologo /imports $exe
        if($LASTEXITCODE){throw 'Cannot inspect dependencies.'}
        $imports | Set-Content -LiteralPath "$out\imports-$variant.txt" -Encoding ASCII
        $allowed=Get-Content -LiteralPath "$PSScriptRoot\docs\imports-$variant.txt"
        $dll=''
        $names=foreach($line in $imports){
            if($line -match '^\s+(\S+\.dll)\s*$'){ $dll=$Matches[1].ToLowerInvariant() }
            if($line -match '^\s+[A-F0-9]+ (\w+)$'){"$dll!$($Matches[1])"}
            if($line -match '^\s+Ordinal\s+(\d+)$'){"$dll!#$($Matches[1])"}
        }
        if(!$names -or !$dll){throw 'Cannot parse import table.'}
        foreach ($symbol in $names) {
            if ($allowed -cnotcontains $symbol) {throw "New import needs an old-Windows review: $symbol"}
        }
        & "$PSScriptRoot\check-cpu.ps1" "$bin\dumpbin.exe" $exe
        Write-Host "$variant image size $($image.Length) bytes. Checked CPU instructions and system DLLs."
        if($Test -or $Live) {
            $testSources=@(Get-ChildItem -LiteralPath "$PSScriptRoot\tests" -Filter '*.c' -File | ForEach-Object {$_.FullName})
            & "$bin\cl.exe" @cc @flags /DSEED_TEST @testSources
            if ($LASTEXITCODE){throw 'Test compilation failed.'}
            $testMods=@($mod | Where-Object {$_ -notin @('entry.obj','window.obj')})+@($testSources | ForEach-Object {[IO.Path]::GetFileNameWithoutExtension($_)+'.obj'})
            $testExe="$out\Tests-$variant.exe"
            & "$bin\link.exe" @ld /SUBSYSTEM:CONSOLE,5.01 "/OUT:$testExe" @testMods deps.lib cert.res app.res
            if($LASTEXITCODE){throw 'Test link failed.'}
            if($Test) { & $testExe; if($LASTEXITCODE){throw "$variant tests failed."} }
        }
    }
    if($Live) { & "$out\Tests-XP.exe" --live; if($LASTEXITCODE){throw 'Live model test failed.'} }
} finally { Pop-Location }

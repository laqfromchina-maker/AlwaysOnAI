param($Dumpbin,$File)
$ErrorActionPreference='Stop'
$listing=& $Dumpbin /nologo /disasm:nobytes $File
if($LASTEXITCODE -or !$listing){throw 'Cannot inspect x86 code.'}
$suspect=$listing -match '\b(xmm|ymm|zmm|mm)[0-9]|\b(cmov\w+|fcmov\w+|popcnt|lzcnt|tzcnt|vzeroupper|fxsave|fxrstor|fcomip?|fucomip?)\b'
if (!$suspect){return}
# Linear disassembly also decodes inline switch tables as if they were code.
# Only ignore bytes of a relocated address inside a contiguous pointer table.
$image=[IO.File]::ReadAllBytes($File)
$base=[BitConverter]::ToUInt32($image,[BitConverter]::ToInt32($image,60)+52)
$codeSize=[BitConverter]::ToUInt32($image,[BitConverter]::ToInt32($image,60)+28)
$codeStart=$base+[BitConverter]::ToUInt32($image,[BitConverter]::ToInt32($image,60)+44)
$reloc=@{}
$data=& $Dumpbin /nologo /relocations $File
if($LASTEXITCODE){throw 'Cannot inspect x86 relocations.'}
foreach($line in $data) {
    if ($line -match '^\s*([0-9A-F]+) RVA,') {$page=[Convert]::ToInt32($Matches[1],16)}
    if ($line -match '^\s*([0-9A-F]+)\s+HIGHLOW\s+([0-9A-F]+)') {
        $target=[Convert]::ToUInt32($Matches[2],16)
        if($target -ge $codeStart -and $target -lt ($codeStart+$codeSize)){
            $reloc[[int]($base+$page+[Convert]::ToInt32($Matches[1],16))]=$true
        }
    }
}
foreach ($line in $suspect) {
    if ($line -notmatch '^\s*([0-9A-F]+):'){throw "Cannot locate $line"}
    $ip=[Convert]::ToInt32($Matches[1],16)
    $table=$false
    # IA32 permits unaligned tables, including entries at the very ends.
    for($addr=$ip;$addr -ge $ip-3;$addr--){
        if($reloc[$addr] -and (($reloc[($addr-4)] -and $reloc[($addr+4)]) -or
           ($reloc[($addr-4)] -and $reloc[($addr-8)]) -or ($reloc[($addr+4)] -and $reloc[($addr+8)]))){
            $table=$true
            break
        }
    }
    if(!$table){throw "Unexpected CPU instruction in $File at $line"}
}

param([int]$Seconds = 900, [switch]$NoDedi)
# Single launch of the engine chain: pure C# engine server (28960, protocol fully native)
# + dedi engine host supervisor (authoritative gameplay + engine-computed checksum)
# + frozen chain (--no-battle). The ol_bridge relay layer was removed on 2026-12-12.
# ASCII only: Windows PowerShell 5 reads .ps1 as ANSI when saved as UTF-8, so a
# non-ASCII path literal (the CJK root dir) would be corrupted. Derive paths from
# $PSScriptRoot instead.
$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $PSScriptRoot
$CS   = $PSScriptRoot
$ded  = Join-Path $root 'CODOL_DEDICATED_319_20261130'
$kit  = Join-Path $root '_KIT_SNAPFIX_20261211'
$L    = Join-Path $root 'run_codol_001\run_frozen_chain_once.py'
$runs = Join-Path $root 'run_codol_001\runs'
$game = Join-Path $root 'COD OL'

function Log($m){ Write-Output ("[{0}] {1}" -f (Get-Date -Format 'HH:mm:ss'), $m) }

Log "paths: root=$root"
Log "cleanup leftover servers"
Get-Process codol_dedi,codol_battle_server,CODOLCombatServer -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Seconds 1

Log "authorize single launch (clear token)"
& python -I -X utf8 $L --kit $kit --authorize-next-launch

# dedi 启动状态（排障用）：每次拉起清空，supervisor 每起一次写一行。
$dediStatus = Join-Path $CS 'build\dedi_status.txt'
Remove-Item $dediStatus -Force -ErrorAction SilentlyContinue

Log "start C# server (28960, protocol native, no bridge)"
$csOut = Join-Path $CS 'build\launch_cs.out'
$csErr = Join-Path $CS 'build\launch_cs.err'
$csArgs = @('--run','--max-seconds','1100')
$cs = Start-Process -FilePath (Join-Path $CS 'build\bin\CODOLCombatServer.exe') -WorkingDirectory $CS `
    -ArgumentList $csArgs `
    -RedirectStandardOutput $csOut -RedirectStandardError $csErr -PassThru
Start-Sleep -Seconds 3
Log ("C# pid=" + $cs.Id + " exited=" + $cs.HasExited)

$sup = $null
if (-not $NoDedi) {
Log "start dedi supervisor (follow newest active_room map)"
$sup = Start-Job -ScriptBlock {
    param($runs,$ded,$game,$cs)
    $env:OL_FIXA='1';$env:OL_NOMODAL='1';$env:OL_NO_TRACE='1';$env:OL_SKIP_UI='1'
    $env:OL_SVDRIVE='1';$env:OL_NO_CFRAME='1';$env:OL_SV_ZONE='1';$env:OL_SV_NOZONESET='1'
    $env:OL_SV_ZONEQUEUE='1';$env:OL_SV_POKE='1';$env:OL_SV_TICK='1';$env:OL_SV_STATE='3'
    $env:OL_SV_FAKECLI='1';$env:OL_FAKE_DRIVE='1';$env:OL_SV_MAIN='1';$env:OL_SV_CLIP='1'
    $env:OL_LIVE='1';$env:OL_PM_CMDFILE=''
    # ★ 2026-12-12 引擎侧自算 configStringChecksum（不猜值、不靠客户端跳过）：
    #   客户端进图会加载 common_gametype_mp（gametype 的 ncs_* configstring 组在其内），
    #   宿主必须加载同一批 zone，0x661A30 才会算出和客户端相同的值。算完写文件给 C# 下发。
    $env:OL_SV_ZONE_EXTRA='common_gametype_mp,localized_common_gametype_mp'
    $env:OL_SV_CKS='1'
    $env:OL_SV_CKS_OUT = Join-Path $cs 'config\cs_checksum.txt'
    # ★ 2026-12-12 输入诊断：zone 清单核对只记日志（不退出/不重启）；
    #   折叠值仍随注册时序波动，checksum 的闭合改走"客户端清单复算"，
    #   因此这里不再等待/不再严格退出。
    $env:OL_SV_ZONE_VERIFY='1'
    # ★ 2026-12-11 落地：dedi 的 pm_type=5 路径不施加重力/落地，必须开 OL_JUMPHOST 让宿主用重力
    #   + 向下 box sweep(ol_ground_z) 贴地；OL_JUMP 让 usercmd 的跳跃位生效。否则客户端人物浮空。
    $env:OL_JUMPHOST='1';$env:OL_JUMP='1'
    # IIPS maps (e.g. mp_lockdown_sh) require OL_IIPS_CACHE so the engine reads the
    # zcache junction created by setup_iips_cache.ps1; without it dedi exits
    # "cannot find <map> file". This was the crash that left the client stuck.
    $env:OL_IIPS_CACHE='1'
    $cur=''
    while($true){
        try{
            $f = Get-ChildItem $runs -Recurse -Filter active_room.json -ErrorAction SilentlyContinue |
                 Sort-Object LastWriteTime -Descending | Select-Object -First 1
            if($f){
                # ★ 仅当"本 run 刚选图"(active_room mtime 新鲜<=120s)时起 dedi：此刻客户端已过 Com_Init
                #   (不会被 dedi 加载 40MB 大图搞 flake)，且是客户端连 28960 之前最早的时机。
                if((((Get-Date) - $f.LastWriteTime).TotalSeconds) -gt 120){ Start-Sleep -Seconds 3; continue }
                $txt = Get-Content $f.FullName -Raw -ErrorAction SilentlyContinue
                $m = [regex]::Match([string]$txt,'"map"\s*:\s*"([^"]+)"')
                if($m.Success){
                    $map = $m.Groups[1].Value
                    $alive = ((Get-Process codol_dedi -ErrorAction SilentlyContinue | Measure-Object).Count -gt 0)
                    if($map -and ((-not $alive) -or ($map -ne $cur))){
                        Get-Process codol_dedi -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
                        Start-Sleep -Seconds 2
                        # Ensure the IIPS junction/cache exists for this map before starting.
                        try { & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $ded 'tools\setup_iips_cache.ps1') -Map $map | Out-Null } catch {}
                        # 换图先删旧 checksum，避免 C# 读到上一张图的值（文件由新宿主写完才存在）
                        try { Remove-Item (Join-Path $cs 'config\cs_checksum.txt') -Force -ErrorAction SilentlyContinue } catch {}
                        $env:OL_SV_ZONE_NAME = $map
                        Set-Location $game
                        $dp = Start-Process -FilePath (Join-Path $ded 'build\bin\codol_dedi.exe') -ArgumentList '--server' -WorkingDirectory $game `
                            -RedirectStandardOutput (Join-Path $ded ("build\scan_"+$map+".out")) `
                            -RedirectStandardError  (Join-Path $ded ("build\scan_"+$map+".err")) -PassThru
                        Start-Sleep -Seconds 3
                        $dalive = -not $dp.HasExited
                        try {
                            Add-Content (Join-Path $cs 'build\dedi_status.txt') `
                                ("{0:o} map={1} pid={2} alive={3}" -f (Get-Date), $map, $dp.Id, $dalive)
                            if (-not $dalive) {
                                $errtail = Get-Content (Join-Path $ded ("build\scan_"+$map+".err")) -Tail 8 -ErrorAction SilentlyContinue
                                Add-Content (Join-Path $cs 'build\dedi_status.txt') ("  err: " + (($errtail -join ' | ')))
                            }
                        } catch {}
                        $cur = $map
                    }
                }
            }
        }catch{}
        Start-Sleep -Seconds 3
    }
} -ArgumentList $runs,$ded,$game,$CS
}  # if (-not $NoDedi)

Log "run frozen chain (--no-battle)"
& python -I -X utf8 $L --kit $kit --allow-battle-binary-mismatch --no-battle --seconds $Seconds
Log ("chain exit=" + $LASTEXITCODE)
if (Test-Path $dediStatus) {
    Log "dedi status:"
    Get-Content $dediStatus -Tail 12 -ErrorAction SilentlyContinue | ForEach-Object { Log ("  " + $_) }
} else {
    Log "dedi status: 未启动（active_room 未在 120s 内出现，或 dedi 启动失败）"
}

Log "cleanup"
if($sup){ Stop-Job $sup -ErrorAction SilentlyContinue; Remove-Job $sup -Force -ErrorAction SilentlyContinue }
Get-Process codol_dedi,codol_battle_server -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
if($cs -and -not $cs.HasExited){ try{ $cs.Kill() }catch{} }
Log "DONE"

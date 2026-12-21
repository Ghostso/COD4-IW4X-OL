# 快照验收（2026-12-12 起改为“已验证解码器”尺子）。
#
# ⚠ 旧版是 C# vs battle_server.py（gen_snapshot_ref.py）逐字节比较。该 oracle 本身
#   在 idx21（codec -94 少 8 位事件码）、owned 空槽（多 12 位）、count（220 vs 84）
#   三处与客户端真格式不符 —— “GOLDEN ALL OK” 是假阳性，实机因此停在 clientState=9。
#   见 docs/SNAPSHOT_SPEC_FIX_20261212.md。
#
# 新版直接调用 tests/check_snapshot_spec.py：用已验证解码器（真实 trace 173/173、
# snapv00 活体帧、反汇编 0x66FB60/0x6732F1/0x672146）解码 c1/c2/c1delta/c2delta。
$ErrorActionPreference = 'Stop'
$proj = Split-Path -Parent $PSScriptRoot
& python -X utf8 (Join-Path $PSScriptRoot 'check_snapshot_spec.py')
exit $LASTEXITCODE

# 外部方案 复用分析报告索引

- 模型: `GLM-5.3`（端砚 headless）
- 外部项目: `C:\Users\Z7-CT5N1\AppData\Local\Programs\外部方案\managed\program`（2026-12-13 更新版）
- 分析镜像: `D:\BaiduNetdiskDownload\使命召唤OL\_外部方案_MIRROR_20261213`（工作区内只读副本）
- 原始结果: `_tmp_inkstone\ember_results_glm_final.json`
- 说明: 01–03 为端砚 GLM 原始报告；`00_主对话核验.md` 是主对话对硬事实、许可证与差异的独立核验，**两者应一起看**。

| # | 报告 | 状态 | 耗时(s) | 正文字符 |
|---|---|---|---|---|
| 1 | [01_GSC脚本复用分析.md](01_GSC脚本复用分析.md) | OK | 63.4 | 3873 |
| 2 | [02_平台数据契约复用分析.md](02_平台数据契约复用分析.md) | OK | 108.8 | 4376 |
| 3 | [03_地图出生点区域复用分析.md](03_地图出生点区域复用分析.md) | OK | 29.4 | 2970 |
| 0 | [00_主对话核验.md](00_主对话核验.md) | 核验 | — | 7630 |

## 主对话验证补充

- 已核验 `room-games.json` = **228** 条 / 82 图 / 10 mode；`worker-provider-map.json` = **83** 图 / **1223** zone 槽位 / 272 个唯一 zone 名（与 GLM 报告一致）。
- 已核验 `native-scripts` 700、`reference-scripts` 1341；65 个脚本带 AGPL SPDX；`script-composition.json` 700 条且 `replaces_native_component_script` 全为 `false`。
- 已核验 `CODOLSP1`：version=1、count=57、表 0x20 起、每项 48B（32B 名 + 16B 元数据）、首 payload 0xAD0；payload 内部格式仍**未验证**。
- 许可证：`PROJECT-LICENSE.txt` 为非商业研究许可 1.0；`_room_entry.gsc` 等 65 个文件为 AGPL-3.0-or-later；CODOL 原始脚本/资产仍属第三方权利。
- 端砚报告中的行号是 LLM 读取后给出的，关键结论已按文件复核；payload 格式、zone 加载顺序等“未验证”项不得当作事实。

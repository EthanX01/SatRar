# SatRAR 優化路線圖

有效開發線是 `satrar-circuit-v2`／`satrar-v4`。目標是在固定預算下，降低 **經 ABC 認證的 native combinational gate count**。追蹤 `queries/s`、projection 與 CEC 耗時，以定位瓶頸。架構與驗證限制見根目錄的 [AGENTS.md](../../AGENTS.md)。

## 已有實驗基準

| 紀錄 | 設定 | 已驗證結果 |
|---|---|---|
| b17 標準對照 | Windows、seed 1、60 秒、`both / tiered / lookahead2` | 關閉零收益保留名額，30,777 → **30,733**。開啟，30,777 → 30,751。開啟組提交三條零收益首步的兩步路徑。 |
| b17 窄批次對照 | Windows、seed 1、40 秒、`both / shallow-only / lookahead2` | 開啟與關閉保留名額均為 **30,767**。 |
| Projection 快取對照 | b17、seed 1、30 秒 | 開啟快取時，projection 5.46 → 4.03 秒，查詢 267 → 291。c432 固定查詢對照為 672 個 pin fault，候選順序與冗餘判定一致。 |

60 秒的標準對照保持 `batch1=30`、`batch2=16`、`width=3`、`cec-shortlist=4` 和 `--rank-alternatives`。控制組加 `--no-zero-lookahead`。b17 輸入為 `satrar-cpp/benchmarks/inputs/itc99/b17.bench`，SHA-256 為 `3f9988a68c70a80915134c68b9e63e5b74cbb4ed468aaf9e339639b2dafbf2ec`，有 30,777 個 native combinational gates 和 1,415 個 DFF。這批資料源於 Windows 工作樹的實測，首次交接後需補上對應的 commit SHA。參考 [60 秒與窄批次對照](../results/b17_zero_lookahead_20261207_1117/b17_zero_lookahead_comparison.tsv) 與 [30 秒對照](../results/b17_optimizer_validation_20261207/comparison.tsv)。

## 接下來的順序

| 順序 | 任務 | 驗收 |
|---|---|---|
| 1 | **原生 macOS ABC CEC**，在 `EquivalenceChecker` 補上非 Windows subprocess path。維持 `SATRAR_ABC_EXE`／`SATRAR_ABC_EXECUTABLE`、工作目錄、逾時、輸出擷取及反例重播。 | Mac 和 Windows 都通過等價、非等價反例、backend 失敗／逾時與 BENCH 改寫測試。Mac 的 CEC 測試有實際執行，`rar_optimize` 能產生已認證的 b01 checkpoint。 |
| 2 | **可重跑的 b17 benchmark**，先將上述基準做成固定命令或 runner。加入查詢、projection、lookahead、序列化、ABC 與 checkpoint 的記錄。 | 同一台 Windows 主機用 seeds 1–3、每組 30 秒 smoke 和 60 秒對照。保留命令、輸入 hash、最後認證 gate count、逐步 CEC 與資源時間。Mac 原生 CEC 驗收後，再建立 Mac 的獨立基準。 |
| 3 | **改進 lookahead 預算**，用不保留零收益名額的標準組當基準，對照固定保留名額和依候選收益調整名額。分開實驗 shallow-only 與 adaptive deep probes。 | 每次只改一項，記錄零收益候選有無帶來已認證的兩步收益、各 seed 的最終 gate count，以及搜尋時間。依同機器多 seed 的改善結果決定預設策略。 |
| 4 | **降低重複工作**，先量測 projection、revision rebuild、native BENCH round-trip 與 ABC 各段成本，再選最大瓶頸。 | 快取與圖分析變更用固定 fault 清單驗證候選與冗餘判定的 parity。改寫與 CEC 整合依然通過逐步與 checkpoint 驗證。測量耗時、記憶體和可完成的查詢量。 |
| 5 | **擴到 b18／b19**，在 b01、b13 和 b17 驗證後，帶入 b17 表現較好的設定。 | 以同機器固定預算比較每個電路的首個改善、最後已認證 gate count、耗時與中止原因。每一筆最佳輸出都需保存可取得的 BENCH 或 artifact 路徑。 |

完成一項後，在對應 PR 記錄 commit、實際測試與結果檔，再更新本頁的順位。優化策略仍使用 gate-native fault reasoning。更換 ranking、budget 或 cache 時，分開報告「找到候選」、「CEC 已通過」和「已發布 checkpoint」。在跨平台 CEC 尚未驗收前，成果表的認證欄以 Windows 的實測為依據。

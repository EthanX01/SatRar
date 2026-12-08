# SatRAR (`satrar-circuit-v2`) 完整開發與實驗演進技術報告

> [!NOTE]
> 本報告逐一記錄自 `2026-11-25` 奠基至 `2026-12-08` Stage 7（commit `06bcc9a`）期間，每一次對話中的**問題診斷、設計發想、具體修改（What）、修改動機（Why）、實測數據（Test Results）與反饋推論（Takeaway）**。所有時間點與數據皆直接取自 Git 提交歷史與 `satrar-circuit-v2/results/*/summary.tsv` 實測紀錄（時區 `UTC+8`，測試主機 `EthandeMac-mini-295.local`，`macOS arm64`，`AppleClang 21.0.0 -O3 -DNDEBUG`，`yosys-abc 1.01`）。

---

## 一、演進與架構流程圖

### 1. 從發想到測試的閉環演進流程圖

```mermaid
flowchart TD
    S0["2026-11-25 ~ 12-02 奠基期<br/>建立 Gate-native Solver (GateNet/GateRules/SolverSession)<br/>與 ABC &cec 驗證器 (4e5daae -> a2f1c6c)"]
    S1["2026-12-07 12:42 ~ 14:32 Stage 1-2<br/>原生 BENCH Optimizer + macOS POSIX ABC 執行器<br/>實測 b17 60s 基線: 77.67 saved (42~62 q/s)"]
    S2["2026-12-07 14:36 ~ 15:14 Stage 3 (2 組掃描實驗)<br/>width=1..4 掃描 + w1 消融實驗<br/>結論: width=1 + adaptive-zero 最佳 (120.7 saved)"]
    S3["2026-12-07 15:23 ~ 16:07 Stage 4 (BCP/記憶體提速)<br/>消除 BCP/Reset/Projection 重複配置 + c432 確定性防護<br/>實測 b17 60s 翻倍至 272.3 均 / 287 峰值 (2.25x)"]
    S4["2026-12-07 16:16 ~ 19:50 Stage 5A (Checkpoint + opt2)<br/>b17 1h 發現每步落盤佔 1954s -> 改每 50 步 Checkpoint<br/>+ 7 大底層工程加速 -> b17 60s 409 saved / 1h 23,014"]
    S5["2026-12-07 22:52 ~ 12-08 00:38 Stage 5B (因果負增益前瞻)<br/>b17 1h 卡在 23,014 -> 加入先增後減(-1)因果前瞻與貝氏打分<br/>180s 消融多刪 +78.4%, 續跑 20m 降至 22,831 (-25.82%)"]
    S6["2026-12-08 01:09 ~ 07:12 Stage 6 (P0/P1/P2 + 回溯)<br/>剖析 22,831 平台期 -> 零外掛吸收 + 雙極性 + 直接刪冗餘 + 回溯<br/>60s v1 降速(105 q/s) -> 改順暢原生極性 v2 達 434<br/>2h: b17 20,700 (-32.74%) / b18 87,078 / b19 206,681"]
    S7["2026-12-08 07:12 ~ 16:23 Stage 7 (三方審查 + Checkpoint-only CEC)<br/>Grok + Antigravity + ChatGPT 抓出 FaultContext 假重匯與 7A-7D 缺陷<br/>+ 改預設 Checkpoint-only CEC 與自動 Rollback<br/>60s: b17 衝上 940 saved (12.1x 基線), projection_builds -81.9%"]
    S8["2026-12-08 17:24 ~ 22:59 Stage 7 2h 正式基準完成<br/>b17: 20,223 (-34.29%, 5690s 收斂, 8/8 回溯勝)<br/>b18: 71,648 (-35.59%, -39,593 閘, +63.9%)<br/>b19: 193,197 (-13.99%, -31,427 閘, +75.1%)<br/>三張皆通過獨立 ABC &cec, rollbacks=0"]

    S0 --> S1 --> S2 --> S3 --> S4 --> S5 --> S6 --> S7 --> S8
```

### 2. CEC 驗證機制的演進對比流程圖

```mermaid
flowchart LR
    subgraph M1["Stage 2-4: 逐次全驗證 (ckpt_1)"]
        A1["每 1 步 Move"] --> A2["ABC &cec: parent vs added<br/>ABC &cec: added vs child"]
        A2 --> A3["寫 .bench 磁碟重載<br/>ABC &cec: original vs reloaded"]
        A3 --> A4["b17 1h 耗時: cec_s = 1954.5s (54%)"]
    end

    subgraph M2["Stage 5-6: 逐次 Move CEC + 定期 Checkpoint (ckpt_50)"]
        B1["每 1 步 Move"] --> B2["ABC &cec: parent vs added<br/>ABC &cec: added vs child"]
        B2 --> B3["每 50 步或 60s 才落盤重載<br/>ABC &cec: original vs reloaded"]
        B3 --> B4["b19 2h 仍耗時: cec_s = 2975.0s (41.4%)"]
    end

    subgraph M3["Stage 7: 預設 Checkpoint-only CEC + Rollback"]
        C1["每 1 步 Move"] --> C2["NativeRewrite + BenchWriter 閘數核對<br/>跳過每步 AIGER 與 ABC 子進程"]
        C2 --> C3["每 50 步或 60s 磁碟重載<br/>全圖 ABC &cec: original vs reloaded"]
        C3 --> C4["通過 -> Atomic 發布並更新 lastCertified<br/>失敗 -> 拒絕發布並自動 Rollback 回上次認證點<br/>b17 2h: cec_s 降至 118.4s (rollbacks=0)"]
    end
```

### 3. 最新 Stage 7 優化器單輪運作流程圖

```mermaid
flowchart TD
    Init["讀取 .bench -> 建立初始 Revision + originalAiger<br/>落盤 CertifiedBaseline (original vs reloaded ABC &cec)"]
    HardStall{"距上次全局新低 >= 600s?"}
    SoftStall{"連空 >= 120 輪<br/>或停滯 >= 300s?"}
    Backtrack["tryBacktrack()<br/>先落盤認證目前更佳電路 (失敗不丟棄)<br/>取 (revisionId, firstKey, secondKey) 未試分歧點<br/>驗證 pin/node 邊界後切分支並重建 PinQueue"]
    Batch["PinQueue 取出自適應 batch1<br/>連勝>=3縮至 15 / 連空>=4擴至 60 / >=12擴至 120"]
    Search["SatRarEngine (Gate-native)<br/>1. FaultContext: changedCount!=1 精準重匯 + 側輸入 MA<br/>2. P0.1 targetConflict 直接產生 0-gate 冗餘移除<br/>3. P0.3 順暢只測原生可吸收極性; hint>=3 或後期測雙極性<br/>4. P2 Tiered 搜尋優先; 無解才 fallback SubCircuit / L1"]
    LA["Lookahead2 (width=1 Adaptive)<br/>1. 正增益 +1 優先展開並快取 cachedChild<br/>2. 剩餘時間再因果探查 reserved_zero (優先 direct_red)<br/>3. 若無正路徑 -> 4-bucket 貝氏打分選負增益 (-1) 做純因果 hop-2"]
    Rewrite["NativeRewrite::add + remove<br/>- P0.2 零外掛吸收至原生多輸入閘 (arity <= 8)<br/>- 7A.1 sa1 常數短路 Literal(1)<br/>- 7A.3 n-ary 重複去重與互補腳常數坍塌 (含 XOR/XNOR)<br/>- 7A.4 sa0 NOR/NOT 直接產生 AND(cube) 免 inv_*"]
    SaveBP["每 15 步儲存分歧點 (revisionId + 去重次佳路徑)"]
    CkptCheck{"每 50 步 / 60s / 結束<br/>且嚴格低於 bestCertifiedGates?"}
    Ckpt["磁碟寫 .tmp -> BenchParser 重載 -> 核對閘數與 PI/PO/DFF 邊界<br/>全圖 Original vs Reloaded ABC &cec"]
    Pub{"Equivalent?"}
    Done["Atomic rename 發布 .bench<br/>更新 bestCertifiedGates / lastCertifiedCircuit"]
    RB["CheckpointRollback<br/>還原 lastCertifiedCircuit 並擾動種子重排隊列"]
    Exit["輸出最終認證 .bench、profile telemetry 與 SHA-256"]

    Init --> HardStall
    HardStall -- "是" --> Exit
    HardStall -- "否" --> SoftStall
    SoftStall -- "是" --> Backtrack --> Batch
    SoftStall -- "否" --> Batch
    Batch --> Search --> LA --> Rewrite --> SaveBP --> CkptCheck
    CkptCheck -- "否" --> HardStall
    CkptCheck -- "是" --> Ckpt --> Pub
    Pub -- "是" --> Done --> HardStall
    Pub -- "否 (HardFailure)" --> RB --> HardStall
```

---

## 二、逐階段、逐 Commit、逐測試詳細紀錄

---

### Stage 0：Gate-native SatRAR 奠基期（`2026-11-25` – `2026-12-02`）

| 時間 | Commit | 做了什麼 | 為什麼這樣改 |
|---|---|---|---|
| `2026-11-25 19:30` | `4e5daae` | 建立初版 clause-based（`satrar-cpp`）與 gate-native（`satrar-circuit-v2`）SatRAR 骨架。 | 避免把電路轉成 CNF 丟給外部 SAT solver，改在原生電路結構上直接推導 mandatory assignments（MA）。 |
| `2026-11-27 21:34` | `b429091` | 新增 `satrar-v3` 實驗樹，測試 ABC 等價檢查方式。 | 驗證在增量驗證場景中 ABC 的介面需求（後續依 `AGENTS.md` 鎖定開發集中在 `satrar-circuit-v2`）。 |
| `2026-12-02 23:05` | `a2f1c6c` | 在 `satrar-circuit-v2` 為 8 種原生組合閘（`AND/NAND/OR/NOR/XOR/XNOR/NOT/BUF`）補齊 `GateRules` 真值表傳播規則，並導入 ABC `&cec`。 | 確保每種原生閘都有精確的 gate-native 傳播模型而非 AIG 改寫替代，並以獨立 ABC `&cec` 作為黃金等價仲裁。 |

---

### Stage 1–2：原生 BENCH 優化器、macOS POSIX ABC 執行器與基線建立（`2026-12-07 12:42` – `14:32`）

#### 1. `dca88e1`（`2026-12-07 12:42`）— 原生 BENCH 優化器與 Projection Cache
- **改了什麼**：新增 `Optimizer`（`rar_optimize` 命令）、`NativeRewrite`（直接以原生 BENCH 閘增刪與預估閘數）、以及 `FaultContext` 單 Revision 內的 `dominatorProjections_` 快取。
- **為什麼這樣改**：原本 `rar_search` 只能對單一針腳枚舉替代線；為了真正縮小整張電路，需要一個迭代重寫迴圈，並在同一個不可變 Revision 內快取重複查詢的 dominator projection 以省下重複 miter 建構。

#### 2. `6944304`（`2026-12-07 13:14`）& `d7ee842`（`2026-12-07 14:18`）— macOS POSIX ABC 監督器與 Provenance
- **改了什麼**：在 [EquivalenceChecker.cpp](../src/rar/EquivalenceChecker.cpp) 實作完整的 POSIX `fork() + setpgid() + execv() + poll() + waitpid(WNOHANG)` ABC 子進程執行器，加上進程群組超時清理（`kill(-pid, SIGKILL)`），並強化基準腳本的 Git / 工具鏈 / ABC 版本 / SHA-256 紀錄。
- **為什麼這樣改**：原本非 Windows 平台沒有 ABC 啟動器無法在 Mac mini 本機執行認證優化；加上 `setpgid` 與超時清理可避免 `yosys-abc` 超時後殘留孤兒進程干擾後續順序計時。

#### 3. `3b5109a`（`2026-12-07 13:40`）& `8f68ce4`（`2026-12-07 14:32`）— 基準腳本與 Mac mini 初始基線測試
- **測試目錄**：`b17_benchmark_macos_20261207`（commit `d7ee842`，`b17.bench` 原始 `30,777` 閘、`1,415` DFF，3 seeds）
- **測試設計**：比較 `smoke`（30s）與 `standard`（60s，`width=3`）在關閉／開啟 `zero_lookahead` 下的表現。
- **實測結果**：
  - `smoke_off`（30s，s1–s3）：減少 `43 / 43 / 36`（平均 `40.67` 閘，`42–61 q/s`）
  - `smoke_on`（30s，s1–s3）：減少 `40 / 41 / 35`（平均 `38.67` 閘）
  - `standard_off`（60s，s1–s3）：減少 `80 / 84 / 69`（平均 **`77.67` 閘**，`42.6–54.9 q/s`，`cec_s=3.9–5.1s`）
  - `standard_on`（60s，s1–s3）：減少 `81 / 84 / 71`（平均 **`78.67` 閘**）
- **結論（為何進入 Stage 3）**：固定 60 秒內僅刪約 78 顆閘，且 `width=3` 展開 3 個子節點耗掉大量 lookahead 時間，但卻還沒分析「到底展開幾個子節點、要不要保留 zero-gain」才最有效。

---

### Stage 3：Lookahead 寬度掃描與 Zero-Gain 消融（`2026-12-07 14:36` – `15:14`）

#### 1. `73c66d7`（`2026-12-07 14:36`）— Lookahead 診斷與預算控制旋鈕
- **改了什麼**：新增 `.lookahead.tsv` 逐子節點耗時／截斷紀錄，並加入 `--adaptive-zero-lookahead`、`--equal-lookahead-share`、`--round-budget-seconds` 選項。
- **為什麼這樣改**：需要看清楚每個 lookahead 子節點到底花了多少時間、是否被截斷、以及 zero-gain 路徑實際帶來多少正收益。

#### 2. 測試一：`stage3_width_macos_20261207`（`f8d7c31`，`2026-12-07 14:49`）— `width = 1..4` 掃描（`b17` 60s，3 seeds）
- **實測數據**：
  - `w1_off`（`width=1`）：`126 / 110 / 118`（**3-seed 平均 `118.0` 閘**，`58.7` commits）
  - `w2_off`（`width=2`）：`97 / 96 / 89`（平均 `94.0` 閘）
  - `w3_off`（`width=3`）：`80 / 84 / 69`（平均 `77.7` 閘）
  - `w4_off`（`width=4`）：`67 / 69 / 61`（平均 `65.7` 閘）
- **結論**：寬度越小在固定時間內刪閘越多！`width=1` 比預設 `width=3` 單純就多刪了 **+52%**（`77.7 → 118.0`），因為把時間花在推進下一輪新電路比停在原地展開 3–4 棵子樹更划算。

#### 3. 測試二：`stage3_w1_ablation_macos_20261207`（`863f98f`，`2026-12-07 15:14`）— `width=1` 策略五組消融（`b17` 60s，3 seeds）
- **實測數據**：
  - `greedy_tiered`（不做 lookahead）：`104 / 102 / 110`（平均 `105.3`）
  - `w1_off_tiered`：`123 / 110 / 114`（平均 `115.7`）
  - `w1_off_shallow`：`122 / 110 / 120`（平均 `117.3`）
  - **`w1_adaptive_zero`**（僅在最佳正增益 ≤ 1 時保留 zero-gain）：`122 / 124 / 116`（**平均 `120.7` 閘，冠軍**）
  - `w1_fixed_zero`（無條件固定保留 zero-gain）：`112 / 90 / 80`（平均 `94.0`，明顯倒退）
- **結論**：`w1_adaptive_zero` 兼顧了「有大收益直接走正增益」與「只有小收益時開零增益找 2-step 組合」的優勢；但 `queries/s` 仍只有約 `48 q/s`，熱點在底層求解器！

---

### Stage 4：消除 BCP / Solver Reset / Projection 冗餘配置與強化防護（`2026-12-07 15:23` – `16:07`）

#### 1. `66f7ff3`（`2026-12-07 15:23`）— 核心求解器零配置優化（10 檔，+338/-143）
- **改了什麼**：重構 [SolverSession.cpp](../src/solver/SolverSession.cpp)、[GateNet.cpp](../src/solver/GateNet.cpp)、[GateRules.cpp](../src/solver/GateRules.cpp) 與 [FaultContext.cpp](../src/analysis/FaultContext.cpp)，消除每次 BCP 查詢、context reset 與 projection 建構時的重複 `std::vector` / `std::unordered_map` 記憶體配置與掃描。
- **為什麼這樣改**：Stage 3 顯示超過 70% 時間耗在搜尋與傳播，大量小物件反覆 malloc/free 拖慢吞吐量。

#### 2. 測試：`stage4_speedup_macos_20261207`（`4364aa2`，`2026-12-07 15:41`）— 全面對比 Stage 3（`b17` 60s，3 seeds）
- **實測數據**：
  - `standard_off`：`197 / 182 / 178`（平均 `185.7`，較 Stage 2 的 `77.7` 提升 **2.39×**）
  - `w1_off_tiered`：`271 / 248 / 271`（平均 `263.3`）
  - `w1_off_shallow`：`279 / 252 / 279`（平均 `270.0`）
  - **`w1_adaptive_zero`**：`260 / 270 / 287`（**平均 `272.3`，seed 3 達 `287` 閘，較 Stage 3 `120.7` 直接翻倍 `2.26×`**，`q/s` 從 `48` 翻倍至 `106–112 q/s`！）

#### 3. `dc6c857`（`2026-12-07 16:07`）— 安全性加固與 `c432` 確定性雜湊測試
- **改了什麼**：在 `FaultContext` 復用 `goodByNode_`/`badByNode_` 並補上 `id < nodeCount` 邊界檢查；修復 `SolverSession.cpp:488` 位移未定義行為（UB）；在 `run_b17_benchmark.py` 強制檢查 dirty working tree（未帶 `--allow-dirty` 回傳 exit 2）；在 `test_gate_engine.cpp` 加入 `c432` 全部 672 個 fault 的快取一致性與確定性雜湊驗證（`0x33ee6cdc325a4011`）。
- **為什麼這樣改**：在進一步擴展到大電路前，先鎖死記憶體安全、跨 Revision 雜訊與搜尋確定性。

---

### Stage 5A：長時實測暴露 Checkpoint 瓶頸 → 定期 Checkpoint + `opt2` 7 大加速（`2026-12-07 16:16` – `22:31`）

#### 1. 首次長時與大電路探測（`2090ef1`、`408986f`，`2026-12-07 16:16` – `17:41`）
- **測試 1：`stage5_b17_deep_macos_20261207`**（`b17` 10 分鐘，seed 3）：`30,777 → 28,464`（`-2,313` 閘，`1,270` commits，`106.45 q/s`，`cec_s=240.4s`）
- **測試 2：`stage5_b17_1h_macos_20261207`**（`b17` 1 小時，seed 3）：`30,777 → 24,047`（`-6,730` 閘，`5,788` commits，`124.04 q/s`，**`cec_s=1,954.5s`（高達 54% 總時間！）**）
- **測試 3：`stage5_b18_smoke` & `stage5_b19_smoke`**（120 秒，seed 1）：
  - `b18`（111,241 閘）：`-271` 閘（`51.89 q/s`，`cec_s=42.6s`）
  - `b19`（224,624 閘）：`-144` 閘（`29.15 q/s`，`cec_s=50.1s`）
- **關鍵發現**：每提交 1 步就寫一次 `.bench` 檔、重載一次、再跑一次全圖 `original vs reloaded` ABC `&cec`，在 `b17` 1h 吃掉超過一半時間，到了 `b18`/`b19` 更幾乎卡死！

#### 2. `91edd2d`（`2026-12-07 17:47`）— 定期認證 Checkpoint
- **改了什麼**：新增 `--checkpoint-every <N>` 與 `--checkpoint-interval-seconds <S>`，讓磁碟重載與 `original vs reloaded` 認證改為定期（以及結束時）執行，並新增 `test_bench_optimize.cpp` 定期 checkpoint 測試。
- **消融測試：`stage5_checkpoint_b17_macos_20261207`**（`b17` 60s，seed 3）：
  - `ckpt_1`：`289` saved（`113.3 q/s`，`cec_s=17.34s`）
  - `ckpt_20`：`326` saved（`133.4 q/s`，`cec_s=14.24s`）
  - **`ckpt_50`**：**`331` saved**（`134.6 q/s`，`cec_s=14.19s`）
  - `ckpt_100`：`329` saved（`134.0 q/s`，`cec_s=14.03s`）
- **長時與大電路覆測**：
  - `stage5_b17_1h_ckpt50`（1h）：`30,777 → 23,626`（`-7,151`，比 `ckpt_1` 多刪 **+421 閘**，`cec_s` 從 `1,954s` 狂降至 `596s`，`q/s` 從 `124` 翻倍至 `244`！）
  - `stage5_b18_ckpt50`（120s）：`271 → 341`（**+25.8%**）
  - `stage5_b19_ckpt50`（120s）：`144 → 199`（**+38.2%**）

#### 3. `a484530` & `4cf3410`（`2026-12-07 19:45` – `19:50`）— Grok 審查加固 + `opt2` 7 大底層加速（13 檔，+684/-168）
- **改了什麼**：
  1. 修復第一次 Grok 審查指出的問題：`pendingTrace` 緩衝至 checkpoint 成功才寫入、dynamic checkpoint reserve/timeout、暫時超時重試 vs 不等價硬停、`parseFile(tmp)` 先於 atomic rename、外層超時保留已閉合區塊。
  2. 7 大底層加速：`Circuit` O(1) `denseVarToNode_` + `reserveNodes`/`addLogicGateDeferred`、單趟直接 `binaryAiger()` + `Revision` 擁有 `cachedAiger` + `originalAiger` 快取、O(N) `BenchWriter::gateCount()`、`NativeRewriteIndex` 僅追蹤 `satrar_gate_*` 名稱、O(1) `FaultContext::targetConeStamp_`、`width=1` 重用 hop-1 `Revision`、新增 `--multi-pass` 與 `--compact-logs`。
  3. 修正 `run_b17_benchmark.py` 將截止線超時的 step CEC 歸入 `step_cec_timeout` 而非誤報失敗。
- **為什麼這樣改**：定期 checkpoint 之後，大電路 `b18`/`b19` 的新瓶頸變成 AIGER 序列化、電路複製與 `BenchWriter` 計數，同時單 pass 跑完 `b17` 還沒滿 1 小時就結束需要 `--multi-pass`。
- **實測數據（`96523b5`，`2026-12-07 22:31`）**：
  - `stage5_opt2_b17_60s`（60s，s3）：`289 →` **`409` saved**（`1.42×` vs `ckpt_1`；**`5.27×` vs 初始基線**，peak RSS `102.1 MB`）
  - `stage5_opt2_b18_120s`（120s，s1）：`271 →` **`520` saved**（**`1.92×`**，`97.25 q/s`，peak RSS `315.5 MB`）
  - `stage5_opt2_b19_120s`（120s，s1）：`144 →` **`331` saved**（**`2.30×`**，`67.83 q/s`，peak RSS `651.4 MB`）
  - **`stage5_opt2_b17_1h_multipass`（1h，s3）**：**`30,777 → 23,014`（`-7,763` / `-25.22%`，7 passes，`7,225/7,225` step CEC，`427.69 q/s`，`disk=ok`）**

---

### Stage 5B：因果負增益前瞻（`2026-12-07 22:52` – `2026-12-08 00:38`）

#### 1. `ea3c3ca`（`2026-12-07 22:52`）— 因果負增益備援前瞻與貝氏打分器
- **發想來源**：使用者提議測試「第一步 $\Delta \text{gate}$ 增加（負增益），但第二步能大幅減少」的逃離局部最佳解策略，並進一步追問打分機制的合理性與改進方式。
- **改了什麼**：
  - 在 `NativeRewrite` 新增 `maxUnlockedMffc()`（精確模擬刪掉新單扇出閘可解鎖的最大 MFFC 坍塌量）與 `triggerVariables()`（只鎖定因第一步而受影響的因果觸發點）。
  - 對 `gain < 0` 嚴格啟用純因果 `childPins`（禁止抽無關 `queue.sample()` 搭便車，防止假正路徑）。
  - 加入 4-bucket（`{wire, gate} × {highMffc, lowMffc}`）線上貝氏評分器排序負增益候選，僅在該輪找不到正增益路徑時當作 fallback 觸發（`--negative-lookahead-floor -1 / -2`）。
- **為什麼這樣改**：先前只找 $\Delta \text{gate} \ge 0$ 會在深層局部極小值卡住；直接隨機展開負增益又會白費算力，因此需要精確的局部 MFFC 潛力評估加上純因果 hop-2 篩選。

#### 2. 消融與續跑實測（`1961a47`，`2026-12-08 00:38`）
- **消融測試：`stage5_negative_b17_23014_macos_20261207`**（從 `23,014` 閘出發跑 180 秒，seed 1）：
  - `neg_0`（關閉負增益）：`23,014 → 22,977`（`-37` 閘）
  - **`neg_m1`（允許 `-1`）**：`23,014 → 22,948`（**`-66` 閘，比 `neg_0` 多刪 `+78.4%`！**）
  - `neg_m2`（允許 `-2`）：`23,014 → 22,957`（`-57` 閘）
- **20 分鐘續跑：`stage5_neg_m1_b17_20m_macos_20261207`**（從 `22,948` 續跑 1200 秒，seed 2）：
  - 再減 `117` 閘，推進至 **`22,831`（累計 `-7,946` / `-25.82%`，4 passes）**，直接用 `yosys-abc &cec` 驗回原始 `b17.bench` 通過（0.48s）。
- **遇到的瓶頸（催生 Stage 6）**：20 分鐘跑完 4 passes 只再刪 117 閘，使用者追問「為什麼沒辦法繼續減少了？」

---

### Stage 6：突破 22,831 平台期 — P0/P1/P2 + 回溯 + 10 分鐘停滯切換（`2026-12-08 01:09` – `07:12`）

#### 1. 深度診斷為何卡在 `22,831`
分析 `23,014` 閘 `b17` 結構與日誌後，抓出三大結構性上限：
1. **極性與外掛浪費**：`b17`/`b18`/`b19` 有 **76.3% 是 `NAND` 閘**，但 `SatRarEngine` 只搜 `dom sa0` 且 `NativeRewrite::add` 永遠外掛一顆新 `AND` 閘（結果電路中累積了 **3,012 顆**人工 `satrar_gate_*` + `inv_*` 閘）；若改搜 `dom sa1` 並直接吸收進原生 `NAND`（`OR(NAND(a,b), ~c) = NAND(a,b,c)`），**新增閘數 = 0**！
2. **冗餘針腳被白白丟棄**：10 分鐘內偵測到 **193 次**無條件冗餘目標（`targetConflict == true`），原本直接 return 空陣列丟掉，沒執行 0-gate 直接刪線！
3. **固定 `batch1=30` 與貪婪單一路徑**：後期有 55% 時間花在空轉 lookahead，且一旦走進局部死胡同就無法回溯改選上一輪次佳分支。

#### 2. `2c2942e`（`2026-12-08 01:09`）— 新分支 `work/stage6-p0-p1-p2-backtrack` 完整實作（10 檔，+613/-65）
- **改了什麼**：
  - **P0.1 (`--direct-redundancy`)**：`targetConflict == true` 時直接產出 0-gate 移除候選。
  - **P0.2 (`--absorb-dominator`)**：將替代條件直接併入相容原生閘（`sa0`: `AND/NOR/NOT/BUF`；`sa1`: `NAND/OR/NOT/BUF`，arity 上限 8），不產生外掛包裝閘。
  - **P0.3 (`--dual-dominator-polarity`)**：在 `SatRarEngine`、`Alternative`、`NativeRewrite`、`Rewriter` 支援 `dom sa0` + `dom sa1` 雙極性。
  - **P1.1 (`--adaptive-batch`)** & **P1.2 (`--structural-tie-break`)**：順暢連勝時將 `batch1` 縮半加速提交、停滯時擴大至 120；同增益優先直接刪除 → 零外掛 → 更高 `unlockedMffc` → 更高 `newlySingleUse`。
  - **P2 (`--late-deep-search`)**：Pass ≥ 2 或連空 6 輪時對高 MFFC 針腳啟用 `SrarSubCircuit` 與 `TwoWayRarL1`。
  - **回溯（`--backtrack-depth 4 --backtrack-stall-rounds 120 --max-backtracks 8`）**：在分歧點存電路快照與次佳候選，停滯或 Pass 耗盡時先落盤認證目前最佳，再回溯改走次佳路徑；磁碟輸出嚴格單調更新（僅在嚴格低於 `bestCertifiedGates` 並通過重載 CEC 時覆寫）。
  - **停滯早停（`--stall-seconds 600`）**：連續 10 分鐘無全局新低自動安全收尾切換下一張電路。

#### 3. 60 秒快速驗證抓出雙極性降速並當場修正（v1 → v2）
- **測試 v1（`stage6_b17_60s_sanity`）**：`b17` 60s 僅刪 `355` 閘（低於 `opt2` 的 `409`），`q/s` 掉到 `105.02`！
  - **診斷**：雖然平均每次 commit 刪閘從 `1.05` 暴增到 **`1.98` 顆**（64.8% 零外掛），但無條件每個 dominator 都跑 `sa0 + sa1` 讓 `projection_s`（10.9s）與 `shallow_s`（18.4s）整整翻倍！
- **修正 (`preferNativeDominatorPolarity`)**：順暢期（Pass 1 且連空 < 4）只搜該閘能**零外掛吸收**的原生極性（`NAND/OR → sa1`、`AND/NOR → sa0`、`NOT/BUF → 雙極`），進入 Pass ≥ 2 或連空 ≥ 4 再展開完整雙極性。
- **測試 v2（`stage6_b17_60s_sanity_v2`）**：`q/s` 回升 +59% 至 `167.38`，60s 刪閘衝上 **`434` saved**（反超 `opt2` 的 `409`），`zero_wrapper = 246/270`（91.1%）、`step_cec_fail = 0`、`GainMismatch = 0`。

#### 4. 正式 2 小時三電路順序基準（`58b1ab9`，`2026-12-08 07:12`）
- **`stage6_b17_2h_macos_20261208`**（seed 3，7200s）：
  - **`30,777 → 20,700`（`-10,077` / `-32.74%`）** — 較前紀錄 `22,831` 再多刪 **2,131 顆閘**！
  - 僅 Pass 1（39.6 分鐘）就已降至 `21,747`；全場 10 passes、**8 次回溯**於後段打破瓶頸（從 `20,827` 再一路壓到 `20,700`）；零外掛 75.2%、`sa1` 82.6%、直接刪冗餘 `233`、負增益 `285`、`10,289/10,289` step CEC 全過、獨立 ABC `&cec` 0.59s 通過。
- **`stage6_b18_2h_macos_20261208`**（seed 1，7200s）：
  - **`111,241 → 87,078`（`-24,163` / `-21.72%`）**，零外掛 90.1%、`18,700/18,700` step CEC 全過、獨立 ABC `&cec` 1.45s 通過（仍在 Pass 1 未停滯）。
- **`stage6_b19_2h_macos_20261208`**（seed 1，7200s）：
  - **`224,624 → 206,681`（`-17,943` / `-7.99%`）**，零外掛 91.6%、`11,741/11,741` step CEC 全過、獨立 ABC `&cec` 2.35s 通過（仍在 Pass 1 未停滯）。

---

### Stage 7：三方獨立審查 → Checkpoint-only CEC 與 7A–7D 全面缺陷修復（`2026-12-08 07:12` – `16:23`）

#### 1. 三方審查（Grok CLI + Antigravity 實碼核對 + ChatGPT 複審）
結合三方獨立檢查 Stage 6（`58b1ab9`）原始碼與 2 小時剖析數據，精準鎖定兩大效能黑洞與七處實作缺陷：
- **效能黑洞 #1（逐次 CEC）**：`b18` 有 `36.3%`（`2,611s`）、`b19` 有 `41.4%`（`2,975s`）時間花在逐次 CEC，而三張電路累計 `40,730 / 40,730` 步全部等價。使用者明確指示改為 **僅在 Checkpoint 做 CEC（`--checkpoint-only-cec`）** 以省下大量 runtime。
- **效能黑洞 #2（`FaultContext` 假重匯 Bug）**：`b17` 有 `39.6%`（`2,850s`）時間花在 projection。核對 [FaultContext.cpp](../src/analysis/FaultContext.cpp#L359-L389) 發現原本用 `unaffected.size() == 1` 判斷非重匯，導致 Stage 6 大量產生的 **3..8-input 閘**（`unaffected.size() = 2..7`）以及所有 **`NOT`/`BUF`**（`unaffected.size() = 0`）全被誤判為重匯而狂建 miter；同時 ChatGPT 額外抓出該式在「3-input 閘有 2 條受影響 + 1 條不受影響」及「多條受影響的 `XOR`/`XNOR`（可能 fault cancellation）」時反而會**漏判重匯**！
- **否決項**：否決 Grok 提出的「跨 Revision 重用 Projection Cache」（違反 [AGENTS.md](../../AGENTS.md) 規範），並暫緩涉 DFF 邊界的 Cone-sliced CEC。

#### 2. `06bcc9a`（`2026-12-08 16:23`）— Checkpoint-only CEC + Stage 7A–7D 全部修復（11 檔，+587/-65）
- **改了什麼與為什麼**：
  1. **Checkpoint-only CEC + 自動 Rollback（`Optimizer.hpp` / `Optimizer.cpp` / `AGENTS.md`）**：
     - 預設 `--checkpoint-only-cec`（保留 `--step-cec`），跳過每步中間 `added` 電路、AIGER 序列化與逐次 ABC 子進程；僅在定期（每 50 步／60 秒）與結束時執行磁碟 round-trip 重載 + 原圖 vs 重載全圖 ABC `&cec`。
     - 記憶體常駐 `lastCertifiedCircuit`：萬一未逐次驗證的批次在 checkpoint 出現 `HardFailure`，絕不覆寫已認證檔，並自動回退至上一個已認證電路繼續（上限 3 次）；回溯前也檢查 `CheckpointOutcome` 防止丟棄未落盤進度。
  2. **7A.1 `sa1` 常數短路極性修正（`NativeRewrite.cpp` / `Rewriter.cpp`）**：`OR(dom, ~source)` 的恆等源是 `Literal(1)` 而非 `Literal(0)`，修正潛在邏輯 Bug。
  3. **7A.3 `NativeRewrite::fold()` n-ary 化簡**：將重複腳去重與互補腳常數坍塌從原本僅限 2-input 擴展至所有 2..8+ input（`AND/NAND/OR/NOR` 與 `XOR/XNOR` 獨立規則），釋放吸收後的常數坍塌與 arity 額度。
  4. **7A.4 `sa0` `NOR`/`NOT` 免多一顆 `inv_*` 反相器**：比照 `sa1` `OR`/`BUF`，直接產生 `AND(cube)` 吸收進 `NOR`（`NOR(a, b, AND(cube))`），省去 `NAND + NOT`。
  5. **7B `FaultContext` 重匯修正 + 5 項 Telemetry**：改以 `changedCount != 1` 判斷重匯（單受影響 unary/n-ary 免建假 miter 且全部側輸入加入 MA；多受影響 3+ input 與多受影響 `XOR`/`XNOR` 正確觸發 `reconvergent = true`），並加上 `single_affected_nary / unary`、`multi_affected_gates / xor`、`projection_skipped`。
  6. **7C 搜尋策略修正**：`width=1` + `adaptiveZeroGainLookahead` 改讓正增益 `+1` 優先做 hop-2 並保留 `cachedChild`（剩餘預算再因果探查 `reserved_zero` 且優先 `direct_red`）；`lateDeepSearch` 改為 tiered 無解時的 fallback 不再覆蓋 tiered；Pass 1 對高潛力 `hint >= 3` 腳位開放完整雙極性。
  7. **7D 回溯補強**：分歧點以 `(revisionId, firstKey, secondKey)` 去重＋防重跑 tabu；在 `stallSeconds` 硬停前（`0.5×` 時間起）先主動回溯脫困；`SavedPath.second` 加上 pin/node 邊界防禦；將 `backtrack_wins` 修正為成功破紀錄的回溯次數，並另計 `post_backtrack_improvements`。
  8. **單元測試補強（`test_fault_ma.cpp` / `test_bench_optimize.cpp` / `test_gate_engine.cpp`）**：補齊 Exact Solver MA soundness 驗證（$\text{SAT}(\text{DetectFault} \land \neg MA)=\text{UNSAT}$）、`sa1` 常數短路、n-ary 互補坍塌／去重／`XOR` 化簡、`sa0 NOR` 無反相器測試、以及 checkpoint-only 模式測試。

#### 3. Stage 7 漸進式驗證實測（全部通過 `10/10 ctest` 與獨立 `yosys-abc &cec`）
- **單元測試變化（`c432`）**：修正 `FaultContext` 後，`c432` 候選數從 `1,526 → 1,755`（**+229 個合法候選**）、新發現 `1` 個經 Exact Solver 證實為 `UNSAT` 的真實冗餘目標、`test_gate_engine` 執行時間從 `0.97s` 縮短至 **`0.09s`（~10× 加速）**！
- **60 秒對照實驗（同機 `b17` s3 & `b19` s1）**：
  - 僅改 Checkpoint-only CEC：`b17` 60s `434 → 662`（**+52.5%**，`cec_s` `15.75s → 1.55s`）；`b19` 60s **`319`**（`107.43 q/s`，`cec_s=1.02s`）。
  - 再疊加 Stage 7A–7D 修復：**`b17` 60s 衝上 `940` saved（較 Stage 6 達 `2.17×`、較初始基線達 `12.1×`！）**，`q/s = 427.81`，`projection_builds` 從 `18,383` 暴降至 `3,330`（**-81.9%**）；**`b19` 60s 達 `330` saved**，`projection_builds` 從 `8,642` 降至 `1,778`（**-79.4%**）。均 `checkpoint_rollbacks = 0` 且通過獨立 ABC `&cec`。
- **最新 2 小時正式基準（全部完賽並通過獨立 `yosys-abc &cec`，`checkpoint_rollbacks = 0`）**：
  - **`stage7_b17_2h_macos_20261208`**（seed 3，`5,689.5s` 提早收斂）：**`30,777 → 20,223`（`-10,554` / `-34.29%`）**，比 Stage 6（`20,700`）再多刪 **`477` 顆**；完成 **24 passes**，`723.53 q/s`（`2.09×`），`projection_s` 降至 `413.8s`（`-85.5%`，跳過 `19,924,745` 次假投影），`cec_s` 降至 `118.4s`（`-83.7%`），`8/8` 回溯全勝（`post_backtrack_improvements=241`），獨立 ABC `&cec` `0.57s` 通過。
  - **`stage7_b18_2h_macos_20261208`**（seed 1，`7,194.4s`）：**`111,241 → 71,648`（`-39,593` / `-35.59%`）**，比 Stage 6（`87,078` / `-24,163`）多刪 **`+15,430` 顆（+63.9%）**；`33,613` commits、`216.91 q/s`（`2.06×`），`projection_s` 降至 `617.1s`（`-50.2%`），`cec_s` 降至 `1,277.1s`（`-51.1%`），`90.3%` 零外掛、`904` 直接刪冗餘、`669/669` checkpoints 無回退，獨立 ABC `&cec` `2.33s` 通過。
  - **`stage7_b19_2h_macos_20261208`**（seed 1，`7,192.2s`）：**`224,624 → 193,197`（`-31,427` / `-13.99%`）**，比 Stage 6（`206,681` / `-17,943`）多刪 **`+13,484` 顆（+75.1%）**；`20,703` commits、`113.84 q/s`（`2.04×`），`projection_s` 降至 `550.8s`（`-31.5%`），`cec_s` 降至 `935.0s`（`-68.6%`），`96.2%` 零外掛、`558` 直接刪冗餘、`414/414` checkpoints 無回退，獨立 ABC `&cec` `3.45s` 通過。

---

## 三、全階段量化演進總表

### 1. `b17` 60 秒固定預算吞吐與刪閘演進（`EthandeMac-mini-295`，`30,777` 閘、`1,415` DFF）

| 階段 | 關鍵改動 | 測試組態 | 刪除閘數 | 相對基線 | Commits | Queries/s | `cec_s` | `projection_builds` | 驗證 |
|---|---|---|---:|---:|---:|---:|---:|---:|---|
| Stage 2 | 初始原生優化器 + POSIX ABC | `standard_off` (3-seed 均) | 77.7 | 1.00× | 37.3 | 50.1 | 4.63s | — | `disk=ok` |
| Stage 3 | `width=1` + adaptive zero | `w1_adaptive_zero` (3-seed 均) | 120.7 | 1.55× | 59.3 | 47.4 | 7.57s | — | `disk=ok` |
| Stage 4 | 消除 BCP/Reset/Proj 配置 | `w1_adaptive_zero` (s3) | 287 | 3.69× | 138 | 112.0 | 17.65s | — | `disk=ok` |
| Stage 5A | 定期 Checkpoint (`ckpt_50`) | `ckpt_50` (s3) | 331 | 4.26× | 159 | 134.6 | 14.19s | — | `disk=ok` |
| Stage 5A | `opt2` 7 大底層加速 | `w1_adaptive_zero` (s3) | 409 | 5.27× | 197 | 168.2 | 10.30s | — | `disk=ok` |
| Stage 6 v1 | P0/P1/P2 + 回溯（無條件雙極） | `stage6_p012_bt` (s3) | 355 | 4.57× | 179 | 105.0 | 9.70s | 12,572 | `disk=ok` |
| Stage 6 v2 | 順暢期優先原生可吸收極性 | `stage6_p012_bt` (s3) | 434 | 5.59× | 270 | 167.4 | 15.75s | 12,130 | `disk=ok` |
| Stage 7a | 僅啟用 Checkpoint-only CEC | `stage6_p012_bt` (s3) | 662 | 8.52× | 408 | 255.6 | 1.55s | 18,383 | `disk=ok` + ABC |
| **Stage 7** | **Checkpoint-only + 7A–7D 全修** | **`stage6_p012_bt` (s3)** | **940** | **12.10×** | **627** | **427.8** | **3.06s** | **3,330 (-81.9%)** | **`disk=ok` + ABC** |

### 2. 長時基準全紀錄總覽

| 電路（原始閘 / DFF） | 階段與預算 | 最終閘數 | 刪除閘數（比例） | Wall Time | Passes | Queries/s | `projection_s` | `cec_s` | 回溯（勝/次） | 狀態 |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---|
| **`b17`** (30,777 / 1,415) | Stage 5 `ckpt_1` (1h) | 24,047 | -6,730 (-21.87%) | 3600s | 1 | 124.0 | — | 1954.5s | — | `disk=ok` |
| **`b17`** (30,777 / 1,415) | Stage 5 `ckpt_50` (1h) | 23,626 | -7,151 (-23.23%) | 3600s | 1 | 244.2 | — | 596.2s | — | `disk=ok` |
| **`b17`** (30,777 / 1,415) | Stage 5 `opt2` (1h) | 23,014 | -7,763 (-25.22%) | 3600s | 7 | 427.7 | — | 434.9s | — | `disk=ok` |
| **`b17`** (30,777 / 1,415) | Stage 5B 續跑 (+20m 負增益) | 22,831 | -7,946 (-25.82%) | +1200s | +4 | 577.8 | — | 12.2s | — | `disk=ok` + ABC |
| **`b17`** (30,777 / 1,415) | Stage 6 (2h) | 20,700 | -10,077 (-32.74%) | 7195.7s | 10 | 346.1 | 2850.2s | 728.2s | 8 次 | `disk=ok` + ABC |
| **`b17`** (30,777 / 1,415) | **Stage 7 (上限 2h, 提早收斂)** | **20,223** | **-10,554 (-34.29%)** | **5689.5s** | **24** | **723.5** | **413.8s (-85.5%)** | **118.4s (-83.7%)** | **8 / 8 (100%)** | **`disk=ok` + ABC (0.57s)** |
| **`b18`** (111,241 / 3,320) | Stage 5 smoke → `opt2` (120s) | 110,721 | -520 (-0.47%) | 120s | 1 | 97.3 | — | 26.6s | — | `disk=ok` |
| **`b18`** (111,241 / 3,320) | Stage 6 (2h) | 87,078 | -24,163 (-21.72%) | 7195.9s | 1 | 105.5 | 1239.4s | 2611.5s | 0 | `disk=ok` + ABC (1.45s) |
| **`b18`** (111,241 / 3,320) | **Stage 7 (2h)** | **71,648** | **-39,593 (-35.59%)** | **7194.4s** | **1** | **216.9** | **617.1s (-50.2%)** | **1277.1s (-51.1%)** | **0** | **`disk=ok` + ABC (2.33s)** |
| **`b19`** (224,624 / 6,642) | Stage 5 smoke → `opt2` (120s) | 224,293 | -331 (-0.15%) | 120s | 1 | 67.8 | — | 35.2s | — | `disk=ok` |
| **`b19`** (224,624 / 6,642) | Stage 6 (2h) | 206,681 | -17,943 (-7.99%) | 7193.9s | 1 | 55.8 | 803.9s | 2975.0s | 0 | `disk=ok` + ABC (2.35s) |
| **`b19`** (224,624 / 6,642) | **Stage 7 (2h)** | **193,197** | **-31,427 (-13.99%)** | **7192.2s** | **1** | **113.8** | **550.8s (-31.5%)** | **935.0s (-68.6%)** | **0** | **`disk=ok` + ABC (3.45s)** |

---

## 四、相關檔案索引

- 核心程式碼：[Optimizer.cpp](../src/rar/Optimizer.cpp)、[SatRarEngine.cpp](../src/rar/SatRarEngine.cpp)、[NativeRewrite.cpp](../src/rar/NativeRewrite.cpp)、[Rewriter.cpp](../src/rar/Rewriter.cpp)、[FaultContext.cpp](../src/analysis/FaultContext.cpp)、[EquivalenceChecker.cpp](../src/rar/EquivalenceChecker.cpp)
- 測試與腳本：[test_fault_ma.cpp](../tests/test_fault_ma.cpp)、[test_bench_optimize.cpp](../tests/test_bench_optimize.cpp)、[test_gate_engine.cpp](../tests/test_gate_engine.cpp)、[run_b17_benchmark.py](../scripts/run_b17_benchmark.py)
- 最新結果目錄：[stage7_b17_2h/summary.tsv](../results/stage7_b17_2h_macos_20261208/summary.tsv)、[stage7_b18_2h/summary.tsv](../results/stage7_b18_2h_macos_20261208/summary.tsv)、[stage7_b19_2h/summary.tsv](../results/stage7_b19_2h_macos_20261208/summary.tsv)
- 專案規範：[AGENTS.md](../../AGENTS.md)

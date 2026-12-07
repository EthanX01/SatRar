# SatRAR Gate Count Optimizer 正式計畫

在每顆電路、每個設定 **1,800 秒 wall-clock** 內，找出 b17、b18、b19 上 gate count 最低的**已驗證 native BENCH**。每輪挑選有限數量的 targets，試算每個 **RAR addition＋removal** 的 gate gain，選擇一條單步或兩步路徑，再從更新後的 native circuit 繼續搜尋。批次大小、分支寬度與 alternative 類型均為可比較的實驗變數。

## 1. 範圍與實作順序

開發位置為 `satrar-circuit-v2` 的 `satrar-v4`。所有 fault reasoning、mandatory assignments、RAR 搜尋均使用 `GateNet`、`SolverSession`、`GateRules`。`rar_search` 保持單一 pin 列舉，迭代最佳化由獨立的 `rar_optimize` 負責。

### 原始電路是唯一的最佳化表示

- **禁止轉換最佳化電路。** 從原始 `.bench` 直接建立保留 gate kind、fanin、連線、PI／PO、DFF 對應的 native graph。禁止在搜尋前或兩輪之間將它轉成 AIG、拆成 2-input AND 網路、分解 NAND／NOR／XOR 等 gate，或用 logic synthesis／technology mapping 改寫整個 input netlist。
- Target 選擇、fault miter、alternative 搜尋、局部改寫、兩步分支、gate gain 與 checkpoint 一律用 native graph。第一輪的 parent 就是原始電路，初始索引只能讀取或標記可達性。每輪以提交後的 native graph 繼續，未被 RAR 或其局部化簡影響的 gate 保留原始種類與連線。單一步驟內允許 RAR 新增 wrapper，並對受影響的 native gates 做合法的常數化簡及零引用清理。
- `EquivalenceChecker` 若為 ABC `&cec` 需要 AIGER，可以從唯讀的 native snapshot 產生暫用驗證副本。副本的作用限於等價證明與反例取得，禁止回流到 optimizer，也禁止用它的節點數計分。提交、重讀及後續搜尋仍從 native BENCH／native graph 進行。

### Move 範圍

每個 move 必須針對 receiving pin 找到實際的 RAR alternative，先在 native parent 上加入 alternative，再移除原 target，最後計算淨 gate gain。**Direct RR 不在 optimizer、實驗或 baseline 的範圍內。** 引擎如回報 target 原本已冗餘而沒有產生 alternative，記錄狀態並繼續搜尋。

| 階段 | Move 範圍 | 研究問題 |
| --- | --- | --- |
| P0 · Baselines | 原始 BENCH 讀寫。另以純可達性 cleanup 量出原本即可刪除的 gates | BENCH 讀寫與計數能否重現？哪些 gate 原本就不可達？ |
| P1 · 單步 RAR | 有界的 alternative 搜尋和 native addition＋removal。以 greedy 選擇正收益 move | 每輪能用 RAR 省多少 gates，局部試算與最終輸出是否一致？ |
| P2 · 兩步 RAR 與候選類型比較 | 限制分支寬度及第二層批次，比較 Wire、Gate 與單步、兩步 | 哪種 alternative 與搜尋策略在固定預算內能得到最低 gate count？ |
| P3 · Scale | 把 b17 上表現較好的設定搬到 b18、b19 | gate-count 改善能否維持，以及 runtime 主要花在哪一段？ |

**提案預設。** Wire 和 Gate alternatives 由獨立設定啟用。若 `SrarGate` 同時列出 `WireAlternative`，Gate-only 結果依實際 alternative 類型過濾。首版以 receiving pin 為 target，報表可依 receiver gate 彙整。Gate-output fault 和 SubCircuit RAR 留作後續擴充。 [SatRarEngine.cpp](../src/rar/SatRarEngine.cpp)

## 2. BENCH、gate count 與等價邊界

| 電路 | 原始 combinational gates | 純可達性 cleanup 後 | 原始 receiving pins | DFF |
| --- | ---: | ---: | ---: | ---: |
| b17 | 30,777 | 30,777 | 61,785 | 1,415 |
| b18 | 111,241 | 111,175 | 215,821 | 3,320 |
| b19 | 224,624 | 224,492 | 435,209 | 6,642 |

以上 cleanup 數字是對目前 BENCH 的靜態可達性計數，以 external PO 與所有 DFF D 端為 roots。cleanup-only 是獨立量測，RAR run 仍從原始電路開始。每個候選的 gain 只計其改寫及相關局部化簡，原本已不可達的 gate 不得混入該候選的收益。如果保存介面名稱需要額外的實體 BUF，輸出計數以輸出重讀結果為準。

- `G(C)` 是正常化後、可輸出且可重讀的 native combinational gate 數。AND、NAND、OR、NOR、XOR、XNOR、NOT、BUF，以及 wrapper 或保持名稱所需的 inverter／BUF 都按實際輸出邏輯節點計入。DFF 另外列數量。若常數以 literal 或宣告表示，計為零個邏輯 gate。若輸出必須用邏輯 gate 生成常數，該 gate 要計入。
- 每步 `ΔG = G(parent) − G(child)`，累計 `ΔG = G(C0) − G(Cfinal)`。例如 `NAND(x,1) → NOT(x)`，若仍需一顆新的 inverter，單看該節點的 gain 為 0。若重用既有 inverter 或導致上游 cone 失去最後引用，gain 才會增加。RAR 重新引用的節點要重新計入活性。
- 保存有序的 external PI、外部 `OUTPUT` 宣告，以及每顆 DFF 的有序 `(Q, D endpoint)` 對應。D endpoint 的等價是對其函數驗證。共用 D driver 和重複輸出保留逐項對應，b19 同一訊號的四次 `OUTPUT` 宣告必須保留。
- 將 Q 當作任意、同位置的狀態輸入，對比外部輸出及逐顆 DFF 的 next-state function。讀寫測試明確比對介面與 DFF 對應，CEC 再比對功能。ABC 的 AND 數不納入主要指標。
- `BenchParser` 目前僅將 Q 併入 PI、對 next-state driver 去重並保存 DFF 數量。P0 必須先補齊原始介面與狀態對應的資料結構及 native BENCH writer。重讀輸出後核對介面及 `G(C)`，才可當成 checkpoint。 [BenchParser.cpp](../src/aig/BenchParser.cpp) · [ExportAag.cpp](../src/rar/ExportAag.cpp)

## 3. 每一輪的演算法

### 3.1 挑選與評估 targets

啟動時建 fanin／fanout、PO／DFF D 引用、穩定 pin ID、拓撲與區域索引。只從有界候選池取 `B1` 條不同 receiving pins。第一輪混用高預估收益與跨區域抽樣。後續由三類候選補入：高潛力、上一輪受影響、尚未探索。以引用數與局部可刪 cone 當排序線索，保留跨區域抽樣，讓低估的候選仍有機會被查。

| 量 | 定義 |
| --- | --- |
| `B1`、`B2` | 第一層與每個第二層分支可取的 distinct pin 數。30 條 pin 各查兩種 polarity 時，最多有 60 次 fault checks。 |
| `W` | 送進第二層的第一步 **move 數**。一個 pin 可以有多種 move，所以獨立於 `B1`。 |
| `K` | 依 gain 取出的首批 CEC shortlist 大小。第一批全數未通過且仍有時間，可以繼續驗證下一批。 |
| Query budget | 個別 fault／RAR 的事件數、決策數、query 時間及整輪上限。各自記錄實際消耗與 cutoff。 |

每次 query 在當前 native revision 上針對一組 `(receiving pin, SA polarity)` 呼叫有界的 `SatRarEngine` 搜尋 alternative。現有 Circuit SAT 的 mandatory assignments、postdominator 和 eligibility rules 仍用來產生候選。用單獨上限控制每個 target 的搜尋與候選數量。有 redundancy event 但無 alternative 時記為 `RedundantTarget`，沒有其他可行 alternative 時接著換下一個 target。

採局部窗口時，窗口限定在 native gate graph，必須涵蓋窗口內受影響的可觀測端點及所有可能傳遞故障差異的切出邊。共用 boundary net 用一致的符號，窗口模型需涵蓋全圖可實現輸入。證據不足時記錄 cutoff 或在預算內改用全圖 Circuit SAT。所有候選仍需在當前 native revision 產生實際 addition 和 removal，由 `RarVerifier` 確認。

### 3.2 試算 native gate gain

先在當前 native parent 建立 alternative 的新增 patch，確認 attachment、來源和目標有效，再在該 patch 上做 target removal。局部 patch 執行 constant folding、必要的 gate 化簡及 reference-count liveness，直到工作佇列清空。比較正規化後的 gate delta，納入新增 gate、重用 gate、alias、inverter，並把 external PO 和所有 DFF D 使用位置視為引用。MFFC 或局部 cone size 僅供排序。

未得到合法 move 的項目用 `RedundantTarget`、`Unknown`、`Timeout`、`NoAlternativeFound` 或 `SkippedBudget` 記錄，gain 留空。`ΔG=0` 保留給已實際試算的 RAR move。`NoAlternativeFound` 應和該次覆蓋範圍及 cutoff 一起讀。

### 3.3 比較單步和兩步

| 模式 | 選擇規則 |
| --- | --- |
| Greedy | 在目前電路的已驗證 `ΔG>0` moves 中選最大值。 |
| Lookahead-2 | 保留最多 `W` 個有潛力的第一步。每個 child 從受影響區域、仍存活的候選與有界的跨區域補樣取 `B2` 條 pin。對各 child 重新取得第二步證據及 gate gain，再以兩步總 gain 排序。與本輪最佳單步一起比較。 |

兩步第一跳的提案預設允許**已證明合法的零收益 move**，整條路徑的淨 gain 必須為正。單步 commit 仍要求正收益，第一跳暫時增加 gate 的路徑延後。例子是 A 省 5＋1 顆，B 省 4＋5 顆，C 省 0＋10 顆。在預算內若 C 的兩步都通過 CEC 就選 C，其次才是 B。

第二步的 target 與 alternative 來源都必須在對應的 native child revision 上有效。第一步可能刪掉第二步的 alternative 來源、改變 attachment 的支配關係，或改變可達的 PO／DFF D。`W=30、B2=30` 是最多 900 個第二層 pin 評估槽位，包含各 child 上的 RAR 搜尋及 gate gain 試算。只有依賴完整且可證明未變的結果才可重用。初始實驗設定 `B1=30、B2=16、W=3、K=4`，其中 30 的大小另做 sweep。

### 3.4 確認、提交與更新

1. 依累計實際 gain 排序。平手時依序使用較少 moves、較穩定的 target／polarity／alternative ID 決定。只為 shortlist 實體化完整候選給 ABC。
2. 每個 RAR move 沿用 `RarVerifier` 的 `parent ≡ after_add` 和 `after_add ≡ child`。兩步路徑包含兩個完整的 RAR moves，各自通過 addition 與 removal 的 CEC。反例需 replay 出可觀測差異才記為 `NotEquivalent`。`Timeout`、`Unknown`、後端錯誤屬 `Unverified`。候選失敗或 gate count 與試算不符時，視剩餘時間試下一條。兩步路徑整條成功才提交，或回退到另外符合單步條件的已驗證方案。
3. 同一 revision 的完全相同 CEC pair 可重用結果。commit 更新改線 receiver、替換與刪除的 gates、增加或失去引用的 drivers，以及受影響的上游 reference counts 和下游觀測窗口。已消失、pin 身分改變或依賴相交的候選重新排入。其他候選可以保留排程分數，提交前以當前 revision 確認。
4. 需要的 postdominator 資料由各正式 revision 首次使用時建立並共用。推測分支以有界的 native patch、窗口與拓撲查詢處理。Attachment 的支配條件受變更影響時，在該 child 重新確認，超出上限時有界地 fallback 或延後。
5. 每次提交後保存可恢復的最佳結果。用同一 monotonic deadline 控管所有工作，啟動時先保留可獨立驗證的 baseline checkpoint。驗證時段依實測留出，並在剩餘時間不足時停止派發搜尋。返回最低 gate count 且已用原始電路對重讀 BENCH 通過 CEC 的 checkpoint。若最後的候選來不及完成驗證，保留上一份同樣已確認的 checkpoint。30 分鐘內若連 baseline 都無法確認，結果明確記為 `NoCertifiedResult`。

## 4. 實作工作與驗收

| 工作 | 使用或新增的元件 | 驗收 |
| --- | --- | --- |
| P0 · Native round-trip | 延伸 `BenchParser` 與 circuit 介面資料，新增 native BENCH writer | b01、b13 及包含共用 D、重複 PO、常數、alias 的例子重讀成功。三顆目標電路的原始 BENCH 介面可 round-trip 且 ABC 等價。 |
| P1a · Native RAR 與局部 gain | 重用 `SatRarEngine`、`FaultContext`、`RarVerifier`，新增 optimizer 專用的 native patch 與 gain preview | 小電路展示一個加 alternative 後可移除的 target，並通過 addition／removal CEC。Native AND、NAND、NOR、XOR、NOT 的局部試算與輸出重讀 gate count 一致。混合 gate fixture 的初始 parent 和未被改寫的 gates 保持原 gate kind，排程只讀 native graph。 |
| P1b · 單步 optimizer 與 scheduler | 新增 `rar_optimize`，接上 candidate queue、greedy、CEC 及 checkpoint | 先在 b01、b13 驗證逐步 commit。b17 每輪列出候選、最後 gate count、提交歷史和完整 CEC。測最高分候選失敗後的 fallback，以及 deadline 到達時的合法輸出。 |
| P2 · 兩步 RAR 與候選類型 | 接上 bounded lookahead，透過實際 alternative 類型區分 Wire／Gate run | 測 child 刪掉 alternative 來源或改動 attachment 的情形，確保舊 proof 不會被誤用。b17 分別記錄 Wire／Gate 與單步／兩步的收益和時間。 |
| P3 · 大電路實驗 | 同一個 CLI 與紀錄，在 b18、b19 移轉設定 | 每顆產出已驗證 BENCH、候選／提交紀錄及 checkpoint 曲線。測得同時間的 RAR 單步／兩步及 alternative 類型比較。 |

實作起點是 `SatRarEngine::run()` 每 query 的拓撲資料建立、`FaultContext::buildMiter()` 的全圖路徑，以及 `Rewriter` 的 clone 與兩遍 simplify。正式大電路路徑把拓撲資料移出每 target、每 alternative 的熱路徑，用局部 patch 試算。需要對全圖操作的工作集中在初始化、必要的有界 fallback 及 CEC shortlist／checkpoint。 [SatRarEngine.cpp](../src/rar/SatRarEngine.cpp) · [FaultContext.cpp](../src/analysis/FaultContext.cpp) · [Rewriter.cpp](../src/rar/Rewriter.cpp) · [GraphAnalysis.cpp](../src/analysis/GraphAnalysis.cpp)

CLI 介面提案如下。

```text
rar_optimize --input b17.bench --output b17_optimized.bench
             --alternatives gate --policy lookahead2 --limit-seconds 1800
             --batch1 30 --batch2 16 --width 3 --cec-shortlist 4 --seed 1
```

## 5. 實驗設計與交付

1. **b17 校準。** 記錄原始與獨立 cleanup-only 計數，先跑有界的 greedy RAR。用相同 hard deadline、seed 與 worker 配額，把 `B1=30,100,256` 做 sweep。固定較好的設定後，比較固定批次與局部佇列、greedy 與 lookahead-2。`30×30` 可作重型 lookahead 對照。
2. **b17 比較 RAR alternatives。** 固定 gate-count 計法、scheduler 和時間，分開跑 bounded Wire RAR 與 bounded Gate RAR。再決定是否測 Wire＋Gate 或 SubCircuit。
3. **b18、b19 主實驗。** 各帶入 b17 表現較好的兩個 RAR 設定與 greedy RAR 對照。每個設定以固定 seeds 重複，記錄輸入 hash、程式與 ABC 版本、機器資源與 worker 數。比較 5／10／20／30 分鐘當下的最佳已驗證 gate count，主結果以 30 分鐘為準。
4. **記錄完整時間。** 分開量初始化、索引、Circuit SAT、alternative enumeration、native preview、完整候選建立與序列化、ABC、counterexample replay、輸出。記錄 query 數、timeouts、候選數、CEC 呼叫、峰值記憶體。Cursor 回報 b17 的一次等價案例是 0.16 秒，正式結果以各電路上實際 rewrite 的延遲分布為準。
5. **交付可重現結果。** 每 run 產出最佳已驗證 `.bench`、每輪 candidate TSV、accepted moves、checkpoint timeline、設定與 summary。候選紀錄含 round、parent revision、pin、polarity、move type、redundancy status、預覽與實際 `ΔG`、CEC 狀態、命中／超時時間、是否提交。報告同時列出原始／cleanup／最終 native gate count、DFF 數與兩種基準各自的 reduction。結論限定於實際搜尋到且通過驗證的結果。

## 6. 完成條件

- b17、b18、b19 均從原始 BENCH 的 native graph 開始。初始圖保有原 gate types 及原始 gate count，搜尋、試算與提交都在 native graph 完成。驗證端的 AIGER 副本與 optimizer 的圖及計數隔離。30 分鐘內交付最佳已驗證結果或有原因的明確狀態。
- 每個已提交 move 都能追到當前 native revision 的 alternative、addition／removal、native gain 和兩階段 ABC 結果。輸出重讀後可重現介面、DFF 對應及最後 gate count。
- 日誌能證明每輪使用有界候選搜尋，並指出任何完整電路 fallback、序列化或 graph rebuild 的次數及成本。
- 結果含原始與獨立 cleanup-only 計數，另有同時間的 bounded RAR 單步／兩步和 alternative 類型比較。

## 專案依據

- [FaultContext.cpp](../src/analysis/FaultContext.cpp) 說明 native fault miter 與 `UNSAT` redundancy。
- [RarVerifier.cpp](../src/rar/RarVerifier.cpp) 與 [EquivalenceChecker.cpp](../src/rar/EquivalenceChecker.cpp) 說明既有雙階段驗證及 ABC backend。
- [CommandShell.cpp](../src/app/CommandShell.cpp) 說明單 pin 搜尋與現有輸出入口。

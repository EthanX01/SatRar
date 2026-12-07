# EdaLab 跨裝置與 AI 交接

Windows 和 Mac mini 各保留一份本機 Git checkout，透過現有 GitHub remote `origin` 交換 commits。Codex、Cursor、Antigravity 都從 **EdaLab repo 根目錄**開始並讀取 [AGENTS.md](../AGENTS.md)。同一台電腦輪流使用工具時，可開同一個 checkout，每次由一個工具寫入。平行工作時，每個任務使用自己的 branch、worktree 和 build 目錄。

## Branch 與更新頻率

| 項目 | 何時更新 | 更新方式 |
|---|---|---|
| 本機 branch | 每次開始工作、換裝置或交接 AI 前 | 先看 `git status` 與 HEAD，再 fetch。工作樹乾淨且歷史可快轉時，用 `git pull --ff-only` 或 `git merge --ff-only` 更新。分岔時先檢查雙方 commits，確認整合方式。 |
| `work/<topic>` | 每完成一個可驗證的變更、換裝置前，或有進度的工作日結束時 | Stage 本次任務的檔案，檢查 `git diff --cached`，再 commit。交接前經授權推送該 topic branch。未驗證的工作可保存在 topic branch，交接時標記缺少的檢查。 |
| `satrar-v4` | 每個完整任務通過 review 與適用測試後 | 透過 PR 整合。記錄驗證對應的 commit、實際執行的測試與 ABC 狀態。跑到一半的實驗留在 topic branch。 |
| `AGENTS.md` | 專案限制、入口、驗證要求或共用流程有長期變更時立即更新。每個里程碑複查，有活躍開發時至少每兩週複查一次。 | 把規則與造成變更的實作放在同一個 PR。純規範調整可用獨立 docs commit。規則無變更時，複查無須產生 commit。 |

使用描述任務的 branch 名稱，例如 `work/macos-abc`、`work/b17-scheduling`、`docs/collaboration`。Commit 標題用 `area: verb + object`，例如 `satrar-v2: budget zero-gain lookahead` 或 `docs: define cross-device handoff`。一個 commit 對應一個可理解的變更，正文記錄動機或需要保留的驗證證據。

### 開新任務

在乾淨的 checkout 執行下列命令。若目前有未提交的工作，先辨識檔案歸屬，選擇留在原工作樹、做同一任務的 checkpoint，或以經驗證的 commit 開獨立 worktree。避免把較早的 HEAD 當成含有本機未提交程式碼的基準。

```sh
git status --short --branch
git rev-parse --short HEAD
git fetch --prune origin
git switch satrar-v4
git merge --ff-only origin/satrar-v4
git switch -c work/b17-scheduling
```

兩個工具要同時做不同任務時，在 repo 根目錄從已確認的 `satrar-v4` 建立 worktree，再把新資料夾交給負責該任務的工具。新 worktree 的起點是指定的 commit，原工作樹中未提交的修改留在原處。參考 [Git worktree](https://git-scm.com/docs/git-worktree)。

```sh
git worktree add -b work/macos-abc ../EdaLab-macos-abc satrar-v4
git worktree list
```

### 交接到另一台電腦或 AI 工具

1. 在原裝置核對 `git diff --cached --stat` 和 `git diff --cached`。Commit 時記下分支和 SHA。經授權後用 `git push -u origin work/b17-scheduling` 同步 topic branch。
2. Mac mini 初次使用時，從同一個 GitHub repo clone。已經 clone 的裝置先 `git fetch --prune origin`，第一次用 `git switch --track origin/work/b17-scheduling`，之後切到已有的本機分支並用 `git pull --ff-only`。若分支已分岔，先檢查 `git log --left-right --graph 'HEAD...@{upstream}'`。參考 [Git pull](https://git-scm.com/docs/git-pull)。
3. 核對 `git rev-parse HEAD` 和交接紀錄一致。若前一台仍在跑 benchmark，交接中需標出執行裝置、輸出位置和最後已確認的 checkpoint。另一台從已同步的程式碼繼續工作。
4. 審查工具讀取同一個 commit 或 PR diff，回報問題、證據與可重現的測試。需要修改時，將具體項目交回原作者，或在同基準開另一個專用分支。

首次交接也可以在含有基準 commit 的乾淨 clone 匯入 Git bundle。把 bundle 放到 repo 根目錄或以絕對路徑指定。這個操作建立本機交接分支。後續可透過 GitHub 的 topic branch 同步。參考 [Git bundle](https://git-scm.com/docs/git-bundle)。

```sh
git fetch origin satrar-v4
git bundle verify ./EdaLab-satrar-v2-handoff.bundle
git fetch ./EdaLab-satrar-v2-handoff.bundle refs/heads/work/satrar-v2-handoff:refs/heads/work/satrar-v2-handoff
git switch work/satrar-v2-handoff
```

以下欄位放在 PR 描述、簡短交接訊息或需保存的實驗紀錄中。

```text
任務與責任工具：
Branch / commit / base commit：
變更檔案與範圍：
實際執行的建置及測試命令：
驗證結果（通過、失敗、跳過、逾時）：
實驗輸入與輸出路徑／SHA-256、裝置、ABC 版本、seed、預算：
最後已驗證結果：
下一步與已知阻礙：
```

## AGENTS.md 的寫法

- 根目錄 `AGENTS.md` 集中管理三個工具共用的規則。每條說清楚**適用範圍、必須遵守的條件、可檢查的驗收方式**。用實際的 class、command 與 repo 相對路徑，讓兩台電腦可採用同一份。
- 架構與等價性要求放 `AGENTS.md`。可執行的交接流程放本頁。優化順位放 [optimization roadmap](../satrar-circuit-v2/docs/OPTIMIZATION_ROADMAP.md)。每日實驗結果與臨時任務放結果檔或 PR。
- 要修改規則時，先讀當前版本，保留其他任務的段落。在 commit／PR 說明變更的原因、範圍與驗證方式。工具各自的個人偏好留在各工具的本機設定。

## 本機建置與驗證

追蹤 source、tests、規則、實驗參數和必要的精簡證據。Build 目錄、ABC 執行檔、憑證及途中產物留在本機。大型結果若需交接，使用可取得的 artifact，記錄其路徑與 hash。`*.bench`、`*.aag` 在 checkout 使用 LF，讓兩台電腦可核對 benchmark bytes。

### Windows

使用有 MSVC x64 工具的 Developer PowerShell，並讓 CMake 與 Ninja 可從 PATH 執行。現有工作站的 ABC 預設位於 `satrar-cpp/tools/abc/bin/yosys-abc.exe`。其他 checkout 可指定同一台機器上現成的絕對路徑。執行環境也可用 `SATRAR_ABC_EXE` 指定絕對路徑；它優先於 CMake 設定。

```powershell
$abcPath = (Resolve-Path 'satrar-cpp/tools/abc/bin/yosys-abc.exe').Path
cmake -S satrar-circuit-v2 -B satrar-circuit-v2/build-msvc/release-ninja -G Ninja `
  -DCMAKE_BUILD_TYPE=Release -DSATRAR_BUILD_CADICAL=OFF "-DSATRAR_ABC_EXECUTABLE=$abcPath"
cmake --build satrar-circuit-v2/build-msvc/release-ninja
ctest --test-dir satrar-circuit-v2/build-msvc/release-ninja --output-on-failure
```

驗證涉及 optimizer、CEC 或改寫時，確認 CEC 測試實際執行並通過，再記錄認證結果。

### Mac mini

使用 macOS 的 C++17 工具鏈和 CMake。現有 `EquivalenceChecker` 還缺少非 Windows 版的 ABC subprocess，先用 Mac 執行 gate-native 核心測試，將需要 CEC 的工作交由 Windows 驗證。Native ABC 的驗收列在 roadmap 的第一項。

```sh
cmake -S satrar-circuit-v2 -B satrar-circuit-v2/build-macos \
  -DCMAKE_BUILD_TYPE=Release -DSATRAR_BUILD_CADICAL=OFF
cmake --build satrar-circuit-v2/build-macos
ctest --test-dir satrar-circuit-v2/build-macos --output-on-failure \
  -R '^(test_gate_bcp|test_gate_rules|test_fault_ma|test_rar_anchors|test_exact|test_aag_roundtrip)$'
```

上述 Mac 指令是核心測試範圍。Windows 和 macOS 的 wall-clock 測量各自報告，演算法 A/B 比較在同一台機器、同一工具鏈與 ABC 版本下依序執行。

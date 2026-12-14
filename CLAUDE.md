# 考照名額監控（mvdis-watch）

監控監理服務網考照場次、有名額就通知的 Windows 小工具。目標是 exe 小、背景常駐省資源、好用。功能與規則見 [docs/PLAN.md](docs/PLAN.md)。

## 結構
- `src/core.h`：純邏輯，不呼叫 Windows API：解析網站頁面（場次表、select 選項）、settings.txt 讀寫、場次是否符合條件、查詢節奏、輸出給頁面的 JSON、報名跳轉頁。`tests/core_test.cpp` 測這裡，能放這裡的邏輯就放這裡
- `src/main.cpp`：視窗、系統匣、背景執行緒查詢（WinHTTP）、通知（系統匣氣球、自產 WAV 鈴聲、Discord）、開機啟動、單一執行個體
  - 查詢在背景執行緒（`Worker`），結果用 `Defer` 丟回 UI 執行緒處理；狀態（`g_cfg`、`g_stations`、`g_log`）只在 UI 執行緒動
  - WebView2 只在視窗開著時存在：關視窗＝`HideMain` 收進系統匣並 `StopView`，打開再 `StartView` 重建。所以監控邏輯不能放頁面
  - 頁面訊息一律 `Defer` 後才處理
- `src/ui.html`：介面
  - 要記住的介面偏好放進 settings.txt（例：`wantOnly`）
  - 頁面送設定用 settings.txt 的格式（`settingsText`），C++ 用 `core::LoadSettings` 讀。新增設定要同步改 `Settings`、`SaveSettings`、`LoadSettings`、`SettingsJson` 和頁面的 `fillForm`／`validate`／`settingsText`
  - 照類和監理所清單寫死在頁面（`LICENSES`、`REGIONS`），監理站清單即時向網站查
- 版號在 `res/app.rc`（兩處），介面不顯示
- `tests/fixtures/locations.html`：真實查詢結果頁裁出來的表單＋場次表（2026-12-12，普通重型機車、桃園監理站）
- 資料在 `%LOCALAPPDATA%\MvdisWatch`（設定、WebView2 快取）

## 網站行為（實測過）
- 查詢日期填今天即可：網站自己從最早還能報名的那天開始列
- 有名額的列才有 `preAdd('日期', 'secId', 'divId')`；不需要先有 session，直接 POST `signUp` + `method=preAdd` 就會回那一場的報名表（含驗證碼）
- User-Agent 含 `Headless` 會被無限 302 轉址回首頁：headless Edge 測不了報名跳轉，要測就用 Python 模擬瀏覽器標頭

## 建置與驗證
- 建置 → `out\mvdis-watch.exe`（約 380 KB）；測試 `build.ps1 -Test`（`tests/core_test.cpp`）
- headless 截圖視窗用 `1100,740`。注入的假 `window.chrome.webview`：`postMessage` 收集訊息、`addEventListener` 存下 handler，再丟 `boot`／`state` 訊息
- 實際 exe 不在前景、UI Automation 找不到元素時：再執行一次 exe 把它叫到前面（單一執行個體）
- 測完別留測試設定（例如響鈴關、監控中）

## 慣例
- 介面文字目前只有繁體中文
- 查詢頻率下限（平常 15 秒、08:00 加快 3 秒）在 `core::LoadSettings` 強制，是公開工具對網站的禮貌，別調低

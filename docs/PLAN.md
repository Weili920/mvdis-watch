# mvdis-watch — plan

## v1.0 (2026-12-12)

### What it watches
- One 報考照類 (licence type) and up to 5 test sites (監理站), each picked as 監理所 then 監理站. The
  監理站 list is read from the site for the chosen 照類 (`method=dmvOnChange`) and kept for the run.
- Each check posts the locations form (`method=query`) once per site, with today as the expected
  date: the site lists every session from the first day still open for sign-up to the end of its
  window. With 只查週末及假日場次 on, the site's own weekend/holiday filter is sent too.
- Sites are checked one after another, 1.5 s apart.

### Which sessions count (想要的場次)
- Seats ≥ the minimum (1–99), the date within the optional range (最早／最晚), its weekday among
  those chosen, and its description (the slot line plus the note under it) containing every
  space-separated word of 場次說明要有 (full-width spaces count). Full sessions (額滿) never count.
- Changing these only re-sorts what is already known; it sends no request and alerts nothing.

### Pace
- Every `interval` seconds (default 30, at least 15, at most 3600).
- With 08:00 加快 on, every `burstInterval` seconds (default 3, at least 3, at most 60) from 07:59:00
  to 08:05:00 local time, and the check before 07:59 is shortened to land on 07:59:00.
- After a round where every site failed, the wait is at least 3 s × the number of such rounds in a
  row, up to 30 s.
- The limits are enforced when the settings are read, so editing settings.txt can't go below them.

### Alerts
- A session alerts when it counts and did not count at the previous successful check of its site.
  So it alerts again after filling up and reopening. Pressing 開始監控 forgets what was open, so
  whatever counts at the first check alerts.
- A failed check (no answer, an HTTP error, or a page without the result table, such as
  maintenance) keeps the site's last rows and what was open; when the site comes back only real
  changes alert. The first failure and the recovery go in the log, not every failed round.
- While not watching, checks (立即查詢, or the one the page asks for when it opens) update the list
  silently.
- An alert: a Windows notification from the tray icon (lists each session and its seats), a
  chime (響鈴), the sign-up form of the first new session (自動打開報名頁, the earliest date), a
  Discord message if a webhook is set, and a taskbar flash if the window is open but not in front.
- The log (動態, newest first, the last 100 shown) records when watching started or paused, each
  release with its seats, when a counted session filled up and roughly how long its seats lasted,
  failures and recoveries, and Discord failures.

### Sign-up
- The 報名 buttons and the alert open `%LOCALAPPDATA%\MvdisWatch\signup.html` in the default
  browser: a page that posts the site's sign-up request at once (`/m3-emv-trn/exm/signUp`,
  `method=preAdd`, the session's `secDateStr`/`secId`/`divId`, the 照類, 監理所, 監理站 and today's
  date). The browser lands on that session's form; the user fills it in and sends it. A session
  without the button's arguments opens the locations page instead.

### Window and tray
- The window shows the settings on the left, and on the right the status (監控中 / 已暫停, the pace,
  the last check and a countdown to the next), each site's sessions (全部場次 or 只看符合的,
  remembered), and the log. With no site yet, a three-step guide.
- Closing the window hides it to the tray and closes the WebView2: watching goes on in the app
  alone (a few MB). The first time, a notification says so. The tray icon: click or the
  notification to open the window, right-click for 開啟視窗 / 開始監控 or 暫停監控 / 結束.
- Starting the exe again shows the running copy's window. `--tray` (used by 開機時自動在背景啟動)
  starts without the window.
- 開機時自動在背景啟動 is `HKCU\Software\Microsoft\Windows\CurrentVersion\Run\MvdisWatch`; while it is
  on, each start rewrites it with the exe's current path.
- 監控時不讓電腦睡眠 keeps the system awake (not the screen) while watching.
- The window opens centered at 1100×740 CSS px the first time, then where it was last closed
  (maximized too). The minimum size is 900×580. Browser behavior is off: no F5, Ctrl+F/P or zoom,
  no DevTools, file drops are ignored, and only text fields get a context menu.

### Files
- `%LOCALAPPDATA%\MvdisWatch`: `settings.txt` (the settings, `key=value` lines, read by
  `core::LoadSettings`), `window.bin` (the window's place), `signup.html` (the last sign-up jump),
  and WebView2's cache. Nothing is written next to the exe.

### Page ↔ app messages
- Page to app (strings): `ready`, `cfg:<settings.txt text>`, `run:1|0`, `check`,
  `stations:<照類>,<監理所>`, `signup:<session key>`, `test`, `autostart:1|0`, `site`, `quit`.
- App to page (JSON, field `t`): `boot` (settings, autostart, version), `state` (watching, checking,
  08:00 window, next check time, each site's rows with `want` and `since`, the log), `stations`
  (a 監理所's 監理站 list or an error), `toast` (a short message).
- A session key is `<監理所>-<監理站>|<YYYY-MM-DD>|<slot line>` (`core::Key`).

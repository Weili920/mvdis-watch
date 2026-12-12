# mvdis-watch

A tiny Windows app that watches the driving-test booking page of 監理服務網 (MVDIS, Taiwan's motor
vehicle office site) and tells you the moment a session you want has seats: a sound, a Windows
notification, and that session's sign-up form opened in your browser. The interface is in
Traditional Chinese (考照名額監控).

- **One exe, nothing installed.** About 380 KB, using the WebView2 that ships with Windows 11.
  Closed to the tray it keeps watching in a few MB of memory.
- **It never books for you.** It only reads the public session list. When seats open, it takes
  your browser to that session's sign-up form; you fill in your ID, birthday and the captcha and
  send it yourself.
- **Nothing is sent anywhere else.** The app talks only to `www.mvdis.gov.tw`, and to Discord if
  you give it a webhook.

## Use

1. Download `mvdis-watch.exe` from [Releases](../../releases) and run it.
2. Pick the licence type (報考照類), then a 監理所 and a 監理站 to add a test site. You can watch up
   to five.
3. Set what you want: a date range, weekdays, words the session's description must contain (for
   example 上午 for morning sessions only), and the fewest seats worth telling you about.
4. Press **開始監控**. Closing the window keeps it watching from the tray; right-click the tray
   icon to pause or quit.

When a session you want gets seats, the app rings, shows a notification and opens its sign-up form
(the earliest one, if several open at once). Each session in the list also has a **報名** button
that does the same. The **動態** list keeps when seats opened and how long they lasted.

- **08:00:** new days open every morning at 08:00, so from 07:59 to 08:05 the app checks every
  3 seconds (you can change it, 3 at least). The rest of the time it checks every 30 seconds
  (15 at least).
- **Discord:** to get alerts on your phone, make a webhook in a Discord server you own (Server
  Settings > Integrations > Webhooks > New Webhook > Copy Webhook URL), paste it into the app and
  press **測試通知**.
- **Start with Windows** (開機時自動在背景啟動) starts the app in the tray when you sign in, and it
  resumes watching if it was watching before.
- **Keep awake** (監控時不讓電腦睡眠) stops the computer from going to sleep while it watches, so
  it doesn't miss 08:00.

Windows SmartScreen may warn about an unknown publisher the first time, because the exe isn't
signed. Click "More info", then "Run anyway".

To uninstall, turn off 開機時自動在背景啟動, quit from the tray icon, then delete the exe and the
`%LOCALAPPDATA%\MvdisWatch` folder.

**Requirements:** Windows 10 or 11 (x64) with the
[Microsoft Edge WebView2 Runtime](https://developer.microsoft.com/microsoft-edge/webview2/).
Windows 11 already has it.

## How it works

1. For each test site, the app posts the same form the site's 查詢場次 button sends
   (`/m3-emv-trn/exm/locations`). One request returns every session from the first day still open
   for sign-up to the end of the booking window.
2. It reads the result table: date, description, seats left (or 額滿), and the 報名 button's
   arguments. A page without that table (maintenance, an error page) counts as a failed check, not
   as "no seats", so seats that were already open don't alert again when the site comes back.
3. A session alerts when it newly matches your filters with seats. If it fills up and later opens
   again (someone cancelled), it alerts again.
4. The 報名 button and the alerts open a small local page that posts the site's own sign-up
   request (`/m3-emv-trn/exm/signUp`, `method=preAdd`) in your browser, so you land on that
   session's form.

The checking runs in the app itself, on a worker thread, using WinHTTP. The window is a WebView2
showing [`src/ui.html`](src/ui.html); it exists only while the window is open. The site's pages
are read by [`src/core.h`](src/core.h), tested against a saved page in
[`tests/`](tests/core_test.cpp).

Settings live in `%LOCALAPPDATA%\MvdisWatch\settings.txt` (plain `key=value` lines), the window's
place in `window.bin` there.

## Build

You need Visual Studio 2022 or later, or just the Build Tools, with the
**Desktop development with C++** workload. Then run:

```powershell
powershell -ExecutionPolicy Bypass -File build.ps1        # out\mvdis-watch.exe
powershell -ExecutionPolicy Bypass -File build.ps1 -Test  # tests of src\core.h
```

The script downloads the WebView2 SDK from nuget.org into `third_party\` the first time. The icon
is drawn by `tools\make-icon.ps1`.

## Disclaimer

This project is not affiliated with or endorsed by the Highway Bureau, MOTC, or 監理服務網. It
reads a public page the way a person checking it by hand would, at a pace the app keeps polite on
purpose. Please don't lower those limits or run many copies; if everyone hammers the site at
08:00, it gets slower for everyone, you included.

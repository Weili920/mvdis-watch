// mvdis-watch: watches the 監理服務網 (MVDIS) driving-test booking page and tells the user the moment
// a session they want has seats. It never books anything: it opens that session's sign-up form in
// the user's browser, where they fill it in and send it themselves.
//
// The checking runs here, on a worker thread, not in the page. The window (one WebView2 showing
// src/ui.html, embedded in the exe as resource 2) exists only while it is open: closing it hides it
// to the tray and closes the WebView2, so watching in the background costs a few MB. Reading the
// site's pages, the settings and which sessions the user wants is in core.h.
#define NOMINMAX
#include <windows.h>
#include <dwmapi.h>
#include <mmsystem.h>
#include <shellapi.h>
#include <shlobj.h>
#include <winhttp.h>
#include <wrl.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "WebView2.h"
#include "core.h"

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace {

constexpr wchar_t kAppName[] = L"考照名額監控";
constexpr wchar_t kClass[] = L"MvdisWatch";
constexpr COLORREF kBg = RGB(14, 16, 20);  // the page's background: no white flash while it loads
constexpr int kUiResource = 2;             // res/app.rc
// Client sizes in CSS pixels: on first opening, and the smallest the page lays out well in.
constexpr int kStartW = 1100, kStartH = 740, kMinW = 900, kMinH = 580;
constexpr wchar_t kNeedRuntime[] =
    L"這個程式需要 Microsoft Edge WebView2 Runtime（Windows 11 已內建）。請先安裝，再重新開啟。";

constexpr wchar_t kHost[] = L"www.mvdis.gov.tw";
constexpr wchar_t kPath[] = L"/m3-emv-trn/exm/locations";
constexpr char kSiteUrl[] = "https://www.mvdis.gov.tw/m3-emv-trn/exm/locations";
constexpr char kSignUpUrl[] = "https://www.mvdis.gov.tw/m3-emv-trn/exm/signUp";
constexpr wchar_t kUa[] =
    L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0 Safari/537.36";
constexpr wchar_t kFormHeaders[] =
    L"Content-Type: application/x-www-form-urlencoded\r\n"
    L"Referer: https://www.mvdis.gov.tw/m3-emv-trn/exm/locations\r\n"
    L"Accept-Language: zh-TW,zh;q=0.9\r\n";
constexpr DWORD kStationGapMs = 1500;  // between the stations of one round

constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValue[] = L"MvdisWatch";

constexpr UINT WM_APP_RUN = WM_APP + 1;   // lParam: a std::function<void()>* to run on the UI thread
constexpr UINT WM_APP_TRAY = WM_APP + 2;  // the tray icon's events
constexpr UINT WM_APP_SHOW = WM_APP + 3;  // another copy was started: show this one instead
constexpr UINT kTrayId = 1;
enum : UINT { kMenuOpen = 1, kMenuToggle, kMenuQuit };

HWND g_hwnd = nullptr;
HICON g_iconBig = nullptr, g_iconSmall = nullptr;
NOTIFYICONDATAW g_nid{};
std::wstring g_dir;  // DataDir()
bool g_showMax = false;  // the first ShowMain maximizes: it was maximized when last closed

ComPtr<ICoreWebView2Environment> g_env;
ComPtr<ICoreWebView2Controller> g_ctl;
ComPtr<ICoreWebView2> g_view;
unsigned g_viewGen = 0;     // bumped by StopView, so a WebView2 still being made is dropped
bool g_viewPending = false;

void Fatal(const wchar_t* msg) { MessageBoxW(g_hwnd, msg, kAppName, MB_ICONERROR); }

int Scale(int css, UINT dpi) { return MulDiv(css, dpi, 96); }

std::wstring Wide(std::string_view s) {
  const int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  std::wstring w(len, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), len);
  return w;
}

std::string Utf8(std::wstring_view w) {
  const int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string s(len, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), len, nullptr, nullptr);
  return s;
}

long long NowMs() {  // ms since 1970, as the page's Date.now()
  FILETIME ft;
  GetSystemTimeAsFileTime(&ft);
  const ULARGE_INTEGER u{{ft.dwLowDateTime, ft.dwHighDateTime}};
  return (long long)(u.QuadPart / 10000) - 11644473600000LL;
}

core::Date Today() {
  SYSTEMTIME t;
  GetLocalTime(&t);
  return {t.wYear, t.wMonth, t.wDay};
}

int SecondsOfDay() {
  SYSTEMTIME t;
  GetLocalTime(&t);
  return t.wHour * 3600 + t.wMinute * 60 + t.wSecond;
}

// Runs `f` on the UI thread: from a worker, or after the WebView2 event that asked for it returns.
void Defer(std::function<void()> f) {
  auto* p = new std::function<void()>(std::move(f));
  if (!PostMessageW(g_hwnd, WM_APP_RUN, 0, reinterpret_cast<LPARAM>(p))) delete p;
}

// ---------- files ----------
// %LOCALAPPDATA%\MvdisWatch: settings.txt, window.bin, signup.html and WebView2's cache, away from
// the exe so it can sit anywhere on its own. Empty if Windows can't say (nothing is remembered).
std::wstring DataDir() {
  PWSTR base = nullptr;
  std::wstring dir;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &base))) dir = std::wstring(base) + L"\\MvdisWatch";
  CoTaskMemFree(base);
  return dir;
}

// The whole file, or empty if it can't be read.
std::string ReadAll(const std::wstring& path) {
  HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return {};
  std::string s;
  LARGE_INTEGER size;
  if (GetFileSizeEx(f, &size) && size.QuadPart < (1 << 24)) {
    s.resize((size_t)size.QuadPart);
    DWORD got = 0;
    if (!ReadFile(f, s.data(), (DWORD)s.size(), &got, nullptr) || got != s.size()) s.clear();
  }
  CloseHandle(f);
  return s;
}

// Writes through a temporary file, so the old file stays whole if this fails halfway.
bool WriteAll(const std::wstring& path, const void* data, size_t n) {
  const std::wstring tmp = path + L".tmp";
  HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return false;
  DWORD put = 0;
  const bool ok = WriteFile(f, data, (DWORD)n, &put, nullptr) && put == n;
  CloseHandle(f);
  if (ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
  DeleteFileW(tmp.c_str());
  return false;
}

bool SaveData(const wchar_t* name, const void* data, size_t n) {
  if (g_dir.empty()) return false;
  CreateDirectoryW(g_dir.c_str(), nullptr);
  return WriteAll(g_dir + L"\\" + name, data, n);
}

// "1.0.0", from the exe's version resource (res/app.rc).
std::string AppVersion() {
  wchar_t exe[MAX_PATH];
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  const DWORD size = GetFileVersionInfoSizeW(exe, nullptr);
  std::vector<char> buf(size);
  VS_FIXEDFILEINFO* fi = nullptr;
  UINT len = 0;
  if (!size || !GetFileVersionInfoW(exe, 0, size, buf.data()) ||
      !VerQueryValueW(buf.data(), L"\\", reinterpret_cast<void**>(&fi), &len) || !fi)
    return "?";
  return std::to_string(HIWORD(fi->dwFileVersionMS)) + "." + std::to_string(LOWORD(fi->dwFileVersionMS)) + "." +
         std::to_string(HIWORD(fi->dwFileVersionLS));
}

// ---------- HTTP (WinHTTP) ----------
struct Resp {
  DWORD status = 0;  // 0: no answer, see error
  DWORD error = 0;
  std::string body;
};

class Http {
 public:
  Http() {
    s_ = WinHttpOpen(kUa, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (s_) {
      WinHttpSetTimeouts(s_, 10000, 10000, 15000, 20000);
      DWORD dec = WINHTTP_DECOMPRESSION_FLAG_ALL;
      WinHttpSetOption(s_, WINHTTP_OPTION_DECOMPRESSION, &dec, sizeof dec);
    }
  }
  ~Http() {
    if (s_) WinHttpCloseHandle(s_);
  }
  Http(const Http&) = delete;
  Http& operator=(const Http&) = delete;

  // A POST over HTTPS. Cookies the server sets are sent back on this object's later requests.
  Resp Post(const std::wstring& host, INTERNET_PORT port, const std::wstring& path, const wchar_t* headers,
            const std::string& body) const {
    Resp r;
    HINTERNET c = s_ ? WinHttpConnect(s_, host.c_str(), port, 0) : nullptr;
    HINTERNET q = c ? WinHttpOpenRequest(c, L"POST", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                         WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                    : nullptr;
    if (q && WinHttpSendRequest(q, headers, (DWORD)-1L, const_cast<char*>(body.data()), (DWORD)body.size(),
                                (DWORD)body.size(), 0) &&
        WinHttpReceiveResponse(q, nullptr)) {
      DWORD size = sizeof r.status;
      WinHttpQueryHeaders(q, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                          &r.status, &size, WINHTTP_NO_HEADER_INDEX);
      for (DWORD n = 0; WinHttpQueryDataAvailable(q, &n) && n > 0;) {
        const size_t at = r.body.size();
        r.body.resize(at + n);
        DWORD got = 0;
        if (!WinHttpReadData(q, r.body.data() + at, n, &got)) {
          r.body.resize(at);
          break;
        }
        r.body.resize(at + got);
      }
    } else {
      r.error = GetLastError();
    }
    if (q) WinHttpCloseHandle(q);
    if (c) WinHttpCloseHandle(c);
    return r;
  }

 private:
  HINTERNET s_ = nullptr;
};

std::string NetError(const Resp& r) {
  if (r.status) return "網站回應 HTTP " + std::to_string(r.status);
  switch (r.error) {
    case ERROR_WINHTTP_TIMEOUT: return "連線逾時";
    case ERROR_WINHTTP_NAME_NOT_RESOLVED: return "找不到網站，網路可能斷了";
    case ERROR_WINHTTP_CANNOT_CONNECT:
    case ERROR_WINHTTP_CONNECTION_ERROR: return "連不上網站";
    case ERROR_WINHTTP_SECURE_FAILURE: return "安全連線失敗";
  }
  return "連線失敗（錯誤 " + std::to_string(r.error) + "）";
}

std::string FormEncode(std::string_view v) {
  static const char hex[] = "0123456789ABCDEF";
  std::string o;
  for (const char ch : v) {
    const unsigned char c = (unsigned char)ch;
    if ((c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'z') || c == '-' || c == '_' || c == '.') {
      o += (char)c;
    } else {
      o += '%';
      o += hex[c >> 4];
      o += hex[c & 15];
    }
  }
  return o;
}

// The locations page's form, as its own buttons send it: method "query" lists a station's sessions
// from today on (the site starts at the first day still open for sign-up), "dmvOnChange" lists the
// stations of a 監理所 (in the dmvNo select).
Resp PostLocations(const Http& http, const char* method, const std::string& license, bool weekendOnly,
                   const std::string& lv1, const std::string& dmv) {
  std::string body = "method=" + FormEncode(method) + "&secDateStr=&secId=&divId=&licenseTypeCode=" +
                     FormEncode(license) + "&expectExamDateStr=" + core::Roc(Today());
  if (weekendOnly) body += "&onlyWeekend=true";
  body += "&_onlyWeekend=on&dmvNoLv1=" + FormEncode(lv1) + "&dmvNo=" + FormEncode(dmv);
  return http.Post(kHost, INTERNET_DEFAULT_HTTPS_PORT, kPath, kFormHeaders, body);
}

// ---------- the worker ----------
// What the UI thread hands the worker. Never freed: the worker is still waiting in it when the
// process ends.
struct Shared {
  std::mutex mu;
  std::condition_variable cv;
  core::Settings cfg;
  unsigned round = 0;  // bumped to start a round now
  bool once = false;   // one round even when not watching (to show the sessions)
};

Shared& S() {
  static Shared* s = new Shared;
  return *s;
}

bool g_checking = false;  // a round is under way
bool g_burst = false;     // in the 08:00 window
long long g_next = 0;     // when the next round starts (ms since 1970); 0 when not watching

void OnResult(const core::Station& st, const core::Settings& asked, core::Page p, long long t);
void Push();

// Checks every station, one after another, then waits for the next round: core::NextDelay's
// seconds, longer after rounds where every station failed, or until Share asks for one now.
void Worker() {
  Http http;
  int failed = 0;  // rounds in a row where every station failed
  Shared& sh = S();
  std::unique_lock lk(sh.mu);
  for (;;) {
    sh.cv.wait(lk, [&] { return (sh.cfg.running || sh.once) && !sh.cfg.stations.empty(); });
    sh.once = false;
    const core::Settings c = sh.cfg;
    const unsigned round = sh.round;
    lk.unlock();

    Defer([] {
      g_checking = true;
      Push();
    });
    bool anyOk = false;
    for (size_t i = 0; i < c.stations.size(); i++) {
      if (i) Sleep(kStationGapMs);
      const core::Station st = c.stations[i];
      const Resp r = PostLocations(http, "query", c.license, c.weekendOnly, st.lv1, st.dmv);
      core::Page p;
      if (r.status == 200)
        p = core::ParseSessions(r.body);
      else
        p.error = NetError(r);
      anyOk |= p.ok;
      Defer([st, c, p = std::move(p), t = NowMs()]() mutable { OnResult(st, c, std::move(p), t); });
    }
    failed = anyOk ? 0 : failed + 1;
    int delay = core::NextDelay(SecondsOfDay(), c);
    if (failed) delay = std::max(delay, std::min(30, 3 * failed));
    const long long next = c.running ? NowMs() + delay * 1000LL : 0;
    const bool burst = c.running && core::InBurst(SecondsOfDay(), c);
    Defer([next, burst] {
      g_checking = false;
      g_next = next;
      g_burst = burst;
      Push();
    });

    lk.lock();
    if (c.running) sh.cv.wait_for(lk, std::chrono::seconds(delay), [&] { return sh.round != round; });
  }
}

// ---------- state (UI thread) ----------
core::Settings g_cfg;

struct OpenSeat {     // a wanted session with seats
  long long since;    // when it was first seen with them
  std::string label;  // "1/11（一） 上午場次, 組別 12"
};

struct StationState {
  core::Station st;
  bool checked = false, ok = false;
  std::string error;   // the last check's, when !ok
  long long time = 0;  // the last check
  std::vector<core::Session> rows;
  std::map<std::string, OpenSeat> open;  // by core::Key
};
std::vector<StationState> g_stations;  // in g_cfg.stations' order

struct LogLine {
  long long t;
  const char* kind;  // "open", "gone", "err", "info"
  std::string text;
};
std::deque<LogLine> g_log;  // newest first

std::map<std::string, std::vector<core::Option>> g_dmvCache;  // "license,lv1" -> its stations

void Log(const char* kind, std::string text) {
  g_log.push_front({NowMs(), kind, std::move(text)});
  if (g_log.size() > 200) g_log.pop_back();
}

void SaveCfg() {
  const std::string s = core::SaveSettings(g_cfg);
  SaveData(L"settings.txt", s.data(), s.size());
}

// Gives the worker the settings; `restart` starts a round now if watching, `once` even if not.
void Share(bool restart, bool once) {
  Shared& sh = S();
  {
    std::lock_guard lk(sh.mu);
    sh.cfg = g_cfg;
    if (restart || once) sh.round++;
    if (once) sh.once = true;
  }
  sh.cv.notify_all();
}

void ApplyAwake() {
  SetThreadExecutionState(ES_CONTINUOUS | (g_cfg.running && g_cfg.awake ? ES_SYSTEM_REQUIRED : 0));
}

// Makes g_stations follow g_cfg.stations, keeping what is known of each unless `reset`.
void SyncStations(bool reset) {
  std::vector<StationState> next;
  for (const auto& st : g_cfg.stations) {
    auto it = std::find_if(g_stations.begin(), g_stations.end(), [&](const StationState& s) { return s.st == st; });
    if (it != g_stations.end() && !reset) {
      next.push_back(std::move(*it));
      next.back().st = st;
    } else {
      next.push_back({st});
    }
  }
  g_stations = std::move(next);
}

// Brings s.open up to date with s.rows. With `fresh`, it gets the sessions that just got seats,
// and the ones that just lost theirs go in the log; without it the update is silent (for a change
// of settings, or a check while not watching).
void Diff(StationState& s, long long t, std::vector<const core::Session*>* fresh) {
  std::map<std::string, OpenSeat> now;
  for (const auto& r : s.rows) {
    if (!core::Wanted(r, g_cfg)) continue;
    std::string k = core::Key(s.st, r);
    if (auto it = s.open.find(k); it != s.open.end()) {
      now.emplace(std::move(k), it->second);
    } else {
      now.emplace(std::move(k), OpenSeat{t, core::DayLabel(r.date) + " " + r.slot});
      if (fresh) fresh->push_back(&r);
    }
  }
  if (fresh) {
    for (const auto& [k, o] : s.open) {
      if (now.count(k)) continue;
      const auto r = std::find_if(s.rows.begin(), s.rows.end(), [&](const core::Session& x) { return core::Key(s.st, x) == k; });
      if (r != s.rows.end() && r->seats < 0)
        Log("gone", core::ShortName(s.st.name) + " " + o.label + " 已額滿（名額維持了約 " + core::Duration(t - o.since) + "）");
    }
  }
  s.open = std::move(now);
}

// ---------- telling the user ----------
void Toast(const std::string& text);

void Notify(const wchar_t* title, const std::wstring& text) {
  NOTIFYICONDATAW n = g_nid;
  n.uFlags = NIF_INFO;
  wcsncpy_s(n.szInfoTitle, title, _TRUNCATE);
  wcsncpy_s(n.szInfo, text.c_str(), _TRUNCATE);
  n.dwInfoFlags = NIIF_USER | NIIF_LARGE_ICON | NIIF_NOSOUND;  // the chime is ours
  n.hBalloonIcon = g_iconBig;
  Shell_NotifyIconW(NIM_MODIFY, &n);
}

// A rising two-note chime, three times (about 2 s), as a WAV for PlaySound.
const std::string& ChimeWav() {
  static const std::string wav = [] {
    constexpr int rate = 22050;
    constexpr double tau = 6.283185307179586;
    std::vector<short> pcm;
    auto note = [&](double hz, double secs) {
      const int n = (int)(rate * secs);
      for (int i = 0; i < n; i++) {
        const double t = (double)i / rate;
        const double env = std::min(1.0, t / 0.004) * std::exp(-t * 8.0);
        const double v = (std::sin(tau * hz * t) + 0.3 * std::sin(2 * tau * hz * t)) / 1.3;
        pcm.push_back((short)(v * env * 0.6 * 32767));
      }
    };
    for (int k = 0; k < 3; k++) {
      note(1318.5, 0.16);  // E6
      note(1760.0, 0.36);  // A6
      pcm.insert(pcm.end(), (size_t)(rate / 8), (short)0);
    }
    std::string w;
    auto u32 = [&](unsigned v) { w.append(reinterpret_cast<const char*>(&v), 4); };
    auto u16 = [&](unsigned short v) { w.append(reinterpret_cast<const char*>(&v), 2); };
    const unsigned bytes = (unsigned)(pcm.size() * 2);
    w += "RIFF";
    u32(36 + bytes);
    w += "WAVEfmt ";
    u32(16);
    u16(1);  // PCM
    u16(1);  // mono
    u32(rate);
    u32(rate * 2);
    u16(2);
    u16(16);
    w += "data";
    u32(bytes);
    w.append(reinterpret_cast<const char*>(pcm.data()), bytes);
    return w;
  }();
  return wav;
}

void Chime() { PlaySoundA(ChimeWav().data(), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT); }

void Open(const std::wstring& target) { ShellExecuteW(nullptr, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL); }

// Opens the session's sign-up form in the user's browser (a page in g_dir that posts what the
// site's own 報名 button would), or the locations page when that can't be done.
void OpenSignUp(const core::Station& st, const core::Session& s) {
  if (!s.secDate.empty()) {
    const std::string page = core::SignUpPage(kSignUpUrl, g_cfg.license, st, s, core::Roc(Today()));
    if (SaveData(L"signup.html", page.data(), page.size())) {
      Open(g_dir + L"\\signup.html");
      return;
    }
  }
  Open(Wide(kSiteUrl));
}

// Posts `text` to a Discord webhook, on its own thread. A test reports back in the page; a real
// alert only logs a failure.
void PostDiscord(const std::string& url, std::string text, bool test) {
  if (text.size() > 1900) {  // Discord takes 2000 characters; cut on a UTF-8 boundary
    size_t n = 1900;
    while (n && ((unsigned char)text[n] & 0xC0) == 0x80) n--;
    text.resize(n);
  }
  std::thread([url, text, test] {
    const std::wstring w = Wide(url);
    wchar_t host[256] = {}, path[2048] = {}, extra[1024] = {};
    URL_COMPONENTS u{sizeof u};
    u.lpszHostName = host;
    u.dwHostNameLength = 256;
    u.lpszUrlPath = path;
    u.dwUrlPathLength = 2048;
    u.lpszExtraInfo = extra;
    u.dwExtraInfoLength = 1024;
    std::string err;
    if (!WinHttpCrackUrl(w.c_str(), 0, 0, &u) || u.nScheme != INTERNET_SCHEME_HTTPS) {
      err = "webhook 網址不對";
    } else {
      std::string body = "{\"content\":";
      core::Json(body, text);
      body += '}';
      const Http http;
      const Resp r = http.Post(host, u.nPort, std::wstring(path) + extra, L"Content-Type: application/json\r\n", body);
      if (r.status == 401 || r.status == 404)
        err = "找不到這個 webhook（網址錯了或已被刪除）";
      else if (r.status < 200 || r.status >= 300)
        err = NetError(r);
    }
    Defer([err, test] {
      if (test) {
        Toast(err.empty() ? "已送出 Discord 測試訊息" : "Discord 推播失敗：" + err);
      } else if (!err.empty()) {
        Log("err", "Discord 推播失敗：" + err);
        Push();
      }
    });
  }).detach();
}

// New seats: the tray notification, the chime, the sign-up form, Discord.
void Alert(const StationState& s, const std::vector<const core::Session*>& fresh) {
  const std::string name = core::ShortName(s.st.name);
  std::string text, discord = "**考照名額釋出**";
  for (const auto* r : fresh) {
    const std::string what = name + " " + core::DayLabel(r->date) + " " + r->slot;
    const std::string seats = std::to_string(r->seats);
    Log("open", what + " 釋出 " + seats + " 個名額");
    if (!text.empty()) text += '\n';
    text += what + " · " + seats + " 名";
    discord += "\n" + what + " — 可報名 **" + seats + "** 人";
  }
  Notify(L"有名額了！", Wide(text));
  if (g_cfg.sound) Chime();
  if (g_cfg.autoOpen) OpenSignUp(s.st, *fresh.front());
  if (!g_cfg.webhook.empty()) PostDiscord(g_cfg.webhook, discord + "\n" + kSiteUrl, false);
  if (IsWindowVisible(g_hwnd) && GetForegroundWindow() != g_hwnd) {
    FLASHWINFO f{sizeof f, g_hwnd, FLASHW_TRAY | FLASHW_TIMERNOFG, 0, 0};
    FlashWindowEx(&f);
  }
}

void OnResult(const core::Station& st, const core::Settings& asked, core::Page p, long long t) {
  if (asked.license != g_cfg.license || asked.weekendOnly != g_cfg.weekendOnly) return;  // asked for something else
  const auto it = std::find_if(g_stations.begin(), g_stations.end(), [&](const StationState& s) { return s.st == st; });
  if (it == g_stations.end()) return;  // removed meanwhile
  StationState& s = *it;
  const std::string name = core::ShortName(s.st.name);
  if (!p.ok) {  // keep the rows and s.open: when it comes back, what was open is no news
    if (s.ok || !s.checked) Log("err", name + " 查詢失敗：" + p.error);
    s.checked = true;
    s.ok = false;
    s.error = p.error;
    s.time = t;
    Push();
    return;
  }
  if (s.checked && !s.ok) Log("info", name + " 恢復正常");
  s.checked = true;
  s.ok = true;
  s.error.clear();
  s.time = t;
  s.rows = std::move(p.rows);
  std::vector<const core::Session*> fresh;
  Diff(s, t, g_cfg.running ? &fresh : nullptr);
  if (!fresh.empty()) Alert(s, fresh);
  Push();
}

// ---------- tray ----------
std::wstring TrayTipText() {
  if (!g_cfg.running) return L"考照名額監控 · 已暫停";
  return g_burst ? L"考照名額監控 · 監控中（08:00 加快）" : L"考照名額監控 · 監控中";
}

void TrayAdd() {
  g_nid = {sizeof g_nid};
  g_nid.hWnd = g_hwnd;
  g_nid.uID = kTrayId;
  g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
  g_nid.uCallbackMessage = WM_APP_TRAY;
  g_nid.hIcon = g_iconSmall;
  wcsncpy_s(g_nid.szTip, TrayTipText().c_str(), _TRUNCATE);
  Shell_NotifyIconW(NIM_ADD, &g_nid);
  g_nid.uVersion = NOTIFYICON_VERSION_4;
  Shell_NotifyIconW(NIM_SETVERSION, &g_nid);
}

void TrayUpdate() {
  const std::wstring tip = TrayTipText();
  if (tip == g_nid.szTip) return;
  wcsncpy_s(g_nid.szTip, tip.c_str(), _TRUNCATE);
  g_nid.uFlags = NIF_TIP | NIF_SHOWTIP;
  Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}

// ---------- the page ----------
void PostJson(const std::string& json) {
  if (g_view) g_view->PostWebMessageAsJson(Wide(json).c_str());
}

void Toast(const std::string& text) {
  std::string o = "{\"t\":\"toast\",\"text\":";
  core::Json(o, text);
  PostJson(o + '}');
}

bool Autostart() {
  return RegGetValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
}

// Starts this exe, in the tray, when the user signs in to Windows.
bool SetAutostart(bool on) {
  if (!on) {
    const LSTATUS s = RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunValue);
    return s == ERROR_SUCCESS || s == ERROR_FILE_NOT_FOUND;
  }
  wchar_t exe[MAX_PATH];
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  const std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --tray";
  return RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, REG_SZ, cmd.c_str(),
                         (DWORD)((cmd.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

void SendBoot() {
  PostJson("{\"t\":\"boot\",\"cfg\":" + core::SettingsJson(g_cfg) + ",\"autostart\":" + (Autostart() ? "true" : "false") +
           ",\"version\":\"" + AppVersion() + "\"}");
}

// Everything the page shows besides the settings.
std::string StateJson() {
  auto flag = [](bool v) { return v ? "true" : "false"; };
  std::string o = std::string("{\"t\":\"state\",\"running\":") + flag(g_cfg.running) + ",\"checking\":" + flag(g_checking) +
                  ",\"burst\":" + flag(g_burst) + ",\"next\":" + std::to_string(g_next) + ",\"stations\":[";
  for (size_t i = 0; i < g_stations.size(); i++) {
    const StationState& s = g_stations[i];
    o += i ? ",{\"lv1\":" : "{\"lv1\":";
    core::Json(o, s.st.lv1);
    o += ",\"dmv\":";
    core::Json(o, s.st.dmv);
    o += ",\"name\":";
    core::Json(o, s.st.name);
    o += std::string(",\"checked\":") + flag(s.checked) + ",\"ok\":" + flag(s.ok) + ",\"error\":";
    core::Json(o, s.error);
    o += ",\"time\":" + std::to_string(s.time) + ",\"rows\":[";
    for (size_t j = 0; j < s.rows.size(); j++) {
      const core::Session& r = s.rows[j];
      const std::string key = core::Key(s.st, r);
      const auto open = s.open.find(key);
      o += j ? ",{\"key\":" : "{\"key\":";
      core::Json(o, key);
      o += ",\"date\":\"" + core::Iso(r.date) + "\",\"wd\":" + std::to_string(core::Weekday(r.date)) + ",\"slot\":";
      core::Json(o, r.slot);
      o += ",\"note\":";
      core::Json(o, r.note);
      o += ",\"seats\":" + std::to_string(r.seats) + ",\"want\":" + flag(core::Wanted(r, g_cfg)) +
           ",\"since\":" + std::to_string(open != s.open.end() ? open->second.since : 0) + ",\"sign\":" + flag(!r.secDate.empty()) + '}';
    }
    o += "]}";
  }
  o += "],\"log\":[";
  for (size_t i = 0; i < g_log.size() && i < 100; i++) {
    o += i ? ",{\"t\":" : "{\"t\":";
    o += std::to_string(g_log[i].t) + ",\"k\":\"" + g_log[i].kind + "\",\"text\":";
    core::Json(o, g_log[i].text);
    o += '}';
  }
  return o + "]}";
}

void Push() {
  TrayUpdate();
  if (g_view) PostJson(StateJson());
}

void SetRunning(bool on) {
  if (on && g_cfg.stations.empty()) return;
  if (on == g_cfg.running) return;
  g_cfg.running = on;
  SaveCfg();
  if (on) {
    for (auto& s : g_stations) s.open.clear();  // what has seats now is news again
  } else {
    g_next = 0;
    g_burst = false;
  }
  Log("info", on ? "開始監控" : "暫停監控");
  Share(true, false);
  ApplyAwake();
  Push();
}

// The page's settings (in settings.txt's form). Only a change of what is asked (照類, stations,
// pace) starts a round; the filters only change which sessions count.
void ApplyCfg(const std::string& text) {
  core::Settings n = core::LoadSettings(text);
  n.running = g_cfg.running && !n.stations.empty();
  n.trayTipShown = g_cfg.trayTipShown;
  const bool reset = n.license != g_cfg.license || n.weekendOnly != g_cfg.weekendOnly;
  bool added = false;
  for (const auto& st : n.stations)
    added |= std::find(g_cfg.stations.begin(), g_cfg.stations.end(), st) == g_cfg.stations.end();
  const bool restart = reset || n.stations != g_cfg.stations || n.interval != g_cfg.interval || n.burst != g_cfg.burst ||
                       n.burstInterval != g_cfg.burstInterval;
  g_cfg = std::move(n);
  SaveCfg();
  SyncStations(reset);
  const long long t = NowMs();
  for (auto& s : g_stations) Diff(s, t, nullptr);
  Share(restart, (reset || added) && !g_cfg.running);
  ApplyAwake();
  Push();
}

void SendStations(const std::string& license, const std::string& lv1, const std::vector<core::Option>& opts,
                  const std::string& err) {
  std::string o = "{\"t\":\"stations\",\"license\":";
  core::Json(o, license);
  o += ",\"lv1\":";
  core::Json(o, lv1);
  o += ",\"error\":";
  core::Json(o, err);
  o += ",\"list\":[";
  for (size_t i = 0; i < opts.size(); i++) {
    o += i ? ",[" : "[";
    core::Json(o, opts[i].value);
    o += ',';
    core::Json(o, opts[i].text);
    o += ']';
  }
  PostJson(o + "]}");
}

// "license,lv1": the stations of that 監理所 that offer that 照類.
void FetchStations(const std::string& arg) {
  const size_t c = arg.find(',');
  const std::string license = arg.substr(0, c), lv1 = c == std::string::npos ? "" : arg.substr(c + 1);
  if (!core::IsLicense(license) || !core::IsCode(lv1)) return;
  const std::string key = license + "," + lv1;
  if (const auto it = g_dmvCache.find(key); it != g_dmvCache.end()) {
    SendStations(license, lv1, it->second, "");
    return;
  }
  std::thread([license, lv1, key] {
    const Http http;
    const Resp r = PostLocations(http, "dmvOnChange", license, false, lv1, "");
    std::vector<core::Option> opts;
    std::string err;
    if (r.status != 200)
      err = NetError(r);
    else if ((opts = core::ParseOptions(r.body, "dmvNo")).empty())
      err = "讀不到監理站清單";
    Defer([=] {
      if (err.empty()) g_dmvCache[key] = opts;
      SendStations(license, lv1, opts, err);
    });
  }).detach();
}

// The page's 報名 button: the session by its core::Key.
void SignUpByKey(const std::string& key) {
  for (const auto& s : g_stations)
    for (const auto& r : s.rows)
      if (core::Key(s.st, r) == key) return OpenSignUp(s.st, r);
  Open(Wide(kSiteUrl));
}

void TestAlert() {
  Notify(L"測試通知", L"有名額時會像這樣通知你。");
  if (g_cfg.sound) Chime();
  if (!g_cfg.webhook.empty())
    PostDiscord(g_cfg.webhook, "考照名額監控：測試訊息。有名額時會在這裡通知你。", true);
  else
    Toast("已送出測試通知");
}

// Messages from the page (src/ui.html), handled after the WebView2 event returns.
void OnPage(const std::string& m) {
  if (m == "ready") {
    SendBoot();
    Push();
  } else if (m.starts_with("cfg:")) {
    ApplyCfg(m.substr(4));
  } else if (m == "run:1" || m == "run:0") {
    SetRunning(m[4] == '1');
  } else if (m == "check") {
    Share(true, true);
  } else if (m.starts_with("stations:")) {
    FetchStations(m.substr(9));
  } else if (m.starts_with("signup:")) {
    SignUpByKey(m.substr(7));
  } else if (m == "test") {
    TestAlert();
  } else if (m == "autostart:1" || m == "autostart:0") {
    if (!SetAutostart(m.back() == '1')) Toast("無法變更開機自動啟動");
    SendBoot();
  } else if (m == "site") {
    Open(Wide(kSiteUrl));
  } else if (m == "quit") {
    DestroyWindow(g_hwnd);
  }
}

HRESULT OnPageMessage(ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* e) {
  LPWSTR raw = nullptr;
  if (FAILED(e->TryGetWebMessageAsString(&raw)) || !raw) return S_OK;
  std::string m = Utf8(raw);
  CoTaskMemFree(raw);
  Defer([m = std::move(m)] { OnPage(m); });
  return S_OK;
}

// Only text fields get a context menu (cut, copy, paste); a right click elsewhere does nothing,
// as in a native app.
HRESULT OnContextMenu(ICoreWebView2*, ICoreWebView2ContextMenuRequestedEventArgs* e) {
  ComPtr<ICoreWebView2ContextMenuTarget> target;
  BOOL editable = FALSE;
  if (SUCCEEDED(e->get_ContextMenuTarget(&target))) target->get_IsEditable(&editable);
  if (!editable) e->put_Handled(TRUE);
  return S_OK;
}

// The page, decoded from the UTF-8 resource.
std::wstring LoadUi() {
  HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(kUiResource), RT_RCDATA);
  HGLOBAL mem = res ? LoadResource(nullptr, res) : nullptr;
  const char* p = mem ? static_cast<const char*>(LockResource(mem)) : nullptr;
  if (!p) return {};
  int n = (int)SizeofResource(nullptr, res);
  if (n >= 3 && std::memcmp(p, "\xEF\xBB\xBF", 3) == 0) {
    p += 3;
    n -= 3;
  }
  return Wide(std::string_view(p, n));
}

void OnController(HRESULT hr, ICoreWebView2Controller* raw) {
  if (SUCCEEDED(hr) && raw) {
    g_ctl = raw;
    g_ctl->get_CoreWebView2(&g_view);
  }
  if (!g_view) {
    Fatal(L"WebView2 無法啟動。");
    DestroyWindow(g_hwnd);
    return;
  }
  ComPtr<ICoreWebView2Controller2> c2;
  if (SUCCEEDED(g_ctl.As(&c2))) c2->put_DefaultBackgroundColor({255, GetRValue(kBg), GetGValue(kBg), GetBValue(kBg)});
  ComPtr<ICoreWebView2Controller4> c4;
  if (SUCCEEDED(g_ctl.As(&c4))) c4->put_AllowExternalDrop(FALSE);  // a dropped file would replace the page

  ComPtr<ICoreWebView2Settings> s;
  if (SUCCEEDED(g_view->get_Settings(&s))) {
    s->put_AreDevToolsEnabled(FALSE);
    s->put_IsStatusBarEnabled(FALSE);
    s->put_IsZoomControlEnabled(FALSE);
    ComPtr<ICoreWebView2Settings3> s3;  // no F5, Ctrl+F, Ctrl+P...; copy and paste still work
    if (SUCCEEDED(s.As(&s3))) s3->put_AreBrowserAcceleratorKeysEnabled(FALSE);
  }
  ComPtr<ICoreWebView2_11> v11;
  EventRegistrationToken token;
  if (SUCCEEDED(g_view.As(&v11)))
    v11->add_ContextMenuRequested(Callback<ICoreWebView2ContextMenuRequestedEventHandler>(OnContextMenu).Get(), &token);
  g_view->add_WebMessageReceived(Callback<ICoreWebView2WebMessageReceivedEventHandler>(OnPageMessage).Get(), &token);

  RECT rc;
  GetClientRect(g_hwnd, &rc);
  g_ctl->put_Bounds(rc);
  g_view->NavigateToString(LoadUi().c_str());
  g_ctl->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
}

void NoRuntime() {
  Fatal(kNeedRuntime);
  DestroyWindow(g_hwnd);
}

// Makes the WebView2 (environment, then controller) unless it is there or on its way.
void StartView() {
  if (g_ctl || g_viewPending) return;
  g_viewPending = true;
  const unsigned gen = ++g_viewGen;
  const HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
      nullptr, g_dir.empty() ? nullptr : g_dir.c_str(), nullptr,
      Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
          [gen](HRESULT hr, ICoreWebView2Environment* env) -> HRESULT {
            if (gen != g_viewGen) return S_OK;  // closed meanwhile
            if (SUCCEEDED(hr) && env) {
              g_env = env;
              hr = env->CreateCoreWebView2Controller(
                  g_hwnd, Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                              [gen](HRESULT hr, ICoreWebView2Controller* c) -> HRESULT {
                                if (gen != g_viewGen) {
                                  if (c) c->Close();
                                  return S_OK;
                                }
                                g_viewPending = false;
                                OnController(hr, c);
                                return S_OK;
                              })
                              .Get());
            }
            if (FAILED(hr) || !env) {
              g_viewPending = false;
              NoRuntime();
            }
            return S_OK;
          })
          .Get());
  if (FAILED(hr)) {
    g_viewPending = false;
    NoRuntime();
  }
}

// Closes the WebView2: its processes end, and the app is down to this one.
void StopView() {
  ++g_viewGen;
  g_viewPending = false;
  if (g_ctl) g_ctl->Close();
  g_ctl.Reset();
  g_view.Reset();
  g_env.Reset();
}

void SavePlacement() {
  WINDOWPLACEMENT wp{sizeof wp};
  if (IsWindowVisible(g_hwnd) && GetWindowPlacement(g_hwnd, &wp)) SaveData(L"window.bin", &wp, sizeof wp);
}

void ShowMain() {
  if (!IsWindowVisible(g_hwnd)) {
    ShowWindow(g_hwnd, g_showMax ? SW_SHOWMAXIMIZED : SW_SHOW);
    g_showMax = false;
  }
  if (IsIconic(g_hwnd)) ShowWindow(g_hwnd, SW_RESTORE);
  SetForegroundWindow(g_hwnd);
  StartView();
}

// The close button: to the tray, still watching.
void HideMain() {
  SavePlacement();
  ShowWindow(g_hwnd, SW_HIDE);
  StopView();
  if (!g_cfg.trayTipShown) {
    g_cfg.trayTipShown = true;
    SaveCfg();
    Notify(L"考照名額監控在這裡",
           g_cfg.running ? L"會繼續在背景監控，有名額就通知你。要結束程式，在這個圖示按右鍵。"
                         : L"要結束程式，在這個圖示按右鍵。");
  }
}

void TrayMenu(int x, int y) {
  HMENU m = CreatePopupMenu();
  AppendMenuW(m, MF_STRING, kMenuOpen, L"開啟視窗");
  AppendMenuW(m, MF_STRING | (g_cfg.stations.empty() ? MF_GRAYED : 0), kMenuToggle, g_cfg.running ? L"暫停監控" : L"開始監控");
  AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(m, MF_STRING, kMenuQuit, L"結束");
  SetMenuDefaultItem(m, kMenuOpen, FALSE);
  SetForegroundWindow(g_hwnd);  // so the menu closes when the user clicks elsewhere
  const UINT align = GetSystemMetrics(SM_MENUDROPALIGNMENT) ? TPM_RIGHTALIGN : TPM_LEFTALIGN;
  const int cmd = TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | align, x, y, g_hwnd, nullptr);
  PostMessageW(g_hwnd, WM_NULL, 0, 0);
  DestroyMenu(m);
  if (cmd == kMenuOpen) ShowMain();
  if (cmd == kMenuToggle) SetRunning(!g_cfg.running);
  if (cmd == kMenuQuit) DestroyWindow(g_hwnd);
}

LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
  static const UINT taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
  if (m == taskbarCreated && taskbarCreated) {  // Explorer restarted: the tray icon is gone
    TrayAdd();
    return 0;
  }
  switch (m) {
    case WM_APP_RUN: {
      const std::unique_ptr<std::function<void()>> f(reinterpret_cast<std::function<void()>*>(l));
      (*f)();
      return 0;
    }
    case WM_APP_TRAY:
      switch (LOWORD(l)) {
        case NIN_SELECT:
        case NIN_KEYSELECT:
        case NIN_BALLOONUSERCLICK: ShowMain(); break;
        case WM_CONTEXTMENU: TrayMenu((short)LOWORD(w), (short)HIWORD(w)); break;
      }
      return 0;
    case WM_APP_SHOW:
      ShowMain();
      return 0;
    case WM_SIZE:
      if (g_ctl) {
        g_ctl->put_IsVisible(w != SIZE_MINIMIZED);
        RECT rc;
        GetClientRect(h, &rc);
        g_ctl->put_Bounds(rc);
      }
      return 0;
    case WM_MOVE:  // keeps the page's popups (a select's list, the date picker) by the window
      if (g_ctl) g_ctl->NotifyParentWindowPositionChanged();
      return 0;
    case WM_SETFOCUS:
      if (g_ctl) g_ctl->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
      return 0;
    case WM_GETMINMAXINFO: {
      const UINT dpi = GetDpiForWindow(h);
      RECT r{0, 0, Scale(kMinW, dpi), Scale(kMinH, dpi)};
      AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
      reinterpret_cast<MINMAXINFO*>(l)->ptMinTrackSize = {r.right - r.left, r.bottom - r.top};
      return 0;
    }
    case WM_DPICHANGED: {
      const RECT* r = reinterpret_cast<const RECT*>(l);
      SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
      return 0;
    }
    case WM_CLOSE:
      HideMain();
      return 0;
    case WM_ENDSESSION:
      if (w) SavePlacement();
      return 0;
    case WM_DESTROY:
      SavePlacement();
      StopView();
      Shell_NotifyIconW(NIM_DELETE, &g_nid);
      SetThreadExecutionState(ES_CONTINUOUS);
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(h, m, w, l);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR cmdLine, int) {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

  // One copy at a time: a second start shows the first one's window.
  CreateMutexW(nullptr, FALSE, L"Local\\MvdisWatch");
  if (GetLastError() == ERROR_ALREADY_EXISTS) {
    if (HWND other = FindWindowW(kClass, nullptr)) {
      DWORD pid = 0;
      GetWindowThreadProcessId(other, &pid);
      AllowSetForegroundWindow(pid);
      PostMessageW(other, WM_APP_SHOW, 0, 0);
    }
    return 0;
  }
  if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
  const bool trayOnly = cmdLine && wcsstr(cmdLine, L"--tray");  // started with Windows

  g_dir = DataDir();
  if (!g_dir.empty()) g_cfg = core::LoadSettings(ReadAll(g_dir + L"\\settings.txt"));
  if (g_cfg.stations.empty()) g_cfg.running = false;

  g_iconBig = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXICON),
                                GetSystemMetrics(SM_CYICON), 0);
  g_iconSmall = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                  GetSystemMetrics(SM_CYSMICON), 0);
  WNDCLASSEXW wc{sizeof wc};
  wc.lpfnWndProc = WndProc;
  wc.hInstance = inst;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hIcon = g_iconBig;
  wc.hIconSm = g_iconSmall;
  wc.hbrBackground = CreateSolidBrush(kBg);
  wc.lpszClassName = kClass;
  RegisterClassExW(&wc);

  // Centered in the primary monitor's work area, shrunk to fit it.
  const UINT dpi = GetDpiForSystem();
  RECT r{0, 0, Scale(kStartW, dpi), Scale(kStartH, dpi)};
  AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
  RECT work{0, 0, r.right - r.left, r.bottom - r.top};
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
  const int w = std::min<int>(r.right - r.left, work.right - work.left);
  const int h = std::min<int>(r.bottom - r.top, work.bottom - work.top);
  g_hwnd = CreateWindowExW(0, kClass, kAppName, WS_OVERLAPPEDWINDOW, work.left + (work.right - work.left - w) / 2,
                           work.top + (work.bottom - work.top - h) / 2, w, h, nullptr, nullptr, inst, nullptr);
  if (!g_hwnd) return 1;
  BOOL dark = TRUE;
  DwmSetWindowAttribute(g_hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
  COLORREF caption = kBg;  // Windows 11: the title bar takes the page's color; ignored on Windows 10
  DwmSetWindowAttribute(g_hwnd, 35 /* DWMWA_CAPTION_COLOR */, &caption, sizeof caption);

  // Where it was last closed (Windows pulls it onto a screen if that one is gone), still hidden.
  const std::string place = g_dir.empty() ? std::string() : ReadAll(g_dir + L"\\window.bin");
  WINDOWPLACEMENT wp{};
  if (place.size() == sizeof wp) std::memcpy(&wp, place.data(), sizeof wp);
  if (wp.length == sizeof wp) {
    g_showMax = wp.showCmd == SW_SHOWMAXIMIZED;
    wp.showCmd = SW_HIDE;
    wp.flags = 0;
    SetWindowPlacement(g_hwnd, &wp);
  }

  SyncStations(true);
  TrayAdd();
  if (Autostart()) SetAutostart(true);  // follows the exe if it was moved
  if (g_cfg.running) Log("info", "開始監控");
  Share(false, false);
  std::thread(Worker).detach();
  ApplyAwake();
  if (!trayOnly) ShowMain();

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0)) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  return (int)msg.wParam;
}

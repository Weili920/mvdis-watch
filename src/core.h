// Pure logic for mvdis-watch: reading the MVDIS pages, the settings file, which sessions the user
// wants, and the JSON the page gets. No Windows calls, so tests/core_test.cpp can run all of it
// against saved pages. Strings are UTF-8 (build with /utf-8: the Chinese literals here are UTF-8).
#pragma once
#include <algorithm>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace core {

constexpr auto npos = std::string_view::npos;

// ---------- dates ----------
struct Date {
  int y = 0, m = 0, d = 0;  // Gregorian
  bool operator==(const Date&) const = default;
};

// Days since 1970-01-01 (Howard Hinnant's days_from_civil).
inline long DaysFromCivil(Date t) {
  const int y = t.y - (t.m <= 2);
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (unsigned)(t.m + (t.m > 2 ? -3 : 9)) + 2) / 5 + (unsigned)t.d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097L + (long)doe - 719468L;
}

// 0 = Monday ... 6 = Sunday (1970-01-01 was a Thursday).
inline int Weekday(Date t) { return (int)(((DaysFromCivil(t) + 3) % 7 + 7) % 7); }

inline int DaysInMonth(int y, int m) {
  static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  const bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
  return m == 2 && leap ? 29 : days[m - 1];
}

inline std::string Iso(Date t) {
  char b[16];
  std::snprintf(b, sizeof b, "%04d-%02d-%02d", t.y, t.m, t.d);
  return b;
}

// The Minguo date the site's form takes: 2026-09-17 -> "1150917".
inline std::string Roc(Date t) {
  char b[16];
  std::snprintf(b, sizeof b, "%03d%02d%02d", t.y - 1911, t.m, t.d);
  return b;
}

// "1/11（一）", how the app names a day to people.
inline std::string DayLabel(Date t) {
  static const char* const names[] = {"一", "二", "三", "四", "五", "六", "日"};
  char b[32];
  std::snprintf(b, sizeof b, "%d/%d（%s）", t.m, t.d, names[Weekday(t)]);
  return b;
}

// "45 秒", "3 分 12 秒", "2 小時 5 分".
inline std::string Duration(long long ms) {
  const long long s = std::max(0LL, ms / 1000);
  if (s < 60) return std::to_string(s) + " 秒";
  if (s < 3600) return std::to_string(s / 60) + " 分 " + std::to_string(s % 60) + " 秒";
  return std::to_string(s / 3600) + " 小時 " + std::to_string(s / 60 % 60) + " 分";
}

// Reads a run of ASCII digits at `at` (at most 6); -1 if there is none.
inline int Digits(std::string_view s, size_t& at) {
  int v = 0;
  const size_t start = at;
  while (at < s.size() && at - start < 6 && s[at] >= '0' && s[at] <= '9') v = v * 10 + (s[at++] - '0');
  return at > start ? v : -1;
}

// "116年1月11日 (星期一)" -> 2027-01-11. False if the text has no such date.
inline bool ParseRocDate(std::string_view s, Date& out) {
  size_t at = s.find_first_of("0123456789");
  if (at == npos) return false;
  int v[3];
  const char* marks[] = {"年", "月", "日"};
  for (int i = 0; i < 3; i++) {
    v[i] = Digits(s, at);
    if (v[i] < 0 || s.substr(at, 3) != marks[i]) return false;
    at += 3;
  }
  const Date t{v[0] + 1911, v[1], v[2]};
  if (v[0] < 1 || t.m < 1 || t.m > 12 || t.d < 1 || t.d > DaysInMonth(t.y, t.m)) return false;
  out = t;
  return true;
}

// ---------- HTML ----------
inline void PutUtf8(std::string& o, unsigned cp) {
  if (cp < 0x80) {
    o += (char)cp;
  } else if (cp < 0x800) {
    o += (char)(0xC0 | cp >> 6);
    o += (char)(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    o += (char)(0xE0 | cp >> 12);
    o += (char)(0x80 | (cp >> 6 & 0x3F));
    o += (char)(0x80 | (cp & 0x3F));
  } else if (cp < 0x110000) {
    o += (char)(0xF0 | cp >> 18);
    o += (char)(0x80 | (cp >> 12 & 0x3F));
    o += (char)(0x80 | (cp >> 6 & 0x3F));
    o += (char)(0x80 | (cp & 0x3F));
  }
}

// The text of an entity such as "&amp;" (given without & and ;), or empty if unknown. A
// no-break space comes back as a plain space.
inline std::string Entity(std::string_view e) {
  if (e == "nbsp") return " ";
  if (e == "amp") return "&";
  if (e == "lt") return "<";
  if (e == "gt") return ">";
  if (e == "quot") return "\"";
  if (e == "apos") return "'";
  if (e.size() < 2 || e[0] != '#') return {};
  unsigned cp = 0;
  const bool hex = e[1] == 'x' || e[1] == 'X';
  for (size_t i = hex ? 2 : 1; i < e.size(); i++) {
    const char c = e[i];
    int d = c >= '0' && c <= '9' ? c - '0' : -1;
    if (hex && d < 0 && (c | 0x20) >= 'a' && (c | 0x20) <= 'f') d = (c | 0x20) - 'a' + 10;
    if (d < 0 || cp > 0x10FFFF) return {};
    cp = cp * (hex ? 16 : 10) + (unsigned)d;
  }
  std::string o;
  if (cp == 0xA0) cp = ' ';
  if (cp) PutUtf8(o, cp);
  return o;
}

// What an HTML fragment reads as: tags dropped (a line break or block tag counts as a space),
// entities decoded, runs of whitespace made one space, no space at either end.
inline std::string Text(std::string_view h) {
  std::string o;
  bool space = false;  // a space is owed before the next visible character
  auto put = [&](std::string_view piece) {
    for (char c : piece) {
      if (c == ' ') {
        space = true;
        continue;
      }
      if (space && !o.empty()) o += ' ';
      space = false;
      o += c;
    }
  };
  for (size_t i = 0; i < h.size();) {
    const char c = h[i];
    if (c == '<') {
      const size_t end = h.find('>', i);
      if (end == npos) break;
      std::string_view tag = h.substr(i + 1, end - i - 1);
      if (!tag.empty() && tag[0] == '/') tag.remove_prefix(1);
      std::string name;
      for (size_t n = 0; n < tag.size() && ((tag[n] | 0x20) >= 'a' && (tag[n] | 0x20) <= 'z'); n++) name += (char)(tag[n] | 0x20);
      if (name == "br" || name == "p" || name == "div" || name == "td" || name == "th" || name == "tr" || name == "li")
        space = true;
      i = end + 1;
    } else if (c == '&') {
      const size_t end = h.find(';', i);
      const std::string e = end != npos && end - i <= 10 ? Entity(h.substr(i + 1, end - i - 1)) : std::string();
      if (e.empty()) {
        put("&");
        i++;
      } else {
        put(e);
        i = end + 1;
      }
    } else if (c == '\t' || c == '\n' || c == '\r' || c == '\f') {
      put(" ");
      i++;
    } else {
      put(std::string_view(&h[i], 1));
      i++;
    }
  }
  return o;
}

// The value of attribute `name` in a tag's text (between < and >), raw; empty if absent.
inline std::string Attr(std::string_view tag, std::string_view name) {
  const std::string key = " " + std::string(name) + "=\"";
  size_t at = tag.find(key);
  if (at == npos) {
    const std::string alt = "\t" + std::string(name) + "=\"";
    const std::string nl = "\n" + std::string(name) + "=\"";
    at = tag.find(alt);
    if (at == npos) at = tag.find(nl);
    if (at == npos) return {};
  }
  at += key.size();
  const size_t end = tag.find('"', at);
  return std::string(tag.substr(at, end == npos ? npos : end - at));
}

// Keeps only what a sign-up field value can hold (digits, letters, '-'); anything else -> empty.
inline std::string SafeValue(std::string_view v) {
  if (v.empty() || v.size() > 20) return {};
  for (char c : v)
    if (!((c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'z') || c == '-')) return {};
  return std::string(v);
}

struct Option {
  std::string value, text;
};

// The choices of <select name="..."> (those with a value), in page order.
inline std::vector<Option> ParseOptions(std::string_view html, std::string_view name) {
  std::vector<Option> out;
  size_t at = 0;
  for (;;) {
    const size_t sel = html.find("<select", at);
    if (sel == npos) return out;
    const size_t gt = html.find('>', sel);
    if (gt == npos) return out;
    at = gt + 1;
    if (Attr(html.substr(sel, gt - sel), "name") == name) break;
  }
  const size_t end = html.find("</select>", at);
  const std::string_view s = html.substr(at, end == npos ? npos : end - at);
  for (size_t i = 0;;) {
    const size_t o = s.find("<option", i);
    if (o == npos) break;
    const size_t gt = s.find('>', o);
    if (gt == npos) break;
    size_t close = s.find('<', gt);
    if (close == npos) close = s.size();
    Option opt{Attr(s.substr(o, gt - o), "value"), Text(s.substr(gt + 1, close - gt - 1))};
    if (!opt.value.empty()) out.push_back(std::move(opt));
    i = close;
  }
  return out;
}

// ---------- the sessions page ----------
struct Session {
  Date date;
  std::string slot;   // the description's first line, e.g. "上午場次, 組別 12"
  std::string note;   // the rest of it: who may book, when to arrive
  int seats = -1;     // seats left; -1 when full (額滿)
  std::string secDate, secId, divId;  // the 報名 button's preAdd(...) arguments, if it has one
};

struct Page {
  bool ok = false;     // false: not a sessions page (maintenance, an error page...): see error
  std::string error;
  std::vector<Session> rows;
};

// Reads preAdd('2027-01-11', '1', '12') from a cell, if it is there.
inline void ParsePreAdd(std::string_view cell, Session& s) {
  size_t at = cell.find("preAdd(");
  if (at == npos) return;
  std::string args[3];
  for (auto& a : args) {
    const size_t q = cell.find('\'', at);
    const size_t e = q == npos ? npos : cell.find('\'', q + 1);
    if (e == npos) return;
    a = SafeValue(cell.substr(q + 1, e - q - 1));
    if (a.empty()) return;
    at = e + 1;
  }
  s.secDate = args[0];
  s.secId = args[1];
  s.divId = args[2];
}

// The page's error message (its hidden "exception" field), if it shows one.
inline std::string PageError(std::string_view html) {
  const size_t at = html.find("id=\"exception\"");
  if (at == npos) return {};
  const size_t end = html.find('>', at);
  const size_t start = html.rfind('<', at);
  if (end == npos || start == npos) return {};
  return Text(Attr(html.substr(start, end - start), "value"));
}

// The sessions in the result table of the locations page (method=query).
inline Page ParseSessions(std::string_view html) {
  Page p;
  const size_t t = html.find("id=\"trnTable\"");
  if (t == npos) {
    p.error = "網站回應的不是場次頁，可能正在維護";
    return p;
  }
  if (std::string e = PageError(html); !e.empty()) {
    p.error = "網站回應：" + e;
    return p;
  }
  const size_t tableEnd = html.find("</table>", t);
  const std::string_view table = html.substr(t, tableEnd == npos ? npos : tableEnd - t);
  const size_t body = table.find("<tbody");
  p.ok = true;
  if (body == npos) return p;
  for (size_t at = body;;) {
    const size_t tr = table.find("<tr", at);
    if (tr == npos) break;
    size_t trEnd = table.find("</tr>", tr);
    if (trEnd == npos) trEnd = table.size();
    const std::string_view row = table.substr(tr, trEnd - tr);
    at = trEnd;
    std::vector<std::string_view> cells;
    for (size_t c = 0;;) {
      const size_t td = row.find("<td", c);
      if (td == npos) break;
      const size_t open = row.find('>', td);
      if (open == npos) break;
      size_t close = row.find("</td>", open);
      if (close == npos) close = row.size();
      cells.push_back(row.substr(open + 1, close - open - 1));
      c = close;
    }
    Session s;
    if (cells.size() < 3 || !ParseRocDate(Text(cells[0]), s.date)) continue;
    const size_t br = cells[1].find("<br");
    s.slot = Text(cells[1].substr(0, br));
    if (br != npos) s.note = Text(cells[1].substr(br));
    const std::string n = Text(cells[2]);
    size_t i = 0;
    const int v = Digits(n, i);
    if (v >= 0 && i == n.size()) s.seats = v;
    if (cells.size() > 3) ParsePreAdd(cells[3], s);
    p.rows.push_back(std::move(s));
  }
  return p;
}

// ---------- settings ----------
struct Station {
  std::string lv1, dmv;  // 監理所 and 監理站 codes, e.g. "50" and "52"
  std::string name;      // the site's name for it, e.g. "桃園監理站(桃園市介壽路416號)"
  bool operator==(const Station& o) const { return lv1 == o.lv1 && dmv == o.dmv; }
};

constexpr int kMaxStations = 5;
constexpr int kMinInterval = 15, kMaxInterval = 3600;  // seconds between checks
constexpr int kMinBurst = 3, kMaxBurst = 60;           // seconds between checks around 08:00
constexpr int kBurstFrom = 7 * 3600 + 59 * 60, kBurstTo = 8 * 3600 + 5 * 60;  // 07:59:00-08:05:00

struct Settings {
  std::string license = "3";  // 報考照類: 3 普通重型機車, A 普通小型車...
  std::vector<Station> stations;
  std::string from, to;              // exam dates wanted, "YYYY-MM-DD"; empty: no limit
  std::string weekdays = "0123456";  // the weekdays wanted, 0 = Monday
  std::string keyword;               // words the session's description must all contain
  int minSeats = 1;
  bool weekendOnly = false;  // the site's own 僅查周末及假日 filter
  int interval = 30;
  bool burst = true;  // check every burstInterval seconds from 07:59 to 08:05
  int burstInterval = 3;
  bool sound = true;
  bool autoOpen = true;  // open the sign-up form of a session that just got seats
  bool awake = false;    // keep the computer from sleeping while watching
  std::string webhook;   // Discord webhook URL; empty: none
  bool wantOnly = false; // the page lists only the wanted sessions
  bool running = false;  // watching; restored at start
  bool trayTipShown = false;
};

inline bool IsLicense(std::string_view v) { return v.size() == 1 && std::string_view("35ABCDEFGH").find(v[0]) != npos; }

inline bool IsCode(std::string_view v) {
  if (v.empty() || v.size() > 4) return false;
  for (char c : v)
    if (c < '0' || c > '9') return false;
  return true;
}

inline bool IsIsoDate(std::string_view v) {
  if (v.size() != 10 || v[4] != '-' || v[7] != '-') return false;
  for (size_t i : {0, 1, 2, 3, 5, 6, 8, 9})
    if (v[i] < '0' || v[i] > '9') return false;
  return true;
}

inline std::string OneLine(std::string_view v) {
  std::string o(v);
  for (char& c : o)
    if (c == '\r' || c == '\n') c = ' ';
  return o;
}

inline int ToInt(std::string_view v, int fallback, int lo, int hi) {
  size_t i = 0;
  const int n = Digits(v, i);
  return n < 0 || i != v.size() ? fallback : std::clamp(n, lo, hi);
}

// settings.txt: one key=value per line, a station as "station=<lv1>,<dmv>,<name>". The page sends
// its settings in this form too.
inline std::string SaveSettings(const Settings& s) {
  std::string o;
  auto line = [&](const char* k, std::string_view v) { (o += k) += '=' + OneLine(v) + '\n'; };
  auto flag = [&](const char* k, bool v) { line(k, v ? "1" : "0"); };
  line("license", s.license);
  for (const auto& st : s.stations) line("station", st.lv1 + "," + st.dmv + "," + st.name);
  line("from", s.from);
  line("to", s.to);
  line("weekdays", s.weekdays);
  line("keyword", s.keyword);
  line("minSeats", std::to_string(s.minSeats));
  flag("weekendOnly", s.weekendOnly);
  line("interval", std::to_string(s.interval));
  flag("burst", s.burst);
  line("burstInterval", std::to_string(s.burstInterval));
  flag("sound", s.sound);
  flag("autoOpen", s.autoOpen);
  flag("awake", s.awake);
  line("webhook", s.webhook);
  flag("wantOnly", s.wantOnly);
  flag("running", s.running);
  flag("trayTipShown", s.trayTipShown);
  return o;
}

// Reads SaveSettings' text. Unknown keys and bad values are skipped (the default stays), numbers
// are kept in range, and stations past kMaxStations or repeated are dropped.
inline Settings LoadSettings(std::string_view text) {
  Settings s;
  bool sawDays = false;
  std::string days;
  for (size_t at = 0; at < text.size();) {
    size_t nl = text.find('\n', at);
    if (nl == npos) nl = text.size();
    std::string_view ln = text.substr(at, nl - at);
    at = nl + 1;
    if (!ln.empty() && ln.back() == '\r') ln.remove_suffix(1);
    const size_t eq = ln.find('=');
    if (eq == npos) continue;
    const std::string_view k = ln.substr(0, eq), v = ln.substr(eq + 1);
    if (k == "license") {
      if (IsLicense(v)) s.license = v;
    } else if (k == "station") {
      const size_t c1 = v.find(','), c2 = c1 == npos ? npos : v.find(',', c1 + 1);
      if (c2 == npos) continue;
      Station st{std::string(v.substr(0, c1)), std::string(v.substr(c1 + 1, c2 - c1 - 1)), std::string(v.substr(c2 + 1))};
      if (IsCode(st.lv1) && IsCode(st.dmv) && (int)s.stations.size() < kMaxStations &&
          std::find(s.stations.begin(), s.stations.end(), st) == s.stations.end())
        s.stations.push_back(std::move(st));
    } else if (k == "from" || k == "to") {
      (k == "from" ? s.from : s.to) = IsIsoDate(v) ? std::string(v) : std::string();
    } else if (k == "weekdays") {
      sawDays = true;
      for (char c = '0'; c <= '6'; c++)
        if (v.find(c) != npos) days += c;
    } else if (k == "keyword") {
      s.keyword = OneLine(v.substr(0, 100));
    } else if (k == "minSeats") {
      s.minSeats = ToInt(v, s.minSeats, 1, 99);
    } else if (k == "interval") {
      s.interval = ToInt(v, s.interval, kMinInterval, kMaxInterval);
    } else if (k == "burstInterval") {
      s.burstInterval = ToInt(v, s.burstInterval, kMinBurst, kMaxBurst);
    } else if (k == "webhook") {
      s.webhook = v.starts_with("https://") && v.size() < 500 ? std::string(v) : std::string();
    } else {
      bool* flags[] = {&s.weekendOnly, &s.burst, &s.sound, &s.autoOpen, &s.awake, &s.wantOnly, &s.running, &s.trayTipShown};
      const char* names[] = {"weekendOnly", "burst", "sound", "autoOpen", "awake", "wantOnly", "running", "trayTipShown"};
      for (int i = 0; i < 8; i++)
        if (k == names[i]) *flags[i] = v == "1";
    }
  }
  if (sawDays) s.weekdays = days;
  return s;
}

// ---------- which sessions the user wants ----------
// Whether `hay` contains every space-separated word of `words` (full-width spaces count too).
inline bool HasAllWords(std::string_view hay, std::string words) {
  for (size_t at; (at = words.find("　")) != std::string::npos;) words.replace(at, 3, " ");
  for (size_t at = 0; at < words.size();) {
    size_t end = words.find(' ', at);
    if (end == std::string::npos) end = words.size();
    if (end > at && hay.find(std::string_view(words).substr(at, end - at)) == npos) return false;
    at = end + 1;
  }
  return true;
}

inline bool Wanted(const Session& s, const Settings& c) {
  if (s.seats < std::max(1, c.minSeats)) return false;
  const std::string iso = Iso(s.date);
  if (!c.from.empty() && iso < c.from) return false;
  if (!c.to.empty() && iso > c.to) return false;
  if (c.weekdays.find((char)('0' + Weekday(s.date))) == std::string::npos) return false;
  return HasAllWords(s.slot + " " + s.note, c.keyword);
}

// Names a session across checks: the station, the day and the slot.
inline std::string Key(const Station& st, const Session& s) { return st.lv1 + "-" + st.dmv + "|" + Iso(s.date) + "|" + s.slot; }

// "桃園監理站(桃園市介壽路416號)" -> "桃園監理站".
inline std::string ShortName(std::string_view name) {
  size_t at = std::min(name.find('('), name.find("（"));
  return std::string(name.substr(0, at));
}

inline bool InBurst(int secOfDay, const Settings& c) { return c.burst && secOfDay >= kBurstFrom && secOfDay < kBurstTo; }

// Seconds from now (local time of day, in seconds) to the next check: burstInterval inside the
// 08:00 window, interval outside it, but never past the window's start.
inline int NextDelay(int secOfDay, const Settings& c) {
  if (InBurst(secOfDay, c)) return c.burstInterval;
  int d = c.interval;
  if (c.burst) {
    int until = kBurstFrom - secOfDay;
    if (until < 0) until += 24 * 3600;
    d = std::min(d, std::max(1, until));
  }
  return d;
}

// ---------- output ----------
// Appends `s` as a JSON string.
inline void Json(std::string& o, std::string_view s) {
  o += '"';
  for (const char c : s) {
    switch (c) {
      case '"': o += "\\\""; break;
      case '\\': o += "\\\\"; break;
      case '\n': o += "\\n"; break;
      case '\r': o += "\\r"; break;
      case '\t': o += "\\t"; break;
      default:
        if ((unsigned char)c < 0x20) {
          char b[8];
          std::snprintf(b, sizeof b, "\\u%04x", (unsigned char)c);
          o += b;
        } else {
          o += c;
        }
    }
  }
  o += '"';
}

inline std::string SettingsJson(const Settings& s) {
  std::string o = "{\"license\":";
  Json(o, s.license);
  o += ",\"stations\":[";
  for (size_t i = 0; i < s.stations.size(); i++) {
    o += i ? ",{\"lv1\":" : "{\"lv1\":";
    Json(o, s.stations[i].lv1);
    o += ",\"dmv\":";
    Json(o, s.stations[i].dmv);
    o += ",\"name\":";
    Json(o, s.stations[i].name);
    o += '}';
  }
  auto str = [&](const char* k, std::string_view v) { (o += ",\"") += k; o += "\":"; Json(o, v); };
  auto num = [&](const char* k, int v) { ((o += ",\"") += k) += "\":" + std::to_string(v); };
  auto flag = [&](const char* k, bool v) { ((o += ",\"") += k) += v ? "\":true" : "\":false"; };
  o += ']';
  str("from", s.from);
  str("to", s.to);
  str("weekdays", s.weekdays);
  str("keyword", s.keyword);
  num("minSeats", s.minSeats);
  flag("weekendOnly", s.weekendOnly);
  num("interval", s.interval);
  flag("burst", s.burst);
  num("burstInterval", s.burstInterval);
  flag("sound", s.sound);
  flag("autoOpen", s.autoOpen);
  flag("awake", s.awake);
  str("webhook", s.webhook);
  flag("wantOnly", s.wantOnly);
  return o + '}';
}

// A page that posts a session's sign-up request (what the site's 報名 button sends) as soon as it
// loads, so the browser lands on that session's sign-up form. The user fills that in and sends it.
inline std::string SignUpPage(std::string_view action, std::string_view license, const Station& st, const Session& s,
                              std::string_view rocToday) {
  const std::pair<const char*, std::string> fields[] = {
      {"method", "preAdd"},
      {"secDateStr", SafeValue(s.secDate)},
      {"secId", SafeValue(s.secId)},
      {"divId", SafeValue(s.divId)},
      {"licenseTypeCode", SafeValue(license)},
      {"expectExamDateStr", SafeValue(rocToday)},
      {"_onlyWeekend", "on"},
      {"dmvNoLv1", SafeValue(st.lv1)},
      {"dmvNo", SafeValue(st.dmv)},
  };
  std::string o =
      "<!doctype html><html lang=\"zh-Hant-TW\"><meta charset=\"utf-8\"><title>前往報名…</title>"
      "<body style=\"font:15px sans-serif;padding:24px\" onload=\"document.forms[0].submit()\">"
      "<form method=\"post\" action=\"" +
      std::string(action) + "\">";
  for (const auto& [k, v] : fields) o += std::string("<input type=\"hidden\" name=\"") + k + "\" value=\"" + v + "\">";
  return o + "<p>正在前往報名頁…</p><button>沒有自動跳轉就按這裡</button></form></body></html>";
}

}  // namespace core

// Tests of src/core.h. Run from the repo root: powershell -ExecutionPolicy Bypass -File build.ps1 -Test
// tests/fixtures/locations.html is the form and result table of a real locations page (a query
// for 普通重型機車 at 桃園監理站), cut down.
#include <cstdio>
#include <fstream>
#include <sstream>

#include "core.h"

static int g_fail = 0, g_pass = 0;

// Variadic, so a condition may hold braces with commas ({2027, 1, 11}).
#define CHECK(...)                                                      \
  do {                                                                  \
    if (__VA_ARGS__) {                                                  \
      g_pass++;                                                         \
    } else {                                                            \
      g_fail++;                                                         \
      std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #__VA_ARGS__); \
    }                                                                   \
  } while (0)

static std::string ReadFile(const char* path) {
  std::ifstream f(path, std::ios::binary);
  std::stringstream s;
  s << f.rdbuf();
  return s.str();
}

using namespace core;

static void Dates() {
  CHECK(Weekday({2027, 1, 11}) == 0);  // Monday
  CHECK(Weekday({2026, 12, 12}) == 5);
  CHECK(Weekday({2024, 2, 29}) == 3);
  CHECK(Roc({2026, 9, 17}) == "1150917");
  CHECK(Iso({2027, 1, 5}) == "2027-01-05");
  CHECK(DayLabel({2027, 1, 11}) == "1/11（一）");
  CHECK(DayLabel({2026, 12, 13}) == "12/13（日）");
  Date d;
  CHECK(ParseRocDate("116年1月11日 (星期一)", d) && d == Date{2027, 1, 11});
  CHECK(ParseRocDate("  115年12月15日", d) && d == Date{2026, 12, 15});
  CHECK(!ParseRocDate("115年2月30日", d));
  CHECK(!ParseRocDate("115年13月1日", d));
  CHECK(!ParseRocDate("考試日期 (星期)", d));
  CHECK(!ParseRocDate("115/12/15", d));
  CHECK(Duration(45000) == "45 秒");
  CHECK(Duration(192000) == "3 分 12 秒");
  CHECK(Duration(7500000) == "2 小時 5 分");
}

static void Html() {
  CHECK(Text("  a &amp; b<br>c&nbsp;d ") == "a & b c d");
  CHECK(Text("<font color=\"red\"><font size=5>僅供</font></font><br>報到") == "僅供 報到");
  CHECK(Text("&#21517;&#x984D;") == "名額");
  CHECK(Text("x &bogus; y") == "x &bogus; y");
  CHECK(Attr("<option value=\"52\" selected=\"selected\"", "value") == "52");
  CHECK(Attr("<input id=\"a\"\n\tvalue=\"\" />", "value").empty());
  CHECK(SafeValue("2027-01-11") == "2027-01-11");
  CHECK(SafeValue("1\" onload=\"x").empty());
}

static void LocationsPage() {
  const std::string html = ReadFile("tests/fixtures/locations.html");
  CHECK(!html.empty());

  const Page p = ParseSessions(html);
  CHECK(p.ok);
  CHECK(p.rows.size() == 28);
  if (p.rows.size() == 28) {
    const Session& first = p.rows[0];
    CHECK(first.date == (Date{2026, 12, 15}));
    CHECK(first.slot == "上午場次, 組別 12");
    CHECK(first.note.starts_with("本場次僅供初次報考者預約 請先完成考照體檢"));
    CHECK(first.seats == -1);
    CHECK(first.secDate.empty());
    CHECK(p.rows[2].slot == "下午場次, 組別 12");
    const Session& open = p.rows[26];
    CHECK(open.date == (Date{2027, 1, 11}));
    CHECK(open.slot == "上午場次, 組別 12");
    CHECK(open.seats == 19);
    CHECK(open.secDate == "2027-01-11" && open.secId == "1" && open.divId == "12");
    CHECK(p.rows[27].seats == -1);
  }

  const auto dmv = ParseOptions(html, "dmvNo");
  CHECK(dmv.size() == 5);
  if (dmv.size() == 5) CHECK(dmv[2].value == "52" && dmv[2].text == "桃園監理站(桃園市介壽路416號)");
  const auto lv1 = ParseOptions(html, "dmvNoLv1");
  CHECK(lv1.size() == 7);
  const auto lic = ParseOptions(html, "licenseTypeCode");
  CHECK(lic.size() == 10);
  CHECK(ParseOptions(html, "nothing").empty());
}

static void OtherPages() {
  const Page down = ParseSessions("<html><body>系統維護中</body></html>");
  CHECK(!down.ok && !down.error.empty());

  const std::string empty =
      "<table id=\"trnTable\" class=\"tb_list_std\"><thead><tr><th>考試日期</th></tr></thead><tbody>\n</tbody></table>"
      "<input type=\"hidden\" id=\"exception\" name=\"exception\"\n\tvalue=\"\" />";
  const Page none = ParseSessions(empty);
  CHECK(none.ok && none.rows.empty());

  const std::string failed =
      "<table id=\"trnTable\"><tbody></tbody></table><input type=\"hidden\" id=\"exception\" value=\"查詢日期錯誤\" />";
  const Page bad = ParseSessions(failed);
  CHECK(!bad.ok && bad.error.find("查詢日期錯誤") != std::string::npos);
}

static Session Make(Date d, const char* slot, int seats, const char* note = "") {
  Session s;
  s.date = d;
  s.slot = slot;
  s.note = note;
  s.seats = seats;
  return s;
}

static void Wanting() {
  Settings c;
  const Session mon = Make({2027, 1, 11}, "上午場次, 組別 12", 19, "本場次僅供初次報考者預約");
  CHECK(Wanted(mon, c));
  CHECK(!Wanted(Make({2027, 1, 11}, "上午場次", -1), c));
  CHECK(!Wanted(Make({2027, 1, 11}, "上午場次", 0), c));
  c.minSeats = 20;
  CHECK(!Wanted(mon, c));
  c.minSeats = 19;
  CHECK(Wanted(mon, c));
  c.weekdays = "56";
  CHECK(!Wanted(mon, c));
  c.weekdays = "0";
  CHECK(Wanted(mon, c));
  c.from = "2027-01-12";
  CHECK(!Wanted(mon, c));
  c.from = "2027-01-11";
  c.to = "2027-01-11";
  CHECK(Wanted(mon, c));
  c.to = "2027-01-10";
  CHECK(!Wanted(mon, c));
  c.to.clear();
  c.keyword = "上午";
  CHECK(Wanted(mon, c));
  c.keyword = "下午";
  CHECK(!Wanted(mon, c));
  c.keyword = "上午　初次";  // full-width space: both words
  CHECK(Wanted(mon, c));
  c.keyword = "上午 重考";
  CHECK(!Wanted(mon, c));
  CHECK(HasAllWords("abc", "  "));

  const Station st{"50", "52", "桃園監理站(桃園市介壽路416號)"};
  CHECK(Key(st, mon) == "50-52|2027-01-11|上午場次, 組別 12");
  CHECK(ShortName(st.name) == "桃園監理站");
  CHECK(ShortName("新竹區監理所（桃竹苗）") == "新竹區監理所");
  CHECK(ShortName("無括號") == "無括號");
}

static void Pace() {
  Settings c;  // interval 30, burst on every 3 s
  const int t0758 = 7 * 3600 + 58 * 60;
  CHECK(NextDelay(t0758 + 50, c) == 10);  // wakes at 07:59:00
  CHECK(NextDelay(t0758, c) == 30);
  CHECK(NextDelay(8 * 3600, c) == 3);
  CHECK(InBurst(8 * 3600 + 4 * 60 + 59, c));
  CHECK(!InBurst(8 * 3600 + 5 * 60, c));
  CHECK(NextDelay(8 * 3600 + 5 * 60, c) == 30);
  CHECK(NextDelay(23 * 3600 + 59 * 60 + 50, c) == 30);
  c.burst = false;
  CHECK(NextDelay(t0758 + 50, c) == 30);
  CHECK(NextDelay(8 * 3600, c) == 30);
}

static void SettingsFile() {
  Settings s;
  s.license = "A";
  s.stations = {{"50", "52", "桃園監理站(桃園市介壽路416號)"}, {"60", "61", "豐原監理站"}};
  s.from = "2027-01-02";
  s.weekdays = "56";
  s.keyword = "上午";
  s.minSeats = 2;
  s.weekendOnly = true;
  s.interval = 45;
  s.burst = false;
  s.burstInterval = 5;
  s.sound = false;
  s.webhook = "https://discord.com/api/webhooks/1/abc";
  s.wantOnly = true;
  s.running = true;
  const Settings r = LoadSettings(SaveSettings(s));
  CHECK(r.license == "A");
  CHECK(r.stations.size() == 2 && r.stations[0].name == s.stations[0].name && r.stations[1].dmv == "61");
  CHECK(r.from == "2027-01-02" && r.to.empty());
  CHECK(r.weekdays == "56" && r.keyword == "上午" && r.minSeats == 2 && r.weekendOnly);
  CHECK(r.interval == 45 && !r.burst && r.burstInterval == 5 && !r.sound && r.autoOpen);
  CHECK(r.webhook == s.webhook && r.wantOnly && r.running && !r.trayTipShown);

  const Settings d = LoadSettings("");
  CHECK(d.license == "3" && d.stations.empty() && d.weekdays == "0123456" && d.interval == 30 && !d.running);

  const Settings bad = LoadSettings(
      "license=Z\ninterval=5\nburstInterval=1\nminSeats=0\nfrom=2027/01/02\nwebhook=http://x\nweekdays=\n"
      "station=50,52,A\nstation=50,52,again\nstation=5x,1,B\nstation=1,2\n"
      "station=1,1,a\nstation=1,2,b\nstation=1,3,c\nstation=1,4,d\nstation=1,5,e\n");
  CHECK(bad.license == "3");
  CHECK(bad.interval == kMinInterval && bad.burstInterval == kMinBurst && bad.minSeats == 1);
  CHECK(bad.from.empty() && bad.webhook.empty() && bad.weekdays.empty());
  CHECK(bad.stations.size() == (size_t)kMaxStations && bad.stations[0].name == "A" && bad.stations[4].dmv == "4");

  const Settings crlf = LoadSettings("keyword=a b\r\nstation=50,52,X, Y\r\n");
  CHECK(crlf.keyword == "a b" && crlf.stations.size() == 1 && crlf.stations[0].name == "X, Y");
}

static void Output() {
  std::string o;
  Json(o, "a\"b\\c\n\x01名");
  CHECK(o == "\"a\\\"b\\\\c\\n\\u0001名\"");

  Settings s;
  s.stations = {{"50", "52", "桃園"}};
  const std::string j = SettingsJson(s);
  CHECK(j.starts_with("{\"license\":\"3\",\"stations\":[{\"lv1\":\"50\",\"dmv\":\"52\",\"name\":\"桃園\"}],\"from\":\"\""));
  CHECK(j.find("\"burst\":true") != std::string::npos && j.find("\"webhook\":\"\"") != std::string::npos);
  CHECK(j.ends_with("\"wantOnly\":false}"));

  Session open = Make({2027, 1, 11}, "上午場次", 19);
  open.secDate = "2027-01-11";
  open.secId = "1";
  open.divId = "12";
  const std::string page = SignUpPage("https://example/signUp", "3", {"50", "52", "x"}, open, "1151212");
  CHECK(page.find("action=\"https://example/signUp\"") != std::string::npos);
  CHECK(page.find("name=\"method\" value=\"preAdd\"") != std::string::npos);
  CHECK(page.find("name=\"secDateStr\" value=\"2027-01-11\"") != std::string::npos);
  CHECK(page.find("name=\"divId\" value=\"12\"") != std::string::npos);
  CHECK(page.find("name=\"dmvNo\" value=\"52\"") != std::string::npos);
  CHECK(page.find("name=\"expectExamDateStr\" value=\"1151212\"") != std::string::npos);
  open.secId = "1\"><script>";
  CHECK(SignUpPage("u", "3", {"50", "52", "x"}, open, "1").find("<script>") == std::string::npos);
}

int main() {
  Dates();
  Html();
  LocationsPage();
  OtherPages();
  Wanting();
  Pace();
  SettingsFile();
  Output();
  std::printf("%d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}

# -*- coding: utf-8 -*-
"""
監理服務網 考照場次「有名額就通知」監控器

只做查詢與通知，不會替你送出報名。抓到名額時它會叫你、並自動開啟報名頁，
最後一步（選場次、填身分證字號、送出）由你自己按。

原理：查詢表單的「預計考試日期」其實是「從這天起往後全查」，
所以每個考場每輪只需要 1 個請求，就能拿回整個報名窗口的所有場次。

用法:
    py watch.py --stations     列出所有監理所 / 監理站代碼，先用這個查出你要的代碼
    py watch.py --once         只查一次，印出目前所有場次狀態（不進入監控迴圈）
    py watch.py                依下方 CONFIG 開始監控
"""

import sys, time, json, re, datetime, urllib.request, urllib.parse, webbrowser
from http.cookiejar import CookieJar
from html.parser import HTMLParser

# =========================== 設定 ===========================
CONFIG = {
    # 報考照類: 3=普通重型機車 5=普通輕型機車 A=普通小型車 B=職業小型車
    #           C=普通大貨車 D=職業大貨車 E=普通大客車 F=職業大客車
    #           G=普通聯結車 H=職業聯結車
    "license_type": "3",

    # 要監控的考場，(區代碼, 站代碼)。先跑 --stations 查代碼，可放多個。
    "stations": [
        ("50", "52"),   # 新竹區監理所 -> 桃園監理站(桃園市介壽路416號)
    ],

    "only_weekend": False,   # True = 只查周末及假日場次（伺服器端過濾）
    "days_max": 30,          # 只看今天 +N 天以內的考試日
    "weekdays": [],          # 只看特定星期，0=一 6=日，例 [5, 6] 只看六日；空 = 全部
    "min_seats": 1,          # 可報名人數 >= 這個數字才通知
    "session_filter": "上午",  # 桃園站上午場次才是「僅供初次報考者」

    # 輪詢節奏
    "sweep_interval": 30,    # 平時每輪間隔秒數
    "request_gap": 2.0,      # 多個考場時，考場之間的間隔秒數

    # 衝刺模式（每天 08:00 系統開放新名額，這段時間加密輪詢）
    "burst_enabled": True,
    "burst_start": "07:59:00",
    "burst_end": "08:05:00",
    "burst_interval": 3,

    # 通知方式
    "beep": True,
    "open_browser": True,
    "discord_webhook": "",   # 填 webhook URL 就會推 Discord
}
# ============================================================

BASE = "https://www.mvdis.gov.tw"
URL = BASE + "/m3-emv-trn/exm/locations"
UA = ("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
      "(KHTML, like Gecko) Chrome/120.0 Safari/537.36")

LICENSE_NAMES = {
    "3": "普通重型機車", "5": "普通輕型機車", "A": "普通小型車", "B": "職業小型車",
    "C": "普通大貨車", "D": "職業大貨車", "E": "普通大客車", "F": "職業大客車",
    "G": "普通聯結車", "H": "職業聯結車",
}
WD = ["一", "二", "三", "四", "五", "六", "日"]

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")

_opener = urllib.request.build_opener(
    urllib.request.HTTPCookieProcessor(CookieJar())
)
_opener.addheaders = [("User-Agent", UA), ("Referer", URL)]


def get():
    """GET 首頁，用來取得監理所清單。"""
    with _opener.open(urllib.request.Request(URL), timeout=30) as r:
        return r.read().decode("utf-8", "replace")


def post(method, license_type, date_str, lv1, dmv, only_weekend):
    """送一次表單 POST，回傳 HTML。"""
    fields = {
        "method": method, "secDateStr": "", "secId": "", "divId": "",
        "licenseTypeCode": license_type, "expectExamDateStr": date_str,
        "_onlyWeekend": "on", "dmvNoLv1": lv1, "dmvNo": dmv,
    }
    if only_weekend:
        fields["onlyWeekend"] = "true"
    data = urllib.parse.urlencode(fields).encode()
    req = urllib.request.Request(
        URL, data=data,
        headers={"Content-Type": "application/x-www-form-urlencoded"},
    )
    with _opener.open(req, timeout=30) as r:
        return r.read().decode("utf-8", "replace")


class TableGrab(HTMLParser):
    """抓出 class 含 tb_list_std 的結果表格，收集每列的儲存格文字。"""

    def __init__(self):
        super().__init__(convert_charrefs=True)
        self.rows = []
        self._row = None
        self._cell = None
        self._depth = 0

    def handle_starttag(self, tag, attrs):
        a = dict(attrs)
        if tag == "table":
            if self._depth or "tb_list_std" in a.get("class", ""):
                self._depth += 1
        elif self._depth:
            if tag == "tr":
                self._row = []
            elif tag in ("td", "th") and self._row is not None:
                self._cell = []

    def handle_endtag(self, tag):
        if not self._depth:
            return
        if tag == "table":
            self._depth -= 1
        elif tag in ("td", "th") and self._cell is not None:
            self._row.append(re.sub(r"\s+", " ", "".join(self._cell)).strip())
            self._cell = None
        elif tag == "tr" and self._row is not None:
            if self._row:
                self.rows.append(self._row)
            self._row = None

    def handle_data(self, d):
        if self._cell is not None:
            self._cell.append(d)


class OptionGrab(HTMLParser):
    """抓出指定 select 的 option 清單。"""

    def __init__(self, name):
        super().__init__(convert_charrefs=True)
        self.name = name
        self.opts = []
        self._in = False
        self._val = None
        self._txt = None

    def handle_starttag(self, tag, attrs):
        a = dict(attrs)
        if tag == "select" and a.get("name") == self.name:
            self._in = True
        elif tag == "option" and self._in:
            self._val = a.get("value", "")
            self._txt = []

    def handle_endtag(self, tag):
        if tag == "select":
            self._in = False
        elif tag == "option" and self._txt is not None:
            text = "".join(self._txt).strip()
            if self._val:
                self.opts.append((self._val, text))
            self._val = None
            self._txt = None

    def handle_data(self, d):
        if self._txt is not None:
            self._txt.append(d)


def roc(d):
    """date -> 民國日期字串，例 1150917"""
    return "%03d%02d%02d" % (d.year - 1911, d.month, d.day)


def parse_roc(text):
    """'115年9月17日 (星期四)' -> date(2026, 9, 17)，解析不出來回 None"""
    m = re.search(r"(\d+)年(\d+)月(\d+)日", text)
    if not m:
        return None
    y, mo, dy = (int(x) for x in m.groups())
    try:
        return datetime.date(y + 1911, mo, dy)
    except ValueError:
        return None


def parse_rows(page):
    """回傳 [(date, 日期文字, 場次說明, 名額 or None)]。名額 None 表示額滿。"""
    g = TableGrab()
    g.feed(page)
    out = []
    for row in g.rows:
        if len(row) < 3 or "考試日期" in row[0]:
            continue
        d = parse_roc(row[0])
        if not d:
            continue
        num = row[2].strip()
        out.append((d, row[0], row[1], int(num) if num.isdigit() else None))
    return out


def wanted(d, desc, seats, today):
    """套用 CONFIG 的過濾條件。"""
    if seats is None or seats < CONFIG["min_seats"]:
        return False
    if (d - today).days > CONFIG["days_max"]:
        return False
    if CONFIG["weekdays"] and d.weekday() not in CONFIG["weekdays"]:
        return False
    kw = CONFIG["session_filter"]
    if kw and kw not in desc:
        return False
    return True


def check(lv1, dmv, today):
    """查一個考場，回傳 (符合條件的場次, 全部場次)。每輪只花 1 個請求。"""
    start = today + datetime.timedelta(days=3)   # 報名截止是考照日前 3 日
    page = post("query", CONFIG["license_type"], roc(start), lv1, dmv,
                CONFIG["only_weekend"])
    rows = parse_rows(page)
    return [r for r in rows if wanted(r[0], r[2], r[3], today)], rows


def list_stations():
    print("查詢各監理所轄下的監理站代碼...\n")
    lv1 = OptionGrab("dmvNoLv1")
    lv1.feed(get())
    target = roc(datetime.date.today() + datetime.timedelta(days=30))
    for code, name in lv1.opts:
        print("[%s] %s" % (code, name))
        try:
            g = OptionGrab("dmvNo")
            g.feed(post("dmvOnChange", "3", target, code, "", False))
            for c, n in g.opts:
                print("      ('%s', '%s')  %s" % (code, c, n))
        except Exception as e:
            print("      查詢失敗: %s" % e)
        time.sleep(1.5)
    print("\n把要監控的 (區代碼, 站代碼) 填進 CONFIG['stations']")


def show_once():
    """查一次，把目前所有場次狀態印出來。"""
    today = datetime.date.today()
    print("報考照類: %s\n" % LICENSE_NAMES.get(CONFIG["license_type"],
                                              CONFIG["license_type"]))
    for lv1, dmv in CONFIG["stations"]:
        print("[%s-%s]" % (lv1, dmv))
        hits, rows = check(lv1, dmv, today)
        if not rows:
            print("   （查無場次）")
        for d, dtext, desc, seats in rows:
            mark = "有名額 %d 人" % seats if seats is not None else "額滿"
            star = " <<<" if (d, desc) in [(h[0], h[2]) for h in hits] else ""
            print("   %s (星期%s)  %-12s  %s%s"
                  % (d, WD[d.weekday()], mark, desc[:34], star))
        print()
        time.sleep(CONFIG["request_gap"])


def notify(hits):
    bar = "=" * 62
    print("\n%s\n有名額了！\n%s" % (bar, bar))
    for st, d, dtext, desc, n in hits:
        print("  %s  %s (星期%s)  可報名 %d 人"
              % (st, d, WD[d.weekday()], n))
        print("  %s\n" % desc[:90])
    print("立刻去報名: %s\n%s\n" % (URL, bar))

    if CONFIG["beep"]:
        try:
            import winsound
            for _ in range(6):
                winsound.Beep(1200, 220)
                winsound.Beep(900, 220)
        except Exception:
            print("\a")

    if CONFIG["open_browser"]:
        try:
            webbrowser.open(URL)
        except Exception:
            pass

    hook = CONFIG["discord_webhook"]
    if hook:
        lines = ["**%s** — %s (星期%s) — 可報名 **%d** 人"
                 % (st, d, WD[d.weekday()], n) for st, d, dtext, desc, n in hits]
        payload = {"content": "考照名額釋出\n" + "\n".join(lines) + "\n" + URL}
        try:
            urllib.request.urlopen(urllib.request.Request(
                hook, data=json.dumps(payload).encode(),
                headers={"Content-Type": "application/json"}), timeout=15)
        except Exception as e:
            print("  (Discord 推播失敗: %s)" % e)


def _hhmmss(s):
    return datetime.time(*map(int, s.split(":")))


def in_burst(now):
    if not CONFIG["burst_enabled"]:
        return False
    return _hhmmss(CONFIG["burst_start"]) <= now.time() <= _hhmmss(CONFIG["burst_end"])


def main():
    lic = CONFIG["license_type"]
    print("監控中: %s" % LICENSE_NAMES.get(lic, lic))
    print("考場: %s" % CONFIG["stations"])
    print("條件: 今天 +%d 天內, 至少 %d 個名額%s%s"
          % (CONFIG["days_max"], CONFIG["min_seats"],
             ", 只看星期" + "".join(WD[w] for w in CONFIG["weekdays"])
             if CONFIG["weekdays"] else "",
             ", 場次含「%s」" % CONFIG["session_filter"]
             if CONFIG["session_filter"] else ""))
    print("輪詢: 每 %d 秒；衝刺 %s-%s 每 %d 秒"
          % (CONFIG["sweep_interval"], CONFIG["burst_start"],
             CONFIG["burst_end"], CONFIG["burst_interval"])
          if CONFIG["burst_enabled"] else "輪詢: 每 %d 秒" % CONFIG["sweep_interval"])
    print("Ctrl+C 停止\n")

    # 記錄「上一輪有名額」的場次。只在「從沒有變成有」時通知，
    # 這樣場次被搶走後又被別人取消釋出時，還會再通知一次。
    prev = set()
    fails = 0

    while True:
        now = datetime.datetime.now()
        today = now.date()
        burst = in_burst(now)
        current, hits, ok = set(), [], True

        for lv1, dmv in CONFIG["stations"]:
            try:
                found, _ = check(lv1, dmv, today)
                fails = 0
            except Exception as e:
                fails += 1
                ok = False
                print("  %s 查詢失敗 (%s)，退避 %d 秒"
                      % (now.strftime("%H:%M:%S"), e, min(60, 5 * fails)))
                time.sleep(min(60, 5 * fails))
                continue

            for d, dtext, desc, n in found:
                key = (lv1, dmv, d, desc)
                current.add(key)
                if key not in prev:
                    hits.append(("%s-%s" % (lv1, dmv), d, dtext, desc, n))

            if len(CONFIG["stations"]) > 1:
                time.sleep(CONFIG["request_gap"])

        # 查詢失敗時不更新狀態，避免下一輪把舊名額誤判成「新釋出」
        if ok:
            prev = current

        if hits:
            notify(hits)
        else:
            print("  %s [%s] 無新釋出 (目前 %d 個場次有名額)"
                  % (datetime.datetime.now().strftime("%H:%M:%S"),
                     "衝刺" if burst else "巡邏", len(current)), flush=True)

        time.sleep(CONFIG["burst_interval"] if burst else CONFIG["sweep_interval"])


if __name__ == "__main__":
    try:
        if "--stations" in sys.argv:
            list_stations()
        elif "--once" in sys.argv:
            show_once()
        else:
            main()
    except KeyboardInterrupt:
        print("\n已停止")

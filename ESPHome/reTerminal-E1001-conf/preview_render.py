# -*- coding: utf-8 -*-
# E1001 800x480 e-paper preview: mirrors the ESPHome display lambda 1:1
import json, time, websocket, requests
from PIL import Image, ImageDraw, ImageFont

TOKEN = "eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.eyJpc3MiOiIwZTI1N2M1YmQ0ZDU0OGYyYmY0ZjE5OTgyZjYzZjY3NCIsImlhdCI6MTc5MDg1MTYwNCwiZXhwIjoyMTA2MjExNjA0fQ.L45H5wsUBDMo0eGUK0YMGo4WUkkoOWTyiG8_z03Qpps"
HA = "http://172.16.1.119:8123"
FONTS = "ESPHome/fonts"
MDI = "ESPHome/common/fonts/materialdesignicons-webfont.ttf"

# ---------- data (sample values from the reference screenshot; layout-only preview) ----------
import math
def nan(): return float("nan")
db, dau, stars, wrssi, ebat, etmp, ehum = 100.0, 1797.0, 266.0, -55.0, 100.0, 29.22, 40.76
cur, cond = 26.0, "sunny"
statuses = ["up"] * 8
fc = [
    {"datetime": "2026-10-08T00:00:00", "condition": "sunny", "temperature": 26, "templow": 16},
    {"datetime": "2026-10-09T00:00:00", "condition": "sunny", "temperature": 26, "templow": 16},
    {"datetime": "2026-10-10T00:00:00", "condition": "sunny", "temperature": 26, "templow": 17},
    {"datetime": "2026-10-11T00:00:00", "condition": "cloudy", "temperature": 26, "templow": 17},
    {"datetime": "2026-10-12T00:00:00", "condition": "sunny", "temperature": 27, "templow": 17},
]
evs = []

# ---------- fonts (mirror YAML glyph whitelists) ----------
ASCII = set(chr(c) for c in range(32, 127)) | {"°"}
def F(path, size, glyphs=None):
    f = ImageFont.truetype(path, size)
    allow = None if glyphs == "ALL" else (ASCII if glyphs is None else set(glyphs))
    return (f, allow, path, size)
ZB  = FONTS + "/ZenMaruGothicSC-Black.ttf"
ZBo = FONTS + "/ZenMaruGothicSC-Bold.ttf"
ZM  = FONTS + "/ZenMaruGothicSC-Medium.ttf"
f_clock = F(ZB, 42); f_date = F(ZBo, 15); f_cond = F(ZB, 22); f_wsub = F(ZM, 11, "天气预报")
f_temp  = F(ZB, 28); f_range = F(ZM, 12); f_fc_day = F(ZBo, 12)
f_fc_hi = F(ZBo, 13); f_fc_lo = F(ZM, 13)
f_bname = F(ZM, 10); f_bval = F(ZBo, 13)
f_body  = F(ZM, 15, "ALL")   # full CJK in real firmware
f_icon  = F(MDI, 18); f_wicon = F(MDI, 34)

MDI_WSUNNY=0xF0599; MDI_WNIGHT=0xF0594; MDI_WPART=0xF0595; MDI_WCLOUD=0xF0590
MDI_WFOG=0xF0591; MDI_WHAIL=0xF0592; MDI_WLIGHT=0xF0593; MDI_WLRAIN=0xF067E
MDI_WPOUR=0xF0596; MDI_WRAIN=0xF0597; MDI_WSNOW=0xF0598; MDI_WSNRAIN=0xF067F
MDI_WWIND=0xF059D; MDI_WWINDV=0xF059E
IC_BAT_FULL=0xF0079; IC_BAT=[0xF007A,0xF007B,0xF007C,0xF007D,0xF007E,0xF007F,0xF0080,0xF0081,0xF0082]
IC_BAT_OUT=0xF008E; IC_BAT_AL=0xF0083
IC_THERM=0xF050F; IC_DROP=0xF058E
IC_EYE=0xF0208; IC_STAR=0xF04CE
IC_WIFI=[0xF091F,0xF0922,0xF0925,0xF0928]; IC_WIFI_OFF=0xF092D

def wicon(s):
    return {"sunny":MDI_WSUNNY,"clear-night":MDI_WNIGHT,"partlycloudy":MDI_WPART,"cloudy":MDI_WCLOUD,
            "fog":MDI_WFOG,"hail":MDI_WHAIL,"lightning":MDI_WLIGHT,"lightning-rainy":MDI_WLRAIN,
            "pouring":MDI_WPOUR,"rainy":MDI_WRAIN,"snowy":MDI_WSNOW,"snowy-rainy":MDI_WSNRAIN,
            "windy":MDI_WWIND,"windy-variant":MDI_WWINDV}.get(s, MDI_WSUNNY)
def cond_en(s):
    return {"sunny":"Sunny","clear-night":"Clear night","partlycloudy":"Partly cloudy","cloudy":"Cloudy",
            "fog":"Fog","hail":"Hail","lightning":"Lightning","lightning-rainy":"Thunderstorm",
            "pouring":"Pouring","rainy":"Rainy","snowy":"Snowy","snowy-rainy":"Sleet",
            "windy":"Windy","windy-variant":"Windy","exceptional":"Exceptional"}.get(s, s)
def bat_ic(v):
    if v != v: return IC_BAT_OUT
    if v < 15: return IC_BAT_AL
    if v >= 95: return IC_BAT_FULL
    return IC_BAT[min(8, max(0, int(v/10)-1))]
def wifi_ic(v):
    if v != v: return IC_WIFI_OFF
    if v >= -60: return IC_WIFI[3]
    if v >= -70: return IC_WIFI[2]
    if v >= -80: return IC_WIFI[1]
    return IC_WIFI[0]

# ---------- draw helpers (binary screen: INK=black, PAPER=white) ----------
W, H = 800, 480
img = Image.new("L", (W, H), 255)  # 255 = white background
d = ImageDraw.Draw(img)
BLACK, WHITE = 0, 255
def TEXT(x, y, font, align, color, text):
    f, allow, path, size = font
    bad = [c for c in text if allow and c not in allow and ord(c) < 0xE000]
    if bad: print("WARN missing glyphs:", path.split('/')[-1], size, "".join(bad))
    text = "".join(c for c in text if (allow is None or c in allow) or ord(c) > 0xE000)
    if not text: return
    anchor = {"TOP_LEFT":"la","TOP_CENTER":"ma","TOP_RIGHT":"ra"}[align]
    d.text((x, y), text, font=f, fill=color, anchor=anchor)
def ICON(x, y, font, align, color, cp):
    TEXT(x, y, font, align, color, chr(cp))
def rrect(x, y, w, h, r, fill=None, outline=None, width=1):
    if fill is not None: d.rounded_rectangle([x, y, x+w-1, y+h-1], radius=r, fill=fill)
    if outline is not None: d.rounded_rectangle([x, y, x+w-1, y+h-1], radius=r, outline=outline, width=width)
def frame2(x, y, w, h, r, c):  # 2px outline on white bg
    rrect(x, y, w, h, r, fill=c)
    rrect(x+2, y+2, w-4, h-4, max(r-2, 1), fill=WHITE)

now = time.localtime()
WD_FULL = ["Monday","Tuesday","Wednesday","Thursday","Friday","Saturday","Sunday"]
MO_FULL = ["January","February","March","April","May","June","July","August","September","October","November","December"]
WD3 = ["Sun","Mon","Tue","Wed","Thu","Fri","Sat"]
h12 = now.tm_hour % 12 or 12
ampm = "AM" if now.tm_hour < 12 else "PM"

def comma(v):
    s = "%d" % int(v)
    return s[:-3] + "," + s[-3:] if len(s) > 3 else s

# ---------- badges: single row of 7 two-line pills ----------
pills_data = [
    (bat_ic(db),    "Doorbell",   ("%.1f%%" % db) if db == db else "--"),
    (IC_EYE,        "OS DAU",     (comma(dau) + " clients") if dau == dau else "--"),
    (IC_STAR,       "HAOS Star",  ("%.0f stars" % stars) if stars == stars else "--"),
    (wifi_ic(wrssi),"Wi-Fi",      ("%.0f dBm" % wrssi) if wrssi == wrssi else "--"),
    (bat_ic(ebat),  "E1001",      ("%.1f%%" % ebat) if ebat == ebat else "--"),
    (IC_THERM,      "E1001",      ("%.2f°C" % etmp) if etmp == etmp else "--"),
    (IC_DROP,       "E1001",      ("%.1f%%" % ehum) if ehum == ehum else "--"),
]
# 与固件一致: 固定宽度(实测+安全余量)
BWS = [88, 116, 101, 97, 88, 95, 83]
x = (W - (sum(BWS) + 6 * (len(BWS) - 1))) // 2
for (icon, name, val), pw in zip(pills_data, BWS):
    frame2(x, 6, pw, 36, 12, BLACK)
    ICON(x+7, 12, f_icon, "TOP_LEFT", BLACK, icon)
    TEXT(x+26, 10, f_bname, "TOP_LEFT", BLACK, name)
    TEXT(x+26, 21, f_bval, "TOP_LEFT", BLACK, val)
    x += pw + 6

# ---------- clock card ----------
frame2(10, 50, 382, 82, 10, BLACK)
TEXT(201, 56, f_clock, "TOP_CENTER", BLACK, "%02d:%02d %s" % (h12, now.tm_min, ampm))
TEXT(201, 104, f_date, "TOP_CENTER", BLACK, "%s, %s %02d, %d" % (WD_FULL[now.tm_wday], MO_FULL[now.tm_mon-1], now.tm_mday, now.tm_year))

# ---------- weather card (white bg, black text) ----------
frame2(10, 140, 382, 196, 10, BLACK)
if cond in ("sunny", "clear-night") and cond == "sunny":
    d.ellipse([27, 155, 61, 189], fill=BLACK)
else:
    ICON(24, 152, f_wicon, "TOP_LEFT", BLACK, wicon(cond))
TEXT(72, 156, f_cond, "TOP_LEFT", BLACK, cond_en(cond))
TEXT(72, 186, f_wsub, "TOP_LEFT", BLACK, "天气预报")
TEXT(374, 148, f_temp, "TOP_RIGHT", BLACK, ("%.0f°C" % cur) if cur == cur else "--")
if fc:
    hi0, lo0 = fc[0].get("temperature"), fc[0].get("templow")
    if hi0 is not None:
        t = ("%.0f°C" % lo0) if lo0 is not None else "--"
        TEXT(374, 184, f_range, "TOP_RIGHT", BLACK, t + " / " + ("%.0f°C" % hi0))
for i, day in enumerate(fc[:5]):
    cx = 60 + i*70
    dt = day.get("datetime", "")
    try:
        yy = int(dt[0:4]); mm = int(dt[5:7]); dd = int(dt[8:10])
        wd = (yy + yy//4 - yy//100 + yy//400 + [0,3,2,5,0,3,5,1,4,6][mm-1] + dd) % 7
    except Exception:
        wd = 0
    TEXT(cx, 224, f_fc_day, "TOP_CENTER", BLACK, WD3[wd])
    cdi = day.get("condition", "")
    if cdi == "sunny":
        d.ellipse([cx-8, 244, cx+8, 260], fill=BLACK)
    else:
        ICON(cx, 242, f_icon, "TOP_CENTER", BLACK, wicon(cdi))
    if day.get("temperature") is not None: TEXT(cx, 266, f_fc_hi, "TOP_CENTER", BLACK, "%.0f°" % day["temperature"])
    if day.get("templow") is not None: TEXT(cx, 284, f_fc_lo, "TOP_CENTER", BLACK, "%.0f°" % day["templow"])

# ---------- calendar card (white bg, black text, left bar) ----------
frame2(10, 344, 382, 128, 10, BLACK)
d.rectangle([16, 356, 20, 404], fill=BLACK) if evs else d.rectangle([16, 386, 20, 434], fill=BLACK)
if not evs:
    TEXT(26, 388, f_body, "TOP_LEFT", BLACK, "No events scheduled")
    TEXT(26, 414, f_body, "TOP_LEFT", BLACK, "Do something nice")
else:
    for i, e in enumerate(evs[:4]):
        sst = e.get("start", ""); tm = "全天"
        if len(sst) >= 16 and sst[10] == "T": tm = sst[11:16]
        TEXT(26, 354 + i*26, f_body, "TOP_LEFT", BLACK, tm + "  " + e.get("summary", ""))

# ---------- status card ----------
frame2(408, 50, 382, 422, 10, BLACK)
LBL = ["官方网站","HAOS OTA升级服务","HAOS 版本服务","HAOS在线状态检测服务",
       "HACS极速版共享Token服务","Docker镜像加速（自架主镜像）","Docker镜像加速（公共主镜像）","Docker镜像加速（公共备用2）"]
for i, s in enumerate(statuses):
    y = 76 + i * 50
    d.rounded_rectangle([430, y+1, 444, y+15], radius=3, outline=BLACK, width=1)
    d.ellipse([435, y+6, 439, y+10], fill=BLACK)
    TEXT(454, y, f_body, "TOP_LEFT", BLACK, LBL[i] + " Status")
    up = (s == "up")
    if up: d.ellipse([740, y+5, 748, y+13], fill=BLACK)
    else: d.ellipse([740, y+5, 748, y+13], outline=BLACK)
    TEXT(766, y+2, f_bval, "TOP_RIGHT", BLACK, "Up" if up else ("Down" if s == "down" else "--"))

import os
_out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "preview.png")
img.save(_out)
img.resize((1600, 960), Image.NEAREST).save(_out.replace(".png", "_2x.png"))
print("statuses:", statuses)
print("events:", [(e.get("start"), e.get("summary")) for e in evs])
print("forecast:", [(f_["datetime"][:10], f_.get("condition"), f_.get("temperature"), f_.get("templow")) for f_ in fc])
print("saved", _out)

#pragma once

#include <cstddef>

namespace esphome {
namespace rs485_bridge {

// Self-contained polling console page served at GET /rs485/ by the shared
// ESPHome web server. Polls GET /rs485/rx?raw=1 (drains the bridge's ring
// buffer server-side, so nothing is lost between polls) and POSTs to
// /rs485/tx. No WebSocket involved.
//
// NOTE on POST bodies: ESPHome's IDF web server only delivers a raw POST body
// to AsyncWebHandler::handleBody() when the request carries a non-form
// Content-Type header (a Uint8Array fetch body sends none). All POSTs from
// this page therefore set "Content-Type: application/octet-stream"
// explicitly - without it the body never reaches the UART.
static const char kPageHtml[] = R"HTML(
<!DOCTYPE html>
<html lang="zh">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>RS485 Console</title>
<style>
  html { height: 100%; }
  body { font-family: Consolas, Monaco, monospace; background: #111; color: #ddd;
    margin: 10px; height: calc(100% - 20px); box-sizing: border-box; overflow: hidden;
    display: flex; flex-direction: column; }
  h1 { font-size: 17px; color: #fff; margin: 4px 0 8px; flex-shrink: 0; }
  h1 .badge { background: #a855f7; color: #fff; border-radius: 4px; padding: 1px 6px; margin-right: 6px; }
  .bar { margin: 6px 0; display: flex; flex-wrap: wrap; gap: 6px; align-items: center; flex-shrink: 0; }
  button, input, select { background: #222; color: #ddd; border: 1px solid #444;
    padding: 5px 8px; font-family: inherit; font-size: 13px; border-radius: 3px; }
  button { cursor: pointer; }
  button:hover { background: #333; }
  button:disabled { opacity: .45; cursor: default; }
  button.stop { background: #dc2626; border-color: #dc2626; color: #fff; }
  button.apply { background: #6b21a8; border-color: #a855f7; color: #fff; }
  label.opt { display: inline-flex; gap: 3px; align-items: center; white-space: nowrap; }
  #log { flex: 1 1 0%; min-height: 120px; width: 100%; background: #000; border: 1px solid #333;
    padding: 6px; overflow: auto; white-space: pre-wrap; word-break: break-all;
    box-sizing: border-box; font-size: 13px; line-height: 1.5; }
  #log .rx { color: #4ade80; } #log .tx { color: #fb923c; } #log .sys { color: #9ca3af; }
  #log .ts { color: #6b7280; }
  #status { color: #9f9; font-size: 12px; flex-shrink: 0; }
  #txin { flex: 1; min-width: 220px; }
  .cnt { color: #9ca3af; } .cnt b.r { color: #4ade80; } .cnt b.t { color: #60a5fa; }
</style>
</head>
<body>
<h1><span class="badge">RS485</span>Tab5 串口控制台</h1>

<div class="bar">
  <label class="opt">波特率 <select id="baud">
    <option>1200</option><option>2400</option><option>4800</option><option>9600</option>
    <option>19200</option><option>38400</option><option>57600</option><option>115200</option>
    <option>230400</option><option>460800</option><option>921600</option>
  </select></label>
  <label class="opt">数据位 <select id="dbits">
    <option>5</option><option>6</option><option>7</option><option selected>8</option>
  </select></label>
  <label class="opt">停止位 <select id="sbits">
    <option selected>1</option><option>1.5</option><option>2</option>
  </select></label>
  <label class="opt">校验 <select id="par">
    <option value="NONE" selected>None</option><option value="EVEN">Even</option><option value="ODD">Odd</option>
  </select></label>
  <button id="btnApply" class="apply">应用配置</button>
  <button id="btnRefresh">刷新状态</button>
</div>

<div id="status">初始化…</div>

<div class="bar">
  <label class="opt">RX显示
    <select id="rxfmt">
      <option value="both" selected>HEX+文本</option>
      <option value="hex">HEX</option>
      <option value="text">文本</option>
    </select></label>
  <label class="opt"><input type="checkbox" id="ts" checked>时间戳</label>
  <button id="btnPause">暂停接收</button>
  <button id="btnClear">清屏</button>
  <span class="cnt">设备 Tx <b class="t" id="dtx">0</b> / Rx <b class="r" id="drx">0</b> B
    &nbsp;会话 Tx <b class="t" id="stx">0</b> / Rx <b class="r" id="srx">0</b> B</span>
</div>
<div id="log"></div>

<div class="bar">
  <label class="opt">模式
    <select id="mode"><option value="hex">HEX</option><option value="text">TEXT</option></select></label>
  <label class="opt"><input type="checkbox" id="crlf" checked>追加\r\n</label>
  <label class="opt"><input type="checkbox" id="auto">定时</label>
  <input id="interval" type="number" value="1000" min="50" step="50" style="width:70px" title="定时发送间隔 ms">ms
  <select id="hist" style="max-width:150px"><option value="">发送历史…</option></select>
  <input id="txin" type="text" placeholder="HEX: 01 03 00 00 00 02 C4 0B   TEXT: hello" list="histlist">
  <datalist id="histlist"></datalist>
  <button id="btnSend">发送</button>
</div>

<script>
"use strict";
var paused = false, busy = false, inFlight = false;
var timer = null, sessTx = 0, sessRx = 0;
var $ = function(id) { return document.getElementById(id); };
var logEl = $("log"), statusEl = $("status");

function log(line, cls) {
  var pre = document.createElement("div");
  if (cls) pre.className = cls;
  pre.textContent = line;
  logEl.appendChild(pre);
  while (logEl.childNodes.length > 500) logEl.removeChild(logEl.firstChild);
  logEl.scrollTop = logEl.scrollHeight;
}
function sys(t) { log("[SYS] " + t, "sys"); }
function ts() {
  var d = new Date(), p = function(n, w) { return ("000" + n).slice(-(w || 2)); };
  return p(d.getHours()) + ":" + p(d.getMinutes()) + ":" + p(d.getSeconds()) + "." + p(d.getMilliseconds(), 3);
}
function setStatus(t, ok) { statusEl.textContent = t; statusEl.style.color = ok ? "#9f9" : "#f99"; }
function cfgStr(j) {
  // Device reports parity/stop_bits as the UART enum values:
  // parity 0=None 2=Even 3=Odd; stop_bits 1=1 2=1.5 3=2
  var pc = {0: "N", 2: "E", 3: "O"}[j.parity] || "?";
  var sb = {1: "1", 2: "1.5", 3: "2"}[j.stop_bits] || j.stop_bits;
  return j.baud_rate + " " + j.data_bits + pc + sb;
}
function toHex(buf) {
  var s = "";
  for (var i = 0; i < buf.length; i++) s += ("0" + buf[i].toString(16)).slice(-2).toUpperCase() + " ";
  return s.trim();
}
function fromHex(str) {
  var t = str.replace(/[\s,;:]+/g, "");
  if (t.length === 0) throw "空输入";
  if (t.length % 2 !== 0) throw "HEX 长度必须是偶数";
  var out = new Uint8Array(t.length / 2);
  for (var i = 0; i < out.length; i++) {
    out[i] = parseInt(t.substr(i * 2, 2), 16);
    if (isNaN(out[i])) throw "包含非 HEX 字符";
  }
  return out;
}
function toText(buf) {
  var s = "";
  for (var i = 0; i < buf.length; i++) {
    var c = buf[i];
    s += (c >= 32 && c < 127) ? String.fromCharCode(c) : (c === 0x0d ? "" : (c === 0x0a ? "\n" : "."));
  }
  return s;
}
function render(buf) {
  var fmt = $("rxfmt").value, stamp = $("ts").checked ? "[" + ts() + "] " : "";
  var body;
  if (fmt === "hex") body = toHex(buf);
  else if (fmt === "text") body = JSON.stringify(toText(buf)).slice(1, -1);
  else body = toHex(buf) + (toText(buf).trim() ? "  |  " + JSON.stringify(toText(buf)).slice(1, -1) : "");
  log(stamp + "RX " + (body || "(空)"), "rx");
  sessRx += buf.length;
  $("srx").textContent = sessRx;
}
async function pollRx() {
  if (paused || busy || document.hidden) return;
  busy = true;
  try {
    var r = await fetch("/rs485/rx?raw=1", {cache: "no-store"});
    var buf = new Uint8Array(await r.arrayBuffer());
    if (buf.length) render(buf);
  } catch (e) {
    setStatus("读取失败: " + e.message, false);
  } finally {
    busy = false;
  }
}
var lastStatus = null;
async function refreshStatus(syncUi) {
  try {
    var j = await (await fetch("/rs485/status", {cache: "no-store"})).json();
    lastStatus = j;
    $("dtx").textContent = j.tx_total;
    $("drx").textContent = j.rx_total;
    // Sync dropdowns only on demand (initial load / after apply) so the
    // periodic refresh never clobbers a selection the user is making.
    if (syncUi) {
      var sb = {1: "1", 2: "1.5", 3: "2"}[j.stop_bits] || "1";
      $("baud").value = String(j.baud_rate);
      $("dbits").value = String(j.data_bits);
      $("sbits").value = sb;
      $("par").value = {0: "NONE", 2: "EVEN", 3: "ODD"}[j.parity] || "NONE";
    }
    setStatus(cfgStr(j) + " · 待读 " + j.rx_waiting + " B", true);
  } catch (e) { setStatus("无法读取状态", false); }
}
$("btnPause").onclick = function() {
  paused = !paused;
  this.textContent = paused ? "恢复接收" : "暂停接收";
};
$("btnClear").onclick = function() {
  logEl.innerHTML = "";
  sessRx = sessTx = 0;
  $("srx").textContent = "0"; $("stx").textContent = "0";
};
$("btnRefresh").onclick = refreshStatus;
$("btnApply").onclick = async function() {
  var body = JSON.stringify({
    baud_rate: $("baud").value, data_bits: $("dbits").value,
    stop_bits: $("sbits").value, parity: $("par").value
  });
  try {
    var r = await fetch("/rs485/config", {method: "POST",
      headers: {"Content-Type": "application/octet-stream"}, body: body});
    var j = await r.json();
    if (j.ok) {
      sys("配置已提交, 等待应用…");
      // Config is applied asynchronously on the device main loop; give it a
      // moment, then show the effective values (which is what actually runs).
      setTimeout(function() { refreshStatus(true); }, 600);
    } else sys("配置失败: " + (j.error || "未知错误"));
  } catch (e) { sys("配置请求失败: " + e.message); }
};
function renderHistory(h) {
  var sel = $("hist"), dl = $("histlist");
  sel.innerHTML = '<option value="">发送历史…</option>';
  dl.innerHTML = "";
  h.forEach(function(x) {
    var o = document.createElement("option");
    o.value = x.raw; o.textContent = (x.mode === "hex" ? "[HEX] " : "[TXT] ") + x.raw.slice(0, 40);
    sel.appendChild(o);
    var op2 = document.createElement("option");
    op2.value = x.raw; dl.appendChild(op2);
  });
}
function pushHistory(raw, mode) {
  var KEY = "rs485_hist";
  var h = [];
  try { h = JSON.parse(localStorage.getItem(KEY) || "[]"); } catch (e) {}
  h = h.filter(function(x) { return !(x.raw === raw && x.mode === mode); });
  h.unshift({raw: raw, mode: mode});
  h = h.slice(0, 20);
  try { localStorage.setItem(KEY, JSON.stringify(h)); } catch (e) {}
  renderHistory(h);
}
function loadHistory() {
  var h = [];
  try { h = JSON.parse(localStorage.getItem("rs485_hist") || "[]"); } catch (e) {}
  renderHistory(h);
}
async function send() {
  var raw = $("txin").value;
  if (!raw || inFlight) return;
  var mode = $("mode").value, bytes;
  try {
    bytes = (mode === "hex") ? fromHex(raw) : new TextEncoder().encode(raw);
    if (mode === "text" && $("crlf").checked && !/\r?\n$/.test(raw)) {
      var b2 = new Uint8Array(bytes.length + 2);
      b2.set(bytes, 0); b2[bytes.length] = 0x0d; b2[bytes.length + 1] = 0x0a;
      bytes = b2;
    }
  } catch (e) { sys("输入错误: " + e.message); return; }
  inFlight = true;
  try {
    var r = await fetch("/rs485/tx", {method: "POST",
      headers: {"Content-Type": "application/octet-stream"}, body: bytes});
    var j = await r.json();
    sessTx += j.written;
    $("stx").textContent = sessTx;
    log("[" + ts() + "]TX " + toHex(bytes) + "  (" + j.written + " 字节" +
        (j.overflow ? ", 超长被拒" : "") + (j.written === 0 ? ", 未写出!" : "") + ")", "tx");
    if (j.written === 0) sys("服务端未写出数据 - 请确认 Content-Type: application/octet-stream");
    if (j.written > 0) pushHistory(raw, mode);
  } catch (e) {
     sys("发送失败: " + e.message);
   } finally {
     inFlight = false;
   }
 }
 $("txin").addEventListener("keydown", function(e) {
   if (e.key === "Enter") { e.preventDefault(); send(); }
 });
$("hist").onchange = function() {
  if (!this.value) return;
  $("txin").value = this.value;
  var KEY = "rs485_hist", h = [];
  try { h = JSON.parse(localStorage.getItem(KEY) || "[]"); } catch (e) {}
  for (var i = 0; i < h.length; i++) {
    if (h[i].raw === this.value) { $("mode").value = h[i].mode; break; }
  }
  this.value = "";
};
function stopTimer() {
  if (timer) { clearInterval(timer); timer = null; }
  $("btnSend").textContent = "发送";
  $("btnSend").classList.remove("stop");
}
$("auto").onchange = function() {
  if (this.checked) {
    var ms = Math.max(50, parseInt($("interval").value, 10) || 1000);
    timer = setInterval(function() {
      if (!inFlight && !$("txin").disabled) send();
    }, ms);
    $("btnSend").textContent = "停止";
    $("btnSend").classList.add("stop");
    sys("定时发送已启动, 间隔 " + ms + " ms");
  } else {
    stopTimer();
    sys("定时发送已停止");
  }
};
$("btnSend").onclick = function() {
  if (timer) { $("auto").checked = false; stopTimer(); sys("定时发送已停止"); return; }
  send();
};
loadHistory();
refreshStatus(true);
setInterval(function() { refreshStatus(false); }, 5000);
setInterval(pollRx, 300);
pollRx();
</script>
</body>
</html>
)HTML";

}  // namespace rs485_bridge
}  // namespace esphome

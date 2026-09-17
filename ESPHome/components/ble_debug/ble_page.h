#pragma once

#include <cstddef>

namespace esphome {
namespace ble_debug {

// 仿 https://ble.doiot.cn/ 的终端式 BLE 调试页面（全屏布局，可交互服务树）。
// 挂在 ESPHome 共享 web 服务器的 GET /ble/ 上，纯轮询 + localStorage 实现。
// 日志以原始字节事件流下发，由前端按 显示格式/字符编码 渲染。
static const char kPageHtml[] = R"HTML(<!DOCTYPE html>
<html lang="zh">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>BLE 调试工具</title>
<link rel="icon" href="data:,">
<style>
:root { --bg:#0d1117; --panel:#161b22; --border:#30363d; --fg:#c9d1d9; --dim:#8b949e;
        --blue:#58a6ff; --green:#4ade80; --orange:#f59e0b; --red:#f85149; --purple:#bc8cff; }
* { box-sizing: border-box; }
html, body { height:100%; }
body { margin:0; background:var(--bg); color:var(--fg);
       font-family: system-ui, -apple-system, "Segoe UI", Roboto, sans-serif; font-size:14px;
       display:flex; flex-direction:column; height:100vh; overflow:hidden; }
.mono { font-family: Consolas, Monaco, monospace; }
header { flex:none; display:flex; align-items:center; gap:10px; padding:8px 14px;
         background:var(--panel); border-bottom:1px solid var(--border); flex-wrap:wrap; }
header .logo { width:26px; height:26px; border-radius:6px; background:var(--blue); color:#fff;
         display:flex; align-items:center; justify-content:center; font-weight:bold; }
header h1 { font-size:16px; margin:0; }
.dot { width:10px; height:10px; border-radius:50%; background:#666; display:inline-block; }
.dot.ok { background:var(--green); box-shadow:0 0 6px var(--green); }
.dot.scan { background:var(--blue); animation:pulse 1s infinite; }
.dot.bad { background:var(--red); }
@keyframes pulse { 50% { opacity:.4; } }
#sttext { color:var(--dim); }
#info { color:var(--dim); font-size:12px; margin-left:auto; }
.layout { flex:1; display:flex; gap:0; padding:10px 14px; min-height:0; overflow:hidden; }
.col-left { width:300px; flex:none; display:flex; flex-direction:column; gap:10px; min-height:0; }
.col-mid { flex:1; min-width:0; display:flex; flex-direction:column; gap:10px; min-height:0; }
.col-right { width:340px; flex:none; display:flex; flex-direction:column; gap:10px; min-height:0; }
.divider { width:8px; flex:none; cursor:col-resize; background:transparent; border-radius:4px;
        z-index:5; }
.divider:hover, .divider.active { background:var(--border); }
.divider-h { height:8px; flex:none; cursor:row-resize; background:transparent; border-radius:4px; z-index:5; }
.divider-h:hover, .divider-h.active { background:var(--border); }
@media (max-width:1000px){
  body { overflow:auto; height:auto; }
  .layout { flex-direction:column; gap:10px; overflow:visible; }
  .col-left, .col-right { width:100% !important; }
  .divider, .divider-h { display:none; }
  #term { height:38vh; flex:none; }
  .cmd-list { max-height:38vh; }
  #scanlist { max-height:28vh; }
}
.panel { flex:none; display:flex; flex-direction:column; min-height:0;
         background:var(--panel); border:1px solid var(--border); border-radius:8px; overflow:hidden; }
.panel.grow { flex:1; }
.panel > .hd { padding:7px 12px; border-bottom:1px solid var(--border); font-weight:600;
         display:flex; align-items:center; gap:8px; flex-wrap:wrap; }
.panel > .bd { padding:10px 12px; flex:1; min-height:0; display:flex; flex-direction:column; overflow:auto; }
button, input, select, textarea { background:#21262d; color:var(--fg); border:1px solid var(--border);
         border-radius:6px; padding:6px 10px; font-size:13px; font-family:inherit; }
button { cursor:pointer; } button:hover { background:#30363d; } button:active { transform:translateY(1px); }
button.pri { background:#1f6feb; border-color:#1f6feb; color:#fff; }
button.pri:hover { background:#388bfd; }
button.warn { background:#9e2c2c; border-color:#b62324; color:#fff; }
button.mini { padding:3px 8px; font-size:12px; }
button:disabled { opacity:.45; cursor:default; }
input[type=text], textarea { width:100%; }
.row { display:flex; gap:8px; align-items:center; flex-wrap:wrap; margin-bottom:8px; }
.row:last-child { margin-bottom:0; }
.grow { flex:1; min-width:100px; }
#scanlist { max-height:210px; overflow:auto; }
.srow { display:flex; gap:8px; align-items:center; padding:4px 8px; border-radius:6px;
        cursor:pointer; border:1px solid transparent; }
.srow:hover { background:#21262d; border-color:var(--border); }
.srow .idx { color:var(--dim); width:30px; flex:none; }
.srow .rssi { color:var(--purple); width:56px; flex:none; }
.srow .mac { color:var(--blue); width:128px; flex:none; }
.srow .nm { flex:1; min-width:70px; overflow:hidden; text-overflow:ellipsis; white-space:nowrap; }
.srow .sv { color:var(--dim); font-size:11px; max-width:34%; overflow:hidden; text-overflow:ellipsis; white-space:nowrap; }
.tag { background:#1f6feb33; color:var(--blue); border-radius:4px; padding:0 4px; font-size:11px; flex:none; }
#term { flex:1; min-height:160px; overflow-y:auto; background:#090c10; padding:8px 10px;
        border-radius:6px; border:1px solid var(--border); white-space:pre-wrap; word-break:break-all; }
#term .rx { color:var(--green); }
#term .tx { color:var(--blue); }
#term .sy { color:var(--orange); }
label.chk { display:inline-flex; align-items:center; gap:4px; color:var(--dim); cursor:pointer; }
#svcs { flex:1; min-height:80px; overflow:auto; }
.svc-block { border:1px solid var(--border); border-radius:6px; margin-bottom:8px; overflow:hidden; }
.svc-hd { padding:5px 8px; background:#1c2331; font-weight:600; font-size:13px; }
.svc-hd .fu { color:var(--dim); font-weight:400; font-size:11px; margin-left:6px; }
.chr-row { display:flex; align-items:center; gap:6px; padding:4px 8px; border-top:1px solid #21262d;
        flex-wrap:wrap; }
.chr-row:hover { background:#1c2331; }
.chr-row .cname { color:var(--green); font-size:12.5px; flex:none; min-width:64px; }
.chr-row .cu { color:var(--blue); font-size:12px; cursor:pointer; }
.chr-row .ch { color:var(--dim); font-size:11px; flex:none; }
.chr-row .props { font-size:10px; flex:none; }
.chr-row .props span { border-radius:4px; padding:0 4px; margin-right:2px; }
.p-read { background:#23863633; color:var(--green); }
.p-write { background:#9e6a0333; color:var(--orange); }
.p-notify { background:#1f6feb33; color:var(--blue); }
.p-ind { background:#bc8cff33; color:var(--purple); }
.chr-row button.on { background:#238636; border-color:#238636; color:#fff; }
.chr-row .cval { color:var(--dim); font-size:12px; overflow:hidden; text-overflow:ellipsis;
        white-space:nowrap; }
.chr-row.fresh .cval { color:var(--green); font-weight:600; }
.wform { display:flex; gap:6px; padding:5px 8px; background:#10151c; border-radius:6px;
        margin:2px 8px 4px 8px; border:1px dashed var(--border); }
.desc { color:var(--dim); font-size:11px; padding:1px 8px 3px 22px; }
#sendbar { flex:none; background:var(--panel); border-top:1px solid var(--border); padding:10px 14px; }
#sendbar .inner { display:flex; gap:8px; align-items:flex-end; }
#sendbar textarea { height:64px; }
.dim { color:var(--dim); font-size:12px; }
a { color:var(--blue); }
.stat { color:var(--dim); font-size:12px; }
.stat b { color:var(--fg); }
.tabs { display:flex; width:100%; }
.tabs button { flex:1; border-radius:0; border:none; border-bottom:2px solid transparent;
        background:transparent; color:var(--dim); padding:8px; }
.tabs button.active { color:var(--fg); border-bottom-color:var(--blue); }
.cmd-row { display:flex; align-items:center; gap:6px; padding:4px 6px; border-radius:6px;
        border:1px solid transparent; }
.cmd-row:hover { background:#21262d; border-color:var(--border); }
.cmd-row .cn { color:var(--blue); cursor:pointer; flex:none; width:40%; overflow:hidden;
        text-overflow:ellipsis; white-space:nowrap; font-size:12px; }
.cmd-row .cc { flex:1; min-width:0; color:var(--green); cursor:pointer; overflow:hidden;
        text-overflow:ellipsis; white-space:nowrap; font-size:12px; }
.cmd-row.hex .cc { color:var(--red); }
.cmd-row .cf { color:var(--dim); font-size:10px; flex:none; }
.cmd-list { flex:1; min-height:120px; overflow:auto; }
#paneCmd, #paneHist { flex:1; min-height:0; display:flex; flex-direction:column; }
.toolbar { display:flex; gap:6px; flex-wrap:wrap; margin-bottom:8px; }
.toolbar select { flex:1; min-width:90px; }
.modal-bg { position:fixed; inset:0; background:rgba(0,0,0,.6); display:none; z-index:50;
        align-items:center; justify-content:center; }
.modal-bg.show { display:flex; }
.modal { background:var(--panel); border:1px solid var(--border); border-radius:10px;
        padding:16px; width:360px; max-width:92vw; }
.modal h3 { margin:0 0 10px; }
.modal label { color:var(--dim); font-size:12px; display:block; margin:8px 0 3px; }
</style>
</head>
<body>
<header>
  <div class="logo">B</div>
  <h1>BLE 调试工具 <span class="dim" style="font-size:11px">v3</span></h1>
  <span class="dot" id="dot"></span><span id="sttext">连接中...</span>
  <span id="info"></span>
  <button class="mini dim" id="bReboot">重启</button>
  <a href="/" class="dim">原生页</a>
</header>

<div class="layout">
<div class="col-left">
<div class="panel" id="scanPanel">
  <div class="hd">BLE 扫描</div>
  <div class="row" style="margin:8px 10px 0">
    <button class="pri" id="bScan" style="flex:1">开始扫描</button>
    <button id="bStop" disabled>停止</button>
  </div>
  <div class="row" style="margin:6px 10px 0">
    <input type="text" id="iAddr" class="mono" style="width:110px" placeholder="MAC或序号">
    <button id="bConnect">连接</button>
    <button id="bDisconnect">断开</button>
  </div>
  <div class="row" style="margin:6px 10px 0">
    <input type="text" id="iFN" class="grow" placeholder="名称/MAC过滤">
    <input type="text" id="iFR" style="width:64px" placeholder="RSSI≥">
  </div>
  <div class="bd" style="padding-top:6px"><div id="scanlist" class="mono" style="flex:1; min-height:60px; max-height:none"><span class="dim">（尚未扫描）</span></div></div>
</div>

<div class="divider-h" id="divH"></div>

<div class="panel grow">
  <div class="hd">服务与特征 <span class="dim" style="font-weight:400">（点按钮即操作）</span></div>
  <div class="bd">
    <div class="row">
      <button class="mini" id="bRead">读取目标</button>
      <button class="mini" id="bNotify">监听目标</button>
      <button class="mini" id="bPair">配对</button>
      <select class="mini" id="sMtu" title="本地MTU（下次连接生效）">
        <option value="">MTU</option><option value="23">23</option><option value="64">64</option>
        <option value="131">131</option><option value="247">247</option><option value="517">517</option>
      </select>
    </div>
    <div class="row" style="margin-bottom:4px">
      <span class="dim">目标: <span id="tgt">自动</span></span>
    </div>
    <div class="row" style="flex:1; min-height:0; margin-bottom:0; display:flex"><div id="svcs" class="mono"><span class="dim">（未连接）</span></div></div>
  </div>
</div>
</div>

<div class="divider" id="divL"></div>
<div class="col-mid">
<div class="panel grow">
  <div class="hd">收发终端
    <span style="flex:1"></span>
    <select id="sDisp" title="显示格式"><option value="HEX">HEX</option><option value="TEXT">TEXT</option></select>
    <select id="sCs" title="字符编码"><option value="utf-8">UTF-8</option><option value="gbk">GBK</option></select>
    <label class="chk"><input type="checkbox" id="cTs" checked>时间戳</label>
    <label class="chk"><input type="checkbox" id="cEcho" checked>显示发送</label>
    <label class="chk"><input type="checkbox" id="cAuto" checked>自动滚动</label>
    <button class="mini" id="bCopy">复制</button>
    <button class="mini" id="bExp">导出</button>
    <button class="mini" id="bClear">清空</button>
  </div>
  <div class="bd">
    <div id="term" class="mono"></div>
    <div class="row" style="margin:6px 0 0">
      <span class="stat">Rx: <b id="stRx">0</b></span>
      <span class="stat">Tx: <b id="stTx">0</b></span>
      <span style="flex:1"></span>
      <button class="mini" id="bRstCnt">重置计数</button>
    </div>
  </div>
</div>
</div>

<div class="divider" id="divR"></div>
<div class="col-right">
<div class="panel grow">
  <div class="hd" style="padding:0">
    <div class="tabs">
      <button id="tabCmd" class="active">快捷指令</button>
      <button id="tabHist">发送历史</button>
    </div>
  </div>
  <div class="bd">
    <div id="paneCmd">
      <div class="toolbar">
        <select id="iModel"></select>
        <button class="mini" id="bAdd" title="新增">＋</button>
        <button class="mini" id="bSelAll" title="全选">全选</button>
        <button class="mini" id="bDel" title="删除勾选">删</button>
        <button class="mini" id="bClr" title="清空">空</button>
        <button class="mini" id="bRst" title="恢复默认">复</button>
      </div>
      <div class="cmd-list mono" id="cmdList"></div>
      <div class="row" style="margin-top:8px">
        <label class="chk"><input type="checkbox" id="cLoop">循环</label>
        <label class="chk"><input type="checkbox" id="cInf">无限</label>
        <input type="number" id="iCnt" value="1" style="width:48px" title="次数">
        <input type="number" id="iInt" value="1" step="0.1" style="width:54px" title="间隔(秒)">
        <span style="flex:1"></span>
        <button class="pri" id="bLoop">发送</button>
      </div>
      <div class="row">
        <input type="file" id="fImp" accept=".txt,.cfg,.json" style="display:none">
        <button class="mini" id="bImp">导入</button>
        <button class="mini" id="bExpCmd">导出</button>
        <span class="dim">点名称=复制 点内容=发送 右键=编辑</span>
      </div>
    </div>
    <div id="paneHist" style="display:none">
      <div class="row"><span class="dim">点击历史即可重发</span><span style="flex:1"></span>
        <button class="mini" id="bHistClr">清空</button></div>
      <div class="cmd-list mono" id="histList"></div>
    </div>
  </div>
</div>
</div>
</div>

<div id="sendbar"><div class="inner">
  <textarea id="iTx" class="mono" style="flex:1" placeholder="发送内容（TEXT 直接输入 / HEX 如 41 54 0D 0A）"></textarea>
  <div style="display:flex; flex-direction:column; gap:6px">
    <select id="sFmt"><option value="TEXT">TEXT</option><option value="HEX">HEX</option></select>
    <select id="sNl"><option value="NONE">无换行</option><option value="CRLF" selected>\r\n</option>
      <option value="CR">\r</option><option value="LF">\n</option></select>
  </div>
  <div style="display:flex; flex-direction:column; gap:6px">
    <select id="sCk" title="自动追加校验">
      <option value="none">无校验</option><option value="modbus">CRC16-Modbus</option>
      <option value="ccitt">CRC16-CCITT</option><option value="xor">XOR异或</option>
      <option value="sum">SUM8累加</option><option value="lrc">LRC</option>
    </select>
    <div style="display:flex; gap:6px">
      <input type="text" id="iRpt" value="1" style="width:44px" title="重复发送次数">
      <button class="mini" id="bRev" title="HEX字节逆序">逆序</button>
    </div>
  </div>
  <div style="display:flex; flex-direction:column; gap:6px">
    <label class="chk"><input type="checkbox" id="cTimer">定时</label>
    <input type="text" id="iTimer" value="1" style="width:48px">
  </div>
  <button class="pri" id="bSend" style="height:64px; min-width:78px">发 送</button>
</div></div>

<div class="modal-bg" id="modal">
  <div class="modal">
    <h3 id="mTitle">编辑指令</h3>
    <label>名称</label><input type="text" id="mName" class="mono">
    <label>内容</label><textarea id="mContent" class="mono" rows="3"></textarea>
    <label>格式</label><select id="mFmt"><option value="text">TEXT</option><option value="hex">HEX</option></select>
    <label>换行</label><select id="mNl"><option value="none">无</option><option value="crlf">\r\n</option>
      <option value="cr">\r</option><option value="lf">\n</option></select>
    <div class="row" style="margin-top:14px; margin-bottom:0">
      <span style="flex:1"></span><button id="mCancel">取消</button>
      <button class="pri" id="mOk">确定</button>
    </div>
  </div>
</div>

<script>
"use strict";
var $ = function(id){ return document.getElementById(id); };
var since = 0, scanning = false, connected = false, notifyOn = false, notifyList = [];
var timerH = null, svcsAge = 0, loopH = null, loopIdx = 0;
var HEXU = '0123456789ABCDEF';
var termLines = [], textBuf = {0:'',1:'',2:''};
var svcData = null, handleMap = {};

// ===== 安全本地存储（受限 iframe 下 localStorage 可能抛异常）=====
var LS = (function(){
  var mem = {};
  try {
    var t = '__t'; localStorage.setItem(t,'1'); localStorage.removeItem(t);
    return {
      get: function(k){ try { return localStorage.getItem(k); } catch(e){ return mem[k]!==undefined?mem[k]:null; } },
      set: function(k,v){ try { localStorage.setItem(k,v); } catch(e){ mem[k]=v; } }
    };
  } catch(e) {
    return { get: function(k){ return mem[k]!==undefined?mem[k]:null; }, set: function(k,v){ mem[k]=v; } };
  }
})();

// ===== 友好名称表 =====
var SVC_NAMES = {'1800':'通用访问','1801':'通用属性','180A':'设备信息','180F':'电池','180D':'心率',
  '1809':'体温计','1810':'血压','1822':'血氧','1816':'骑行速度','1811':'告警通知','1812':'HID键鼠',
  '1814':'跑步速度','1815':'自动化IO','1818':'体重秤','FFE0':'串口透传','FFF0':'串口透传',
  'FF00':'串口透传','AE00':'串口透传','6E400001':'Nordic串口(NUS)'};
var CHR_NAMES = {'2A00':'设备名','2A01':'外观','2A19':'电量','2A37':'心率值','2A29':'厂商名',
  '2A24':'型号','2A25':'序列号','2A26':'固件版本','2A27':'硬件版本','2A28':'软件版本',
  '2A6E':'温度','2A6F':'湿度','2A6D':'气压','FFE1':'透传数据','FFF1':'透传数据','FFF2':'透传配置',
  'FF01':'透传数据','AE01':'透传数据'};

// ===== 工具 =====
function hexToBytes(t){ var s=t.replace(/[^0-9a-fA-F]/g,''); if(!s||s.length%2) return null;
  var o=new Uint8Array(s.length/2); for(var i=0;i<s.length;i+=2) o[i/2]=parseInt(s.substr(i,2),16); return o; }
function bytesToHex(b){ var s=''; for(var i=0;i<b.length;i++){ s+=HEXU[(b[i]>>4)&0xF]+HEXU[b[i]&0xF]; if(i+1<b.length) s+=' '; } return s; }
function decodeText(bytes, cs){
  try { return new TextDecoder(cs||'utf-8', {fatal:false}).decode(bytes); }
  catch(e){ try { return new TextDecoder('utf-8').decode(bytes); } catch(e2){ return ''; } }
}
function fmtTime(d){ var p=function(n,w){var s=String(n);while(s.length<w)s='0'+s;return s;};
  return p(d.getHours(),2)+':'+p(d.getMinutes(),2)+':'+p(d.getSeconds(),2)+'.'+p(d.getMilliseconds(),3); }
function fmtUp(sec){ var h=Math.floor(sec/3600),m=Math.floor(sec%3600/60),s2=sec%60;
  return (h?h+'时':'')+m+'分'+s2+'秒'; }
function cmd(u){ return fetch(u).catch(function(){}); }
function svcName(u){ var k=(u||'').toUpperCase(); return SVC_NAMES[k]||''; }
function chrName(u){
  var k=(u||'').toUpperCase();
  if (CHR_NAMES[k]) return CHR_NAMES[k];
  var uu=(u||'').toLowerCase();
  if (uu.indexOf('6e400002')===0) return '串口-写';
  if (uu.indexOf('6e400003')===0) return '串口-读/通知';
  return '';
}
function checksum(mode, bytes){
  var i, crc, out=[];
  if (mode==='xor'){ var x=0; for(i=0;i<bytes.length;i++) x^=bytes[i]; out=[x]; }
  else if (mode==='sum'){ var s2=0; for(i=0;i<bytes.length;i++) s2=(s2+bytes[i])&0xFF; out=[s2]; }
  else if (mode==='lrc'){ var l=0; for(i=0;i<bytes.length;i++) l=(l+bytes[i])&0xFF; out=[(0x100-l)&0xFF]; }
  else if (mode==='modbus'){ crc=0xFFFF; for(i=0;i<bytes.length;i++){ crc^=bytes[i];
      for(var j=0;j<8;j++) crc=(crc&1)?(crc>>1)^0xA001:(crc>>1); } out=[crc&0xFF,(crc>>8)&0xFF]; }
  else if (mode==='ccitt'){ crc=0x0000; for(i=0;i<bytes.length;i++){ crc^=bytes[i]<<8;
      for(var j2=0;j2<8;j2++) crc=(crc&0x8000)?((crc<<1)^0x1021)&0xFFFF:(crc<<1)&0xFFFF; }
    out=[(crc>>8)&0xFF,crc&0xFF]; }
  return out;
}
function devType(svcs){
  if (!svcs) return '';
  var map = {'180D':'心率','180F':'电池','1809':'体温','1810':'血压','1822':'血氧','1816':'骑行','181A':'环境传感','FEE7':'华为'};
  var s = svcs.toUpperCase(), tags=[];
  Object.keys(map).forEach(function(k){ if (s.indexOf(k)>=0) tags.push(map[k]); });
  if (svcs.toUpperCase().indexOf('6E400001')>=0) tags.push('透传NUS');
  return tags.join('/');
}

// ===== 终端渲染（事件流）=====
function pushLine(text, cls){
  termLines.push({t:text, c:cls}); if(termLines.length>800) termLines.shift();
  var term=$('term'); var sp=document.createElement('span'); sp.className=cls; sp.textContent=text+'\n';
  term.appendChild(sp);
  while(term.childNodes.length>1600) term.removeChild(term.firstChild);
  if($('cAuto').checked) term.scrollTop=term.scrollHeight;
}
function flushBuf(dir){
  if (textBuf[dir]) { var cls = dir==0?'rx':(dir==1?'tx':'sy');
    var tag = dir==0?'RX<< ':(dir==1?'TX>> ':'SYS-- ');
    pushLine(($('cTs').checked?fmtTime(new Date())+' ':'')+tag+textBuf[dir], cls); textBuf[dir]=''; }
}
function renderEvent(e){
  var bytes = hexToBytes(e.b); if(!bytes) return;
  var dir = e.d, ts = $('cTs').checked ? fmtTime(new Date())+' ' : '';
  // 就地更新特征值显示
  if (e.h && (dir==0 || dir==3)) updateCharVal(e.h, bytes);
  if (dir==2) { pushLine(ts+'SYS-- '+decodeText(bytes, $('sCs').value), 'sy'); return; }
  if (dir==1 && !$('cEcho').checked) return;
  // 终端行带来源特征标注: RX<<[FFE1 透传数据] ...
  var src = e.h ? handleMap[e.h] : null;
  var cls = dir==0||dir==3 ? 'rx' : 'tx';
  // dir==3: 读取结果 —— 先冲刷未完行，再立即整行显示（不进行行缓冲）
  if (dir==3) {
    flushBuf(0);
    var tg3 = 'RX<<' + (src?'['+src+']':'') + ' ';
    var txt3 = ($('sDisp').value==='HEX') ? bytesToHex(bytes) : decodeText(bytes, $('sCs').value);
    pushLine(ts+tg3+txt3, 'rx');
    return;
  }
  var tag = (dir==0?'RX<<':'TX>>') + (src?'['+src+']':'') + ' ';
  if ($('sDisp').value === 'HEX') {
    pushLine(ts+tag+bytesToHex(bytes), cls);
  } else {
    textBuf[dir] += decodeText(bytes, $('sCs').value);
    var parts = textBuf[dir].split('\n');
    textBuf[dir] = parts.pop();
    for (var i=0;i<parts.length;i++) pushLine(ts+tag+parts[i], cls);
  }
}
// 特征行就地显示值（智能解码）
function smartDecode(bytes, uuid){
  var u=(uuid||'').toUpperCase();
  var raw16=function(){ var r=(bytes[1]<<8|bytes[0]); return r>32767?r-65536:r; };
  if (u.indexOf('2A19')>=0 && bytes.length>=1) return bytes[0]+'% 电量';
  if (u.indexOf('2A37')>=0 && bytes.length>=2) return bytes[1]+' bpm 心率';
  if (u.indexOf('2A6E')>=0 && bytes.length>=2) return raw16()/100+' °C 温度';
  if (u.indexOf('2A6F')>=0 && bytes.length>=2) return (bytes[1]<<8|bytes[0])/100+' %RH 湿度';
  var printable = bytes.length>0;
  for (var i=0;i<bytes.length;i++) if (bytes[i]<0x20||bytes[i]>0x7E){printable=false;break;}
  if (printable) return decodeText(bytes,'utf-8');
  return bytesToHex(bytes);
}
function updateCharVal(handle, bytes){
  var el = document.querySelector('[data-chrval="'+handle+'"]');
  if (!el) return;
  var uuid = el.getAttribute('data-uuid')||'';
  el.textContent = smartDecode(bytes, uuid);
  var t = el.closest('.chr-row');
  if (t) { t.classList.add('fresh'); setTimeout(function(){ t.classList.remove('fresh'); }, 800); }
}
function applyLog(j){
  if(!j) return;
  if(j.r){ resetTerminalView(); }
  if(j.e && j.e.length) j.e.forEach(renderEvent);
  since = j.t;
}
function resetTerminalView(){ $('term').textContent=''; termLines=[]; textBuf={0:'',1:'',2:''}; }
$('sDisp').onchange = function(){ flushBuf(0); flushBuf(1); flushBuf(2); };
$('sCs').onchange = function(){ flushBuf(0); flushBuf(1); flushBuf(2); };

// ===== 服务与特征（可交互树）=====
function propBadges(p){
  var s='';
  if (p & 0x02) s+='<span class="p-read">读</span>';
  if (p & 0x08) s+='<span class="p-write">写</span>';
  else if (p & 0x04) s+='<span class="p-write">写NR</span>';
  if (p & 0x10) s+='<span class="p-notify">通知</span>';
  if (p & 0x20) s+='<span class="p-ind">指示</span>';
  return s;
}
function renderSvcs(j){
  svcData = j;
  var box = $('svcs'); box.textContent='';
  if (!connected || !j || !j.s || !j.s.length) {
    box.innerHTML='<span class="dim">'+(connected?'（未发现服务）':'（未连接）')+'</span>';
    return;
  }
  notifyList = j.nt || [];  // 已订阅句柄数组
  notifyOn = notifyList.length > 0;
  handleMap = {};  // 句柄 -> 显示名（用于终端标注数据来源）
  j.s.forEach(function(sv){
    var sn = svcName(sv.u);
    (sv.c||[]).forEach(function(c){
      var nm = chrName(c.u);
      if (!nm && sn) nm = sn + '·' + c.u;
      handleMap[c.h] = nm || c.u;
    });
  });
  j.s.forEach(function(svc){
    var block=document.createElement('div'); block.className='svc-block';
    var hd=document.createElement('div'); hd.className='svc-hd';
    var sn = svcName(svc.u);
    hd.textContent = '● 服务 ' + (sn? sn+' ':'') + svc.u;
    if (svc.f !== svc.u) { var fu=document.createElement('span'); fu.className='fu'; fu.textContent=svc.f; hd.appendChild(fu); }
    block.appendChild(hd);
    (svc.c||[]).forEach(function(c){
      var row=document.createElement('div'); row.className='chr-row';
      var cn=document.createElement('span'); cn.className='cname'; var nn=chrName(c.u); cn.textContent=nn?nn:'';
      var cu=document.createElement('span'); cu.className='cu'; cu.textContent=c.u; cu.title='UUID (点击复制)';
      cu.onclick=function(){ navigator.clipboard.writeText(c.u); };
      var ch=document.createElement('span'); ch.className='ch'; ch.textContent='0x'+c.h.toString(16).toUpperCase();
      var pr=document.createElement('span'); pr.className='props'; pr.innerHTML=propBadges(c.p);
      row.appendChild(cn); row.appendChild(cu); row.appendChild(ch); row.appendChild(pr);
      var val=document.createElement('span'); val.className='cval'; val.style.flex='1';
      val.setAttribute('data-chrval', c.h); val.setAttribute('data-uuid', c.u);
      row.appendChild(val);
      if (c.p & 0x02) {
        var br=document.createElement('button'); br.className='mini'; br.title='读取该特征'; br.textContent='↓读';
        br.onclick=function(){ cmd('/ble/read?svc='+encodeURIComponent(svc.u)+'&chr='+encodeURIComponent(c.u)); };
        row.appendChild(br);
      }
      if (c.p & 0x30) {
        var on = notifyList.indexOf(c.h) >= 0;
        var bn=document.createElement('button'); bn.className='mini'+(on?' on':''); bn.textContent=on?'🔔监听中':'🔔监听';
        bn.onclick=function(){ cmd('/ble/notify?on='+(on?'0':'1')+'&svc='+encodeURIComponent(svc.u)+'&chr='+encodeURIComponent(c.u)); setTimeout(svcsRefresh, 400); };
        row.appendChild(bn);
      }
      if (c.p & 0x0C) {
        var bw=document.createElement('button'); bw.className='mini'; bw.title='写该特征'; bw.textContent='↑写';
        bw.onclick=function(){ toggleWriteForm(block, svc, c, row); };
        row.appendChild(bw);
      }
      block.appendChild(row);
      (c.d||[]).forEach(function(d){
        var dr=document.createElement('div'); dr.className='desc'; dr.textContent='· 描述符 '+d.u+' (0x'+d.h.toString(16).toUpperCase()+')';
        block.appendChild(dr);
      });
    });
    box.appendChild(block);
  });
}
// 就地写表单：点[↑写]在该行下方展开输入框
function toggleWriteForm(block, svc, c, row){
  var old = block.querySelector('.wform');
  if (old && old.dataset.h == c.h) { old.remove(); return; }
  if (old) old.remove();
  var form=document.createElement('div'); form.className='wform'; form.dataset.h=c.h;
  var inp=document.createElement('input'); inp.type='text'; inp.className='mono grow'; inp.placeholder='写入内容';
  var fmt=document.createElement('select');
  fmt.innerHTML='<option value="TEXT">TEXT</option><option value="HEX">HEX</option>';
  var nl=document.createElement('select');
  nl.innerHTML='<option value="NONE">无换行</option><option value="CRLF">\\r\\n</option><option value="CR">\\r</option><option value="LF">\\n</option>';
  var ok=document.createElement('button'); ok.className='mini pri'; ok.textContent='写入';
  ok.onclick=function(){
    var bytes=encodeBytes(inp.value, fmt.value, nl.value);
    if(!bytes){ alert('HEX 格式错误：需要偶数个十六进制字符'); return; }
    sendBytes(bytes, svc.u, c.u);
    form.remove();
  };
  form.appendChild(inp); form.appendChild(fmt); form.appendChild(nl); form.appendChild(ok);
  row.parentNode.insertBefore(form, row.nextSibling);
  inp.focus();
  inp.addEventListener('keydown', function(e){ if(e.key==='Enter'){ ok.click(); } if(e.key==='Escape'){ form.remove(); } });
}
function svcsRefresh(){
  fetch('/ble/svcs').then(function(r){return r.json();}).then(renderSvcs).catch(function(){});
}

// ===== 轮询 =====
function poll(){
  fetch('/ble/status').then(function(r){return r.json();}).then(applyStatus).catch(function(){ setStatusText('连接失败','bad'); });
  fetch('/ble/log?since='+since).then(function(r){return r.json();}).then(applyLog).catch(function(){});
  if (scanning || (Date.now()-svcsAge>4000)){ svcsAge=Date.now();
    fetch('/ble/scanlist').then(function(r){return r.json();}).then(applyScan).catch(function(){}); }
  if (connected && (Date.now()-svcsAge>3000)){ svcsAge=Date.now(); svcsRefresh(); }
}
setInterval(poll,800);
function setStatusText(t,cls){ $('sttext').textContent=t; $('dot').className='dot'+(cls?' '+cls:''); }
function applyStatus(j){
  scanning=!!j.sc; connected=!!j.c; notifyOn=!!j.nt;
  setStatusText(j.st||'', j.c?'ok':(j.sc?'scan':''));
  $('bScan').disabled=j.sc; $('bStop').disabled=!j.sc;
  $('bNotify').textContent=j.nt?'停止监听':'监听目标';
  $('stRx').textContent=j.rx||0; $('stTx').textContent=j.tx||0;
  var info=[];
  if(j.mac) info.push('本机 '+j.mac);
  if(j.up!=null) info.push('运行 '+fmtUp(j.up));
  if(j.heap) info.push('内存 '+Math.round(j.heap/1024)+'K');
  if(j.m) info.push('MTU '+j.m);
  if(j.c && j.rsi!=null && j.rsi!=127) info.push('RSSI '+j.rsi+'dBm');
  $('info').textContent=info.join(' · ');
  if(!j.c && !svcData) $('svcs').innerHTML='<span class="dim">（未连接）</span>';
  if(!j.c) svcData=null;
}
function applyScan(j){
  if(!j) return; var box=$('scanlist');
  var fl=($('iFN').value||'').toLowerCase();
  var fr=parseInt($('iFR').value); if(isNaN(fr)) fr=-999;
  var list=(j.l||[]).filter(function(d){
    if(fl && (d.n||'').toLowerCase().indexOf(fl)<0 && d.m.toLowerCase().indexOf(fl)<0) return false;
    if(d.r<fr) return false;
    return true;
  });
  if(!list.length){ box.innerHTML = j.sc?'<span class="dim">扫描中...</span>':'<span class="dim">（无设备，请开始扫描）</span>'; return; }
  box.textContent='';
  list.forEach(function(d,i){
    var row=document.createElement('div'); row.className='srow';
    var idx=document.createElement('span'); idx.className='idx'; idx.textContent='['+(i+1)+']';
    var rss=document.createElement('span'); rss.className='rssi'; rss.textContent=d.r+'dBm';
    var mac=document.createElement('span'); mac.className='mac'; mac.textContent=d.m;
    var nm=document.createElement('span'); nm.className='nm';
    nm.textContent=d.n||'(未命名)'; nm.title=(d.mf?'厂商:'+d.mf+' ':'')+(d.ib||'');
    var sv=document.createElement('span'); sv.className='sv'; sv.textContent=[devType(d.s),d.s,d.ib].filter(Boolean).join(' ');
    row.appendChild(idx);row.appendChild(rss);row.appendChild(mac);row.appendChild(nm);row.appendChild(sv);
    row.onclick=function(){ $('iAddr').value=d.m; cmd('/ble/connect?a='+encodeURIComponent(d.m)); };
    box.appendChild(row);
  });
}

// ===== 发送 =====
function encodeBytes(content, fmt, nl){
  var bytes;
  if (fmt==='hex' || fmt==='HEX'){ bytes = hexToBytes(content); if(!bytes) return null; }
  else {
    var s = content;
    if (nl==='CRLF' && !/\r\n$/.test(s)) s+='\r\n';
    else if (nl==='CR' && !/\r$/.test(s)) s+='\r';
    else if (nl==='LF' && !/\n$/.test(s)) s+='\n';
    bytes = new TextEncoder().encode(s);
  }
  return bytes;
}
function sendBytes(bytes, su, cu){
  if(!bytes||!bytes.length) return;
  var url='/ble/send';
  if(su!==undefined) url+='?svc='+encodeURIComponent(su)+'&chr='+encodeURIComponent(cu);
  fetch(url,{method:'POST',body:bytes}).catch(function(){});
}
function sendByCmd(c){
  var bytes = encodeBytes(c.c, c.f==='hex'?'HEX':'TEXT', (c.nl||'none').toUpperCase());
  if (!bytes) { alert('HEX 格式错误: '+c.n); return; }
  sendBytes(bytes); pushHistory({t:Date(),f:c.f,nl:c.nl,c:c.c,n:c.n});
}
function doSend(){
  var txt=$('iTx').value; if(!txt) return;
  var fmt=$('sFmt').value, nl=$('sNl').value;
  var bytes=encodeBytes(txt, fmt, nl);
  if(!bytes){ alert('HEX 格式错误：需要偶数个十六进制字符'); return; }
  var ck=$('sCk').value;
  if(ck!=='none'){ var cb=checksum(ck, bytes); for(var i=0;i<cb.length;i++) bytes.push(cb[i]); }
  var rpt=parseInt($('iRpt').value); if(isNaN(rpt)||rpt<1) rpt=1;
  if(rpt===1){ sendBytes(bytes); }
  else { var n=0; var h=setInterval(function(){ sendBytes(bytes); if(++n>=rpt) clearInterval(h); },100); }
  pushHistory({t:Date(),f:fmt.toLowerCase(),nl:nl.toLowerCase(),c:txt,n:''});
}
$('sFmt').onchange = function(){
  var from=this.dataset.last||'TEXT', to=this.value; if(from===to) return;
  var txt=$('iTx').value;
  if(to==='HEX'){ $('iTx').value = bytesToHex(new TextEncoder().encode(txt)); }
  else { var b=hexToBytes(txt); if(b) $('iTx').value=decodeText(b,'utf-8'); }
  this.dataset.last=to;
};
$('bRev').onclick = function(){
  if($('sFmt').value!=='HEX'){ alert('请先切换到 HEX 格式'); return; }
  var b=hexToBytes($('iTx').value); if(!b) return;
  b.reverse(); $('iTx').value=bytesToHex(b);
};

// ===== 发送历史 =====
var sendHistory=[];
function loadHistory(){ var r=LS.get('ble-send-history'); if(r){try{sendHistory=JSON.parse(r);}catch(e){sendHistory=[];}} }
function saveHistory(){ if(sendHistory.length>200) sendHistory=sendHistory.slice(0,200); LS.set('ble-send-history',JSON.stringify(sendHistory)); }
function pushHistory(h){
  sendHistory=sendHistory.filter(function(x){return !(x.c===h.c&&x.f===h.f&&x.nl===h.nl);});
  sendHistory.unshift(h); saveHistory();
  if($('paneHist').style.display!=='none') renderHistory();
}
function renderHistory(){
  var box=$('histList'); box.textContent='';
  sendHistory.forEach(function(h){
    var row=document.createElement('div'); row.className='cmd-row mono'+(h.f==='hex'?' hex':'');
    var tm=document.createElement('span'); tm.className='cn'; tm.style.color='var(--dim)';
    try{tm.textContent=new Date(h.t).toLocaleTimeString('zh-CN');}catch(e){}
    var cc=document.createElement('span'); cc.className='cc'; cc.textContent=h.c; cc.title='点击重发';
    cc.onclick=function(){ sendBytes(encodeBytes(h.c,h.f==='hex'?'HEX':'TEXT',(h.nl||'none').toUpperCase())); };
    row.appendChild(tm);row.appendChild(cc);box.appendChild(row);
  });
}
$('bHistClr').onclick=function(){ sendHistory=[]; saveHistory(); renderHistory(); };
function showTab(t){
  $('tabCmd').classList.toggle('active', t==='cmd');
  $('tabHist').classList.toggle('active', t==='hist');
  $('paneCmd').style.display = t==='cmd' ? 'flex' : 'none';
  $('paneHist').style.display = t==='hist' ? 'flex' : 'none';
  if (t==='hist') renderHistory();
}
$('tabCmd').onclick=function(){ showTab('cmd'); };
$('tabHist').onclick=function(){ showTab('hist'); };

// ===== 快捷指令 =====
var DEFAULTS = {
  '通用 BLE': [
    {n:'测试通信',c:'AT',f:'text',nl:'crlf'},
    {n:'查询版本',c:'ATI',f:'text',nl:'crlf'},
    {n:'MAC地址',c:'AT+MAC?',f:'text',nl:'crlf'},
    {n:'设备名',c:'AT+NAME?',f:'text',nl:'crlf'},
    {n:'信号强度',c:'AT+RSSI?',f:'text',nl:'crlf'},
    {n:'重启',c:'AT+RESET',f:'text',nl:'crlf'},
    {n:'HEX测试',c:'41 54 0D 0A',f:'hex',nl:'none'},
  ],
  'NT26': [
    {n:'测试通信',c:'AT',f:'text',nl:'crlf'},
    {n:'查询版本号',c:'ATI',f:'text',nl:'crlf'},
    {n:'查询IMEI号',c:'AT+IMEI?',f:'text',nl:'crlf'},
    {n:'查询ICCID',c:'AT+ICCID?',f:'text',nl:'crlf'},
    {n:'查询IMSI',c:'AT+IMSI?',f:'text',nl:'crlf'},
    {n:'查询网络注册状态',c:'AT+CEREG?',f:'text',nl:'crlf'},
    {n:'查询网络连接状态',c:'AT+ISLINK?',f:'text',nl:'crlf'},
    {n:'查询信号强度',c:'AT+CSQ?',f:'text',nl:'crlf'},
    {n:'设备重启',c:'AT+RESET',f:'text',nl:'crlf'},
    {n:'查询SIM卡位',c:'AT+SIMSLOT?',f:'text',nl:'crlf'},
    {n:'SIM卡配置项',c:'AT+LPCFG=?',f:'text',nl:'crlf'},
    {n:'查看SIM信息',c:'AT+SIMINFO?',f:'text',nl:'crlf'},
    {n:'设置机身参数',c:'AT+DEVICECFG?',f:'text',nl:'crlf'},
    {n:'恢复出厂默认配置',c:'AT+FACTORY',f:'text',nl:'crlf'},
    {n:'ADC电压读取',c:'AT+ADC=1',f:'text',nl:'crlf'},
    {n:'设置日志开关',c:'AT+LOG=1',f:'text',nl:'crlf'},
    {n:'查询UTC时间',c:'AT+UTC?',f:'text',nl:'crlf'},
    {n:'查询设备时区',c:'AT+TIMEZONE?',f:'text',nl:'crlf'},
    {n:'查看格式化时间',c:'AT+TIME?',f:'text',nl:'crlf'},
    {n:'查询NTP时间',c:'AT+NTP?',f:'text',nl:'crlf'},
    {n:'查询配置ID',c:'AT+CFGID?',f:'text',nl:'crlf'},
    {n:'云端配置功能',c:'AT+CLDCFG="first_net_fetch_en",1',f:'text',nl:'crlf'},
    {n:'OTA 4G模块',c:'AT+OTA=1',f:'text',nl:'crlf'},
    {n:'网络任务配置',c:'AT+DTUTASK=1,1,"SOCK"',f:'text',nl:'crlf'},
    {n:'下行透传配置',c:'AT+DTUPSDN=1,"6[1]"',f:'text',nl:'crlf'},
    {n:'上行透传配置',c:'AT+DTUPSUP=1,"1|2|3"',f:'text',nl:'crlf'},
    {n:'心跳包',c:'AT+DTUHEART=1,1,60,"3C23494D45493E",""',f:'text',nl:'crlf'},
    {n:'注册包',c:'AT+DTUREG=1,1,"3C2349434349443E",""',f:'text',nl:'crlf'},
    {n:'查询通道状态',c:'AT+DTUSTATE=1',f:'text',nl:'crlf'},
    {n:'向指定通道发送数据',c:'AT+RTUWRITE="1[1]",Hello doiot',f:'text',nl:'crlf'},
    {n:'配置DTU消息头',c:'AT+DTUMSGHEAD=1',f:'text',nl:'crlf'},
    {n:'配置网络通道LED',c:'AT+NETIO=1,1,0,1',f:'text',nl:'crlf'},
    {n:'查询SOCKET配置',c:'AT+SOCK=1?',f:'text',nl:'crlf'},
    {n:'配置SOCKET参数',c:'AT+SOCK=1,"tcp.doiot.cn",21449,0',f:'text',nl:'crlf'},
    {n:'SOCKET同步发送数据',c:'AT+SOCKSYNC=1,1,doiot',f:'text',nl:'crlf'},
    {n:'SOCKET异步发送数据',c:'AT+SOCKASYNC=1,1,doiot',f:'text',nl:'crlf'},
    {n:'查询MQTT配置',c:'AT+MQTT=1?',f:'text',nl:'crlf'},
    {n:'配置MQTT参数',c:'AT+MQTT=1,"mqtts.doiot.cn",1883',f:'text',nl:'crlf'},
    {n:'查询MQTT平台类型',c:'AT+MQTTPLATFORM=1?',f:'text',nl:'crlf'},
    {n:'配置MQTT平台类型',c:'AT+MQTTPLATFORM=1,"normal"',f:'text',nl:'crlf'},
    {n:'查询MQTT认证配置',c:'AT+MQTTAUTH=1?',f:'text',nl:'crlf'},
    {n:'配置MQTT认证参数',c:'AT+MQTTAUTH=1,"<#IMEI>","doiot","web",""',f:'text',nl:'crlf'},
    {n:'查询订阅主题',c:'AT+MQTTSUB?',f:'text',nl:'crlf'},
    {n:'设置订阅主题',c:'AT+MQTTSUB=1,1,"/修改成你的ID/server/<#IMEI>"',f:'text',nl:'crlf'},
    {n:'查询发布主题',c:'AT+MQTTPUB?',f:'text',nl:'crlf'},
    {n:'设置发布主题',c:'AT+MQTTPUB=1,1,"/修改成你的ID/device/<#IMEI>"',f:'text',nl:'crlf'},
    {n:'MQTT同步发布信息',c:'AT+MQTTSYNC=1,"/修改成你的ID/device/<#IMEI>",0,1,1,123456789',f:'text',nl:'crlf'},
    {n:'MQTT异步发布信息',c:'AT+MQTTASYNC=1,"/修改成你的ID/device/<#IMEI>",0,1,1,123456789',f:'text',nl:'crlf'},
    {n:'配置遗嘱消息',c:'AT+MQTTWILL=1?',f:'text',nl:'crlf'},
    {n:'查询MQTT SSL配置',c:'AT+MQTTCFG=1,"ssl_level"',f:'text',nl:'crlf'},
    {n:'配置MQTT SSL参数',c:'AT+MQTTCFG=1,"ssl_level",2',f:'text',nl:'crlf'},
    {n:'查看HTTP URL',c:'AT+HTTPURL=1?',f:'text',nl:'crlf'},
    {n:'配置HTTP GET请求',c:'AT+HTTPURL=1,1,1,"Content-Type: application/json","http://api.example.com/data"',f:'text',nl:'crlf'},
    {n:'配置HTTP POST请求',c:'AT+HTTPURL=1,1,2,"","http://api.example.com/upload"',f:'text',nl:'crlf'},
    {n:'查询配置参数',c:'AT+HTTPCFG=1?',f:'text',nl:'crlf'},
    {n:'HTTP同步请求',c:'AT+HTTPREQ=1,"sync"',f:'text',nl:'crlf'},
    {n:'查询串口波特率',c:'AT+UART=1?',f:'text',nl:'crlf'},
    {n:'设置串口波特率',c:'AT+UART=1,9600,8,0,1',f:'text',nl:'crlf'},
    {n:'查询GPIO参数',c:'AT+IOCFG=1?',f:'text',nl:'crlf'},
    {n:'配置GPIO输出',c:'AT+IOCFG=1,1,1,0',f:'text',nl:'crlf'},
    {n:'设置GPIO电平',c:'AT+IOSET=1,1',f:'text',nl:'crlf'},
    {n:'翻转GPIO电平',c:'AT+IOTOG=1',f:'text',nl:'crlf'},
    {n:'配置GPIO输入',c:'AT+IOCFG=1,0,2,0',f:'text',nl:'crlf'},
    {n:'查询GPIO状态',c:'AT+IOGET=1',f:'text',nl:'crlf'},
    {n:'实时配置GPIO参数',c:'AT+IOINIT=8,1,2,0',f:'text',nl:'crlf'},
    {n:'配置循环上报时间',c:'AT+IOLR=1,60,1',f:'text',nl:'crlf'},
    {n:'配置变化上报使能',c:'AT+IOCR=1,1,1',f:'text',nl:'crlf'},
    {n:'自定义输出脉冲',c:'AT+IOSEQ=1,0,1000,2000,3000,1',f:'text',nl:'crlf'},
    {n:'IO脉冲控制',c:'AT+IOPUL=1,1,1350',f:'text',nl:'crlf'},
    {n:'配置普通IO电压域',c:'AT+IOVTGCFG="normal_io",3.3',f:'text',nl:'crlf'},
    {n:'配置低功耗IO电压域',c:'AT+IOVTGCFG="aon_io",3.3',f:'text',nl:'crlf'},
    {n:'查询上报模板',c:'AT+IOTMPLH=1?',f:'text',nl:'crlf'},
    {n:'配置SSL证书',c:'AT+SSL=?',f:'text',nl:'crlf'},
    {n:'查询LBS配置参数',c:'AT+LBSCFG="lbs_mode"',f:'text',nl:'crlf'},
    {n:'配置为多基站定位',c:'AT+LBSCFG="lbs_mode",3',f:'text',nl:'crlf'},
    {n:'获取LBS基站定位',c:'AT+LBS?',f:'text',nl:'crlf'},
    {n:'获取小区基站编号',c:'AT+CGI',f:'text',nl:'crlf'},
    {n:'获取临近基站编号',c:'AT+CGI=1',f:'text',nl:'crlf'},
    {n:'查询移动国家代码',c:'AT+MCC?',f:'text',nl:'crlf'},
    {n:'查询移动网络代码',c:'AT+MNC?',f:'text',nl:'crlf'},
    {n:'同步发送短信',c:'AT+SMSSYNC="158XXXXXXXX",你好,我是doiot',f:'text',nl:'crlf'},
    {n:'使能短信转发',c:'AT+SMSCFG="forward_en",1',f:'text',nl:'crlf'},
    {n:'配置转发通道',c:'AT+SMSCFG="forward_route","1|6"',f:'text',nl:'crlf'},
    {n:'低功耗模式',c:'AT+LP="low_power"',f:'text',nl:'crlf'},
    {n:'HEX数据',c:'646F696F74313233',f:'hex',nl:'none'},
  ],
  'ML307C': [
    {n:'查看模块版本',c:'ATI',f:'text',nl:'crlf'},
    {n:'重启设备',c:'AT+RESET',f:'text',nl:'crlf'},
    {n:'查看IMEI',c:'AT+IMEI?',f:'text',nl:'crlf'},
    {n:'查看ICCID',c:'AT+ICCID?',f:'text',nl:'crlf'},
    {n:'查看IMSI',c:'AT+IMSI?',f:'text',nl:'crlf'},
    {n:'查看SIM卡信息',c:'AT+SIMINFO?',f:'text',nl:'crlf'},
    {n:'查看驻网状态',c:'AT+CEREG?',f:'text',nl:'crlf'},
    {n:'查看信号强度',c:'AT+CSQ?',f:'text',nl:'crlf'},
    {n:'恢复出厂设置',c:'AT+FACTORY=1',f:'text',nl:'crlf'},
    {n:'查看网络连接状态',c:'AT+ISLINK?',f:'text',nl:'crlf'},
    {n:'查看UTC时间',c:'AT+UTC?',f:'text',nl:'crlf'},
    {n:'查看时间',c:'AT+TIME?',f:'text',nl:'crlf'},
    {n:'查看NTP同步时间',c:'AT+NTP?',f:'text',nl:'crlf'},
    {n:'查看小区信息',c:'AT+CGI?',f:'text',nl:'crlf'},
    {n:'查看LBS定位',c:'AT+LBS?',f:'text',nl:'crlf'},
    {n:'设置自动定位',c:'AT+MONITOR=0,0,3,3,""',f:'text',nl:'crlf'},
    {n:'获取VBAT电压',c:'AT+ADC=2',f:'text',nl:'crlf'},
    {n:'设置数据通道1为MQTT',c:'AT+DTUTASK=1,1,"MQTT"',f:'text',nl:'crlf'},
    {n:'查询数据通道1任务',c:'AT+DTUTASK=1?',f:'text',nl:'crlf'},
    {n:'设置数据通道2为SOCK',c:'AT+DTUTASK=2,1,"SOCK"',f:'text',nl:'crlf'},
    {n:'查询数据通道2任务',c:'AT+DTUTASK=2?',f:'text',nl:'crlf'},
    {n:'设置数据通道1默认下行透传',c:'AT+DTUPSDN=1,"6[1:2]"',f:'text',nl:'crlf'},
    {n:'查询数据通道1下行透传参数',c:'AT+DTUPSDN=1?',f:'text',nl:'crlf'},
    {n:'设置通道1默认上行透传规则',c:'AT+DTUPSUP=1,"1|2|3|4"',f:'text',nl:'crlf'},
    {n:'查询通道1上行透传规则',c:'AT+DTUPSUP=1?',f:'text',nl:'crlf'},
    {n:'设置数据通道1默认心跳包',c:'AT+DTUHEART=1,1,60,"3C23494D45493E3A4845415254","1"',f:'text',nl:'crlf'},
    {n:'设置数据通道1默认注册包',c:'AT+DTUREG=1,1,"3C23494D45493E3A524547","1"',f:'text',nl:'crlf'},
    {n:'查询数据通道1心跳包配置',c:'AT+DTUHEART=1?',f:'text',nl:'crlf'},
    {n:'查询数据通道1注册包配置',c:'AT+DTUREG=1?',f:'text',nl:'crlf'},
    {n:'查询数据通道1状态',c:'AT+DTUSTATE=1',f:'text',nl:'crlf'},
    {n:'查询数据通道2状态',c:'AT+DTUSTATE=2',f:'text',nl:'crlf'},
    {n:'绑定网络通道状态到io',c:'AT+DTUSTATEIO=1,1,2',f:'text',nl:'crlf'},
    {n:'开启网络通道消息头',c:'AT+DTUMSGHEAD=1',f:'text',nl:'crlf'},
    {n:'查询通道1的sock配置',c:'AT+SOCK=1?',f:'text',nl:'crlf'},
    {n:'配置网络通道1的sock-tcp连接参数',c:'AT+SOCK=1,"tcp.doiot.cn",5000,0',f:'text',nl:'crlf'},
    {n:'查询网络通道1的mqtt连接参数',c:'AT+MQTT=1?',f:'text',nl:'crlf'},
    {n:'配置网络通道1的mqtt连接参数',c:'AT+MQTT=1,"mqtts.doiot.cn",1883',f:'text',nl:'crlf'},
    {n:'查询网络通道1的mqtt认证参数',c:'AT+MQTTAUTH=1?',f:'text',nl:'crlf'},
    {n:'配置网络通道1的mqtt认证参数',c:'AT+MQTTAUTH=1,"<#IMEI>","doiot","web",""',f:'text',nl:'crlf'},
    {n:'查询网络通道1的平台配置',c:'AT+MQTTPLATFORM=1?',f:'text',nl:'crlf'},
    {n:'配置网络通道1的平台配置',c:'AT+MQTTPLATFORM=1,"normal"',f:'text',nl:'crlf'},
    {n:'查询MQTT的订阅',c:'AT+MQTTSUB=1?',f:'text',nl:'crlf'},
    {n:'配置MQTT的订阅',c:'AT+MQTTSUB=1,1,"/修改成你的ID/server/<#IMEI>"',f:'text',nl:'crlf'},
    {n:'查询MQTT的发布',c:'AT+MQTTPUB=1?',f:'text',nl:'crlf'},
    {n:'配置MQTT的发布',c:'AT+MQTTPUB=1,1,"/修改成你的ID/device/<#IMEI>",0',f:'text',nl:'crlf'},
    {n:'查询MQTT的遗嘱',c:'AT+MQTTWILL=1',f:'text',nl:'crlf'},
    {n:'配置MQTT的遗嘱',c:'AT+MQTTWILL=1,1,"/修改成你的ID/will/<#IMEI>",1,0,"3C23494D45493E3A57494C4C"',f:'text',nl:'crlf'},
    {n:'配置HTTP URL',c:'AT+HTTPURL=1,1,0,"Content-Type: application/json","http://api.example.com/data"',f:'text',nl:'crlf'},
    {n:'配置HTTP请求配置项',c:'AT+HTTPCFG=1,3,5,1,0',f:'text',nl:'crlf'},
    {n:'查询串口1配置',c:'AT+UART=1?',f:'text',nl:'crlf'},
    {n:'查询串口1',c:'AT+UART=1,115200,8,0,1',f:'text',nl:'crlf'},
    {n:'查询串口1的队列配置',c:'AT+UARTQUE=1?',f:'text',nl:'crlf'},
    {n:'配置串口1的队列',c:'AT+UARTQUE=1,3,4096,200',f:'text',nl:'crlf'},
    {n:'配置GPIO2为输出模式',c:'AT+IOCFG=2,1,0,0',f:'text',nl:'crlf'},
    {n:'输出GPIO2为高电平',c:'AT+IOSET=2,1',f:'text',nl:'crlf'},
    {n:'读取GPIO2电平',c:'AT+IOGET=2',f:'text',nl:'crlf'},
    {n:'翻转GPIO2电平',c:'AT+IOTOG=2',f:'text',nl:'crlf'},
    {n:'HEX数据',c:'646F696F74313233',f:'hex',nl:'none'},
  ],
  'doBT-8AS': [
    {n:'1.查询版本号',c:'AT+VERSION?',f:'text',nl:'crlf'},
    {n:'2.查询设备名',c:'AT+NAME?',f:'text',nl:'crlf'},
    {n:'3.设置设备名',c:'AT+NAME=test',f:'text',nl:'crlf'},
    {n:'4.查询蓝牙地址',c:'AT+MAC?',f:'text',nl:'crlf'},
    {n:'5.设置蓝牙地址',c:'AT+MAC=563412EFCDAB',f:'text',nl:'crlf'},
    {n:'6.查询波特率',c:'AT+BAUD?',f:'text',nl:'crlf'},
    {n:'7.设置波特率',c:'AT+BAUD=115200',f:'text',nl:'crlf'},
    {n:'8.查询广播状态',c:'AT+ADV?',f:'text',nl:'crlf'},
    {n:'9.设置广播状态',c:'AT+ADV=1',f:'text',nl:'crlf'},
    {n:'10.查询广播时间间隔',c:'AT+ADVINTERVAL?',f:'text',nl:'crlf'},
    {n:'11.设置广播时间间隔',c:'AT+ADVINTERVAL=100',f:'text',nl:'crlf'},
    {n:'12.查询广播数据',c:'AT+ADVDATA?',f:'text',nl:'crlf'},
    {n:'13.设置广播数据',c:'AT+ADVDATA=0201060303f0ff',f:'text',nl:'crlf'},
    {n:'14.查询临时广播数据',c:'AT+BLEADVDATA?',f:'text',nl:'crlf'},
    {n:'15.设置临时广播数据',c:'AT+BLEADVDATA=0201060303f0ff',f:'text',nl:'crlf'},
    {n:'16.查询扫描回复数据',c:'AT+SRDATA?',f:'text',nl:'crlf'},
    {n:'17.设置扫描回复数据',c:'AT+SRDATA=0909646f42542d38415307ff563412efcdab',f:'text',nl:'crlf'},
    {n:'18.查询连接参数模式',c:'AT+CONNMODE?',f:'text',nl:'crlf'},
    {n:'19.设置连接参数模式',c:'AT+CONNMODE=0',f:'text',nl:'crlf'},
    {n:'20.断开BLE连接',c:'AT+DISC=1',f:'text',nl:'crlf'},
    {n:'21.设置进入软关机睡眠',c:'AT+POWEROFF',f:'text',nl:'crlf'},
    {n:'22.查询当前低功耗模式',c:'AT+LOWPOWER?',f:'text',nl:'crlf'},
    {n:'23.设置当前低功耗模式',c:'AT+LOWPOWER=1',f:'text',nl:'crlf'},
    {n:'24.查询自动断连时间',c:'AT+AUTODISCON?',f:'text',nl:'crlf'},
    {n:'25.设置自动断连时间',c:'AT+AUTODISCON=0',f:'text',nl:'crlf'},
    {n:'26.查询AT指令识别模式',c:'AT+CMD?',f:'text',nl:'crlf'},
    {n:'27.设置AT指令识别模式',c:'AT+CMD=1',f:'text',nl:'crlf'},
    {n:'28.查询LED连接状态',c:'AT+LED?',f:'text',nl:'crlf'},
    {n:'29.设置LED连接状态',c:'AT+LED=0',f:'text',nl:'crlf'},
    {n:'30.查询芯片上电LOG',c:'AT+LOG?',f:'text',nl:'crlf'},
    {n:'31.设置芯片上电LOG',c:'AT+LOG=1',f:'text',nl:'crlf'},
    {n:'32.查询MTU',c:'AT+MTU?',f:'text',nl:'crlf'},
    {n:'33.设置MTU',c:'AT+MTU=247',f:'text',nl:'crlf'},
    {n:'34.查询UUID',c:'AT+UUID?',f:'text',nl:'crlf'},
    {n:'35.设置UUID',c:'AT+UUID=FFF0,FFF1,FFF2,FFF3',f:'text',nl:'crlf'},
    {n:'36.复位重启设备',c:'AT+RESET',f:'text',nl:'crlf'},
    {n:'37.恢复出厂设置',c:'AT+FACTORY',f:'text',nl:'crlf'},
  ],
};

var curModel = LS.get('ble-cmd-model') || '通用 BLE';
var cmds = [], lastShiftIdx=-1;
function loadCmds(){ var r=LS.get('ble-cmds-'+curModel); if(r){try{cmds=JSON.parse(r);}catch(e){cmds=[];}}
  if(!cmds||!cmds.length) cmds=(DEFAULTS[curModel]||[]).map(function(c){return {n:c.n,c:c.c,f:c.f,nl:c.nl};}); }
function saveCmds(){ LS.set('ble-cmds-'+curModel,JSON.stringify(cmds)); }
function loadModels(){ var sel=$('iModel'); sel.textContent='';
  Object.keys(DEFAULTS).forEach(function(m){var o=document.createElement('option');o.value=m;o.textContent=m;sel.appendChild(o);});
  sel.value=curModel; sel.onchange=function(){curModel=sel.value;LS.set('ble-cmd-model',curModel);loadCmds();renderCmds();}; }
function renderCmds(){
  var box=$('cmdList'); box.textContent='';
  cmds.forEach(function(c,i){
    var row=document.createElement('div'); row.className='cmd-row mono'+(c.f==='hex'?' hex':'');
    var cb=document.createElement('input'); cb.type='checkbox'; cb.checked=!!c._sel;
    cb.onclick=function(e){
      if(e.shiftKey&&lastShiftIdx>=0){var a=Math.min(lastShiftIdx,i),b=Math.max(lastShiftIdx,i);
        for(var k=a;k<=b;k++)cmds[k]._sel=cb.checked;renderCmds();return;}
      c._sel=cb.checked; lastShiftIdx=i;
    };
    var nm=document.createElement('span'); nm.className='cn'; nm.textContent=c.n; nm.title='复制';
    nm.onclick=function(){ navigator.clipboard.writeText(c.c); };
    var ct=document.createElement('span'); ct.className='cc'; ct.textContent=c.c; ct.title='点击发送';
    ct.onclick=function(){ sendByCmd(c); };
    var fl=document.createElement('span'); fl.className='cf'; fl.textContent=(c.f==='hex'?'HEX':'TXT');
    row.oncontextmenu=function(e){e.preventDefault();editCmd(i);return false;};
    var pt=null; nm.addEventListener('touchstart',function(){pt=setTimeout(function(){editCmd(i);},600);});
    nm.addEventListener('touchend',function(){if(pt)clearTimeout(pt);});
    row.draggable=true;
    row.addEventListener('dragstart',function(e){e.dataTransfer.setData('i',i);row.style.opacity=.5;});
    row.addEventListener('dragend',function(){row.style.opacity='';});
    row.addEventListener('dragover',function(e){e.preventDefault();});
    row.addEventListener('drop',function(e){e.preventDefault();var from=+e.dataTransfer.getData('i');if(from===i)return;
      var mv=cmds.splice(from,1)[0];var rect=row.getBoundingClientRect();var after=e.clientY>rect.top+rect.height/2;
      cmds.splice(after?i+1:i,0,mv);saveCmds();renderCmds();});
    row.appendChild(cb);row.appendChild(nm);row.appendChild(ct);row.appendChild(fl);box.appendChild(row);
  });
}
function editCmd(i){
  var c=i<0?{n:'',c:'',f:'text',nl:'crlf'}:cmds[i];
  $('mTitle').textContent=i<0?'新增指令':'编辑指令';
  $('mName').value=c.n;$('mContent').value=c.c;$('mFmt').value=c.f;$('mNl').value=c.nl;
  $('modal').classList.add('show');
  $('mOk').onclick=function(){
    var nn=$('mName').value.trim(),cc=$('mContent').value;
    if(!nn&&!cc){$('modal').classList.remove('show');return;}
    var nv={n:nn||'(未命名)',c:cc,f:$('mFmt').value,nl:$('mNl').value};
    if(i<0)cmds.push(nv);else cmds[i]=nv;saveCmds();renderCmds();$('modal').classList.remove('show');
  };
}
$('mCancel').onclick=function(){$('modal').classList.remove('show');};
$('bAdd').onclick=function(){editCmd(-1);};
$('bDel').onclick=function(){cmds=cmds.filter(function(c){return!c._sel;});saveCmds();renderCmds();};
$('bSelAll').onclick=function(){var any=cmds.some(function(c){return!c._sel;});
  cmds.forEach(function(c){c._sel=any;});renderCmds();};
$('bClr').onclick=function(){if(confirm('清空当前型号全部指令？')){cmds=[];saveCmds();renderCmds();}};
$('bRst').onclick=function(){if(confirm('恢复该型号默认指令？')){cmds=(DEFAULTS[curModel]||[]).map(function(c){return {n:c.n,c:c.c,f:c.f,nl:c.nl};});saveCmds();renderCmds();}};
function stopLoop(){if(loopH){clearInterval(loopH);loopH=null;}$('bLoop').textContent='发送';$('bLoop').classList.remove('warn');}
function loopTick(){
  var sel=cmds.filter(function(c){return c._sel;});
  if(!sel.length){stopLoop();return;}
  sendByCmd(sel[loopIdx%sel.length]);loopIdx++;
  if(!$('cInf').checked&&loopIdx>=(parseInt($('iCnt').value)||1)*sel.length)stopLoop();
}
$('bLoop').onclick=function(){
  if(loopH){stopLoop();return;}
  var sel=cmds.filter(function(c){return c._sel;});
  if(!sel.length){alert('请先勾选要循环发送的指令');return;}
  var sec=parseFloat($('iInt').value);if(!(sec>0.01))sec=1;loopIdx=0;loopH=setInterval(loopTick,sec*1000);
  $('bLoop').textContent='停止';$('bLoop').classList.add('warn');
};
$('bExpCmd').onclick=function(){
  var out='['+curModel+']\n';cmds.forEach(function(c,i){out+=(i+1)+'='+c.n+'|'+c.c+(c.f==='hex'?'|HEX':'')+'\n';});
  var b=new Blob([out],{type:'text/plain'});var a=document.createElement('a');
  a.href=URL.createObjectURL(b);a.download='ble_cmds_'+curModel+'.txt';a.click();
};
$('bImp').onclick=function(){$('fImp').click();};
$('fImp').onchange=function(e){var f=e.target.files[0];if(!f)return;var rd=new FileReader();
  rd.onload=function(){var txt=rd.result;var imp=[];try{imp=JSON.parse(txt);}catch(e){}
    if(!Array.isArray(imp)){imp=[];txt.split('\n').forEach(function(ln){
      var m=ln.match(/^\s*(\d+)=([^|]*)\|(.*)$/);if(!m)return;var c=m[3].split('|');
      imp.push({n:m[2],c:c[0],f:(c[1]&&c[1].toUpperCase()==='HEX')?'hex':'text',nl:'crlf'});});}
    if(imp.length){cmds=imp;saveCmds();renderCmds();alert('已导入 '+imp.length+' 条');}else alert('未识别到指令');};
  rd.readAsText(f);};

// ===== 按钮绑定 =====
$('bScan').onclick=function(){cmd('/ble/scan?on=1');poll();};
$('bStop').onclick=function(){cmd('/ble/scan?on=0');};
$('bConnect').onclick=function(){var a=$('iAddr').value.trim();if(a)cmd('/ble/connect?a='+encodeURIComponent(a));};
$('bDisconnect').onclick=function(){cmd('/ble/disconnect');};
$('bClear').onclick=function(){since=0;resetTerminalView();cmd('/ble/clear');};
$('bRstCnt').onclick=function(){cmd('/ble/reset');};
$('bCopy').onclick=function(){navigator.clipboard.writeText(termLines.map(function(x){return x.t;}).join('\n'));};
$('bExp').onclick=function(){var txt=termLines.map(function(x){return x.t;}).join('\n');
  var b=new Blob([txt],{type:'text/plain'});var a=document.createElement('a');
  a.href=URL.createObjectURL(b);a.download='ble_log_'+Date.now()+'.txt';a.click();};
$('bRead').onclick=function(){cmd('/ble/read?svc=&chr=');};
$('bNotify').onclick=function(){cmd('/ble/notify?on='+(notifyOn?'0':'1')+'&svc=&chr=');};
$('bPair').onclick=function(){cmd('/ble/pair');};
$('sMtu').onchange=function(){ if(this.value) cmd('/ble/mtu?v='+this.value); };
$('bReboot').onclick=function(){if(confirm('确认重启 ESP32 设备？'))cmd('/ble/restart');};
$('bSend').onclick=doSend;
$('iTx').addEventListener('keydown',function(e){if(e.key==='Enter'&&!e.shiftKey&&$('sFmt').value==='HEX'){e.preventDefault();doSend();}});
$('cTimer').onchange=function(){
  if(this.checked){var s=parseFloat($('iTimer').value);if(!(s>0.01))s=1;timerH=setInterval(doSend,s*1000);$('iTimer').disabled=true;}
  else{if(timerH)clearInterval(timerH);timerH=null;$('iTimer').disabled=false;}
};

// ===== 侧栏拖拽调宽 =====
function makeResizer(divid, col, which, minW, maxW){
  var d = $(divid), startX = 0, startW = 0;
  d.addEventListener('pointerdown', function(e){
    e.preventDefault();
    d.setPointerCapture(e.pointerId);
    startX = e.clientX;
    startW = col.offsetWidth;
    d.classList.add('active');
    var onMove = function(ev){
      var delta = ev.clientX - startX;
      var w = which==='left' ? startW + delta : startW - delta;
      w = Math.max(minW, Math.min(maxW, w));
      col.style.width = w + 'px';
    };
    var onUp = function(){
      d.classList.remove('active');
      LS.set('ble-w-' + which, col.style.width);
      d.removeEventListener('pointermove', onMove);
      d.removeEventListener('pointerup', onUp);
    };
    d.addEventListener('pointermove', onMove);
    d.addEventListener('pointerup', onUp);
  });
}
makeResizer('divL', document.querySelector('.col-left'), 'left', 230, 480);
makeResizer('divR', document.querySelector('.col-right'), 'right', 250, 520);
// 恢复上次拖拽宽度
(function(){
  var wl = LS.get('ble-w-left'); if (wl) document.querySelector('.col-left').style.width = wl;
  var wr = LS.get('ble-w-right'); if (wr) document.querySelector('.col-right').style.width = wr;
})();

// ===== 扫描列表高度拖拽 =====
function makeHResizer(id, el, key, minH){
  var d = $(id), sy = 0, sh = 0;
  d.addEventListener('pointerdown', function(e){
    e.preventDefault();
    d.setPointerCapture(e.pointerId);
    sy = e.clientY;
    sh = el.offsetHeight;
    d.classList.add('active');
    var mv = function(ev){
      var h = sh + (ev.clientY - sy);
      h = Math.max(minH, Math.min(Math.floor(window.innerHeight * 0.6), h));
      el.style.height = h + 'px';
    };
    var up = function(){
      d.classList.remove('active');
      LS.set('ble-h-' + key, el.style.height);
      d.removeEventListener('pointermove', mv);
      d.removeEventListener('pointerup', up);
    };
    d.addEventListener('pointermove', mv);
    d.addEventListener('pointerup', up);
  });
}
makeHResizer('divH', document.getElementById('scanPanel'), 'scan', 140);
(function(){
  var hs = LS.get('ble-h-scan');
  if (hs) document.getElementById('scanPanel').style.height = hs;
})();

// ===== 初始化（任何环节出错都不影响轮询与按钮）=====
try { loadModels(); loadCmds(); loadHistory(); renderCmds(); $('sFmt').dataset.last='TEXT'; }
catch(e){ console.error('init error', e); try{ $('cmdList').innerHTML='<span class="dim">初始化失败: '+String(e)+'</span>'; }catch(_){} }
poll();
</script>
</body>
</html>
)HTML";

}  // namespace ble_debug
}  // namespace esphome

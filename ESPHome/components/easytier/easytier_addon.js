// EasyTier 面板：通过 web_server 的 js_include（/0.js，ES module）注入 ESPHome 默认 web 页。
// 原理：esp-app 使用开放 Shadow DOM（LitElement）；模块脚本从 esp-app.shadowRoot
// 找到 main.flex-grid-half，把面板作为兄弟节点插在主内容之后。
// 注意：esp-app 收到实体数据/SSE 事件重渲染时会清掉我们插入的节点，因此用
// MutationObserver + 定时检查自动重挂载（重挂载后重新绑定事件并回填数据）。
// 数据源：/easytier/status|config|ping 等组件自带 API 端点。
const PANEL_ID = 'et-panel';
let statusTimer = null;

function esc(s) {
  return String(s).replace(/&/g, '&amp;').replace(/</g, '&lt;');
}

function appRoot() {
  const app = document.querySelector('esp-app');
  return (app && app.shadowRoot) ? app.shadowRoot : null;
}

function getPanel() {
  const root = appRoot();
  if (root)
    return root.querySelector('#' + PANEL_ID);
  return document.body.querySelector('#' + PANEL_ID);
}

function buildPanel() {
  const el = document.createElement('section');
  el.id = PANEL_ID;
  // 自带样式：全部以 #et-panel 作用域，避免影响默认页其它元素
  el.innerHTML = `
<style>
#et-panel{margin:0 8px 20px}
#et-panel .et-card{background-color:#7f7f7f0d;border:1px solid #7f7f7f1f;border-radius:12px;padding:16px;margin-top:10px}
#et-panel h2{margin:14px 0 0;font-size:16px}
#et-panel label{display:block;font-size:13px;opacity:.75;margin:10px 0 4px}
#et-panel input[type=text],#et-panel input[type=password],#et-panel select{width:100%;box-sizing:border-box;padding:8px 10px;border:1px solid #7f7f7f33;border-radius:6px;font-size:14px;color:inherit;background-color:#7f7f7f08}
#et-panel .et-row{display:flex;gap:10px}
#et-panel .et-row>div{flex:1}
#et-panel button{margin-top:14px;padding:10px 16px;border:0;border-radius:8px;background:#03a9f4;color:#fff;font-size:14px;cursor:pointer}
#et-panel button:disabled{opacity:.5}
#et-panel button.et-warn{background:#dc2626}
#et-panel button.et-ghost{background-color:#7f7f7f33;color:inherit}
#et-panel .et-btnrow{display:flex;gap:10px}
#et-panel .et-status{font-size:13px;line-height:1.8}
#et-panel .et-ok{color:#059669;font-weight:700}
#et-panel .et-bad{color:#dc2626;font-weight:700}
#et-panel .et-msg{margin-top:10px;font-size:13px;color:#b45309;min-height:18px}
#et-panel .et-tip{font-size:12px;opacity:.6;margin-top:6px}
#et-panel details{margin-top:10px;font-size:12px;opacity:.85}
#et-panel details summary{cursor:pointer;color:#03a9f4}
#et-panel table{width:100%;font-size:13px;border-collapse:collapse}
#et-panel th{text-align:left;opacity:.6;font-weight:400}
#et-panel pre{margin:10px 0 0;font-size:13px;white-space:pre-wrap;min-height:20px}
</style>
<div class="et-card et-status" id="et_status">EasyTier 加载中…</div>
<div class="et-card">
  <h2 style="margin-top:0">EasyTier 组网配置</h2>
  <label>网络名称 (network_name)</label>
  <input type="text" id="et_network_name">
  <label>网络密钥 (network_secret，留空 = 保持不变)</label>
  <input type="password" id="et_network_secret" placeholder="留空保持当前密钥">
  <label>入口节点（多个用英文逗号分隔，仅支持 tcp://）</label>
  <input type="text" id="et_peers" placeholder="tcp://192.168.1.20:11010">
  <label>虚拟主机名（留空 = 取设备名称）</label>
  <input type="text" id="et_hostname" placeholder="留空自动推导">
  <label>实例名（留空 = 取主机名）</label>
  <input type="text" id="et_instance_name" placeholder="留空自动推导">
  <label>实例 ID / UUID（留空 = 每次自动生成；填写后固定设备身份，优先级最高）</label>
  <input type="text" id="et_instance_id" placeholder="32 位十六进制，可含连字符">
  <label>静态虚拟 IP（最高优先级，如 10.144.144.66/24；填了则忽略下方 DHCP 设置）</label>
  <input type="text" id="et_ipv4" placeholder="10.144.144.66/24">
  <label>DHCP 指定子网（前缀 0-30，如 10.126.126.0/24；留空 = 全自动分配）</label>
  <input type="text" id="et_dhcp_subnet" placeholder="10.126.126.0/24">
  <div class="et-row">
    <div><label>MTU (576-1380)</label><input type="text" id="et_mtu" value="1380"></div>
    <div><label>加密</label><select id="et_encryption"><option value="1">开启</option><option value="0">关闭</option></select></div>
  </div>
  <button id="et_save">保存并重启组网</button>
  <div class="et-btnrow">
    <button id="et_restart" class="et-ghost">重启组网</button>
    <button id="et_reset" class="et-warn">恢复 YAML 缺省</button>
  </div>
  <div class="et-msg" id="et_msg"></div>
  <div class="et-tip">保存后配置写入 NVS，设备重启后依然生效；YAML 配置仅作为首次缺省值。
  "重启组网"用当前配置重建实例；"恢复 YAML 缺省"会删除本面板保存的配置。</div>
</div>
<div class="et-card">
  <label>从设备发起 Ping（目标在 EasyTier 网段内走虚拟网卡测组网；其它 IP 走 WLAN 测本地网络）</label>
  <div class="et-row">
    <div><input type="text" id="et_ping_target" placeholder="对端虚拟 IP，如 172.30.1.2"></div>
    <div><select id="et_ping_count"><option value="4" selected>4 次</option><option value="10">10 次</option></select></div>
  </div>
  <button id="et_ping_go" style="background:#059669">开始 Ping</button>
  <pre id="et_ping_out"></pre>
</div>`;
  return el;
}

// 挂载面板：不存在则插入（优先 shadowRoot 的 main 之后，回退 body），返回面板元素
function mountPanel() {
  if (getPanel())
    return getPanel();
  const root = appRoot();
  const el = buildPanel();
  if (root) {
    const main = root.querySelector('main');
    if (main) {
      main.insertAdjacentElement('afterend', el);
      return el;
    }
  }
  document.body.appendChild(el);
  return el;
}

// ---- 数据逻辑（面板可能被重挂载，一律动态查询当前实例）----

function $(id) {
  const p = getPanel();
  return p ? p.querySelector('#' + id) : null;
}

async function loadStatus() {
  const box = $('et_status');
  if (!box)
    return;
  try {
    const s = await (await fetch('/easytier/status')).json();
    const cls = (s.state === 'Ready') ? 'et-ok' : 'et-bad';
    let html = '状态: <b class="' + cls + '">' + esc(s.state) + '</b>'
      + (s.last_error_text ? '<br>最近错误: <b class="et-bad">' + esc(s.last_error_text) + '</b>' : '')
      + '<br>虚拟 IP: <b>' + esc(s.virtual_ip || '未分配') + '</b>'
      + ' / Peer ID: <b>' + (s.peer_id || '-') + '</b>'
      + '<br>直连节点: ' + s.direct_peers + ' / 可达路由: ' + s.reachable_routes
      + ' / 丢包: ' + s.dropped
      + '<br>组网开关: ' + (s.enabled ? '开启' : '关闭')
      + ' / 配置来源: ' + esc(s.config_source || '未配置');
    if (s.routes && s.routes.length) {
      html += '<details open><summary>路由明细 (' + s.routes.length + ')</summary>'
        + '<table><tr><th>主机名</th><th>虚拟 IP</th><th>下一跳</th></tr>';
      for (const rt of s.routes) {
        const via = (rt.next_hop === rt.peer_id) ? '直连' : ('经 ' + (rt.next_hop_name || rt.next_hop));
        html += '<tr><td>' + esc(rt.hostname || ('peer ' + rt.peer_id)) + '</td><td>'
          + esc(rt.ip || '(未通告)') + esc('/' + rt.prefix) + '</td><td>' + esc(via) + '</td></tr>';
      }
      html += '</table></details>';
    }
    if (s.effective) {
      const e = s.effective;
      html += '<details><summary>生效配置</summary>'
        + '实例名: ' + esc(e.instance_name || '-') + '<br>'
        + '主机名: ' + esc(e.hostname || '-') + '<br>'
        + '网络名: ' + esc(e.network_name || '-') + '<br>'
        + '入口: ' + esc(e.peers || '(无)') + '<br>'
        + '虚拟 IP: ' + esc(e.ipv4 || 'dhcp' + (e.dhcp ? '(自动)' : '关闭')) + '<br>'
        + 'MTU: ' + e.mtu + ' / 加密: ' + (e.encryption ? '开' : '关')
        + '</details>';
    }
    box.innerHTML = html;
  } catch (e) {
    box.textContent = 'EasyTier 状态获取失败';
  }
}

async function loadConfig() {
  const p = getPanel();
  if (!p)
    return;
  try {
    const c = await (await fetch('/easytier/config')).json();
    $('et_network_name').value = c.network_name || '';
    $('et_peers').value = (c.peers || []).join(',');
    $('et_hostname').value = c.hostname || '';
    $('et_instance_name').value = c.instance_name || '';
    $('et_instance_id').value = c.instance_id || '';
    $('et_ipv4').value = c.ipv4 || '';
    $('et_dhcp_subnet').value = c.dhcp_subnet || '';
    $('et_mtu').value = c.mtu || 1380;
    $('et_encryption').value = c.encryption ? '1' : '0';
  } catch (e) { /* 未配置时保持空表单 */ }
}

// ---- 事件绑定（每个面板实例只绑一次；监听器闭包绑定本实例）----

function wire(panel) {
  if (panel.dataset.wired)
    return;
  panel.dataset.wired = '1';
  const $p = (id) => panel.querySelector('#' + id);

  async function action(url, confirmText) {
    if (confirmText && !confirm(confirmText))
      return;
    const m = $p('et_msg');
    try {
      const j = await (await fetch(url, { method: 'POST' })).json();
      if (j.ok) {
        m.style.color = '#059669';
        m.textContent = '已执行，实例重启中…';
        setTimeout(() => { m.textContent = ''; loadStatus(); }, 3000);
      } else {
        m.style.color = '#dc2626';
        m.textContent = '失败: ' + esc(j.error || '未知错误');
      }
    } catch (e) {
      m.style.color = '#dc2626';
      m.textContent = '请求失败: ' + esc(e);
    }
  }

  $p('et_save').addEventListener('click', async () => {
    const b = $p('et_save');
    const m = $p('et_msg');
    b.disabled = true;
    m.textContent = '正在保存…';
    try {
      const r = await fetch('/easytier/config', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({
          network_name: $p('et_network_name').value.trim(),
          network_secret: $p('et_network_secret').value,
          peers: $p('et_peers').value.trim(),
          hostname: $p('et_hostname').value.trim(),
          instance_name: $p('et_instance_name').value.trim(),
          instance_id: $p('et_instance_id').value.trim(),
          ipv4: $p('et_ipv4').value.trim(),
          dhcp_subnet: $p('et_dhcp_subnet').value.trim(),
          mtu: parseInt($p('et_mtu').value) || 1380,
          encryption: $p('et_encryption').value === '1',
        }),
      });
      const j = await r.json();
      if (j.ok) {
        m.style.color = '#059669';
        m.textContent = '已保存，实例重启中…';
        setTimeout(() => { m.textContent = ''; loadStatus(); }, 3000);
      } else {
        m.style.color = '#dc2626';
        m.textContent = '保存失败: ' + esc(j.error || '未知错误');
      }
    } catch (e) {
      m.style.color = '#dc2626';
      m.textContent = '请求失败: ' + esc(e);
    }
    b.disabled = false;
  });
  $p('et_restart').addEventListener('click', () => action('/easytier/restart'));
  $p('et_reset').addEventListener('click', () =>
    action('/easytier/reset', '确定删除本面板保存的配置并恢复 YAML 缺省值？'));

  $p('et_ping_go').addEventListener('click', async () => {
    const b = $p('et_ping_go');
    const out = $p('et_ping_out');
    const t = $p('et_ping_target').value.trim();
    if (!t) {
      out.textContent = '请输入目标 IP';
      return;
    }
    b.disabled = true;
    out.textContent = '启动…';
    try {
      const r = await fetch('/easytier/ping', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ target: t, count: parseInt($p('et_ping_count').value) || 4 }),
      });
      const j = await r.json();
      if (!j.ok) {
        out.textContent = '错误: ' + esc(j.error || '未知错误');
        b.disabled = false;
        return;
      }
      const poll = setInterval(async () => {
        try {
          const s = await (await fetch('/easytier/ping')).json();
          let txt = '目标 ' + esc(s.target) + '  已发 ' + s.sent + '/' + s.total + '  收到 ' + s.ok + '\n'
            + (s.results || []).join('\n') + (s.active ? '\n…' : '');
          if (!s.active && s.dropped0 != null) {
            const d = Number(s.dropped_now || 0) - Number(s.dropped0 || 0);
            txt += '\n本机丢弃计数增量: ' + d + '（含广播噪声，正增量说明数据面在丢包）'
              + '\n本机虚拟 IP: ' + (s.virtual_ip || '未分配');
          }
          out.textContent = txt;
          if (!s.active) {
            clearInterval(poll);
            b.disabled = false;
          }
        } catch (e) {
          clearInterval(poll);
          b.disabled = false;
        }
      }, 400);
    } catch (e) {
      out.textContent = '请求失败: ' + esc(e);
      b.disabled = false;
    }
  });
}

function ensurePanel() {
  const existed = getPanel();
  const panel = mountPanel();
  if (!panel)
    return false;
  wire(panel);
  if (!existed) {
    // 重挂载的新实例是空白模板：回填数据
    loadStatus();
    loadConfig();
  }
  return true;
}

function boot() {
  if (!ensurePanel())
    return;

  // esp-app 重渲染会清掉外部插入的节点：监听 shadowRoot 变化自动重挂载
  const root = appRoot();
  if (root) {
    new MutationObserver(() => { ensurePanel(); })
      .observe(root, { childList: true });
  }
  // 兜底：每 2 秒检查面板还在不在（覆盖 observer 覆盖不到的清理路径）
  setInterval(() => { ensurePanel(); }, 2000);

  if (!statusTimer) {
    statusTimer = setInterval(loadStatus, 5000);
  }
}

// esp-app 由主脚本（先于本模块执行）定义并渲染；等 Shadow DOM 里的 main 出现
// （最多约 5 秒），失败则回退 document.body 挂载。
let tries = 0;
(function waitApp() {
  const root = appRoot();
  if ((root && root.querySelector('main')) || tries > 300) {
    boot();
  } else {
    tries++;
    requestAnimationFrame(waitApp);
  }
})();

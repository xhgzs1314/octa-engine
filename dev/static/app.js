"use strict";

/* ---- menu (level 1 with level-2 children) ---- */
const MENU = [
  { key: "console", label: "控制台", route: "console" },
  { key: "env", label: "关于环境", children: [
    { key: "env-check", label: "环境检查", route: "env-check" },
    { key: "env-guide", label: "配置引导", route: "env-guide" },
    { key: "env-paths", label: "路径设置", route: "env-paths" },
  ]},
  { key: "engine", label: "引擎管理", children: [
    { key: "engine-overview", label: "引擎概览", route: "engine-overview" },
    { key: "engine-modules", label: "模块一览", route: "engine-modules" },
    { key: "engine-artifacts", label: "构建产物", route: "engine-artifacts" },
  ]},
  { key: "build", label: "编译排线", children: [
    { key: "build-pipeline", label: "构建流水线", route: "build-pipeline" },
    { key: "build-history", label: "构建历史", route: "build-history" },
  ]},
  { key: "projects", label: "项目管理", children: [
    { key: "projects-list", label: "项目列表", route: "projects-list" },
    { key: "projects-new", label: "新建项目", route: "projects-new" },
  ]},
];

const PAGES = {}; // route -> {title, render}

/* ---- helpers ---- */
function esc(s) {
  return String(s == null ? "" : s)
    .replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;")
    .replace(/"/g, "&quot;");
}

async function api(path, opts) {
  const init = opts ? {
    method: opts.method || "POST",
    headers: { "Content-Type": "application/json" },
    body: opts.body !== undefined ? JSON.stringify(opts.body) : undefined,
  } : {};
  const res = await fetch(path, init);
  let data = {};
  try { data = await res.json(); } catch (e) { /* empty body */ }
  if (!res.ok) throw new Error(data.error || (res.statusText + " (" + res.status + ")"));
  return data;
}

function toast(msg, isError) {
  const box = document.getElementById("toast-box");
  const el = document.createElement("div");
  el.className = "toast" + (isError ? " error" : "");
  el.textContent = msg;
  box.appendChild(el);
  setTimeout(() => el.remove(), 3600);
}

function dot(status) {
  return '<span class="dot ' + esc(status) + '"></span>';
}

function badge(status) {
  const cls = ["ok", "failed", "stopped", "running"].includes(status) ? status : "none";
  return '<span class="badge ' + cls + '">' + esc(status || "无") + "</span>";
}

function fmtSize(n) {
  if (n >= 1048576) return (n / 1048576).toFixed(1) + " MB";
  if (n >= 1024) return (n / 1024).toFixed(1) + " KB";
  return n + " B";
}

let pollTimer = null;
function setPoll(fn, ms) { clearPoll(); pollTimer = setInterval(fn, ms); }
function clearPoll() { if (pollTimer) { clearInterval(pollTimer); pollTimer = null; } }

/* ---- path picker modal (server-backed, read-only) ---- */
function pickPath(inputEl, opts) {
  opts = opts || {};
  const old = document.getElementById("picker-overlay");
  if (old) old.remove();
  const overlay = document.createElement("div");
  overlay.id = "picker-overlay";
  overlay.innerHTML =
    '<div id="picker">' +
    '<div class="pk-head"><h3>' + (opts.dirsOnly ? "选择文件夹" : "选择文件或文件夹") + "</h3>" +
    '<button class="small" id="pk-close">关闭</button></div>' +
    '<div class="pk-head"><button class="small" id="pk-up">上级</button>' +
    '<input class="pk-addr" id="pk-addr" placeholder="输入或粘贴路径后回车"></div>' +
    '<div class="pk-drives" id="pk-drives"></div>' +
    '<div class="pk-list" id="pk-list"><div class="hint" style="padding:10px">加载中…</div></div>' +
    '<div class="pk-foot"><span class="mono" id="pk-current"></span>' +
    '<button class="primary small" id="pk-ok">选择当前目录</button></div>' +
    "</div>";
  document.body.appendChild(overlay);
  const listEl = overlay.querySelector("#pk-list");
  const addrEl = overlay.querySelector("#pk-addr");
  const curEl = overlay.querySelector("#pk-current");
  let current = "";

  function close() { overlay.remove(); }
  overlay.querySelector("#pk-close").addEventListener("click", close);
  overlay.addEventListener("click", (e) => { if (e.target === overlay) close(); });

  function selectPath(path) {
    inputEl.value = path;
    close();
  }
  overlay.querySelector("#pk-ok").addEventListener("click", () => {
    if (current) selectPath(current);
  });

  async function load(path) {
    current = path || "";
    addrEl.value = current;
    curEl.textContent = current || "（根：选择盘符）";
    listEl.innerHTML = '<div class="hint" style="padding:10px">加载中…</div>';
    try {
      const data = await api("/api/fs/list?path=" + encodeURIComponent(current));
      const drivesEl = overlay.querySelector("#pk-drives");
      drivesEl.innerHTML = (data.drives || []).map(d =>
        '<button class="small" data-drive="' + esc(d.path) + '">' + esc(d.name) + "</button>").join("");
      drivesEl.querySelectorAll("[data-drive]").forEach(btn => {
        btn.addEventListener("click", () => load(btn.dataset.drive));
      });
      if (data.error) {
        listEl.innerHTML = '<div class="hint" style="padding:10px">' + esc(data.error) + "</div>";
        return;
      }
      if (!data.items || !data.items.length) {
        listEl.innerHTML = '<div class="hint" style="padding:10px">（空目录）</div>';
        return;
      }
      listEl.innerHTML = data.items.map(it => {
        const icon = it.is_dir ? "&#128193; " : "&#128196; ";
        const size = it.is_dir ? "&lt;DIR&gt;" : fmtSize(it.size || 0);
        return '<div class="pk-row ' + (it.is_dir ? "dir" : "file") + '" data-path="' +
          esc(it.path) + '" data-dir="' + (it.is_dir ? "1" : "") + '">' +
          "<span>" + icon + '</span><span class="pk-name">' + esc(it.name) +
          '</span><span class="pk-size">' + size + "</span></div>";
      }).join("");
      listEl.querySelectorAll(".pk-row").forEach(row => {
        row.addEventListener("click", () => {
          if (row.dataset.dir === "1") load(row.dataset.path);
        });
        row.addEventListener("dblclick", () => {
          if (row.dataset.dir !== "1") selectPath(row.dataset.path);
        });
      });
    } catch (err) {
      listEl.innerHTML = '<div class="hint" style="padding:10px">' + esc(err.message) + "</div>";
    }
  }
  overlay.querySelector("#pk-up").addEventListener("click", async () => {
    try {
      const data = await api("/api/fs/list?path=" + encodeURIComponent(current));
      if (data.parent) load(data.parent);
    } catch (err) { toast(err.message, true); }
  });
  addrEl.addEventListener("keydown", (e) => {
    if (e.key === "Enter") load(addrEl.value.trim());
  });
  const start = (inputEl.value || "").trim();
  load(start);
}

/* ---- nav ---- */
function renderNav(route) {
  const nav = document.getElementById("nav");
  let html = "";
  for (const item of MENU) {
    if (!item.children) {
      html += '<div class="nav-group"><a class="nav-l1 single' +
        (route === item.route ? " active" : "") + '" href="#/' + item.route + '">' +
        esc(item.label) + "</a></div>";
      continue;
    }
    const hit = item.children.some(c => c.route === route);
    html += '<div class="nav-group' + (hit || item.key === "env" ? " open" : "") + '">' +
      '<div class="nav-l1" data-group="' + item.key + '"><span>' + esc(item.label) +
      '</span><span class="arrow">&#9654;</span></div><div class="nav-l2">';
    for (const child of item.children) {
      html += '<a href="#/' + child.route + '" class="' + (route === child.route ? "active" : "") +
        '">' + esc(child.label) + "</a>";
    }
    html += "</div></div>";
  }
  nav.innerHTML = html;
  nav.querySelectorAll(".nav-l1[data-group]").forEach(el => {
    el.addEventListener("click", () => el.parentElement.classList.toggle("open"));
  });
}

/* ---- router ---- */
function currentRoute() {
  return location.hash.replace(/^#\/?/, "") || "console";
}

async function navigate() {
  const route = currentRoute();
  const page = PAGES[route] || PAGES.console;
  document.getElementById("page-title").textContent = page.title;
  renderNav(route);
  clearPoll();
  const content = document.getElementById("content");
  content.innerHTML = '<div class="hint">加载中…</div>';
  try {
    await page.render(content);
  } catch (err) {
    content.innerHTML = '<div class="banner incomplete">页面加载失败：' + esc(err.message) + "</div>";
  }
}

function reg(route, title, render) { PAGES[route] = { title, render }; }

/* ================= console ================= */
reg("console", "控制台", async (el) => {
  const render = async () => {
    const s = await api("/api/console/summary");
    const envCls = s.env.overall === "ready" ? "ok" : "bad";
    const build = s.build;
    const cur = build.current && build.running ? build.current : null;
    const last = build.last;
    let projRows = s.projects.items.map(p =>
      "<tr><td>" + esc(p.name) + '</td><td class="mono">' + esc(p.path) + "</td></tr>").join("");
    if (!projRows) projRows = '<tr><td colspan="2" class="hint">尚无项目，到「项目管理 → 新建项目」添加</td></tr>';
    let logTail = "";
    if (cur) {
      const st = await api("/api/build/status");
      logTail = (st.job.log_lines || []).slice(-20).join("\n");
    } else if (last) {
      logTail = (last.log_tail || []).slice(-20).join("\n");
    }
    el.innerHTML = `
      <div class="cards">
        <div class="card"><div class="k">正在维护的项目</div>
          <div class="v">${s.projects.count}</div>
          <div class="s">已注册项目数量</div></div>
        <div class="card"><div class="k">环境状态</div>
          <div class="v ${envCls}">${s.env.overall === "ready" ? "就绪" : "未就绪"}</div>
          <div class="s">ok ${s.env.ok} · warn ${s.env.warn} · missing ${s.env.missing}</div></div>
        <div class="card"><div class="k">引擎</div>
          <div class="v ${s.engine.valid ? "ok" : "bad"}">${s.engine.valid ? "有效" : "无效"}</div>
          <div class="s">${esc(s.engine.root)}</div></div>
        <div class="card"><div class="k">构建产物</div>
          <div class="v">${s.engine.artifact_count}</div>
          <div class="s">bin/ 下的文件数</div></div>
      </div>
      <div class="panel"><h3>构建状态</h3>
        ${cur ? '<p>正在构建：' + esc(cur.label) + " " + badge("running") + "</p>"
              : '<p>当前无构建任务。最近一次：' +
                (last ? esc(last.label) + " " + badge(last.status) +
                  " · 退出码 " + esc(last.exit_code) + " · " + esc(last.ended)
                  : '<span class="hint">尚未执行过构建</span>') + "</p>"}
        ${logTail ? '<div class="log" id="console-log">' + esc(logTail) + "</div>" : ""}
      </div>
      <div class="panel"><h3>项目列表</h3>
        <table><thead><tr><th>名称</th><th>路径</th></tr></thead><tbody>${projRows}</tbody></table>
      </div>`;
  };
  await render();
  setPoll(async () => { try { await render(); } catch (e) { /* keep last view */ } }, 5000);
});

/* ================= env: check ================= */
reg("env-check", "环境检查", async (el) => {
  const render = async () => {
    const data = await api("/api/env/check");
    const rows = data.items.map(it => `
      <tr>
        <td>${dot(it.status)}${esc(it.name)}</td>
        <td class="mono">${esc(it.detail)}</td>
        <td>${it.status === "ok"
          ? '<span class="badge ok">正常</span>'
          : it.status === "warn" ? '<span class="badge stopped">提醒</span>'
          : '<span class="badge failed">缺失</span>'}</td>
        <td>${it.status !== "ok" ? '<a href="#/env-guide">查看引导 →</a>' : ""}</td>
      </tr>`).join("");
    el.innerHTML = `
      <div class="banner ${data.overall}">
        ${data.overall === "ready"
          ? "环境已就绪，可以正常开发与构建。检测时间 " + esc(data.generated)
          : "环境未完全就绪：缺失项请按「配置引导」处理（引导不含下载）。检测时间 " + esc(data.generated)}
      </div>
      <div class="panel">
        <table>
          <thead><tr><th style="width:26%">检查项</th><th>详情</th><th style="width:12%">状态</th><th style="width:14%"></th></tr></thead>
          <tbody>${rows}</tbody>
        </table>
        <div class="form-actions"><button class="primary" id="btn-recheck">重新检测</button></div>
      </div>`;
    document.getElementById("btn-recheck").addEventListener("click", render);
  };
  await render();
});

/* ================= env: guide ================= */
reg("env-guide", "配置引导", async (el) => {
  const data = await api("/api/env/guide");
  if (!data.items.length) {
    el.innerHTML = '<div class="banner ready">所有环境项均正常，无需引导。</div>';
    return;
  }
  const cards = data.items.map(it => `
    <div class="panel">
      <h3>${dot(it.status)}${esc(it.name)}（${it.status === "warn" ? "提醒" : "缺失"}）</h3>
      <p class="mono hint">${esc(it.detail)}</p>
      <ol class="guide-steps">${it.guide.map(g => "<li>" + esc(g) + "</li>").join("")}</ol>
    </div>`).join("");
  el.innerHTML = `
    <div class="banner incomplete">以下检测项未完全就绪。按步骤处理后回到「环境检查」重新检测。本引导只指路，不包含任何下载。</div>
    ${cards}
    <div class="form-actions"><a href="#/env-paths"><button>前往路径设置</button></a></div>`;
});

/* ================= env: paths ================= */
reg("env-paths", "路径设置", async (el) => {
  const s = await api("/api/settings");
  el.innerHTML = `
    <div class="panel"><h3>路径配置</h3>
      <p class="hint">保存后回到「环境检查」重新检测生效。</p>
      <div class="form-row">
        <label>引擎源码根目录（内含 Makefile 与 src/）</label>
        <div style="display:flex; gap:8px">
          <input id="p-engine" style="flex:1" value="${esc(s.engine_root)}">
          <button class="small" id="p-engine-browse">浏览…</button>
        </div>
        <label>qot 根目录（可选，内含 qotc.exe 与 runtime/；留空则探测引擎 Makefile 的 QOT_ROOT）</label>
        <div style="display:flex; gap:8px">
          <input id="p-qot" style="flex:1" value="${esc(s.qot_root)}">
          <button class="small" id="p-qot-browse">浏览…</button>
        </div>
        <label>命令防护（拦截破坏性命令；关闭后仅记录审计日志不拦截）</label>
        <select id="p-guard" style="width:180px">
          <option value="true" ${s.guard_enabled ? "selected" : ""}>开启（推荐）</option>
          <option value="false" ${s.guard_enabled ? "" : "selected"}>关闭</option>
        </select>
        <div class="form-actions">
          <button id="btn-probe">探测</button>
          <button class="primary" id="btn-save">保存</button>
        </div>
        <div id="probe-result" style="margin-top:12px"></div>
      </div>
    </div>`;
  const readForm = () => ({
    engine_root: document.getElementById("p-engine").value.trim(),
    qot_root: document.getElementById("p-qot").value.trim(),
    guard_enabled: document.getElementById("p-guard").value === "true",
  });
  document.getElementById("p-engine-browse").addEventListener("click", () => {
    pickPath(document.getElementById("p-engine"), { dirsOnly: true });
  });
  document.getElementById("p-qot-browse").addEventListener("click", () => {
    pickPath(document.getElementById("p-qot"), { dirsOnly: true });
  });
  document.getElementById("btn-probe").addEventListener("click", async () => {
    const r = await api("/api/settings/probe", { body: readForm() });
    const out = document.getElementById("probe-result");
    out.innerHTML = `
      <table>
        <tr><td>${dot(r.engine_valid ? "ok" : "missing")}引擎根目录有效</td>
            <td class="mono">${esc(r.engine_root)}</td></tr>
        <tr><td class="hint">Makefile/src/modules 工具/bin</td>
            <td class="mono">${r.engine_detail.makefile ? "有" : "无"} · ${r.engine_detail.src ? "有" : "无"} · ${r.engine_detail.modules_tool ? "有" : "无"} · ${r.engine_detail.bin ? "有" : "无"}</td></tr>
        <tr><td>${dot(r.qot_valid ? "ok" : "warn")}qot 工具链</td>
            <td class="mono">${esc(r.qot_root || "（未配置）")}</td></tr>
      </table>`;
  });
  document.getElementById("btn-save").addEventListener("click", async () => {
    await api("/api/settings", { body: readForm() });
    toast("设置已保存");
  });
});

/* ================= engine ================= */
reg("engine-overview", "引擎概览", async (el) => {
  const data = await api("/api/engine/overview");
  const p = data.paths;
  el.innerHTML = `
    <div class="banner ${data.valid ? "ready" : "incomplete"}">
      ${data.valid ? "引擎源码有效。" : "引擎源码无效（缺 Makefile 或 src/），请到「关于环境 → 路径设置」修正。"}
    </div>
    <div class="panel"><h3>路径</h3><table>
      <tr><td class="hint" style="width:180px">根目录</td><td class="mono">${esc(p.root)}</td></tr>
      <tr><td class="hint">Makefile</td><td>${p.makefile ? "有" : "无"}</td></tr>
      <tr><td class="hint">src/</td><td>${p.src ? "有" : "无"}</td></tr>
      <tr><td class="hint">tools/octa_modules.py</td><td>${p.modules_tool ? "有" : "无"}</td></tr>
      <tr><td class="hint">bin/ 产物</td><td>${data.artifact_count} 个文件</td></tr>
      <tr><td class="hint">build/ 输出</td><td>${p.build ? "存在" : "不存在（首次构建创建）"}</td></tr>
    </table></div>
    <div class="panel"><h3>快捷操作</h3>
      <a href="#/build-pipeline"><button class="primary">前往编译排线</button></a>
      <a href="#/engine-modules"><button>查看模块</button></a>
    </div>`;
});

reg("engine-modules", "模块一览", async (el) => {
  const data = await api("/api/engine/modules");
  if (data.error) {
    el.innerHTML = '<div class="banner incomplete">读取模块失败：' + esc(data.error) + "</div>";
    return;
  }
  const rows = data.modules.map(m =>
    "<tr><td>" + esc(m.name) + '</td><td class="mono">' +
    (m.deps.length ? esc(m.deps.join(", ")) : '<span class="hint">（无）</span>') +
    "</td><td>" + m.sources + "</td></tr>").join("");
  const en = data.enabled
    ? '<p class="hint">当前启用 ' + data.enabled.count + " 个模块：" +
      '<span class="mono">' + esc(data.enabled.names.join(" ")) + "</span></p>"
    : "";
  el.innerHTML = `
    <div class="panel">
      ${en}
      <table>
        <thead><tr><th style="width:18%">模块</th><th>依赖</th><th style="width:10%">源文件数</th></tr></thead>
        <tbody>${rows}</tbody>
      </table>
    </div>`;
});

reg("engine-artifacts", "构建产物", async (el) => {
  const data = await api("/api/engine/artifacts");
  if (!data.artifacts.length) {
    el.innerHTML = '<div class="banner incomplete">bin/ 下暂无产物，先到「编译排线」执行构建。</div>';
    return;
  }
  const rows = data.artifacts.map(a =>
    '<tr><td class="mono">' + esc(a.name) + "</td><td>" + fmtSize(a.size) +
    '</td><td class="mono">' + esc(a.mtime) + "</td></tr>").join("");
  el.innerHTML = `
    <div class="panel"><p class="hint">目录：${esc(data.engine_root)}\\bin</p>
      <table>
        <thead><tr><th>文件</th><th style="width:14%">大小</th><th style="width:22%">修改时间</th></tr></thead>
        <tbody>${rows}</tbody>
      </table>
    </div>`;
});

/* ================= build pipeline ================= */
let buildLog = { since: 0 };
let buildStream = null;

reg("build-pipeline", "构建流水线", async (el) => {
  const [tg, modsData] = await Promise.all([
    api("/api/build/targets"),
    api("/api/engine/modules").catch(() => ({ modules: [] })),
  ]);
  const options = tg.targets.map(t =>
    '<option value="' + esc(t) + '">' + esc(t) + "</option>").join("");
  const modRows = (modsData.modules || []).map(m =>
    '<tr><td><input type="checkbox" class="mod-ck" value="' + esc(m.name) + '"></td>' +
    "<td>" + esc(m.name) + '</td><td class="mono">' + (m.deps.length ? esc(m.deps.join(", ")) : "-") +
    "</td><td>" + m.sources + "</td></tr>").join("");
  el.innerHTML = `
    <div class="panel">
      <h3>构建任务</h3>
      ${tg.engine_valid ? "" : '<div class="banner incomplete">引擎路径无效，无法在引擎目录执行构建。</div>'}
      <div class="mode-tabs">
        <button id="tab-target" class="active">构建目标</button>
        <button id="tab-modules">模块库选择</button>
        <button id="tab-cmd">自定义命令</button>
      </div>
      <div class="form-row" id="mode-target">
        <label>构建目标（来自引擎 Makefile）</label>
        <select id="b-target" style="width:100%">${options || "<option value=''>（无可用目标）</option>"}</select>
        <div class="qot-row">
          <input type="checkbox" id="b-with-qot" ${tg.qot_available ? "checked" : ""}>
          <label for="b-with-qot" style="margin:0">包含 qot 产物（octa_bridge / scene_module；需要 qot 工具链${tg.qot_available ? "，已检测到" : "——未检测到，取消勾选即可正常编译"})</label>
        </div>
      </div>
      <div class="form-row" id="mode-modules" style="display:none">
        <div class="qot-row">
          <label style="margin:0"><input type="radio" name="mod-mode" value="include" checked> 包含式（编译所选模块 + 其依赖闭包）</label>
          <label style="margin:0"><input type="radio" name="mod-mode" value="disable"> 排除式（全量减去所选模块）</label>
          <button class="small" id="mod-all">全选</button>
          <button class="small" id="mod-none">清空</button>
        </div>
        <div class="mod-table" style="max-height:300px; overflow-y:auto">
          <table><thead><tr><th style="width:36px"></th><th style="width:110px">模块</th><th>依赖</th><th style="width:70px">源文件</th></tr></thead>
          <tbody>${modRows || '<tr><td colspan="4" class="hint">模块表不可用</td></tr>'}</tbody></table>
        </div>
        <div class="mod-closure hint" id="mod-closure">勾选模块后显示依赖闭包与产物（build/libocta_&lt;模块&gt;.a）。</div>
      </div>
      <div class="form-row" id="mode-cmd" style="display:none">
        <label>自定义完整命令（例如 mingw32-make -j4 all）</label>
        <input id="b-cmd" style="width:100%" placeholder="完整命令行">
      </div>
      <div class="form-row">
        <label>并行作业数 -j</label>
        <input id="b-jobs" value="4" style="width:80px">
        <div class="form-actions">
          <button class="primary" id="b-start">启动构建</button>
          <button class="danger" id="b-stop">停止当前</button>
        </div>
      </div>
    </div>
    <div class="panel">
      <h3>状态 <span id="b-status"></span></h3>
      <p class="hint" id="b-meta"></p>
      <div id="b-queue"></div>
      <div class="log" id="b-log"></div>
    </div>`;
  buildLog = { since: 0 };
  const logEl = document.getElementById("b-log");
  const logNode = document.createTextNode("");
  logEl.textContent = "";
  logEl.appendChild(logNode);
  const statusEl = document.getElementById("b-status");
  const metaEl = document.getElementById("b-meta");
  const queueEl = document.getElementById("b-queue");
  const btnStart = document.getElementById("b-start");
  const btnStop = document.getElementById("b-stop");

  function appendLines(lines) {
    if (!lines || !lines.length) return;
    const stick = logEl.scrollTop + logEl.clientHeight >= logEl.scrollHeight - 24;
    logNode.appendData((logNode.length ? "\n" : "") + lines.join("\n"));
    if (stick) logEl.scrollTop = logEl.scrollHeight;
  }
  function clearLog() {
    if (logNode.length) logNode.deleteData(0, logNode.length);
  }
  function renderQueue(queued) {
    if (!queued || !queued.length) { queueEl.innerHTML = ""; return; }
    queueEl.innerHTML = "<h3>队列中</h3>" + queued.map(q =>
      '<p class="hint">#' + q.id + " " + esc(q.label) +
      ' <button class="small danger" data-cancel="' + q.id + '">取消</button></p>').join("");
    queueEl.querySelectorAll("[data-cancel]").forEach(btn => {
      btn.addEventListener("click", async () => {
        try {
          await api("/api/build/cancel/" + btn.dataset.cancel, { body: {} });
          toast("已取消排队任务");
          refresh();
        } catch (err) { toast(err.message, true); }
      });
    });
  }
  function applyStatus(job, queued) {
    renderQueue(queued);
    if (!job) {
      statusEl.innerHTML = badge("none");
      metaEl.textContent = "尚无构建任务。";
      btnStart.disabled = false;
      btnStop.disabled = true;
      return;
    }
    if (buildLog.id !== job.id) {
      buildLog.id = job.id;
      buildLog.since = 0;
      clearLog();
    }
    if (job.reset) clearLog();
    appendLines(job.log_lines);
    buildLog.since = job.total_lines;
    statusEl.innerHTML = badge(job.running ? "running" : job.status);
    metaEl.textContent = "#" + job.id + " " + job.label + " · cwd " + job.cwd +
      (job.exit_code != null ? " · 退出码 " + job.exit_code : "") +
      (job.ended ? " · " + job.ended : "");
    btnStart.disabled = job.running;
    btnStop.disabled = !job.running;
  }
  function stopStream() {
    if (buildStream) { buildStream.close(); buildStream = null; }
  }
  function startStream() {
    stopStream();
    clearPoll();
    if (!window.EventSource) { setPoll(refresh, 1000); return; }
    buildStream = new EventSource("/api/build/stream");
    buildStream.onmessage = (ev) => {
      const d = JSON.parse(ev.data);
      if (d.idle) { stopStream(); setPoll(refresh, 1500); return; }
      applyStatus(d, null);
    };
    buildStream.onerror = () => {
      stopStream();
      refresh().catch(() => {});
      setPoll(refresh, 1500);
    };
  }
  async function refresh() {
    const data = await api("/api/build/status?since=" + buildLog.since);
    applyStatus(data.job, data.queued);
    if (data.running && !buildStream) startStream();
  }
  btnStart.addEventListener("click", async () => {
    const jobs = document.getElementById("b-jobs").value;
    let body = null;
    if (curMode === "target") {
      body = { target: document.getElementById("b-target").value, jobs,
               with_qot: document.getElementById("b-with-qot").checked };
    } else if (curMode === "modules") {
      const picked = Array.from(document.querySelectorAll(".mod-ck:checked"))
        .map(c => c.value);
      if (!picked.length) { toast("请先勾选模块", true); return; }
      const mode = document.querySelector('input[name="mod-mode"]:checked').value;
      body = { endpoint: "/api/build/modules", payload: { mode, modules: picked, jobs } };
    } else {
      const cmd = document.getElementById("b-cmd").value.trim();
      if (!cmd) { toast("请输入自定义命令", true); return; }
      body = { command: cmd };
    }
    try {
      const r = body.endpoint
        ? await api(body.endpoint, { body: body.payload })
        : await api("/api/build/start", { body });
      const libs = r.libs && r.libs.length ? "，产物 " + r.libs.length + " 个库" : "";
      toast(r.queued ? "已加入构建队列" + libs : "构建已启动" + libs);
      startStream();
    } catch (err) { toast(err.message, true); }
  });
  btnStop.addEventListener("click", async () => {
    try {
      await api("/api/build/stop", { body: {} });
      toast("已请求停止当前构建");
    } catch (err) { toast(err.message, true); }
  });

  // mode tabs
  let curMode = "target";
  const tabs = { target: "tab-target", modules: "tab-modules", cmd: "tab-cmd" };
  const panes = { target: "mode-target", modules: "mode-modules", cmd: "mode-cmd" };
  function switchMode(mode) {
    curMode = mode;
    for (const key of Object.keys(tabs)) {
      document.getElementById(tabs[key]).classList.toggle("active", key === mode);
      document.getElementById(panes[key]).style.display = key === mode ? "" : "none";
    }
  }
  for (const key of Object.keys(tabs)) {
    document.getElementById(tabs[key]).addEventListener("click", () => switchMode(key));
  }

  // module closure preview (debounced)
  let closureTimer = null;
  const closureEl = document.getElementById("mod-closure");
  async function refreshClosure() {
    const picked = Array.from(document.querySelectorAll(".mod-ck:checked")).map(c => c.value);
    if (!picked.length) {
      closureEl.innerHTML = "勾选模块后显示依赖闭包与产物（build/libocta_&lt;模块&gt;.a）。";
      return;
    }
    const mode = document.querySelector('input[name="mod-mode"]:checked').value;
    try {
      const r = await api("/api/build/modules/preview", { body: { mode, modules: picked } });
      closureEl.innerHTML = "闭包 " + r.closure.length + " 个模块：" +
        '<span class="mono">' + esc(r.closure.join(" ")) + "</span><br>产物：" +
        '<span class="mono">' + esc(r.libs.join("　")) + "</span>";
    } catch (err) {
      closureEl.innerHTML = '<span style="color:var(--bad)">' + esc(err.message) + "</span>";
    }
  }
  document.querySelectorAll(".mod-ck").forEach(ck => {
    ck.addEventListener("change", () => {
      clearTimeout(closureTimer);
      closureTimer = setTimeout(refreshClosure, 150);
    });
  });
  document.querySelectorAll('input[name="mod-mode"]').forEach(radio => {
    radio.addEventListener("change", refreshClosure);
  });
  document.getElementById("mod-all").addEventListener("click", () => {
    document.querySelectorAll(".mod-ck").forEach(c => { c.checked = true; });
    refreshClosure();
  });
  document.getElementById("mod-none").addEventListener("click", () => {
    document.querySelectorAll(".mod-ck").forEach(c => { c.checked = false; });
    refreshClosure();
  });
  await refresh();
  startStream();
});

reg("build-history", "构建历史", async (el) => {
  const data = await api("/api/build/history");
  if (!data.builds.length) {
    el.innerHTML = '<div class="banner incomplete">尚无构建历史。到「构建流水线」执行一次构建。</div>';
    return;
  }
  const rows = data.builds.map(b =>
    "<tr><td>" + b.id + "</td><td>" + esc(b.label) + "</td><td>" + badge(b.status) +
    "</td><td>" + esc(b.exit_code) + "</td><td>" + esc(b.duration) + "s</td>" +
    '<td class="mono">' + esc(b.started) + "</td><td>" + b.log_lines + "</td></tr>").join("");
  const last = data.builds[0];
  el.innerHTML = `
    <div class="panel">
      <table>
        <thead><tr><th>#</th><th>任务</th><th>状态</th><th>退出码</th><th>耗时</th><th>开始时间</th><th>日志行</th></tr></thead>
        <tbody>${rows}</tbody>
      </table>
    </div>
    <div class="panel"><h3>最近一次日志尾部（# ${last.id}）</h3>
      <div class="log">${esc((last.log_tail || []).join("\n"))}</div>
    </div>`;
});

/* ================= projects ================= */
function projCard(p, runningList) {
  const running = (runningList || []).filter(r => r.project_id === p.id);
  const runInfo = running.length
    ? '<span class="badge running">运行中 pid ' + running.map(r => r.pid).join(",") + "</span>"
    : "";
  return `
    <div class="proj-card" data-id="${p.id}">
      <div class="head"><span class="name">${esc(p.name)}</span>
        <span class="hint">#${p.id} · ${esc(p.created)} ${runInfo}</span></div>
      <div class="meta mono">${esc(p.path)}</div>
      <div class="meta hint">构建：${esc(p.build_cmd || "（未设置）")}　运行：${esc(p.run_cmd || "（未设置）")}</div>
      ${p.notes ? '<div class="meta hint">备注：' + esc(p.notes) + "</div>" : ""}
      <div class="actions">
        <button class="small primary" data-act="run">运行</button>
        <button class="small danger" data-act="stop" ${running.length ? "" : "disabled"}>停止</button>
        <button class="small" data-act="build">构建</button>
        <button class="small" data-act="edit">编辑</button>
        <button class="small danger" data-act="del">删除</button>
      </div>
      <div class="edit-area" style="display:none; margin-top:10px">
        <label>名称</label><input class="e-name" style="width:100%" value="${esc(p.name)}">
        <label>路径</label><input class="e-path" style="width:100%" value="${esc(p.path)}">
        <label>构建命令</label><input class="e-build" style="width:100%" value="${esc(p.build_cmd)}">
        <label>运行命令</label><input class="e-run" style="width:100%" value="${esc(p.run_cmd)}">
        <label>备注</label><input class="e-notes" style="width:100%" value="${esc(p.notes)}">
        <div class="form-actions"><button class="small primary e-save">保存</button>
        <button class="small e-cancel">取消</button></div>
      </div>
    </div>`;
}

reg("projects-list", "项目列表", async (el) => {
  const render = async () => {
    const [data, run] = await Promise.all([
      api("/api/projects"),
      api("/api/projects/running").catch(() => ({ running: [] })),
    ]);
    el.innerHTML = data.projects.length
      ? data.projects.map(p => projCard(p, run.running)).join("")
      : '<div class="banner incomplete">尚无项目。到「新建项目」添加（例如把 test/arena 加入管理）。</div>';
    el.querySelectorAll(".proj-card").forEach(card => {
      const pid = Number(card.dataset.id);
      card.querySelector('[data-act="run"]').addEventListener("click", async () => {
        const r = await api("/api/projects/" + pid + "/run", { body: {} });
        if (r.ok) toast("已启动进程（pid " + r.pid + "）");
        else toast(r.error, true);
        render();
      });
      card.querySelector('[data-act="stop"]').addEventListener("click", async () => {
        const r = await api("/api/projects/" + pid + "/stop", { body: {} });
        toast(r.stopped ? "已停止 " + r.stopped + " 个进程" : "没有运行中的进程");
        render();
      });
      card.querySelector('[data-act="build"]').addEventListener("click", async () => {
        const r = await api("/api/projects/" + pid + "/build", { body: {} });
        if (r.ok) { toast(r.queued ? "已加入构建队列" : "构建已启动，前往「编译排线」查看日志"); location.hash = "#/build-pipeline"; }
        else toast(r.error, true);
      });
      card.querySelector('[data-act="del"]').addEventListener("click", async () => {
        if (!confirm("确认删除该项目（停止其运行进程并移除记录，不动磁盘）？")) return;
        await api("/api/projects/" + pid, { method: "DELETE" });
        toast("已删除");
        render();
      });
      const area = card.querySelector(".edit-area");
      card.querySelector('[data-act="edit"]').addEventListener("click", () => {
        area.style.display = area.style.display === "none" ? "block" : "none";
      });
      card.querySelector(".e-cancel").addEventListener("click", () => { area.style.display = "none"; });
      card.querySelector(".e-save").addEventListener("click", async () => {
        await api("/api/projects/" + pid, { method: "PUT", body: {
          name: card.querySelector(".e-name").value,
          path: card.querySelector(".e-path").value,
          build_cmd: card.querySelector(".e-build").value,
          run_cmd: card.querySelector(".e-run").value,
          notes: card.querySelector(".e-notes").value,
        }});
        toast("已保存");
        render();
      });
    });
  };
  await render();
});

reg("projects-new", "新建项目", async (el) => {
  el.innerHTML = `
    <div class="panel"><h3>添加项目</h3>
      <div class="form-row">
        <label>项目名称</label>
        <input id="n-name" style="width:100%" placeholder="例如：octa-arena">
        <label>项目路径</label>
        <div style="display:flex; gap:8px">
          <input id="n-path" style="flex:1" placeholder="例如：e:\\Agrt-web\\octa-engine\\test\\arena">
          <button class="small" id="n-path-browse">浏览…</button>
        </div>
        <div class="form-actions"><button id="n-scan">扫描目录</button></div>
        <div id="n-scan-result" style="margin-top:10px"></div>
        <label>构建命令</label>
        <input id="n-build" style="width:100%" placeholder="例如：mingw32-make -j4">
        <label>运行命令（相对项目路径执行）</label>
        <input id="n-run" style="width:100%" placeholder="例如：bin\\octa_range.exe">
        <label>备注</label>
        <input id="n-notes" style="width:100%">
        <div class="form-actions">
          <button class="primary" id="n-add">添加项目</button>
        </div>
      </div>
    </div>`;
  document.getElementById("n-path-browse").addEventListener("click", () => {
    pickPath(document.getElementById("n-path"), { dirsOnly: true });
  });
  document.getElementById("n-scan").addEventListener("click", async () => {
    const path = document.getElementById("n-path").value.trim();
    if (!path) { toast("请先填写项目路径", true); return; }
    const r = await api("/api/projects/scan", { body: { path } });
    const out = document.getElementById("n-scan-result");
    if (!r.valid) {
      out.innerHTML = '<div class="banner incomplete">目录不存在：' + esc(r.path) + "</div>";
      return;
    }
    out.innerHTML = `
      <table>
        <tr><td>${dot("ok")}目录</td><td class="mono">${esc(r.path)}</td></tr>
        <tr><td>${dot(r.has_makefile ? "ok" : "warn")}Makefile</td><td>${r.has_makefile ? "有" : "无"}</td></tr>
        <tr><td class="hint">bin/*.exe</td><td class="mono">${r.exes.length ? esc(r.exes.join("　")) : "（无）"}</td></tr>
      </table>`;
    if (r.suggested_build_cmd) document.getElementById("n-build").value = r.suggested_build_cmd;
    if (r.suggested_run_cmd) document.getElementById("n-run").value = r.suggested_run_cmd;
  });
  document.getElementById("n-add").addEventListener("click", async () => {
    const body = {
      name: document.getElementById("n-name").value,
      path: document.getElementById("n-path").value,
      build_cmd: document.getElementById("n-build").value,
      run_cmd: document.getElementById("n-run").value,
      notes: document.getElementById("n-notes").value,
    };
    if (!body.path.trim()) { toast("路径必填", true); return; }
    try {
      await api("/api/projects", { body });
      toast("项目已添加");
      location.hash = "#/projects-list";
    } catch (err) { toast(err.message, true); }
  });
});

/* ---- boot ---- */
window.addEventListener("hashchange", navigate);
navigate();

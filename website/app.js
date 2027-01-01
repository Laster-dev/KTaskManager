(() => {
  const REPO = "Laster-dev/KTaskManager";

  const I18N = {
    zh: {
      "nav.preview": "界面预览",
      "nav.features": "核心特性",
      "nav.compare": "横向对比",
      "nav.mcp": "CLI & MCP",
      "nav.download": "下载与签名",
      "hero.badge": "C++20 原生单文件 · Windows 10 & 11",
      "hero.title1": "极致轻快的原生",
      "hero.title2": "Fluent 2 任务管理器",
      "hero.desc": "零外部运行时依赖、约 2.8 MB 单文件便携版。100% 对齐 Windows 原生系统指标，融合 Mica / Acrylic 视觉层次与 144Hz 丝滑渲染，内置单进程 ETW 监控、数字签名深度校验、文件锁检查器、WSL 进程监控与 AI MCP Server。",
      "hero.download": "直接下载 Windows x64",
      "hero.download.arm64": "直接下载 Windows ARM64",
      "hero.trywasm": "在网页内直接体验 (WASM)",
      "hero.releases": "全部版本",
      "route.probing": "正在自动检测最快下载线路...",
      "route.auto": "自动",
      "route.direct": "直连",
      "metric.size": "单文件零依赖",
      "metric.fps": "硬件加速 / CPU 回退",
      "metric.parity": "原生指标对齐",
      "metric.telemetry": "遥测与后台残留",
      "win.title": "KTaskManager",
      "mode.shots": "高清界面预览",
      "mode.wasm": "▶ 原版 WASM 实时体验",
      "tab.processes": "进程",
      "tab.performance": "性能",
      "tab.apphistory": "应用历史",
      "tab.startup": "启动应用",
      "tab.users": "用户",
      "tab.details": "详细信息",
      "tab.services": "服务",
      "tab.connections": "连接",
      "tab.filelock": "文件锁",
      "tab.run": "运行新任务",
      "tab.settings": "设置 & MCP",
      "cap.processes": "进程视图：原生分组与进程树切换、数字签名校验、管理员盾牌、热力图与 GPU 引擎",
      "cap.performance": "性能视图：CPU/内存/磁盘/网络/GPU/NPU/电池/蓝牙，可拖动分栏与自定义曲线配色",
      "cap.app-history": "应用历史记录：读取系统 SRUM 数据库，完整统计 UWP / 现代应用资源消耗",
      "cap.startup": "启动应用：快速查看与管理开机自启项目与启动影响",
      "cap.users": "用户会话：按登录用户聚合进程资源占用并支持快捷管理",
      "cap.details": "详细信息：完整 PID、优先级、I/O 优先级、CPU 亲和性、等待链与转储文件",
      "cap.services": "系统服务：直接启停、重启并跳转至承载服务的目标进程",
      "cap.connections": "网络连接：实时查看 TCP/UDP 端点、端口占用并定位所属进程",
      "cap.file-lock": "文件锁检查器：拖拽任意文件或通过资源管理器右键立即定位占用句柄的进程",
      "cap.run-new-task": "5 级权限运行新任务：支持低 / 标准 / 管理员 / SYSTEM / TrustedInstaller 权限",
      "cap.settings-system": "系统设置：一键替代原生任务管理器、资源管理器右键集成与 AI MCP 配置",
      "feat.heading": "为极致观测体验而生",
      "feat.sub": "打开即看、看得更透、关掉无残留——把 Windows 系统内核指标与现代桌面渲染合二为一。",
      "f1.tag": "进程洞察 & 安全校验",
      "f1.title": "一眼识别进程状态、权限与签名真伪",
      "f1.desc": "支持应用分组与父子进程树一键切换、拾取窗口直达目标进程；内置二进制数字签名深度校验（未签名标黄、伪造签名标红）、管理员权限盾牌、原生「优先级与核心」二级菜单（进程 / I/O / 内存 / CPU 亲和性）以及右键「复制」子菜单。",
      "f2.tag": "硬件与 AI PC",
      "f2.title": "完整硬件性能套件",
      "f2.desc": "覆盖 CPU（P/E 核心拓扑与 EMI 功耗）、内存组成与备用列表清理、磁盘（SATA/USB/NVMe 识别与 SMART 温度）、网络、D3DKMT 多引擎 GPU、MCDM 独立 NPU、电池与电源计划一键切换，以及零 WinRT 依赖的蓝牙电量查看。",
      "f3.tag": "KerneTile 渲染引擎",
      "f3.title": "144Hz 丝滑流畅，可选零 GPU 模式",
      "f3.desc": "基于自研 C++20 KerneTile UI 框架，采用分层瓦片着色器与脏区合成，原生支持 Windows 11 Mica / Mica Alt / Acrylic 与浅深色切换；在 Windows Server 或远程桌面下自动支持纯 CPU 软件绘制。",
      "f4.tag": "深度诊断工具",
      "f4.title": "单进程 ETW 监控与文件锁检查器",
      "f4.desc": "右键任意进程打开实时监控标签页，追踪 CPU/内存/GPU 曲线、ETW 文件 I/O、网络与 DNS、线程与加载模块；支持拖拽文件或系统资源管理器右键直查文件占用句柄。",
      "f5.tag": "高阶系统能力",
      "f5.title": "WSL 2 进程监控 & 5 级权限启动",
      "f5.desc": "通过 AF_HYPERV 直接查看运行中的 WSL 发行版与 Linux 进程；内置 5 级权限「运行新任务」（低 / 标准 / 管理员 / SYSTEM / TrustedInstaller），同步系统 Win+R 历史。",
      "cmp.heading": "横向对比",
      "cmp.sub": "在低资源占用、原生指标精度与现代流畅界面之间取得平衡。",
      "cmp.dim": "维度",
      "cmp.win": "Windows 原生任务管理器",
      "cmp.r1": "体积与占用",
      "cmp.r1.ktm": "~2.8 MB 单文件，极低内存，可选零 GPU",
      "cmp.r1.win": "系统内置",
      "cmp.r1.arg": "内存占用较高（常见 200 MB+）",
      "cmp.r1.pe": "轻量经典 Win32",
      "cmp.r2": "界面与流畅度",
      "cmp.r2.ktm": "原生 Fluent 2（Mica / Acrylic），144Hz",
      "cmp.r2.win": "基础 Mica，高负载偶发卡顿",
      "cmp.r2.arg": "现代 GPU 渲染 UI",
      "cmp.r2.pe": "传统高密度列表",
      "cmp.r3": "原生指标对齐",
      "cmp.r3.ktm": "100% 对齐（含 SRUM 应用历史）",
      "cmp.r3.win": "基准",
      "cmp.r3.arg": "自定义统计指标",
      "cmp.r3.pe": "偏内核/句柄视图",
      "cmp.r4": "内置扩展能力",
      "cmp.r4.ktm": "ETW 监控、签名校验、文件锁、NPU/蓝牙、WSL、5 级提权、CLI + MCP",
      "cmp.r4.win": "基础标签页",
      "cmp.r4.arg": "30 天历史、自动规则、MCP",
      "cmp.r4.pe": "深度句柄与 DLL 调试",
      "mcp.heading": "原生 CLI & AI MCP Server",
      "mcp.sub": "同一个 KTaskManager.exe 即可直接输出结构化 JSON，或作为本地 stdio MCP Server 接入任意 AI 助手排查系统瓶颈。",
      "btn.copy": "复制",
      "btn.copied": "已复制",
      "dl.tag": "立即获取",
      "dl.title": "下载 KTaskManager",
      "dl.req": "系统要求：Windows 10 1607 (Build 14393) / Windows Server 2016 及以上 (x64 / ARM64)，推荐 Windows 11 22H2+。",
      "dl.btn": "下载 KTaskManager-windows-x64.exe",
      "dl.btn.arm64": "下载 KTaskManager-windows-arm64.exe",
      "dl.notes": "查看最新版本更新日志",
      "pol.tag": "透明与信任",
      "pol.signing.title": "代码签名声明 (Code Signing Policy)",
      "pol.privacy.title": "隐私政策 (Privacy Policy)"
    },
    en: {
      "nav.preview": "Preview",
      "nav.features": "Features",
      "nav.compare": "Comparison",
      "nav.mcp": "CLI & MCP",
      "nav.download": "Download & Signing",
      "hero.badge": "C++20 Single Executable · Windows 10 & 11",
      "hero.title1": "Blazing-Fast Native",
      "hero.title2": "Fluent 2 Task Manager",
      "hero.desc": "Zero runtime dependencies in a ~2.8 MB portable executable. 100% metric parity with Windows Task Manager, paired with Mica / Acrylic visuals, 144Hz rendering, per-process ETW monitoring, deep signature verification, File Lock Inspector, WSL monitoring, and a built-in AI MCP Server.",
      "hero.download": "Direct Download Windows x64",
      "hero.download.arm64": "Direct Download Windows ARM64",
      "hero.trywasm": "Try Live (WASM)",
      "hero.releases": "All Releases",
      "route.probing": "Auto-detecting fastest download route...",
      "route.auto": "Auto",
      "route.direct": "Direct",
      "metric.size": "Single Portable .exe",
      "metric.fps": "GPU / CPU Fallback",
      "metric.parity": "Native Metric Parity",
      "metric.telemetry": "Telemetry & Bloat",
      "win.title": "Task Manager",
      "win.search": "Type a name, publisher, or PID to search",
      "mode.shots": "Screenshots",
      "mode.wasm": "▶ Live WASM Demo",
      "mode.fullscreen": "↗ Fullscreen",
      "tab.processes": "Processes",
      "tab.performance": "Performance",
      "tab.apphistory": "App history",
      "tab.startup": "Startup apps",
      "tab.users": "Users",
      "tab.details": "Details",
      "tab.services": "Services",
      "tab.connections": "Connections",
      "tab.filelock": "File lock",
      "tab.run": "Run new task",
      "tab.settings": "Settings & MCP",
      "cap.processes": "Processes: Grouped & Process Tree views, signature verification, UAC shields, heatmap, and GPU engine",
      "cap.performance": "Performance: CPU, Memory, Disk, Network, GPU, NPU, Battery & Bluetooth with draggable splitter and custom colors",
      "cap.app-history": "App history: Native SRUM database telemetry for packaged & modern Windows applications",
      "cap.startup": "Startup apps: Inspect and toggle startup entries and startup impact",
      "cap.users": "Users: Per-session resource breakdown and quick process control",
      "cap.details": "Details: Full PID, Process/I/O/Memory priority, CPU affinity, wait chains, and memory dumps",
      "cap.services": "Services: Start, stop, restart services and jump directly to hosting processes",
      "cap.connections": "Connections: Live TCP/UDP endpoints, ports, and owning processes",
      "cap.file-lock": "File Lock Inspector: Drag & drop any locked file or invoke from Explorer context menu",
      "cap.run-new-task": "5-Level Run New Task: Low, Standard, Administrator, SYSTEM, and TrustedInstaller",
      "cap.settings-system": "Settings: One-click Task Manager replacement, Explorer menu integration, and AI MCP setup",
      "feat.heading": "Built for Instant System Visibility",
      "feat.sub": "Open instantly, inspect deeper, close cleanly — uniting Windows kernel telemetry with modern Fluent 2 rendering.",
      "f1.tag": "Process Insights & Security",
      "f1.title": "Spot Permissions, Status & Signatures at a Glance",
      "f1.desc": "Switch between Grouped and Process Tree views, pick any window to locate its process, inspect deep digital signatures (yellow unsigned, red forged/invalid), see UAC elevation shields, and adjust Process/I/O/Memory priority & CPU cores in one native submenu.",
      "f2.tag": "Hardware & AI PC",
      "f2.title": "Complete Hardware Telemetry Suite",
      "f2.desc": "Monitors CPU (P/E-Core topology & EMI power), Memory composition & Standby List purge, Disk (SATA/USB/NVMe & SMART temp), Network, D3DKMT multi-engine GPU, MCDM NPU, Battery & Power Plans, plus zero-WinRT Bluetooth battery levels.",
      "f3.tag": "KerneTile Engine",
      "f3.title": "144Hz Fluidity with Optional Zero-GPU Mode",
      "f3.desc": "Powered by our custom C++20 KerneTile UI framework with tiered tile shaders and dirty-rect composition. Supports Windows 11 Mica, Mica Alt, Acrylic, and automatic pure-CPU rendering for Windows Server / RDP.",
      "f4.tag": "Deep Diagnostics",
      "f4.title": "Per-Process ETW Monitor & File Lock Inspector",
      "f4.desc": "Open a dedicated live tab for any process to inspect real-time CPU/Memory/GPU charts, ETW File I/O, Network & DNS, threads, and modules — or drop any file to instantly see which process holds the lock.",
      "f5.tag": "Power-User Native Tools",
      "f5.title": "WSL 2 Monitor & 5-Level Run New Task",
      "f5.desc": "Inspect running WSL 2 distributions and Linux processes directly over AF_HYPERV, and launch tasks at Low, Standard, Administrator, SYSTEM, or TrustedInstaller privilege levels.",
      "cmp.heading": "Comparison",
      "cmp.sub": "Balancing minimal footprint, native metric accuracy, and modern Fluent 2 responsiveness.",
      "cmp.dim": "Dimension",
      "cmp.win": "Windows Task Manager",
      "cmp.r1": "Footprint",
      "cmp.r1.ktm": "~2.8 MB single .exe, ultra-low RAM, optional zero-GPU",
      "cmp.r1.win": "Built-in",
      "cmp.r1.arg": "High RAM (200 MB+ typical)",
      "cmp.r1.pe": "Lightweight classic Win32",
      "cmp.r2": "UI & Fluidity",
      "cmp.r2.ktm": "Native Fluent 2 (Mica / Acrylic), 144Hz",
      "cmp.r2.win": "Basic Mica, occasional stutter",
      "cmp.r2.arg": "Modern GPU UI",
      "cmp.r2.pe": "Classic dense tables",
      "cmp.r3": "Native Metric Parity",
      "cmp.r3.ktm": "100% aligned (including SRUM App History)",
      "cmp.r3.win": "Baseline",
      "cmp.r3.arg": "Custom metrics",
      "cmp.r3.pe": "Kernel/handle focused",
      "cmp.r4": "Built-in Extras",
      "cmp.r4.ktm": "ETW monitor, signature checks, File Lock, NPU/BT, WSL, 5-level run, CLI + MCP",
      "cmp.r4.win": "Core tabs only",
      "cmp.r4.arg": "30-day history, rules, MCP",
      "cmp.r4.pe": "Deep handle & DLL debugging",
      "mcp.heading": "Built-in CLI & AI MCP Server",
      "mcp.sub": "Use the exact same KTaskManager.exe for structured JSON snapshots or as a local stdio MCP Server for AI assistants.",
      "btn.copy": "Copy",
      "btn.copied": "Copied",
      "dl.tag": "Get Started",
      "dl.title": "Download KTaskManager",
      "dl.req": "Requirements: Windows 10 1607 (Build 14393) / Windows Server 2016 or later (x64 / ARM64). Windows 11 22H2+ recommended.",
      "dl.btn": "Download KTaskManager-windows-x64.exe",
      "dl.btn.arm64": "Download KTaskManager-windows-arm64.exe",
      "dl.notes": "View latest release notes",
      "pol.tag": "Trust & Transparency",
      "pol.signing.title": "Code Signing Policy",
      "pol.privacy.title": "Privacy Policy"
    }
  };

  const CODE_SNIPPETS = {
    mcp: `{
  "mcpServers": {
    "ktaskmanager": {
      "command": "C:\\\\Tools\\\\KTaskManager-windows-x64.exe",
      "args": ["--mcp"]
    }
  }
}`,
    cli: `# System summary in JSON
KTaskManager-windows-x64.exe --summary --json

# Live performance telemetry snapshot
KTaskManager-windows-x64.exe --performance --json

# Inspect which process locks a file
KTaskManager-windows-x64.exe --check-lock "C:\\path\\to\\locked.file"`
  };

  let currentLang = (navigator.language || "").toLowerCase().startsWith("zh") ? "zh" : "en";
  let currentShot = "processes";
  let currentCodeTab = "mcp";

  function applyLang(lang) {
    currentLang = lang;
    document.documentElement.lang = lang === "zh" ? "zh-CN" : "en";
    const dict = I18N[lang];
    document.querySelectorAll("[data-i18n]").forEach((el) => {
      const key = el.getAttribute("data-i18n");
      if (dict[key]) el.textContent = dict[key];
    });
    document.querySelectorAll("[data-lang]").forEach((btn) => {
      btn.classList.toggle("active", btn.getAttribute("data-lang") === lang);
    });
    updatePreviewCaption();
    if (typeof updateDownloadLinksAndStatus === "function") {
      updateDownloadLinksAndStatus();
    }
  }

  function updatePreviewCaption() {
    const capEl = document.getElementById("preview-caption");
    const key = "cap." + currentShot;
    if (capEl && I18N[currentLang][key]) {
      capEl.textContent = I18N[currentLang][key];
    }
  }

  // Theme toggle
  const savedTheme = localStorage.getItem("ktm-site-theme");
  if (savedTheme === "light" || savedTheme === "dark") {
    document.documentElement.setAttribute("data-theme", savedTheme);
  }
  document.getElementById("theme-toggle")?.addEventListener("click", () => {
    const next = document.documentElement.getAttribute("data-theme") === "dark" ? "light" : "dark";
    document.documentElement.setAttribute("data-theme", next);
    localStorage.setItem("ktm-site-theme", next);
  });

  // Language switcher
  document.querySelectorAll("[data-lang]").forEach((btn) => {
    btn.addEventListener("click", () => applyLang(btn.getAttribute("data-lang")));
  });

  // Screenshot Shimmer Skeleton + Interactive Window Navigation
  const shotFrame = document.getElementById("shot-frame");
  const previewImg = document.getElementById("preview-img");
  function finishShotLoad() {
    if (shotFrame) shotFrame.classList.remove("is-loading");
  }
  if (previewImg) {
    if (previewImg.complete && previewImg.naturalWidth > 0) {
      finishShotLoad();
    } else {
      previewImg.addEventListener("load", finishShotLoad);
      previewImg.addEventListener("error", finishShotLoad);
    }
  }

  document.querySelectorAll(".win-nav-item").forEach((btn) => {
    btn.addEventListener("click", () => {
      const shot = btn.getAttribute("data-shot");
      if (!shot || shot === currentShot) return;
      currentShot = shot;
      document.querySelectorAll(".win-nav-item").forEach((b) => {
        const active = b === btn;
        b.classList.toggle("active", active);
        b.setAttribute("aria-selected", active ? "true" : "false");
      });
      if (previewImg && shotFrame) {
        shotFrame.classList.add("is-loading");
        previewImg.src = `./screenshots/${shot}.png`;
        previewImg.alt = `KTaskManager ${shot}`;
        if (previewImg.complete && previewImg.naturalWidth > 0) {
          finishShotLoad();
        }
      }
      updatePreviewCaption();
    });
  });

  // Switch between Screenshots (with Skeleton) & Embedded C++20 WASM Live Sandbox
  let wasmLoaded = false;
  const shotsPanel = document.getElementById("shots-panel");
  const wasmPanel = document.getElementById("wasm-panel");
  const wasmIframe = document.getElementById("wasm-iframe");
  document.querySelectorAll("[data-stage-mode]").forEach((btn) => {
    btn.addEventListener("click", () => {
      const mode = btn.getAttribute("data-stage-mode");
      document.querySelectorAll("[data-stage-mode]").forEach((b) => {
        b.classList.toggle("active", b === btn);
      });
      const isWasm = mode === "wasm";
      if (shotsPanel) shotsPanel.style.display = isWasm ? "none" : "";
      if (wasmPanel) wasmPanel.hidden = !isWasm;
      if (isWasm && !wasmLoaded && wasmIframe) {
        wasmLoaded = true;
        wasmIframe.src = "./demo/index.html";
      }
    });
  });

  // Fluent Reveal pointer spotlight on cards
  document.querySelectorAll(".card").forEach((card) => {
    card.addEventListener("pointermove", (e) => {
      const r = card.getBoundingClientRect();
      card.style.setProperty("--mx", `${e.clientX - r.left}px`);
      card.style.setProperty("--my", `${e.clientY - r.top}px`);
    });
  });

  // Scroll-in reveal animation
  if ("IntersectionObserver" in window) {
    const targets = document.querySelectorAll(".card, .table-card, .code-card");
    const io = new IntersectionObserver((entries) => {
      entries.forEach((en) => {
        if (en.isIntersecting) {
          en.target.classList.add("is-visible");
          io.unobserve(en.target);
        }
      });
    }, { threshold: 0.08 });
    targets.forEach((el) => {
      el.classList.add("reveal-in");
      io.observe(el);
    });
  }

  // Code Tabs & Copy
  document.querySelectorAll("[data-code-tab]").forEach((btn) => {
    btn.addEventListener("click", () => {
      currentCodeTab = btn.getAttribute("data-code-tab");
      document.querySelectorAll("[data-code-tab]").forEach((b) => {
        b.classList.toggle("active", b === btn);
      });
      const codeEl = document.querySelector("#code-display code");
      if (codeEl) codeEl.textContent = CODE_SNIPPETS[currentCodeTab];
    });
  });

  const copyBtn = document.getElementById("copy-code-btn");
  copyBtn?.addEventListener("click", async () => {
    try {
      await navigator.clipboard.writeText(CODE_SNIPPETS[currentCodeTab]);
      copyBtn.textContent = I18N[currentLang]["btn.copied"];
      setTimeout(() => {
        copyBtn.textContent = I18N[currentLang]["btn.copy"];
      }, 1500);
    } catch {
      // Clipboard API unavailable
    }
  });

  // ==================== Direct Download & Auto Mirror Acceleration ====================
  const MIRRORS = {
    direct:  { id: "direct",  labelZh: "GitHub 直连",        labelEn: "GitHub Direct",      prefix: "",                        probe: "https://github.com/favicon.ico" },
    ghproxy: { id: "ghproxy", labelZh: "gh-proxy.org 加速",  labelEn: "gh-proxy.org Mirror", prefix: "https://gh-proxy.org/",   probe: "https://gh-proxy.org/" },
    ghfast:  { id: "ghfast",  labelZh: "ghfast.top 加速",    labelEn: "ghfast.top Mirror",   prefix: "https://ghfast.top/",     probe: "https://ghfast.top/" }
  };

  let latestTag = "v0.7.4";
  let selectedArch = "x64"; // x64 | arm64 (default x64)
  const archAssets = {
    x64: {
      name: "KTaskManager-windows-x64.exe",
      url: `https://github.com/${REPO}/releases/latest/download/KTaskManager-windows-x64.exe`,
      sizeMB: null,
      sha256: null
    },
    arm64: {
      name: "KTaskManager-windows-arm64.exe",
      url: `https://github.com/${REPO}/releases/latest/download/KTaskManager-windows-arm64.exe`,
      sizeMB: null,
      sha256: null
    }
  };
  let rawShaUrl = `https://github.com/${REPO}/releases/latest/download/SHA256SUMS.txt`;
  let selectedRouteMode = "auto"; // auto | direct | ghproxy | ghfast
  let bestAutoRoute = "direct";
  let routeLatencyMs = {};

  function buildDownloadUrl(rawUrl, routeId) {
    const m = MIRRORS[routeId] || MIRRORS.direct;
    return m.prefix ? (m.prefix + rawUrl) : rawUrl;
  }

  function effectiveRouteId() {
    return selectedRouteMode === "auto" ? bestAutoRoute : selectedRouteMode;
  }

  function updateDownloadLinksAndStatus() {
    const rid = effectiveRouteId();
    const asset = archAssets[selectedArch] || archAssets.x64;
    const exeHref = buildDownloadUrl(asset.url, rid);
    const shaHref = buildDownloadUrl(rawShaUrl, rid);

    const heroBtn = document.getElementById("hero-download-btn");
    const dlBtn = document.getElementById("dl-exe-btn");
    const shaLink = document.getElementById("dl-sha-link");
    if (heroBtn) {
      heroBtn.href = exeHref;
      heroBtn.setAttribute("download", asset.name);
      const heroLabel = heroBtn.querySelector("[data-i18n]");
      if (heroLabel) {
        const key = selectedArch === "arm64" ? "hero.download.arm64" : "hero.download";
        heroLabel.textContent = I18N[currentLang][key] || heroLabel.textContent;
      }
    }
    if (dlBtn) {
      dlBtn.href = exeHref;
      dlBtn.setAttribute("download", asset.name);
    }
    const dlLabel = document.getElementById("dl-exe-label");
    if (dlLabel) {
      const key = selectedArch === "arm64" ? "dl.btn.arm64" : "dl.btn";
      dlLabel.textContent = I18N[currentLang][key] || `Download ${asset.name}`;
    }
    const heroSize = document.getElementById("hero-size");
    if (heroSize) {
      heroSize.textContent = asset.sizeMB ? `${latestTag} · ${asset.sizeMB} MB` : `${latestTag} · ~2.8 MB`;
    }
    const shaEl = document.getElementById("sha-value");
    if (shaEl && asset.sha256) {
      shaEl.textContent = asset.sha256;
    }
    if (shaLink) shaLink.href = shaHref;

    document.querySelectorAll("[data-arch]").forEach((btn) => {
      btn.classList.toggle("active", btn.getAttribute("data-arch") === selectedArch);
    });

    const dot = document.getElementById("route-dot");
    const txt = document.getElementById("route-status-text");
    const m = MIRRORS[rid] || MIRRORS.direct;
    const ms = routeLatencyMs[rid];
    const msStr = typeof ms === "number" ? ` · ${ms}ms` : "";
    if (dot) {
      dot.classList.remove("probing", "mirror");
      if (rid !== "direct") dot.classList.add("mirror");
    }
    if (txt) {
      if (currentLang === "zh") {
        txt.textContent = (selectedRouteMode === "auto" ? "已自动优选：" : "当前线路：") + m.labelZh + msStr;
      } else {
        txt.textContent = (selectedRouteMode === "auto" ? "Auto-selected: " : "Route: ") + m.labelEn + msStr;
      }
    }
  }

  function probeEndpoint(url, timeoutMs) {
    return new Promise((resolve) => {
      const t0 = performance.now();
      const ctrl = new AbortController();
      const timer = setTimeout(() => {
        ctrl.abort();
        resolve({ ok: false, ms: timeoutMs });
      }, timeoutMs);
      fetch(url, { mode: "no-cors", cache: "no-store", signal: ctrl.signal })
        .then(() => {
          clearTimeout(timer);
          resolve({ ok: true, ms: Math.max(1, Math.round(performance.now() - t0)) });
        })
        .catch(() => {
          clearTimeout(timer);
          resolve({ ok: false, ms: timeoutMs });
        });
    });
  }

  async function detectBestDownloadRoute() {
    const [rDirect, rGhProxy, rGhFast] = await Promise.all([
      probeEndpoint(MIRRORS.direct.probe, 2200),
      probeEndpoint(MIRRORS.ghproxy.probe, 2500),
      probeEndpoint(MIRRORS.ghfast.probe, 2500)
    ]);

    if (rDirect.ok) routeLatencyMs.direct = rDirect.ms;
    if (rGhProxy.ok) routeLatencyMs.ghproxy = rGhProxy.ms;
    if (rGhFast.ok) routeLatencyMs.ghfast = rGhFast.ms;

    // Prefer direct GitHub if fast (< 850ms); otherwise pick the fastest reachable mirror
    if (rDirect.ok && rDirect.ms < 850) {
      bestAutoRoute = "direct";
    } else {
      const mirrorCandidates = [];
      if (rGhProxy.ok) mirrorCandidates.push({ id: "ghproxy", ms: rGhProxy.ms });
      if (rGhFast.ok) mirrorCandidates.push({ id: "ghfast", ms: rGhFast.ms });
      mirrorCandidates.sort((a, b) => a.ms - b.ms);
      if (mirrorCandidates.length > 0) {
        bestAutoRoute = mirrorCandidates[0].id;
      } else {
        bestAutoRoute = "direct";
      }
    }
    updateDownloadLinksAndStatus();
  }

  document.querySelectorAll("[data-arch]").forEach((btn) => {
    btn.addEventListener("click", () => {
      const arch = btn.getAttribute("data-arch");
      if (arch === "x64" || arch === "arm64") {
        selectedArch = arch;
        updateDownloadLinksAndStatus();
      }
    });
  });

  document.querySelectorAll("[data-route]").forEach((btn) => {
    btn.addEventListener("click", () => {
      selectedRouteMode = btn.getAttribute("data-route") || "auto";
      document.querySelectorAll("[data-route]").forEach((b) => {
        b.classList.toggle("active", b === btn);
      });
      updateDownloadLinksAndStatus();
    });
  });

  // Hero "Try Live (WASM)" button jumps to preview and switches to WASM tab
  document.getElementById("hero-try-wasm-btn")?.addEventListener("click", () => {
    const wasmTab = document.querySelector('[data-stage-mode="wasm"]');
    if (wasmTab) wasmTab.click();
    document.getElementById("preview")?.scrollIntoView({ behavior: "smooth", block: "center" });
  });

  // Live GitHub Repo & Latest Release metadata
  async function loadGitHubData() {
    try {
      const [repoRes, relRes] = await Promise.all([
        fetch(`https://api.github.com/repos/${REPO}`),
        fetch(`https://api.github.com/repos/${REPO}/releases/latest`)
      ]);

      if (repoRes.ok) {
        const repo = await repoRes.json();
        const starsEl = document.getElementById("gh-stars");
        if (starsEl && typeof repo.stargazers_count === "number") {
          starsEl.textContent = String(repo.stargazers_count);
        }
      }

      if (relRes.ok) {
        const rel = await relRes.json();
        latestTag = rel.tag_name || "v0.7.4";
        const navVer = document.getElementById("nav-version");
        if (navVer) navVer.textContent = latestTag;

        const assets = rel.assets || [];
        const x64Asset =
          assets.find((a) => a.name.toLowerCase().includes("x64") && a.name.endsWith(".exe")) ||
          assets.find((a) => a.name.endsWith(".exe") && !a.name.toLowerCase().includes("arm64"));
        const arm64Asset =
          assets.find((a) => a.name.toLowerCase().includes("arm64") && a.name.endsWith(".exe"));
        const shaAsset = assets.find((a) => a.name === "SHA256SUMS.txt");

        if (x64Asset) {
          archAssets.x64.name = x64Asset.name;
          archAssets.x64.url = x64Asset.browser_download_url;
          archAssets.x64.sizeMB = (x64Asset.size / (1024 * 1024)).toFixed(2);
          if (x64Asset.digest && x64Asset.digest.startsWith("sha256:")) {
            archAssets.x64.sha256 = x64Asset.digest.slice(7);
          }
        }
        if (arm64Asset) {
          archAssets.arm64.name = arm64Asset.name;
          archAssets.arm64.url = arm64Asset.browser_download_url;
          archAssets.arm64.sizeMB = (arm64Asset.size / (1024 * 1024)).toFixed(2);
          if (arm64Asset.digest && arm64Asset.digest.startsWith("sha256:")) {
            archAssets.arm64.sha256 = arm64Asset.digest.slice(7);
          }
        }
        if (shaAsset) {
          rawShaUrl = shaAsset.browser_download_url;
        }
        updateDownloadLinksAndStatus();
        const notesEl = document.getElementById("release-notes-pre");
        if (notesEl && rel.body) {
          notesEl.textContent = rel.body;
        }
      }
    } catch {
      const shaEl = document.getElementById("sha-value");
      if (shaEl && shaEl.textContent.startsWith("Loading")) {
        shaEl.textContent = "See SHA256SUMS.txt";
      }
    }
  }

  applyLang(currentLang);
  detectBestDownloadRoute();
  loadGitHubData();
})();

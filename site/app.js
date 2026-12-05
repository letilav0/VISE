/* VISE Developer Portal & GTA VI 1.0.2.1 Modding & RE Hub
 * Zero-dependency vanilla ES6+.
 */

(function () {
  "use strict";

  const PAGE_SIZE = 60;
  const VEH_PAGE_SIZE = 40;
  const ECS_PAGE_SIZE = 40;

  const FLAG_OFFICIAL_NAMED = 1 << 0;
  const FLAG_UNNAMED_HEX = 1 << 1;
  const FLAG_ABI_PATCH = 1 << 2;
  const FLAG_NOOP_STUB = 1 << 3;
  const FLAG_CRASH_HAZARD = 1 << 4;
  const FLAG_IMPL_ALIAS = 1 << 5;
  const FLAG_BASELINE_CONF = 1 << 6;
  const FLAG_NEWLY_DISCOVERED = 1 << 7;
  const FLAG_DEEP_RE_NOTE = 1 << 8;

  const SEVERITY_META = {
    critical_crash_hazard: { label: "CRASH HAZARD", chipClass: "chip-hazard", rank: 0 },
    high_abi_mismatch: { label: "HIGH ABI DIFF", chipClass: "chip-high", rank: 1 },
    medium_behavior_stub: { label: "BEHAVIOR / STUB", chipClass: "chip-medium", rank: 2 },
    info_any_upgrade: { label: "TYPE UPGRADE", chipClass: "chip-info", rank: 3 },
  };

  const REGION_COLORS = {
    vice_city: "#ff2e93",
    vice_keys: "#00e5ff",
    south_coast: "#34d399",
    north_nw: "#ff944d",
    offshore: "#60a5fa",
    sky: "#a78bfa",
  };

  const ECS_DOMAIN_CHIP = {
    CVehicleECS: "chip-veh",
    CPedECS: "chip-ped",
    CObjectECS: "chip-obj",
    GlobalECS: "chip-global",
  };

  const state = {
    data: null,
    natives: [],
    byHash: new Map(),
    byFullName: new Map(),
    namespaces: [],
    severities: [],
    categories: [],
    proofChannels: [],
    imageBase: 0x140000000n,

    selectedNs: "ALL",
    nsQuery: "",
    query: "",
    filter: "all",
    sort: "relevance",
    page: 1,
    expandedHash: null,
    filtered: [],
  };

  const assetState = {
    data: null,
    activeTab: "vehicles",

    vehQuery: "",
    vehCategory: "ALL",
    vehVerifiedOnly: false,
    vehPage: 1,
    vehFiltered: [],

    weapQuery: "",
    weapCategory: "ALL",
    weapFiltered: [],

    mapRegion: "ALL",
    mapSelectedIdx: 0,
    mapHoverIdx: -1,
    mapZoom: 1,
    mapPanX: 0,
    mapPanY: 0,
    mapDragging: false,
    mapDragStartX: 0,
    mapDragStartY: 0,
    mapPanStartX: 0,
    mapPanStartY: 0,
    mapMovedDuringDrag: false,
    mapScreenPins: [],
  };

  const ecsState = {
    data: null,
    domains: [],
    components: [],
    byTag: new Map(),
    domain: "ALL",
    namedOnly: false,
    withFieldsOnly: false,
    query: "",
    sort: "natives",
    page: 1,
    expandedTag: null,
    showAllNativesTag: new Set(),
    filtered: [],
  };

  const wsState = {
    data: null,
    activeTab: "explosions-audio",
    eaView: "explosions",
    eaQuery: "",
    eaVerifiedOnly: false,
    pmView: "mods",
    pmQuery: "",
    tpView: "timecycles",
    tpQuery: "",
    lsView: "wanted_natives",
    lsQuery: "",
    chsView: "camera",
    chsQuery: "",
    vpView: "natives",
    vpQuery: "",
    icView: "inventory",
    icQuery: "",
    wtwView: "weather",
    wtwQuery: "",
    pfView: "script_flags",
    pfQuery: "",
    pcView: "natives",
    pcQuery: "",
    psView: "spawn",
    psQuery: "",
  };

  const WS_TAB_LABELS = {
    "explosions-audio": "Explosions & Audio",
    "player-mods": "Player Swap & Mods",
    "timecycles-props": "Timecycles & Props",
    "law-sandbox": "Law & Sandbox",
    "cam-hud-streaming": "Camera, HUD & Streaming",
    "vehicles-powertrain": "Vehicles & Powertrain",
    "inventory-combat": "Inventory & Combat",
    "weather-time-water": "Weather, Clock & Water",
    "ped-flags-anims": "Ped Flags & Anims",
    "paints-cosmetics": "Paints, Plates & Lights",
    "ped-spawning": "Ped Spawning & Population",
  };

  const els = {
    themeToggle: document.getElementById("theme-toggle"),
    themeLabel: document.getElementById("theme-label"),
    statTotal: document.getElementById("stat-total"),
    statNamespaces: document.getElementById("stat-namespaces"),
    statDiscovered: document.getElementById("stat-discovered"),
    statPatches: document.getElementById("stat-patches"),
    statHazards: document.getElementById("stat-hazards"),
    statNoops: document.getElementById("stat-noops"),
    statVehicles: document.getElementById("stat-vehicles"),
    statWeapons: document.getElementById("stat-weapons"),
    statVehVerified: document.getElementById("stat-veh-verified"),
    statLandmarks: document.getElementById("stat-landmarks"),
    statEcsTotal: document.getElementById("stat-ecs-total"),
    statEcsFixed: document.getElementById("stat-ecs-fixed"),
    statEcsGlobal: document.getElementById("stat-ecs-global"),
    statWsDeep: document.getElementById("stat-ws-deep"),
    statWsDatasets: document.getElementById("stat-ws-datasets"),
    statWsStars: document.getElementById("stat-ws-stars"),
    statWsPedFlags: document.getElementById("stat-ws-ped-flags"),
    statWsEnums: document.getElementById("stat-ws-enums"),
    statWsMods: document.getElementById("stat-ws-mods"),
    statWsTcFx: document.getElementById("stat-ws-tc-fx"),

    nsSidebar: document.getElementById("ns-sidebar"),
    toggleNsDrawer: document.getElementById("toggle-ns-drawer"),
    mobileNsActive: document.getElementById("mobile-ns-active"),
    nsSearch: document.getElementById("ns-search"),
    nsList: document.getElementById("ns-list"),

    nativeSearch: document.getElementById("native-search"),
    clearSearch: document.getElementById("clear-search"),
    filterPills: document.getElementById("filter-pills"),
    sortSelect: document.getElementById("sort-select"),
    resetFilters: document.getElementById("reset-filters"),
    copyFilterLink: document.getElementById("copy-filter-link"),
    resultsSummary: document.getElementById("results-summary"),
    nativeList: document.getElementById("native-list"),
    paginationInfo: document.getElementById("pagination-info"),
    paginationControls: document.getElementById("pagination-controls"),

    // Assets & Map
    badgeVehCount: document.getElementById("badge-veh-count"),
    badgeWeapCount: document.getElementById("badge-weap-count"),
    badgeMapCount: document.getElementById("badge-map-count"),
    vehSearch: document.getElementById("veh-search"),
    vehCategory: document.getElementById("veh-category"),
    vehVerifiedToggle: document.getElementById("veh-verified-toggle"),
    vehVerifiedCount: document.getElementById("veh-verified-count"),
    vehSummary: document.getElementById("veh-summary"),
    vehList: document.getElementById("veh-list"),
    vehPaginationInfo: document.getElementById("veh-pagination-info"),
    vehPaginationControls: document.getElementById("veh-pagination-controls"),

    weapSearch: document.getElementById("weap-search"),
    weapCatPills: document.getElementById("weap-cat-pills"),
    weapSummary: document.getElementById("weap-summary"),
    weapList: document.getElementById("weap-list"),

    mapRegionPills: document.getElementById("map-region-pills"),
    mapStage: document.getElementById("map-stage"),
    mapCanvas: document.getElementById("leonida-map-canvas"),
    mapCursorCoords: document.getElementById("map-cursor-coords"),
    mapTooltip: document.getElementById("map-tooltip"),
    mapZoomIn: document.getElementById("map-zoom-in"),
    mapZoomOut: document.getElementById("map-zoom-out"),
    mapZoomReset: document.getElementById("map-zoom-reset"),
    mapInspector: document.getElementById("map-inspector"),
    mapVisibleCount: document.getElementById("map-visible-count"),
    mapLandmarkList: document.getElementById("map-landmark-list"),

    // ECS Explorer
    ecsSearch: document.getElementById("ecs-search"),
    ecsClearSearch: document.getElementById("ecs-clear-search"),
    ecsDomainPills: document.getElementById("ecs-domain-pills"),
    ecsNamedToggle: document.getElementById("ecs-named-toggle"),
    ecsNamedCount: document.getElementById("ecs-named-count"),
    ecsFieldsToggle: document.getElementById("ecs-fields-toggle"),
    ecsFieldsCount: document.getElementById("ecs-fields-count"),
    ecsSummary: document.getElementById("ecs-summary"),
    ecsSort: document.getElementById("ecs-sort"),
    ecsList: document.getElementById("ecs-list"),
    ecsPaginationInfo: document.getElementById("ecs-pagination-info"),
    ecsPaginationControls: document.getElementById("ecs-pagination-controls"),

    // World & Systems Explorer
    worldSection: document.getElementById("world-systems"),
    badgeWsEa: document.getElementById("badge-ws-ea"),
    badgeWsPm: document.getElementById("badge-ws-pm"),
    badgeWsTp: document.getElementById("badge-ws-tp"),
    badgeWsLs: document.getElementById("badge-ws-ls"),
    badgeWsChs: document.getElementById("badge-ws-chs"),
    badgeWsVp: document.getElementById("badge-ws-vp"),
    badgeWsIc: document.getElementById("badge-ws-ic"),
    badgeWsWtw: document.getElementById("badge-ws-wtw"),
    badgeWsPf: document.getElementById("badge-ws-pf"),
    badgeWsPc: document.getElementById("badge-ws-pc"),
    badgeWsPs: document.getElementById("badge-ws-ps"),

    wsEaCallouts: document.getElementById("ws-ea-callouts"),
    wsEaSearch: document.getElementById("ws-ea-search"),
    wsEaVerifiedToggle: document.getElementById("ws-ea-verified-toggle"),
    wsEaPills: document.getElementById("ws-ea-pills"),
    wsEaSummary: document.getElementById("ws-ea-summary"),
    wsEaHint: document.getElementById("ws-ea-hint"),
    wsEaHead: document.getElementById("ws-ea-head"),
    wsEaList: document.getElementById("ws-ea-list"),
    wsCntExp: document.getElementById("ws-cnt-exp"),
    wsCntRadio: document.getElementById("ws-cnt-radio"),
    wsCntAttach: document.getElementById("ws-cnt-attach"),
    wsCntDmg: document.getElementById("ws-cnt-dmg"),
    wsCntFire: document.getElementById("ws-cnt-fire"),
    wsCntEaNatives: document.getElementById("ws-cnt-ea-natives"),

    wsProtagGrid: document.getElementById("ws-protag-grid"),
    wsPmTraps: document.getElementById("ws-pm-traps"),
    wsPmSearch: document.getElementById("ws-pm-search"),
    wsPmPills: document.getElementById("ws-pm-pills"),
    wsPmSummary: document.getElementById("ws-pm-summary"),
    wsPmHint: document.getElementById("ws-pm-hint"),
    wsPmHead: document.getElementById("ws-pm-head"),
    wsPmList: document.getElementById("ws-pm-list"),
    wsCntMods: document.getElementById("ws-cnt-mods"),
    wsCntSwapNat: document.getElementById("ws-cnt-swap-nat"),
    wsCntModNat: document.getElementById("ws-cnt-mod-nat"),
    wsCntPeds: document.getElementById("ws-cnt-peds"),

    wsHashRules: document.getElementById("ws-hash-rules"),
    wsTpTraps: document.getElementById("ws-tp-traps"),
    wsTpSearch: document.getElementById("ws-tp-search"),
    wsTpPills: document.getElementById("ws-tp-pills"),
    wsTpSummary: document.getElementById("ws-tp-summary"),
    wsTpHint: document.getElementById("ws-tp-hint"),
    wsTpHead: document.getElementById("ws-tp-head"),
    wsTpList: document.getElementById("ws-tp-list"),
    wsCntTc: document.getElementById("ws-cnt-tc"),
    wsCntFx: document.getElementById("ws-cnt-fx"),
    wsCntTcFxNat: document.getElementById("ws-cnt-tcfx-nat"),
    wsCntIntNat: document.getElementById("ws-cnt-int-nat"),
    wsCntPropNat: document.getElementById("ws-cnt-prop-nat"),

    wsLsCallouts: document.getElementById("ws-ls-callouts"),
    wsLsTraps: document.getElementById("ws-ls-traps"),
    wsLsSearch: document.getElementById("ws-ls-search"),
    wsLsPills: document.getElementById("ws-ls-pills"),
    wsLsSummary: document.getElementById("ws-ls-summary"),
    wsLsHint: document.getElementById("ws-ls-hint"),
    wsLsHead: document.getElementById("ws-ls-head"),
    wsLsList: document.getElementById("ws-ls-list"),
    wsCntLsWanted: document.getElementById("ws-cnt-ls-wanted"),
    wsCntLsSandbox: document.getElementById("ws-cnt-ls-sandbox"),
    wsCntLsStructs: document.getElementById("ws-cnt-ls-structs"),
    wsCntLsEnums: document.getElementById("ws-cnt-ls-enums"),
    wsCntLsRemoved: document.getElementById("ws-cnt-ls-removed"),

    wsChsCallouts: document.getElementById("ws-chs-callouts"),
    wsChsTraps: document.getElementById("ws-chs-traps"),
    wsChsRecipe: document.getElementById("ws-chs-recipe"),
    wsChsSearch: document.getElementById("ws-chs-search"),
    wsChsPills: document.getElementById("ws-chs-pills"),
    wsChsSummary: document.getElementById("ws-chs-summary"),
    wsChsHint: document.getElementById("ws-chs-hint"),
    wsChsHead: document.getElementById("ws-chs-head"),
    wsChsList: document.getElementById("ws-chs-list"),
    wsCntChsCam: document.getElementById("ws-cnt-chs-cam"),
    wsCntChsHud: document.getElementById("ws-cnt-chs-hud"),
    wsCntChsStr: document.getElementById("ws-cnt-chs-str"),
    wsCntChsHashes: document.getElementById("ws-cnt-chs-hashes"),
    wsCntChsRemoved: document.getElementById("ws-cnt-chs-removed"),

    wsVpCallouts: document.getElementById("ws-vp-callouts"),
    wsVpTraps: document.getElementById("ws-vp-traps"),
    wsVpSearch: document.getElementById("ws-vp-search"),
    wsVpPills: document.getElementById("ws-vp-pills"),
    wsVpSummary: document.getElementById("ws-vp-summary"),
    wsVpHint: document.getElementById("ws-vp-hint"),
    wsVpHead: document.getElementById("ws-vp-head"),
    wsVpList: document.getElementById("ws-vp-list"),
    wsCntVpNat: document.getElementById("ws-cnt-vp-nat"),
    wsCntVpEnums: document.getElementById("ws-cnt-vp-enums"),
    wsCntVpLayouts: document.getElementById("ws-cnt-vp-layouts"),
    wsCntVpLookups: document.getElementById("ws-cnt-vp-lookups"),
    wsCntVpRem: document.getElementById("ws-cnt-vp-rem"),

    wsIcCallouts: document.getElementById("ws-ic-callouts"),
    wsIcTraps: document.getElementById("ws-ic-traps"),
    wsIcSearch: document.getElementById("ws-ic-search"),
    wsIcPills: document.getElementById("ws-ic-pills"),
    wsIcSummary: document.getElementById("ws-ic-summary"),
    wsIcHint: document.getElementById("ws-ic-hint"),
    wsIcHead: document.getElementById("ws-ic-head"),
    wsIcList: document.getElementById("ws-ic-list"),
    wsCntIcInv: document.getElementById("ws-cnt-ic-inv"),
    wsCntIcWeap: document.getElementById("ws-cnt-ic-weap"),
    wsCntIcCombat: document.getElementById("ws-cnt-ic-combat"),
    wsCntIcArch: document.getElementById("ws-cnt-ic-arch"),
    wsCntIcRem: document.getElementById("ws-cnt-ic-rem"),

    wsWtwCallouts: document.getElementById("ws-wtw-callouts"),
    wsWtwTraps: document.getElementById("ws-wtw-traps"),
    wsWtwSearch: document.getElementById("ws-wtw-search"),
    wsWtwPills: document.getElementById("ws-wtw-pills"),
    wsWtwSummary: document.getElementById("ws-wtw-summary"),
    wsWtwHint: document.getElementById("ws-wtw-hint"),
    wsWtwHead: document.getElementById("ws-wtw-head"),
    wsWtwList: document.getElementById("ws-wtw-list"),
    wsCntWtwWeather: document.getElementById("ws-cnt-wtw-weather"),
    wsCntWtwClock: document.getElementById("ws-cnt-wtw-clock"),
    wsCntWtwWater: document.getElementById("ws-cnt-wtw-water"),
    wsCntWtwHashes: document.getElementById("ws-cnt-wtw-hashes"),
    wsCntWtwRem: document.getElementById("ws-cnt-wtw-rem"),

    wsPfCallouts: document.getElementById("ws-pf-callouts"),
    wsPfTraps: document.getElementById("ws-pf-traps"),
    wsPfSearch: document.getElementById("ws-pf-search"),
    wsPfPills: document.getElementById("ws-pf-pills"),
    wsPfSummary: document.getElementById("ws-pf-summary"),
    wsPfHint: document.getElementById("ws-pf-hint"),
    wsPfHead: document.getElementById("ws-pf-head"),
    wsPfList: document.getElementById("ws-pf-list"),
    wsCntPfFlags: document.getElementById("ws-cnt-pf-flags"),
    wsCntPfEnums: document.getElementById("ws-cnt-pf-enums"),
    wsCntPfPnat: document.getElementById("ws-cnt-pf-pnat"),
    wsCntPfAnat: document.getElementById("ws-cnt-pf-anat"),
    wsCntPfEcs: document.getElementById("ws-cnt-pf-ecs"),

    wsPcCallouts: document.getElementById("ws-pc-callouts"),
    wsPcTraps: document.getElementById("ws-pc-traps"),
    wsPcSearch: document.getElementById("ws-pc-search"),
    wsPcPills: document.getElementById("ws-pc-pills"),
    wsPcSummary: document.getElementById("ws-pc-summary"),
    wsPcHint: document.getElementById("ws-pc-hint"),
    wsPcHead: document.getElementById("ws-pc-head"),
    wsPcList: document.getElementById("ws-pc-list"),
    wsCntPcNat: document.getElementById("ws-cnt-pc-nat"),
    wsCntPcLights: document.getElementById("ws-cnt-pc-lights"),
    wsCntPcCat: document.getElementById("ws-cnt-pc-cat"),
    wsCntPcEnums: document.getElementById("ws-cnt-pc-enums"),
    wsCntPcRem: document.getElementById("ws-cnt-pc-rem"),

    wsPsCallouts: document.getElementById("ws-ps-callouts"),
    wsPsTraps: document.getElementById("ws-ps-traps"),
    wsPsSearch: document.getElementById("ws-ps-search"),
    wsPsPills: document.getElementById("ws-ps-pills"),
    wsPsSummary: document.getElementById("ws-ps-summary"),
    wsPsHint: document.getElementById("ws-ps-hint"),
    wsPsHead: document.getElementById("ws-ps-head"),
    wsPsList: document.getElementById("ws-ps-list"),
    wsCntPsSpawn: document.getElementById("ws-cnt-ps-spawn"),
    wsCntPsGrp: document.getElementById("ws-cnt-ps-grp"),
    wsCntPsPop: document.getElementById("ws-cnt-ps-pop"),
    wsCntPsMeta: document.getElementById("ws-cnt-ps-meta"),
    wsCntPsRem: document.getElementById("ws-cnt-ps-rem"),

    lightbox: document.getElementById("lightbox"),
    lightboxImg: document.getElementById("lightbox-img"),
    lightboxCaption: document.getElementById("lightbox-caption"),
    lightboxClose: document.getElementById("lightbox-close"),
    toast: document.getElementById("toast"),
  };

  let toastTimer = null;

  function showToast(message) {
    if (!els.toast) return;
    els.toast.textContent = message;
    els.toast.classList.add("show");
    clearTimeout(toastTimer);
    toastTimer = setTimeout(function () {
      els.toast.classList.remove("show");
    }, 2000);
  }

  function escapeHtml(str) {
    return String(str)
      .replace(/&/g, "&amp;")
      .replace(/</g, "&lt;")
      .replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;")
      .replace(/'/g, "&#39;");
  }

  function formatNumber(n) {
    return Number(n).toLocaleString("en-US");
  }

  async function copyText(text, label) {
    try {
      if (navigator.clipboard && navigator.clipboard.writeText) {
        await navigator.clipboard.writeText(text);
      } else {
        const ta = document.createElement("textarea");
        ta.value = text;
        ta.style.position = "fixed";
        ta.style.opacity = "0";
        document.body.appendChild(ta);
        ta.select();
        document.execCommand("copy");
        document.body.removeChild(ta);
      }
      showToast(label ? "Copied " + label : "Copied to clipboard");
    } catch (_err) {
      showToast("Clipboard copy failed");
    }
  }

  /* ---------- Theme Toggle ---------- */

  function initTheme() {
    let saved = "vice-dusk";
    try {
      const stored = localStorage.getItem("vise-portal-theme");
      if (stored === "midnight" || stored === "vice-dusk") saved = stored;
    } catch (_e) {
      // Ignore storage access errors
    }
    applyTheme(saved);

    if (els.themeToggle) {
      els.themeToggle.addEventListener("click", function () {
        const current = document.documentElement.getAttribute("data-theme");
        const next = current === "midnight" ? "vice-dusk" : "midnight";
        applyTheme(next);
        try {
          localStorage.setItem("vise-portal-theme", next);
        } catch (_e) {
          // Ignore storage access errors
        }
        if (assetState.data && assetState.activeTab === "map") {
          drawLeonidaMap();
        }
      });
    }
  }

  function applyTheme(theme) {
    document.documentElement.setAttribute("data-theme", theme);
    if (els.themeLabel) {
      els.themeLabel.textContent = theme === "midnight" ? "Midnight" : "Vice Dusk";
    }
  }

  /* ---------- Quick Start & Asset Sub-Tabs ---------- */

  function initTabs() {
    const qsBtns = document.querySelectorAll(".tab-btn[data-tab]");
    qsBtns.forEach(function (btn) {
      btn.addEventListener("click", function () {
        const target = btn.getAttribute("data-tab");
        qsBtns.forEach(function (b) {
          const active = b === btn;
          b.classList.toggle("active", active);
          b.setAttribute("aria-selected", active ? "true" : "false");
        });
        document.querySelectorAll("#quickstart .tab-panel").forEach(function (panel) {
          panel.classList.toggle("active", panel.id === "panel-" + target);
        });
      });
    });

    const assetBtns = document.querySelectorAll(".tab-btn[data-asset-tab]");
    assetBtns.forEach(function (btn) {
      btn.addEventListener("click", function () {
        const target = btn.getAttribute("data-asset-tab");
        if (!target) return;
        assetState.activeTab = target;
        assetBtns.forEach(function (b) {
          const active = b === btn;
          b.classList.toggle("active", active);
          b.setAttribute("aria-selected", active ? "true" : "false");
        });
        document.querySelectorAll("#assets .tab-panel").forEach(function (panel) {
          panel.classList.toggle("active", panel.id === "asset-panel-" + target);
        });
        if (target === "map" && assetState.data) {
          requestAnimationFrame(function () {
            resizeLeonidaCanvas();
            drawLeonidaMap();
          });
        }
      });
    });

    const wsBtns = document.querySelectorAll(".tab-btn[data-ws-tab]");
    wsBtns.forEach(function (btn) {
      btn.addEventListener("click", function () {
        const target = btn.getAttribute("data-ws-tab");
        if (!target) return;
        wsState.activeTab = target;
        wsBtns.forEach(function (b) {
          const active = b === btn;
          b.classList.toggle("active", active);
          b.setAttribute("aria-selected", active ? "true" : "false");
        });
        document.querySelectorAll("#world-systems .tab-panel").forEach(function (panel) {
          panel.classList.toggle("active", panel.id === "ws-panel-" + target);
        });
      });
    });

    document.querySelectorAll(".copy-code-btn[data-copy-target]").forEach(function (btn) {
      btn.addEventListener("click", function () {
        const targetId = btn.getAttribute("data-copy-target");
        const codeEl = document.getElementById(targetId);
        if (codeEl) {
          copyText(codeEl.textContent || "", "snippet");
        }
      });
    });
  }

  /* ---------- Lightbox ---------- */

  function initLightbox() {
    document.querySelectorAll("[data-lightbox]").forEach(function (el) {
      el.addEventListener("click", function () {
        const src = el.getAttribute("data-lightbox");
        const caption = el.getAttribute("data-caption") || "";
        if (!src || !els.lightbox) return;
        els.lightboxImg.src = src;
        els.lightboxImg.alt = caption;
        els.lightboxCaption.textContent = caption;
        els.lightbox.classList.remove("hidden");
      });
    });

    function closeLightbox() {
      if (!els.lightbox) return;
      els.lightbox.classList.add("hidden");
      els.lightboxImg.src = "";
    }

    if (els.lightboxClose) {
      els.lightboxClose.addEventListener("click", closeLightbox);
    }
    if (els.lightbox) {
      els.lightbox.addEventListener("click", function (ev) {
        if (ev.target === els.lightbox) closeLightbox();
      });
    }

    document.addEventListener("keydown", function (ev) {
      if (ev.key === "Escape" && els.lightbox && !els.lightbox.classList.contains("hidden")) {
        closeLightbox();
      }
    });
  }

  /* ---------- Shared Pagination Renderer ---------- */

  function renderPager(infoEl, controlsEl, total, page, pageSize) {
    if (!infoEl || !controlsEl) return;
    if (total === 0) {
      infoEl.textContent = "Showing 0 of 0";
      controlsEl.innerHTML = "";
      return;
    }

    const totalPages = Math.max(1, Math.ceil(total / pageSize));
    const start = (page - 1) * pageSize + 1;
    const end = Math.min(total, page * pageSize);
    infoEl.textContent =
      "Showing " + formatNumber(start) + "\u2013" + formatNumber(end) + " of " + formatNumber(total) +
      " (Page " + page + " / " + totalPages + ")";

    if (totalPages <= 1) {
      controlsEl.innerHTML = "";
      return;
    }

    const buttons = [];
    buttons.push('<button class="page-btn" type="button" data-page="' + (page - 1) + '"' + (page <= 1 ? " disabled" : "") + ">&larr; Prev</button>");

    const pages = new Set([1, totalPages, page, page - 1, page + 1]);
    if (page <= 3) {
      pages.add(2);
      pages.add(3);
      pages.add(4);
    }
    if (page >= totalPages - 2) {
      pages.add(totalPages - 1);
      pages.add(totalPages - 2);
      pages.add(totalPages - 3);
    }

    const sortedPages = Array.from(pages)
      .filter(function (p) { return p >= 1 && p <= totalPages; })
      .sort(function (a, b) { return a - b; });

    let prev = 0;
    sortedPages.forEach(function (p) {
      if (prev && p - prev > 1) {
        buttons.push('<span class="page-ellipsis">&hellip;</span>');
      }
      buttons.push(
        '<button class="page-btn' + (p === page ? " active" : "") + '" type="button" data-page="' + p + '">' + p + "</button>"
      );
      prev = p;
    });

    buttons.push('<button class="page-btn" type="button" data-page="' + (page + 1) + '"' + (page >= totalPages ? " disabled" : "") + ">Next &rarr;</button>");
    controlsEl.innerHTML = buttons.join("");
  }

  /* ---------- Fuzzy Scoring & Highlighting ---------- */

  function fuzzySubsequenceScore(needle, haystack) {
    let ni = 0;
    let score = 0;
    let consecutive = 0;
    const nLen = needle.length;
    const hLen = haystack.length;
    if (nLen === 0 || nLen > hLen) return -1;

    for (let hi = 0; hi < hLen && ni < nLen; hi++) {
      if (haystack.charCodeAt(hi) === needle.charCodeAt(ni)) {
        consecutive++;
        const atBoundary = hi === 0 || haystack[hi - 1] === "_" || haystack[hi - 1] === ":";
        score += 10 + consecutive * 6 + (atBoundary ? 14 : 0);
        ni++;
      } else {
        consecutive = 0;
      }
    }
    if (ni !== nLen) return -1;
    return score - Math.min(30, hLen - nLen);
  }

  function normalizeHashKey(rawHash) {
    if (!rawHash) return "";
    const trimmed = String(rawHash).trim().toLowerCase();
    if (!trimmed) return "";
    return trimmed.startsWith("0x") ? trimmed : "0x" + trimmed;
  }

  function scoreNative(item, qLower, qCompactHex, hasHexPrefix) {
    if (!qLower) return 1;

    if (qCompactHex) {
      if (item.hashLower === qLower || item.hashBare === qCompactHex) return 10000;
      if (item.rvaLower === qLower || item.rvaBare === qCompactHex) return 9500;
      if (hasHexPrefix) {
        if (item.hashBare.includes(qCompactHex)) return 7500;
        if (item.rvaBare.includes(qCompactHex)) return 7000;
      }
    }

    if (item.symLower === qLower || item.fullLower === qLower) return 9000;

    if (item.symLower.startsWith(qLower)) return 6500 - item.symLower.length;
    if (item.fullLower.startsWith(qLower)) return 6000 - item.fullLower.length;

    if (qLower.includes(" ")) {
      const tokens = qLower.split(/\s+/).filter(Boolean);
      let total = 0;
      for (let i = 0; i < tokens.length; i++) {
        const tok = tokens[i];
        if (item.searchBlob.includes(tok)) {
          total += item.fullLower.includes(tok) ? 1200 : 400;
        } else {
          return -1;
        }
      }
      return 3000 + total;
    }

    const symIdx = item.symLower.indexOf(qLower);
    if (symIdx !== -1) return 5200 - symIdx * 8 - item.symLower.length;

    const fullIdx = item.fullLower.indexOf(qLower);
    if (fullIdx !== -1) return 4500 - fullIdx * 6;

    if (qCompactHex && !hasHexPrefix) {
      if (item.hashBare.includes(qCompactHex)) return 4000;
      if (item.rvaBare.includes(qCompactHex)) return 3800;
    }

    if (item.discBlob && item.discBlob.includes(qLower)) return 3100;
    if (item.deepBlob && item.deepBlob.includes(qLower)) return 2900;
    if (item.patchBlob && item.patchBlob.includes(qLower)) return 2600;

    if (qLower.length >= 3) {
      const fz = fuzzySubsequenceScore(qLower, item.symLower);
      if (fz > 0) return 1000 + fz;
      const fzFull = fuzzySubsequenceScore(qLower, item.fullLower);
      if (fzFull > 0) return 600 + fzFull;
    }

    return -1;
  }

  function highlightMatch(text, rawQuery) {
    const safe = escapeHtml(text);
    const q = rawQuery.trim();
    if (!q || q.includes(" ") || q.length < 2) return safe;

    const lower = text.toLowerCase();
    const qLower = q.toLowerCase();
    const idx = lower.indexOf(qLower);
    if (idx !== -1) {
      return (
        escapeHtml(text.slice(0, idx)) +
        '<mark class="hl">' +
        escapeHtml(text.slice(idx, idx + q.length)) +
        "</mark>" +
        escapeHtml(text.slice(idx + q.length))
      );
    }
    return safe;
  }

  /* ---------- C++20 & Luau Snippet Generators ---------- */

  function parseVerifiedSig(sig) {
    if (!sig || !sig.includes("->")) return null;
    const parts = sig.split("->");
    const rawArgs = parts[0].trim();
    const rawRet = (parts[1] || "").trim();
    const args = rawArgs ? rawArgs.split(",").map(function (s) { return s.trim(); }).filter(Boolean) : [];
    return { args: args, ret: rawRet };
  }

  function buildCppSnippet(item) {
    const constExpr = "vise::natives::" + item.ns + "::" + item.sym;
    const sigSource = (item.p && item.p.xs) || (item.d && item.d.as) || null;
    const parsed = sigSource ? parseVerifiedSig(sigSource) : null;

    const lines = [
      "// " + item.fullName + " (" + item.h + " @ RVA " + item.r + ")",
      "vise::NativeCall call{};",
    ];

    if (item.f & FLAG_NOOP_STUB) {
      lines.push("// Note: 1.0.2.1 handler is a NOOP / constant stub.");
    }
    if (item.f & FLAG_CRASH_HAZARD) {
      lines.push("// WARNING: Binary-audited crash/overflow hazard — check ABI notes!");
    }

    if (parsed) {
      parsed.args.forEach(function (tok, idx) {
        const lower = tok.toLowerCase();
        const pName = "p" + idx;
        if (lower === "h" || lower === "handle") {
          lines.push("call.push_handle(" + pName + "); // 16-byte entity handle");
        } else if (lower === "v3" || lower === "vec3") {
          lines.push("call.push_vec3(vise::Vec3{0.0f, 0.0f, 0.0f}); // 16-byte Vec3");
        } else if (lower === "b" || lower === "bool") {
          lines.push("call.push_bool(false); // " + pName);
        } else if (lower === "f32" || lower === "float") {
          lines.push("call.push_f32(0.0f); // " + pName);
        } else if (lower === "i32" || lower === "int") {
          lines.push("call.push_i32(0); // " + pName);
        } else if (lower === "u32") {
          lines.push("call.push_u32(0u); // " + pName);
        } else if (lower === "u64" || lower === "i64" || lower.includes("ptr") || lower.includes("*")) {
          lines.push("call.push_u64(0ULL); // " + pName + " (" + tok + ")");
        } else {
          lines.push("// " + pName + ": raw ABI token '" + tok + "' — push matching slots");
          lines.push("call.push_u64(0ULL);");
        }
      });

      lines.push("if (g_host.invoke_native(" + constExpr + ", call) == VISE_OK) {");
      const ret = parsed.ret.toLowerCase();
      if (!ret || ret === "void") {
        lines.push("    // void return");
      } else if (ret === "h" || ret === "handle") {
        lines.push("    const vise::NativeHandle res = call.return_handle();");
      } else if (ret === "v3" || ret === "vec3") {
        lines.push("    const vise::Vec3 res = call.return_vec3();");
      } else if (ret === "b" || ret === "bool") {
        lines.push("    const bool res = call.return_bool();");
      } else if (ret === "f32" || ret === "float") {
        lines.push("    const float res = call.return_f32();");
      } else if (ret === "i32") {
        lines.push("    const std::int32_t res = call.return_i32();");
      } else if (ret === "u32") {
        lines.push("    const std::uint32_t res = call.return_u32();");
      } else if (ret === "u64" || ret === "i64") {
        lines.push("    const std::uint64_t res = call.return_u64();");
      } else {
        lines.push("    // Return layout: " + parsed.ret + " (128B AVX2 return buffer)");
        lines.push("    const std::uint64_t raw0 = call.return_u64(0u);");
      }
      lines.push("}");
    } else {
      lines.push("// Push arguments via call.push_i32 / push_f32 / push_bool / push_handle / push_vec3");
      lines.push("if (g_host.invoke_native(" + constExpr + ", call) == VISE_OK) {");
      lines.push("    // Read return value via call.return_i32() / return_handle() / return_vec3()");
      lines.push("}");
    }

    return lines.join("\n");
  }

  function mapToLuauToken(tok) {
    const lower = tok.toLowerCase();
    if (lower === "i32" || lower === "u32" || lower === "f32" || lower === "i64" || lower === "u64") {
      return lower;
    }
    if (lower === "b" || lower === "bool") return "b";
    if (lower === "h" || lower === "handle") return "h";
    if (lower === "v3" || lower === "vec3") return "v3";
    return null;
  }

  function sampleLuauArg(tok) {
    if (tok === "b") return "false";
    if (tok === "f32") return "0.0";
    if (tok === "h") return "ped";
    if (tok === "v3") return "0.0, 0.0, 0.0";
    return "0";
  }

  function buildLuauSnippet(item) {
    const sigSource = (item.p && item.p.xs) || (item.d && item.d.as) || null;
    const parsed = sigSource ? parseVerifiedSig(sigSource) : null;
    const lines = [
      "-- " + item.fullName + " (" + item.h + " @ RVA " + item.r + ")",
    ];

    if (item.f & FLAG_NOOP_STUB) {
      lines.push("-- Note: 1.0.2.1 handler is a NOOP / constant stub.");
    }
    if (item.f & FLAG_CRASH_HAZARD) {
      lines.push("-- WARNING: Binary-audited crash/overflow hazard — check ABI notes!");
    }

    if (parsed) {
      const luauArgs = [];
      let unsupported = false;
      for (let i = 0; i < parsed.args.length; i++) {
        const mapped = mapToLuauToken(parsed.args[i]);
        if (!mapped) {
          unsupported = true;
          break;
        }
        luauArgs.push(mapped);
      }

      const retMapped = parsed.ret && parsed.ret.toLowerCase() !== "void"
        ? mapToLuauToken(parsed.ret)
        : "";
      if (parsed.ret && parsed.ret.toLowerCase() !== "void" && !retMapped) {
        unsupported = true;
      }

      if (!unsupported) {
        const sigStr = luauArgs.join(",") + "->" + (retMapped || "");
        const argValues = luauArgs.map(sampleLuauArg);
        const callArgs = argValues.length ? ", " + argValues.join(", ") : "";
        const lhs = retMapped === "v3"
          ? "local ok, x, y, z"
          : (retMapped ? "local ok, res" : "local ok");
        lines.push(lhs + ' = pcall(vise.native.call, "' + item.fullName + '", "' + sigStr + '"' + callArgs + ")");
        return lines.join("\n");
      }

      lines.push("-- Complex native ABI (" + sigSource + "): prefer C++20 plugin for raw pointers / AVX2 structs.");
    }

    lines.push('-- Replace "<args>-><ret>" with slot tokens: i32, u32, b, f32, i64, u64, h, v3');
    lines.push('local ok, res = pcall(vise.native.call, "' + item.fullName + '", "->")');
    return lines.join("\n");
  }

  /* ---------- Native Browser Filtering, Sorting & Rendering ---------- */

  function matchesFilter(item, filter) {
    switch (filter) {
      case "discovered":
        return (item.f & FLAG_NEWLY_DISCOVERED) !== 0;
      case "named":
        return (item.f & FLAG_OFFICIAL_NAMED) !== 0;
      case "community":
        return (item.f & FLAG_OFFICIAL_NAMED) === 0 && (item.f & FLAG_UNNAMED_HEX) === 0;
      case "unnamed":
        return (item.f & FLAG_UNNAMED_HEX) !== 0;
      case "abi":
        return (item.f & FLAG_ABI_PATCH) !== 0;
      case "noop":
        return (item.f & FLAG_NOOP_STUB) !== 0;
      case "hazard":
        return (item.f & FLAG_CRASH_HAZARD) !== 0;
      case "deep_re":
        return (item.f & FLAG_DEEP_RE_NOTE) !== 0;
      case "alias":
        return (item.f & FLAG_IMPL_ALIAS) !== 0;
      default:
        return true;
    }
  }

  function updatePillCounts() {
    const counts = {
      all: 0,
      discovered: 0,
      named: 0,
      community: 0,
      unnamed: 0,
      abi: 0,
      noop: 0,
      hazard: 0,
      deep_re: 0,
      alias: 0,
    };

    const nsFilter = state.selectedNs;
    for (let i = 0; i < state.natives.length; i++) {
      const it = state.natives[i];
      if (nsFilter !== "ALL" && it.ns !== nsFilter) continue;
      counts.all++;
      const f = it.f;
      if (f & FLAG_NEWLY_DISCOVERED) counts.discovered++;
      if (f & FLAG_OFFICIAL_NAMED) counts.named++;
      else if (f & FLAG_UNNAMED_HEX) counts.unnamed++;
      else counts.community++;

      if (f & FLAG_ABI_PATCH) counts.abi++;
      if (f & FLAG_NOOP_STUB) counts.noop++;
      if (f & FLAG_CRASH_HAZARD) counts.hazard++;
      if (f & FLAG_DEEP_RE_NOTE) counts.deep_re++;
      if (f & FLAG_IMPL_ALIAS) counts.alias++;
    }

    document.querySelectorAll(".pill-count[data-count]").forEach(function (el) {
      const key = el.getAttribute("data-count");
      if (key in counts) {
        el.textContent = formatNumber(counts[key]);
      }
    });
  }

  function applyFiltersAndRender(resetPage) {
    if (resetPage) state.page = 1;

    const rawQ = state.query.trim();
    const qLower = rawQ.toLowerCase();
    const hasHexPrefix = /^0x[0-9a-f]{2,16}$/i.test(rawQ);
    const isBareHex = !hasHexPrefix && /^[0-9a-f]{3,16}$/i.test(rawQ) && (/[0-9]/.test(rawQ) || rawQ.length >= 8);
    const qCompactHex = (hasHexPrefix || isBareHex) ? qLower.replace(/^0x/, "") : "";

    const matched = [];
    for (let i = 0; i < state.natives.length; i++) {
      const it = state.natives[i];
      if (state.selectedNs !== "ALL" && it.ns !== state.selectedNs) continue;
      if (!matchesFilter(it, state.filter)) continue;

      const score = scoreNative(it, qLower, qCompactHex, hasHexPrefix);
      if (score < 0) continue;
      matched.push({ item: it, score: score });
    }

    const sortMode = state.sort;
    matched.sort(function (a, b) {
      if (sortMode === "discovered") {
        if (a.item.discRank !== b.item.discRank) return a.item.discRank - b.item.discRank;
        return a.item.fullName.localeCompare(b.item.fullName);
      }
      if (sortMode === "rva") {
        return a.item.rvaNum - b.item.rvaNum || a.item.fullName.localeCompare(b.item.fullName);
      }
      if (sortMode === "hash") {
        return a.item.h.localeCompare(b.item.h);
      }
      if (sortMode === "severity") {
        const sa = a.item.severityRank;
        const sb = b.item.severityRank;
        if (sa !== sb) return sa - sb;
        return a.item.fullName.localeCompare(b.item.fullName);
      }
      if (qLower && b.score !== a.score) return b.score - a.score;
      return a.item.idx - b.item.idx;
    });

    state.filtered = matched;

    const hasActiveControls = state.selectedNs !== "ALL" || state.filter !== "all" || rawQ.length > 0 || state.sort !== "relevance";
    if (els.resetFilters) els.resetFilters.classList.toggle("hidden", !hasActiveControls);
    if (els.clearSearch) els.clearSearch.classList.toggle("hidden", rawQ.length === 0);
    if (els.mobileNsActive) els.mobileNsActive.textContent = state.selectedNs;

    renderSummary();
    renderNativeList();
    renderPager(els.paginationInfo, els.paginationControls, state.filtered.length, state.page, PAGE_SIZE);
  }

  function renderSummary() {
    if (!els.resultsSummary) return;
    const total = state.filtered.length;
    const nsText = state.selectedNs === "ALL" ? "all 58 namespaces" : "<code>" + escapeHtml(state.selectedNs) + "</code>";
    let extra = "";
    if (state.filter !== "all") {
      const labelMap = {
        discovered: "Newly Discovered (Binary-Proven)",
        abi: "ABI Discrepancies",
        hazard: "Crash Hazards",
        deep_re: "Wave-3..6 Deep-RE Audited",
        noop: "NOOPs",
        alias: "Impl Aliases",
      };
      extra += " &middot; filter: <strong>" + escapeHtml(labelMap[state.filter] || state.filter) + "</strong>";
    }
    if (state.query.trim()) {
      extra += " &middot; query: <code>" + escapeHtml(state.query.trim()) + "</code>";
    }
    els.resultsSummary.innerHTML =
      "<strong>" + formatNumber(total) + "</strong> matching natives in " + nsText + extra;
  }

  function renderStatusChips(item) {
    const chips = [];
    if (item.d) {
      const isHigh = item.d.c === "HIGH";
      chips.push(
        '<span class="status-chip ' + (isHigh ? "chip-disc-high" : "chip-disc-med") + '">' +
        (isHigh ? "DISCOVERED \u00b7 HIGH" : "DISCOVERED \u00b7 MED") +
        "</span>"
      );
      if (item.d.v === "contradicts") {
        chips.push('<span class="status-chip chip-contradict">CONTRADICTS</span>');
      }
    }

    if (item.f & FLAG_CRASH_HAZARD) {
      chips.push('<span class="status-chip chip-hazard">CRASH HAZARD</span>');
    } else if (item.f & FLAG_NOOP_STUB) {
      chips.push('<span class="status-chip chip-noop">NOOP / STUB</span>');
    } else if (item.p && item.p.sv >= 0) {
      const sevName = state.severities[item.p.sv];
      const meta = SEVERITY_META[sevName];
      if (meta) {
        chips.push('<span class="status-chip ' + meta.chipClass + '">' + meta.label + "</span>");
      }
    } else if (!item.d) {
      if (item.f & FLAG_BASELINE_CONF) {
        chips.push('<span class="status-chip chip-info">SIG CONFIRMED</span>');
      } else {
        chips.push('<span class="status-chip chip-ok">VERIFIED</span>');
      }
    }

    if ((item.f & FLAG_CRASH_HAZARD) && (item.f & FLAG_NOOP_STUB)) {
      chips.push('<span class="status-chip chip-noop">NOOP</span>');
    }
    if (item.f & FLAG_IMPL_ALIAS) {
      chips.push('<span class="status-chip chip-alias">ALIAS</span>');
    }
    if (item.w && item.w.l) {
      let wCls = "chip-ped";
      if (item.w.k === "hazard") wCls = "chip-hazard";
      else if (item.w.k === "misnamed") wCls = "chip-contradict";
      else if (item.w.k === "noop") wCls = "chip-noop";
      else if (item.w.k === "radians") wCls = "chip-veh";
      else if (item.w.k === "abi_change") wCls = "chip-high";
      else if (item.w.k === "alias") wCls = "chip-alias";
      else if (item.w.k === "live") wCls = "chip-disc-med";
      chips.push('<span class="status-chip ' + wCls + '">' + escapeHtml(item.w.l) + "</span>");
    }
    return chips.join("");
  }

  function computeVaHex(rvaNum) {
    const va = state.imageBase + BigInt(rvaNum);
    return "0x" + va.toString(16).toUpperCase();
  }

  function renderDiscoveryPanel(item) {
    const d = item.d;
    if (!d) return "";
    const isHigh = d.c === "HIGH";
    const isContradict = d.v === "contradicts";
    const chChips = (d.ch || []).map(function (idx) {
      return '<span class="status-chip chip-channel">' + escapeHtml(state.proofChannels[idx] || ("CH_" + idx)) + "</span>";
    }).join("");

    const evHtml = (d.ev && d.ev.length > 0)
      ? '<div class="discovery-meta-row"><strong>Evidence Strings:</strong><div class="discovery-evidence-list">' +
        d.ev.map(function (s) { return '<span class="evidence-pill">' + escapeHtml(s) + "</span>"; }).join("") +
        "</div></div>"
      : "";

    const ecsHtml = (d.ec && d.ec.length > 0)
      ? '<div class="discovery-meta-row"><strong>ECS Components:</strong><div class="discovery-evidence-list">' +
        d.ec.map(function (tag) {
          return '<button class="ecs-jump-pill" type="button" data-jump-ecs="' + escapeHtml(tag) + '">' + escapeHtml(tag) + " &rarr;</button>";
        }).join("") +
        "</div></div>"
      : "";

    const priorHtml = d.pn
      ? '<div class="discovery-meta-row"><strong>Prior Low Guess Replaced:</strong> <code>' + escapeHtml(d.pn) + "</code></div>"
      : "";

    const metaParts = [];
    if (d.on) metaParts.push("Original Handler: <code>" + escapeHtml(d.on) + "</code>");
    if (d.as) metaParts.push("Binary ABI: <code>" + escapeHtml(d.as) + "</code>");
    if (d.ir) metaParts.push("Impl RVA: <code>" + escapeHtml(d.ir) + "</code>");

    return (
      '<div class="discovery-panel' + (isContradict ? " is-contradict" : "") + '">' +
        '<div class="abi-panel-head">' +
          '<span class="abi-panel-title">Binary-Proven Unnamed Native Discovery</span>' +
          '<div class="abi-cats">' +
            '<span class="status-chip ' + (isHigh ? "chip-disc-high" : "chip-disc-med") + '">' + escapeHtml(d.c) + " CONFIDENCE</span>" +
            (isContradict
              ? '<span class="status-chip chip-contradict">CONTRADICTS PRIOR GUESS</span>'
              : '<span class="status-chip chip-alias">BINARY CONFIRMED</span>') +
            chChips +
          "</div>" +
        "</div>" +
        '<div class="discovery-name-row">' +
          '<span class="discovery-proposed">' + escapeHtml(d.p) + "</span>" +
          '<button class="mini-copy mini-copy-accent" type="button" data-copy-raw="' + escapeHtml(d.p) + '" data-copy-label="proposed name">Copy Proposed Name</button>' +
        "</div>" +
        priorHtml +
        (metaParts.length ? '<div class="discovery-meta-row">' + metaParts.join(" &middot; ") + "</div>" : "") +
        evHtml +
        ecsHtml +
        (d.nt ? '<p class="abi-note">' + escapeHtml(d.nt) + "</p>" : "") +
      "</div>"
    );
  }

  function renderDeepRePanel(item) {
    const w = item.w;
    if (!w) return "";
    const panelCls = w.k === "hazard"
      ? " is-hazard"
      : (w.k === "misnamed" ? " is-misnamed" : (w.k === "radians" ? " is-radians" : ""));
    const tabLabel = WS_TAB_LABELS[w.tab] || "World & Systems";
    const metaParts = [];
    if (w.ag) metaParts.push("Cells: <code>" + escapeHtml(w.ag) + "</code>");
    if (w.rt) metaParts.push("Return: <code>" + escapeHtml(w.rt) + "</code>");
    if (w.ir) metaParts.push("Impl RVA: <code>" + escapeHtml(w.ir) + "</code>");

    return (
      '<div class="deep-re-panel' + panelCls + '">' +
        '<div class="abi-panel-head">' +
          '<span class="abi-panel-title">Wave-3..6 Deep Disassembly ABI Audit</span>' +
          '<div class="abi-cats">' +
            '<span class="status-chip ' + (w.k === "hazard" ? "chip-hazard" : (w.k === "misnamed" ? "chip-contradict" : (w.k === "radians" ? "chip-veh" : "chip-high"))) + '">' + escapeHtml(w.l || "DEEP RE") + "</span>" +
            '<button class="ecs-jump-pill" type="button" data-jump-ws-tab="' + escapeHtml(w.tab) + '">Open in ' + escapeHtml(tabLabel) + " &rarr;</button>" +
          "</div>" +
        "</div>" +
        (metaParts.length ? '<div class="discovery-meta-row">' + metaParts.join(" &middot; ") + "</div>" : "") +
        (w.nt ? '<p class="abi-note">' + escapeHtml(w.nt) + "</p>" : "") +
      "</div>"
    );
  }

  function renderDetailCard(item) {
    const vaHex = computeVaHex(item.rvaNum);
    const cppSnippet = buildCppSnippet(item);
    const luauSnippet = buildLuauSnippet(item);
    const patch = item.p;
    const discoveryHtml = renderDiscoveryPanel(item);
    const deepReHtml = renderDeepRePanel(item);

    let abiHtml = "";
    if (patch) {
      const isHazard = (item.f & FLAG_CRASH_HAZARD) !== 0;
      const isNoop = (item.f & FLAG_NOOP_STUB) !== 0;
      const sevKey = patch.sv >= 0 ? state.severities[patch.sv] : null;
      const sevMeta = sevKey ? SEVERITY_META[sevKey] : { label: "BASELINE CONFIRMED", chipClass: "chip-info" };
      const cats = (patch.ct || []).map(function (ci) {
        return '<span class="status-chip chip-ok">' + escapeHtml(state.categories[ci] || "") + "</span>";
      }).join("");

      abiHtml =
        '<div class="abi-panel ' + (isHazard ? "is-hazard" : (isNoop ? "is-noop" : "")) + '">' +
          '<div class="abi-panel-head">' +
            '<span class="abi-panel-title">1.0.2.1 Binary x64 Disassembly Audit</span>' +
            '<div class="abi-cats">' +
              '<span class="status-chip ' + sevMeta.chipClass + '">' + sevMeta.label + "</span>" +
              cats +
            "</div>" +
          "</div>" +
          (patch.us || patch.xs
            ? '<div class="sig-diff-grid">' +
                '<div class="sig-box">' +
                  '<span class="sig-box-label">Upstream rage.tools Signature</span>' +
                  "<code>" + escapeHtml(patch.us || "(not listed)") + "</code>" +
                "</div>" +
                '<div class="sig-box sig-verified">' +
                  '<span class="sig-box-label">Verified 1.0.2.1 x64 ABI Signature</span>' +
                  "<code>" + escapeHtml(patch.xs || "(verified)") + "</code>" +
                "</div>" +
              "</div>"
            : "") +
          (patch.nt ? '<p class="abi-note">' + escapeHtml(patch.nt) + "</p>" : "") +
        "</div>";
    } else if (!item.d) {
      abiHtml =
        '<div class="abi-panel">' +
          '<div class="abi-panel-head">' +
            '<span class="abi-panel-title">1.0.2.1 Binary Verification</span>' +
            '<span class="status-chip chip-ok">0 Discrepancies</span>' +
          "</div>" +
          '<p class="abi-note">Embedded 64-bit hash and handler RVA verified 1:1 against <code>game_scarlett_master.exe</code> <code>.pdata</code> bounds with no ABI discrepancy flagged against <code>ragetools/vi-natives</code>.</p>' +
        "</div>";
    }

    let aliasHtml = "";
    if (item.a && item.a.peers && item.a.peers.length > 0) {
      const peerBtns = item.a.peers.map(function (peerName) {
        return '<button class="alias-peer-btn" type="button" data-jump-name="' + escapeHtml(peerName) + '">' + escapeHtml(peerName) + "</button>";
      }).join("");
      aliasHtml =
        '<div class="alias-bar">' +
          "<strong>Shared Implementation VA (" + escapeHtml(item.a.va) + "):</strong> " +
          peerBtns +
        "</div>";
    }

    const metaCards = [
      '<div class="meta-box">' +
        '<span class="meta-label">64-bit Native Hash</span>' +
        '<div class="meta-val-row">' +
          '<span class="meta-val">' + escapeHtml(item.h) + "</span>" +
          '<button class="mini-copy" type="button" data-copy-raw="' + escapeHtml(item.h) + '" data-copy-label="hash">Copy</button>' +
        "</div>" +
      "</div>",
      '<div class="meta-box">' +
        '<span class="meta-label">1.0.2.1 Handler RVA</span>' +
        '<div class="meta-val-row">' +
          '<span class="meta-val">' + escapeHtml(item.r) + "</span>" +
          '<button class="mini-copy" type="button" data-copy-raw="' + escapeHtml(item.r) + '" data-copy-label="RVA">Copy</button>' +
        "</div>" +
      "</div>",
      '<div class="meta-box">' +
        '<span class="meta-label">Handler VA (Base 0x140000000)</span>' +
        '<div class="meta-val-row">' +
          '<span class="meta-val">' + escapeHtml(vaHex) + "</span>" +
          '<button class="mini-copy" type="button" data-copy-raw="' + escapeHtml(vaHex) + '" data-copy-label="VA">Copy</button>' +
        "</div>" +
      "</div>",
    ];

    if (patch && patch.va) {
      metaCards.push(
        '<div class="meta-box">' +
          '<span class="meta-label">Target Impl VA</span>' +
          '<div class="meta-val-row">' +
            '<span class="meta-val">' + escapeHtml(patch.va) + "</span>" +
            '<button class="mini-copy" type="button" data-copy-raw="' + escapeHtml(patch.va) + '" data-copy-label="impl VA">Copy</button>' +
          "</div>" +
        "</div>"
      );
    } else {
      metaCards.push(
        '<div class="meta-box">' +
          '<span class="meta-label">Naming Tier</span>' +
          '<div class="meta-val-row">' +
            '<span class="meta-val">' + ((item.f & FLAG_OFFICIAL_NAMED) ? "Official / Corroborated" : "Community Prefixed (_)") + "</span>" +
          "</div>" +
        "</div>"
      );
    }

    return (
      '<div class="native-detail">' +
        '<div class="detail-meta-grid">' + metaCards.join("") + "</div>" +
        discoveryHtml +
        deepReHtml +
        abiHtml +
        aliasHtml +
        '<div class="snippets-grid">' +
          '<div class="code-block">' +
            '<div class="code-head">' +
              "<span>C++20 &middot; &lt;vise_natives.hpp&gt;</span>" +
              '<button class="copy-code-btn" type="button" data-copy-snippet="cpp" data-native-hash="' + escapeHtml(item.h) + '">Copy C++20</button>' +
            "</div>" +
            "<pre><code>" + escapeHtml(cppSnippet) + "</code></pre>" +
          "</div>" +
          '<div class="code-block">' +
            '<div class="code-head">' +
              "<span>Luau &middot; vise.native.call</span>" +
              '<button class="copy-code-btn" type="button" data-copy-snippet="luau" data-native-hash="' + escapeHtml(item.h) + '">Copy Luau</button>' +
            "</div>" +
            "<pre><code>" + escapeHtml(luauSnippet) + "</code></pre>" +
          "</div>" +
        "</div>" +
        '<div class="detail-footer-actions">' +
          '<span>Namespace: <code>' + escapeHtml(item.ns) + "</code>" +
            (patch && patch.uc ? " &middot; Upstream: <code>" + escapeHtml(patch.uc) + "</code>" : "") +
          "</span>" +
          '<div class="detail-footer-links">' +
            '<button class="mini-copy" type="button" data-copy-permalink="' + escapeHtml(item.h) + '">Copy Native Link</button>' +
            '<a href="https://rage.tools/#/gta6/natives" target="_blank" rel="noopener noreferrer">Open rage.tools &nearr;</a>' +
          "</div>" +
        "</div>" +
      "</div>"
    );
  }

  function renderNativeList() {
    if (!els.nativeList) return;
    const total = state.filtered.length;

    if (total === 0) {
      let emptyTitle = "No matching natives found";
      let emptyBody = "Try broadening your search query, switching namespaces, or resetting active filters.";
      if (state.filter === "unnamed" && !state.query.trim()) {
        emptyTitle = "0 raw unnamed _0x natives remaining in 1.0.2.1";
        emptyBody = "All 6,829 binary-verified 1.0.2.1 natives have canonical or community-estimated names synced with ragetools/vi-natives (plus 349 binary-proven discoveries in Newly Discovered).";
      }
      els.nativeList.innerHTML =
        '<div class="empty-state">' +
          "<h3>" + escapeHtml(emptyTitle) + "</h3>" +
          "<p>" + escapeHtml(emptyBody) + "</p>" +
          '<button class="btn btn-secondary btn-sm" type="button" id="empty-reset-btn">Show All Natives</button>' +
        "</div>";
      const emptyBtn = document.getElementById("empty-reset-btn");
      if (emptyBtn) {
        emptyBtn.addEventListener("click", resetAllFilters);
      }
      return;
    }

    const totalPages = Math.max(1, Math.ceil(total / PAGE_SIZE));
    if (state.page > totalPages) state.page = totalPages;

    const start = (state.page - 1) * PAGE_SIZE;
    const end = Math.min(total, start + PAGE_SIZE);
    const rawQ = state.query.trim();

    const htmlParts = [];
    for (let i = start; i < end; i++) {
      const item = state.filtered[i].item;
      const expanded = state.expandedHash === item.h;
      const isCommunity = (item.f & FLAG_OFFICIAL_NAMED) === 0;

      htmlParts.push(
        '<div class="native-item' + (expanded ? " expanded" : "") + '" role="listitem" data-hash="' + escapeHtml(item.h) + '">' +
          '<button class="native-row" type="button" aria-expanded="' + (expanded ? "true" : "false") + '" data-toggle-hash="' + escapeHtml(item.h) + '">' +
            '<span class="native-name-col">' +
              '<span class="chevron" aria-hidden="true">&#9656;</span>' +
              '<span class="native-fullname">' +
                '<span class="native-ns">' + escapeHtml(item.ns) + "::</span>" +
                '<span class="native-sym' + (isCommunity ? " is-community" : "") + '">' + highlightMatch(item.sym, rawQ) + "</span>" +
              "</span>" +
            "</span>" +
            '<span class="native-badges">' + renderStatusChips(item) + "</span>" +
            '<span class="mono-cell">' + escapeHtml(item.h) + "</span>" +
            '<span class="mono-cell rva">' + escapeHtml(item.r) + "</span>" +
          "</button>" +
          (expanded ? renderDetailCard(item) : "") +
        "</div>"
      );
    }

    els.nativeList.innerHTML = htmlParts.join("");
  }

  function renderNamespaceSidebar() {
    if (!els.nsList) return;
    const q = state.nsQuery.trim().toLowerCase();
    const parts = [];

    if (!q || "all".includes(q)) {
      parts.push(
        '<button class="ns-item' + (state.selectedNs === "ALL" ? " active" : "") + '" type="button" role="option" aria-selected="' + (state.selectedNs === "ALL" ? "true" : "false") + '" data-ns="ALL">' +
          '<span class="ns-item-left"><span class="ns-item-name">ALL NAMESPACES</span></span>' +
          '<span class="ns-count">' + formatNumber(state.natives.length) + "</span>" +
        "</button>"
      );
    }

    for (let i = 0; i < state.namespaces.length; i++) {
      const ns = state.namespaces[i];
      if (q && !ns.n.toLowerCase().includes(q)) continue;
      const active = state.selectedNs === ns.n;
      let dot = "";
      if (ns.h > 0) {
        dot = '<span class="ns-dot ns-dot-hazard" title="' + ns.h + ' crash hazards"></span>';
      } else if (ns.d > 0) {
        dot = '<span class="ns-dot ns-dot-disc" title="' + ns.d + ' newly discovered natives"></span>';
      } else if (ns.p > 0) {
        dot = '<span class="ns-dot ns-dot-abi" title="' + ns.p + ' ABI diffs"></span>';
      }
      parts.push(
        '<button class="ns-item' + (active ? " active" : "") + '" type="button" role="option" aria-selected="' + (active ? "true" : "false") + '" data-ns="' + escapeHtml(ns.n) + '">' +
          '<span class="ns-item-left">' + dot + '<span class="ns-item-name">' + escapeHtml(ns.n) + "</span></span>" +
          '<span class="ns-count">' + formatNumber(ns.c) + "</span>" +
        "</button>"
      );
    }

    els.nsList.innerHTML = parts.join("") || '<div class="loading-placeholder">No matching namespaces</div>';
  }

  function resetAllFilters() {
    state.selectedNs = "ALL";
    state.filter = "all";
    state.query = "";
    state.sort = "relevance";
    state.page = 1;
    if (els.nativeSearch) els.nativeSearch.value = "";
    if (els.sortSelect) els.sortSelect.value = "relevance";
    document.querySelectorAll("#filter-pills .filter-pill").forEach(function (p) {
      p.classList.toggle("active", p.getAttribute("data-filter") === "all");
    });
    renderNamespaceSidebar();
    updatePillCounts();
    applyFiltersAndRender(true);
  }

  function jumpToNative(item) {
    if (!item) return;
    state.selectedNs = item.ns;
    state.filter = "all";
    state.query = item.sym;
    state.sort = "relevance";
    state.expandedHash = item.h;
    if (els.nativeSearch) els.nativeSearch.value = item.sym;
    if (els.sortSelect) els.sortSelect.value = "relevance";
    document.querySelectorAll("#filter-pills .filter-pill").forEach(function (p) {
      p.classList.toggle("active", p.getAttribute("data-filter") === "all");
    });
    renderNamespaceSidebar();
    updatePillCounts();
    applyFiltersAndRender(true);
    const el = document.querySelector('.native-item[data-hash="' + item.h + '"]');
    if (el) {
      el.scrollIntoView({ behavior: "smooth", block: "center" });
    } else {
      const sec = document.getElementById("natives");
      if (sec) sec.scrollIntoView({ behavior: "smooth", block: "start" });
    }
  }

  function jumpToWorldSystemsTab(tabName) {
    if (!tabName) return;
    wsState.activeTab = tabName;
    const wsBtns = document.querySelectorAll(".tab-btn[data-ws-tab]");
    wsBtns.forEach(function (b) {
      const active = b.getAttribute("data-ws-tab") === tabName;
      b.classList.toggle("active", active);
      b.setAttribute("aria-selected", active ? "true" : "false");
    });
    document.querySelectorAll("#world-systems .tab-panel").forEach(function (panel) {
      panel.classList.toggle("active", panel.id === "ws-panel-" + tabName);
    });
    if (els.worldSection) {
      els.worldSection.scrollIntoView({ behavior: "smooth", block: "start" });
    }
  }

  function jumpToEcsComponent(tag) {
    if (!tag || !ecsState.byTag.has(tag)) return;
    ecsState.domain = "ALL";
    ecsState.namedOnly = false;
    ecsState.withFieldsOnly = false;
    ecsState.query = tag;
    ecsState.expandedTag = tag;
    if (els.ecsSearch) els.ecsSearch.value = tag;
    if (els.ecsNamedToggle) {
      els.ecsNamedToggle.classList.remove("active");
      els.ecsNamedToggle.setAttribute("aria-pressed", "false");
    }
    if (els.ecsFieldsToggle) {
      els.ecsFieldsToggle.classList.remove("active");
      els.ecsFieldsToggle.setAttribute("aria-pressed", "false");
    }
    document.querySelectorAll("#ecs-domain-pills .filter-pill[data-ecs-domain]").forEach(function (p) {
      p.classList.toggle("active", p.getAttribute("data-ecs-domain") === "ALL");
    });
    applyEcsFiltersAndRender(true);
    const sec = document.getElementById("ecs");
    if (sec) sec.scrollIntoView({ behavior: "smooth", block: "start" });
  }

  function buildCurrentPermalink(specificHash) {
    const url = new URL(window.location.href);
    if (specificHash) {
      url.hash = "native=" + encodeURIComponent(specificHash);
      return url.toString();
    }
    const params = new URLSearchParams();
    if (state.selectedNs !== "ALL") params.set("ns", state.selectedNs);
    if (state.filter !== "all") params.set("filter", state.filter);
    if (state.query.trim()) params.set("q", state.query.trim());
    if (state.sort !== "relevance") params.set("sort", state.sort);
    const qs = params.toString();
    url.hash = qs ? "natives?" + qs : "natives";
    return url.toString();
  }

  function applyHashFromUrl() {
    const rawHash = window.location.hash.replace(/^#/, "");
    if (!rawHash) return;

    if (rawHash.startsWith("native=")) {
      let decoded = "";
      try {
        decoded = decodeURIComponent(rawHash.slice("native=".length));
      } catch (_err) {
        return;
      }
      const item = state.byHash.get(normalizeHashKey(decoded));
      if (item) {
        jumpToNative(item);
        const section = document.getElementById("natives");
        if (section) section.scrollIntoView({ behavior: "smooth" });
      }
      return;
    }

    if (rawHash === "natives" || rawHash.startsWith("natives?")) {
      const params = new URLSearchParams(rawHash.startsWith("natives?") ? rawHash.slice("natives?".length) : "");
      const ns = params.get("ns");
      const filter = params.get("filter");
      const q = params.get("q");
      const sort = params.get("sort");

      state.selectedNs = (ns && state.namespaces.some(function (n) { return n.n === ns; })) ? ns : "ALL";
      state.filter = (filter && ["all", "discovered", "named", "community", "unnamed", "abi", "noop", "hazard", "deep_re", "alias"].includes(filter))
        ? filter
        : "all";
      state.query = q || "";
      state.sort = (sort && ["relevance", "discovered", "rva", "severity", "hash"].includes(sort))
        ? sort
        : "relevance";

      document.querySelectorAll("#filter-pills .filter-pill").forEach(function (p) {
        p.classList.toggle("active", p.getAttribute("data-filter") === state.filter);
      });
      if (els.nativeSearch) els.nativeSearch.value = state.query;
      if (els.sortSelect) els.sortSelect.value = state.sort;

      renderNamespaceSidebar();
      updatePillCounts();
      applyFiltersAndRender(true);
    }
  }

  /* ---------- Vehicles, Weapons & Interactive Leonida Map ---------- */

  function buildVehicleCppSnippet(v) {
    return [
      "// " + v.d + " (" + v.m + ") — 1.0.2.1 64-bit MurmurHash3_x64_128",
      "#include <vise_game.hpp>",
      'constexpr uint64_t kModelHash = ' + v.h + 'ULL; // vise::game::model_hash64("' + v.m + '")',
      "const vise::game::World world(host);",
      "const auto player = vise::game::Player::local(host);",
      "world.request_model(kModelHash);",
      "if (world.has_model_loaded(kModelHash)) {",
      "    const auto pos = player.coords();",
      "    const auto hdg = player.heading_rad();",
      "    vise::game::NativeInvoker inv(host);",
      "    const auto veh_h = inv.call<vise::NativeHandle>(",
      "        vise::natives::VEHICLE::CREATE_VEHICLE, kModelHash, pos, hdg, true, false, false);",
      "    vise::game::Vehicle(inv, veh_h).warp_ped_into(player.ped_handle());",
      "    world.release_model(kModelHash);",
      "}",
    ].join("\n");
  }

  function buildVehicleLuauSnippet(v) {
    return [
      "-- Spawn " + v.d + ' ("' + v.m + '", MM3=' + v.h + ")",
      'local model = "' + v.h + '"',
      'pcall(vise.native.call, "STREAMING::REQUEST_MODEL", "u64->", model)',
      "for _ = 1, 40 do",
      '    local ok, loaded = pcall(vise.native.call, "STREAMING::HAS_MODEL_LOADED", "u64->b", model)',
      "    if ok and loaded then break end",
      "    WAIT(25)",
      "end",
      'local okP, ped = pcall(vise.native.call, "PLAYER::PLAYER_PED_ID", "->h")',
      "if okP and ped then",
      '    local _, x, y, z = pcall(vise.native.call, "ENTITY::GET_ENTITY_COORDS", "h,b->v3", ped, true)',
      '    local _, hdg = pcall(vise.native.call, "ENTITY::GET_ENTITY_HEADING", "h->f32", ped)',
      '    local okV, veh = pcall(vise.native.call, "VEHICLE::CREATE_VEHICLE", "u64,v3,f32,b,b,b->h", model, x, y, z + 0.5, hdg or 0.0, true, false, false)',
      '    if okV and veh then pcall(vise.native.call, "TASK::TASK_WARP_PED_INTO_VEHICLE", "h,h,i32->", ped, veh, -1) end',
      '    pcall(vise.native.call, "STREAMING::SET_MODEL_AS_NO_LONGER_NEEDED", "u64->", model)',
      "end",
    ].join("\n");
  }

  function buildWeaponCppSnippet(w) {
    return [
      "// " + w.n + " (Verified 1.0.2.1 32-bit Weapon Key)",
      "#include <vise_game.hpp>",
      "const auto player = vise::game::Player::local(host);",
      "const vise::game::Weapon weapons(host);",
      "constexpr uint32_t kWeaponKey = " + w.k + "u;",
      "if (weapons.is_valid(kWeaponKey)) {",
      "    weapons.equip(player.ped_handle(), kWeaponKey, true);",
      "    weapons.refill_current_ammo(player.ped_handle());",
      "}",
    ].join("\n");
  }

  function buildWeaponLuauSnippet(w) {
    return [
      "-- Equip " + w.n + " (Verified 1.0.2.1 32-bit Weapon Key)",
      "local KEY = " + w.k,
      'local okV, valid = pcall(vise.native.call, "WEAPON::IS_WEAPON_VALID", "u32->b", KEY)',
      'local okP, ped = pcall(vise.native.call, "PLAYER::PLAYER_PED_ID", "->h")',
      "if okV and valid and okP and ped then",
      '    pcall(vise.native.call, "WEAPON::SET_CURRENT_PED_WEAPON", "h,u32,b,i32,b,b,i32->", ped, KEY, true, 0, false, false, 4)',
      '    pcall(vise.native.call, "WEAPON::_REFILL_AMMO_IN_CURRENT_PED_WEAPON", "h->b", ped)',
      "end",
    ].join("\n");
  }

  function buildLandmarkCppSnippet(lm) {
    return [
      "// Teleport to " + lm.n + " (" + lm.x + ", " + lm.y + ", " + lm.z + ")",
      "#include <vise_game.hpp>",
      "const auto player = vise::game::Player::local(host);",
      "player.teleport(vise::Vec3{" + lm.x + "f, " + lm.y + "f, " + lm.z + "f});",
    ].join("\n");
  }

  function buildLandmarkLuauSnippet(lm) {
    return [
      "-- Teleport to " + lm.n,
      'local ok, ped = pcall(vise.native.call, "PLAYER::PLAYER_PED_ID", "->h")',
      "if ok and ped then",
      '    pcall(vise.native.call, "ENTITY::SET_ENTITY_COORDS_NO_OFFSET", "h,v3,b,b,b,f32->", ped, ' + lm.x + ", " + lm.y + ", " + lm.z + ", false, false, false, 0.0)",
      "end",
    ].join("\n");
  }

  function applyVehicleFilters(resetPage) {
    if (!assetState.data) return;
    if (resetPage) assetState.vehPage = 1;

    const cats = assetState.data.vehicles.categories;
    const all = assetState.data.vehicles.items;
    const q = assetState.vehQuery.trim().toLowerCase();
    const qBare = q.replace(/^0x/, "");

    const matched = [];
    for (let i = 0; i < all.length; i++) {
      const v = all[i];
      if (assetState.vehCategory !== "ALL" && String(v.c) !== assetState.vehCategory) continue;
      if (assetState.vehVerifiedOnly && !v.v) continue;
      if (q) {
        const catLabel = (cats[v.c] ? cats[v.c].label : "").toLowerCase();
        const hit =
          v.m.toLowerCase().includes(q) ||
          v.d.toLowerCase().includes(q) ||
          catLabel.includes(q) ||
          v.h.toLowerCase().includes(qBare) ||
          v.j.toLowerCase().includes(qBare);
        if (!hit) continue;
      }
      matched.push(v);
    }

    assetState.vehFiltered = matched;
    if (els.vehSummary) {
      els.vehSummary.innerHTML =
        "<strong>" + formatNumber(matched.length) + "</strong> of " + formatNumber(all.length) + " verified vehicles" +
        (assetState.vehVerifiedOnly ? " &middot; <strong>binary-verified only</strong>" : "");
    }
    renderVehicleList();
    renderPager(els.vehPaginationInfo, els.vehPaginationControls, matched.length, assetState.vehPage, VEH_PAGE_SIZE);
  }

  function renderVehicleList() {
    if (!els.vehList || !assetState.data) return;
    const list = assetState.vehFiltered;
    const cats = assetState.data.vehicles.categories;

    if (list.length === 0) {
      els.vehList.innerHTML =
        '<div class="empty-state"><h3>No matching vehicles</h3><p>Try a different model name, display name, or vehicle class.</p></div>';
      return;
    }

    const totalPages = Math.max(1, Math.ceil(list.length / VEH_PAGE_SIZE));
    if (assetState.vehPage > totalPages) assetState.vehPage = totalPages;
    const start = (assetState.vehPage - 1) * VEH_PAGE_SIZE;
    const end = Math.min(list.length, start + VEH_PAGE_SIZE);
    const rawQ = assetState.vehQuery.trim();

    const parts = [];
    for (let i = start; i < end; i++) {
      const v = list[i];
      const catLabel = cats[v.c] ? cats[v.c].label : "Other";
      parts.push(
        '<div class="asset-row veh-grid-cols" data-veh-idx="' + i + '">' +
          '<div class="veh-name-cell">' +
            "<span>" + highlightMatch(v.d, rawQ) + "</span>" +
            (v.v ? '<span class="badge-bin-verified" title="Direct binary proof in game_scarlett_master.exe">BINARY VERIFIED</span>' : "") +
          "</div>" +
          '<div class="mono-cell">' + highlightMatch(v.m, rawQ) + "</div>" +
          '<div><span class="status-chip chip-ok">' + escapeHtml(catLabel) + "</span></div>" +
          '<div class="mono-cell rva">' + escapeHtml(v.h) + "</div>" +
          '<div class="copy-actions-group">' +
            '<button class="mini-copy" type="button" data-veh-copy="model" data-veh-idx="' + i + '">Model</button>' +
            '<button class="mini-copy mini-copy-accent" type="button" data-veh-copy="hash" data-veh-idx="' + i + '">MM3</button>' +
            '<button class="mini-copy mini-copy-pink" type="button" data-veh-copy="luau" data-veh-idx="' + i + '">Luau</button>' +
            '<button class="mini-copy" type="button" data-veh-copy="cpp" data-veh-idx="' + i + '">C++20</button>' +
          "</div>" +
        "</div>"
      );
    }
    els.vehList.innerHTML = parts.join("");
  }

  function applyWeaponFilters() {
    if (!assetState.data) return;
    const cats = assetState.data.weapons.categories;
    const all = assetState.data.weapons.items;
    const q = assetState.weapQuery.trim().toLowerCase();
    const qBare = q.replace(/^0x/, "");

    const matched = [];
    for (let i = 0; i < all.length; i++) {
      const w = all[i];
      if (assetState.weapCategory !== "ALL" && String(w.c) !== assetState.weapCategory) continue;
      if (q) {
        const catLabel = (cats[w.c] ? cats[w.c].label : "").toLowerCase();
        const hit =
          w.n.toLowerCase().includes(q) ||
          w.k.toLowerCase().includes(qBare) ||
          catLabel.includes(q);
        if (!hit) continue;
      }
      matched.push(w);
    }

    assetState.weapFiltered = matched;
    if (els.weapSummary) {
      els.weapSummary.innerHTML =
        "<strong>" + formatNumber(matched.length) + "</strong> of " + formatNumber(all.length) + " verified 1.0.2.1 weapon keys";
    }
    renderWeaponList();
  }

  function renderWeaponList() {
    if (!els.weapList || !assetState.data) return;
    const list = assetState.weapFiltered;
    const cats = assetState.data.weapons.categories;
    const rawQ = assetState.weapQuery.trim();

    if (list.length === 0) {
      els.weapList.innerHTML =
        '<div class="empty-state"><h3>No matching weapons</h3><p>Try searching by weapon name, category, or 32-bit hex key.</p></div>';
      return;
    }

    const parts = [];
    for (let i = 0; i < list.length; i++) {
      const w = list[i];
      const catLabel = cats[w.c] ? cats[w.c].label : "Other";
      parts.push(
        '<div class="asset-row weap-grid-cols">' +
          '<div class="veh-name-cell">' + highlightMatch(w.n, rawQ) + "</div>" +
          '<div><span class="status-chip chip-info">' + escapeHtml(catLabel) + "</span></div>" +
          '<div class="mono-cell rva">' + highlightMatch(w.k, rawQ) + "</div>" +
          '<div class="mono-cell">' + formatNumber(w.a) + "</div>" +
          '<div class="copy-actions-group">' +
            '<button class="mini-copy mini-copy-accent" type="button" data-weap-copy="key" data-weap-idx="' + i + '">Hex Key</button>' +
            '<button class="mini-copy" type="button" data-weap-copy="cpp" data-weap-idx="' + i + '">C++20</button>' +
            '<button class="mini-copy mini-copy-pink" type="button" data-weap-copy="luau" data-weap-idx="' + i + '">Luau</button>' +
          "</div>" +
        "</div>"
      );
    }
    els.weapList.innerHTML = parts.join("");
  }

  /* ---------- Interactive 2D Leonida Canvas Map ---------- */

  function getVisibleLandmarks() {
    if (!assetState.data) return [];
    const all = assetState.data.map.landmarks;
    const out = [];
    for (let i = 0; i < all.length; i++) {
      if (assetState.mapRegion === "ALL" || all[i].r === assetState.mapRegion) {
        out.push({ lm: all[i], idx: i });
      }
    }
    return out;
  }

  function resizeLeonidaCanvas() {
    if (!els.mapCanvas || !els.mapStage) return;
    const rect = els.mapStage.getBoundingClientRect();
    if (rect.width < 10 || rect.height < 10) return;
    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    els.mapCanvas.width = Math.round(rect.width * dpr);
    els.mapCanvas.height = Math.round(rect.height * dpr);
  }

  function getMapTransform(cssW, cssH) {
    const b = assetState.data.map.bounds;
    const pad = 48;
    const availW = Math.max(100, cssW - pad * 2);
    const availH = Math.max(100, cssH - pad * 2);
    const baseScale = Math.min(availW / b.span_x, availH / b.span_y);
    const scale = baseScale * assetState.mapZoom;
    const worldMidX = (b.min_x + b.max_x) * 0.5;
    const worldMidY = (b.min_y + b.max_y) * 0.5;
    const cx = cssW * 0.5 + assetState.mapPanX;
    const cy = cssH * 0.5 + assetState.mapPanY;
    return {
      scale: scale,
      worldToScreen: function (wx, wy) {
        return {
          x: cx + (wx - worldMidX) * scale,
          y: cy - (wy - worldMidY) * scale,
        };
      },
      screenToWorld: function (sx, sy) {
        return {
          x: worldMidX + (sx - cx) / scale,
          y: worldMidY - (sy - cy) / scale,
        };
      },
    };
  }

  function drawLeonidaMap() {
    if (!els.mapCanvas || !assetState.data) return;
    const canvas = els.mapCanvas;
    const ctx = canvas.getContext("2d");
    if (!ctx) return;

    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    const cssW = canvas.width / dpr;
    const cssH = canvas.height / dpr;
    if (cssW < 10 || cssH < 10) return;

    const isMidnight = document.documentElement.getAttribute("data-theme") === "midnight";
    const b = assetState.data.map.bounds;
    const xf = getMapTransform(cssW, cssH);

    ctx.save();
    ctx.scale(dpr, dpr);

    // Deep water backdrop
    const bgGrad = ctx.createRadialGradient(cssW * 0.55, cssH * 0.45, 30, cssW * 0.5, cssH * 0.5, Math.max(cssW, cssH) * 0.78);
    bgGrad.addColorStop(0, isMidnight ? "#0c1b33" : "#10162c");
    bgGrad.addColorStop(1, "#040710");
    ctx.fillStyle = bgGrad;
    ctx.fillRect(0, 0, cssW, cssH);

    // Playable bounds rectangle
    const tl = xf.worldToScreen(b.min_x, b.max_y);
    const br = xf.worldToScreen(b.max_x, b.min_y);
    const rectW = br.x - tl.x;
    const rectH = br.y - tl.y;

    ctx.fillStyle = isMidnight ? "rgba(34, 211, 238, 0.035)" : "rgba(255, 46, 147, 0.03)";
    ctx.fillRect(tl.x, tl.y, rectW, rectH);

    // Subtle landmass region contours (stylized orientation zones around verified anchors)
    const zones = [
      { x: -1300, y: 150, rx: 2200, ry: 2500, label: "VICE CITY", color: "rgba(255,46,147,0.08)" },
      { x: -1900, y: -5600, rx: 1800, ry: 900, label: "VICE KEYS", color: "rgba(0,229,255,0.08)" },
      { x: -3500, y: -3800, rx: 1900, ry: 1100, label: "SOUTH COAST", color: "rgba(52,211,153,0.08)" },
      { x: -4600, y: 4400, rx: 2800, ry: 2200, label: "PORT GELLHORN / KALAGA", color: "rgba(255,148,77,0.08)" },
    ];
    zones.forEach(function (z) {
      const c = xf.worldToScreen(z.x, z.y);
      ctx.save();
      ctx.beginPath();
      ctx.ellipse(c.x, c.y, z.rx * xf.scale, z.ry * xf.scale, 0, 0, Math.PI * 2);
      ctx.fillStyle = z.color;
      ctx.fill();
      ctx.font = "700 10px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
      ctx.fillStyle = "rgba(148, 163, 184, 0.36)";
      ctx.textAlign = "center";
      ctx.fillText(z.label, c.x, c.y + 4);
      ctx.restore();
    });

    // Coordinate grid every 2000m within bounds
    ctx.save();
    ctx.beginPath();
    ctx.rect(tl.x, tl.y, rectW, rectH);
    ctx.clip();

    ctx.lineWidth = 1;
    ctx.font = "10px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
    for (let gx = -10000; gx <= 4000; gx += 2000) {
      const p = xf.worldToScreen(gx, 0);
      ctx.strokeStyle = gx === 0 ? "rgba(0, 229, 255, 0.34)" : "rgba(148, 163, 184, 0.12)";
      ctx.beginPath();
      ctx.moveTo(p.x, tl.y);
      ctx.lineTo(p.x, br.y);
      ctx.stroke();
      ctx.fillStyle = "rgba(148, 163, 184, 0.5)";
      ctx.fillText(gx + "m", p.x + 3, Math.max(tl.y + 12, 56));
    }
    for (let gy = -8000; gy <= 10000; gy += 2000) {
      const p = xf.worldToScreen(0, gy);
      ctx.strokeStyle = gy === 0 ? "rgba(0, 229, 255, 0.34)" : "rgba(148, 163, 184, 0.12)";
      ctx.beginPath();
      ctx.moveTo(tl.x, p.y);
      ctx.lineTo(br.x, p.y);
      ctx.stroke();
      ctx.fillStyle = "rgba(148, 163, 184, 0.5)";
      ctx.fillText(gy + "m", tl.x + 5, p.y - 3);
    }

    // Origin (0,0) crosshair
    const orig = xf.worldToScreen(0, 0);
    ctx.strokeStyle = "rgba(0, 229, 255, 0.7)";
    ctx.lineWidth = 1.25;
    ctx.beginPath();
    ctx.moveTo(orig.x - 8, orig.y);
    ctx.lineTo(orig.x + 8, orig.y);
    ctx.moveTo(orig.x, orig.y - 8);
    ctx.lineTo(orig.x, orig.y + 8);
    ctx.stroke();
    ctx.fillStyle = "rgba(0, 229, 255, 0.8)";
    ctx.fillText("(0, 0)", orig.x + 6, orig.y - 6);
    ctx.restore();

    // Playable bounds border
    ctx.strokeStyle = isMidnight ? "rgba(56, 189, 248, 0.55)" : "rgba(255, 46, 147, 0.55)";
    ctx.lineWidth = 1.5;
    ctx.setLineDash([6, 4]);
    ctx.strokeRect(tl.x, tl.y, rectW, rectH);
    ctx.setLineDash([]);

    // Plot visible landmark pins
    const visible = getVisibleLandmarks();
    const screenPins = [];
    visible.forEach(function (entry) {
      const lm = entry.lm;
      const pt = xf.worldToScreen(lm.x, lm.y);
      // Slight offset for sky overlooks sharing XY with surface landmarks so both are clickable
      const px = lm.r === "sky" ? pt.x + 9 : pt.x;
      const py = lm.r === "sky" ? pt.y - 9 : pt.y;
      screenPins.push({ x: px, y: py, idx: entry.idx, lm: lm });
    });
    assetState.mapScreenPins = screenPins;

    // Draw pins (selected/hovered drawn last on top)
    screenPins.sort(function (a, b) {
      const pa = (a.idx === assetState.mapSelectedIdx ? 2 : 0) + (a.idx === assetState.mapHoverIdx ? 1 : 0);
      const pb = (b.idx === assetState.mapSelectedIdx ? 2 : 0) + (b.idx === assetState.mapHoverIdx ? 1 : 0);
      return pa - pb;
    });

    screenPins.forEach(function (pin) {
      const color = REGION_COLORS[pin.lm.r] || "#00e5ff";
      const isSelected = pin.idx === assetState.mapSelectedIdx;
      const isHovered = pin.idx === assetState.mapHoverIdx;
      const r = isSelected ? 7.5 : (isHovered ? 6.5 : 5);

      if (isSelected || isHovered) {
        ctx.beginPath();
        ctx.arc(pin.x, pin.y, r + 6, 0, Math.PI * 2);
        ctx.fillStyle = color + "33";
        ctx.fill();
        ctx.strokeStyle = color;
        ctx.lineWidth = 1.5;
        ctx.stroke();
      }

      ctx.beginPath();
      if (pin.lm.r === "sky") {
        // Diamond marker for sky overlooks
        ctx.moveTo(pin.x, pin.y - r);
        ctx.lineTo(pin.x + r, pin.y);
        ctx.lineTo(pin.x, pin.y + r);
        ctx.lineTo(pin.x - r, pin.y);
        ctx.closePath();
      } else {
        ctx.arc(pin.x, pin.y, r, 0, Math.PI * 2);
      }
      ctx.fillStyle = color;
      ctx.fill();
      ctx.strokeStyle = "#060811";
      ctx.lineWidth = 1.5;
      ctx.stroke();

      if (isSelected || isHovered || assetState.mapZoom >= 1.8) {
        ctx.font = (isSelected ? "700 11px " : "500 10.5px ") + "Inter, Segoe UI, sans-serif";
        ctx.fillStyle = "#f8fafc";
        ctx.textAlign = "left";
        ctx.fillText(pin.lm.n, pin.x + r + 5, pin.y + 4);
      }
    });

    // Scale bar bottom-right
    const scaleMeters = 2000;
    const scalePx = scaleMeters * xf.scale;
    const sx = cssW - 22 - scalePx;
    const sy = cssH - 22;
    if (scalePx >= 24 && scalePx <= 220) {
      ctx.strokeStyle = "rgba(226, 232, 240, 0.8)";
      ctx.lineWidth = 2;
      ctx.beginPath();
      ctx.moveTo(sx, sy - 4);
      ctx.lineTo(sx, sy);
      ctx.lineTo(sx + scalePx, sy);
      ctx.lineTo(sx + scalePx, sy - 4);
      ctx.stroke();
      ctx.font = "10.5px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
      ctx.fillStyle = "rgba(226, 232, 240, 0.8)";
      ctx.textAlign = "center";
      ctx.fillText("2 km", sx + scalePx * 0.5, sy - 6);
    }

    // Compass rose (North indicator)
    const compX = cssW - 30;
    const compY = 74;
    ctx.strokeStyle = "rgba(148, 163, 184, 0.45)";
    ctx.lineWidth = 1;
    ctx.beginPath();
    ctx.arc(compX, compY, 14, 0, Math.PI * 2);
    ctx.stroke();
    ctx.fillStyle = "#00e5ff";
    ctx.font = "700 10px ui-monospace, monospace";
    ctx.textAlign = "center";
    ctx.fillText("N", compX, compY - 4);
    ctx.beginPath();
    ctx.moveTo(compX, compY + 1);
    ctx.lineTo(compX, compY + 10);
    ctx.strokeStyle = "#00e5ff";
    ctx.stroke();

    ctx.restore();
  }

  function renderMapInspector() {
    if (!els.mapInspector || !assetState.data) return;
    const lm = assetState.data.map.landmarks[assetState.mapSelectedIdx];
    if (!lm) {
      els.mapInspector.innerHTML = '<div class="map-inspector-empty">Select a landmark pin on the Leonida map to inspect &amp; copy teleport coordinates.</div>';
      return;
    }
    const regionObj = assetState.data.map.regions.find(function (r) { return r.id === lm.r; });
    const regionLabel = regionObj ? regionObj.label : lm.r;
    const color = REGION_COLORS[lm.r] || "#00e5ff";

    els.mapInspector.innerHTML =
      '<div class="map-inspector-head">' +
        "<div>" +
          "<h3>" + escapeHtml(lm.n) + "</h3>" +
          '<span class="sub-hint" style="color:' + color + '">' + escapeHtml(regionLabel) + " &middot; " + (lm.g ? "Ground Probe" : "Streamed Altitude") + "</span>" +
        "</div>" +
        '<span class="status-chip chip-info">' + escapeHtml(lm.tag) + "</span>" +
      "</div>" +
      '<p class="map-inspector-desc">' + escapeHtml(lm.desc) + "</p>" +
      '<div class="map-coord-box">' +
        '<div class="map-coord-cell"><span>X</span>' + escapeHtml(lm.x) + "</div>" +
        '<div class="map-coord-cell"><span>Y</span>' + escapeHtml(lm.y) + "</div>" +
        '<div class="map-coord-cell"><span>Z</span>' + escapeHtml(lm.z) + "</div>" +
      "</div>" +
      '<div class="copy-actions-group">' +
        '<button class="mini-copy mini-copy-accent" type="button" data-lm-copy="coords">Copy X, Y, Z</button>' +
        '<button class="mini-copy" type="button" data-lm-copy="cpp">Copy C++20 TP</button>' +
        '<button class="mini-copy mini-copy-pink" type="button" data-lm-copy="luau">Copy Luau TP</button>' +
      "</div>";
  }

  function renderMapLandmarkList() {
    if (!els.mapLandmarkList || !assetState.data) return;
    const visible = getVisibleLandmarks();
    if (els.mapVisibleCount) els.mapVisibleCount.textContent = String(visible.length);

    const parts = visible.map(function (entry) {
      const lm = entry.lm;
      const active = entry.idx === assetState.mapSelectedIdx;
      const color = REGION_COLORS[lm.r] || "#00e5ff";
      return (
        '<button class="landmark-item' + (active ? " active" : "") + '" type="button" data-lm-select="' + entry.idx + '">' +
          '<span class="landmark-item-title">' +
            '<span class="legend-dot" style="background:' + color + '"></span>' +
            "<span>" + escapeHtml(lm.n) + "</span>" +
          "</span>" +
          '<span class="landmark-item-coords">' + Math.round(lm.x) + ", " + Math.round(lm.y) + "</span>" +
        "</button>"
      );
    });
    els.mapLandmarkList.innerHTML = parts.join("");
  }

  function findHoveredPin(mx, my) {
    let best = null;
    let bestDist = 14;
    for (let i = 0; i < assetState.mapScreenPins.length; i++) {
      const p = assetState.mapScreenPins[i];
      const d = Math.hypot(mx - p.x, my - p.y);
      if (d <= bestDist) {
        bestDist = d;
        best = p;
      }
    }
    return best;
  }

  function initMapInteractions() {
    if (!els.mapCanvas) return;

    function getCanvasMousePos(ev) {
      const rect = els.mapCanvas.getBoundingClientRect();
      return {
        x: ev.clientX - rect.left,
        y: ev.clientY - rect.top,
        w: rect.width,
        h: rect.height,
      };
    }

    els.mapCanvas.addEventListener("mousemove", function (ev) {
      if (!assetState.data) return;
      const pos = getCanvasMousePos(ev);

      if (assetState.mapDragging) {
        const dx = ev.clientX - assetState.mapDragStartX;
        const dy = ev.clientY - assetState.mapDragStartY;
        if (Math.hypot(dx, dy) > 3) assetState.mapMovedDuringDrag = true;
        assetState.mapPanX = assetState.mapPanStartX + dx;
        assetState.mapPanY = assetState.mapPanStartY + dy;
        drawLeonidaMap();
        return;
      }

      const xf = getMapTransform(pos.w, pos.h);
      const world = xf.screenToWorld(pos.x, pos.y);
      if (els.mapCursorCoords) {
        els.mapCursorCoords.textContent = "Cursor: X " + world.x.toFixed(1) + ", Y " + world.y.toFixed(1);
      }

      const pin = findHoveredPin(pos.x, pos.y);
      const nextHover = pin ? pin.idx : -1;
      if (nextHover !== assetState.mapHoverIdx) {
        assetState.mapHoverIdx = nextHover;
        drawLeonidaMap();
      }

      if (pin && els.mapTooltip) {
        els.mapCanvas.style.cursor = "pointer";
        els.mapTooltip.innerHTML =
          "<strong>" + escapeHtml(pin.lm.n) + "</strong>" +
          "<code>" + pin.lm.x + ", " + pin.lm.y + ", " + pin.lm.z + "</code>" +
          '<div>Click to inspect &amp; copy TP</div>';
        els.mapTooltip.classList.remove("hidden");
        const tipX = Math.min(pos.w - 230, Math.max(12, pos.x + 14));
        const tipY = Math.max(12, pos.y - 54);
        els.mapTooltip.style.left = tipX + "px";
        els.mapTooltip.style.top = tipY + "px";
      } else {
        els.mapCanvas.style.cursor = "crosshair";
        if (els.mapTooltip) els.mapTooltip.classList.add("hidden");
      }
    });

    els.mapCanvas.addEventListener("mousedown", function (ev) {
      assetState.mapDragging = true;
      assetState.mapMovedDuringDrag = false;
      assetState.mapDragStartX = ev.clientX;
      assetState.mapDragStartY = ev.clientY;
      assetState.mapPanStartX = assetState.mapPanX;
      assetState.mapPanStartY = assetState.mapPanY;
    });

    window.addEventListener("mouseup", function () {
      assetState.mapDragging = false;
    });

    els.mapCanvas.addEventListener("mouseleave", function () {
      assetState.mapDragging = false;
      if (assetState.mapHoverIdx !== -1) {
        assetState.mapHoverIdx = -1;
        drawLeonidaMap();
      }
      if (els.mapTooltip) els.mapTooltip.classList.add("hidden");
    });

    els.mapCanvas.addEventListener("click", function (ev) {
      if (!assetState.data || assetState.mapMovedDuringDrag) return;
      const pos = getCanvasMousePos(ev);
      const pin = findHoveredPin(pos.x, pos.y);
      if (pin) {
        assetState.mapSelectedIdx = pin.idx;
        renderMapInspector();
        renderMapLandmarkList();
        drawLeonidaMap();
      }
    });

    els.mapCanvas.addEventListener("wheel", function (ev) {
      if (!assetState.data) return;
      ev.preventDefault();
      const factor = ev.deltaY < 0 ? 1.18 : 0.85;
      assetState.mapZoom = Math.min(6, Math.max(0.75, assetState.mapZoom * factor));
      drawLeonidaMap();
    }, { passive: false });

    if (els.mapZoomIn) {
      els.mapZoomIn.addEventListener("click", function () {
        assetState.mapZoom = Math.min(6, assetState.mapZoom * 1.25);
        drawLeonidaMap();
      });
    }
    if (els.mapZoomOut) {
      els.mapZoomOut.addEventListener("click", function () {
        assetState.mapZoom = Math.max(0.75, assetState.mapZoom * 0.8);
        drawLeonidaMap();
      });
    }
    if (els.mapZoomReset) {
      els.mapZoomReset.addEventListener("click", function () {
        assetState.mapZoom = 1;
        assetState.mapPanX = 0;
        assetState.mapPanY = 0;
        drawLeonidaMap();
      });
    }

    if (els.mapInspector) {
      els.mapInspector.addEventListener("click", function (ev) {
        const btn = ev.target.closest("[data-lm-copy]");
        if (!btn || !assetState.data) return;
        const lm = assetState.data.map.landmarks[assetState.mapSelectedIdx];
        if (!lm) return;
        const mode = btn.getAttribute("data-lm-copy");
        if (mode === "coords") {
          copyText(lm.x + ", " + lm.y + ", " + lm.z, lm.n + " coords");
        } else if (mode === "cpp") {
          copyText(buildLandmarkCppSnippet(lm), "C++20 teleport snippet");
        } else if (mode === "luau") {
          copyText(buildLandmarkLuauSnippet(lm), "Luau teleport snippet");
        }
      });
    }

    if (els.mapLandmarkList) {
      els.mapLandmarkList.addEventListener("click", function (ev) {
        const btn = ev.target.closest("[data-lm-select]");
        if (!btn) return;
        const idx = parseInt(btn.getAttribute("data-lm-select"), 10);
        if (!Number.isFinite(idx)) return;
        assetState.mapSelectedIdx = idx;
        renderMapInspector();
        renderMapLandmarkList();
        drawLeonidaMap();
      });
    }

    if (els.mapRegionPills) {
      els.mapRegionPills.addEventListener("click", function (ev) {
        const pill = ev.target.closest("[data-map-region]");
        if (!pill) return;
        assetState.mapRegion = pill.getAttribute("data-map-region") || "ALL";
        els.mapRegionPills.querySelectorAll(".filter-pill").forEach(function (p) {
          p.classList.toggle("active", p === pill);
        });
        const vis = getVisibleLandmarks();
        if (vis.length && !vis.some(function (x) { return x.idx === assetState.mapSelectedIdx; })) {
          assetState.mapSelectedIdx = vis[0].idx;
        }
        renderMapInspector();
        renderMapLandmarkList();
        drawLeonidaMap();
      });
    }

    window.addEventListener("resize", function () {
      if (assetState.data && assetState.activeTab === "map") {
        resizeLeonidaCanvas();
        drawLeonidaMap();
      }
    });
  }

  function initAssetsEvents() {
    let vehTimer = null;
    if (els.vehSearch) {
      els.vehSearch.addEventListener("input", function () {
        assetState.vehQuery = els.vehSearch.value;
        clearTimeout(vehTimer);
        vehTimer = setTimeout(function () { applyVehicleFilters(true); }, 40);
      });
    }
    if (els.vehCategory) {
      els.vehCategory.addEventListener("change", function () {
        assetState.vehCategory = els.vehCategory.value;
        applyVehicleFilters(true);
      });
    }
    if (els.vehVerifiedToggle) {
      els.vehVerifiedToggle.addEventListener("click", function () {
        assetState.vehVerifiedOnly = !assetState.vehVerifiedOnly;
        els.vehVerifiedToggle.classList.toggle("active", assetState.vehVerifiedOnly);
        els.vehVerifiedToggle.setAttribute("aria-pressed", assetState.vehVerifiedOnly ? "true" : "false");
        applyVehicleFilters(true);
      });
    }
    if (els.vehList) {
      els.vehList.addEventListener("click", function (ev) {
        const btn = ev.target.closest("[data-veh-copy]");
        if (!btn) return;
        const idx = parseInt(btn.getAttribute("data-veh-idx"), 10);
        const v = assetState.vehFiltered[idx];
        if (!v) return;
        const kind = btn.getAttribute("data-veh-copy");
        if (kind === "model") copyText(v.m, "model '" + v.m + "'");
        else if (kind === "hash") copyText(v.h, "MM3 hash " + v.h);
        else if (kind === "luau") copyText(buildVehicleLuauSnippet(v), "Luau spawn snippet");
        else if (kind === "cpp") copyText(buildVehicleCppSnippet(v), "C++20 spawn snippet");
      });
    }
    if (els.vehPaginationControls) {
      els.vehPaginationControls.addEventListener("click", function (ev) {
        const btn = ev.target.closest(".page-btn[data-page]");
        if (!btn || btn.disabled) return;
        const next = parseInt(btn.getAttribute("data-page"), 10);
        if (!Number.isFinite(next) || next < 1) return;
        assetState.vehPage = next;
        renderVehicleList();
        renderPager(els.vehPaginationInfo, els.vehPaginationControls, assetState.vehFiltered.length, assetState.vehPage, VEH_PAGE_SIZE);
      });
    }

    let weapTimer = null;
    if (els.weapSearch) {
      els.weapSearch.addEventListener("input", function () {
        assetState.weapQuery = els.weapSearch.value;
        clearTimeout(weapTimer);
        weapTimer = setTimeout(applyWeaponFilters, 40);
      });
    }
    if (els.weapCatPills) {
      els.weapCatPills.addEventListener("click", function (ev) {
        const pill = ev.target.closest("[data-weap-cat]");
        if (!pill) return;
        assetState.weapCategory = pill.getAttribute("data-weap-cat") || "ALL";
        els.weapCatPills.querySelectorAll(".filter-pill").forEach(function (p) {
          p.classList.toggle("active", p === pill);
        });
        applyWeaponFilters();
      });
    }
    if (els.weapList) {
      els.weapList.addEventListener("click", function (ev) {
        const btn = ev.target.closest("[data-weap-copy]");
        if (!btn) return;
        const idx = parseInt(btn.getAttribute("data-weap-idx"), 10);
        const w = assetState.weapFiltered[idx];
        if (!w) return;
        const kind = btn.getAttribute("data-weap-copy");
        if (kind === "key") copyText(w.k, w.n + " key " + w.k);
        else if (kind === "cpp") copyText(buildWeaponCppSnippet(w), "C++20 weapon snippet");
        else if (kind === "luau") copyText(buildWeaponLuauSnippet(w), "Luau weapon snippet");
      });
    }

    initMapInteractions();
  }

  /* ---------- ECS Component Explorer ---------- */

  function applyEcsFiltersAndRender(resetPage) {
    if (!ecsState.data) return;
    if (resetPage) ecsState.page = 1;

    const rawQ = ecsState.query.trim();
    const q = rawQ.toLowerCase();
    const tokens = q ? q.split(/\s+/).filter(Boolean) : [];

    const matched = [];
    for (let i = 0; i < ecsState.components.length; i++) {
      const c = ecsState.components[i];
      if (ecsState.domain !== "ALL" && c.domainName !== ecsState.domain) continue;
      if (ecsState.namedOnly && !c.kn) continue;
      if (ecsState.withFieldsOnly && c.fc <= 0) continue;

      if (tokens.length > 0) {
        let ok = true;
        for (let t = 0; t < tokens.length; t++) {
          if (!c.searchBlob.includes(tokens[t])) {
            ok = false;
            break;
          }
        }
        if (!ok) continue;
      }
      matched.push(c);
    }

    const mode = ecsState.sort;
    matched.sort(function (a, b) {
      if (mode === "fields") {
        return b.fc - a.fc || b.nc - a.nc || a.t.localeCompare(b.t);
      }
      if (mode === "named") {
        const an = a.kn ? 0 : 1;
        const bn = b.kn ? 0 : 1;
        if (an !== bn) return an - bn;
        return b.nc - a.nc || a.t.localeCompare(b.t);
      }
      if (mode === "id") {
        return a.d - b.d || a.id - b.id;
      }
      // default: most touching natives
      return b.nc - a.nc || b.fc - a.fc || a.t.localeCompare(b.t);
    });

    ecsState.filtered = matched;
    if (els.ecsClearSearch) els.ecsClearSearch.classList.toggle("hidden", rawQ.length === 0);

    if (els.ecsSummary) {
      els.ecsSummary.innerHTML =
        "<strong>" + formatNumber(matched.length) + "</strong> matching ECS components" +
        (ecsState.domain !== "ALL" ? " in <code>" + escapeHtml(ecsState.domain) + "</code>" : " across all 4 domains") +
        (rawQ ? " &middot; query: <code>" + escapeHtml(rawQ) + "</code>" : "");
    }

    renderEcsList();
    renderPager(els.ecsPaginationInfo, els.ecsPaginationControls, matched.length, ecsState.page, ECS_PAGE_SIZE);
  }

  function renderRvaChips(title, rvas) {
    if (!rvas || rvas.length === 0) return "";
    const chips = rvas.map(function (rva) {
      return '<button class="rva-chip" type="button" data-copy-raw="' + escapeHtml(rva) + '" data-copy-label="RVA ' + escapeHtml(rva) + '">' + escapeHtml(rva) + "</button>";
    }).join("");
    return (
      '<div class="rva-group-box">' +
        '<span class="meta-label">' + escapeHtml(title) + " (" + rvas.length + ")</span>" +
        '<div class="rva-chips">' + chips + "</div>" +
      "</div>"
    );
  }

  function renderEcsDetail(c) {
    const domMeta = ecsState.domains[c.d] || {};
    const notesHtml = c.nt
      ? '<div class="discovery-panel"><div class="abi-panel-head"><span class="abi-panel-title">' +
        escapeHtml(c.kn || c.t) + '</span><span class="status-chip chip-disc-high">IDENTIFIED CLASS</span></div>' +
        '<p class="abi-note">' + escapeHtml(c.nt) + "</p></div>"
      : "";

    const rvaBoxes = [
      renderRvaChips("Pointer Getter RVAs", c.g),
      renderRvaChips(c.domainName === "GlobalECS" ? "Event Dispatcher RVAs" : "Visitor Dispatcher RVAs", c.v),
      renderRvaChips("Pool Index Getter RVAs", c.pi),
      renderRvaChips("Backing Pool RVAs", c.bp),
    ].filter(Boolean).join("");

    let fieldsHtml = "";
    if (c.f && c.f.length > 0) {
      const rows = c.f.map(function (fld) {
        const path = fld[0];
        const ftype = fld[1];
        const acc = fld[2];
        const refs = fld[3];
        const mask = fld[4];
        const sampleNatives = fld[5] || [];
        const nativeBtns = sampleNatives.map(function (nm) {
          return '<button class="ecs-native-jump" type="button" data-jump-native-name="' + escapeHtml(nm) + '">' + escapeHtml(nm) + "</button>";
        }).join(" ");
        return (
          "<tr>" +
            '<td style="color:var(--accent-cyan);font-weight:600">' + escapeHtml(path) + "</td>" +
            "<td>" + escapeHtml(ftype) + "</td>" +
            "<td>" + escapeHtml(acc) + "</td>" +
            "<td>" + (mask ? escapeHtml(mask) : "&mdash;") + "</td>" +
            "<td>" + formatNumber(refs) + "</td>" +
            '<td><div class="ecs-native-pills">' + nativeBtns + "</div></td>" +
          "</tr>"
        );
      }).join("");

      fieldsHtml =
        "<div>" +
          '<h4 class="ecs-sub-heading">Observed Struct Field Offsets (Showing top ' + c.f.length + " of " + formatNumber(c.fc) + ")</h4>" +
          '<div class="ecs-fields-table-wrap">' +
            '<table class="ecs-fields-table">' +
              "<thead><tr><th>Offset / Path</th><th>Type</th><th>Access</th><th>Bitmask</th><th>Refs</th><th>Sample Touching Natives</th></tr></thead>" +
              "<tbody>" + rows + "</tbody>" +
            "</table>" +
          "</div>" +
        "</div>";
    }

    let nativesHtml = "";
    if (c.nv && c.nv.length > 0) {
      const expandedAll = ecsState.showAllNativesTag.has(c.t);
      const limit = expandedAll ? c.nv.length : 40;
      const shown = c.nv.slice(0, limit);
      const pills = shown.map(function (nm) {
        return '<button class="ecs-native-jump" type="button" data-jump-native-name="' + escapeHtml(nm) + '">' + escapeHtml(nm) + "</button>";
      }).join("");
      const moreBtn = (!expandedAll && c.nv.length > limit)
        ? '<button class="mini-copy mini-copy-accent" type="button" data-ecs-show-all="' + escapeHtml(c.t) + '">Show all ' + formatNumber(c.nv.length) + " natives</button>"
        : "";
      nativesHtml =
        "<div>" +
          '<div class="results-meta-row" style="margin-bottom:8px">' +
            '<h4 class="ecs-sub-heading" style="margin:0">Touching 1.0.2.1 Natives (' + formatNumber(c.nv.length) + ")</h4>" +
            moreBtn +
          "</div>" +
          '<div class="ecs-native-pills">' + pills + "</div>" +
        "</div>";
    }

    return (
      '<div class="ecs-detail">' +
        notesHtml +
        '<div class="detail-meta-grid">' +
          '<div class="meta-box"><span class="meta-label">Component Tag</span><div class="meta-val-row"><span class="meta-val">' + escapeHtml(c.t) + '</span><button class="mini-copy" type="button" data-copy-raw="' + escapeHtml(c.t) + '" data-copy-label="tag">Copy</button></div></div>' +
          '<div class="meta-box"><span class="meta-label">Component ID / Offset</span><div class="meta-val-row"><span class="meta-val">' + escapeHtml(c.hx) + " (dec " + c.id + ") &middot; " + escapeHtml(c.po) + "</span></div></div>" +
          '<div class="meta-box"><span class="meta-label">Domain Resolver / Base RVA</span><div class="meta-val-row"><span class="meta-val">' + escapeHtml(domMeta.resolver_rva || "—") + '</span><button class="mini-copy" type="button" data-copy-raw="' + escapeHtml(domMeta.resolver_rva || "") + '" data-copy-label="resolver RVA">Copy</button></div></div>' +
          '<div class="meta-box"><span class="meta-label">Domain RTTI / Tag</span><div class="meta-val-row"><span class="meta-val">' + escapeHtml(domMeta.rtti_hash || "—") + " &middot; " + escapeHtml(domMeta.domain_tag || "—") + "</span></div></div>" +
        "</div>" +
        (rvaBoxes ? '<div class="rva-groups-grid">' + rvaBoxes + "</div>" : "") +
        fieldsHtml +
        nativesHtml +
      "</div>"
    );
  }

  function renderEcsList() {
    if (!els.ecsList || !ecsState.data) return;
    const list = ecsState.filtered;
    if (list.length === 0) {
      els.ecsList.innerHTML =
        '<div class="empty-state"><h3>No matching ECS components</h3><p>Try searching by component ID (e.g. CVehicleECS_C12), known name, RVA, or touching native name.</p></div>';
      return;
    }

    const totalPages = Math.max(1, Math.ceil(list.length / ECS_PAGE_SIZE));
    if (ecsState.page > totalPages) ecsState.page = totalPages;
    const start = (ecsState.page - 1) * ECS_PAGE_SIZE;
    const end = Math.min(list.length, start + ECS_PAGE_SIZE);
    const rawQ = ecsState.query.trim();

    const parts = [];
    for (let i = start; i < end; i++) {
      const c = list[i];
      const expanded = ecsState.expandedTag === c.t;
      const domChip = ECS_DOMAIN_CHIP[c.domainName] || "chip-ok";
      const totalGetters = (c.g ? c.g.length : 0) + (c.v ? c.v.length : 0);

      parts.push(
        '<div class="ecs-item' + (expanded ? " expanded" : "") + '" role="listitem">' +
          '<button class="ecs-row" type="button" aria-expanded="' + (expanded ? "true" : "false") + '" data-ecs-toggle="' + escapeHtml(c.t) + '">' +
            '<span class="ecs-name-col">' +
              '<span class="chevron" aria-hidden="true">&#9656;</span>' +
              '<span class="ecs-tag-code">' + highlightMatch(c.t, rawQ) + "</span>" +
              (c.kn ? '<span class="ecs-known-name">' + highlightMatch(c.kn, rawQ) + "</span>" : "") +
            "</span>" +
            '<span><span class="status-chip ' + domChip + '">' + escapeHtml(c.domainName) + "</span></span>" +
            '<span class="mono-cell">' + escapeHtml(c.hx) + " &middot; " + escapeHtml(c.po) + "</span>" +
            '<span class="mono-cell rva">' + formatNumber(totalGetters) + "</span>" +
            '<span class="mono-cell">' + formatNumber(c.nc) + "</span>" +
            '<span class="mono-cell">' + formatNumber(c.fc) + "</span>" +
          "</button>" +
          (expanded ? renderEcsDetail(c) : "") +
        "</div>"
      );
    }

    els.ecsList.innerHTML = parts.join("");
  }

  function initEcsEvents() {
    let ecsTimer = null;
    if (els.ecsSearch) {
      els.ecsSearch.addEventListener("input", function () {
        ecsState.query = els.ecsSearch.value;
        clearTimeout(ecsTimer);
        ecsTimer = setTimeout(function () { applyEcsFiltersAndRender(true); }, 45);
      });
    }
    if (els.ecsClearSearch) {
      els.ecsClearSearch.addEventListener("click", function () {
        ecsState.query = "";
        if (els.ecsSearch) {
          els.ecsSearch.value = "";
          els.ecsSearch.focus();
        }
        applyEcsFiltersAndRender(true);
      });
    }
    if (els.ecsDomainPills) {
      els.ecsDomainPills.addEventListener("click", function (ev) {
        const pill = ev.target.closest(".filter-pill[data-ecs-domain]");
        if (!pill) return;
        ecsState.domain = pill.getAttribute("data-ecs-domain") || "ALL";
        els.ecsDomainPills.querySelectorAll(".filter-pill[data-ecs-domain]").forEach(function (p) {
          p.classList.toggle("active", p === pill);
        });
        applyEcsFiltersAndRender(true);
      });
    }
    if (els.ecsNamedToggle) {
      els.ecsNamedToggle.addEventListener("click", function () {
        ecsState.namedOnly = !ecsState.namedOnly;
        els.ecsNamedToggle.classList.toggle("active", ecsState.namedOnly);
        els.ecsNamedToggle.setAttribute("aria-pressed", ecsState.namedOnly ? "true" : "false");
        applyEcsFiltersAndRender(true);
      });
    }
    if (els.ecsFieldsToggle) {
      els.ecsFieldsToggle.addEventListener("click", function () {
        ecsState.withFieldsOnly = !ecsState.withFieldsOnly;
        els.ecsFieldsToggle.classList.toggle("active", ecsState.withFieldsOnly);
        els.ecsFieldsToggle.setAttribute("aria-pressed", ecsState.withFieldsOnly ? "true" : "false");
        applyEcsFiltersAndRender(true);
      });
    }
    if (els.ecsSort) {
      els.ecsSort.addEventListener("change", function () {
        ecsState.sort = els.ecsSort.value;
        applyEcsFiltersAndRender(true);
      });
    }
    if (els.ecsList) {
      els.ecsList.addEventListener("click", function (ev) {
        const copyRawBtn = ev.target.closest("[data-copy-raw]");
        if (copyRawBtn) {
          ev.stopPropagation();
          copyText(copyRawBtn.getAttribute("data-copy-raw"), copyRawBtn.getAttribute("data-copy-label"));
          return;
        }
        const jumpNatBtn = ev.target.closest("[data-jump-native-name]");
        if (jumpNatBtn) {
          ev.stopPropagation();
          const nm = jumpNatBtn.getAttribute("data-jump-native-name");
          const nat = state.byFullName.get(nm);
          if (nat) {
            jumpToNative(nat);
          } else {
            copyText(nm, "native name");
          }
          return;
        }
        const showAllBtn = ev.target.closest("[data-ecs-show-all]");
        if (showAllBtn) {
          ev.stopPropagation();
          ecsState.showAllNativesTag.add(showAllBtn.getAttribute("data-ecs-show-all"));
          renderEcsList();
          return;
        }
        const toggleBtn = ev.target.closest("[data-ecs-toggle]");
        if (toggleBtn) {
          const tag = toggleBtn.getAttribute("data-ecs-toggle");
          ecsState.expandedTag = ecsState.expandedTag === tag ? null : tag;
          renderEcsList();
        }
      });
    }
    if (els.ecsPaginationControls) {
      els.ecsPaginationControls.addEventListener("click", function (ev) {
        const btn = ev.target.closest(".page-btn[data-page]");
        if (!btn || btn.disabled) return;
        const next = parseInt(btn.getAttribute("data-page"), 10);
        if (!Number.isFinite(next) || next < 1) return;
        ecsState.page = next;
        renderEcsList();
        renderPager(els.ecsPaginationInfo, els.ecsPaginationControls, ecsState.filtered.length, ecsState.page, ECS_PAGE_SIZE);
      });
    }
  }

  /* ---------- Native Browser Event Wiring ---------- */

  function initBrowserEvents() {
    let searchTimer = null;

    if (els.nativeSearch) {
      els.nativeSearch.addEventListener("input", function () {
        state.query = els.nativeSearch.value;
        clearTimeout(searchTimer);
        searchTimer = setTimeout(function () {
          applyFiltersAndRender(true);
        }, 45);
      });
    }

    if (els.clearSearch) {
      els.clearSearch.addEventListener("click", function () {
        state.query = "";
        if (els.nativeSearch) {
          els.nativeSearch.value = "";
          els.nativeSearch.focus();
        }
        applyFiltersAndRender(true);
      });
    }

    if (els.nsSearch) {
      els.nsSearch.addEventListener("input", function () {
        state.nsQuery = els.nsSearch.value;
        renderNamespaceSidebar();
      });
    }

    if (els.nsList) {
      els.nsList.addEventListener("click", function (ev) {
        const btn = ev.target.closest(".ns-item[data-ns]");
        if (!btn) return;
        const ns = btn.getAttribute("data-ns");
        if (!ns || ns === state.selectedNs) return;
        state.selectedNs = ns;
        renderNamespaceSidebar();
        updatePillCounts();
        applyFiltersAndRender(true);
        if (els.nsSidebar) els.nsSidebar.classList.remove("open");
      });
    }

    if (els.toggleNsDrawer && els.nsSidebar) {
      els.toggleNsDrawer.addEventListener("click", function () {
        els.nsSidebar.classList.toggle("open");
      });
    }

    if (els.filterPills) {
      els.filterPills.addEventListener("click", function (ev) {
        const pill = ev.target.closest(".filter-pill[data-filter]");
        if (!pill) return;
        const nextFilter = pill.getAttribute("data-filter");
        if (!nextFilter) return;
        state.filter = nextFilter;
        els.filterPills.querySelectorAll(".filter-pill").forEach(function (p) {
          p.classList.toggle("active", p === pill);
        });
        applyFiltersAndRender(true);
      });
    }

    if (els.sortSelect) {
      els.sortSelect.addEventListener("change", function () {
        state.sort = els.sortSelect.value;
        applyFiltersAndRender(true);
      });
    }

    if (els.resetFilters) {
      els.resetFilters.addEventListener("click", resetAllFilters);
    }

    if (els.copyFilterLink) {
      els.copyFilterLink.addEventListener("click", function () {
        copyText(buildCurrentPermalink(null), "filter permalink");
      });
    }

    if (els.nativeList) {
      els.nativeList.addEventListener("click", function (ev) {
        const copyRawBtn = ev.target.closest("[data-copy-raw]");
        if (copyRawBtn) {
          ev.stopPropagation();
          copyText(copyRawBtn.getAttribute("data-copy-raw"), copyRawBtn.getAttribute("data-copy-label"));
          return;
        }

        const copySnipBtn = ev.target.closest("[data-copy-snippet]");
        if (copySnipBtn) {
          ev.stopPropagation();
          const kind = copySnipBtn.getAttribute("data-copy-snippet");
          const h = copySnipBtn.getAttribute("data-native-hash");
          const item = state.byHash.get(normalizeHashKey(h));
          if (item) {
            const text = kind === "cpp" ? buildCppSnippet(item) : buildLuauSnippet(item);
            copyText(text, kind === "cpp" ? "C++20 snippet" : "Luau snippet");
          }
          return;
        }

        const copyPermBtn = ev.target.closest("[data-copy-permalink]");
        if (copyPermBtn) {
          ev.stopPropagation();
          copyText(buildCurrentPermalink(copyPermBtn.getAttribute("data-copy-permalink")), "native link");
          return;
        }

        const jumpBtn = ev.target.closest("[data-jump-name]");
        if (jumpBtn) {
          ev.stopPropagation();
          const peer = state.byFullName.get(jumpBtn.getAttribute("data-jump-name"));
          if (peer) jumpToNative(peer);
          return;
        }

        const jumpEcsBtn = ev.target.closest("[data-jump-ecs]");
        if (jumpEcsBtn) {
          ev.stopPropagation();
          jumpToEcsComponent(jumpEcsBtn.getAttribute("data-jump-ecs"));
          return;
        }

        const jumpWsBtn = ev.target.closest("[data-jump-ws-tab]");
        if (jumpWsBtn) {
          ev.stopPropagation();
          jumpToWorldSystemsTab(jumpWsBtn.getAttribute("data-jump-ws-tab"));
          return;
        }

        const toggleBtn = ev.target.closest("[data-toggle-hash]");
        if (toggleBtn) {
          const hash = toggleBtn.getAttribute("data-toggle-hash");
          state.expandedHash = state.expandedHash === hash ? null : hash;
          renderNativeList();
        }
      });
    }

    if (els.paginationControls) {
      els.paginationControls.addEventListener("click", function (ev) {
        const btn = ev.target.closest(".page-btn[data-page]");
        if (!btn || btn.disabled) return;
        const nextPage = parseInt(btn.getAttribute("data-page"), 10);
        if (!Number.isFinite(nextPage) || nextPage < 1) return;
        state.page = nextPage;
        renderNativeList();
        renderPager(els.paginationInfo, els.paginationControls, state.filtered.length, state.page, PAGE_SIZE);
        const shell = document.getElementById("browser-shell");
        if (shell) shell.scrollIntoView({ behavior: "smooth", block: "start" });
      });
    }

    document.addEventListener("keydown", function (ev) {
      const tag = document.activeElement ? document.activeElement.tagName : "";
      const typing = tag === "INPUT" || tag === "TEXTAREA" || tag === "SELECT";
      if (ev.key === "/" && !typing && !ev.ctrlKey && !ev.metaKey && !ev.altKey) {
        ev.preventDefault();
        if (els.nativeSearch) {
          els.nativeSearch.focus();
          els.nativeSearch.select();
          const section = document.getElementById("natives");
          if (section) section.scrollIntoView({ behavior: "smooth", block: "start" });
        }
      } else if (ev.key === "Escape" && document.activeElement === els.nativeSearch && els.nativeSearch.value) {
        state.query = "";
        els.nativeSearch.value = "";
        applyFiltersAndRender(true);
      }
    });

    window.addEventListener("hashchange", applyHashFromUrl);
  }

  /* ---------- Async Data Boot ---------- */

  async function loadNativeIndex() {
    try {
      const resp = await fetch("data/natives-index.json", { cache: "default" });
      if (!resp.ok) throw new Error("HTTP " + resp.status);
      const data = await resp.json();
      state.data = data;
      state.namespaces = data.namespaces || [];
      state.severities = data.severities || [];
      state.categories = data.categories || [];
      state.proofChannels = data.proof_channels || [];
      if (data.image_base) {
        try {
          state.imageBase = BigInt(data.image_base);
        } catch (_e) {
          state.imageBase = 0x140000000n;
        }
      }

      const stats = data.stats || {};
      if (els.statTotal && stats.total) els.statTotal.textContent = formatNumber(stats.total);
      if (els.statNamespaces && stats.namespaces) els.statNamespaces.textContent = formatNumber(stats.namespaces);
      if (els.statDiscovered && stats.discovered_total) els.statDiscovered.textContent = formatNumber(stats.discovered_total);
      if (els.statPatches && stats.abi_patches) els.statPatches.textContent = formatNumber(stats.abi_patches);
      if (els.statHazards && stats.crash_hazards) els.statHazards.textContent = formatNumber(stats.crash_hazards);
      if (els.statNoops && stats.noops) els.statNoops.textContent = formatNumber(stats.noops);

      const nsNames = state.namespaces.map(function (x) { return x.n; });
      const raw = data.natives || [];
      const hydrated = new Array(raw.length);

      for (let i = 0; i < raw.length; i++) {
        const entry = raw[i];
        const ns = nsNames[entry.i] || "UNKNOWN";
        const sym = entry.s;
        const fullName = ns + "::" + sym;
        const h = entry.h;
        const r = entry.r;
        const rvaNum = parseInt(r, 16) || 0;
        const p = entry.p || null;
        const d = entry.d || null;
        const w = entry.w || null;

        let severityRank = 99;
        if (entry.f & FLAG_CRASH_HAZARD) {
          severityRank = 0;
        } else if (p && p.sv >= 0) {
          const sevKey = state.severities[p.sv];
          severityRank = SEVERITY_META[sevKey] ? SEVERITY_META[sevKey].rank + 1 : 5;
        } else if (entry.f & FLAG_IMPL_ALIAS) {
          severityRank = 6;
        }

        let discRank = 9;
        if (d) {
          if (d.v === "contradicts") discRank = 0;
          else if (d.c === "HIGH") discRank = 1;
          else discRank = 2;
        }

        let patchBlob = "";
        if (p) {
          const catNames = (p.ct || []).map(function (ci) { return state.categories[ci] || ""; }).join(" ");
          patchBlob = [p.nt || "", p.xs || "", p.us || "", catNames, p.uc || ""].join(" ").toLowerCase();
        }

        let discBlob = "";
        if (d) {
          const chNames = (d.ch || []).map(function (ci) { return state.proofChannels[ci] || ""; }).join(" ");
          discBlob = [
            d.p || "",
            d.pn || "",
            d.on || "",
            d.c || "",
            d.v || "",
            d.as || "",
            chNames,
            (d.ev || []).join(" "),
            (d.ec || []).join(" "),
            d.nt || "",
          ].join(" ").toLowerCase();
        }

        let deepBlob = "";
        if (w) {
          deepBlob = [w.l || "", w.k || "", w.nt || "", w.ag || "", w.rt || "", w.ir || "", w.tab || ""].join(" ").toLowerCase();
        }

        const item = {
          idx: i,
          ns: ns,
          sym: sym,
          fullName: fullName,
          fullLower: fullName.toLowerCase(),
          symLower: sym.toLowerCase(),
          h: h,
          hashLower: h.toLowerCase(),
          hashBare: h.slice(2).toLowerCase(),
          r: r,
          rvaLower: r.toLowerCase(),
          rvaBare: r.slice(2).toLowerCase(),
          rvaNum: rvaNum,
          f: entry.f,
          p: p,
          a: entry.a || null,
          d: d,
          w: w,
          severityRank: severityRank,
          discRank: discRank,
          patchBlob: patchBlob,
          discBlob: discBlob,
          deepBlob: deepBlob,
          searchBlob: (fullName + " " + h + " " + r + " " + patchBlob + " " + discBlob + " " + deepBlob).toLowerCase(),
        };

        hydrated[i] = item;
        state.byHash.set(normalizeHashKey(h), item);
        state.byFullName.set(fullName, item);
      }

      state.natives = hydrated;
      renderNamespaceSidebar();
      updatePillCounts();
      applyFiltersAndRender(true);
      applyHashFromUrl();
    } catch (err) {
      if (els.nativeList) {
        els.nativeList.innerHTML =
          '<div class="empty-state">' +
            "<h3>Failed to load 1.0.2.1 native database</h3>" +
            "<p>Could not fetch <code>data/natives-index.json</code> (" + escapeHtml(err.message) + "). If opening locally via <code>file://</code>, serve <code>site/</code> with <code>python -m http.server -d site</code>.</p>" +
          "</div>";
      }
      if (els.resultsSummary) {
        els.resultsSummary.textContent = "Unable to load native index.";
      }
    }
  }

  async function loadAssetsIndex() {
    try {
      const resp = await fetch("data/assets-index.json", { cache: "default" });
      if (!resp.ok) throw new Error("HTTP " + resp.status);
      const data = await resp.json();
      assetState.data = data;

      const s = data.stats || {};
      if (els.statVehicles && s.vehicles) els.statVehicles.textContent = formatNumber(s.vehicles);
      if (els.statWeapons && s.weapons) els.statWeapons.textContent = formatNumber(s.weapons);
      if (els.statVehVerified && s.vehicles_binary_verified) els.statVehVerified.textContent = formatNumber(s.vehicles_binary_verified);
      if (els.statLandmarks && s.landmarks) els.statLandmarks.textContent = formatNumber(s.landmarks);
      if (els.badgeVehCount && s.vehicles) els.badgeVehCount.textContent = formatNumber(s.vehicles);
      if (els.badgeWeapCount && s.weapons) els.badgeWeapCount.textContent = formatNumber(s.weapons);
      if (els.badgeMapCount && s.landmarks) els.badgeMapCount.textContent = formatNumber(s.landmarks);
      if (els.vehVerifiedCount && s.vehicles_binary_verified) els.vehVerifiedCount.textContent = formatNumber(s.vehicles_binary_verified);

      // Populate vehicle class select
      if (els.vehCategory && data.vehicles && data.vehicles.categories) {
        const opts = ['<option value="ALL">All ' + data.vehicles.categories.length + " Classes (" + s.vehicles + ")</option>"];
        data.vehicles.categories.forEach(function (cat, idx) {
          opts.push('<option value="' + idx + '">' + escapeHtml(cat.label) + " (" + cat.count + ")</option>");
        });
        els.vehCategory.innerHTML = opts.join("");
      }

      // Populate weapon category pills
      if (els.weapCatPills && data.weapons && data.weapons.categories) {
        const pills = [
          '<button class="filter-pill active" data-weap-cat="ALL" type="button">All <span class="pill-count">' + s.weapons + "</span></button>",
        ];
        data.weapons.categories.forEach(function (cat, idx) {
          pills.push(
            '<button class="filter-pill" data-weap-cat="' + idx + '" type="button">' +
            escapeHtml(cat.label) + ' <span class="pill-count">' + cat.count + "</span></button>"
          );
        });
        els.weapCatPills.innerHTML = pills.join("");
      }

      // Populate map region pills
      if (els.mapRegionPills && data.map && data.map.regions) {
        const pills = [
          '<button class="filter-pill active" data-map-region="ALL" type="button">All Regions <span class="pill-count">' + s.landmarks + "</span></button>",
        ];
        data.map.regions.forEach(function (reg) {
          pills.push(
            '<button class="filter-pill" data-map-region="' + escapeHtml(reg.id) + '" type="button">' +
            escapeHtml(reg.label) + ' <span class="pill-count">' + reg.count + "</span></button>"
          );
        });
        els.mapRegionPills.innerHTML = pills.join("");
      }

      applyVehicleFilters(true);
      applyWeaponFilters();
      renderMapInspector();
      renderMapLandmarkList();
      if (assetState.activeTab === "map") {
        resizeLeonidaCanvas();
        drawLeonidaMap();
      }
    } catch (err) {
      if (els.vehList) {
        els.vehList.innerHTML = '<div class="empty-state"><h3>Failed to load assets index</h3><p>' + escapeHtml(err.message) + "</p></div>";
      }
    }
  }

  async function loadEcsIndex() {
    try {
      const resp = await fetch("data/ecs-index.json", { cache: "default" });
      if (!resp.ok) throw new Error("HTTP " + resp.status);
      const data = await resp.json();
      ecsState.data = data;
      ecsState.domains = data.domains || [];

      const sum = data.summary || {};
      if (els.statEcsTotal && sum.total_components) els.statEcsTotal.textContent = formatNumber(sum.total_components);
      if (els.statEcsFixed && sum.fixed_domain_unique) els.statEcsFixed.textContent = formatNumber(sum.fixed_domain_unique);
      if (els.statEcsGlobal && sum.global_polymorphic_unique) els.statEcsGlobal.textContent = formatNumber(sum.global_polymorphic_unique);
      if (els.ecsNamedCount) els.ecsNamedCount.textContent = formatNumber(sum.named_components || 0);
      if (els.ecsFieldsCount) els.ecsFieldsCount.textContent = formatNumber(sum.with_fields || 0);

      document.querySelectorAll("[data-ecs-count]").forEach(function (el) {
        const key = el.getAttribute("data-ecs-count");
        if (key === "ALL") {
          el.textContent = formatNumber(sum.total_components || 0);
        } else {
          const dom = ecsState.domains.find(function (d) { return d.name === key; });
          if (dom) el.textContent = formatNumber(dom.count || 0);
        }
      });

      const rawComps = data.components || [];
      const hydrated = new Array(rawComps.length);
      for (let i = 0; i < rawComps.length; i++) {
        const c = rawComps[i];
        const domName = ecsState.domains[c.d] ? ecsState.domains[c.d].name : "ECS";
        const fieldOffsets = (c.f || []).map(function (f) { return f[0]; }).join(" ");
        const blob = [
          c.t,
          domName,
          c.hx,
          c.po,
          c.kn || "",
          c.nt || "",
          (c.g || []).join(" "),
          (c.v || []).join(" "),
          (c.nv || []).join(" "),
          fieldOffsets,
        ].join(" ").toLowerCase();

        const item = Object.assign({}, c, {
          domainName: domName,
          searchBlob: blob,
        });
        hydrated[i] = item;
        ecsState.byTag.set(c.t, item);
      }

      ecsState.components = hydrated;
      applyEcsFiltersAndRender(true);
    } catch (err) {
      if (els.ecsList) {
        els.ecsList.innerHTML = '<div class="empty-state"><h3>Failed to load ECS index</h3><p>' + escapeHtml(err.message) + "</p></div>";
      }
    }
  }

  /* ---------- 1.0.2.1 World & Systems Explorer ---------- */

  function renderWsWarnBadge(warnCode, rawStatus) {
    const st = String(rawStatus || "live");
    if (warnCode === "crash_trap") {
      return '<span class="status-chip chip-hazard">CRASH / ABI TRAP</span>';
    }
    if (warnCode === "dead_stub") {
      return '<span class="status-chip chip-noop">DEAD / NOOP STUB</span>';
    }
    if (warnCode === "misnamed_or_event") {
      return '<span class="status-chip chip-contradict">MISNAMED / EVENT ONLY</span>';
    }
    if (warnCode === "thread_trap") {
      return '<span class="status-chip chip-high">SCRTHREAD ONLY</span>';
    }
    if (warnCode === "abi_note") {
      return '<span class="status-chip chip-info">ABI NOTE</span>';
    }
    if (warnCode === "hash_width") {
      return '<span class="status-chip chip-ped">HASH WIDTH RULE</span>';
    }
    if (st === "live" || st === "WORKING_SYNC_SWAP") {
      return '<span class="status-chip chip-disc-high">LIVE</span>';
    }
    return '<span class="status-chip chip-ok">' + escapeHtml(st) + "</span>";
  }

  function renderWsEnumStatusBadge(st) {
    if (st === "DUAL_HASH_VERIFIED") {
      return '<span class="status-chip chip-disc-high">DUAL VERIFIED</span>';
    }
    if (st === "CS_HASH_VERIFIED") {
      return '<span class="status-chip chip-disc-med">CS VERIFIED</span>';
    }
    return '<span class="status-chip chip-medium">HASH ONLY</span>';
  }

  function renderWsNativeRow(nat, query) {
    const badge = renderWsWarnBadge(nat.w, nat.st);
    let unitHtml = "";
    if (nat.u) {
      const uUp = String(nat.u).toUpperCase();
      const cls = uUp.includes("RADIANS") ? "ws-unit-rad" : "ws-unit-deg";
      unitHtml = '<span class="ws-unit-tag ' + cls + '">' + escapeHtml(nat.u) + "</span>";
    }
    const notesParts = [];
    if (nat.ag) notesParts.push("Args: " + nat.ag);
    if (nat.nt) notesParts.push(nat.nt);
    if (nat.ts) notesParts.push("Thread: " + nat.ts);
    const noteText = notesParts.join(" · ");

    return (
      '<div class="asset-row ws-native-cols">' +
        '<div class="ws-cell-stack">' +
          '<button class="ws-jump-btn" type="button" data-jump-native-hash="' + escapeHtml(nat.h) + '" data-jump-native-name="' + escapeHtml(nat.n) + '" title="Open in Native DB browser">' +
            highlightMatch(nat.n, query) +
          "</button>" +
          '<span class="ws-cell-sub"><code>stub ' + escapeHtml(nat.sr) + "</code> &middot; <code>impl " + escapeHtml(nat.ir) + "</code> &middot; ret <code>" + escapeHtml(nat.rt || "void") + "</code></span>" +
        "</div>" +
        '<div class="native-badges">' + badge + unitHtml + "</div>" +
        '<div class="mono-cell">' + escapeHtml(nat.h) + "</div>" +
        '<div class="ws-cell-sub">' + escapeHtml(noteText || "Verified 1.0.2.1 handler") + "</div>" +
        '<div class="copy-actions-group">' +
          '<button class="mini-copy mini-copy-accent" type="button" data-copy-raw="' + escapeHtml(nat.h) + '" data-copy-label="native hash">Hash</button>' +
          '<button class="mini-copy" type="button" data-copy-raw="' + escapeHtml(nat.n) + '" data-copy-label="native name">Name</button>' +
        "</div>" +
      "</div>"
    );
  }

  function renderWorldExplosionsAudio() {
    if (!wsState.data || !els.wsEaList) return;
    const ea = wsState.data.explosions_audio;
    const view = wsState.eaView;
    const rawQ = wsState.eaQuery.trim();
    const q = rawQ.toLowerCase();
    const verifiedOnly = wsState.eaVerifiedOnly;

    if (els.wsEaCallouts) {
      if (view === "explosions") {
        els.wsEaCallouts.innerHTML =
          '<div class="ws-callout callout-warn">' +
            '<div class="ws-callout-head"><span class="ws-callout-title">GTA V &rarr; 1.0.2.1 Renumbering Warning</span><span class="status-chip chip-high">RDR2 FORK</span></div>' +
            "<p>" + escapeHtml(ea.explosions.migration_warning) + "</p>" +
          "</div>" +
          '<div class="ws-callout">' +
            '<div class="ws-callout-head"><span class="ws-callout-title">Binary Bounds Proof (IDs ' + ea.explosions.valid_range[0] + ".." + ea.explosions.valid_range[1] + ')</span><span class="status-chip chip-info">parEnum @ ' + escapeHtml(ea.explosions.par_enum_rva) + "</span></div>" +
            "<p><code>" + escapeHtml(ea.explosions.bounds_proof) + "</code></p>" +
          "</div>";
      } else if (view === "radio") {
        const stationHtml = (ea.radio.stations || []).map(function (s) {
          return "<code>" + escapeHtml(s.n) + "</code> (" + escapeHtml(s.h) + ")";
        }).join(" &middot; ");
        els.wsEaCallouts.innerHTML =
          '<div class="ws-callout callout-warn">' +
            '<div class="ws-callout-head"><span class="ws-callout-title">String-Based Radio Natives Removed</span><span class="status-chip chip-high">HASH-DRIVEN AUDIO</span></div>' +
            "<p>" + escapeHtml(ea.radio.arch) + "</p>" +
          "</div>" +
          '<div class="ws-callout">' +
            '<div class="ws-callout-head"><span class="ws-callout-title">Runtime Station Enumeration</span><span class="status-chip chip-info">RadioGenre @ ' + escapeHtml(ea.radio.genre_enum_rva) + "</span></div>" +
            "<p>" + escapeHtml(ea.radio.enum_recipe) + (stationHtml ? "<br>Verified IDs: " + stationHtml : "") + "</p>" +
          "</div>";
      } else {
        els.wsEaCallouts.innerHTML =
          '<div class="ws-callout callout-warn">' +
            '<div class="ws-callout-head"><span class="ws-callout-title">1.0.2.1 Inventory &amp; Weapon Enum Architecture</span><span class="status-chip chip-info">JOAAT32 ENUMS</span></div>' +
            "<p>" + escapeHtml(ea.weapons.arch) + "</p>" +
          "</div>" +
          '<div class="ws-callout">' +
            '<div class="ws-callout-head"><span class="ws-callout-title">Runtime Enumeration Recipes</span><span class="status-chip chip-disc-high">BINARY VERIFIED</span></div>' +
            "<p>" + escapeHtml((ea.weapons.recipes && ea.weapons.recipes.components_for_weapon) || "") + "</p>" +
          "</div>";
      }
    }

    if (view === "natives") {
      const allNats = [].concat(ea.explosions.natives || [], ea.radio.natives || [], ea.weapons.natives || []);
      const filtered = allNats.filter(function (n) {
        if (!q) return true;
        return (n.n + " " + n.h + " " + n.g + " " + (n.nt || "") + " " + (n.rt || "")).toLowerCase().includes(q);
      });
      if (els.wsEaHead) {
        els.wsEaHead.className = "asset-table-head ws-native-cols";
        els.wsEaHead.innerHTML = "<span>Native Symbol</span><span>Status / ABI</span><span>64-bit Hash</span><span>ABI Notes &amp; Return</span><span>1-Click Copy</span>";
      }
      if (els.wsEaSummary) {
        els.wsEaSummary.innerHTML = "Showing <strong>" + formatNumber(filtered.length) + "</strong> of <strong>" + formatNumber(allNats.length) + "</strong> Explosion, Radio &amp; Weapon audited natives";
      }
      if (els.wsEaHint) {
        els.wsEaHint.innerHTML = "Click any native symbol to open its full C++20/Luau snippet in the Native DB";
      }
      if (!filtered.length) {
        els.wsEaList.innerHTML = '<div class="empty-state"><h3>No matching audited natives</h3><p>Try clearing the search query.</p></div>';
        return;
      }
      els.wsEaList.innerHTML = filtered.map(function (n) { return renderWsNativeRow(n, rawQ); }).join("");
      return;
    }

    if (els.wsEaHead) {
      els.wsEaHead.className = "asset-table-head ws-ea-cols";
      els.wsEaHead.innerHTML = "<span>ID / Value</span><span>Enum Symbol</span><span>Verification</span><span>JOAAT32 Hash(es)</span><span>1-Click Copy</span>";
    }

    let rows = [];
    let totalCount = 0;
    let label = "";

    if (view === "explosions") {
      label = "eExplosionTag";
      const src = ea.explosions.tags || [];
      totalCount = src.length;
      rows = src.filter(function (t) {
        if (verifiedOnly && !t.n) return false;
        if (!q) return true;
        return (String(t.id) + " " + (t.n || "") + " " + t.hl + " " + t.hc + " " + t.st).toLowerCase().includes(q);
      }).map(function (t) {
        const nameHtml = t.n
          ? '<span class="native-sym">' + highlightMatch(t.n, rawQ) + "</span>"
          : '<span class="ws-uncracked">(hash-only entry #' + t.id + ")</span>";
        return (
          '<div class="asset-row ws-ea-cols">' +
            '<div class="mono-cell"><strong>' + t.id + "</strong></div>" +
            '<div class="ws-cell-stack">' + nameHtml + '<span class="ws-cell-sub"><code>parEnum ' + escapeHtml(t.er) + "</code></span></div>" +
            "<div>" + renderWsEnumStatusBadge(t.st) + "</div>" +
            '<div class="ws-hash-pair">' +
              '<span><em class="ws-hash-tag">lo</em> ' + escapeHtml(t.hl) + "</span>" +
              '<span><em class="ws-hash-tag">cs</em> ' + escapeHtml(t.hc) + "</span>" +
            "</div>" +
            '<div class="copy-actions-group">' +
              '<button class="mini-copy mini-copy-accent" type="button" data-copy-raw="' + escapeHtml(t.hl) + '" data-copy-label="JOAAT32 lower hash">Hash</button>' +
              (t.n ? '<button class="mini-copy" type="button" data-copy-raw="' + escapeHtml(t.n) + '" data-copy-label="enum name">Name</button>' : '<button class="mini-copy" type="button" data-copy-raw="' + escapeHtml(t.hc) + '" data-copy-label="case-sensitive hash">CS</button>') +
            "</div>" +
          "</div>"
        );
      });
      if (els.wsEaHint) {
        els.wsEaHint.innerHTML = "69 binary entries (59 dual-hash verified, 10 hash-only) &middot; valid IDs <code>-1..67</code>";
      }
    } else if (view === "radio") {
      label = "RadioGenre";
      const src = ea.radio.genres || [];
      totalCount = src.length;
      rows = src.filter(function (g) {
        if (verifiedOnly && !g.n) return false;
        if (!q) return true;
        return (String(g.i) + " " + (g.n || "") + " " + g.hl + " " + g.hc + " " + g.st).toLowerCase().includes(q);
      }).map(function (g) {
        const nameHtml = g.n
          ? '<span class="native-sym">' + highlightMatch(g.n, rawQ) + "</span>"
          : '<span class="ws-uncracked">(hash-only genre #' + g.i + ")</span>";
        return (
          '<div class="asset-row ws-ea-cols">' +
            '<div class="mono-cell"><strong>' + g.i + "</strong></div>" +
            '<div class="ws-cell-stack">' + nameHtml + "</div>" +
            "<div>" + renderWsEnumStatusBadge(g.st) + "</div>" +
            '<div class="ws-hash-pair">' +
              '<span><em class="ws-hash-tag">lo</em> ' + escapeHtml(g.hl) + "</span>" +
              '<span><em class="ws-hash-tag">cs</em> ' + escapeHtml(g.hc) + "</span>" +
            "</div>" +
            '<div class="copy-actions-group">' +
              '<button class="mini-copy mini-copy-accent" type="button" data-copy-raw="' + escapeHtml(g.hl) + '" data-copy-label="RadioGenre hash">Hash</button>' +
              (g.n ? '<button class="mini-copy" type="button" data-copy-raw="' + escapeHtml(g.n) + '" data-copy-label="genre name">Name</button>' : '<button class="mini-copy" type="button" data-copy-raw="' + escapeHtml(g.hc) + '" data-copy-label="CS hash">CS</button>') +
            "</div>" +
          "</div>"
        );
      });
      if (els.wsEaHint) {
        els.wsEaHint.innerHTML = "79 RadioGenre entries (51 dual-hash verified, 28 hash-only) &middot; table <code>" + escapeHtml(ea.radio.genre_enum_rva) + "</code>";
      }
    } else {
      label = view;
      const enumObj = (ea.weapons.enums && ea.weapons.enums[view]) || { entries: [], rva: "0x0" };
      const src = enumObj.entries || [];
      totalCount = src.length;
      rows = src.filter(function (e) {
        if (verifiedOnly && !e.n) return false;
        if (!q) return true;
        return (String(e.v) + " " + String(e.i) + " " + (e.n || "") + " " + e.hc + " " + e.st).toLowerCase().includes(q);
      }).map(function (e) {
        const nameHtml = e.n
          ? '<span class="native-sym">' + highlightMatch(e.n, rawQ) + "</span>"
          : '<span class="ws-uncracked">(hash-only value ' + e.v + ")</span>";
        return (
          '<div class="asset-row ws-ea-cols">' +
            '<div class="mono-cell"><strong>' + e.v + "</strong></div>" +
            '<div class="ws-cell-stack">' + nameHtml + '<span class="ws-cell-sub">index ' + e.i + "</span></div>" +
            "<div>" + renderWsEnumStatusBadge(e.st) + "</div>" +
            '<div class="ws-hash-pair"><span><em class="ws-hash-tag">cs</em> ' + escapeHtml(e.hc) + "</span></div>" +
            '<div class="copy-actions-group">' +
              '<button class="mini-copy mini-copy-accent" type="button" data-copy-raw="' + escapeHtml(e.hc) + '" data-copy-label="JOAAT32 CS hash">Hash</button>' +
              (e.n ? '<button class="mini-copy" type="button" data-copy-raw="' + escapeHtml(e.n) + '" data-copy-label="enum symbol">Name</button>' : "") +
            "</div>" +
          "</div>"
        );
      });
      if (els.wsEaHint) {
        els.wsEaHint.innerHTML = escapeHtml(view) + " parEnum table @ <code>" + escapeHtml(enumObj.rva) + "</code> &middot; case-sensitive JOAAT32";
      }
    }

    if (els.wsEaSummary) {
      els.wsEaSummary.innerHTML =
        "Showing <strong>" + formatNumber(rows.length) + "</strong> of <strong>" + formatNumber(totalCount) + "</strong> <code>" + escapeHtml(label) + "</code> entries" +
        (rawQ ? ' matching "' + escapeHtml(rawQ) + '"' : "");
    }

    if (!rows.length) {
      els.wsEaList.innerHTML = '<div class="empty-state"><h3>No matching enum entries</h3><p>Try clearing your filter or search query.</p></div>';
      return;
    }
    els.wsEaList.innerHTML = rows.join("");
  }

  function renderWorldPlayerModsStatic() {
    if (!wsState.data) return;
    const pm = wsState.data.player_mods;

    if (els.wsProtagGrid) {
      els.wsProtagGrid.innerHTML = (pm.protagonists || []).map(function (p) {
        const isLucia = p.sn.toLowerCase() === "lucia";
        const cls = isLucia ? "protag-lucia" : "protag-jason";
        const chip = isLucia ? "chip-veh" : "chip-ped";
        return (
          '<div class="ws-protag-card ' + cls + '">' +
            '<div class="ws-protag-head">' +
              '<div class="ws-protag-name">' +
                "<strong>" + escapeHtml(p.sn.charAt(0).toUpperCase() + p.sn.slice(1)) + "</strong>" +
                "<code>" + escapeHtml(p.n) + "</code>" +
              "</div>" +
              '<span class="status-chip ' + chip + '">Slot ' + escapeHtml(p.slot) + "</span>" +
            "</div>" +
            '<div class="ws-protag-hashes">' +
              '<div class="ws-kv-box">' +
                '<div class="ws-kv-meta"><span class="ws-kv-label">PersChar JOAAT32</span><span class="ws-kv-val">' + escapeHtml(p.ph) + "</span></div>" +
                '<button class="mini-copy mini-copy-accent" type="button" data-copy-raw="' + escapeHtml(p.ph) + '" data-copy-label="PersChar hash">Copy</button>' +
              "</div>" +
              '<div class="ws-kv-box">' +
                '<div class="ws-kv-meta"><span class="ws-kv-label">Model MM3-64</span><span class="ws-kv-val">' + escapeHtml(p.m64) + "</span></div>" +
                '<button class="mini-copy mini-copy-pink" type="button" data-copy-raw="' + escapeHtml(p.m64) + '" data-copy-label="MM3-64 hash">Copy</button>' +
              "</div>" +
              '<div class="ws-kv-box">' +
                '<div class="ws-kv-meta"><span class="ws-kv-label">Short JOAAT32</span><span class="ws-kv-val">' + escapeHtml(p.sj) + "</span></div>" +
                '<button class="mini-copy" type="button" data-copy-raw="' + escapeHtml(p.sj) + '" data-copy-label="short JOAAT32">Copy</button>' +
              "</div>" +
              '<div class="ws-kv-box">' +
                '<div class="ws-kv-meta"><span class="ws-kv-label">Secondary Hash</span><span class="ws-kv-val">' + escapeHtml(p.sh) + "</span></div>" +
                '<button class="mini-copy" type="button" data-copy-raw="' + escapeHtml(p.sh) + '" data-copy-label="secondary hash">Copy</button>' +
              "</div>" +
            "</div>" +
          "</div>"
        );
      }).join("");
    }

    if (els.wsPmTraps) {
      els.wsPmTraps.innerHTML = (pm.traps || []).map(function (t) {
        return (
          '<div class="ws-trap-card trap-' + escapeHtml(t.sev) + '">' +
            '<div class="ws-trap-head">' +
              '<span class="ws-trap-title">' + escapeHtml(t.title) + "</span>" +
              renderWsWarnBadge(t.sev, t.sev) +
            "</div>" +
            '<p class="ws-trap-detail">' + escapeHtml(t.detail) + "</p>" +
            (t.hash ? '<div class="copy-actions-group"><button class="mini-copy mini-copy-accent" type="button" data-copy-raw="' + escapeHtml(t.hash) + '" data-copy-label="native hash">' + escapeHtml(t.hash) + "</button>" +
              (t.native ? '<button class="mini-copy" type="button" data-jump-native-hash="' + escapeHtml(t.hash) + '" data-jump-native-name="' + escapeHtml(t.native) + '">Inspect Native</button>' : "") + "</div>" : "") +
          "</div>"
        );
      }).join("");
    }
  }

  function renderWorldPlayerMods() {
    if (!wsState.data || !els.wsPmList) return;
    const pm = wsState.data.player_mods;
    const view = wsState.pmView;
    const rawQ = wsState.pmQuery.trim();
    const q = rawQ.toLowerCase();

    if (view === "swap_natives" || view === "mod_natives") {
      const src = view === "swap_natives"
        ? [].concat(pm.player_natives || [], pm.perschar_natives || [])
        : (pm.mod_natives || []);
      const filtered = src.filter(function (n) {
        if (!q) return true;
        return (n.n + " " + n.h + " " + n.st + " " + (n.ag || "") + " " + (n.rt || "")).toLowerCase().includes(q);
      });
      if (els.wsPmHead) {
        els.wsPmHead.className = "asset-table-head ws-native-cols";
        els.wsPmHead.innerHTML = "<span>Native Symbol</span><span>Status / ABI</span><span>64-bit Hash</span><span>Arguments &amp; Notes</span><span>1-Click Copy</span>";
      }
      if (els.wsPmSummary) {
        els.wsPmSummary.innerHTML = "Showing <strong>" + formatNumber(filtered.length) + "</strong> of <strong>" + formatNumber(src.length) + "</strong> verified natives";
      }
      if (!filtered.length) {
        els.wsPmList.innerHTML = '<div class="empty-state"><h3>No matching natives</h3><p>Try clearing your search query.</p></div>';
        return;
      }
      els.wsPmList.innerHTML = filtered.map(function (n) { return renderWsNativeRow(n, rawQ); }).join("");
      return;
    }

    if (view === "ped_models") {
      const src = pm.ped_models || [];
      const filtered = src.filter(function (m) {
        if (!q) return true;
        return (m.n + " " + m.lb + " " + m.m64 + " " + m.rl + " " + m.pf).toLowerCase().includes(q);
      });
      if (els.wsPmHead) {
        els.wsPmHead.className = "asset-table-head ws-pm-cols";
        els.wsPmHead.innerHTML = "<span>Ped Model</span><span>Role / Width</span><span>MM3-64 Hash</span><span>Binary Proof</span><span>1-Click Copy</span>";
      }
      if (els.wsPmSummary) {
        els.wsPmSummary.innerHTML = "Showing <strong>" + formatNumber(filtered.length) + "</strong> of <strong>" + formatNumber(src.length) + "</strong> binary-verified ped models";
      }
      if (!filtered.length) {
        els.wsPmList.innerHTML = '<div class="empty-state"><h3>No matching ped models</h3><p>Try clearing your search query.</p></div>';
        return;
      }
      els.wsPmList.innerHTML = filtered.map(function (m) {
        return (
          '<div class="asset-row ws-pm-cols">' +
            '<div class="ws-cell-stack"><span class="native-sym">' + highlightMatch(m.n, rawQ) + '</span><span class="ws-cell-sub">' + escapeHtml(m.lb) + "</span></div>" +
            '<div class="native-badges"><span class="status-chip chip-veh">MM3-64</span><span class="status-chip chip-disc-high">' + escapeHtml(m.rl) + "</span></div>" +
            '<div class="mono-cell">' + escapeHtml(m.m64) + "</div>" +
            '<div class="ws-cell-sub">' + escapeHtml(m.pf) + "</div>" +
            '<div class="copy-actions-group">' +
              '<button class="mini-copy mini-copy-pink" type="button" data-copy-raw="' + escapeHtml(m.m64) + '" data-copy-label="MM3-64 ped hash">MM3-64</button>' +
              '<button class="mini-copy" type="button" data-copy-raw="' + escapeHtml(m.n) + '" data-copy-label="ped model name">Name</button>' +
            "</div>" +
          "</div>"
        );
      }).join("");
      return;
    }

    // Default: Vehicle Mod Slots & Parts (30)
    const combined = []
      .concat((pm.mod_parts || []).map(function (p) {
        return { kind: "PART", h: p.h, n: p.n, cr: p.cr, meta: (p.sl ? "Slot: " + p.sl : "") + (p.ti ? " · Tier " + p.ti : "") + (p.fm ? " · Mask " + p.fm : ""), pf: (p.pf || []).join(", ") };
      }))
      .concat((pm.mod_slots || []).map(function (s) {
        return { kind: "SLOT", h: s.h, n: s.n, cr: s.cr, meta: s.rl ? "Role: " + s.rl : "Mod Slot / Category", pf: (s.pf || []).join(", ") };
      }));

    const filtered = combined.filter(function (m) {
      if (!q) return true;
      return (m.kind + " " + (m.n || "") + " " + m.h + " " + m.meta + " " + m.pf).toLowerCase().includes(q);
    });

    if (els.wsPmHead) {
      els.wsPmHead.className = "asset-table-head ws-pm-cols";
      els.wsPmHead.innerHTML = "<span>Mod Slot / Part</span><span>Type &amp; Status</span><span>JOAAT32 Hash</span><span>Slot / Proof RVAs</span><span>1-Click Copy</span>";
    }
    if (els.wsPmSummary) {
      els.wsPmSummary.innerHTML = "Showing <strong>" + formatNumber(filtered.length) + "</strong> of <strong>" + formatNumber(combined.length) + "</strong> verified vehicle mod slots &amp; parts (23 slots + 7 parts)";
    }
    if (!filtered.length) {
      els.wsPmList.innerHTML = '<div class="empty-state"><h3>No matching vehicle mods</h3><p>Try searching NITROUS, TRACKER, PAINT, CHASSIS, or a 0x hash.</p></div>';
      return;
    }
    els.wsPmList.innerHTML = filtered.map(function (m) {
      const kindChip = m.kind === "PART"
        ? '<span class="status-chip chip-veh">MOD PART</span>'
        : '<span class="status-chip chip-ped">MOD SLOT</span>';
      const statusChip = m.cr
        ? '<span class="status-chip chip-disc-high">CRACKED</span>'
        : '<span class="status-chip chip-medium">HASH ONLY</span>';
      const nameHtml = m.n
        ? '<span class="native-sym">' + highlightMatch(m.n, rawQ) + "</span>"
        : '<span class="ws-uncracked">(uncracked ' + m.kind.toLowerCase() + ")</span>";
      return (
        '<div class="asset-row ws-pm-cols">' +
          '<div class="ws-cell-stack">' + nameHtml + '<span class="ws-cell-sub">' + escapeHtml(m.meta) + "</span></div>" +
          '<div class="native-badges">' + kindChip + statusChip + "</div>" +
          '<div class="mono-cell">' + escapeHtml(m.h) + "</div>" +
          '<div class="ws-cell-sub"><code>' + escapeHtml(m.pf || "binary verified") + "</code></div>" +
          '<div class="copy-actions-group">' +
            '<button class="mini-copy mini-copy-accent" type="button" data-copy-raw="' + escapeHtml(m.h) + '" data-copy-label="mod JOAAT32 hash">Hash</button>' +
            (m.n ? '<button class="mini-copy" type="button" data-copy-raw="' + escapeHtml(m.n) + '" data-copy-label="mod name">Name</button>' : "") +
          "</div>" +
        "</div>"
      );
    }).join("");
  }

  function renderWorldTimecyclesPropsStatic() {
    if (!wsState.data) return;
    const tp = wsState.data.timecycles_props;

    if (els.wsHashRules) {
      els.wsHashRules.innerHTML = (tp.hash_rules || []).map(function (r) {
        const is64 = r.bits === 64;
        return (
          '<div class="ws-hash-rule-card ' + (is64 ? "rule-mm3" : "rule-joaat") + '">' +
            '<div class="ws-hash-rule-head">' +
              '<strong>' + escapeHtml(r.alg) + " (" + r.bits + "-bit Hash Rule)</strong>" +
              '<span class="status-chip ' + (is64 ? "chip-veh" : "chip-ped") + '">' + escapeHtml(r.bits + "-BIT") + " &middot; " + escapeHtml(r.rva) + "</span>" +
            "</div>" +
            '<div class="ws-cell-sub">Dispatcher <code>' + escapeHtml(r.disp) + "</code> &middot; " + escapeHtml(r.formula) + "</div>" +
            '<ul class="ws-hash-rule-list">' +
              (r.used_for || []).map(function (u) { return "<li>" + escapeHtml(u) + "</li>"; }).join("") +
            "</ul>" +
          "</div>"
        );
      }).join("");
    }

    if (els.wsTpTraps) {
      els.wsTpTraps.innerHTML = (tp.traps || []).map(function (t) {
        return (
          '<div class="ws-trap-card trap-' + escapeHtml(t.sev) + '">' +
            '<div class="ws-trap-head">' +
              '<span class="ws-trap-title">' + escapeHtml(t.title) + "</span>" +
              renderWsWarnBadge(t.sev, t.sev) +
            "</div>" +
            '<p class="ws-trap-detail">' + escapeHtml(t.detail) + "</p>" +
            (t.hash ? '<div class="copy-actions-group"><button class="mini-copy mini-copy-accent" type="button" data-copy-raw="' + escapeHtml(t.hash) + '" data-copy-label="native hash">' + escapeHtml(t.hash) + "</button>" +
              (t.native ? '<button class="mini-copy" type="button" data-jump-native-hash="' + escapeHtml(t.hash) + '" data-jump-native-name="' + escapeHtml(t.native) + '">Inspect Native</button>' : "") + "</div>" : "") +
          "</div>"
        );
      }).join("");
    }
  }

  function renderWorldTimecyclesProps() {
    if (!wsState.data || !els.wsTpList) return;
    const tp = wsState.data.timecycles_props;
    const view = wsState.tpView;
    const rawQ = wsState.tpQuery.trim();
    const q = rawQ.toLowerCase();

    if (view === "timecycles") {
      const src = tp.timecycles || [];
      const filtered = src.filter(function (t) {
        if (!q) return true;
        return (t.h + " " + (t.n || "") + " " + t.rl + " " + (t.xr || []).join(" ")).toLowerCase().includes(q);
      });
      if (els.wsTpHead) {
        els.wsTpHead.className = "asset-table-head ws-tp-cols";
        els.wsTpHead.innerHTML = "<span>Timecycle Hash</span><span>Hash Width</span><span>Binary Refs</span><span>Binary Role &amp; Xrefs</span><span>1-Click Copy</span>";
      }
      if (els.wsTpSummary) {
        els.wsTpSummary.innerHTML = "Showing <strong>" + formatNumber(filtered.length) + "</strong> of <strong>" + formatNumber(src.length) + "</strong> binary-verified Timecycle JOAAT32 hashes";
      }
      if (!filtered.length) {
        els.wsTpList.innerHTML = '<div class="empty-state"><h3>No matching timecycle hashes</h3><p>Try clearing your search query.</p></div>';
        return;
      }
      els.wsTpList.innerHTML = filtered.map(function (t) {
        return (
          '<div class="asset-row ws-tp-cols">' +
            '<div class="ws-cell-stack"><span class="mono-cell"><strong>' + highlightMatch(t.h, rawQ) + "</strong></span>" +
              (t.n ? '<span class="ws-cell-sub">' + escapeHtml(t.n) + "</span>" : '<span class="ws-uncracked">retail stripped preimage</span>') + "</div>" +
            '<div><span class="status-chip chip-ped">JOAAT32</span></div>' +
            '<div class="mono-cell">' + t.rc + " xref" + (t.rc === 1 ? "" : "s") + "</div>" +
            '<div class="ws-cell-stack"><span class="ws-cell-sub">' + escapeHtml(t.rl) + "</span>" +
              (t.xr && t.xr.length ? '<span class="ws-cell-sub"><code>' + escapeHtml(t.xr.join(" · ")) + "</code></span>" : "") + "</div>" +
            '<div class="copy-actions-group"><button class="mini-copy mini-copy-accent" type="button" data-copy-raw="' + escapeHtml(t.h) + '" data-copy-label="timecycle JOAAT32">Copy Hash</button></div>' +
          "</div>"
        );
      }).join("");
      return;
    }

    if (view === "animpostfx") {
      const src = tp.animpostfx || [];
      const filtered = src.filter(function (fx) {
        if (!q) return true;
        return (fx.h + " " + (fx.n || "") + " " + fx.rl + " " + (fx.xr || []).join(" ")).toLowerCase().includes(q);
      });
      if (els.wsTpHead) {
        els.wsTpHead.className = "asset-table-head ws-tp-cols";
        els.wsTpHead.innerHTML = "<span>AnimPostFX Stack</span><span>Status / Width</span><span>Binary Refs</span><span>Binary Role &amp; Xrefs</span><span>1-Click Copy</span>";
      }
      if (els.wsTpSummary) {
        els.wsTpSummary.innerHTML = "Showing <strong>" + formatNumber(filtered.length) + "</strong> of <strong>" + formatNumber(src.length) + "</strong> AnimPostFX stack hashes (plus 9 GetStack inputs &amp; 3 tags)";
      }
      if (!filtered.length) {
        els.wsTpList.innerHTML = '<div class="empty-state"><h3>No matching AnimPostFX hashes</h3><p>Try searching SwitchHUDIn, HUD_PauseMenu, CamPushInNeutral, or a 0x hash.</p></div>';
        return;
      }
      els.wsTpList.innerHTML = filtered.map(function (fx) {
        const badge = fx.n
          ? '<span class="status-chip chip-disc-high">RESOLVED</span>'
          : '<span class="status-chip chip-ped">JOAAT32</span>';
        return (
          '<div class="asset-row ws-tp-cols">' +
            '<div class="ws-cell-stack">' +
              (fx.n ? '<span class="native-sym">' + highlightMatch(fx.n, rawQ) + '</span><span class="mono-cell">' + escapeHtml(fx.h) + "</span>" : '<span class="mono-cell"><strong>' + highlightMatch(fx.h, rawQ) + "</strong></span>") +
            "</div>" +
            '<div class="native-badges">' + badge + "</div>" +
            '<div class="mono-cell">' + fx.rc + " xref" + (fx.rc === 1 ? "" : "s") + "</div>" +
            '<div class="ws-cell-stack"><span class="ws-cell-sub">' + escapeHtml(fx.rl) + "</span>" +
              (fx.xr && fx.xr.length ? '<span class="ws-cell-sub"><code>' + escapeHtml(fx.xr.join(" · ")) + "</code></span>" : "") + "</div>" +
            '<div class="copy-actions-group">' +
              '<button class="mini-copy mini-copy-accent" type="button" data-copy-raw="' + escapeHtml(fx.h) + '" data-copy-label="AnimPostFX hash">Hash</button>' +
              (fx.n ? '<button class="mini-copy" type="button" data-copy-raw="' + escapeHtml(fx.n) + '" data-copy-label="AnimPostFX name">Name</button>' : "") +
            "</div>" +
          "</div>"
        );
      }).join("");
      return;
    }

    if (view === "tc_fx_natives") {
      const src = [].concat(tp.timecycle_natives || [], tp.postfx_natives || []);
      const filtered = src.filter(function (n) {
        if (!q) return true;
        return (n.n + " " + n.h + " " + (n.ag || "") + " " + (n.nt || "")).toLowerCase().includes(q);
      });
      if (els.wsTpHead) {
        els.wsTpHead.className = "asset-table-head ws-native-cols";
        els.wsTpHead.innerHTML = "<span>Native Symbol</span><span>Status / ABI</span><span>64-bit Hash</span><span>ABI Notes &amp; Cells</span><span>1-Click Copy</span>";
      }
      if (els.wsTpSummary) {
        els.wsTpSummary.innerHTML = "Showing <strong>" + formatNumber(filtered.length) + "</strong> of <strong>" + formatNumber(src.length) + "</strong> Timecycle &amp; AnimPostFX/Vision natives";
      }
      if (!filtered.length) {
        els.wsTpList.innerHTML = '<div class="empty-state"><h3>No matching natives</h3><p>Try clearing your search query.</p></div>';
        return;
      }
      els.wsTpList.innerHTML = filtered.map(function (n) { return renderWsNativeRow(n, rawQ); }).join("");
      return;
    }

    if (view === "interiors") {
      const nats = [].concat(tp.interiors.ipl_natives || [], tp.interiors.interior_natives || []);
      const sets = tp.interiors.entity_sets || [];
      const filteredNats = nats.filter(function (n) {
        if (!q) return true;
        return (n.n + " " + n.h + " " + n.st + " " + (n.ag || "") + " " + (n.nt || "")).toLowerCase().includes(q);
      });
      const filteredSets = sets.filter(function (es) {
        if (!q) return true;
        return (es.h + " " + es.nt + " entity set " + es.rva).toLowerCase().includes(q);
      });
      if (els.wsTpHead) {
        els.wsTpHead.className = "asset-table-head ws-native-cols";
        els.wsTpHead.innerHTML = "<span>Native / Entity Set</span><span>Status / ABI</span><span>Hash</span><span>ABI Notes &amp; Hash Width</span><span>1-Click Copy</span>";
      }
      if (els.wsTpSummary) {
        els.wsTpSummary.innerHTML = "Showing <strong>" + formatNumber(filteredNats.length) + "</strong> IPL/Interior natives &amp; <strong>" + formatNumber(filteredSets.length) + "</strong> verified entity sets";
      }
      const setHtml = filteredSets.map(function (es) {
        return (
          '<div class="asset-row ws-native-cols">' +
            '<div class="ws-cell-stack"><span class="native-sym">Interior Entity Set (State ' + es.si + ')</span><span class="ws-cell-sub"><code>.rdata ' + escapeHtml(es.rva) + "</code> &middot; <code>fn " + escapeHtml(es.fn) + "</code></span></div>" +
            '<div><span class="status-chip chip-ped">JOAAT32 SET</span></div>' +
            '<div class="mono-cell">' + escapeHtml(es.h) + "</div>" +
            '<div class="ws-cell-sub">' + escapeHtml(es.nt) + "</div>" +
            '<div class="copy-actions-group"><button class="mini-copy mini-copy-accent" type="button" data-copy-raw="' + escapeHtml(es.h) + '" data-copy-label="entity set hash">Hash</button></div>' +
          "</div>"
        );
      });
      const rows = setHtml.concat(filteredNats.map(function (n) { return renderWsNativeRow(n, rawQ); }));
      if (!rows.length) {
        els.wsTpList.innerHTML = '<div class="empty-state"><h3>No matching Interior / IPL entries</h3><p>Try clearing your search query.</p></div>';
        return;
      }
      els.wsTpList.innerHTML = rows.join("");
      return;
    }

    // Props & PropSets ABI
    const nats = [].concat(tp.props.object_natives || [], tp.props.propset_natives || []);
    const assets = tp.props.verified_items || [];
    const filteredNats = nats.filter(function (n) {
      if (!q) return true;
      return (n.n + " " + n.h + " " + (n.ag || "") + " " + (n.nt || "") + " " + (n.ts || "")).toLowerCase().includes(q);
    });
    const filteredAssets = assets.filter(function (a) {
      if (!q) return true;
      return (a.n + " " + a.m64 + " " + (a.j32 || "") + " " + a.cat + " " + a.pf).toLowerCase().includes(q);
    });
    if (els.wsTpHead) {
      els.wsTpHead.className = "asset-table-head ws-native-cols";
      els.wsTpHead.innerHTML = "<span>Native / Verified Prop</span><span>ABI / Width</span><span>Hash</span><span>ABI Traps, Cells &amp; Proof</span><span>1-Click Copy</span>";
    }
    if (els.wsTpSummary) {
      els.wsTpSummary.innerHTML = "Showing <strong>" + formatNumber(filteredNats.length) + "</strong> Object/PropSet natives &amp; <strong>" + formatNumber(filteredAssets.length) + "</strong> binary-verified props/archetypes";
    }
    const assetRows = filteredAssets.map(function (a) {
      return (
        '<div class="asset-row ws-native-cols">' +
          '<div class="ws-cell-stack"><span class="native-sym">' + highlightMatch(a.n, rawQ) + '</span><span class="ws-cell-sub">' + escapeHtml(a.cat) + "</span></div>" +
          '<div class="native-badges"><span class="status-chip chip-veh">MM3-64</span>' + (a.j32 ? '<span class="status-chip chip-ped">JOAAT32</span>' : "") + "</div>" +
          '<div class="ws-hash-pair"><span><em class="ws-hash-tag">64</em> ' + escapeHtml(a.m64) + "</span>" + (a.j32 ? '<span><em class="ws-hash-tag">32</em> ' + escapeHtml(a.j32) + "</span>" : "") + "</div>" +
          '<div class="ws-cell-sub">' + escapeHtml(a.pf) + "</div>" +
          '<div class="copy-actions-group">' +
            '<button class="mini-copy mini-copy-pink" type="button" data-copy-raw="' + escapeHtml(a.m64) + '" data-copy-label="MM3-64 prop hash">MM3-64</button>' +
            (a.j32 ? '<button class="mini-copy mini-copy-accent" type="button" data-copy-raw="' + escapeHtml(a.j32) + '" data-copy-label="JOAAT32 hash">32-bit</button>' : "") +
          "</div>" +
        "</div>"
      );
    });
    const rows = filteredNats.map(function (n) { return renderWsNativeRow(n, rawQ); }).concat(assetRows);
    if (!rows.length) {
      els.wsTpList.innerHTML = '<div class="empty-state"><h3>No matching Props / PropSets entries</h3><p>Try searching CREATE_OBJECT, +0x28, DELETE_OBJECT, or digger_batchlod.</p></div>';
      return;
    }
    els.wsTpList.innerHTML = rows.join("");
  }

  function renderWorldLawSandboxStatic() {
    if (!wsState.data || !wsState.data.law_sandbox) return;
    const ls = wsState.data.law_sandbox;
    const mw = ls.max_wanted || {};
    const c4a = ls.cped_c4a || {};
    const cinc = ls.cincident || {};

    if (els.wsLsCallouts) {
      els.wsLsCallouts.innerHTML =
        '<div class="ws-callout callout-danger">' +
          '<div class="ws-callout-head"><span class="ws-callout-title">6-Star Wanted Cap Verified (eWantedLevel 0..6)</span><span class="status-chip chip-hazard">6&#9733; CLAMP @ ' + escapeHtml(mw.clamp_rva || "0x03E960C0") + "</span></div>" +
          "<p><code>" + escapeHtml(mw.clamp_insn || "") + "</code> &middot; Score&rarr;Level <code>" + escapeHtml(mw.score_rva || "") + "</code> &middot; <strong>" + formatNumber(ls.law_ns_total || 158) + "</strong> <code>LAW::</code> natives &middot; <code>parEnum</code> @ <code>" + escapeHtml(mw.parenum_rva || "") + "</code>.</p>" +
        "</div>" +
        '<div class="ws-callout">' +
          '<div class="ws-callout-head"><span class="ws-callout-title">CPedECS_C4A (Wanted Component) &amp; CIncident Pool</span><span class="status-chip chip-ped">' + escapeHtml(c4a.tag || "CPedECS_C4A") + " &middot; " + escapeHtml(c4a.local_id || "0x4A") + "</span></div>" +
          "<p>Getters <code>" + escapeHtml((c4a.getters || []).join(", ")) + "</code> &middot; <code>+0x5F2C</code> m_wantedLevel &middot; <code>+0x5F28</code> m_wantedScore &middot; <code>+0x10</code> 12 law bitflags &middot; <code>g_IncidentPool</code> @ <code>" + escapeHtml(cinc.pool_rva || "0x0A02CEB8") + "</code> (lookup <code>" + escapeHtml(cinc.by_id_rva || "") + "</code>).</p>" +
        "</div>";
    }

    if (els.wsLsTraps) {
      els.wsLsTraps.innerHTML = (ls.traps || []).map(function (t) {
        return (
          '<div class="ws-trap-card trap-' + escapeHtml(t.sev) + '">' +
            '<div class="ws-trap-head">' +
              '<span class="ws-trap-title">' + escapeHtml(t.title) + "</span>" +
              renderWsWarnBadge(t.sev, t.sev) +
            "</div>" +
            '<p class="ws-trap-detail">' + escapeHtml(t.detail) + "</p>" +
            (t.hash ? '<div class="copy-actions-group"><button class="mini-copy mini-copy-accent" type="button" data-copy-raw="' + escapeHtml(t.hash) + '" data-copy-label="native hash">' + escapeHtml(t.hash) + "</button>" +
              (t.native ? '<button class="mini-copy" type="button" data-jump-native-hash="' + escapeHtml(t.hash) + '" data-jump-native-name="' + escapeHtml(t.native) + '">Inspect Native</button>' : "") + "</div>" : "") +
          "</div>"
        );
      }).join("");
    }
  }

  function renderWorldLawSandbox() {
    if (!wsState.data || !wsState.data.law_sandbox || !els.wsLsList) return;
    const ls = wsState.data.law_sandbox;
    const view = wsState.lsView;
    const rawQ = wsState.lsQuery.trim();
    const q = rawQ.toLowerCase();

    if (view === "wanted_natives" || view === "sandbox_natives") {
      const src = view === "wanted_natives"
        ? [].concat(ls.player_wanted_natives || [], ls.law_natives || [])
        : (ls.sandbox_natives || []);
      const filtered = src.filter(function (n) {
        if (!q) return true;
        return (n.n + " " + n.h + " " + n.st + " " + (n.ag || "") + " " + (n.nt || "") + " " + (n.rt || "")).toLowerCase().includes(q);
      });
      if (els.wsLsHead) {
        els.wsLsHead.className = "asset-table-head ws-native-cols";
        els.wsLsHead.innerHTML = "<span>Native Symbol</span><span>Status / ABI</span><span>64-bit Hash</span><span>Arguments &amp; Binary Notes</span><span>1-Click Copy</span>";
      }
      if (els.wsLsSummary) {
        els.wsLsSummary.innerHTML = "Showing <strong>" + formatNumber(filtered.length) + "</strong> of <strong>" + formatNumber(src.length) + "</strong> " + (view === "wanted_natives" ? "Law &amp; Wanted" : "Sandbox &amp; Physics") + " deep-disassembled natives";
      }
      if (els.wsLsHint) {
        els.wsLsHint.innerHTML = view === "wanted_natives"
          ? "Wanted setters/getters take 16B Ped scrGuid; <code>SET_DISPATCH_COPS_FOR_PLAYER</code> takes <code>incidentId</code>"
          : "Watch <code>PED::SET_PED_ARMOUR</code> (timer trap), <code>vmovaps</code> align16 ground-Z, 3-cell <code>GET_ENTITY_VELOCITY</code> &amp; 4-cell <code>CLEAR_PED_TASKS_IMMEDIATELY</code>";
      }
      if (!filtered.length) {
        els.wsLsList.innerHTML = '<div class="empty-state"><h3>No matching Law / Sandbox natives</h3><p>Try clearing your search query.</p></div>';
        return;
      }
      els.wsLsList.innerHTML = filtered.map(function (n) { return renderWsNativeRow(n, rawQ); }).join("");
      return;
    }

    if (view === "structs") {
      const c4a = ls.cped_c4a || {};
      const cinc = ls.cincident || {};
      const combined = []
        .concat((c4a.fields || []).map(function (f) {
          return { owner: "CPedECS_C4A", off: f.o, name: f.n, kind: f.t, proof: f.pf, copy: f.o, badge: "chip-ped" };
        }))
        .concat((c4a.law_flags || []).map(function (fl) {
          return { owner: "C4A +0x10 bit " + fl.b, off: fl.m, name: fl.n, kind: fl.sn || "bitflag", proof: "RVA " + fl.rva, copy: fl.m, badge: "chip-high" };
        }))
        .concat((cinc.fields || []).map(function (f) {
          return { owner: "CIncident", off: f.o, name: f.n, kind: f.t, proof: f.pf, copy: f.o, badge: "chip-veh" };
        }));

      const filtered = combined.filter(function (r) {
        if (!q) return true;
        return (r.owner + " " + r.off + " " + r.name + " " + r.kind + " " + r.proof).toLowerCase().includes(q);
      });
      if (els.wsLsHead) {
        els.wsLsHead.className = "asset-table-head ws-struct-cols";
        els.wsLsHead.innerHTML = "<span>Offset / Mask</span><span>Field / Flag Name</span><span>Struct / Type</span><span>Binary Proof &amp; Setter</span><span>1-Click Copy</span>";
      }
      if (els.wsLsSummary) {
        els.wsLsSummary.innerHTML = "Showing <strong>" + formatNumber(filtered.length) + "</strong> of <strong>" + formatNumber(combined.length) + "</strong> verified <code>CPedECS_C4A</code> &amp; <code>CIncident</code> offsets/flags";
      }
      if (els.wsLsHint) {
        els.wsLsHint.innerHTML = "17 <code>CPedECS_C4A</code> fields + 12 <code>m_lawFlags</code> (+0x10) bits + 14 <code>CIncident</code> fields";
      }
      if (!filtered.length) {
        els.wsLsList.innerHTML = '<div class="empty-state"><h3>No matching struct fields</h3><p>Try searching +0x5F2C, m_wantedLevel, Suppress, or CIncident.</p></div>';
        return;
      }
      els.wsLsList.innerHTML = filtered.map(function (r) {
        return (
          '<div class="asset-row ws-struct-cols">' +
            '<div class="mono-cell"><strong>' + highlightMatch(r.off, rawQ) + "</strong></div>" +
            '<div class="ws-cell-stack"><span class="native-sym">' + highlightMatch(r.name, rawQ) + '</span><span class="ws-cell-sub">' + escapeHtml(r.kind) + "</span></div>" +
            '<div><span class="status-chip ' + r.badge + '">' + escapeHtml(r.owner) + "</span></div>" +
            '<div class="ws-cell-sub">' + escapeHtml(r.proof) + "</div>" +
            '<div class="copy-actions-group">' +
              '<button class="mini-copy mini-copy-accent" type="button" data-copy-raw="' + escapeHtml(r.copy) + '" data-copy-label="offset/mask">Copy</button>' +
              '<button class="mini-copy" type="button" data-copy-raw="' + escapeHtml(r.name) + '" data-copy-label="field name">Name</button>' +
            "</div>" +
          "</div>"
        );
      }).join("");
      return;
    }

    if (view === "enums") {
      const flat = [];
      (ls.enums || []).forEach(function (en) {
        (en.vals || []).forEach(function (v) {
          flat.push({ enumName: en.n, enumRva: en.rva, val: v.v, hash: v.h, sym: v.n });
        });
      });
      const filtered = flat.filter(function (r) {
        if (!q) return true;
        return (r.enumName + " " + String(r.val) + " " + (r.sym || "") + " " + r.hash).toLowerCase().includes(q);
      });
      if (els.wsLsHead) {
        els.wsLsHead.className = "asset-table-head ws-ea-cols";
        els.wsLsHead.innerHTML = "<span>Value</span><span>Enum Entry</span><span>parEnum Table</span><span>atLiteralHashValue (JOAAT32)</span><span>1-Click Copy</span>";
      }
      if (els.wsLsSummary) {
        els.wsLsSummary.innerHTML = "Showing <strong>" + formatNumber(filtered.length) + "</strong> of <strong>" + formatNumber(flat.length) + "</strong> Law &amp; Dispatch <code>parEnumData</code> values";
      }
      if (els.wsLsHint) {
        els.wsLsHint.innerHTML = "<code>eWantedLevel</code> (0..6) &middot; <code>DispatchType</code> (0..13) &middot; <code>eEvasionState</code> (0..6) &middot; Incident Lifecycle (0..6)";
      }
      if (!filtered.length) {
        els.wsLsList.innerHTML = '<div class="empty-state"><h3>No matching enum entries</h3><p>Try searching WANTED_LEVEL6, DT_Police, ESCAPING, or a 0x hash.</p></div>';
        return;
      }
      els.wsLsList.innerHTML = filtered.map(function (r) {
        const chipCls = r.enumName === "eWantedLevel" ? "chip-hazard" : (r.enumName === "DispatchType" ? "chip-ped" : "chip-info");
        return (
          '<div class="asset-row ws-ea-cols">' +
            '<div class="mono-cell"><strong>' + r.val + "</strong></div>" +
            '<div class="ws-cell-stack">' + (r.sym ? '<span class="native-sym">' + highlightMatch(r.sym, rawQ) + "</span>" : '<span class="ws-uncracked">(hash-only value ' + r.val + ")</span>") + '<span class="ws-cell-sub"><code>.rdata ' + escapeHtml(r.enumRva) + "</code></span></div>" +
            '<div><span class="status-chip ' + chipCls + '">' + escapeHtml(r.enumName) + "</span></div>" +
            '<div class="mono-cell">' + escapeHtml(r.hash) + "</div>" +
            '<div class="copy-actions-group">' +
              '<button class="mini-copy mini-copy-accent" type="button" data-copy-raw="' + escapeHtml(r.hash) + '" data-copy-label="enum hash">Hash</button>' +
              (r.sym ? '<button class="mini-copy" type="button" data-copy-raw="' + escapeHtml(r.sym) + '" data-copy-label="enum symbol">Name</button>' : "") +
            "</div>" +
          "</div>"
        );
      }).join("");
      return;
    }

    // Removed GTA V natives & Engine Globals
    const removed = (ls.removed_gtav || []).map(function (r) {
      return { kind: "REMOVED GTAV", sym: r.gtav, detail: r.rep, copy: r.gtav, badge: "chip-contradict" };
    });
    const globals = (ls.globals || []).map(function (g) {
      return { kind: "ENGINE GLOBAL", sym: g[0], detail: "1.0.2.1 RVA " + g[1] + " (VA 0x14" + g[1].replace(/^0x0?/, "") + ")", copy: g[1], badge: "chip-ped" };
    });
    const combined = removed.concat(globals);
    const filtered = combined.filter(function (r) {
      if (!q) return true;
      return (r.kind + " " + r.sym + " " + r.detail).toLowerCase().includes(q);
    });
    if (els.wsLsHead) {
      els.wsLsHead.className = "asset-table-head ws-removed-cols";
      els.wsLsHead.innerHTML = "<span>Category</span><span>Symbol / Global</span><span>1.0.2.1 Replacement / RVA</span><span>1-Click Copy</span>";
    }
    if (els.wsLsSummary) {
      els.wsLsSummary.innerHTML = "Showing <strong>" + formatNumber(filtered.length) + "</strong> of <strong>" + formatNumber(combined.length) + "</strong> Removed GTA V natives &amp; Law engine globals";
    }
    if (els.wsLsHint) {
      els.wsLsHint.innerHTML = "5 classic GTA V natives removed in <code>1.0.2.1</code> + 11 verified Law/Wanted engine globals";
    }
    if (!filtered.length) {
      els.wsLsList.innerHTML = '<div class="empty-state"><h3>No matching entries</h3><p>Try searching SET_GRAVITY_LEVEL, ADD_ARMOUR_TO_PED, or g_MaxWantedLevel.</p></div>';
      return;
    }
    els.wsLsList.innerHTML = filtered.map(function (r) {
      return (
        '<div class="asset-row ws-removed-cols">' +
          '<div><span class="status-chip ' + r.badge + '">' + escapeHtml(r.kind) + "</span></div>" +
          '<div class="native-sym">' + highlightMatch(r.sym, rawQ) + "</div>" +
          '<div class="ws-cell-sub">' + escapeHtml(r.detail) + "</div>" +
          '<div class="copy-actions-group"><button class="mini-copy mini-copy-accent" type="button" data-copy-raw="' + escapeHtml(r.copy) + '" data-copy-label="value">Copy</button></div>' +
        "</div>"
      );
    }).join("");
  }

  function renderWorldCamHudStreamingStatic() {
    if (!wsState.data || !wsState.data.cam_hud_streaming) return;
    const chs = wsState.data.cam_hud_streaming;
    const cs = chs.camera_summary || {};
    const hs = chs.hud_summary || {};
    const ss = chs.streaming_summary || {};

    if (els.wsChsCallouts) {
      els.wsChsCallouts.innerHTML =
        '<div class="ws-callout callout-danger">' +
          '<div class="ws-callout-head"><span class="ws-callout-title">CAMERA:: 100% Radians vs FOV Degrees [1.0..130.0]</span><span class="status-chip chip-veh">' + formatNumber(cs.cam_ns_count || 138) + " NATIVES &middot; " + (cs.handle_bytes || 4) + "B HANDLE</span></div>" +
          "<p>" + escapeHtml(cs.rot_verdict || "") + " Tile-packed world coords (32m tiles); <code>MatrixToEuler</code> <code>" + escapeHtml(cs.m2e_rva || "") + "</code>, <code>EulerToMatrix</code> <code>" + escapeHtml(cs.e2m_rva || "") + "</code>.</p>" +
        "</div>" +
        '<div class="ws-callout callout-warn">' +
          '<div class="ws-callout-head"><span class="ws-callout-title">HUD &amp; MAP:: 4B Blip Handles &amp; Direct Waypoint API</span><span class="status-chip chip-ped">JOAAT32 &middot; RES ' + escapeHtml(hs.res_type || "0x10") + "</span></div>" +
          "<p>" + escapeHtml(hs.waypoint_verdict || "") + "</p>" +
        "</div>" +
        '<div class="ws-callout">' +
          '<div class="ws-callout-head"><span class="ws-callout-title">STREAMING:: 64-bit MM3-64 &amp; Packed 16B Vec3</span><span class="status-chip chip-disc-high">' + formatNumber(ss.ns_count || 120) + " NATIVES &middot; MM3-64</span></div>" +
          "<p>" + escapeHtml(ss.model_verdict || "") + " Focus global <code>" + escapeHtml(ss.focus_va || "") + "</code> &middot; PlayerSwitch guard <code>" + escapeHtml(ss.switch_guard || "") + "</code>.</p>" +
        "</div>";
    }

    if (els.wsChsTraps) {
      els.wsChsTraps.innerHTML = (chs.traps || []).map(function (t) {
        return (
          '<div class="ws-trap-card trap-' + escapeHtml(t.sev) + '">' +
            '<div class="ws-trap-head">' +
              '<span class="ws-trap-title">' + escapeHtml(t.title) + "</span>" +
              renderWsWarnBadge(t.sev, t.sev) +
            "</div>" +
            '<p class="ws-trap-detail">' + escapeHtml(t.detail) + "</p>" +
            (t.hash ? '<div class="copy-actions-group"><button class="mini-copy mini-copy-accent" type="button" data-copy-raw="' + escapeHtml(t.hash) + '" data-copy-label="native hash">' + escapeHtml(t.hash) + "</button>" +
              (t.native ? '<button class="mini-copy" type="button" data-jump-native-hash="' + escapeHtml(t.hash) + '" data-jump-native-name="' + escapeHtml(t.native) + '">Inspect Native</button>' : "") + "</div>" : "") +
          "</div>"
        );
      }).join("");
    }

    if (els.wsChsRecipe && chs.safe_teleport_recipe && chs.safe_teleport_recipe.length) {
      const recipeText = chs.safe_teleport_recipe.join("\n");
      els.wsChsRecipe.innerHTML =
        '<div class="ws-recipe-card">' +
          '<div class="ws-recipe-head">' +
            '<div class="ws-recipe-title"><span>Verified 1.0.2.1 Safe Teleport Streaming Sequence</span><span class="status-chip chip-disc-high">LOAD_SCENE_START_SPHERE + LOAD_SCENE_STOP</span></div>' +
            '<button class="mini-copy mini-copy-accent" type="button" data-copy-raw="' + escapeHtml(recipeText) + '" data-copy-label="safe teleport recipe">Copy 8-Step Recipe</button>' +
          "</div>" +
          '<ol class="ws-recipe-list">' +
            chs.safe_teleport_recipe.map(function (step) {
              return "<li>" + escapeHtml(step) + "</li>";
            }).join("") +
          "</ol>" +
        "</div>";
    }
  }

  function renderWorldCamHudStreaming() {
    if (!wsState.data || !wsState.data.cam_hud_streaming || !els.wsChsList) return;
    const chs = wsState.data.cam_hud_streaming;
    const view = wsState.chsView;
    const rawQ = wsState.chsQuery.trim();
    const q = rawQ.toLowerCase();

    if (view === "camera" || view === "hud_map" || view === "streaming") {
      const src = view === "camera"
        ? (chs.camera_natives || [])
        : (view === "hud_map" ? (chs.hud_map_natives || []) : (chs.streaming_natives || []));
      const filtered = src.filter(function (n) {
        if (!q) return true;
        return (n.n + " " + n.h + " " + n.st + " " + (n.u || "") + " " + (n.ag || "") + " " + (n.nt || "") + " " + (n.rt || "")).toLowerCase().includes(q);
      });
      if (els.wsChsHead) {
        els.wsChsHead.className = "asset-table-head ws-native-cols";
        els.wsChsHead.innerHTML = "<span>Native Symbol</span><span>Status / Unit</span><span>64-bit Hash</span><span>Arguments &amp; Binary Notes</span><span>1-Click Copy</span>";
      }
      const label = view === "camera" ? "CAMERA::" : (view === "hud_map" ? "HUD & MAP::" : "STREAMING::");
      if (els.wsChsSummary) {
        els.wsChsSummary.innerHTML = "Showing <strong>" + formatNumber(filtered.length) + "</strong> of <strong>" + formatNumber(src.length) + "</strong> deep-disassembled <code>" + label + "</code> natives";
      }
      if (els.wsChsHint) {
        els.wsChsHint.innerHTML = view === "camera"
          ? "100% RADIANS for rot/heading/pitch &middot; DEGREES [1..130] for FOV &middot; 4B camHandle &middot; JOAAT32 cam/shake hashes"
          : (view === "hud_map"
            ? "4B blipHandle (res 0x10) &middot; JOAAT32 style/sprite/color hashes &middot; WARNING: <code>_SET_NEW_WAYPOINT_AT_COORD</code> takes 3 unpacked f32 cells!"
            : "64-bit MM3-64 model hashes &middot; packed 16B Vec3 &middot; Always call <code>LOAD_SCENE_STOP</code> (NEVER <code>NEW_LOAD_SCENE_STOP</code>!)");
      }
      if (!filtered.length) {
        els.wsChsList.innerHTML = '<div class="empty-state"><h3>No matching natives</h3><p>Try clearing your search query.</p></div>';
        return;
      }
      els.wsChsList.innerHTML = filtered.map(function (n) { return renderWsNativeRow(n, rawQ); }).join("");
      return;
    }

    if (view === "hashes") {
      const allHashes = []
        .concat(chs.cracked_hashes || [])
        .concat(chs.cam_hashes || [])
        .concat(chs.rdata_strings || [])
        .concat(chs.uncracked_hashes || []);
      const filtered = allHashes.filter(function (h) {
        if (!q) return true;
        return ((h.n || "") + " " + h.h + " " + h.k + " " + (h.pf || "")).toLowerCase().includes(q);
      });
      if (els.wsChsHead) {
        els.wsChsHead.className = "asset-table-head ws-pm-cols";
        els.wsChsHead.innerHTML = "<span>Cracked Name / Symbol</span><span>Kind &amp; Status</span><span>JOAAT32 Hash</span><span>Binary Proof / Xref</span><span>1-Click Copy</span>";
      }
      if (els.wsChsSummary) {
        els.wsChsSummary.innerHTML = "Showing <strong>" + formatNumber(filtered.length) + "</strong> of <strong>" + formatNumber(allHashes.length) + "</strong> Camera, Color &amp; Blip JOAAT32 hashes (10 cracked <code>COLOR_*</code>/<code>BLIP_*</code> + 3 Camera + 6 .rdata + 14 uncracked)";
      }
      if (els.wsChsHint) {
        els.wsChsHint.innerHTML = "All <code>CAMERA</code>, <code>MAP</code>, and <code>HUD</code> style/color/shake hashes are 32-bit <code>JOAAT32</code> (<code>0x144FC21D0</code>)";
      }
      if (!filtered.length) {
        els.wsChsList.innerHTML = '<div class="empty-state"><h3>No matching hashes</h3><p>Try searching COLOR_WHITE, BLIP_COMPASS, DRUNK_SHAKE, or a 0x hash.</p></div>';
        return;
      }
      els.wsChsList.innerHTML = filtered.map(function (h) {
        const badge = h.cr
          ? '<span class="status-chip chip-disc-high">CRACKED</span>'
          : '<span class="status-chip chip-medium">HASH ONLY</span>';
        const kindBadge = '<span class="status-chip chip-ped">' + escapeHtml(h.k) + "</span>";
        const nameHtml = h.n
          ? '<span class="native-sym">' + highlightMatch(h.n, rawQ) + "</span>"
          : '<span class="ws-uncracked">(uncracked binary hash)</span>';
        return (
          '<div class="asset-row ws-pm-cols">' +
            '<div class="ws-cell-stack">' + nameHtml + "</div>" +
            '<div class="native-badges">' + kindBadge + badge + "</div>" +
            '<div class="mono-cell">' + escapeHtml(h.h) + "</div>" +
            '<div class="ws-cell-sub">' + escapeHtml(h.pf || "") + "</div>" +
            '<div class="copy-actions-group">' +
              '<button class="mini-copy mini-copy-accent" type="button" data-copy-raw="' + escapeHtml(h.h) + '" data-copy-label="JOAAT32 hash">Hash</button>' +
              (h.n ? '<button class="mini-copy" type="button" data-copy-raw="' + escapeHtml(h.n) + '" data-copy-label="symbol name">Name</button>' : "") +
            "</div>" +
          "</div>"
        );
      }).join("");
      return;
    }

    // Removed Classic GTA V Camera / HUD / Streaming natives
    const src = chs.removed_gtav || [];
    const filtered = src.filter(function (r) {
      if (!q) return true;
      return (r.g + " " + r.n).toLowerCase().includes(q);
    });
    if (els.wsChsHead) {
      els.wsChsHead.className = "asset-table-head ws-removed-cols";
      els.wsChsHead.innerHTML = "<span>Subsystem</span><span>Removed Classic GTA V Native</span><span>1.0.2.1 Migration Guidance</span><span>1-Click Copy</span>";
    }
    if (els.wsChsSummary) {
      els.wsChsSummary.innerHTML = "Showing <strong>" + formatNumber(filtered.length) + "</strong> of <strong>" + formatNumber(src.length) + "</strong> classic GTA V Camera, HUD &amp; Streaming natives absent in <code>1.0.2.1</code>";
    }
    if (els.wsChsHint) {
      els.wsChsHint.innerHTML = "Use <code>CAMERA::CREATE_CAMERA</code>, <code>MAP::BLIP_ADD_*</code>, <code>MAP::_GET_WAYPOINT_COORDS</code> &amp; <code>STREAMING::LOAD_SCENE_START_SPHERE</code>";
    }
    const hintMap = {
      "CAMERA": "Replaced by JOAAT32 CAMERA::CREATE_CAMERA(_WITH_PARAMS) & ref-counted _INITIATE/_REVOKE_SCREEN_FADE_OUT.",
      "HUD / MAP": "Replaced by MAP::IS_WAYPOINT_ACTIVE + MAP::_GET_WAYPOINT_COORDS, MAP::BLIP_ADD_FOR_*, MAP::_BLIP_OVERRIDE_COLOUR, and MAP::_SET_SHOW_MINIMAP_OVERRIDE.",
      "STREAMING": "Replaced by STREAMING::LOAD_SCENE_START_SPHERE + IS_LOAD_SCENE_LOADED + LOAD_SCENE_STOP (never NEW_LOAD_SCENE_STOP!).",
    };
    if (!filtered.length) {
      els.wsChsList.innerHTML = '<div class="empty-state"><h3>No matching removed natives</h3><p>Try clearing your search query.</p></div>';
      return;
    }
    els.wsChsList.innerHTML = filtered.map(function (r) {
      const chipCls = r.g === "CAMERA" ? "chip-veh" : (r.g === "STREAMING" ? "chip-ped" : "chip-high");
      return (
        '<div class="asset-row ws-removed-cols">' +
          '<div><span class="status-chip ' + chipCls + '">' + escapeHtml(r.g) + "</span></div>" +
          '<div class="native-sym">' + highlightMatch(r.n, rawQ) + "</div>" +
          '<div class="ws-cell-sub">' + escapeHtml(hintMap[r.g] || "Absent in 1.0.2.1") + "</div>" +
          '<div class="copy-actions-group"><button class="mini-copy" type="button" data-copy-raw="' + escapeHtml(r.n) + '" data-copy-label="removed native name">Copy</button></div>' +
        "</div>"
      );
    }).join("");
  }

  function initWorldSystemsEvents() {
    let eaTimer = null;
    if (els.wsEaSearch) {
      els.wsEaSearch.addEventListener("input", function () {
        clearTimeout(eaTimer);
        eaTimer = setTimeout(function () {
          wsState.eaQuery = els.wsEaSearch.value;
          renderWorldExplosionsAudio();
        }, 40);
      });
    }

    if (els.wsEaVerifiedToggle) {
      els.wsEaVerifiedToggle.addEventListener("click", function () {
        wsState.eaVerifiedOnly = !wsState.eaVerifiedOnly;
        els.wsEaVerifiedToggle.classList.toggle("active", wsState.eaVerifiedOnly);
        els.wsEaVerifiedToggle.setAttribute("aria-pressed", wsState.eaVerifiedOnly ? "true" : "false");
        renderWorldExplosionsAudio();
      });
    }

    if (els.wsEaPills) {
      els.wsEaPills.addEventListener("click", function (ev) {
        const pill = ev.target.closest(".filter-pill[data-ea-view]");
        if (!pill) return;
        wsState.eaView = pill.getAttribute("data-ea-view") || "explosions";
        els.wsEaPills.querySelectorAll(".filter-pill").forEach(function (p) {
          p.classList.toggle("active", p === pill);
        });
        renderWorldExplosionsAudio();
      });
    }

    let pmTimer = null;
    if (els.wsPmSearch) {
      els.wsPmSearch.addEventListener("input", function () {
        clearTimeout(pmTimer);
        pmTimer = setTimeout(function () {
          wsState.pmQuery = els.wsPmSearch.value;
          renderWorldPlayerMods();
        }, 40);
      });
    }

    if (els.wsPmPills) {
      els.wsPmPills.addEventListener("click", function (ev) {
        const pill = ev.target.closest(".filter-pill[data-pm-view]");
        if (!pill) return;
        wsState.pmView = pill.getAttribute("data-pm-view") || "mods";
        els.wsPmPills.querySelectorAll(".filter-pill").forEach(function (p) {
          p.classList.toggle("active", p === pill);
        });
        renderWorldPlayerMods();
      });
    }

    let tpTimer = null;
    if (els.wsTpSearch) {
      els.wsTpSearch.addEventListener("input", function () {
        clearTimeout(tpTimer);
        tpTimer = setTimeout(function () {
          wsState.tpQuery = els.wsTpSearch.value;
          renderWorldTimecyclesProps();
        }, 40);
      });
    }

    if (els.wsTpPills) {
      els.wsTpPills.addEventListener("click", function (ev) {
        const pill = ev.target.closest(".filter-pill[data-tp-view]");
        if (!pill) return;
        wsState.tpView = pill.getAttribute("data-tp-view") || "timecycles";
        els.wsTpPills.querySelectorAll(".filter-pill").forEach(function (p) {
          p.classList.toggle("active", p === pill);
        });
        renderWorldTimecyclesProps();
      });
    }

    let lsTimer = null;
    if (els.wsLsSearch) {
      els.wsLsSearch.addEventListener("input", function () {
        clearTimeout(lsTimer);
        lsTimer = setTimeout(function () {
          wsState.lsQuery = els.wsLsSearch.value;
          renderWorldLawSandbox();
        }, 40);
      });
    }

    if (els.wsLsPills) {
      els.wsLsPills.addEventListener("click", function (ev) {
        const pill = ev.target.closest(".filter-pill[data-ls-view]");
        if (!pill) return;
        wsState.lsView = pill.getAttribute("data-ls-view") || "wanted_natives";
        els.wsLsPills.querySelectorAll(".filter-pill").forEach(function (p) {
          p.classList.toggle("active", p === pill);
        });
        renderWorldLawSandbox();
      });
    }

    let chsTimer = null;
    if (els.wsChsSearch) {
      els.wsChsSearch.addEventListener("input", function () {
        clearTimeout(chsTimer);
        chsTimer = setTimeout(function () {
          wsState.chsQuery = els.wsChsSearch.value;
          renderWorldCamHudStreaming();
        }, 40);
      });
    }

    if (els.wsChsPills) {
      els.wsChsPills.addEventListener("click", function (ev) {
        const pill = ev.target.closest(".filter-pill[data-chs-view]");
        if (!pill) return;
        wsState.chsView = pill.getAttribute("data-chs-view") || "camera";
        els.wsChsPills.querySelectorAll(".filter-pill").forEach(function (p) {
          p.classList.toggle("active", p === pill);
        });
        renderWorldCamHudStreaming();
      });
    }

    if (els.worldSection) {
      els.worldSection.addEventListener("click", function (ev) {
        const copyBtn = ev.target.closest("[data-copy-raw]");
        if (copyBtn) {
          ev.stopPropagation();
          copyText(copyBtn.getAttribute("data-copy-raw"), copyBtn.getAttribute("data-copy-label"));
          return;
        }
        const jumpBtn = ev.target.closest("[data-jump-native-hash]");
        if (jumpBtn) {
          ev.stopPropagation();
          const h = jumpBtn.getAttribute("data-jump-native-hash");
          const nm = jumpBtn.getAttribute("data-jump-native-name");
          const target = (h && state.byHash.get(normalizeHashKey(h))) || (nm && state.byFullName.get(nm));
          if (target) {
            jumpToNative(target);
          } else if (h) {
            copyText(h, "native hash");
          }
        }
      });
    }
  }

  async function loadWorldSystemsIndex() {
    try {
      const resp = await fetch("data/world-systems.json", { cache: "default" });
      if (!resp.ok) throw new Error("HTTP " + resp.status);
      const data = await resp.json();
      wsState.data = data;

      const st = data.stats || {};
      const totalEnums = (st.explosion_tags || 0) + (st.radio_genres || 0) + (st.weapon_enum_entries || 0);
      const totalTcFx = (st.timecycle_hashes || 0) + (st.animpostfx_stack_hashes || 0);

      if (els.statWsDeep) els.statWsDeep.textContent = formatNumber(st.total_world_natives || 365);
      if (els.statWsStars) els.statWsStars.textContent = formatNumber(st.max_wanted_stars || 6);
      if (els.statWsEnums) els.statWsEnums.textContent = formatNumber(totalEnums);
      if (els.statWsMods) els.statWsMods.textContent = formatNumber(st.vehicle_mods_total || 0);
      if (els.statWsTcFx) els.statWsTcFx.textContent = formatNumber(totalTcFx);

      if (els.badgeWsEa) els.badgeWsEa.textContent = formatNumber(totalEnums);
      if (els.badgeWsPm) els.badgeWsPm.textContent = formatNumber(st.vehicle_mods_total || 0);
      if (els.badgeWsTp) els.badgeWsTp.textContent = formatNumber(totalTcFx);
      if (els.badgeWsLs) els.badgeWsLs.textContent = (st.max_wanted_stars || 6) + "\u2605 \u00b7 " + formatNumber(st.law_sandbox_natives || 63);
      if (els.badgeWsChs) els.badgeWsChs.textContent = formatNumber(st.cam_hud_streaming_natives || 100);

      if (els.wsCntExp) els.wsCntExp.textContent = formatNumber(st.explosion_tags || 0);
      if (els.wsCntRadio) els.wsCntRadio.textContent = formatNumber(st.radio_genres || 0);
      if (els.wsCntAttach) els.wsCntAttach.textContent = formatNumber(st.weapon_attach_points || 0);
      if (els.wsCntDmg) els.wsCntDmg.textContent = formatNumber(st.damage_types || 0);
      if (els.wsCntFire) els.wsCntFire.textContent = formatNumber(st.fire_types || 0);
      if (els.wsCntEaNatives) {
        const eaNatCount = ((data.explosions_audio.explosions.natives || []).length)
          + ((data.explosions_audio.radio.natives || []).length)
          + ((data.explosions_audio.weapons.natives || []).length);
        els.wsCntEaNatives.textContent = formatNumber(eaNatCount);
      }

      if (els.wsCntMods) els.wsCntMods.textContent = formatNumber(st.vehicle_mods_total || 0);
      if (els.wsCntSwapNat) els.wsCntSwapNat.textContent = formatNumber((st.player_swap_natives || 0) + (st.perschar_natives || 0));
      if (els.wsCntModNat) els.wsCntModNat.textContent = formatNumber(st.vehicle_mod_natives || 0);
      if (els.wsCntPeds) els.wsCntPeds.textContent = formatNumber(st.ped_models_verified || 0);

      if (els.wsCntTc) els.wsCntTc.textContent = formatNumber(st.timecycle_hashes || 0);
      if (els.wsCntFx) els.wsCntFx.textContent = formatNumber(st.animpostfx_stack_hashes || 0);
      if (els.wsCntTcFxNat) els.wsCntTcFxNat.textContent = formatNumber((st.timecycle_natives || 0) + (st.postfx_natives || 0));
      if (els.wsCntIntNat) {
        const intCount = (st.ipl_natives || 0) + (st.interior_natives || 0) + ((data.timecycles_props.interiors.entity_sets || []).length);
        els.wsCntIntNat.textContent = formatNumber(intCount);
      }
      if (els.wsCntPropNat) {
        const propCount = (st.object_natives || 0) + (st.propset_natives || 0) + (st.verified_props_archetypes || 0);
        els.wsCntPropNat.textContent = formatNumber(propCount);
      }

      if (data.law_sandbox) {
        const ls = data.law_sandbox;
        const structCount = (st.cped_c4a_fields || 0) + (st.cped_c4a_law_flags || 0) + (st.cincident_fields || 0);
        const enumValCount = (ls.enums || []).reduce(function (acc, e) { return acc + (e.cnt || 0); }, 0);
        const remCount = (ls.removed_gtav || []).length + (ls.globals || []).length;
        if (els.wsCntLsWanted) els.wsCntLsWanted.textContent = formatNumber(st.law_wanted_natives || 0);
        if (els.wsCntLsSandbox) els.wsCntLsSandbox.textContent = formatNumber(st.sandbox_natives || 0);
        if (els.wsCntLsStructs) els.wsCntLsStructs.textContent = formatNumber(structCount);
        if (els.wsCntLsEnums) els.wsCntLsEnums.textContent = formatNumber(enumValCount);
        if (els.wsCntLsRemoved) els.wsCntLsRemoved.textContent = formatNumber(remCount);
      }

      if (data.cam_hud_streaming) {
        const chs = data.cam_hud_streaming;
        if (els.wsCntChsCam) els.wsCntChsCam.textContent = formatNumber(st.camera_natives || 0);
        if (els.wsCntChsHud) els.wsCntChsHud.textContent = formatNumber(st.hud_map_natives || 0);
        if (els.wsCntChsStr) els.wsCntChsStr.textContent = formatNumber(st.streaming_natives || 0);
        if (els.wsCntChsHashes) els.wsCntChsHashes.textContent = formatNumber(st.cracked_color_blip_hashes || 10);
        if (els.wsCntChsRemoved) els.wsCntChsRemoved.textContent = formatNumber((chs.removed_gtav || []).length);
      }

      renderWorldExplosionsAudio();
      renderWorldPlayerModsStatic();
      renderWorldPlayerMods();
      renderWorldTimecyclesPropsStatic();
      renderWorldTimecyclesProps();
      renderWorldLawSandboxStatic();
      renderWorldLawSandbox();
      renderWorldCamHudStreamingStatic();
      renderWorldCamHudStreaming();
    } catch (err) {
      const errHtml = '<div class="empty-state"><h3>Failed to load World &amp; Systems index</h3><p>' + escapeHtml(err.message) + "</p></div>";
      if (els.wsEaList) els.wsEaList.innerHTML = errHtml;
      if (els.wsPmList) els.wsPmList.innerHTML = errHtml;
      if (els.wsTpList) els.wsTpList.innerHTML = errHtml;
      if (els.wsLsList) els.wsLsList.innerHTML = errHtml;
      if (els.wsChsList) els.wsChsList.innerHTML = errHtml;
    }
  }

  initTheme();
  initTabs();
  initLightbox();
  initBrowserEvents();
  initAssetsEvents();
  initEcsEvents();
  initWorldSystemsEvents();

  loadNativeIndex();
  loadAssetsIndex();
  loadEcsIndex();
  loadWorldSystemsIndex();
})();

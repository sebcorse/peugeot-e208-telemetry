// e-2008 trips: a Lovelace card for Home Assistant (docs/home-assistant.md). A chosen day: its trips drawn on a map,
// and listed. In English, or in French when Home Assistant is.
// Data: Home Assistant's history (10 days, the recorder's default), read over the session's websocket. This file is
// served without login under /local/: no data, no place, no entity id in it (they come from the card's
// configuration, stored in the dashboard).
//
//   type: custom:e2008-trips-card
//   tracker: device_tracker.x   positions of the reports, one per report
//   trace: sensor.x             GPS trace: attribute points [[t, lat, lon], ...]
//   soc: sensor.x               SOC read on the car, for what each trip used (optional)
//   roads: rest_command.x       roads (optional): see roadsFor(); without it, straight lines
//   height: 60vh                map height (optional, 420px by default)
//   age: fix_age_s              attribute of the tracker with the age of its position, in seconds (optional)
//   tiles, tiles_credit, tiles_referrer    another map background (optional): see below
//
// Roads: an OSRM server of your own (server/osrm/), on the machine that runs Home Assistant, reached through the
// rest_command above (fields kind, points, options). The positions never leave the house: no outside service is
// asked.
//
// Map: Leaflet 1.9.4, copied next to this file (leaflet/), and by default the tiles of the French IGN's "Plan IGN"
// (Geoplateforme, open licence, no key), darkened by a filter in a dark theme. They cover France only: elsewhere,
// set tiles to another background. The tiles are asked without a Referer: the address of this Home Assistant is
// never sent to the tile server. OpenStreetMap's own servers refuse that ("Access blocked" tiles) and need
// tiles_referrer: origin, which does send it:
//   tiles: https://tile.openstreetmap.org/{z}/{x}/{y}.png
//   tiles_credit: '&copy; <a href="https://www.openstreetmap.org/copyright">OpenStreetMap</a>'
//   tiles_referrer: origin

const LEAFLET = "/local/e2008/leaflet/";
const LEAFLET_VERSION = "1.9.4";
const DAY_MS = 86400000;
const KEEP_DAYS = 10;            // recorder purge_keep_days (default)
const TRIP_GAP_S = 20 * 60;      // a pause longer than this ends a trip
const TRIP_MIN_M = 300;          // less is GPS wander, or the car moved in the yard
const STILL_M = 150;             // departure: last point this close to the first; arrival: first this close to the last
const STEP_M = 40;               // nearer than this to the last point kept: waiting, or GPS wander
const MATCH_RADIUS_M = 25;       // rough accuracy of a fix given to the road matching
const END_ROAD_M = 60;           // farther than this from the road matched, a parked car is reached along the roads
const COLORS = ["#1e88e5", "#e53935", "#43a047", "#fb8c00", "#8e24aa", "#00acc1", "#6d4c41", "#3949ab"];
const TILES = "https://data.geopf.fr/wmts?SERVICE=WMTS&REQUEST=GetTile&VERSION=1.0.0" +
  "&LAYER=GEOGRAPHICALGRIDSYSTEMS.PLANIGNV2&STYLE=normal&TILEMATRIXSET=PM_0_19&FORMAT=image/png" +
  "&TILEMATRIX={z}&TILEROW={y}&TILECOL={x}";
const TILES_CREDIT = '&copy; <a href="https://cartes.gouv.fr/rechercher-une-donnee/dataset/IGNF_PLAN-IGN">IGN</a> – Plan IGN';
const ROADS_CREDIT = '&copy; <a href="https://www.openstreetmap.org/copyright">OpenStreetMap</a>';

const TEXTS = {
  en: {
    locale: "en-GB",
    title: "Trips",
    previous: "Previous day with trips",
    next: "Next day with trips",
    noHistory: "History unreadable: ",
    noMap: "Map unavailable: ",
    noAnswer: "no answer",
    tooOld: (days, date) => `Home Assistant keeps ${days} days of history only: nothing before ${date}.`,
    noTrip: "No trip recorded that day.",
    loading: "Loading…",
    trips: (n) => `${n} trip${n > 1 ? "s" : ""}`,
    roads: "roads ",
    guess: (t) => `Assumed, before the first GPS point (${t})`,
    departure: "Departure ",
    arrival: "Arrival ",
    arrived: "arrived ",
    about: "about ",
    before: "before ",
    dotted: (km, t) => `dotted: ${km} km assumed before the first GPS point (${t})`,
    dottedAll: "dotted: assumed way, trip not followed",
    rough: "rough line (one position per report)",
    noRoads: "straight lines: road service unreachable",
  },
  fr: {
    locale: "fr-FR",
    title: "Trajets",
    previous: "Jour précédent avec des trajets",
    next: "Jour suivant avec des trajets",
    noHistory: "Historique illisible : ",
    noMap: "Carte indisponible : ",
    noAnswer: "pas de réponse",
    tooOld: (days, date) => `Home Assistant ne garde que ${days} jours d'historique : rien avant le ${date}.`,
    noTrip: "Aucun trajet enregistré ce jour-là.",
    loading: "Chargement…",
    trips: (n) => `${n} trajet${n > 1 ? "s" : ""}`,
    roads: "routes ",
    guess: (t) => `Supposé, avant le premier point GPS (${t})`,
    departure: "Départ ",
    arrival: "Arrivée ",
    arrived: "arrivée ",
    about: "vers ",
    before: "avant ",
    dotted: (km, t) => `pointillés : ${km} km supposés avant le premier point GPS (${t})`,
    dottedAll: "pointillés : chemin supposé, trajet non suivi",
    rough: "tracé approximatif (une position par rapport)",
    noRoads: "lignes droites : service de routes injoignable",
  },
};
const textsFor = (language) => TEXTS[String(language || "en").slice(0, 2)] || TEXTS.en;

// ---------------------------------------------------------------- data (pure, tested with node)

const pad2 = (n) => String(n).padStart(2, "0");
const dayKey = (d) => `${d.getFullYear()}-${pad2(d.getMonth() + 1)}-${pad2(d.getDate())}`;
const startOfDay = (d) => new Date(d.getFullYear(), d.getMonth(), d.getDate());
const fromKey = (k) => {
  const [y, m, d] = k.split("-").map(Number);
  return new Date(y, m - 1, d);
};
const hhmm = (t) => {
  const d = new Date(t * 1000);
  return `${pad2(d.getHours())}:${pad2(d.getMinutes())}`;
};
const dec = (v, digits, locale) =>
  v.toLocaleString(locale, { minimumFractionDigits: digits, maximumFractionDigits: digits });
const duration = (s) => {
  const m = Math.max(1, Math.round(s / 60));
  return m < 60 ? `${m} min` : `${Math.floor(m / 60)} h ${pad2(m % 60)}`;
};

function distM(a, b) {
  const k = Math.PI / 180;
  const dLat = (b.lat - a.lat) * k;
  const dLon = (b.lon - a.lon) * k;
  const s = Math.sin(dLat / 2) ** 2 + Math.cos(a.lat * k) * Math.cos(b.lat * k) * Math.sin(dLon / 2) ** 2;
  return 2 * 6371000 * Math.asin(Math.min(1, Math.sqrt(s)));
}

// Points from the history ({entity_id: [{s, a, lu}, ...]}): the report positions (tracker, the fix's age
// taken off) and the trace, deduplicated, oldest first. src: "r" report, "t" trace.
function pointsFrom(hist, cfg) {
  const out = new Map();
  const add = (t, lat, lon, src) => {
    if (!Number.isFinite(t) || !Number.isFinite(lat) || !Number.isFinite(lon)) return;
    if (Math.abs(lat) > 90 || Math.abs(lon) > 180 || (lat === 0 && lon === 0)) return;
    const key = `${Math.round(t)}|${lat.toFixed(5)}|${lon.toFixed(5)}`;
    if (!out.has(key)) out.set(key, { t, lat, lon, src });
  };
  const ageKey = cfg.age || "fix_age_s";
  for (const row of (cfg.tracker && hist[cfg.tracker]) || []) {
    const a = row.a || {};
    // At home the report sends no position: Home Assistant keeps the last one, under the new time and without its
    // age. Not a point: it would draw a false round trip at each return.
    if (a.latitude == null || a.longitude == null || a[ageKey] == null) continue;
    add(Number(row.lu) - (Number(a[ageKey]) || 0), Number(a.latitude), Number(a.longitude), "r");
  }
  for (const row of (cfg.trace && hist[cfg.trace]) || []) {
    const pts = row.a && Array.isArray(row.a.points) ? row.a.points : [];
    for (const p of pts) {
      if (Array.isArray(p) && p.length >= 3) add(Number(p[0]), Number(p[1]), Number(p[2]), "t");
    }
  }
  return [...out.values()].sort((x, y) => x.t - y.t);
}

function socRows(hist, cfg) {
  return ((cfg.soc && hist[cfg.soc]) || [])
    .map((r) => ({ t: Number(r.lu), v: parseFloat(r.s) }))
    .filter((r) => Number.isFinite(r.t) && Number.isFinite(r.v));
}

// The points that count: without the time spent still at either end (GPS running at a standstill, positions of a
// parked car), the waits and the GPS wander in between.
function pathOf(pts) {
  let s = 0;
  while (s + 1 < pts.length && distM(pts[0], pts[s + 1]) < STILL_M) s++;
  let e = pts.length - 1;
  while (e - 1 > s && distM(pts[pts.length - 1], pts[e - 1]) < STILL_M) e--;
  const path = [pts[s]];
  for (let i = s + 1; i <= e; i++) {
    if (i === e || distM(path[path.length - 1], pts[i]) >= STEP_M) path.push(pts[i]);
  }
  return path;
}

const lengthM = (pts) => pts.reduce((m, p, i) => (i ? m + distM(pts[i - 1], p) : 0), 0);

// Trips: points no more than TRIP_GAP_S apart, going TRIP_MIN_M at least from where they start.
// The box sleeps while the car is parked and sees it on up to a minute later, then needs a GPS fix: a first point far
// from the last known position means that the trip started there.
//   from   that last known position, null if the trip was seen from its start
//   path   the points that count; only one when the car was already parked again at the first of them
//   b      where the car stands at the end
//   start  time of the first point of the path (the car left before if there is a from)
function tripsFrom(points, socs) {
  const trips = [];
  let cur = [];
  let before = null;
  const close = () => {
    if (!cur.length) return;
    const pts = cur;
    cur = [];
    const from = before && distM(before, pts[0]) >= STILL_M ? before : null;
    before = pts[pts.length - 1];
    const a = from || pts[0];
    if (!pts.some((p) => distM(a, p) >= TRIP_MIN_M)) return;
    const path = pathOf(pts);
    const b = pts[pts.length - 1];
    const start = path.length > 1 ? path[0].t : pts[0].t;
    const end = path.length > 1 ? path[path.length - 1].t : pts[0].t;
    const first = socs.find((r) => r.t >= start - 120 && r.t <= end + 900);
    const last = [...socs].reverse().find((r) => r.t >= start && r.t <= end + 900);
    trips.push({
      from,
      a,
      b,
      path,
      start,
      end,
      m: (from ? 0 : distM(a, path[0])) + lengthM(path) + distM(path[path.length - 1], b),
      mBefore: from ? distM(from, path[0]) : 0,
      traced: pts.some((p) => p.src === "t"),
      socStart: first ? first.v : null,
      socEnd: last ? last.v : null,
    });
  };
  for (const p of points) {
    if (cur.length && p.t - cur[cur.length - 1].t > TRIP_GAP_S) close();
    cur.push(p);
  }
  close();
  return trips;
}

// A trip on the roads. ask(kind, points, options) returns the answer of an OSRM server ("match" or "route").
//   line    the way driven: the points matched to the roads, [[lat, lon], ...], up to where the car stands
//   dots    the points of the path moved onto it
//   before  the way from the last known position to the first point: the quickest one that arrives in the car's
//           direction. Nobody saw it: a guess, drawn dashed. sBefore: its duration in seconds
// null fields: not found, the straight lines stay. Throws when the server does not answer.
// Ends of the line: pathOf leaves out the points near where the car stood, so the line matched stops up to some 150 m
// short of it. A straight line over that distance cuts across houses and fields: the way to the car follows the roads
// to the nearest one, then goes straight (a yard, a car park), unless the roads make a long detour.
async function roadsFor(trip, ask) {
  const at = (lat, lon) => `${lon.toFixed(5)},${lat.toFixed(5)}`;
  const ll = (c) => [c[1], c[0]];
  const gap = (x, y) => distM({ lat: x[0], lon: x[1] }, { lat: y[0], lon: y[1] });
  const { path, from, a, b } = trip;
  const out = { line: null, dots: null, m: null, before: null, mBefore: null, sBefore: null };
  let goal = [path[0].lat, path[0].lon];
  let bearing = null;
  let line = null;
  let m = 0;
  if (path.length > 1) {
    let t = 0;
    const times = path.map((p) => (t = Math.max(Math.round(p.t), t + 1)));
    const r = await ask("match", path.map((p) => at(p.lat, p.lon)).join(";"),
      `gaps=ignore&radiuses=${path.map(() => MATCH_RADIUS_M).join(";")}&timestamps=${times.join(";")}`);
    const parts = (r.code === "Ok" && r.matchings) || [];
    const found = (r.code === "Ok" && r.tracepoints) || [];
    m = parts.reduce((sum, x) => sum + x.distance, 0);
    // Points left out or a way much longer than the points: matched to the wrong roads, straight lines are better.
    if (parts.length && found.filter(Boolean).length >= 0.7 * path.length && m <= 3 * lengthM(path) + 500) {
      line = parts.flatMap((x) => x.geometry.coordinates.map(ll));
      const ahead = line.find((p) => gap(line[0], p) >= 20);
      if (found[0]) goal = ll(found[0].location);
      if (found[0] && ahead) {
        const k = Math.PI / 180;
        const y = (ahead[1] - line[0][1]) * Math.cos(line[0][0] * k);
        bearing = Math.round((Math.atan2(y, ahead[0] - line[0][0]) / k + 360) % 360) % 360;
      }
      out.dots = path.map((p, i) => (found[i] ? ll(found[i].location) : [p.lat, p.lon]));
    }
  }
  if (from) {
    const pts = `${at(from.lat, from.lon)};${at(goal[0], goal[1])}`;
    let r = await ask("route", pts, bearing == null ? "" : `bearings=;${bearing},60`);
    if (r.code !== "Ok" && bearing != null) r = await ask("route", pts, "");
    if (r.code === "Ok" && r.routes && r.routes.length) {
      out.before = [[from.lat, from.lon], ...r.routes[0].geometry.coordinates.map(ll)];
      out.mBefore = r.routes[0].distance;
      out.sBefore = r.routes[0].duration;
    }
  }
  if (line) {
    // The way between the line and where the car stood: [points], its length; on the roads, or the straight line.
    const toCar = async (p, q) => {
      const straight = gap(p, q);
      if (straight > END_ROAD_M) {
        const r = await ask("route", `${at(p[0], p[1])};${at(q[0], q[1])}`, "");
        const w = r.code === "Ok" && r.routes && r.routes[0];
        const c = w && w.geometry && w.geometry.coordinates.length ? w.geometry.coordinates.map(ll) : null;
        if (c && w.distance <= 3 * straight + 200) {
          const pts = [p, ...c, q];
          return { pts, m: gap(p, c[0]) + w.distance + gap(c[c.length - 1], q) };
        }
      }
      return { pts: [p, q], m: straight };
    };
    const head = from ? null : await toCar([a.lat, a.lon], line[0]);
    const tail = await toCar(line[line.length - 1], [b.lat, b.lon]);
    out.m = m + tail.m + (head ? head.m : 0);
    out.line = [...(head ? head.pts.slice(0, -1) : []), ...line, ...tail.pts.slice(1)];
  }
  return out;
}

// What the card shows of a trip, with the roads or without: departure and arrival (sure or not: "", "about",
// "before"), length, duration.
function figures(trip) {
  const r = trip.roads || {};
  const m = r.m != null ? r.m : trip.m;
  const mBefore = r.mBefore != null ? r.mBefore : trip.mBefore;
  const start = r.sBefore != null ? Math.max(trip.from.t, trip.start - r.sBefore) : trip.start;
  return {
    start,
    startWord: !trip.from ? "" : r.sBefore != null ? "about" : "before",
    end: trip.end,
    endWord: trip.path.length > 1 ? "" : "before",
    m: m + mBefore,
    mBefore,
    s: trip.end - start,
  };
}

// Same points, same roads: the answers are kept while the page is open.
const roadKey = (t) => [t.from ? t.from.t : "", t.start, t.end, t.path.length, t.b.t].join("|");

function tripsByDay(trips) {
  const by = new Map();
  for (const t of trips) {
    const k = dayKey(new Date(t.start * 1000));
    if (!by.has(k)) by.set(k, []);
    by.get(k).push(t);
  }
  return by;
}

if (typeof module !== "undefined") {
  module.exports = {
    pointsFrom, socRows, tripsFrom, tripsByDay, distM, pathOf, roadsFor, figures, textsFor, TEXTS,
  };
}

// ---------------------------------------------------------------- card

let leafletPromise = null;
function loadLeaflet() {
  if (window.L && window.L.map) return Promise.resolve(window.L);
  if (!leafletPromise) {
    leafletPromise = new Promise((resolve, reject) => {
      const s = document.createElement("script");
      s.src = `${LEAFLET}leaflet.js?v=${LEAFLET_VERSION}`;
      s.onload = () => (window.L && window.L.map ? resolve(window.L) : reject(new Error("leaflet.js")));
      s.onerror = () => {
        leafletPromise = null;
        reject(new Error("leaflet.js"));
      };
      document.head.appendChild(s);
    });
  }
  return leafletPromise;
}

const STYLE = `
  :host { display: block; }
  ha-card { overflow: hidden; }
  .head { display: flex; align-items: center; justify-content: space-between; gap: 8px; flex-wrap: wrap;
          padding: 12px 16px 4px; }
  .title { font-size: 1.25em; font-weight: 500; color: var(--primary-text-color); }
  .nav { display: flex; align-items: center; gap: 2px; }
  .nav button { background: none; border: none; cursor: pointer; color: var(--primary-color);
                font-size: 1.6em; line-height: 1; width: 40px; height: 40px; border-radius: 50%; }
  .nav button:hover:not([disabled]) { background: var(--secondary-background-color); }
  .nav button[disabled] { color: var(--disabled-text-color, #9e9e9e); cursor: default; }
  .date { font: inherit; color: var(--primary-text-color); background: var(--card-background-color);
          border: 1px solid var(--divider-color); border-radius: 8px; padding: 6px 8px; color-scheme: light dark; }
  .summary { padding: 0 16px 10px; color: var(--secondary-text-color); }
  .map { position: relative; z-index: 0; height: 420px; min-height: 240px; background: var(--secondary-background-color); }
  .map.dark .leaflet-tile-pane { filter: invert(1) hue-rotate(180deg) brightness(0.9) contrast(0.9); }
  .map.dark .leaflet-container { background: #1c1c1c; }
  .list { padding: 4px 0 8px; }
  .trip { display: grid; grid-template-columns: 14px auto 1fr; align-items: center; column-gap: 12px;
          row-gap: 2px; padding: 8px 16px; cursor: pointer; }
  .trip:hover, .trip.on { background: var(--secondary-background-color); }
  .dot { width: 12px; height: 12px; border-radius: 50%; grid-row: span 2; }
  .when { font-weight: 500; color: var(--primary-text-color); }
  .what { color: var(--primary-text-color); text-align: right; }
  .more { grid-column: 2 / 4; color: var(--secondary-text-color); font-size: 0.9em; }
  .status { padding: 0 16px 12px; color: var(--error-color); }
  .status:empty { display: none; }
`;

// HTMLElement only in a browser: node loads this file for the tests of the functions above.
const CardBase = typeof HTMLElement !== "undefined" ? HTMLElement : class {};

class E2008TripsCard extends CardBase {
  setConfig(config) {
    if (!config || (!config.tracker && !config.trace)) throw new Error("Set tracker or trace");
    this._config = { height: "420px", ...config };
    this._roadCache = new Map();
    if (this._root) this._root.querySelector(".map").style.height = this._config.height;
  }

  getCardSize() {
    return 12;
  }

  getGridOptions() {
    return { columns: "full", rows: "auto" };
  }

  set hass(hass) {
    const first = !this._hass;
    this._hass = hass;
    this._t = textsFor(hass.locale?.language || hass.language);
    if (!this._root) this._build();
    const stamp = [this._config.tracker, this._config.trace].map((e) => (e && hass.states[e]?.last_updated) || "").join("|");
    if (first) {
      this._stamp = stamp;
      this._day = dayKey(new Date());
      this._refresh(true);
      return;
    }
    if (stamp !== this._stamp) {
      this._stamp = stamp;             // a new report: read the history again shortly (it is written by then)
      clearTimeout(this._refreshTimer);
      this._refreshTimer = setTimeout(() => this._refresh(false), 15000);
    }
    if (this._map && Boolean(hass.themes?.darkMode) !== this._tilesDark) this._setTiles();
  }

  _build() {
    this._root = this.attachShadow({ mode: "open" });
    this._root.innerHTML = `
      <link rel="stylesheet" href="${LEAFLET}leaflet.css?v=${LEAFLET_VERSION}">
      <style>${STYLE}</style>
      <ha-card>
        <div class="head">
          <div class="title">${this._t.title}</div>
          <div class="nav">
            <button class="prev" title="${this._t.previous}">&#8249;</button>
            <input class="date" type="date">
            <button class="next" title="${this._t.next}">&#8250;</button>
          </div>
        </div>
        <div class="summary"></div>
        <div class="map"></div>
        <div class="list"></div>
        <div class="status"></div>
      </ha-card>`;
    this._root.querySelector(".map").style.height = this._config.height;
    this._root.querySelector(".prev").addEventListener("click", () => this._step(-1));
    this._root.querySelector(".next").addEventListener("click", () => this._step(1));
    this._root.querySelector(".date").addEventListener("change", (ev) => {
      if (ev.target.value) this._show(ev.target.value);
    });
    this._root.querySelector(".list").addEventListener("click", (ev) => {
      const row = ev.target.closest(".trip");
      if (row) this._focus(Number(row.dataset.i));
    });
  }

  _dec(v, digits) {
    return dec(v, digits, this._t.locale);
  }

  // "about 14:32": the word of figures() before the time.
  _at(word, t) {
    return `${word ? this._t[word] : ""}${hhmm(t)}`;
  }

  _status(text) {
    this._root.querySelector(".status").textContent = text;
  }

  async _refresh(pickDay) {
    const seq = (this._seq = (this._seq || 0) + 1);
    const now = new Date();
    const start = new Date(startOfDay(now).getTime() - KEEP_DAYS * DAY_MS);
    try {
      const ids = [this._config.tracker, this._config.trace, this._config.soc].filter(Boolean);
      const hist = await this._hass.callWS({
        type: "history/history_during_period",
        start_time: start.toISOString(),
        end_time: now.toISOString(),
        entity_ids: ids,
        include_start_time_state: false,
        significant_changes_only: false,
        minimal_response: false,
        no_attributes: false,
      });
      if (seq !== this._seq) return;
      this._windowStart = start;
      this._points = pointsFrom(hist, this._config);
      this._byDay = tripsByDay(tripsFrom(this._points, socRows(hist, this._config)));
      if (pickDay && !this._byDay.has(this._day)) {
        const days = [...this._byDay.keys()].sort();
        if (days.length) this._day = days[days.length - 1];
      }
      this._status("");
      await this._show(this._day, true);
    } catch (err) {
      if (seq === this._seq) this._status(this._t.noHistory + ((err && err.message) || err));
    }
  }

  _step(dir) {
    const today = dayKey(new Date());
    const days = [...(this._byDay || new Map()).keys()].sort();
    let k = null;
    if (dir < 0) k = days.filter((d) => d < this._day).pop() || null;
    else k = days.find((d) => d > this._day) || (this._day < today ? today : null);
    if (k) this._show(k);
  }

  async _show(day, keepFocus) {
    this._day = day;
    if (!keepFocus) this._focused = null;
    const today = dayKey(new Date());
    const days = [...(this._byDay || new Map()).keys()].sort();
    const date = this._root.querySelector(".date");
    date.max = today;
    date.value = day;
    this._root.querySelector(".prev").disabled = !days.some((d) => d < day);
    this._root.querySelector(".next").disabled = !(days.some((d) => d > day) || day < today);
    const trips = (this._byDay && this._byDay.get(day)) || [];
    trips.forEach((t) => {
      if (!t.roads) t.roads = this._roadCache.get(roadKey(t));    // the trips that did not change
    });
    const ask = Boolean(this._config.roads) && trips.some((t) => !t.roads);
    // A new report of the day on screen, once a minute during a trip: the former drawing stays until the roads answer
    // (no straight lines for a moment), and the map where it was put by hand.
    const later = ask && Boolean(keepFocus) && this._shownDay === day;
    const summary = this._root.querySelector(".summary");
    if (this._windowStart && fromKey(day) < this._windowStart) {
      summary.textContent = this._t.tooOld(KEEP_DAYS, this._windowStart.toLocaleDateString(this._t.locale));
    } else if (!trips.length) {
      summary.textContent = this._byDay ? this._t.noTrip : this._t.loading;
    } else if (!later) {
      this._summarize(trips);
    }
    try {
      await this._ensureMap();
    } catch (err) {
      this._status(this._t.noMap + ((err && err.message) || err));
      return;
    }
    if (!later) {
      this._draw(trips, keepFocus && this._moved);
      this._renderList(trips);
    }
    if (ask) await this._addRoads(day, trips);
  }

  _summarize(trips) {
    if (!trips.length) return;
    const f = trips.map(figures);
    const km = f.reduce((sum, x) => sum + x.m, 0) / 1000;
    const s = f.reduce((sum, x) => sum + x.s, 0);
    this._root.querySelector(".summary").textContent =
      `${this._t.trips(trips.length)} · ${this._dec(km, 1)} km · ${duration(s)}`;
  }

  // The straight lines, or the drawing of the report before, are on the map: the roads replace them once known.
  async _addRoads(day, trips) {
    const seq = this._seq;
    const [domain, service] = this._config.roads.split(".");
    const ask = async (kind, points, options) => {
      const r = await this._hass.callWS({
        type: "call_service", domain, service, service_data: { kind, points, options }, return_response: true,
      });
      const c = r && r.response && r.response.content;
      if (!c || !c.code) throw new Error(this._t.noAnswer);
      return c;
    };
    await Promise.all(trips.filter((t) => !t.roads).map(async (t) => {
      try {
        t.roads = await roadsFor(t, ask);
        t.noRoads = false;
        this._roadCache.set(roadKey(t), t.roads);
      } catch (err) {
        t.noRoads = true;              // asked again at the next display
      }
    }));
    if (seq !== this._seq || day !== this._day) return;    // another day, or a new history, meanwhile
    this._draw(trips, this._moved);
    this._renderList(trips);
    this._summarize(trips);
  }

  async _ensureMap() {
    if (this._map) return;
    const L = await loadLeaflet();
    if (this._map) return;
    const el = this._root.querySelector(".map");
    const c = this._hass.config || {};
    this._map = L.map(el, { center: [c.latitude || 48, c.longitude || 8], zoom: 10 });
    this._layer = L.featureGroup().addTo(this._map);
    this._map.on("movestart", () => {
      if (!this._fitting) this._moved = true;    // by hand: the roads, a moment later, must not move the map again
    });
    this._setTiles();
    let wasEmpty = el.clientHeight === 0;
    new ResizeObserver(() => {
      this._map.invalidateSize();
      if (wasEmpty && el.clientHeight > 0) {
        wasEmpty = false;
        this._fitCurrent();            // drawn while hidden (another tab): fit again now that it has a size
      }
    }).observe(el);
  }

  _setTiles() {
    this._tilesDark = Boolean(this._hass.themes?.darkMode);
    this._root.querySelector(".map").classList.toggle("dark", this._tilesDark);
    if (!this._tiles) {
      const c = this._config;
      const credit = c.tiles ? c.tiles_credit || "" : TILES_CREDIT;
      this._tiles = window.L.tileLayer(c.tiles || TILES, {
        maxZoom: 19,
        attribution: c.roads ? `${credit}${credit ? ", " : ""}${this._t.roads}${ROADS_CREDIT}` : credit,
        referrerPolicy: c.tiles_referrer || "no-referrer",
      }).addTo(this._map);
    }
  }

  _draw(trips, keepView) {
    const L = window.L;
    this._shown = trips;
    this._shownDay = this._day;
    this._layer.clearLayers();
    trips.forEach((trip, i) => {
      const color = COLORS[i % COLORS.length];
      const r = trip.roads || {};
      const f = figures(trip);
      const ll = (p) => [p.lat, p.lon];
      trip.color = color;
      trip.lines = [];
      if (trip.from) {
        trip.lines.push(L.polyline(r.before || [ll(trip.from), ll(trip.path[0])],
          { color, weight: 4, dashArray: "1 9", lineCap: "round", lineJoin: "round" })
          .bindTooltip(this._t.guess(hhmm(trip.start)), { sticky: true }));
      }
      if (trip.path.length > 1) {
        trip.lines.push(L.polyline(r.line || [...(trip.from ? [] : [ll(trip.a)]), ...trip.path.map(ll), ll(trip.b)],
          { color, weight: 5, lineJoin: "round" }));
      }
      trip.lines.forEach((l) => l.on("click", () => this._focus(i)).addTo(this._layer));
      trip.dots = (trip.path.length > 1 ? trip.path : []).map((p, k) =>
        L.circleMarker(r.dots ? r.dots[k] : ll(p), { radius: 3, color, weight: 1, fillColor: color, fillOpacity: 1 })
          .bindTooltip(hhmm(p.t))
          .addTo(this._layer));
      trip.ends = [
        L.circleMarker(ll(trip.a), { radius: 7, color: "#ffffff", weight: 2, fillColor: color, fillOpacity: 1 })
          .bindTooltip(this._t.departure + this._at(f.startWord, f.start)).addTo(this._layer),
        L.circleMarker(ll(trip.b), { radius: 7, color, weight: 3, fillColor: "#ffffff", fillOpacity: 1 })
          .bindTooltip(this._t.arrival + this._at(f.endWord, f.end)).addTo(this._layer),
      ];
    });
    this._styleTrips(trips);
    if (trips.length) {
      if (!keepView) this._fit(this._focused != null && trips[this._focused] ? [trips[this._focused]] : trips);
    } else if (!this._everFitted && this._points && this._points.length) {
      const p = this._points[this._points.length - 1];
      this._fitting = true;
      this._map.setView([p.lat, p.lon], 12);   // a day without trips: where the car was last seen
      this._fitting = false;
    }
  }

  _fit(trips) {
    const bounds = window.L.latLngBounds([]);
    trips.forEach((t) => [...t.lines, ...t.ends].forEach((x) => bounds.extend(x.getBounds ? x.getBounds() : x.getLatLng())));
    if (!bounds.isValid()) return;
    this._fitting = true;
    this._map.fitBounds(bounds, { padding: [28, 28], maxZoom: 16, animate: false });
    this._fitting = false;
    this._moved = false;
    this._everFitted = true;
  }

  _fitCurrent() {
    const trips = this._shown || [];
    if (trips.length) this._fit(this._focused != null && trips[this._focused] ? [trips[this._focused]] : trips);
  }

  _styleTrips(trips) {
    trips.forEach((t, j) => {
      const on = this._focused == null || this._focused === j;
      t.lines.forEach((l) => l.setStyle({
        opacity: on ? 0.9 : 0.15, weight: (l.options.dashArray ? 4 : 5) + (this._focused === j ? 2 : 0),
      }));
      t.dots.forEach((d) => d.setStyle({ opacity: on ? 1 : 0.15, fillOpacity: on ? 1 : 0.15 }));
      t.ends.forEach((d) => d.setStyle({ opacity: on ? 1 : 0.15, fillOpacity: on ? 1 : 0.15 }));
    });
  }

  _focus(i) {
    const trips = this._shown || [];
    if (!trips[i]) return;
    this._focused = this._focused === i ? null : i;
    this._styleTrips(trips);
    this._fit(this._focused == null ? trips : [trips[i]]);
    this._renderList(trips);
  }

  _renderList(trips) {
    const list = this._root.querySelector(".list");
    list.textContent = "";
    trips.forEach((t, i) => {
      const f = figures(t);
      const row = document.createElement("div");
      row.className = `trip${this._focused === i ? " on" : ""}`;
      row.dataset.i = String(i);
      const dot = document.createElement("span");
      dot.className = "dot";
      dot.style.background = t.color;
      const when = document.createElement("span");
      when.className = "when";
      when.textContent = t.path.length > 1
        ? `${this._at(f.startWord, f.start)} → ${hhmm(f.end)}`
        : this._t.arrived + this._at(f.endWord, f.end);
      const what = document.createElement("span");
      what.className = "what";
      what.textContent = `${this._dec(f.m / 1000, 1)} km${f.s > 0 ? ` · ${duration(f.s)}` : ""}`;
      const more = document.createElement("span");
      more.className = "more";
      const bits = [];
      if (t.from) {
        bits.push(t.path.length > 1
          ? this._t.dotted(this._dec(f.mBefore / 1000, 1), hhmm(t.start))
          : this._t.dottedAll);
      }
      if (t.socStart != null && t.socEnd != null) {
        const d = t.socEnd - t.socStart;
        const sign = d > 0 ? "+" : d < 0 ? "−" : "";
        bits.push(`SOC ${this._dec(t.socStart, 1)} → ${this._dec(t.socEnd, 1)} % (${sign}${this._dec(Math.abs(d), 1)})`);
      }
      if (!t.traced && t.path.length > 1) bits.push(this._t.rough);
      if (t.noRoads) bits.push(this._t.noRoads);
      more.textContent = bits.join(" · ");
      row.append(dot, when, what);
      if (bits.length) row.append(more);
      list.append(row);
    });
  }
}

if (typeof HTMLElement !== "undefined" && !customElements.get("e2008-trips-card")) {
  customElements.define("e2008-trips-card", E2008TripsCard);
  window.customCards = window.customCards || [];
  window.customCards.push({
    type: "e2008-trips-card",
    name: "e-2008 trips",
    description: "The trips of a chosen day, on a map and in a list.",
  });
}

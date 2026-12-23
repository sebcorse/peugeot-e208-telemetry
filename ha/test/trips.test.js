// Tests of the trips card's data functions, with made-up positions: node --test ha/test/*.test.js
const test = require("node:test");
const assert = require("node:assert/strict");
const { pointsFrom, tripsFrom, pathOf, roadsFor, figures, distM, textsFor, TEXTS } = require("../www/e2008/trips-card.js");

const LAT = 45, LON = 0;                                    // anywhere
const KLAT = 111195, KLON = 111195 * Math.cos((45 * Math.PI) / 180);
const pt = (t, east, north, src = "t") => ({ t, lat: LAT + north / KLAT, lon: LON + east / KLON, src });
const near = (v, w, tol) => assert.ok(Math.abs(v - w) <= tol, `${v} is not within ${tol} of ${w}`);

test("a report from home carries no position: the last one kept by Home Assistant is not a point", () => {
  const a = { latitude: 45.01, longitude: 0.01, gps_accuracy: 5 };
  const hist = {
    "device_tracker.x": [
      { s: "not_home", a: { ...a, fix_age_s: 12 }, lu: 1000 },
      { s: "home", a, lu: 1200 },
      { s: "not_home", a: {}, lu: 1300 },
    ],
    "sensor.t": [{ s: "2", a: { points: [[1100, 45.001, 0.001], [1130, 45.0005, 0.0005], ["x"]] }, lu: 1200 }],
  };
  const p = pointsFrom(hist, { tracker: "device_tracker.x", trace: "sensor.t" });
  assert.deepEqual(p.map((x) => [x.t, x.src]), [[988, "r"], [1100, "t"], [1130, "t"]]);
});

test("the attribute with the position's age can be named otherwise", () => {
  const hist = { "device_tracker.x": [{ s: "not_home", a: { latitude: 45, longitude: 0.1, other: 30 }, lu: 1000 }] };
  assert.equal(pointsFrom(hist, { tracker: "device_tracker.x" }).length, 0);
  assert.deepEqual(pointsFrom(hist, { tracker: "device_tracker.x", age: "other" }).map((x) => x.t), [970]);
});

test("texts: French for a French Home Assistant, English otherwise, no text missing in either", () => {
  assert.equal(textsFor("fr").title, "Trajets");
  assert.equal(textsFor("fr-CA").title, "Trajets");
  assert.equal(textsFor("de").title, "Trips");
  assert.equal(textsFor(undefined).title, "Trips");
  assert.deepEqual(Object.keys(TEXTS.fr), Object.keys(TEXTS.en));
});

test("GPS wander at a standstill is no trip, however long", () => {
  const pts = Array.from({ length: 40 }, (_, i) => pt(1000 + 60 * i, (i % 2) * 80, 0));
  assert.equal(tripsFrom(pts, []).length, 0);
});

test("a trip seen from its start: waits and wander left out", () => {
  const pts = [pt(0, 0, 0), pt(300, 20, 0), pt(600, 10, 10),            // parked, then
    pt(630, 400, 0), pt(660, 900, 0), pt(700, 910, 5), pt(730, 905, 0), // a wait at a light
    pt(760, 1500, 0), pt(790, 2000, 0), pt(1200, 2010, 0), pt(1800, 1995, 0)];   // parked again
  const [t, ...rest] = tripsFrom(pts, [{ t: 640, v: 60 }, { t: 1200, v: 58.5 }]);
  assert.equal(rest.length, 0);
  assert.equal(t.from, null);
  assert.deepEqual([t.start, t.end], [600, 790]);
  assert.deepEqual(t.path.map((p) => p.t), [600, 630, 660, 760, 790]);
  near(t.m, 2000, 40);
  assert.deepEqual([t.socStart, t.socEnd], [60, 58.5]);
  assert.deepEqual([figures(t).start, figures(t).startWord], [600, ""]);
});

test("first point far from the last known position: the trip starts there", () => {
  const home = [pt(0, 0, 0), pt(100, 5, 5)];
  const drive = Array.from({ length: 12 }, (_, i) => pt(40000 + 30 * i, 2500 + 400 * i, 0));
  const back = Array.from({ length: 10 }, (_, i) => pt(60000 + 30 * i, 6900 - 700 * i, 0));
  const [t, u] = tripsFrom([...home, ...drive, ...back], []);
  assert.equal(t.from.t, 100);
  assert.equal(t.a, t.from);
  near(t.mBefore, 2495, 10);
  near(t.m, 4400, 5);
  assert.deepEqual([figures(t).startWord, figures(t).start], ["before", 40000]);
  near(figures(t).m, 6895, 15);
  assert.equal(u.from, null);                                // starts where the last one ended
});

test("already parked again at the first point: a trip nobody followed", () => {
  const [t] = tripsFrom([pt(0, 0, 0), pt(50000, 3000, 0), pt(50600, 3010, 0)], []);
  assert.equal(t.path.length, 1);
  assert.equal(t.from.t, 0);
  assert.deepEqual([t.start, t.end], [50000, 50000]);
  assert.equal(figures(t).endWord, "before");
});

test("a short group next to the last known position is no trip", () => {
  assert.equal(tripsFrom([pt(0, 0, 0), pt(50000, 100, 0), pt(50600, 140, 0), pt(90000, 20, 0)], []).length, 0);
});

test("pathOf keeps both ends", () => {
  const p = pathOf([pt(0, 0, 0), pt(30, 500, 0), pt(60, 520, 0), pt(90, 530, 0)]);
  assert.deepEqual(p.map((x) => x.t), [0, 30]);
  assert.deepEqual(pathOf([pt(0, 0, 0)]).map((x) => x.t), [0]);
});

// A road along the east-west axis, 10 m north of the points.
const onRoad = (p) => [p.lon, p.lat + 10 / KLAT];
function server(over = {}) {
  const calls = [];
  const ask = async (kind, points, options) => {
    calls.push({ kind, points, options });
    if (over[kind]) return over[kind](points, options, calls.length);
    const c = points.split(";").map((x) => x.split(",").map(Number)).map(([lon, lat]) => onRoad({ lat, lon }));
    if (kind === "match") {
      return { code: "Ok", tracepoints: c.map((location) => ({ location })),
        matchings: [{ distance: 1234, geometry: { coordinates: c } }] };
    }
    return { code: "Ok", routes: [{ distance: 7500, duration: 583, geometry: { coordinates: c } }] };
  };
  return { ask, calls };
}
const trip = () => tripsFrom([pt(0, 0, 0), ...Array.from({ length: 4 }, (_, i) => pt(40000 + 30 * i, 2500 + 400 * i, 0)),
  pt(40400, 3750, 50)], [])[0];

test("roads: matched line, dots on the road, assumed departure in the car's direction", async () => {
  const t = trip();
  const { ask, calls } = server();
  t.roads = await roadsFor(t, ask);
  // The third: the way to the parked car, 64 m from the line's end; the fake roads make it far too long, so straight.
  assert.deepEqual(calls.map((c) => c.kind), ["match", "route", "route"]);
  assert.equal(calls[0].points.split(";").length, t.path.length);
  assert.match(calls[0].options, /^gaps=ignore&radiuses=25(;25)*&timestamps=40000;40030;40060/);
  assert.equal(calls[1].options, "bearings=;90,60");         // heading east
  assert.equal(calls[1].points.split(";").length, 2);
  assert.equal(t.roads.dots.length, t.path.length);
  near(distM({ lat: t.roads.dots[0][0], lon: t.roads.dots[0][1] }, t.path[0]), 10, 1);
  assert.deepEqual(t.roads.line.at(-1), [t.b.lat, t.b.lon]);
  assert.deepEqual(t.roads.before[0], [t.from.lat, t.from.lon]);
  const f = figures(t);
  assert.equal(f.startWord, "about");
  assert.equal(f.start, 40000 - 583);
  assert.equal(f.mBefore, 7500);
  assert.ok(f.m > 7500 + 1234 && f.m < 7500 + 1234 + 160);
  assert.ok(Object.values(calls).every((c) => /^[-0-9.,;]+$/.test(c.points) && /^[-a-z0-9.,;=&]*$/.test(c.options)));
});

test("roads: no route in that direction, asked again without it", async () => {
  const t = trip();
  const { ask, calls } = server({ route: (p, o) => (o ? { code: "NoSegment" }
    : { code: "Ok", routes: [{ distance: 1, duration: 2, geometry: { coordinates: [[0, 45]] } }] }) });
  t.roads = await roadsFor(t, ask);
  assert.deepEqual(calls.slice(0, 3).map((c) => c.options.slice(0, 8)), ["gaps=ign", "bearings", ""]);
  assert.equal(t.roads.sBefore, 2);
});

// The return of 22/12: the line matched stops 139 m short of the parked car (pathOf left out the last points); the
// straight line cut across. A road runs north from the line's end, the car stands 36 m east of it.
test("roads: the parked car is reached along the road, not straight across", async () => {
  const pts = [pt(1000, 0, 0), pt(1030, 300, 0), pt(1060, 600, 0), pt(1090, 900, 0), pt(1120, 900, 80),
    pt(1150, 936, 130), pt(2000, 936, 135)];
  const t = tripsFrom(pts, [])[0];
  const end = t.path[t.path.length - 1];
  const viaRoad = (points) => {
    const [p, q] = points.split(";").map((x) => x.split(",").map(Number));
    return { code: "Ok", routes: [{ distance: 175, duration: 30,
      geometry: { coordinates: [p, [p[0], q[1]]] } }] };       // north along the road, up to level with the car
  };
  const { ask, calls } = server({ route: viaRoad, match: (p) => {
    const c = p.split(";").map((x) => x.split(",").map(Number));
    return { code: "Ok", tracepoints: c.map((location) => ({ location })), matchings: [{ distance: 900, geometry: { coordinates: c } }] };
  } });
  t.roads = await roadsFor(t, ask);
  assert.equal(t.from, null);
  near(distM(end, t.b), 140, 2);
  assert.deepEqual(calls.map((c) => c.kind), ["match", "route"]);  // the start is on the line: no way to ask for
  const line = t.roads.line;
  assert.deepEqual(line.at(-1), [t.b.lat, t.b.lon]);
  // The last straight piece is the yard, not the 139 m across.
  near(distM({ lat: line.at(-2)[0], lon: line.at(-2)[1] }, t.b), 36, 2);
  near(t.roads.m, 900 + 175 + 36, 2);

  // A long detour by the roads: the straight line is better. A car close to the line: nothing asked.
  for (const [route, kinds] of [[() => ({ code: "Ok", routes: [{ distance: 5000, duration: 600,
    geometry: { coordinates: [[0, 45], [0.01, 45]] } }] }), ["match", "route"]], [() => ({ code: "NoRoute" }), ["match", "route"]]]) {
    const s = server({ route, match: (p) => {
      const c = p.split(";").map((x) => x.split(",").map(Number));
      return { code: "Ok", tracepoints: c.map((location) => ({ location })), matchings: [{ distance: 900, geometry: { coordinates: c } }] };
    } });
    const u = tripsFrom(pts, [])[0];
    u.roads = await roadsFor(u, s.ask);
    assert.deepEqual(s.calls.map((c) => c.kind), kinds);
    near(distM({ lat: u.roads.line.at(-2)[0], lon: u.roads.line.at(-2)[1] }, end), 0, 1);  // straight from the line
    near(u.roads.m, 900 + distM(end, u.b), 1);
  }
  const close = tripsFrom([pt(1000, 0, 0), pt(1030, 300, 0), pt(1060, 600, 0), pt(1090, 900, 0), pt(1120, 940, 0)], [])[0];
  const s = server();
  close.roads = await roadsFor(close, s.ask);
  assert.deepEqual(s.calls.map((c) => c.kind), ["match"]);
});

test("roads: no match, a way much too long or too many points left out keep the straight lines", async () => {
  for (const match of [
    () => ({ code: "NoMatch" }),
    (p) => ({ code: "Ok", tracepoints: p.split(";").map(() => ({ location: [0, 45] })),
      matchings: [{ distance: 99999, geometry: { coordinates: [[0, 45], [0.01, 45]] } }] }),
    (p) => ({ code: "Ok", tracepoints: p.split(";").map((_, i) => (i ? null : { location: [0, 45] })),
      matchings: [{ distance: 900, geometry: { coordinates: [[0, 45], [0.01, 45]] } }] }),
  ]) {
    const t = trip();
    const { ask } = server({ match });
    t.roads = await roadsFor(t, ask);
    assert.equal(t.roads.line, null);
    assert.equal(t.roads.dots, null);
    near(figures(t).m, t.m + 7500, 1);
  }
});

test("roads: the server does not answer", async () => {
  await assert.rejects(roadsFor(trip(), async () => { throw new Error("unreachable"); }));
});

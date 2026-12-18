// Tests the phone-side route encoder (extracted from web/index.html) and
// writes a sample route package used by the C++ tests and UI preview.
//   node test/host/encode_test.js
const fs = require('fs');
const path = require('path');
const assert = require('assert');

const html = fs.readFileSync(path.join(__dirname, '../../web/index.html'), 'utf8');
const src = html.split('// ==ENCODER-START==')[1].split('// ==ENCODER-END==')[0];
const E = new Function(src + '; return { encodeRoute, decodeRoute, dpIndices, toAscii, stepInfo, LIMITS, makeProj };')();

// ---------- synthetic OSRM route (Connaught Place, New Delhi) ----------
const lat0 = 28.6280, lon0 = 77.2090;
const pj = E.makeProj(lat0, lon0);
const legs = [ // [dx, dy] metres per leg, sampled every 10 m
  [0, 600],    // north 600 m
  [400, 0],    // right turn, east 400 m
  [250, 250],  // roundabout, exit to north-east
  [0, 350],    // bear left to north
  [-300, 0],   // left turn west
];
const pts = [[0, 0]];
for (const [dx, dy] of legs) {
  const n = Math.max(1, Math.round(Math.hypot(dx, dy) / 10));
  const [sx, sy] = pts[pts.length - 1];
  for (let i = 1; i <= n; i++) pts.push([sx + dx * i / n, sy + dy * i / n]);
}
const coords = pts.map(([x, y]) => { const [la, lo] = pj.u(x, y); return [lo, la]; });
const corner = (k) => { let s = 0; for (let i = 0; i < k; i++) s += Math.max(1, Math.round(Math.hypot(...legs[i]) / 10)); return coords[s]; };
const step = (type, modifier, k, name, extra = {}) => ({ name, ref: '', driving_side: 'left', maneuver: { type, modifier, location: corner(k), bearing_before: 0, bearing_after: 0, ...extra } });
const osrm = {
  distance: 2050, duration: 300,
  geometry: { coordinates: coords },
  legs: [{ steps: [
    step('depart', undefined, 0, 'Janpath'),
    step('turn', 'right', 1, 'Barakhamba Road'),
    step('roundabout', 'slight right', 2, 'Kasturba Gandhi Marg', { exit: 2 }),
    step('exit roundabout', 'slight right', 3, ''),
    step('new name', 'straight', 3, 'Same Road Renamed'),
    step('turn', 'left', 4, 'तिलक मार्ग'),          // non-Latin name -> dropped
    step('arrive', undefined, 5, ''),
  ] }],
};
// street grid every 100 m
const ways = [];
for (let gx = -300; gx <= 900; gx += 100) ways.push({ cls: gx % 300 === 0 ? 1 : 2, geom: [[-200, gx], [1400, gx]].map(([y, x]) => pj.u(x, y)) });
for (let gy = -200; gy <= 1400; gy += 100) ways.push({ cls: gy === 600 ? 0 : 2, geom: [[gy, -300], [gy, 900]].map(([y, x]) => pj.u(x, y)) });

const dest = { lat: pj.u(...pts[pts.length - 1])[0], lng: pj.u(...pts[pts.length - 1])[1], label: 'Café Coffee Day, Connaught Place' };
const pkg = E.encodeRoute(osrm, dest, ways, 'car', 12345);
fs.writeFileSync(path.join(__dirname, 'sample_route.txt'), pkg.text);

// ---------- assertions ----------
const lines = pkg.text.trim().split('\n');
assert.strictEqual(lines[0], 'BGR1');
assert.strictEqual(lines[lines.length - 1], 'E');
assert.ok(pkg.points >= 6 && pkg.points < 20, 'straight legs should simplify to few points, got ' + pkg.points);
assert.strictEqual(pkg.steps, 5, 'depart, right, roundabout, left, arrive (exit roundabout & new name dropped)');
const S = lines.slice(lines.findIndex(l => l.startsWith('S ')) + 1, lines.findIndex(l => l.startsWith('S ')) + 1 + pkg.steps);
assert.match(S[1], / 90 0 0 Barakhamba Road$/);
assert.match(S[2], / 40 1 2 Kasturba Gandhi Marg$/);
assert.match(S[3], / -90 0 0$/, 'non-Latin street name is removed');
assert.match(S[4], / 0 2 0 Cafe Coffee Day, Connaught$/, "names are cut to 27 chars");
assert.ok(lines.some(l => /^D [\d.]+ [\d.]+ Cafe Coffee Day/.test(l)), 'accents stripped in destination');
assert.ok(pkg.ways === ways.length, 'all street segments kept');
// decode round trip: first and last point within 1.5 m of the source
const dec = E.decodeRoute(pkg.text);
const d = (a, b) => Math.hypot((a[0] - b[0]) * 110574, (a[1] - b[1]) * 111320 * Math.cos(a[0] * Math.PI / 180));
assert.ok(d(dec.latlngs[0], [coords[0][1], coords[0][0]]) < 1.5);
assert.ok(d(dec.latlngs[dec.latlngs.length - 1], [dest.lat, dest.lng]) < 1.5);
assert.strictEqual(E.toAscii('Śrī Road'), 'Sri Road');

// ---------- limit enforcement on a huge, noisy route ----------
const big = [];
for (let i = 0; i < 20000; i++) big.push([77.2 + i * 0.00005, 28.6 + Math.sin(i / 7) * 0.0003]);
const bigPkg = E.encodeRoute({ distance: 100000, duration: 6000, geometry: { coordinates: big }, legs: [{ steps: [] }] },
  { lat: 28.6, lng: 78.2, label: 'Far' }, null, 'car', 1);
assert.ok(bigPkg.points <= E.LIMITS.routePts, 'route points capped: ' + bigPkg.points);
const manyWays = [];
for (let i = 0; i < 3000; i++) manyWays.push({ cls: i % 3, geom: Array.from({ length: 12 }, (_, k) => [28.6 + i * 1e-4, 77.2 + k * 3e-4 + (k % 2) * 1e-5]) });
const wPkg = E.encodeRoute(osrm, dest, manyWays, 'car', 2);
assert.ok(wPkg.roadPts <= E.LIMITS.roadPts && wPkg.ways <= E.LIMITS.roadWays, `roads capped: ${wPkg.roadPts} pts / ${wPkg.ways} ways`);

console.log(`encoder OK: sample ${pkg.points} pts, ${pkg.steps} steps, ${pkg.ways} ways, ${pkg.text.length} bytes; ` +
  `big route -> ${bigPkg.points} pts (${bigPkg.text.length} B); dense map -> ${wPkg.roadPts} road pts`);

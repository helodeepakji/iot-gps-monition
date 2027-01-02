// End-to-end test of the phone app (web/index.html) in jsdom with mocked
// device + internet services: search -> route -> street map -> upload,
// then automatic re-route when the device reports "off route".
//   NODE_PATH=/path/to/node_modules node test/host/webapp_test.js
const fs = require('fs');
const path = require('path');
const assert = require('assert');
const { JSDOM } = require('jsdom');

const html = fs.readFileSync(path.join(__dirname, '../../web/index.html'), 'utf8');
const sleep = ms => new Promise(r => setTimeout(r, ms));

const start = [28.6129, 77.2295];                       // device position
const dest = { lat: 28.6200, lon: 77.2300 };
const osrm = {
  code: 'Ok', routes: [{
    distance: 950, duration: 140,
    geometry: { coordinates: [[77.2295, 28.6129], [77.2295, 28.6170], [77.2300, 28.6170], [77.2300, 28.6200]] },
    legs: [{ steps: [
      { name: 'Rajpath', maneuver: { type: 'depart', location: [77.2295, 28.6129] } },
      { name: 'Janpath', maneuver: { type: 'turn', modifier: 'right', location: [77.2295, 28.6170] } },
      { name: 'Kartavya Path', maneuver: { type: 'turn', modifier: 'left', location: [77.2300, 28.6170] } },
      { name: '', maneuver: { type: 'arrive', location: [77.2300, 28.6200] } },
    ] }],
  }],
};
const overpass = { elements: [
  { type: 'way', tags: { highway: 'primary' }, geometry: [{ lat: 28.612, lon: 77.228 }, { lat: 28.621, lon: 77.228 }] },
  { type: 'way', tags: { highway: 'residential' }, geometry: [{ lat: 28.615, lon: 77.226 }, { lat: 28.615, lon: 77.233 }, { lat: 28.616, lon: 77.234 }] },
  { type: 'way', tags: { leisure: 'park' }, geometry: [{ lat: 28.613, lon: 77.230 }, { lat: 28.613, lon: 77.232 }, { lat: 28.615, lon: 77.232 }, { lat: 28.615, lon: 77.230 }, { lat: 28.613, lon: 77.230 }] },
] };

let status = {
  fw: '2.0.0', up: 100, heap: 80000,
  gps: { fix: true, lat: start[0], lng: start[1], spd: 25, crs: 0, crsOk: true, alt: 216, hdop: 0.9, sats: 9, view: 11, chars: 9999, baud: 38400, hz: 5 },
  nav: { route: false }, trip: { dist: 0, mov: 0, max: 0 }, ui: { view: 0, zoom: 0, theme: 1, tz: 330 },
  net: { mode: 1, ssid: 'Phone', ip: '192.168.43.27', rssi: -48, msg: '' },
};
const calls = [];
const uploads = [];

function respond(body, code = 200) {
  return Promise.resolve({ ok: code === 200, status: code, json: () => Promise.resolve(body), text: () => Promise.resolve(typeof body === 'string' ? body : JSON.stringify(body)) });
}
const posts = [];
function fakeFetch(url, opts = {}) {
  url = String(url); calls.push(url);
  if (opts.body && url.startsWith('/api/cmd')) posts.push(String(opts.body));
  if (url.startsWith('/api/resolve')) return respond({ ok: true, url: 'https://www.google.com/maps/place/Hawa+Mahal/@26.92,75.82,17z/data=!3m1!4b1!4m6!3m5!1s0x0:0x0!8m2!3d26.9239363!4d75.8267438!16s' });
  if (url.includes('photon.komoot.io')) return respond({ features: [{ geometry: { coordinates: [77.2301, 28.6201] }, properties: { name: 'India Gate Lawns', city: 'New Delhi' } }] });
  if (url.startsWith('/api/status')) return respond(status);
  if (url.startsWith('/api/trail')) return respond([]);
  if (url.startsWith('/api/wifi/direct')) { posts.push('direct ' + opts.body); return respond({ ok: true }); }
  if (url.startsWith('/api/wifi')) return respond({ mode: 1, saved: ['Phone'], ssid: 'Phone', connected: true, always: false, ap: 'BikeGPS-3F2A' });
  if (url.startsWith('/api/cmd')) return respond({ ok: true });
  if (url.startsWith('/api/route/clear')) return respond({ ok: true });
  if (url.startsWith('/api/route')) return respond('no route', 404);
  if (url.includes('nominatim')) return respond([{ name: 'India Gate', lat: String(dest.lat), lon: String(dest.lon), display_name: 'India Gate, Rajpath, New Delhi, Delhi, India' }]);
  if (url.includes('routed-car')) return respond(osrm);
  if (url.includes('overpass')) return respond(overpass);
  return respond({ error: 'unexpected ' + url }, 500);
}

const dom = new JSDOM(html, {
  runScripts: 'dangerously', url: 'http://192.168.43.27/',
  beforeParse(w) {
    w.fetch = fakeFetch;
    w.confirm = () => true;
    w.XMLHttpRequest = class {
      constructor() { this.upload = {}; }
      open(m, u) { this.url = u; }
      send(fd) {
        const file = fd.get('route');
        const rd = new w.FileReader();
        rd.onload = () => {
          uploads.push(rd.result);
          this.status = 200; this.responseText = JSON.stringify({ ok: true, id: uploads.length, roads: 7 });
          this.upload.onprogress && this.upload.onprogress({ lengthComputable: true, loaded: 1, total: 1 });
          this.onload();
        };
        rd.readAsText(file);
      }
    };
  },
});
const w = dom.window, $ = id => w.document.getElementById(id);

(async () => {
  await sleep(1300);
  assert.ok(/Device v2\.0\.0/.test($('devChip').textContent), 'status polled');
  assert.ok(/GPS · 9 sats/.test($('gpsChip').textContent));
  assert.ok(calls.some(u => u.startsWith('/api/cmd')), 'timezone sent');

  $('q').value = 'India Gate';
  $('searchForm').dispatchEvent(new w.Event('submit', { cancelable: true }));
  await sleep(100);
  const first = $('results').querySelector('button');
  assert.ok(first && /India Gate/.test(first.textContent), 'search results listed');
  first.click();
  for (let i = 0; i < 40 && !uploads.length; i++) await sleep(50);
  await sleep(50);
  assert.strictEqual(uploads.length, 1, 'route uploaded to device');
  assert.ok(/Navigating/.test($('msg').textContent), $('msg').textContent);
  const pkg = uploads[0];
  assert.ok(pkg.startsWith('BGR1\n') && pkg.trim().endsWith('E'));
  assert.ok(/\nS 4\n/.test(pkg), 'depart, right, left, arrive');
  assert.ok(/\nW 2 5\n/.test(pkg), 'street map included: ' + (pkg.match(/\nW .*/) || [''])[0]);
  assert.ok(/\nA 1 4\n1 /.test(pkg), 'park included: ' + (pkg.match(/\nA .*/) || [''])[0]);
  assert.ok(/^D 28\.62\d+ 77\.23\d+ India Gate$/m.test(pkg));
  fs.writeFileSync('/tmp/web_upload.txt', pkg);
  assert.ok(/India Gate/.test(w.localStorage.getItem('bgps.recent')), 'recent destination stored');

  // device now navigating, then reports off route -> app re-routes once
  status.nav = { route: true, id: 1, dest: 'India Gate', dlat: dest.lat, dlng: dest.lon, total: 950, profile: 'car', snap: true, rem: 700, eta: 100, prog: 250, off: false, arr: false, dist: 3,
                 next: { kind: 0, ang: 90, exit: 0, dist: 160, name: 'Janpath' } };
  await sleep(1200);
  assert.ok(/160 m/.test($('navDist').textContent) && /Turn right · Janpath/.test($('navText').textContent), 'nav banner: ' + $('navText').textContent);
  status.nav = { ...status.nav, off: true, dist: 70 };
  for (let i = 0; i < 40 && uploads.length < 2; i++) await sleep(100);
  assert.strictEqual(uploads.length, 2, 'automatic re-route uploaded');
  await sleep(1500);
  assert.strictEqual(uploads.length, 2, 're-route is rate limited');

  // round display theme picker
  assert.ok($('themes').querySelector('button[data-t="1"]').classList.contains('on'), 'current theme shown');
  $('themes').querySelector('button[data-t="2"]').click();
  await sleep(50);
  assert.ok(posts.some(b => /theme=2/.test(b)), 'theme sent to device');
  // pasted Google Maps short link -> expanded by the device -> exact pin
  $('q').value = 'Hawa Mahal\nhttps://maps.app.goo.gl/AbC123xyz';
  $('searchForm').dispatchEvent(new w.Event('submit', { cancelable: true }));
  for (let i = 0; i < 20 && !$('results').querySelector('button'); i++) await sleep(50);
  assert.ok(calls.some(u => u.startsWith('/api/resolve?url=https%3A%2F%2Fmaps.app.goo.gl')), 'short link sent to device');
  const hm = $('results').querySelector('button');
  assert.ok(hm && /Hawa Mahal/.test(hm.textContent) && /26\.923936/.test(hm.textContent), 'google place listed: ' + (hm && hm.textContent));
  const before = uploads.length;
  hm.click();
  for (let i = 0; i < 40 && uploads.length === before; i++) await sleep(50);
  assert.ok(/^D 26\.9239363 75\.8267438 Hawa Mahal$/m.test(uploads[uploads.length - 1]), 'destination from Google link');
  // text search shows both Nominatim and Photon results
  $('q').value = 'India Gate';
  $('searchForm').dispatchEvent(new w.Event('submit', { cancelable: true }));
  await sleep(150);
  const labels = [...$('results').querySelectorAll('.txt')].map(e => e.firstChild.textContent);
  assert.deepStrictEqual(labels, ['India Gate', 'India Gate Lawns'], 'merged results ' + labels);

  // GPS module broken, phone position used instead
  assert.ok(/using the GPS module/.test($('posMsg').textContent), $('posMsg').textContent);
  assert.strictEqual($('bgSetup').href, `overland://setup?url=${encodeURIComponent(`http://${status.net.ip}:8080/`)}&device_id=bikegps`);
  assert.ok(/Not receiving/.test($('bgMsg').textContent));
  const okGps = status.gps;
  status.gps = { ...okGps, fix: false, diag: 0, phone: false, chars: 0 };
  await sleep(1200);
  assert.ok(/sends nothing/.test($('posMsg').textContent) && /No data/.test($('gpsChip').textContent), 'module problem explained');
  assert.ok($('gpsUrl').value.startsWith('http://192.168.43.27/api/gps?lat=%LAT&lon=%LON'), $('gpsUrl').value);
  $('phoneGps').click();
  assert.notStrictEqual($('phoneHelp').style.display, 'none', 'logger app instructions shown on http');
  status.gps = { ...okGps, fix: true, diag: 0, phone: true, acc: 8, chars: 0 };
  await sleep(1200);
  assert.ok(/Phone GPS · ±8 m/.test($('gpsChip').textContent), $('gpsChip').textContent);

  // direct link: setting is sent, and a short Google link is searched by its name (device has no internet)
  assert.ok(/BikeGPS-3F2A/.test($('linkMsg').textContent), $('linkMsg').textContent);
  $('directAlways').click();
  await sleep(50);
  assert.ok(posts.includes('direct always=1'), 'direct link setting sent');
  status.net = { ...status.net, mode: 4, ssid: 'BikeGPS-3F2A', ip: '192.168.4.1' };
  await sleep(1200);
  const resolves = () => calls.filter(u => u.startsWith('/api/resolve')).length, r0 = resolves();
  $('q').value = 'https://maps.app.goo.gl/AbC123xyz';
  $('searchForm').dispatchEvent(new w.Event('submit', { cancelable: true }));
  await sleep(100);
  assert.ok(/copy the coordinates/.test($('msg').textContent), $('msg').textContent);
  $('q').value = 'India Gate\nhttps://maps.app.goo.gl/AbC123xyz';
  $('searchForm').dispatchEvent(new w.Event('submit', { cancelable: true }));
  await sleep(150);
  assert.ok(/India Gate/.test($('results').textContent), 'searched by name');
  assert.strictEqual(resolves(), r0, 'device not asked to expand links on the direct link');
  console.log(`webapp OK: ${calls.length} requests, upload ${uploads[0].length} bytes`);
  process.exit(0);
})().catch(e => { console.error('FAIL', e.message); process.exit(1); });

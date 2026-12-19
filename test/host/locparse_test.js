// Tests the "paste a Google Maps link / coordinates" parser from web/index.html.
//   node test/host/locparse_test.js
const fs = require('fs');
const path = require('path');
const assert = require('assert');

const html = fs.readFileSync(path.join(__dirname, '../../web/index.html'), 'utf8');
const src = html.split('// ==LOCPARSE-START==')[1].split('// ==LOCPARSE-END==')[0];
const parseLocation = new Function(src + '; return parseLocation;')();

const near = (r, lat, lng) => {
  assert.ok(r && r.lat != null, 'no coordinates: ' + JSON.stringify(r));
  assert.ok(Math.abs(r.lat - lat) < 1e-6 && Math.abs(r.lng - lng) < 1e-6, JSON.stringify(r));
};

// plain coordinates (Google Maps: long-press -> copy)
near(parseLocation('28.6129, 77.2295'), 28.6129, 77.2295);
near(parseLocation('28.6129,77.2295'), 28.6129, 77.2295);
near(parseLocation('-33.8568 151.2153'), -33.8568, 151.2153);
// degrees, minutes, seconds
near(parseLocation('28°36\'46.4"N 77°13\'46.2"E'), 28 + 36 / 60 + 46.4 / 3600, 77 + 13 / 60 + 46.2 / 3600);
// place link: the !3d!4d pin wins over the @ map centre
let r = parseLocation('https://www.google.com/maps/place/India+Gate/@28.6129,77.2273,17z/data=!3m1!4b1!4m6!3m5!1s0x390ce2daa9eb4d0b:0x717971125923e5d!8m2!3d28.612912!4d77.2295097!16zL20vMDJ6Nmhi?entry=ttu');
near(r, 28.612912, 77.2295097);
assert.strictEqual(r.label, 'India Gate');
// ?q=lat,lng and search/dir links
near(parseLocation('https://maps.google.com/?q=19.0760,72.8777'), 19.076, 72.8777);
near(parseLocation('https://www.google.com/maps/search/?api=1&query=12.9716%2C77.5946'), 12.9716, 77.5946);
near(parseLocation('https://www.google.com/maps/search/22.5726,+88.3639?entry=tts'), 22.5726, 88.3639);
near(parseLocation('https://www.google.com/maps/dir/?api=1&destination=26.9124,75.7873'), 26.9124, 75.7873);
near(parseLocation('https://www.google.com/maps/@17.385,78.4867,15z'), 17.385, 78.4867);
// short share link with the place name in front -> device has to expand it
r = parseLocation('Hawa Mahal\nhttps://maps.app.goo.gl/AbC123xyz');
assert.deepStrictEqual(r, { short: 'https://maps.app.goo.gl/AbC123xyz', label: 'Hawa Mahal' });
assert.ok(parseLocation('https://goo.gl/maps/xyz').short);
// link with only a place name -> text search
assert.deepStrictEqual(parseLocation('https://maps.google.com/?q=Sharma+Dhaba+Karnal&ftid=0x1:0x2'), { query: 'Sharma Dhaba Karnal' });
// not a location
assert.strictEqual(parseLocation('India Gate'), null);
assert.strictEqual(parseLocation('100, 200'), null);
console.log('locparse OK');

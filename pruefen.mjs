// Prüft die berechnete Karte, bevor sie online geht: node pruefen.mjs ORDNER GEBIET
import { readdirSync, readFileSync, statSync } from 'node:fs';
import { gunzipSync } from 'node:zlib';
import assert from 'node:assert/strict';

const [, , dir, area] = process.argv, all = readdirSync(dir + '/v1'), stand = JSON.parse(readFileSync(dir + '/stand.json', 'utf8'));
const min = { deutschland: { pakete: 8500, strassen: 10e6, haeuser: 25e6 }, sachsen: { pakete: 400, strassen: 3e5, haeuser: 8e5 } }[area];
for (const k in min) assert.ok(stand[k] >= min[k], `${k}: ${stand[k]}, erwartet mindestens ${min[k]}`);
const age = (Date.now() - Date.parse(stand.stand)) / 864e5; assert.ok(age > -1 && age < 14, 'Datenstand ' + stand.stand);
// Cloudflare erlaubt im Gratis-Tarif 20.000 Dateien mit je 25 MiB
assert.ok(all.length < 19900, all.length + ' Dateien'); assert.equal(all.filter(f => !f.endsWith('_h.bin')).length, stand.pakete);
let sum = 0, big = ['', 0]; for (const f of all) { const n = statSync(`${dir}/v1/${f}`).size; sum += n; if (n > big[1]) big = [f, n]; } assert.ok(big[1] < 25 * 1048576, big.join(' '));

function read(name) {
  const l = gunzipSync(readFileSync(`${dir}/v1/${name}.bin`)).toString('utf8').split('\n'), head = JSON.parse(l.shift()); assert.equal(l.pop(), ''); assert.equal(name, head.a + '_' + head.b + (name.endsWith('_h') ? '_h' : ''));
  const e = l.map(x => { const i = x.indexOf('\t'), bits = parseInt(x.slice(0, i), 16); assert.ok(bits && !(bits & ~parseInt(head.t, 16))); return [bits, JSON.parse(x.slice(i + 1))]; }); return { head, e };
}
// Zwickau genau: Ausschnitt 3384_520 im Paket 846_130, Bit 0
const z = read('846_130'), h = read('846_130_h'), here = z.e.filter(([b]) => b & 1).map(x => x[1]);
assert.equal(z.head.t, 'ffff'); assert.ok(here.filter(e => e[2].highway).length > 100, 'Straßen in Zwickau'); assert.ok(h.e.length > 5000, 'Häuser in Zwickau');
assert.ok(z.e.some(([, e]) => e[0] === 'n' && e[2].place && /Zwickau|Crossen/.test(e[2].name)), 'Orte');
for (const [, e] of z.e) if (e[0] === 'w') { let y = 0, x = 0; for (let i = 0; i < e[3].length; i += 2) { y += e[3][i]; x += e[3][i + 1]; } assert.ok(Math.abs(y / 1e7 - 50.79) < 1 && Math.abs(x / 1e7 - 12.52) < 1); }
// Dazu Stichproben quer durch das Gebiet
for (let i = 0; i < all.length; i += Math.ceil(all.length / 300)) read(all[i].slice(0, -4));
const kb = l => l.map(f => statSync(`${dir}/v1/${f}`).size / 1024).sort((a, b) => a - b), q = (l, p) => Math.round(l[Math.floor((l.length - 1) * p)]);
const r = kb(all.filter(f => !f.endsWith('_h.bin'))), b = kb(all.filter(f => f.endsWith('_h.bin')));
console.log(`Karte in Ordnung: ${all.length} Dateien, ${Math.round(sum / 1e6)} MB, größte ${big[0]} mit ${Math.round(big[1] / 1024)} KB`);
console.log(`KB je Paket (Mitte / 95 % / größtes): Straßen ${q(r, .5)} / ${q(r, .95)} / ${q(r, 1)}, Häuser ${q(b, .5)} / ${q(b, .95)} / ${q(b, 1)}`);

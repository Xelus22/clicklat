// Runs the page's parser on a serial session recorded from the real firmware (tests/emu.py, scenario "web").
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";

const page = readFileSync(new URL("../web/index.html", import.meta.url), "utf8");
const Core = new Function(page.match(/<script id="core">([^]*?)<\/script>/)[1] + "return Core;")();
const text = readFileSync(process.argv[2], "utf8");

const parse = size => {
	const out = [], feed = Core.lineSplitter(l => out.push(Core.parseLine(l)));
	for (let i = 0; i < text.length; i += size) feed(text.slice(i, i + size));
	return out;
};
const ev = parse(1e9), of = t => ev.filter(e => e.type === t);
for (const size of [1, 7, 63]) assert.deepEqual(parse(size), ev, "chunk size must not matter");

assert.equal(of("junk").length, 0);
assert.deepEqual(of("sample").map(s => s.n), [...Array(12)].map((_, i) => i + 1));
assert.deepEqual([of("device")[0].id, of("device")[0].name, of("device")[0].speed, of("device")[0].intervalUs], ["1234:ABCD", "Emu Mouse 8K", "high speed", 125]);
assert.deepEqual([of("device")[0].itf, of("device")[0].buttons, of("device")[0].reportId], [1, 5, 1]);
// a line read from a real board
const real = Core.parseLine('# device 3710:5406 "8K Dongle Gen.2", high speed, interface 0, polled every 125 us, 5 buttons, report ID 0');
assert.deepEqual([real.type, real.name, real.intervalUs, real.buttons, real.reportId], ["device", "8K Dongle Gen.2", 125, 5, 0]);
assert.ok(of("setup").some(s => s.auto) && of("setup").some(s => s.timing === "clicks"));
assert.deepEqual([of("setup").at(-1).auto, of("setup").at(-1).timing], [false, "motion"]);
assert.equal(of("missed").length, 1);
assert.deepEqual(of("stats").map(s => s.missed), [1, 0]);	// the second one after switching to motion
assert.equal(Core.parseLine("# movement without a report within 500 ms").type, "missed");
assert.ok(of("usb").at(-1).reports >= 24 && of("usb").at(-1).empty > 1000);
assert.equal(of("nodevice").length > 0, true);

// hidden time: seven fields, an empty seventh, and the six of older firmware
const line = l => { const { line, ...e } = Core.parseLine(l); return e; };
assert.deepEqual(line("1,1234.5,1234.5,0.0,1234.5,1234.5,139.0"), { type: "sample", n: 1, us: 1234.5, hidden: 139 });
assert.deepEqual(line("1,1234.5,1234.5,0.0,1234.5,1234.5,0.0"), { type: "sample", n: 1, us: 1234.5, hidden: 0 });
assert.deepEqual(line("1,1234.5,1234.5,0.0,1234.5,1234.5,"), { type: "sample", n: 1, us: 1234.5, hidden: null });
assert.deepEqual(line("2,-385.5,1.0,0.0,-385.5,1234.5"), { type: "sample", n: 2, us: -385.5, hidden: null });
for (const l of ["1,1234.5,1234.5,0.0,1234.5,1234.5,139.0,", "1,1234.5,1234.5,0.0,1234.5,1234.5,x", "1,1234.5,1234.5,0.0,1234.5"]) assert.equal(line(l).type, "junk", l);
for (const l of ["12,1234.5,1300.2,40.0,1200.0,1400.5,139.0", "12,1234.5,1300.2,40.0,1200.0,1400.5,"])	// cut lines are not samples
	for (let i = 3; i < l.length; i++) assert.equal(line(l.slice(i)).type, "junk", l.slice(i));
for (const l of ["n,latency_us,avg_us,stdev_us,min_us,max_us", "n,latency_us,avg_us,stdev_us,min_us,max_us,hidden_us"]) assert.equal(line(l).type, "header");
assert.deepEqual(line("# switch lamp PB0: not used"), { type: "lamp", lit: "not used", periodUs: null });
assert.deepEqual(line("# switch lamp PB0: lit = high, pulse every 125.0 us | hidden time avg 139.0 us over 10 clicks"), { type: "lamp", lit: "high", periodUs: 125 });
assert.deepEqual(line("# switch lamp PB0: lit = low, no pulses | hidden time avg 0.0 us over 0 clicks"), { type: "lamp", lit: "low", periodUs: null });
assert.equal(Core.correction([{ us: 5, hidden: null }]), null);
assert.deepEqual(Core.correction([{ us: 1000, hidden: 100 }, { us: 9000, hidden: null }, { us: 2000, hidden: 200 }]), { n: 2, hidden: 150, lo: 1500, mean: 1575, hi: 1650 });
// in the recording: no lamp line may go unrecognised, and firmware that has the column also prints the line
assert.equal(of("lamp").length, text.split("\n").filter(l => l.startsWith("# switch lamp")).length);
if (/^n,.*,hidden_us/m.test(text)) assert.equal(of("lamp").length, of("setup").length);

// the page's numbers against the firmware's own
const s = Core.summary(of("sample").map(x => x.us));
const [, , avg, sd, min, max] = text.split("\r\n").filter(l => /^12,/.test(l))[0].split(",").map(Number);
for (const [a, b] of [[s.mean, avg], [s.sd, sd], [s.min, min], [s.max, max]]) assert.ok(Math.abs(a - b) <= .11, a + " != " + b);

// histogram: every click is either in a bar or counted as "above"
let seed = 1;
const rnd = () => (seed = seed * 48271 % 2147483647) / 2147483647;
for (let i = 0; i < 2000; i++) {
	const n = 1 + Math.floor(rnd() * 300), spread = 10 ** (rnd() * 5), base = (rnd() - .1) * 5000;
	const us = Array.from({ length: n }, () => Math.round((base + rnd() * spread + (rnd() < .02 ? 3e5 : 0)) * 10) / 10);
	const h = Core.histogram(Core.summary(us), 30);
	assert.equal(h.bins.reduce((a, b) => a + b.count, 0) + h.above, n);
	assert.ok(h.bins.length <= 32);
}
assert.ok(!Core.ticks(0, 60, 4).at.some(v => Object.is(v, -0)));
console.log(`${ev.length} lines understood, statistics match the firmware's`);

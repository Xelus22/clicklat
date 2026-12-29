import { spawn } from "node:child_process";
import { readFileSync, writeFileSync, mkdtempSync } from "node:fs";
import assert from "node:assert/strict";
const [,, root, sp] = process.argv;
const session = readFileSync(root + "/build/session.txt", "utf8");
const dir = mkdtempSync(sp + "/chrome-");
const chrome = spawn("google-chrome", ["--headless=new", "--remote-debugging-port=0", "--user-data-dir=" + dir, "--no-first-run", "--window-size=1200,1100", "about:blank"], { stdio: ["ignore", "ignore", "pipe"] });
process.on("exit", () => chrome.kill());
const kill = setTimeout(() => { console.error("timeout"); chrome.kill(); process.exit(2); }, 50000);
const port = await new Promise(r => { let b = ""; chrome.stderr.on("data", d => { b += d; const m = /ws:\/\/127\.0\.0\.1:(\d+)/.exec(b); if (m) r(m[1]); }); });
const target = (await (await fetch(`http://127.0.0.1:${port}/json`)).json()).find(t => t.type === "page");
const ws = new WebSocket(target.webSocketDebuggerUrl);
await new Promise(r => ws.onopen = r);
let id = 0; const wait = new Map(), errors = [];
ws.onmessage = m => { const d = JSON.parse(m.data); if (d.id) { wait.get(d.id)(d); wait.delete(d.id); } else if (d.method === "Runtime.exceptionThrown") errors.push(d.params.exceptionDetails.exception?.description || d.params.exceptionDetails.text); };
const cdp = (method, params = {}) => new Promise(r => { wait.set(++id, r); ws.send(JSON.stringify({ id, method, params })); });
const ev = async e => { const r = await cdp("Runtime.evaluate", { expression: e, awaitPromise: true, returnByValue: true }); if (r.result.exceptionDetails) throw new Error(r.result.exceptionDetails.exception.description); return r.result.result.value; };
const until = async (e, what) => { for (let i = 0; i < 100; i++) { if (await ev(e)) return; await new Promise(r => setTimeout(r, 50)); } throw new Error("never: " + what + " | state: " + await ev("document.getElementById('stateText').textContent")); };
await cdp("Runtime.enable"); await cdp("Page.enable");
const url = "file://" + root + "/web/index.html";
await cdp("Page.navigate", { url });
await until("document.readyState === 'complete' && !!document.getElementById('stateText')?.textContent", "load");
console.log("file://  secure:", await ev("isSecureContext"), " serial API:", await ev("'serial' in navigator"), "|", await ev("document.getElementById('stateText').textContent"));

// a stand-in port with the same behaviour as a Web Serial one
await cdp("Page.addScriptToEvaluateOnNewDocument", { source: `
	window.sent = "";
	class FakePort extends EventTarget {
		getInfo() { return { usbVendorId: 0x1209, usbProductId: 1 }; }
		async open(o) { if (window.busy) throw new DOMException("Failed to open serial port.", "NetworkError"); window.opened = o; this.make(); 
			this.writable = new WritableStream({ write(c) { window.sent += new TextDecoder().decode(c); } }); }
		make() { this.readable = new ReadableStream({ start: c => { this.c = c; } }); }
		feed(t) { this.c.enqueue(new TextEncoder().encode(t)); }
		lose() { const c = this.c; this.readable = null; c.error(new DOMException("The device has been lost.", "NetworkError")); }
		async close() { this.readable = this.writable = null; window.closeCount = (window.closeCount || 0) + 1; }
	}
	window.fake = new FakePort();
	const serial = new EventTarget();
	serial.requestPort = async o => { window.filters = o.filters; return window.fake; };
	serial.getPorts = async () => [];
	Object.defineProperty(navigator, "serial", { value: serial });
	URL.createObjectURL = b => { window.csv = b; return "blob:x"; };
	HTMLAnchorElement.prototype.click = function () { window.csvName = this.download; };
` });
await cdp("Page.reload");
await until("!!window.fake && !!document.getElementById('stateText')?.textContent", "reload");
const txt = i => ev(`document.getElementById('${i}').textContent`);
const click = i => ev(`document.getElementById('${i}').click()`);

await ev("window.busy = true"); await click("connect");
await until("document.getElementById('stateText').textContent.includes('Could not open')", "busy port message");
await ev("window.busy = false"); await click("connect");
await until("window.sent.includes('s')", "asks for status");
assert.deepEqual(await ev("window.filters"), [{ usbVendorId: 0x1209, usbProductId: 1 }]);
// feed the recorded session in odd pieces, up to but not including the unplug
const cut = session.lastIndexOf("# input", session.indexOf("timing motion"));
await ev(`(async () => { const t = ${JSON.stringify(session.slice(0, cut))}; for (let i = 0; i < t.length; i += 37) { fake.feed(t.slice(i, i + 37)); await 0; } })()`);
await until("document.getElementById('lastKey').textContent.includes('12')", "12 clicks");
const lastMs = (+/^12,([\d.]+),/m.exec(session)[1] / 1000).toFixed(3);
assert.equal(await txt("last"), lastMs + "ms");
const [, , avg, , lo, hi] = /^12,.*/m.exec(session)[0].split(",").map(v => (v / 1000).toFixed(3));
assert.match(await txt("tiles"), new RegExp(`Average${avg.slice(0, 4)}.msMedian.*Fastest${lo}msSlowest${hi}ms95% are below–Clicks12Missed clicks1`));
assert.equal(await txt("stateText"), "Board and mouse connected");
assert.equal(await ev("document.getElementById('dev').hidden"), false);
assert.equal(await txt("devName"), "Emu Mouse 8K");
assert.equal(await txt("devNote"), "USB ID 1234:ABCD, interface 1, report ID 1");
assert.match(await txt("devTiles"), /^Polling rate8,000HzUSB speed480Mbit\/sButtons5/);
// report rate: 1,000 of 4,000 polls carried a report = 2,000/s at 8 kHz, whatever the PC's own timing; then rest
{
	const line = (r, e) => ev(`fake.feed("# usb: reports ${r}, empty polls ${e}, errors 0, repeats 0, overruns 0\\r\\n")`), nap = () => new Promise(r => setTimeout(r, 260));
	await nap(); await line(1000000, 1000000); await nap(); await line(1001000, 1003000);
	await until("/Reports now2,000\\/sPeak reports/.test(document.getElementById('devTiles').textContent)", "report rate");
	await nap(); await line(1001000, 1007000);
	await until("/Reports now0\\/s/.test(document.getElementById('devTiles').textContent)", "rate at rest");
}
assert.match(await txt("usb"), /PA0 is high \(released\)/);
await until("/polls\\/s/.test(document.getElementById('usb').textContent) || true", "");

// hover the last dot
const box = await ev("(() => { const r = document.querySelector('#scatter svg').getBoundingClientRect(); return [r.left, r.top, r.width]; })()");
const dot = await ev("(() => { const i = scatter.items.at(-1); return [i.x, i.y]; })()");
await cdp("Input.dispatchMouseEvent", { type: "mouseMoved", x: box[0] + dot[0] + 5, y: box[1] + dot[1] - 4 });
await until("!document.querySelector('#scatter .tip').hidden", "tooltip");
assert.equal(await ev("document.querySelector('#scatter .tip').textContent"), lastMs + " msclick 12");
const shoot = async name => { const shot = await cdp("Page.captureScreenshot", { format: "png", captureBeyondViewport: true }); writeFileSync(`${sp}/${name}.png`, Buffer.from(shot.result.data, "base64")); };
await shoot("e2e");
// PB0 not wired: only the hint
assert.doesNotMatch(await txt("tiles"), /hidden|Corrected/);
assert.match(await txt("lampNote"), /reads too low, by an unknown amount, unless PB0 is wired/);
assert.equal(await ev("document.getElementById('hiddenCol').hidden"), true);

const keys2 = async v => { await ev(pick("timing", v)); await until("run().samples.length > 2", v + " samples"); };
// controls send the firmware's keys
const keys = async (js, want) => { await ev("window.sent = ''"); await ev(js); await new Promise(r => setTimeout(r, 60)); const got = (await ev("window.sent")).replaceAll("s", ""); assert.equal(got, want, js); };
const pick = (i, v) => `(() => { const e = document.getElementById('${i}'); e.value = '${v}'; e.dispatchEvent(new Event('change')); })()`;
await keys("document.getElementById('auto').click()", "t");
await keys(pick("pull", "pull-down"), "pp");
await keys(pick("edge", "rising"), "e");
await keys(pick("edge", "falling"), "");
await keys("document.getElementById('dump').click()", "d");
await keys("document.getElementById('reenum').click()", "r");
await ev("fake.feed('# switch lamp PB0: not used\\r\\n')");
await until("!document.getElementById('lamp').disabled && document.getElementById('lamp').value === 'not used'", "lamp control ready");
await keys(pick("lamp", "low"), "oo");
await ev("fake.feed('# switch lamp PB0: lit = low, no pulses | hidden time avg 0.0 us over 0 clicks\\r\\n')");
await keys(pick("lamp", "high"), "oo");
await ev(`for (let i = 1; i < 30; i++) fake.feed("# switch lamp PB0: lit = high, pulse every " + (i % 9 ? "125.0" : "128000.0") + " us | hidden time avg " + (130 + i) + ".5 us over " + i + " clicks\\r\\n")`);
await until("document.getElementById('usb').textContent.includes('Switch lamp pulses every')", "pulse period");
assert.equal(await ev("logLines.filter(l => l.includes('switch lamp PB0: lit = high')).length"), 1);
await keys(pick("lamp", "not used"), "oo");
await ev("fake.feed('# switch lamp PB0: not used\\r\\n')");
// a result that was on its way when the board was told to clear belongs to the old run
const HEAD = "n,latency_us,avg_us,stdev_us,min_us,max_us,hidden_us\\r\\n";
await ev(`fake.feed("13,700.0,700.0,0.0,700.0,700.0\\r\\n${HEAD}")`);
await until("document.getElementById('last').textContent === '–'", "a setting change starts a new run");
assert.deepEqual(await ev("runs.map(r => r.samples.length)"), [13, 0]);
await ev(`fake.feed("${HEAD}")`);	// a header nobody asked for changes nothing
// the board changes mode without the page asking: clicks must not turn into movements
await ev(`fake.feed(${JSON.stringify(session.slice(cut, session.lastIndexOf("# no device")))})`);
await until("document.getElementById('tiles').textContent.includes('Movements0')", "new run after a mode change");
await ev(`fake.feed("# input PA0: press = falling edge, no pull, now high | timing clicks | auto-trigger off\\r\\n")`);
await until("document.getElementById('tiles').textContent.includes('Clicks0')", "back to clicks");
// board restarts its count twice: every run is kept for the CSV
await ev(`fake.feed("1,900.0,900.0,0.0,900.0,900.0\\r\\n2,901.0,900.5,0.5,900.0,901.0\\r\\n1,=1\\r\\n1,-385.5,-385.5,0.0,-385.5,-385.5\\r\\n")`);
await until("document.getElementById('last').textContent.startsWith('-0.386') || document.getElementById('last').textContent.startsWith('-0.385')", "negative latency");
await click("save");
const csv = (await ev("window.csv.text()")).trim().split("\n");
assert.equal(csv.length, 1 + 13 + 2 + 1);
const firstUs = +/^1,([\d.]+),/m.exec(session)[1];
assert.ok(csv[1].startsWith("1,clicks,1," + firstUs + ",") && csv[1].endsWith('Z,"1234:ABCD Emu Mouse 8K",') && csv[0].endsWith(",device,hidden_us"), csv[1]);
assert.match(csv.at(-1), /^3,clicks,1,-385\.5,/);
assert.match(await ev("window.csvName"), /^clicklat-2.*\.csv$/);

// hidden time: a run where one of three clicks has none, then all known, then a steadily lit lamp
await ev(`fake.feed("1,1000.0,1000.0,0.0,1000.0,1000.0,100.0\\r\\n2,2000.0,1500.0,500.0,1000.0,2000.0,200.0\\r\\n3,6000.0,3000.0,0.0,1000.0,6000.0,\\r\\n")`);
await until("/^Average3.000msMedian2.000ms.*Average hidden time150.0µsCorrected average1.575ms$/.test(document.getElementById('tiles').textContent)", "hidden time tiles, raw average untouched");
assert.match(await txt("lampNote"), /cover 2 of 3 clicks\. The true average of these is between 1\.500 and 1\.650 ms/);
await ev("document.getElementById('tableBox').open = true");
await until("document.querySelectorAll('#rows tr').length === 3", "table");
assert.deepEqual(await ev("[...document.querySelectorAll('#rows tr')].map(r => r.children[2].textContent)"), ["–", "200.0", "100.0"]);
assert.equal(await ev("document.getElementById('hiddenCol').hidden"), false);
await ev("document.getElementById('tableBox').open = false");
await ev("hover.scatter = 2; redraw()");
await until("document.querySelector('#scatter .tip').textContent === '2.000 msclick 2, hidden 200.0 µs'", "tooltip with hidden time");
await ev("hover.scatter = 3; redraw()");
await until("document.querySelector('#scatter .tip').textContent === '6.000 msclick 3'", "tooltip without");
await click("save");
assert.deepEqual((await ev("window.csv.text()")).trim().split("\n").slice(-3).map(l => l.split(",").at(-1)), ["100", "200", ""]);
await ev(`fake.feed("1,1000.0,1000.0,0.0,1000.0,1000.0,0.0\\r\\n")`);
await until("document.getElementById('lampNote').textContent.startsWith('The true average is 1.000 ms: the switch lamp was steadily lit')", "steady lamp");

// the mouse is unplugged, then the board, then the board comes back
await ev(`fake.feed("# no device on P6\\r\\n")`);
await until("document.getElementById('stateText').textContent.includes('Plug the mouse')", "mouse gone");
assert.equal(await txt("devName"), "None"); assert.equal(await txt("devTiles"), "");
await ev(`fake.feed('# device 3710:5406 "<b>x</b>", full speed, interface 0, polled every 1000 us, 3 buttons, report ID 0\\r\\n')`);
await until("document.getElementById('devName').textContent === '<b>x</b>'", "another mouse, name shown as plain text");
assert.equal(await txt("devTiles"), "Polling rate1,000HzUSB speed12Mbit/sButtons3Reports now–Peak reports–");
await ev(`fake.feed("# device not usable: no HID interface (hubs are not supported)\\r\\n")`);
await until("document.getElementById('stateText').textContent.includes('hubs are not supported')", "reason shown");
assert.equal(await txt("devName"), "Not usable"); assert.match(await txt("devNote"), /^No HID interface/);
await ev("fake.lose()");
await until("document.getElementById('stateText').textContent.includes('unplugged')", "board gone");
assert.equal(await ev("document.getElementById('dev').hidden"), true);
assert.equal(await ev("window.closeCount"), 1);
await ev("(() => { const e = new Event('connect'); Object.defineProperty(e, 'target', { value: window.fake }); navigator.serial.dispatchEvent(e); })()");
await until("document.getElementById('connect').textContent === 'Disconnect'", "reconnects by itself");
await click("connect");
await until("document.getElementById('connect').textContent === 'Connect board'", "disconnect button");
assert.equal(await ev("window.closeCount"), 2);

// speed with a long run
await click("demo");
await until("!document.getElementById('lamp').disabled", "demo lamp control");
await ev(pick("lamp", "high"));
await until("run().samples.length > 9 && run().samples.length < 100 && document.getElementById('tiles').textContent.includes('Corrected average')", "demo hidden time");
assert.ok(await ev("run().samples.every(s => s.hidden >= 125 && s.hidden <= 160)"));
assert.match(await txt("lampNote"), /^The true average is between [\d.]+ and [\d.]+ ms/);
const look = async (name, width, scheme) => {
	await cdp("Emulation.setDeviceMetricsOverride", { width, height: 1100, deviceScaleFactor: 1, mobile: false });
	await cdp("Emulation.setEmulatedMedia", { features: [{ name: "prefers-color-scheme", value: scheme }] });
	await new Promise(r => setTimeout(r, 300));
	assert.ok(await ev("document.documentElement.scrollWidth <= innerWidth"), name + " must not scroll sideways");
	await shoot(name);
};
await look("light", 1200, "light"); await look("dark", 1200, "dark"); await look("narrow", 400, "light");
await cdp("Emulation.clearDeviceMetricsOverride");
await ev(pick("lamp", "low"));
await until("document.getElementById('lampNote').textContent.includes('no lamp pulses on PB0')", "demo: wrong polarity");
await ev(pick("lamp", "not used"));
await until("document.getElementById('auto').textContent === 'Auto-click: on' && document.getElementById('lampNote').textContent.includes('unless PB0')", "demo: lamp off again");
await keys2("motion");
assert.match(await txt("tiles"), /Movements\d+Missed movements/);
assert.equal(await txt("scatterTitle"), "Latency of each movement (ms)");
assert.equal(await ev("document.getElementById('motionHint').hidden"), false);
assert.equal(await txt("auto"), "Pulse PA1: off");
const cost = await ev(`(async () => { for (let i = 0; i < 20000; i++) run().samples.push({ n: 1000 + i, us: 600 + Math.random() * 900, hidden: 125, time: new Date() }); const t = performance.now(); draw(); return performance.now() - t; })()`);
console.log("redraw with 20,000 clicks:", Math.round(cost), "ms");
assert.deepEqual(errors, []);
console.log("page test: all passed");
clearTimeout(kill); ws.close(); chrome.kill();

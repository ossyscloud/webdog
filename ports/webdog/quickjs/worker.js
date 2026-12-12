/* WebDog's dedicated workers: what a worker's global scope has (DedicatedWorkerGlobalScope), over the native
 * helpers worker.c gives it. Each worker is a QuickJS runtime of its own on a thread of its own; this runs first
 * in it, before the worker's script. There is no DOM here: events, timers, the console (to the page's console),
 * fetch and XMLHttpRequest (through the page's fetchers, on the main thread), URL, text coding, Blob, streams,
 * structured clone, importScripts. Much of it is ossys.js's own, without the DOM.
 *
 * Copyright 2026 The OSSys authors. Part of NetSurf; GNU General Public License, version 2.
 *
 * The script's value is a function: worker.c calls it with the natives (W) and what the page said of the worker
 * (info), and it gives back the hooks worker.c calls (receive, reply, tick, report, unhandled, settle).
 */
(function (W, info) {
"use strict";
const G = globalThis;
const def = (o, name, value) => Object.defineProperty(o, name, { value, writable: true, configurable: true, enumerable: false });

/* ---- errors and events ---------------------------------------------------- */

const codes = { IndexSizeError: 1, HierarchyRequestError: 3, WrongDocumentError: 4, InvalidCharacterError: 5, NotFoundError: 8, NotSupportedError: 9,
	InvalidStateError: 11, SyntaxError: 12, InvalidAccessError: 15, SecurityError: 18, NetworkError: 19, AbortError: 20, QuotaExceededError: 22, TimeoutError: 23, DataCloneError: 25 };
class DOMException extends Error {
	constructor(message, name) { super(message === undefined ? "" : String(message)); def(this, "name", name === undefined ? "Error" : String(name)); }
	get code() { return codes[this.name] || 0; }
}
const cloneError = (e) => new DOMException(String(e && e.message || e), "DataCloneError");

class Event {
	constructor(type, init) {
		if (arguments.length === 0) throw new TypeError("Event: a type is required");
		init = init || {};
		def(this, "_stop", 0);
		Object.assign(this, { type: String(type), bubbles: !!init.bubbles, cancelable: !!init.cancelable, composed: !!init.composed,
			defaultPrevented: false, target: null, currentTarget: null, srcElement: null, eventPhase: 0, isTrusted: false, timeStamp: perf.now() });
	}
	preventDefault() { if (this.cancelable) this.defaultPrevented = true; }
	stopPropagation() { this._stop |= 1; }
	stopImmediatePropagation() { this._stop |= 3; }
	get returnValue() { return !this.defaultPrevented; }
	set returnValue(v) { if (!v) this.preventDefault(); }
	get cancelBubble() { return !!this._stop; }
	set cancelBubble(v) { if (v) this._stop |= 1; }
	composedPath() { return this.currentTarget ? [this.currentTarget] : []; }
}
for (const [k, v] of Object.entries({ NONE: 0, CAPTURING_PHASE: 1, AT_TARGET: 2, BUBBLING_PHASE: 3 })) { Event[k] = v; Event.prototype[k] = v; }
function eventClass(name, keys, defaults) {
	const C = class extends Event {
		constructor(type, init) {
			super(type, init);
			for (const k of keys) this[k] = init && k in init ? init[k] : defaults[k];
		}
	};
	Object.defineProperty(C, "name", { value: name });
	def(G, name, C);
	return C;
}
const MessageEvent = eventClass("MessageEvent", ["data", "origin", "lastEventId", "source", "ports"], { data: null, origin: "", lastEventId: "", source: null, ports: [] });
const ErrorEvent = eventClass("ErrorEvent", ["message", "filename", "lineno", "colno", "error"], { message: "", filename: "", lineno: 0, colno: 0, error: undefined });
const PromiseRejectionEvent = eventClass("PromiseRejectionEvent", ["promise", "reason"], { promise: undefined, reason: undefined });
eventClass("CustomEvent", ["detail"], { detail: null });
eventClass("ProgressEvent", ["lengthComputable", "loaded", "total"], { lengthComputable: false, loaded: 0, total: 0 });
def(G, "Event", Event);
def(G, "DOMException", DOMException);

/* Listeners, kept apart from their targets (the global object is one). */
const listeners = new WeakMap();
class EventTarget {
	addEventListener(type, fn, o) {
		if (fn == null) return;
		let m = listeners.get(this); if (!m) listeners.set(this, m = new Map());
		let l = m.get(type); if (!l) m.set(type, l = []);
		const capture = typeof o === "object" && o !== null ? !!o.capture : !!o;
		if (l.some((x) => x.fn === fn && x.capture === capture)) return;
		const x = { fn, capture, once: typeof o === "object" && o !== null && !!o.once };
		l.push(x);
		const signal = typeof o === "object" && o !== null ? o.signal : null;
		if (signal) signal.addEventListener("abort", () => this.removeEventListener(type, fn, o));
	}
	removeEventListener(type, fn, o) {
		const m = listeners.get(this), l = m && m.get(type);
		const capture = typeof o === "object" && o !== null ? !!o.capture : !!o;
		if (l) { const i = l.findIndex((x) => x.fn === fn && x.capture === capture); if (i >= 0) { l[i].gone = true; l.splice(i, 1); } }
	}
	dispatchEvent(e) {
		try { e.target = e.srcElement = e.currentTarget = this; e.eventPhase = 2; } catch (x) { }
		const h = this["on" + e.type];
		if (typeof h === "function") { try { if (h.call(this, e) === false && e.cancelable) e.defaultPrevented = true; } catch (err) { report(err); } }
		const m = listeners.get(this), l = m && m.get(e.type);
		for (const x of l ? l.slice() : []) {
			if (x.gone || (e._stop & 2)) continue;
			if (x.once) this.removeEventListener(e.type, x.fn, x.capture);
			try { typeof x.fn === "function" ? x.fn.call(this, e) : x.fn.handleEvent(e); } catch (err) { report(err); }
		}
		try { e.currentTarget = null; e.eventPhase = 0; } catch (x) { }
		return !e.defaultPrevented;
	}
}
def(G, "EventTarget", EventTarget);

class AbortSignal extends EventTarget {
	constructor() { super(); this.aborted = false; this.reason = undefined; this.onabort = null; }
	throwIfAborted() { if (this.aborted) throw this.reason; }
	static abort(reason) { const c = new AbortController(); c.abort(reason); return c.signal; }
	static timeout(ms) { const c = new AbortController(); setTimeout(() => c.abort(new DOMException("timed out", "TimeoutError")), ms); return c.signal; }
	static any(list) { const c = new AbortController(); for (const s of list) { if (s.aborted) { c.abort(s.reason); break; } s.addEventListener("abort", () => c.abort(s.reason)); } return c.signal; }
}
class AbortController {
	constructor() { this.signal = new AbortSignal(); }
	abort(reason) {
		if (this.signal.aborted) return;
		this.signal.aborted = true;
		this.signal.reason = reason === undefined ? new DOMException("The operation was aborted.", "AbortError") : reason;
		this.signal.dispatchEvent(new Event("abort"));
	}
}
def(G, "AbortController", AbortController);
def(G, "AbortSignal", AbortSignal);

/* ---- the global scope ------------------------------------------------------- */

const illegal = function () { throw new TypeError("Illegal constructor"); };
const WorkerGlobalScope = function WorkerGlobalScope() { illegal(); };
WorkerGlobalScope.prototype = Object.create(EventTarget.prototype);
def(WorkerGlobalScope.prototype, "constructor", WorkerGlobalScope);
const DedicatedWorkerGlobalScope = function DedicatedWorkerGlobalScope() { illegal(); };
DedicatedWorkerGlobalScope.prototype = Object.create(WorkerGlobalScope.prototype);
def(DedicatedWorkerGlobalScope.prototype, "constructor", DedicatedWorkerGlobalScope);
Object.defineProperty(DedicatedWorkerGlobalScope.prototype, Symbol.toStringTag, { value: "DedicatedWorkerGlobalScope", configurable: true });
Object.setPrototypeOf(G, DedicatedWorkerGlobalScope.prototype);
def(G, "WorkerGlobalScope", WorkerGlobalScope);
def(G, "DedicatedWorkerGlobalScope", DedicatedWorkerGlobalScope);
for (const k of ["onmessage", "onmessageerror", "onerror", "onunhandledrejection", "onrejectionhandled", "onlanguagechange", "ononline", "onoffline"])
	Object.defineProperty(G, k, { value: null, writable: true, configurable: true, enumerable: true });
Object.defineProperty(G, "self", { get() { return G; }, set(v) { Object.defineProperty(G, "self", { value: v, writable: true, configurable: true }); }, configurable: true, enumerable: true });
def(G, "name", String(info.name || ""));

const t0 = W.now();
const perf = {
	now: () => W.now() - t0, timeOrigin: Date.now() - (W.now() - t0),
	mark() { }, measure() { }, getEntriesByType: () => [], getEntriesByName: () => [], getEntries: () => [], clearMarks() { }, clearMeasures() { },
	toJSON() { return { timeOrigin: this.timeOrigin }; },
};
def(G, "performance", perf);

/* Timers: kept here; worker.c asks tick() to run the first that is due (one at a time, its jobs run after it)
 * and how long until the next. */
const timers = new Map();
let timerSeq = 0;
function addTimer(fn, ms, args, repeat) {
	if (typeof fn !== "function") { const code = String(fn); fn = () => (0, eval)(code); }
	ms = Math.max(0, Number(ms) || 0);
	const id = ++timerSeq;
	timers.set(id, { at: W.now() + ms, fn, args, every: repeat ? ms : -1 });
	return id;
}
def(G, "setTimeout", function setTimeout(fn, ms, ...args) { return addTimer(fn, ms, args, false); });
def(G, "setInterval", function setInterval(fn, ms, ...args) { return addTimer(fn, ms, args, true); });
def(G, "clearTimeout", function clearTimeout(id) { timers.delete(id); });
def(G, "clearInterval", function clearInterval(id) { timers.delete(id); });
def(G, "queueMicrotask", function queueMicrotask(fn) { if (typeof fn !== "function") throw new TypeError("queueMicrotask: a function is required"); Promise.resolve().then(fn).catch(report); });
function tick() {
	if (!timers.size) return -1;
	const now = W.now();
	let id = 0, first = null;
	for (const [k, t] of timers) if (!first || t.at < first.at) { id = k; first = t; }
	if (first.at > now) return first.at - now;
	if (first.every >= 0) first.at = now + Math.max(first.every, 1); else timers.delete(id);
	try { first.fn.apply(G, first.args); } catch (e) { report(e); }
	return 0;
}

/* ---- structured clone (as ossys.js's: plain data straight to worker.c, Errors and Blobs through stand-ins) ---- */

function specialKind(o) {
	if (o instanceof Blob) return o instanceof File ? "File" : "Blob";
	if (o instanceof Error || Object.prototype.toString.call(o) === "[object Error]") return "Error";
	return null;
}
function prep(v) {
	let special = false;
	const seen = new Set();
	const check = (x) => {
		if (typeof x === "function" || typeof x === "symbol") throw cloneError(`${typeof x === "symbol" ? String(x) : "a function"} could not be cloned`);
		if (x === null || typeof x !== "object" || seen.has(x)) return;
		seen.add(x);
		if (ArrayBuffer.isView(x)) { if (x instanceof DataView) throw cloneError("a DataView could not be cloned"); return; }
		if (x instanceof ArrayBuffer || x instanceof SharedArrayBuffer || x instanceof Date || x instanceof RegExp) return;
		if (specialKind(x)) { special = true; return; }
		if (x instanceof Promise || x instanceof WeakMap || x instanceof WeakSet || x instanceof EventTarget) throw cloneError(`${Object.prototype.toString.call(x)} could not be cloned`);
		if (x instanceof Map) { for (const [k, y] of x) { check(k); check(y); } return; }
		if (x instanceof Set) { for (const y of x) check(y); return; }
		if (Array.isArray(x)) { for (let i = 0; i < x.length; i++) { const y = x[i]; if (typeof y === "object" || typeof y === "function" || typeof y === "symbol") check(y); } return; }
		for (const k of Object.keys(x)) {
			const d = Object.getOwnPropertyDescriptor(x, k);
			if (!d) continue;
			if (d.get || d.set) { special = true; check(x[k]); } else check(d.value);
		}
	};
	check(v);
	if (!special) return [v, 0];
	const memo = new Map(), specials = [];
	const copy = (x) => {
		if (x === null || typeof x !== "object") return x;
		if (memo.has(x)) return memo.get(x);
		let r;
		const kind = specialKind(x);
		if (kind === "Error") {
			r = {}; memo.set(x, r);
			specials.push([r, kind, { name: String(x.name), message: String(x.message), stack: String(x.stack || "") }]);
			return r;
		}
		if (kind) {
			r = {}; memo.set(x, r);
			specials.push([r, kind, { s: x._s, type: x.type, name: x.name, lastModified: x.lastModified }]);
			return r;
		}
		if (ArrayBuffer.isView(x) || x instanceof ArrayBuffer || x instanceof SharedArrayBuffer || x instanceof Date || x instanceof RegExp) return x;
		if (x instanceof Map) { r = new Map(); memo.set(x, r); for (const [k, y] of x) r.set(copy(k), copy(y)); return r; }
		if (x instanceof Set) { r = new Set(); memo.set(x, r); for (const y of x) r.add(copy(y)); return r; }
		if (Array.isArray(x)) { r = new Array(x.length); memo.set(x, r); for (let i = 0; i < x.length; i++) if (i in x) r[i] = copy(x[i]); return r; }
		r = {}; memo.set(x, r);
		for (const k of Object.keys(x)) r[k] = copy(x[k]);
		return r;
	};
	const graph = copy(v);
	return [[graph, specials], 1];
}
const errorTypes = { EvalError, RangeError, ReferenceError, SyntaxError, TypeError, URIError };
function unprep(v, env) {
	if (!env) return v;
	for (const [o, kind, d] of v[1]) {
		if (kind === "Error") {
			Object.setPrototypeOf(o, (errorTypes[d.name] || Error).prototype);
			def(o, "message", d.message);
			def(o, "stack", d.stack);
		} else {
			Object.setPrototypeOf(o, (kind === "File" ? File : Blob).prototype);
			def(o, "_s", d.s);
			o.type = d.type;
			if (kind === "File") { o.name = d.name; o.lastModified = d.lastModified; }
		}
	}
	return v[0];
}
function transferList(t) {
	const l = Array.isArray(t) ? t : t && typeof t === "object" && Array.isArray(t.transfer) ? t.transfer : [];
	for (const x of l) if (!(x instanceof ArrayBuffer)) throw cloneError("only ArrayBuffers can be transferred");
	if (new Set(l).size !== l.length) throw cloneError("an ArrayBuffer is in the transfer list twice");
	return l;
}
def(G, "structuredClone", function structuredClone(v, o) {
	const t = transferList(o);
	const [p, env] = prep(v);
	let r;
	try { r = W.clone(p, t, env); } catch (e) { throw cloneError(e); }
	return unprep(r, env);
});
def(G, "postMessage", function postMessage(data, transfer) {
	if (arguments.length === 0) throw new TypeError("postMessage: a message is required");
	const t = transferList(transfer);
	const [p, env] = prep(data);
	try { W.post(p, t, env); } catch (e) { throw cloneError(e); }
});
def(G, "close", function close() { W.close(); });

/* ---- the console: to the page's, as ossys.js formats it -------------------------- */

const describe = (() => {
	const quote = (s) => "'" + s.replace(/\\/g, "\\\\").replace(/'/g, "\\'").replace(/\n/g, "\\n") + "'";
	const keyOf = (k) => (typeof k === "symbol" ? `[${String(k)}]` : /^[A-Za-z_$][\w$]*$/.test(k) || /^(0|[1-9]\d*)$/.test(k) ? k : quote(k));
	const MAX = 100;
	const name = (o) => { try { const c = Object.getPrototypeOf(o); const k = c && c.constructor; return k && typeof k.name === "string" && k.name !== "Object" ? k.name : ""; } catch (e) { return ""; } };
	function value(v, depth, seen, top) {
		switch (typeof v) {
		case "string": return top ? v : quote(v);
		case "number": return Object.is(v, -0) ? "-0" : String(v);
		case "bigint": return v + "n";
		case "symbol": case "boolean": return String(v);
		case "undefined": return "undefined";
		case "function": return /^class[\s{]/.test(Function.prototype.toString.call(v)) ? `class ${v.name || "(anonymous)"}` : `ƒ ${v.name || ""}()`;
		}
		if (v === null) return "null";
		if (v === G) return "DedicatedWorkerGlobalScope";
		if (seen.includes(v)) return "[Circular]";
		try {
			if (v instanceof Error) {
				const head = `${v.name || "Error"}${v.message ? ": " + v.message : ""}`;
				const st = typeof v.stack === "string" ? v.stack.trimEnd() : "";
				return st ? (st.startsWith(head) ? st : head + "\n" + st) : head;
			}
			if (v instanceof Date) return isNaN(v) ? "Invalid Date" : v.toString();
			if (v instanceof RegExp) return String(v);
			if (v instanceof Promise) return "Promise {…}";
		} catch (e) { }
		const inner = seen.concat([v]);
		const more = (n) => (n > MAX ? ", …" : "");
		if (Array.isArray(v)) {
			if (depth >= 2) return `Array(${v.length})`;
			const parts = [];
			for (let i = 0; i < v.length && i < MAX; i++) parts.push(i in v ? value(v[i], depth + 1, inner, false) : "empty");
			return `[${parts.join(", ")}${more(v.length)}]`;
		}
		if (ArrayBuffer.isView(v) && !(v instanceof DataView)) return `${name(v)}(${v.length}) [${Array.from(v.slice(0, MAX), (x) => value(x, depth + 1, inner, false)).join(", ")}${more(v.length)}]`;
		if (v instanceof ArrayBuffer) return `ArrayBuffer(${v.byteLength})`;
		if (v instanceof Map || v instanceof Set) {
			const kind = v instanceof Map ? "Map" : "Set";
			if (depth >= 2) return `${kind}(${v.size})`;
			const parts = [];
			for (const x of v) { if (parts.length >= MAX) break; parts.push(kind === "Map" ? `${value(x[0], depth + 1, inner, false)} => ${value(x[1], depth + 1, inner, false)}` : value(x, depth + 1, inner, false)); }
			return `${kind}(${v.size}) {${parts.join(", ")}${more(v.size)}}`;
		}
		const prefix = name(v);
		if (depth >= 2) return prefix ? `${prefix} {…}` : "{…}";
		let keys;
		try { keys = Object.keys(v); } catch (e) { return prefix || "{…}"; }
		const parts = [];
		for (const k of keys.slice(0, MAX)) { let x; try { x = v[k]; } catch (e) { x = "(…)"; } parts.push(`${keyOf(k)}: ${value(x, depth + 1, inner, false)}`); }
		const text = `{${parts.join(", ")}${more(keys.length)}}`;
		return prefix ? `${prefix} ${text}` : text;
	}
	return (v, top) => value(v, 0, [], top);
})();
function formatLog(args) {
	let rest = 0, out = "";
	if (typeof args[0] === "string") {
		rest = 1;
		out = args[0].replace(/%([sdifoOc%])/g, (m, c) => {
			if (c === "%") return "%";
			if (rest >= args.length) return m;
			const v = args[rest++];
			switch (c) {
			case "s": return typeof v === "string" ? v : typeof v === "object" && v !== null ? describe(v, false) : String(v);
			case "d": case "i": return typeof v === "bigint" ? v + "n" : typeof v === "symbol" ? "NaN" : String(parseInt(v, 10));
			case "f": return typeof v === "symbol" ? "NaN" : String(parseFloat(v));
			case "c": return "";
			default: return describe(v, false);
			}
		});
	} else if (args.length) { out = describe(args[0], true); rest = 1; }
	for (; rest < args.length; rest++) out += " " + describe(args[rest], true);
	return out;
}
const con = {};
for (const k of ["log", "info", "debug", "warn", "error", "dir", "trace"])
	def(con, k, function (...args) {
		let s = formatLog(args);
		if (k === "trace") s = (s ? "Trace: " + s : "Trace") + "\n" + String(new Error().stack || "").split("\n").slice(1).join("\n").trimEnd();
		W.console(k === "dir" || k === "trace" ? "log" : k, s);
	});
def(con, "assert", function (ok, ...args) { if (!ok) con.error(...(args.length ? (typeof args[0] === "string" ? ["Assertion failed: " + args[0], ...args.slice(1)] : ["Assertion failed:", ...args]) : ["Assertion failed"])); });
const counts = new Map(), times = new Map();
def(con, "count", function (label = "default") { label = String(label); const n = (counts.get(label) || 0) + 1; counts.set(label, n); con.info(`${label}: ${n}`); });
def(con, "countReset", function (label = "default") { counts.delete(String(label)); });
def(con, "time", function (label = "default") { times.set(String(label), perf.now()); });
def(con, "timeEnd", function (label = "default") { label = String(label); const t = times.get(label); if (t !== undefined) { times.delete(label); con.info(`${label}: ${perf.now() - t} ms`); } });
def(con, "timeLog", function (label = "default") { label = String(label); const t = times.get(label); if (t !== undefined) con.info(`${label}: ${perf.now() - t} ms`); });
def(con, "table", function (data) { con.log(data); });
for (const k of ["group", "groupCollapsed", "groupEnd", "clear", "timeStamp", "profile", "profileEnd"]) def(con, k, function () { });
def(G, "console", con);

/* ---- small things ---------------------------------------------------------------- */

const nav = Object.create({ [Symbol.toStringTag]: "WorkerNavigator" });
const ua = String(info.ua || "");
const navInfo = info.nav || {};
for (const [k, v] of Object.entries({ userAgent: ua, appName: "Netscape", appCodeName: "Mozilla", appVersion: ua.replace(/^Mozilla\//, ""), product: "Gecko",
	platform: String(navInfo.platform || ""), language: String(navInfo.language || "en-GB"), languages: Object.freeze((navInfo.languages || ["en-GB", "en"]).slice()),
	hardwareConcurrency: Number(navInfo.hardwareConcurrency) || 1, onLine: true }))
	Object.defineProperty(nav, k, { value: v, enumerable: true, configurable: true });
def(G, "navigator", nav);
def(G, "WorkerNavigator", function WorkerNavigator() { illegal(); });

const B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
def(G, "btoa", function btoa(s) {
	s = String(s);
	let r = "";
	for (let i = 0; i < s.length; i += 3) {
		const a = s.charCodeAt(i), b = s.charCodeAt(i + 1), c = s.charCodeAt(i + 2);
		if (a > 255 || b > 255 || c > 255) throw new DOMException("btoa: a character out of range", "InvalidCharacterError");
		const n = (a << 16) | ((b || 0) << 8) | (c || 0);
		r += B64[n >> 18] + B64[(n >> 12) & 63] + (i + 1 < s.length ? B64[(n >> 6) & 63] : "=") + (i + 2 < s.length ? B64[n & 63] : "=");
	}
	return r;
});
def(G, "atob", function atob(s) {
	s = String(s).replace(/[\s=]+/g, "");
	let r = "", bits = 0, n = 0;
	for (const ch of s) {
		const v = B64.indexOf(ch);
		if (v < 0) throw new DOMException("atob: not base64", "InvalidCharacterError");
		n = (n << 6) | v; bits += 6;
		if (bits >= 8) { bits -= 8; r += String.fromCharCode((n >> bits) & 255); }
	}
	return r;
});
def(G, "TextEncoder", class TextEncoder {
	get encoding() { return "utf-8"; }
	encode(s) { return new Uint8Array(W.encode(String(s ?? ""))); }
	encodeInto(s, a) { const b = this.encode(s), n = Math.min(b.length, a.length); a.set(b.subarray(0, n)); return { read: String(s).length, written: n }; }
});
const bytesOf = (b) => (b instanceof ArrayBuffer || b instanceof SharedArrayBuffer ? new Uint8Array(b) : ArrayBuffer.isView(b) ? new Uint8Array(b.buffer, b.byteOffset, b.byteLength) : new Uint8Array(0));
class TextDecoder {
	constructor(label, o) {
		this.encoding = String(label || "utf-8").toLowerCase().replace(/^utf8$/, "utf-8");
		this.fatal = !!(o && o.fatal); this.ignoreBOM = !!(o && o.ignoreBOM);
		def(this, "_rest", null); def(this, "_on", false);
	}
	decode(b, o) {
		let bytes = bytesOf(b);
		const stream = !!(o && o.stream);
		if (this.encoding !== "utf-8") { let t = ""; for (let i = 0; i < bytes.length; i += 8192) t += String.fromCharCode.apply(null, Array.from(bytes.subarray(i, i + 8192))); return t; }
		if (this._rest) { const j = new Uint8Array(this._rest.length + bytes.length); j.set(this._rest); j.set(bytes, this._rest.length); bytes = j; this._rest = null; }
		if (stream) {
			let i = bytes.length, k = 0;
			while (k < 3 && i > 0 && (bytes[i - 1] & 0xc0) === 0x80) { i--; k++; }
			if (i > 0) {
				const lead = bytes[i - 1], need = lead >= 0xf0 ? 4 : lead >= 0xe0 ? 3 : lead >= 0xc0 ? 2 : 1;
				if (need > k + 1) { this._rest = bytes.slice(i - 1); bytes = bytes.subarray(0, i - 1); }
			}
		}
		let t = bytes.length ? W.decode(bytes.slice().buffer) : "";
		if (!this._on && !this.ignoreBOM && t.charCodeAt(0) === 0xfeff) t = t.slice(1);
		this._on = stream && (this._on || t.length > 0);
		return t;
	}
}
def(G, "TextDecoder", TextDecoder);
def(G, "crypto", {
	getRandomValues(a) {
		if (!ArrayBuffer.isView(a) || a instanceof Float32Array || a instanceof Float64Array || a instanceof DataView) throw new TypeError("getRandomValues: an integer typed array is required");
		if (a.byteLength > 65536) throw new DOMException("getRandomValues: more than 65536 bytes", "QuotaExceededError");
		new Uint8Array(a.buffer, a.byteOffset, a.byteLength).set(new Uint8Array(W.random(a.byteLength)));
		return a;
	},
	randomUUID() {
		const b = new Uint8Array(W.random(16));
		b[6] = (b[6] & 15) | 64; b[8] = (b[8] & 63) | 128;
		const h = [...b].map((x) => x.toString(16).padStart(2, "0")).join("");
		return `${h.slice(0, 8)}-${h.slice(8, 12)}-${h.slice(12, 16)}-${h.slice(16, 20)}-${h.slice(20)}`;
	},
});
def(G, "reportError", function reportError(e) { report(e); });

/* ---- URL ---------------------------------------------------------------------------- */

class URLSearchParams {
	constructor(init) {
		def(this, "_p", []);
		if (typeof init === "string") { for (const part of init.replace(/^\?/, "").split("&")) if (part) { const i = part.indexOf("="); const d = (x) => decodeURIComponent(x.replace(/\+/g, " ")); this._p.push(i < 0 ? [d(part), ""] : [d(part.slice(0, i)), d(part.slice(i + 1))]); } }
		else if (init && typeof init === "object") { for (const [k, v] of (Symbol.iterator in init ? init : Object.entries(init))) this._p.push([String(k), String(v)]); }
	}
	append(k, v) { this._p.push([String(k), String(v)]); this._u?.(); }
	delete(k) { def(this, "_p", this._p.filter((x) => x[0] !== k)); this._u?.(); }
	get(k) { const x = this._p.find((p) => p[0] === k); return x ? x[1] : null; }
	getAll(k) { return this._p.filter((p) => p[0] === k).map((p) => p[1]); }
	has(k) { return this._p.some((p) => p[0] === k); }
	set(k, v) { const i = this._p.findIndex((p) => p[0] === k); if (i < 0) this._p.push([String(k), String(v)]); else { this._p[i][1] = String(v); def(this, "_p", this._p.filter((p, j) => j <= i || p[0] !== k)); } this._u?.(); }
	sort() { this._p.sort((a, b) => (a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0)); this._u?.(); }
	forEach(fn, t) { for (const [k, v] of this._p) fn.call(t, v, k, this); }
	keys() { return this._p.map((p) => p[0])[Symbol.iterator](); }
	values() { return this._p.map((p) => p[1])[Symbol.iterator](); }
	entries() { return this._p.map((p) => [p[0], p[1]])[Symbol.iterator](); }
	[Symbol.iterator]() { return this.entries(); }
	get size() { return this._p.length; }
	toString() { const e = (x) => encodeURIComponent(x).replace(/%20/g, "+"); return this._p.map(([k, v]) => e(k) + "=" + e(v)).join("&"); }
}
const URLRE = /^([a-zA-Z][a-zA-Z0-9+.-]*:)(?:\/\/(?:([^:@/?#]*)(?::([^@/?#]*))?@)?(\[[^\]]*\]|[^:/?#]*)(?::(\d*))?)?([^?#]*)(\?[^#]*)?(#.*)?$/;
const defaultPorts = { "http:": "80", "https:": "443", "ws:": "80", "wss:": "443", "ftp:": "21" };
function normPath(p) {
	const out = [];
	for (const seg of p.split("/").slice(1)) { if (seg === "..") out.pop(); else if (seg !== ".") out.push(seg); }
	const last = p.split("/").pop();
	return "/" + out.join("/") + (last === "." || last === ".." ? "/" : "");
}
const blobURLs = new Map();
class URL {
	constructor(url, base) {
		url = String(url).trim();
		let m = URLRE.exec(url);
		if (!m) {
			if (base === undefined) throw new TypeError(`Invalid URL: ${url}`);
			const b = new URL(base);
			let rest = url;
			if (rest.startsWith("//")) m = URLRE.exec(b.protocol + rest);
			else {
				let path = b.pathname, search = b.search, hash = "";
				const h = rest.indexOf("#"); if (h >= 0) { hash = rest.slice(h); rest = rest.slice(0, h); }
				const q = rest.indexOf("?"); if (q >= 0) { search = rest.slice(q); rest = rest.slice(0, q); } else if (rest) search = "";
				if (rest) path = rest.startsWith("/") ? normPath(rest) : normPath(b.pathname.replace(/[^/]*$/, "") + rest);
				m = URLRE.exec(`${b.protocol}//${b.username ? b.username + (b.password ? ":" + b.password : "") + "@" : ""}${b.host}${path}${search}${hash}`);
			}
			if (!m) throw new TypeError(`Invalid URL: ${url}`);
		}
		const special = m[1].toLowerCase() in defaultPorts || m[1] === "file:";
		def(this, "_", {
			protocol: m[1].toLowerCase(), username: m[2] || "", password: m[3] || "", hostname: (m[4] || "").toLowerCase(),
			port: m[5] && m[5] !== defaultPorts[m[1].toLowerCase()] ? m[5] : "",
			pathname: m[6] ? (special ? normPath(m[6].startsWith("/") ? m[6] : "/" + m[6]) : m[6]) : (special ? "/" : ""),
			search: m[7] && m[7] !== "?" ? m[7] : "", hash: m[8] && m[8] !== "#" ? m[8] : "",
		});
		def(this, "searchParams", new URLSearchParams(this._.search));
		this.searchParams._u = () => { const s = this.searchParams.toString(); this._.search = s ? "?" + s : ""; };
	}
	get protocol() { return this._.protocol; } set protocol(v) { this._.protocol = String(v).replace(/:?$/, ":"); }
	get username() { return this._.username; } set username(v) { this._.username = v; }
	get password() { return this._.password; } set password(v) { this._.password = v; }
	get hostname() { return this._.hostname; } set hostname(v) { this._.hostname = v; }
	get port() { return this._.port; } set port(v) { this._.port = String(v); }
	get host() { return this._.hostname + (this._.port ? ":" + this._.port : ""); }
	set host(v) { const [h, p] = String(v).split(":"); this._.hostname = h; this._.port = p || ""; }
	get origin() { return this._.protocol in defaultPorts ? `${this._.protocol}//${this.host}` : this._.protocol === "blob:" ? (() => { try { return new URL(this._.pathname).origin; } catch (e) { return "null"; } })() : "null"; }
	get pathname() { return this._.pathname; } set pathname(v) { this._.pathname = String(v).startsWith("/") ? v : "/" + v; }
	get search() { return this._.search; } set search(v) { v = String(v); this._.search = v && v !== "?" ? (v.startsWith("?") ? v : "?" + v) : ""; def(this, "searchParams", new URLSearchParams(this._.search)); }
	get hash() { return this._.hash; } set hash(v) { v = String(v); this._.hash = v && v !== "#" ? (v.startsWith("#") ? v : "#" + v) : ""; }
	get href() {
		const u = this._;
		const auth = u.username ? u.username + (u.password ? ":" + u.password : "") + "@" : "";
		const slashes = u.protocol in defaultPorts || u.protocol === "file:" || u.hostname ? "//" : "";
		return `${u.protocol}${slashes}${auth}${this.host}${u.pathname}${u.search}${u.hash}`;
	}
	set href(v) { const n = new URL(v); def(this, "_", n._); def(this, "searchParams", n.searchParams); }
	toString() { return this.href; }
	toJSON() { return this.href; }
	static canParse(u, b) { try { new URL(u, b); return true; } catch (e) { return false; } }
	static parse(u, b) { try { return new URL(u, b); } catch (e) { return null; } }
	static createObjectURL(b) {
		if (!(b instanceof Blob)) throw new TypeError("createObjectURL: a Blob is required");
		const u = `blob:${G.origin}/${G.crypto.randomUUID()}`;
		blobURLs.set(u, b);
		return u;
	}
	static revokeObjectURL(u) { blobURLs.delete(String(u)); }
}
def(G, "URL", URL);
def(G, "URLSearchParams", URLSearchParams);

/* The worker's location: its script's URL, after any redirection. */
const here = new URL(String(info.href));
class WorkerLocation {
	get href() { return here.href; } get origin() { return here.origin; } get protocol() { return here.protocol; } get host() { return here.host; }
	get hostname() { return here.hostname; } get port() { return here.port; } get pathname() { return here.pathname; } get search() { return here.search; }
	get hash() { return here.hash; } toString() { return here.href; }
}
def(G, "WorkerLocation", WorkerLocation);
def(G, "location", new WorkerLocation());
def(G, "origin", String(info.origin || here.origin));
def(G, "isSecureContext", /^(https:|file:|https?:\/\/(localhost|127\.0\.0\.1)[:/])/.test(String(info.page || here.href)));
const resolve = (u) => new URL(String(u), here.href).href;
const setHere = (u) => { try { def(here, "_", new URL(u)._); } catch (e) { } };

/* ---- Blob, requests ------------------------------------------------------------------- */

class Blob {
	constructor(parts, o) {
		const strs = (parts || []).map((p) => (p instanceof ArrayBuffer ? W.decode(p) : ArrayBuffer.isView(p) ? W.decode(p.buffer.slice(p.byteOffset, p.byteOffset + p.byteLength)) : p instanceof Blob ? p._s : String(p)));
		def(this, "_s", strs.join(""));
		this.type = (o && o.type) || "";
	}
	get size() { return W.encode(this._s).byteLength; }
	text() { return Promise.resolve(this._s); }
	arrayBuffer() { return Promise.resolve(W.encode(this._s)); }
	bytes() { return Promise.resolve(new Uint8Array(W.encode(this._s))); }
	slice(a, b, t) { return new Blob([this._s.slice(a, b)], { type: t }); }
	stream() { const s = this._s; return new ReadableStream({ start(c) { if (s) c.enqueue(new Uint8Array(W.encode(s))); c.close(); } }); }
}
class File extends Blob { constructor(parts, name, o) { super(parts, o); this.name = String(name); this.lastModified = (o && o.lastModified) || Date.now(); } }
def(G, "Blob", Blob);
def(G, "File", File);
class FileReader extends EventTarget {
	constructor() { super(); this.readyState = 0; this.result = null; this.error = null; for (const k of ["onload", "onloadend", "onloadstart", "onerror", "onabort", "onprogress"]) this[k] = null; }
	_read(p) { this.readyState = 1; p.then((r) => { this.result = r; this.readyState = 2; this.dispatchEvent(new ProgressEvent("load")); this.dispatchEvent(new ProgressEvent("loadend")); }); }
	readAsText(b) { this._read(b.text()); }
	readAsArrayBuffer(b) { this._read(b.arrayBuffer()); }
	readAsDataURL(b) { this._read(b.text().then((t) => `data:${b.type || "application/octet-stream"};base64,${btoa(unescape(encodeURIComponent(t)))}`)); }
	abort() { }
}
def(G, "FileReader", FileReader);
def(G, "FileReaderSync", class FileReaderSync {
	readAsText(b) { return b._s; }
	readAsArrayBuffer(b) { return W.encode(b._s); }
	readAsDataURL(b) { return `data:${b.type || "application/octet-stream"};base64,${btoa(unescape(encodeURIComponent(b._s)))}`; }
});
class FormData {
	constructor() { def(this, "_p", []); }
	append(k, v) { this._p.push([String(k), v instanceof Blob ? v : String(v)]); }
	set(k, v) { this.delete(k); this.append(k, v); }
	get(k) { const x = this._p.find((p) => p[0] === k); return x ? x[1] : null; }
	getAll(k) { return this._p.filter((p) => p[0] === k).map((p) => p[1]); }
	has(k) { return this._p.some((p) => p[0] === k); }
	delete(k) { def(this, "_p", this._p.filter((p) => p[0] !== k)); }
	forEach(fn, t) { for (const [k, v] of this._p) fn.call(t, v, k, this); }
	entries() { return this._p[Symbol.iterator](); }
	[Symbol.iterator]() { return this.entries(); }
}
def(G, "FormData", FormData);

class Headers {
	constructor(init) {
		def(this, "_h", new Map());
		if (init instanceof Headers) init.forEach((v, k) => this.append(k, v));
		else if (Array.isArray(init)) for (const [k, v] of init) this.append(k, v);
		else if (init && typeof init === "object") for (const k of Object.keys(init)) this.append(k, init[k]);
	}
	append(k, v) { k = String(k).toLowerCase(); const o = this._h.get(k); this._h.set(k, o === undefined ? String(v) : o + ", " + v); }
	set(k, v) { this._h.set(String(k).toLowerCase(), String(v)); }
	get(k) { const v = this._h.get(String(k).toLowerCase()); return v === undefined ? null : v; }
	has(k) { return this._h.has(String(k).toLowerCase()); }
	delete(k) { this._h.delete(String(k).toLowerCase()); }
	forEach(fn, t) { for (const [k, v] of [...this._h].sort()) fn.call(t, v, k, this); }
	keys() { return [...this._h.keys()].sort()[Symbol.iterator](); }
	values() { return [...this._h].sort().map((x) => x[1])[Symbol.iterator](); }
	entries() { return [...this._h].sort()[Symbol.iterator](); }
	[Symbol.iterator]() { return this.entries(); }
}
function headersFrom(text) {
	const h = new Headers();
	for (const line of String(text).split("\n")) { const i = line.indexOf(":"); if (i > 0) h.append(line.slice(0, i).trim(), line.slice(i + 1).trim()); }
	return h;
}

/* Streams, as ossys.js has them (a default controller and reader; queues in memory). */
class ReadableStreamDefaultController {
	constructor(s) { def(this, "_s", s); }
	get desiredSize() { const s = this._s; return s._state === "errored" ? null : s._state === "closed" ? 0 : s._hwm - s._size; }
	enqueue(chunk) {
		const s = this._s;
		if (s._closing || s._state !== "readable") throw new TypeError("the stream is closed");
		if (s._reads.length) s._reads.shift().resolve({ value: chunk, done: false });
		else { s._queue.push(chunk); s._size += s._sizeOf(chunk); }
		s._pullIfNeeded();
	}
	close() { const s = this._s; if (s._closing || s._state !== "readable") throw new TypeError("the stream is closed"); s._closing = true; if (!s._queue.length) s._finish(); }
	error(e) { this._s._error(e); }
}
class ReadableStreamDefaultReader {
	constructor(stream) {
		if (stream._reader) throw new TypeError("the stream is locked to a reader");
		stream._reader = this;
		def(this, "_s", stream);
		this.closed = stream._closed;
	}
	read() {
		const s = this._s;
		if (!s) return Promise.reject(new TypeError("the reader was released"));
		if (s._queue.length) {
			const v = s._queue.shift();
			s._size -= s._sizeOf(v);
			if (s._closing && !s._queue.length) s._finish(); else s._pullIfNeeded();
			return Promise.resolve({ value: v, done: false });
		}
		if (s._state === "closed") return Promise.resolve({ value: undefined, done: true });
		if (s._state === "errored") return Promise.reject(s._err);
		return new Promise((resolve, reject) => { s._reads.push({ resolve, reject }); s._pullIfNeeded(); });
	}
	releaseLock() { const s = this._s; if (!s) return; for (const r of s._reads.splice(0)) r.reject(new TypeError("the reader was released")); s._reader = null; this._s = null; }
	cancel(r) { return this._s ? this._s._cancel(r) : Promise.reject(new TypeError("the reader was released")); }
}
class ReadableStream {
	constructor(source, strategy) {
		source = source || {}; strategy = strategy || {};
		for (const [k, v] of [["_queue", []], ["_reads", []], ["_size", 0], ["_state", "readable"], ["_closing", false], ["_reader", null],
			["_source", source], ["_started", false], ["_pulling", false], ["_again", false], ["_err", undefined],
			["_hwm", strategy.highWaterMark === undefined ? (source.type === "bytes" ? 0 : 1) : Number(strategy.highWaterMark)],
			["_sizeOf", typeof strategy.size === "function" ? strategy.size : () => 1]]) def(this, k, v);
		def(this, "_closed", new Promise((res, rej) => { def(this, "_res", res); def(this, "_rej", rej); }));
		this._closed.catch(() => {});
		def(this, "_controller", new ReadableStreamDefaultController(this));
		let started;
		try { started = source.start ? source.start.call(source, this._controller) : undefined; } catch (e) { this._error(e); started = undefined; }
		Promise.resolve(started).then(() => { this._started = true; this._pullIfNeeded(); }, (e) => this._error(e));
	}
	_pullIfNeeded() {
		if (!this._started || this._state !== "readable" || this._closing || typeof this._source.pull !== "function") return;
		if (!this._reads.length && this._hwm - this._size <= 0) return;
		if (this._pulling) { this._again = true; return; }
		this._pulling = true;
		Promise.resolve().then(() => this._source.pull.call(this._source, this._controller)).then(() => {
			this._pulling = false;
			if (this._again) { this._again = false; this._pullIfNeeded(); }
		}, (e) => this._error(e));
	}
	_finish() { this._state = "closed"; for (const r of this._reads.splice(0)) r.resolve({ value: undefined, done: true }); this._res(); }
	_error(e) {
		if (this._state !== "readable") return;
		this._state = "errored"; this._err = e; this._queue.length = 0;
		for (const r of this._reads.splice(0)) r.reject(e);
		this._rej(e);
	}
	_cancel(r) {
		if (this._state === "closed") return Promise.resolve();
		if (this._state === "errored") return Promise.reject(this._err);
		this._queue.length = 0; this._size = 0;
		this._finish();
		return Promise.resolve(typeof this._source.cancel === "function" ? this._source.cancel.call(this._source, r) : undefined).then(() => undefined);
	}
	get locked() { return this._reader !== null; }
	getReader() { return new ReadableStreamDefaultReader(this); }
	cancel(r) { return this._reader ? Promise.reject(new TypeError("the stream is locked to a reader")) : this._cancel(r); }
	tee() {
		const reader = this.getReader(), cs = [];
		const pull = () => reader.read().then(({ value, done }) => { for (const c of cs) try { if (done) c.close(); else c.enqueue(value); } catch (e) { } }, (e) => { for (const c of cs) c.error(e); });
		return [0, 1].map(() => new ReadableStream({ start(c) { cs.push(c); }, pull }));
	}
	pipeTo(dest, o) {
		o = o || {};
		const reader = this.getReader(), writer = dest.getWriter();
		const step = () => reader.read().then(({ value, done }) => (done ? (o.preventClose ? undefined : writer.close()) : writer.write(value).then(step)));
		return step().then(() => { reader.releaseLock(); writer.releaseLock(); }, (e) => {
			reader.releaseLock();
			if (!o.preventAbort) writer.abort(e).catch(() => {});
			writer.releaseLock();
			throw e;
		});
	}
	pipeThrough(t, o) { this.pipeTo(t.writable, o).catch(() => {}); return t.readable; }
	values(o) {
		const reader = this.getReader(), keep = !!(o && o.preventCancel);
		return {
			next: () => reader.read().then((r) => { if (r.done) reader.releaseLock(); return r; }),
			return: (v) => { const p = keep || !reader._s ? Promise.resolve() : reader.cancel(v); reader.releaseLock(); return p.then(() => ({ value: v, done: true })); },
			[Symbol.asyncIterator]() { return this; },
		};
	}
	[Symbol.asyncIterator](o) { return this.values(o); }
	static from(it) {
		const i = it[Symbol.asyncIterator] ? it[Symbol.asyncIterator]() : it[Symbol.iterator]();
		return new ReadableStream({
			pull(c) { return Promise.resolve(i.next()).then((r) => { if (r.done) c.close(); else return Promise.resolve(r.value).then((v) => c.enqueue(v)); }); },
			cancel(r) { if (i.return) return i.return(r); },
		});
	}
}
class WritableStreamDefaultWriter {
	constructor(s) { if (s._writer) throw new TypeError("the stream is locked to a writer"); s._writer = this; def(this, "_s", s); this.closed = s._closed; this.ready = Promise.resolve(); }
	get desiredSize() { return this._s && this._s._state === "writable" ? 1 : 0; }
	write(c) { return this._s ? this._s._op({ chunk: c }) : Promise.reject(new TypeError("the writer was released")); }
	close() { return this._s ? this._s._op({ close: true }) : Promise.reject(new TypeError("the writer was released")); }
	abort(r) { return this._s ? this._s._abort(r) : Promise.reject(new TypeError("the writer was released")); }
	releaseLock() { if (this._s) this._s._writer = null; this._s = null; }
}
class WritableStream {
	constructor(sink) {
		sink = sink || {};
		def(this, "_sink", sink); def(this, "_state", "writable"); def(this, "_writer", null); def(this, "_err", undefined);
		def(this, "_closed", new Promise((res, rej) => { def(this, "_res", res); def(this, "_rej", rej); }));
		this._closed.catch(() => {});
		const abort = new AbortController();
		def(this, "_controller", { error: (e) => this._fail(e), signal: abort.signal });
		def(this, "_chain", Promise.resolve().then(() => (sink.start ? sink.start.call(sink, this._controller) : undefined)));
	}
	_op(op) {
		if (this._state !== "writable") return Promise.reject(this._err || new TypeError("the stream is closed"));
		if (op.close) this._state = "closing";
		const sink = this._sink;
		const p = this._chain.then(() => {
			if (this._state === "errored") throw this._err;
			if (!op.close) return sink.write ? sink.write.call(sink, op.chunk, this._controller) : undefined;
			return Promise.resolve(sink.close ? sink.close.call(sink) : undefined).then(() => { this._state = "closed"; this._res(); });
		});
		this._chain = p.then(() => {}, (e) => this._fail(e));
		return p;
	}
	_fail(e) { if (this._state === "errored" || this._state === "closed") return; this._state = "errored"; this._err = e; this._rej(e); }
	_abort(r) {
		if (this._state === "closed" || this._state === "errored") return Promise.resolve();
		this._fail(r);
		return Promise.resolve(this._sink.abort ? this._sink.abort.call(this._sink, r) : undefined).then(() => undefined);
	}
	get locked() { return this._writer !== null; }
	getWriter() { return new WritableStreamDefaultWriter(this); }
	close() { return this._writer ? Promise.reject(new TypeError("the stream is locked to a writer")) : this._op({ close: true }); }
	abort(r) { return this._writer ? Promise.reject(new TypeError("the stream is locked to a writer")) : this._abort(r); }
}
class TransformStream {
	constructor(t, ws, rs) {
		t = t || {};
		let rc;
		this.readable = new ReadableStream({ start(c) { rc = c; } }, rs);
		const ctrl = { enqueue: (c) => rc.enqueue(c), error: (e) => rc.error(e), terminate: () => { try { rc.close(); } catch (e) { } }, get desiredSize() { return rc.desiredSize; } };
		const started = Promise.resolve(t.start ? t.start.call(t, ctrl) : undefined);
		this.writable = new WritableStream({
			write: (chunk) => started.then(() => (t.transform ? t.transform.call(t, chunk, ctrl) : ctrl.enqueue(chunk))),
			close: () => started.then(() => (t.flush ? t.flush.call(t, ctrl) : undefined)).then(() => ctrl.terminate()),
			abort: (r) => rc.error(r),
		}, ws);
	}
}
class TextEncoderStream extends TransformStream {
	constructor() { const e = new G.TextEncoder(); super({ transform(c, k) { const b = e.encode(String(c)); if (b.length) k.enqueue(b); } }); }
	get encoding() { return "utf-8"; }
}
class TextDecoderStream extends TransformStream {
	constructor(label, o) {
		const d = new TextDecoder(label, o);
		super({ transform(c, k) { const t = d.decode(c, { stream: true }); if (t) k.enqueue(t); }, flush(k) { const t = d.decode(); if (t) k.enqueue(t); } });
		this.encoding = d.encoding;
	}
}
for (const C of [ReadableStream, ReadableStreamDefaultReader, ReadableStreamDefaultController, WritableStream, WritableStreamDefaultWriter, TransformStream, TextEncoderStream, TextDecoderStream]) def(G, C.name, C);
def(G, "ByteLengthQueuingStrategy", class ByteLengthQueuingStrategy { constructor(o) { this.highWaterMark = o.highWaterMark; } size(c) { return c.byteLength; } });
def(G, "CountQueuingStrategy", class CountQueuingStrategy { constructor(o) { this.highWaterMark = o.highWaterMark; } size() { return 1; } });

function bodyBytes(b) {
	if (b === null || b === undefined) return Promise.resolve(new ArrayBuffer(0));
	if (b instanceof ArrayBuffer) return Promise.resolve(b);
	if (ArrayBuffer.isView(b)) return Promise.resolve(b.buffer.slice(b.byteOffset, b.byteOffset + b.byteLength));
	if (b instanceof Blob) return b.arrayBuffer();
	if (b instanceof ReadableStream) {
		const reader = b.getReader(), parts = [];
		const step = () => reader.read().then(({ value, done }) => {
			if (done) {
				const all = new Uint8Array(parts.reduce((n, p) => n + p.length, 0));
				let at = 0;
				for (const p of parts) { all.set(p, at); at += p.length; }
				return all.buffer;
			}
			parts.push(typeof value === "string" ? new Uint8Array(W.encode(value)) : bytesOf(value));
			return step();
		});
		return step();
	}
	return Promise.resolve(W.encode(String(b)));
}
class Body {
	_take() { if (this.bodyUsed) return Promise.reject(new TypeError("body used already")); def(this, "bodyUsed", true); return Promise.resolve(this._body); }
	arrayBuffer() { return this._take().then(bodyBytes); }
	bytes() { return this.arrayBuffer().then((b) => new Uint8Array(b)); }
	text() { return this._take().then((b) => (typeof b === "string" ? b : b === null || b === undefined ? "" : typeof b === "object" ? bodyBytes(b).then((x) => W.decode(x)) : String(b))); }
	json() { return this.text().then((t) => JSON.parse(t)); }
	blob() { return this.arrayBuffer().then((b) => new Blob([b], { type: this.headers.get("content-type") || "" })); }
	formData() { return this.text().then((t) => { const f = new FormData(); new URLSearchParams(t).forEach((v, k) => f.append(k, v)); return f; }); }
	get body() {
		if (this._body === null || this._body === undefined) return null;
		if (!this._stream) {
			const self = this;
			def(this, "_stream", this._body instanceof ReadableStream ? this._body : new ReadableStream({
				pull(c) { return self._take().then(bodyBytes).then((b) => { if (b.byteLength) c.enqueue(new Uint8Array(b)); c.close(); }); },
			}));
		}
		return this._stream;
	}
}
class Response extends Body {
	constructor(body, init) {
		super();
		init = init || {};
		def(this, "_body", body === undefined ? null : body);
		def(this, "bodyUsed", false);
		this.status = init.status === undefined ? 200 : init.status;
		this.statusText = init.statusText || "";
		this.headers = init.headers instanceof Headers ? init.headers : new Headers(init.headers);
		this.ok = this.status >= 200 && this.status < 300;
		this.url = init.url || "";
		this.redirected = !!init.redirected;
		this.type = init.type || "basic";
	}
	clone() { return new Response(this._body, this); }
	static json(v, init) { return new Response(JSON.stringify(v), Object.assign({ headers: { "content-type": "application/json" } }, init)); }
	static error() { return new Response(null, { status: 0, type: "error" }); }
}
class Request extends Body {
	constructor(input, init) {
		super();
		init = init || {};
		const from = input instanceof Request ? input : null;
		this.url = from ? from.url : resolve(input);
		this.method = String(init.method || (from ? from.method : "GET")).toUpperCase();
		this.headers = new Headers(init.headers || (from ? from.headers : undefined));
		this.signal = init.signal || (from ? from.signal : null);
		this.credentials = init.credentials || "same-origin";
		this.mode = init.mode || "cors";
		this.cache = init.cache || "default";
		this.redirect = init.redirect || "follow";
		def(this, "_body", init.body !== undefined ? init.body : from ? from._body : null);
		def(this, "bodyUsed", false);
	}
	clone() { return new Request(this); }
}
def(G, "Headers", Headers);
def(G, "Response", Response);
def(G, "Request", Request);

/* A body as text for the request (null: none), and its type if it implies one. */
function bodyOf(b) {
	if (b === undefined || b === null) return [null, null];
	if (b instanceof URLSearchParams) return [b.toString(), "application/x-www-form-urlencoded;charset=UTF-8"];
	if (b instanceof FormData) { const u = new URLSearchParams(); b.forEach((v, k) => u.append(k, String(v))); return [u.toString(), "application/x-www-form-urlencoded;charset=UTF-8"]; }
	if (b instanceof Blob) return [b._s, b.type || null];
	if (b instanceof ArrayBuffer) return [W.decode(b), null];
	if (ArrayBuffer.isView(b)) return [W.decode(b.buffer.slice(b.byteOffset, b.byteOffset + b.byteLength)), null];
	return [String(b), "text/plain;charset=UTF-8"];
}
const lines = (h) => { const l = []; h.forEach((v, k) => l.push(`${k}: ${v}`)); return l; };
/* What a blob: URL made in this worker holds, as an answer: [status, headers, bytes, url, error]. */
function local(url) {
	const b = blobURLs.get(url);
	return b ? [200, `content-type: ${b.type || "application/octet-stream"}\n`, W.encode(b._s), url, null] : null;
}
/* Requests go to the page, which makes them with its fetchers; done(status, head, buffer, url, error). */
const pending = new Map();
let requestSeq = 0;
function request(method, url, headers, body, done) {
	const id = ++requestSeq;
	const mine = local(url);
	if (mine) { Promise.resolve().then(() => done(...mine)); return id; }
	pending.set(id, done);
	W.fetch(id, method, url, lines(headers), body);
	return id;
}
function requestSync(method, url, headers, body) { return local(url) || W.fetchSync(method, url, lines(headers), body); }

def(G, "fetch", function fetch(input, init) {
	return new Promise((resolve, reject) => {
		let req;
		try { req = new Request(input, init); } catch (e) { reject(e); return; }
		if (req.signal && req.signal.aborted) { reject(req.signal.reason); return; }
		const [body, type] = bodyOf(req._body);
		if (type && !req.headers.has("content-type")) req.headers.set("content-type", type);
		let over = false, id = 0;
		id = request(req.method, req.url, req.headers, body, (status, head, buf, url, error) => {
			if (over) return;
			over = true;
			if (error !== null) { reject(new TypeError(`NetworkError: ${error}`)); return; }
			resolve(new Response(req.method === "HEAD" ? null : buf, { status, headers: headersFrom(head), url, redirected: url !== req.url }));
		});
		if (req.signal) req.signal.addEventListener("abort", () => { if (!over) { over = true; pending.delete(id); reject(req.signal.reason); } });
	});
});

class XMLHttpRequest extends EventTarget {
	constructor() {
		super();
		Object.assign(this, { readyState: 0, status: 0, statusText: "", responseText: "", responseXML: null, responseURL: "", responseType: "", response: "", timeout: 0, withCredentials: false });
		for (const k of ["onreadystatechange", "onload", "onerror", "onabort", "onloadend", "onloadstart", "onprogress", "ontimeout"]) this[k] = null;
		def(this, "_req", null);
		def(this, "upload", new EventTarget());
	}
	open(method, url, async) {
		def(this, "_req", { method: String(method).toUpperCase(), url: resolve(url), sync: async === false, headers: new Headers(), id: 0, head: "" });
		this.readyState = 1; this.status = 0; this.responseText = ""; this.response = "";
		this._fire("readystatechange");
	}
	setRequestHeader(k, v) { if (!this._req) throw new DOMException("not opened", "InvalidStateError"); this._req.headers.append(k, v); }
	overrideMimeType() { }
	getResponseHeader(k) { return this.readyState >= 2 ? headersFrom(this._req.head).get(k) : null; }
	getAllResponseHeaders() { return this.readyState >= 2 ? this._req.head.split("\n").filter(Boolean).map((l) => l.replace(/^([^:]*):/, (m, n) => n.toLowerCase() + ":")).join("\r\n") + "\r\n" : ""; }
	_fire(type, props) { const e = new ProgressEvent(type, props); this.dispatchEvent(e); }
	_done(status, head, buf, url, error) {
		const r = this._req;
		if (error !== null) {
			this.readyState = 4; this._fire("readystatechange");
			if (r.sync) throw new DOMException(`NetworkError: ${error}`, "NetworkError");
			this._fire("error"); this._fire("loadend");
			return;
		}
		r.head = head;
		this.status = status; this.statusText = status === 200 ? "OK" : ""; this.responseURL = url;
		this.readyState = 2; this._fire("readystatechange");
		const text = W.decode(buf);
		this.readyState = 3; this._fire("readystatechange");
		const t = this.responseType;
		if (t === "" || t === "text") { this.responseText = text; this.response = text; }
		else if (t === "json") { try { this.response = JSON.parse(text); } catch (e) { this.response = null; } }
		else if (t === "arraybuffer") this.response = buf;
		else if (t === "blob") this.response = new Blob([buf]);
		else this.response = null;
		this.readyState = 4; this._fire("readystatechange");
		this._fire("load", { loaded: buf.byteLength, total: buf.byteLength, lengthComputable: true });
		this._fire("loadend");
	}
	send(data) {
		const r = this._req;
		if (!r) throw new DOMException("not opened", "InvalidStateError");
		const [b, type] = bodyOf(data);
		const body = r.method === "GET" || r.method === "HEAD" ? null : b;
		if (type && !r.headers.has("content-type")) r.headers.set("content-type", type);
		if (r.sync) { this._done(...requestSync(r.method, r.url, r.headers, body)); return; }
		this._fire("loadstart");
		let timer = 0;
		r.id = request(r.method, r.url, r.headers, body, (...a) => { if (timer) clearTimeout(timer); if (!r.aborted) this._done(...a); });
		if (this.timeout > 0) timer = setTimeout(() => { r.aborted = true; pending.delete(r.id); this.readyState = 4; this._fire("readystatechange"); this._fire("timeout"); this._fire("loadend"); }, this.timeout);
	}
	abort() {
		const r = this._req;
		if (r && r.id && !r.aborted) { r.aborted = true; pending.delete(r.id); this.readyState = 4; this._fire("readystatechange"); this._fire("abort"); this._fire("loadend"); }
		this.readyState = 0;
	}
}
for (const [k, v] of Object.entries({ UNSENT: 0, OPENED: 1, HEADERS_RECEIVED: 2, LOADING: 3, DONE: 4 })) { XMLHttpRequest[k] = v; XMLHttpRequest.prototype[k] = v; }
def(G, "XMLHttpRequest", XMLHttpRequest);
def(G, "WebSocket", class WebSocket extends EventTarget { constructor(url) { super(); this.url = String(url); this.readyState = 3; setTimeout(() => { this.dispatchEvent(new Event("error")); this.dispatchEvent(Object.assign(new Event("close"), { code: 1006, reason: "", wasClean: false })); }, 0); } send() { } close() { } });

/* importScripts: each fetched and run in turn, the worker waiting. */
def(G, "importScripts", function importScripts(...urls) {
	const all = urls.map((u) => resolve(u));
	for (const u of all) {
		const [status, , buf, url, error] = requestSync("GET", u, new Headers(), null);
		if (error !== null || status < 200 || status > 299) throw new DOMException(`Failed to execute 'importScripts': the script at '${u}' failed to load.`, "NetworkError");
		W.evalScript(W.decode(buf), url || u);
	}
});

/* MessageChannel, MessagePort and BroadcastChannel within the worker. */
class MessagePort extends EventTarget {
	constructor() { super(); def(this, "_other", null); def(this, "_closed", false); this.onmessage = null; this.onmessageerror = null; }
	postMessage(data, transfer) {
		const to = this._other;
		if (!to || to._closed || this._closed) return;
		const copy = structuredClone(data, transfer);
		setTimeout(() => { if (!to._closed) to.dispatchEvent(new MessageEvent("message", { data: copy })); }, 0);
	}
	start() { }
	close() { this._closed = true; }
}
def(G, "MessagePort", MessagePort);
def(G, "MessageChannel", class MessageChannel {
	constructor() { this.port1 = new MessagePort(); this.port2 = new MessagePort(); this.port1._other = this.port2; this.port2._other = this.port1; }
});
const channels = new Map();
def(G, "BroadcastChannel", class BroadcastChannel extends EventTarget {
	constructor(name) { super(); this.name = String(name); this.onmessage = null; this.onmessageerror = null; let s = channels.get(this.name); if (!s) channels.set(this.name, s = new Set()); s.add(this); }
	postMessage(data) { const copy = structuredClone(data); for (const c of channels.get(this.name) || []) if (c !== this) setTimeout(() => c.dispatchEvent(new MessageEvent("message", { data: copy })), 0); }
	close() { const s = channels.get(this.name); if (s) s.delete(this); }
});

/* ---- what worker.c calls -------------------------------------------------------------- */

/* Where an error was thrown: [message, filename, lineno, colno]. */
function whereOf(e) {
	let file = "", line = 0, col = 0;
	if (e !== null && typeof e === "object") {
		if (typeof e.fileName === "string") file = e.fileName;
		if (typeof e.lineNumber === "number") line = e.lineNumber;
		if (typeof e.columnNumber === "number") col = e.columnNumber;
		const st = typeof e.stack === "string" ? e.stack : "";
		const m = /(?:\(|at )([^()\s]+):(\d+):(\d+)\)?/.exec(st);
		if (!line && m) { file = m[1]; line = Number(m[2]); col = Number(m[3]); }
	}
	let message;
	try { message = e instanceof Error || (e && typeof e === "object" && "message" in e) ? `${e.name || "Error"}: ${e.message}` : String(e); } catch (x) { message = "an error"; }
	return [message, file || here.href, line, col];
}
/* An error no script caught: the worker's own error event first (its onerror may say it was handled), then
 * the page's Worker object. */
function report(e) {
	const [message, file, line, col] = whereOf(e);
	const ev = new ErrorEvent("error", { message: "Uncaught " + message, filename: file, lineno: line, colno: col, error: e, cancelable: true });
	let handled = false;
	try {
		const h = G.onerror;
		if (typeof h === "function") handled = h.call(G, ev.message, file, line, col, e) === true;
		const saved = G.onerror;
		G.onerror = null;
		try { G.dispatchEvent(ev); } finally { G.onerror = saved; }
	} catch (x) { }
	if (!handled && !ev.defaultPrevented) W.error(ev.message, file, line, col, String(e && e.stack || ""));
}
return {
	receive(v, env) {
		let data;
		try { data = unprep(v, env); } catch (e) { G.dispatchEvent(new MessageEvent("messageerror", { data: null })); return; }
		G.dispatchEvent(new MessageEvent("message", { data, origin: "", ports: [] }));
	},
	messageerror() { G.dispatchEvent(new MessageEvent("messageerror", { data: null })); },
	reply(id, status, head, buf, url, error) { const done = pending.get(id); if (done) { pending.delete(id); done(status, head, buf, url, error); } },
	tick,
	report,
	unhandled(p, reason) {
		const ev = new PromiseRejectionEvent("unhandledrejection", { promise: p, reason, cancelable: true });
		G.dispatchEvent(ev);
		if (!ev.defaultPrevented) { const [message] = whereOf(reason); W.console("error", "Uncaught (in promise) " + (reason instanceof Error && reason.stack ? `${message}\n${String(reason.stack).trimEnd()}` : message)); }
	},
	settle(p) { Promise.resolve(p).catch(report); },
	located(url) { setHere(url); },
};
})

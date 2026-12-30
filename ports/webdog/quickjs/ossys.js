/* OSSys's additions to NetSurf's JavaScript (the QuickJS-ng back end): the parts of the DOM and the
 * window that pages expect and the bindings lack, written over the bindings and over the native
 * helpers in __ossys (ossys_native.c).
 *
 * Copyright 2026 The OSSys authors. Part of NetSurf; GNU General Public License, version 2.
 *
 * Loaded into every page's context after polyfill.js and generics.js. Only its side effects count.
 */
(function () {
"use strict";
const G = globalThis, N = G.__ossys;
/* (While this file runs, a function it defines without a name is given its property's name, as the platform's own functions
 * have: setTimeout.name, "function setTimeout() { [native code] }". Page scripts have not run yet; see the end.) */
let ownDefs = true;
/* (Media Source Extensions, far below: the object URL of a MediaSource, once a page has made one.) */
let sourceURL = null;
const def = (o, name, value) => {
	if (ownDefs && typeof value === "function" && value.name === "" && typeof name === "string") Object.defineProperty(value, "name", { value: name, configurable: true });
	return Object.defineProperty(o, name, { value, writable: true, configurable: true, enumerable: false });
};
const getter = (o, name, get, set) => Object.defineProperty(o, name, { get, set, configurable: true, enumerable: true });
const protoOf = (name) => (G[name] && G[name].prototype) || null;
/* (Shadow trees: kept here, used throughout; see "shadow trees" below.) */
const shadowOf = new WeakMap(), shadowHost = new WeakMap(), shadowMode = new WeakMap(), shadowRoots = new Set();
const parentOrHost = (n) => n.parentNode || shadowHost.get(n) || null;
const ElementP = protoOf("Element"), NodeP = protoOf("Node"), DocumentP = protoOf("Document"),
	HTMLElementP = protoOf("HTMLElement"), EventP = protoOf("Event"), EventTargetP = protoOf("EventTarget");
const nativeCreate = DocumentP.createElement, nativeCreateNS = DocumentP.createElementNS;
/* (The bindings make a document fragment a plain Node: fragments get a prototype of their own here,
 * with ParentNode's methods.) */
const FragmentP = protoOf("DocumentFragment") || Object.create(NodeP);
/* The bindings' prototypes, and the window's, end without Object.prototype: hasOwnProperty, toString,
 * isPrototypeOf... are found there (Lit's classes over HTMLElement ask their prototypes for them). */
{
	const roots = new Set([G]);
	for (let o = G; o; o = Object.getPrototypeOf(o))
		for (const n of Object.getOwnPropertyNames(o)) {
			/* (Values only: a getter of the window's may do work, or need what is not made yet.) */
			const d = Object.getOwnPropertyDescriptor(o, n), v = d && d.value;
			if (typeof v === "function" && v.prototype && typeof v.prototype === "object") roots.add(v.prototype);
		}
	for (let o of roots) {
		for (let i = 0; i < 64 && o; i++) {
			const p = Object.getPrototypeOf(o);
			if (p === null) { if (o !== Object.prototype) try { Object.setPrototypeOf(o, Object.prototype); } catch (e) { } break; }
			o = p;
		}
	}
}

/* ---- events ---------------------------------------------------------- */

/* Listeners are kept here, for nodes and the window alike, and events made by scripts are
 * dispatched here (capture, target, bubble). An event NetSurf makes itself (a click, a key) goes
 * through libdom to the bindings, which call the one dispatcher registered with them for each
 * node and type; it runs what is kept here. */
const nativeAdd = EventTargetP.addEventListener;
const listeners = new WeakMap(); /* target -> Map(type -> [{fn, capture, once, passive}]) */
const natively = new WeakMap(); /* node -> Set(type) registered with the bindings */
function captureOf(o) { return typeof o === "object" && o !== null ? !!o.capture : !!o; }
function listenersOf(t, type, make) {
	let m = listeners.get(t);
	if (!m) { if (!make) return null; listeners.set(t, m = new Map()); }
	let l = m.get(type);
	if (!l && make) m.set(type, l = []);
	return l || null;
}
function addListener(type, fn, options) {
	if (this === undefined || this === null) return addListener.call(G, type, fn, options);
	if (fn == null || (typeof fn !== "function" && typeof fn !== "object")) return;
	type = String(type);
	const capture = captureOf(options), o = typeof options === "object" && options !== null ? options : {};
	if (o.signal && o.signal.aborted) return;
	const l = listenersOf(this, type, true);
	if (l.some((x) => x.fn === fn && x.capture === capture)) return;
	/* (passive: its preventDefault does nothing; by default so for the wheel and touches on the window,
	 * the document and its root and body, as browsers have it) */
	const passive = o.passive !== undefined ? !!o.passive : /^(wheel|mousewheel|touchstart|touchmove)$/.test(type) &&
		(this === G || this.nodeType === 9 || (this.ownerDocument && (this === this.ownerDocument.documentElement || this === this.ownerDocument.body)));
	const entry = { fn, capture, once: !!o.once, passive, removed: false };
	l.push(entry);
	if (o.signal) o.signal.addEventListener("abort", () => removeListener.call(this, type, fn, capture));
	/* (The window hears NetSurf's events through the document, the last node libdom brings them to.) */
	const at = this === G ? G.document : this.nodeType !== undefined ? this : null;
	if (at) {
		let s = natively.get(at);
		if (!s) natively.set(at, s = new Set());
		if (!s.has(type)) { s.add(type); nativeAdd.call(at, type, nativeDispatcher, false); }
	}
}
function removeListener(type, fn, options) {
	if (this === undefined || this === null) return removeListener.call(G, type, fn, options);
	const l = listenersOf(this, String(type), false), capture = captureOf(options);
	if (!l) return;
	const i = l.findIndex((x) => x.fn === fn && x.capture === capture);
	if (i >= 0) { l[i].removed = true; l.splice(i, 1); }
}
/* (events in a passive listener's hands: their preventDefault does nothing) */
const passiveNow = new WeakSet();
/* Calls the listeners of one target for one phase (1 capture, 2 target, 3 bubble). */
let currentEvent; /* window.event: the event whose listeners are running */
function invoke(t, e, phase, st) {
	const l = listenersOf(t, e.type, false), outer = currentEvent;
	currentEvent = e;
	const own = (k, v) => { try { Object.defineProperty(e, k, { value: v, configurable: true }); } catch (x) { } };
	own("currentTarget", t);
	own("eventPhase", phase);
	if (l) for (const x of l.slice()) {
		if (x.removed || (phase === 1 && !x.capture) || (phase === 3 && x.capture)) continue;
		if (x.once) removeListener.call(t, e.type, x.fn, x.capture);
		if (x.passive) passiveNow.add(e);
		try { typeof x.fn === "function" ? x.fn.call(t, e) : x.fn.handleEvent(e); } catch (err) { reportError(err); }
		if (x.passive) passiveNow.delete(e);
		if (st.immediate) break;
	}
	/* (The on... handler, for events scripts make: NetSurf's own events reach it in the bindings.) */
	if (phase !== 1 && !st.native && !st.immediate) {
		let h = null;
		try { h = t["on" + e.type]; } catch (x) { }
		if (typeof h === "function") {
			try { if (h.call(t, e) === false) e.preventDefault(); } catch (err) { reportError(err); }
		}
	}
	currentEvent = outer;
}
function dispatch(target, e, native) {
	/* (native: NetSurf calls the on... handler itself) */
	const st = { stop: false, immediate: false, native: !!native };
	const path = [];
	/* (From a shadow tree, on through its host.) */
	if (target !== G) { for (let n = parentOrHost(target); n; n = parentOrHost(n)) path.push(n); if ((path.length ? path[path.length - 1] : target).nodeType === DOCUMENT && (path.length || (target === document && e.type !== "load"))) path.push(G); }
	const own = (k, v) => { try { Object.defineProperty(e, k, { value: v, configurable: true }); } catch (x) { } };
	own("target", target);
	own("stopPropagation", () => { st.stop = true; });
	own("stopImmediatePropagation", () => { st.stop = st.immediate = true; });
	own("cancelBubble", false);
	for (let i = path.length - 1; i >= 0 && !st.stop; i--) invoke(path[i], e, 1, st);
	if (!st.stop) invoke(target, e, 2, st);
	if (e.bubbles) for (let i = 0; i < path.length && !st.stop; i++) invoke(path[i], e, 3, st);
	own("currentTarget", null);
	own("eventPhase", 0);
	return !e.defaultPrevented;
}
/* What the bindings call for an event NetSurf made (bubbling: libdom has it at each node). */
const seen = new WeakMap(); /* event -> the nodes it has reached (libdom may bring it twice) */
const stopped = new WeakSet(); /* events NetSurf made whose propagation a listener stopped */
function nativeDispatcher(e) {
	const st = { stop: false, immediate: false, native: true };
	const t = this;
	let s = seen.get(e);
	if (!s) { seen.set(e, s = new WeakSet()); upgradeNative(e); }
	if (s.has(t)) return;
	s.add(t);
	invoke(t, e, 1, st);
	invoke(t, e, 3, st);
	/* (From the document, on to the window: libdom's events end at the document.) */
	if (t.nodeType === DOCUMENT && e.bubbles && !stopped.has(e)) {
		invoke(G, e, 1, st);
		invoke(G, e, 3, st);
	}
}
const moved = {}; /* where the last mousemove and the last pointermove were (client coordinates) */
/* An event of the user's input (html/webinput.c) becomes what browsers deliver: a MouseEvent,
 * PointerEvent, KeyboardEvent, InputEvent or FocusEvent with what it carries. */
function upgradeNative(e) {
	const own = (k, v) => { try { Object.defineProperty(e, k, { value: v, configurable: true, enumerable: true }); } catch (x) { } };
	const stop = EventP.stopPropagation, stopNow = EventP.stopImmediatePropagation;
	own("stopPropagation", function () { stopped.add(e); return stop.call(e); });
	own("stopImmediatePropagation", function () { stopped.add(e); return stopNow.call(e); });
	own("isTrusted", true);
	const d = N.inputDetails(e.type);
	if (!d) return;
	const mods = (k) => !!(d.mods & k);
	const state = { Shift: 1, Control: 2, Alt: 4, Meta: 8 };
	own("ctrlKey", mods(2)); own("shiftKey", mods(1)); own("altKey", mods(4)); own("metaKey", mods(8));
	own("getModifierState", (k) => !!(d.mods & (state[k] || 0)));
	own("view", G);
	own("detail", d.detail);
	let C = null;
	if (d.kind === 1) {
		/* (click, auxclick and contextmenu are PointerEvents too, as Pointer Events has them) */
		const pointer = e.type.startsWith("pointer") || e.type === "click" || e.type === "auxclick" || e.type === "contextmenu";
		C = pointer ? G.PointerEvent : G.MouseEvent;
		/* (movementX and movementY: how far the pointer is from where the move before, of the same kind, had it) */
		let mx = 0, my = 0;
		if (e.type === "mousemove" || e.type === "pointermove") {
			const last = moved[e.type];
			if (last) { mx = d.clientX - last[0]; my = d.clientY - last[1]; }
			moved[e.type] = [d.clientX, d.clientY];
		}
		for (const [k, v] of [["clientX", d.clientX], ["clientY", d.clientY], ["x", d.clientX], ["y", d.clientY], ["screenX", d.clientX],
			["screenY", d.clientY], ["pageX", d.pageX], ["pageY", d.pageY], ["button", d.button], ["buttons", d.buttons],
			["movementX", mx], ["movementY", my], ["relatedTarget", d.related]]) own(k, v);
		/* (offsetX and offsetY: from the target's padding edge, asked for only if read) */
		const offset = (i) => () => { try { const r = e.target.getBoundingClientRect(); return (i ? d.clientY - r.top : d.clientX - r.left) - ((i ? e.target.clientTop : e.target.clientLeft) || 0); } catch (x) { return 0; } };
		try { Object.defineProperty(e, "offsetX", { get: offset(0), configurable: true }); Object.defineProperty(e, "offsetY", { get: offset(1), configurable: true }); } catch (x) { }
		if (pointer) for (const [k, v] of [["pointerId", 1], ["pointerType", "mouse"], ["isPrimary", true], ["width", 1], ["height", 1],
			["pressure", d.buttons ? 0.5 : 0], ["tangentialPressure", 0], ["tiltX", 0], ["tiltY", 0], ["twist", 0]]) own(k, v);
		if (e.type === "wheel") {
			C = G.WheelEvent;
			for (const [k, v] of [["deltaX", d.deltaX], ["deltaY", d.deltaY], ["deltaZ", 0], ["deltaMode", 0]]) own(k, v);
		}
	} else if (d.kind === 2) {
		C = G.KeyboardEvent;
		for (const [k, v] of [["key", d.key], ["code", d.code], ["location", d.location], ["repeat", d.repeat], ["isComposing", false],
			["keyCode", d.keyCode], ["charCode", d.charCode], ["which", e.type === "keypress" ? d.charCode : d.keyCode]]) own(k, v);
	} else if (d.kind === 3) {
		if (e.type === "input") {
			C = G.InputEvent;
			own("data", d.data); own("inputType", d.inputType || ""); own("isComposing", false);
		} else if (e.type === "submit") {
			C = G.SubmitEvent;
			own("submitter", d.related);
		}
	} else if (d.kind === 4) {
		C = G.FocusEvent;
		own("relatedTarget", d.related);
	}
	if (C && C.prototype) try { Object.setPrototypeOf(e, C.prototype); } catch (x) { }
}
/* (What the bindings call before an on... handler, an attribute's or a property's, hears an event NetSurf made: it
 * runs before the listeners of its node, and a node below may have had none, so the event is made whole here too.) */
def(N, "upgradeEvent", function (e) { if (!seen.has(e)) { seen.set(e, new WeakSet()); upgradeNative(e); } });
/* (EventTarget.prototype's methods, which the window and every node inherit, are defined with EventTarget, below.) */
function fireOnWindow(e) { return dispatch(G, e); }
const selfReported = new WeakSet(); /* promises made only to put an error on the console: no unhandledrejection for them */
function reportError(err) { const p = Promise.reject(err); selfReported.add(p); }
/* (Called by NetSurf for the window's load event, before the onload handler, which it calls itself.) */
def(N, "fireWindowEvent", function (type) {
	if (type === "load") { setReady("complete"); N.frameLoaded(); }
	dispatch(G, new Event(type), true);
});

/* Event constructors: the bindings make events only with document.createEvent. */
function makeEvent(type, init, extra) {
	if (arguments.length === 0) throw new TypeError("Event: a type is required");
	init = init || {};
	const e = document.createEvent("Event");
	e.initEvent(String(type), !!init.bubbles, !!init.cancelable);
	if (init.composed) def(e, "composed", true);
	for (const k of extra) if (k in init) def(e, k, init[k]);
	return e;
}
function eventClass(name, extra, defaults, parent) {
	const C = function (type, init) {
		if (!new.target) throw new TypeError(`${name} must be called with new`);
		const e = makeEvent(type, init, extra);
		for (const k in defaults) if (!init || !(k in init)) def(e, k, defaults[k]);
		if (C.prototype !== EventP) Object.setPrototypeOf(e, C.prototype);
		return e;
	};
	/* (Event's own prototype is the bindings'; the others are ours, over it: the bindings' getters of
	 * KeyboardEvent and the like read what only events NetSurf makes itself have.) */
	C.prototype = name === "Event" ? EventP : Object.create(parent ? parent.prototype : EventP);
	if (parent) Object.setPrototypeOf(C, parent);
	def(C.prototype, "constructor", C);
	def(G, name, C);
	return C;
}
const mouseKeys = ["screenX", "screenY", "clientX", "clientY", "button", "buttons", "relatedTarget", "ctrlKey", "shiftKey", "altKey", "metaKey", "detail", "view"];
eventClass("Event", [], {});
eventClass("CustomEvent", ["detail"], { detail: null });
/* (Each kind of event is a kind of the one it inherits from: a PointerEvent is a MouseEvent, and that a UIEvent.) */
const UIEventC = eventClass("UIEvent", ["detail", "view"], { detail: 0, view: null });
const MouseEventC = eventClass("MouseEvent", mouseKeys, { button: 0, buttons: 0, clientX: 0, clientY: 0, ctrlKey: false, shiftKey: false, altKey: false, metaKey: false }, UIEventC);
eventClass("PointerEvent", mouseKeys.concat(["pointerId", "pointerType"]), { pointerType: "mouse" }, MouseEventC);
eventClass("WheelEvent", mouseKeys.concat(["deltaX", "deltaY", "deltaZ", "deltaMode"]), { deltaX: 0, deltaY: 0, deltaZ: 0 }, MouseEventC);
eventClass("KeyboardEvent", ["key", "code", "location", "repeat", "isComposing", "ctrlKey", "shiftKey", "altKey", "metaKey", "keyCode", "charCode", "which"], { key: "", code: "", ctrlKey: false, shiftKey: false, altKey: false, metaKey: false, repeat: false }, UIEventC);
eventClass("FocusEvent", ["relatedTarget", "view"], { relatedTarget: null }, UIEventC);
eventClass("InputEvent", ["data", "inputType", "isComposing"], { data: null, inputType: "" }, UIEventC);
eventClass("PopStateEvent", ["state"], { state: null });
eventClass("HashChangeEvent", ["oldURL", "newURL"], {});
eventClass("ProgressEvent", ["lengthComputable", "loaded", "total"], { loaded: 0, total: 0, lengthComputable: false });
eventClass("StorageEvent", ["key", "oldValue", "newValue", "url", "storageArea"], {});
eventClass("ErrorEvent", ["message", "filename", "lineno", "colno", "error"], {});
eventClass("SubmitEvent", ["submitter"], {});
eventClass("MessageEvent", ["data", "origin", "lastEventId", "source", "ports"], { data: null, origin: "", lastEventId: "", source: null, ports: [] });
eventClass("TransitionEvent", ["propertyName", "elapsedTime", "pseudoElement"], { propertyName: "", elapsedTime: 0, pseudoElement: "" });
eventClass("AnimationEvent", ["animationName", "elapsedTime", "pseudoElement"], { animationName: "", elapsedTime: 0, pseudoElement: "" });
/* (What NetSurf calls for CSS transitions and animations: html/anim.c.) */
def(N, "animEvent", function (type, el, name, elapsed) {
	if (type === "ossys-finish" || type === "ossys-cancel") {
		const a = scriptAnims.get(Number(name));
		if (!a || a._state !== "running") return;
		if (type === "ossys-finish") {
			/* (one told by a record since replaced, as the animation turned back or was moved: not its end) */
			const r = a._rate, t = a._base + (performance.now() - a._started) * r;
			if ((r > 0 ? (a._end - t) / r : r < 0 ? t / -r : Infinity) > 30) return;
			a._finish();
		} else a.cancel();
		return;
	}
	if (!el) return;
	const t = type.startsWith("transition");
	const e = t ? new TransitionEvent(type, { bubbles: true, cancelable: type === "transitionend", propertyName: name, elapsedTime: elapsed })
		: new AnimationEvent(type, { bubbles: true, animationName: name, elapsedTime: elapsed });
	el.dispatchEvent(e);
});
{
	/* (in a passive listener, preventDefault does nothing: addListener) */
	const prevent = EventP.preventDefault;
	if (prevent) Object.defineProperty(EventP, "preventDefault", { value: function () { if (!passiveNow.has(this)) return prevent.call(this); }, configurable: true, writable: true });
}
Object.defineProperty(EventP, "composedPath", { value: function () { const p = []; for (let n = this.target; n; n = parentOrHost(n)) p.push(n); p.push(G); return p; }, configurable: true, writable: true });

/* EventTarget. There is one EventTarget.prototype, the bindings': the window (through Window.prototype), every node
 * and the objects of our own (XMLHttpRequest, AbortSignal, ...; and new EventTarget() and a page's subclasses) inherit
 * its three methods, so what a page reads there or adds there (the web components polyfill keeps the methods it finds
 * as __shady_native_addEventListener) is what they all have. The window's and nodes' listeners are kept above, and
 * their events take the path through the tree; an object made by the constructor keeps its own in _l. Called with no
 * object (a bare addEventListener(...)), the methods are the window's. */
const ownListeners = (t) => (t !== G && t !== undefined && t !== null && Object.prototype.hasOwnProperty.call(t, "_l") ? t._l : null);
function Target() {
	if (!new.target) throw new TypeError("Failed to construct 'EventTarget': please use the 'new' operator");
	def(this, "_l", new Map());
}
Target.prototype = EventTargetP;
Object.defineProperty(Target, "name", { value: "EventTarget", configurable: true });
def(EventTargetP, "constructor", Target);
def(EventTargetP, "addEventListener", function (type, fn, o) {
	const m = ownListeners(this);
	if (!m) return addListener.call(this, type, fn, o);
	if (fn == null) return;
	let l = m.get(type); if (!l) m.set(type, l = []);
	if (!l.some((x) => x.fn === fn)) l.push({ fn, once: typeof o === "object" && o !== null && !!o.once });
});
def(EventTargetP, "removeEventListener", function (type, fn, o) {
	const m = ownListeners(this);
	if (!m) return removeListener.call(this, type, fn, o);
	const l = m.get(type); if (l) { const i = l.findIndex((x) => x.fn === fn); if (i >= 0) l.splice(i, 1); }
});
def(EventTargetP, "dispatchEvent", function (e) {
	const m = ownListeners(this);
	if (!m) {
		if (e === null || typeof e !== "object" || typeof e.type !== "string") throw new TypeError("dispatchEvent: not an event");
		return dispatch(this === undefined || this === null ? G : this, e);
	}
	if (typeof e === "object") { try { def(e, "target", this); def(e, "currentTarget", this); } catch (x) { } }
	const h = this["on" + e.type];
	if (typeof h === "function") { try { h.call(this, e); } catch (err) { reportError(err); } }
	for (const x of (m.get(e.type) || []).slice()) {
		if (x.once) this.removeEventListener(e.type, x.fn);
		try { typeof x.fn === "function" ? x.fn.call(this, e) : x.fn.handleEvent(e); } catch (err) { reportError(err); }
	}
	return !e.defaultPrevented;
});
function simpleEvent(type, props) { const e = { type, defaultPrevented: false, preventDefault() { this.defaultPrevented = true; }, stopPropagation() { }, stopImmediatePropagation() { } }; return Object.assign(e, props || {}); }

class AbortSignal extends Target {
	constructor() { super(); this.aborted = false; this.reason = undefined; this.onabort = null; }
	throwIfAborted() { if (this.aborted) throw this.reason; }
	static abort(reason) { const c = new AbortController(); c.abort(reason); return c.signal; }
	static timeout(ms) { const c = new AbortController(); setTimeout(() => c.abort(new DOMException("timed out", "TimeoutError")), ms); return c.signal; }
}
class AbortController {
	constructor() { this.signal = new AbortSignal(); }
	abort(reason) {
		if (this.signal.aborted) return;
		this.signal.aborted = true;
		this.signal.reason = reason === undefined ? new DOMException("The operation was aborted.", "AbortError") : reason;
		this.signal.dispatchEvent(simpleEvent("abort"));
	}
}
class DOMException extends Error {
	constructor(message, name) { super(message); def(this, "name", name || "Error"); }
}
def(G, "DOMException", DOMException);
def(G, "AbortController", AbortController);
def(G, "AbortSignal", AbortSignal);
def(G, "EventTarget", Target);

/* ---- Element.animate (the Web Animations API): html/anim.c runs it as it runs CSS animations, from
 * keyframes written as a @keyframes rule's, at the animation's playback rate (any finite number; negative
 * plays it backwards, to finish at its start) from its iterationStart. What it animates is what CSS
 * animations do there (colours, lengths, opacity, transform, visibility). Its timeline is the document's.
 * composite (the effect's, or a keyframe's) and iterationComposite are html/anim.c's: the effects on an element
 * are stacked in order, each given the value underneath; getAnimations() lists the script's animations alone. ---- */
const COMPOSITES = ["replace", "add", "accumulate"];
const scriptAnims = new Map(); /* number -> Animation */
let animCount = 0;
/* (property names as CSS's: kebab, with the style attribute's) */
function keyframesText(frames) {
	if (frames == null) return "";
	let list = frames;
	if (!Array.isArray(frames) && typeof frames[Symbol.iterator] !== "function") {
		/* (property-indexed: { opacity: [0, 1] }) */
		const keys = Object.keys(frames).filter((k) => k !== "offset" && k !== "easing" && k !== "composite");
		const n = Math.max(0, ...keys.map((k) => Array.isArray(frames[k]) ? frames[k].length : 1));
		list = [];
		for (let i = 0; i < n; i++) {
			const f = {};
			for (const k of keys) { const v = frames[k]; const a = Array.isArray(v) ? v : [v]; if (i < a.length) f[k] = a.length === 1 && n > 1 ? (i === n - 1 ? a[0] : undefined) : a[i]; }
			if (Array.isArray(frames.offset) && frames.offset[i] != null) f.offset = frames.offset[i];
			if (Array.isArray(frames.composite) ? frames.composite[i] != null : frames.composite != null)
				f.composite = Array.isArray(frames.composite) ? frames.composite[i % frames.composite.length] : frames.composite;
			if (Array.isArray(frames.easing) ? frames.easing[i] : frames.easing) f.easing = Array.isArray(frames.easing) ? frames.easing[i] : frames.easing;
			list.push(f);
		}
	} else list = [...frames];
	if (list.length === 0) return "";
	/* (offsets: those given; the others spread evenly between them; a lone keyframe is the end) */
	const off = list.map((f) => f.offset == null ? null : Number(f.offset));
	if (list.length === 1 && off[0] == null) off[0] = 1;
	if (off[0] == null) off[0] = 0;
	if (off[off.length - 1] == null) off[off.length - 1] = 1;
	for (let i = 1; i < off.length; i++) if (off[i] == null) {
		let j = i; while (off[j] == null) j++;
		for (let k = i; k < j; k++) off[k] = off[i - 1] + (off[j] - off[i - 1]) * (k - i + 1) / (j - i + 1);
		i = j;
	}
	for (let i = 0; i < off.length; i++) if (!(off[i] >= 0 && off[i] <= 1) || (i > 0 && off[i] < off[i - 1])) throw new TypeError("Offsets must be in order, from 0 to 1");
	return list.map((f, i) => {
		const decls = [];
		for (const k of Object.keys(f)) {
			if (k === "offset" || f[k] === undefined) continue;
			if (k === "composite") {
				if (f[k] !== "auto" && f[k] !== null) {
					if (!COMPOSITES.includes(String(f[k]))) throw new TypeError(`The provided value '${f[k]}' is not a valid enum value of type CompositeOperationOrAuto.`);
					decls.push("animation-composition: " + f[k]);
				}
				continue;
			}
			if (k === "easing") { decls.push("animation-timing-function: " + f[k]); continue; }
			decls.push(kebab(k) + ": " + String(f[k]).replace(/[;{}]/g, ""));
		}
		return (off[i] * 100) + "% { " + decls.join("; ") + " }";
	}).join(" ");
}
/* (the properties keyframes name, as CSS's) */
function keyframeProps(frames) {
	const names = new Set();
	const add = (f) => { for (const k of Object.keys(Object(f))) if (k !== "offset" && k !== "easing" && k !== "composite") names.add(kebab(k)); };
	if (frames == null) return [];
	if (!Array.isArray(frames) && typeof frames[Symbol.iterator] !== "function") add(frames); else for (const f of frames) add(f);
	return [...names];
}
function checkTiming(t) {
	if (!(t.duration >= 0) || Number.isNaN(t.duration)) throw new TypeError("The duration must be a number of milliseconds, 0 or more");
	if (!(t.iterations >= 0)) throw new TypeError("The iteration count must be 0 or more");
	if (!(t.iterationStart >= 0) || !Number.isFinite(t.iterationStart)) throw new TypeError("iterationStart must be a finite number, 0 or more");
	if (!Number.isFinite(t.delay) || !Number.isFinite(t.endDelay)) throw new TypeError("The delays must be finite numbers");
}
class KeyframeEffect {
	constructor(target, frames, options) {
		const o = typeof options === "number" ? { duration: options } : Object(options || {});
		this.target = target;
		this._text = keyframesText(frames);
		this._frames = frames;
		this._props = keyframeProps(frames);
		this._anim = null;
		this._composite = "replace"; this._iterationComposite = "replace";
		if (o.composite !== undefined) this.composite = o.composite;
		if (o.iterationComposite !== undefined) this.iterationComposite = o.iterationComposite;
		this._timing = {
			duration: o.duration === "auto" || o.duration == null ? 0 : Number(o.duration),
			delay: Number(o.delay || 0), endDelay: Number(o.endDelay || 0),
			iterations: o.iterations == null ? 1 : Number(o.iterations),
			iterationStart: Number(o.iterationStart || 0),
			direction: o.direction || "normal", fill: o.fill || "auto", easing: o.easing || "linear",
		};
		checkTiming(this._timing);
	}
	getTiming() { return Object.assign({}, this._timing); }
	getComputedTiming() {
		const t = this._timing, active = t.duration * t.iterations;
		return Object.assign(this.getTiming(), { activeDuration: active, endTime: Math.max(0, t.delay + active + t.endDelay) });
	}
	updateTiming(o) {
		const t = Object.assign({}, this._timing);
		for (const k of Object.keys(Object(o || {}))) if (k in t) t[k] = typeof t[k] === "number" ? Number(o[k]) : String(o[k]);
		checkTiming(t);
		this._timing = t;
		/* (a running animation takes its new timing from where it is) */
		const a = this._anim;
		if (a && a._state !== "idle") { const ct = a.currentTime; if (a._state === "paused") { a._run(ct); N.anim("pause", this.target, a._n); } else if (a._state === "running") a._run(ct); }
	}
	getKeyframes() { return Array.isArray(this._frames) ? this._frames.map((f) => Object.assign({ composite: "auto" }, f)) : []; }
	get composite() { return this._composite; }
	set composite(v) { v = String(v); if (!COMPOSITES.includes(v)) throw new TypeError(`The provided value '${v}' is not a valid enum value of type CompositeOperation.`); this._composite = v; this._again(); }
	get iterationComposite() { return this._iterationComposite; }
	set iterationComposite(v) { v = String(v); if (v !== "replace" && v !== "accumulate") throw new TypeError(`The provided value '${v}' is not a valid enum value of type IterationCompositeOperation.`); this._iterationComposite = v; this._again(); }
	setKeyframes(frames) { this._text = keyframesText(frames); this._frames = frames; this._props = keyframeProps(frames); this._again(); }
	/* (a running or paused animation takes the change from where it is) */
	_again() {
		const a = this._anim;
		if (a && a._state !== "idle") { const ct = a.currentTime; a._run(ct); if (a._state === "paused") N.anim("pause", this.target, a._n); }
	}
	get _compositeCode() { return COMPOSITES.indexOf(this._composite) | (this._iterationComposite === "accumulate" ? 4 : 0); }
}
class Animation extends Target {
	constructor(effect, timeline) {
		super();
		this.effect = effect || null;
		if (this.effect) this.effect._anim = this;
		this.timeline = timeline === undefined ? G.document.timeline : timeline;
		this.id = "";
		this.onfinish = null; this.oncancel = null; this.onremove = null;
		Object.defineProperty(this, "_n", { value: ++animCount });
		this._rate = 1;
		this._state = "idle";
		this._held = null; /* (the current time while paused or finished or idle) */
		this._base = 0; this._started = 0; /* (while running: the current time at _started, a timeline time) */
		this._newFinished();
		this.ready = Promise.resolve(this);
	}
	_newFinished() {
		let ok, no;
		this.finished = new Promise((a, b) => { ok = a; no = b; });
		this.finished.catch(() => { });
		this._done = ok; this._fail = no;
	}
	get playState() { return this._state; }
	get pending() { return false; }
	get replaceState() { return "active"; }
	get playbackRate() { return this._rate; }
	set playbackRate(r) { this._setRate(r); }
	updatePlaybackRate(r) { this._setRate(r); }
	get startTime() { return this._state === "running" && this._rate !== 0 ? this._started - this._base / this._rate : null; }
	set startTime(v) {
		if (v == null) return;
		const t = (performance.now() - Number(v)) * this._rate;
		if (this._state === "finished") this._newFinished();
		this._state = "running";
		this._run(t);
	}
	get currentTime() {
		if (this._state !== "running") return this._held;
		const t = this._base + (performance.now() - this._started) * this._rate;
		/* (until html/anim.c says it finished, no further than its end) */
		return this._rate > 0 ? Math.min(t, this._end) : this._rate < 0 ? Math.max(t, 0) : t;
	}
	set currentTime(v) {
		if (v == null) { if (this._state !== "idle") throw new TypeError("The current time cannot be made unresolved"); return; }
		const t = Number(v);
		if (!Number.isFinite(t)) throw new TypeError("The current time must be a finite number");
		if (this._state === "running") this._run(t);
		else if (this._state === "finished" && this._inRange(t)) { this._newFinished(); this._state = "running"; this._run(t); }
		else if (this._state === "finished") { this._held = t; if (this._holds()) this._run(t); }
		else { this._held = t; this._state = "paused"; this._run(t); N.anim("pause", this.effect && this.effect.target, this._n); }
	}
	get _end() { const t = this.effect ? this.effect._timing : null; return t ? Math.max(0, t.delay + t.duration * t.iterations + t.endDelay) : 0; }
	/* (whether a time is short of where it would finish, in its direction of play) */
	_inRange(t) { return this._rate > 0 ? t < this._end : this._rate < 0 ? t > 0 : false; }
	_fill() {
		const f = this.effect._timing.fill;
		return f === "forwards" ? 1 : f === "backwards" ? 2 : f === "both" ? 3 : 0;
	}
	/* (whether its effect stays once finished: its fill at the end it finishes at) */
	_holds() { return this.effect ? (this._fill() & (this._rate < 0 ? 2 : 1)) !== 0 : false; }
	_run(from) {
		const e = this.effect;
		if (!e || !e.target) return;
		const t = e._timing, dirs = ["normal", "reverse", "alternate", "alternate-reverse"];
		scriptAnims.set(this._n, this);
		this._base = from; this._started = performance.now();
		if (!N.anim("play", e.target, this._n, e._text, t.easing, t.duration, t.delay, Number.isFinite(t.iterations) ? t.iterations : -1,
			Math.max(0, dirs.indexOf(t.direction)), this._fill(), from, this._rate, t.iterationStart, e._compositeCode)) {
			/* (no box: nothing to see; it runs to its end in time all the same) */
			const r = this._rate, left = r > 0 ? (this._end - from) / r : r < 0 ? from / -r : Infinity;
			if (Number.isFinite(left)) { const n = this._started; setTimeout(() => { if (this._state === "running" && this._started === n) this._finish(); }, Math.max(0, left)); }
		}
	}
	_setRate(r) {
		r = Number(r);
		if (!Number.isFinite(r)) throw new TypeError("The playback rate must be a finite number");
		if (r === this._rate) return;
		const ct = this.currentTime, st = this._state;
		this._rate = r;
		if (st === "running") this._run(ct);
		/* (a finished one now headed back into its time runs again; a paused one is shown where it was) */
		else if (st === "finished" && ct != null && this._inRange(ct)) { this._newFinished(); this._state = "running"; this._run(ct); }
		else if (st === "paused") { this._run(ct); N.anim("pause", this.effect && this.effect.target, this._n); }
	}
	play() {
		if (this._state === "running") return;
		const r = this._rate, end = this._end;
		let from = this._held;
		/* (from its start, or played backwards its end, when it is outside its time) */
		if (r > 0 && (from == null || from < 0 || from >= end)) from = 0;
		else if (r < 0 && (from == null || from <= 0 || from > end)) {
			if (!Number.isFinite(end)) throw new DOMException("An animation that never ends cannot be played backwards from its end", "InvalidStateError");
			from = end;
		} else if (from == null) from = 0;
		if (this._state === "finished") this._newFinished();
		this._state = "running";
		this._run(from);
	}
	pause() {
		if (this._state === "paused") return;
		const target = this.effect && this.effect.target;
		if (this._state !== "running") {
			let h = this._state === "finished" ? this._held : null;
			if (h == null) {
				if (this._rate < 0 && !Number.isFinite(this._end)) throw new DOMException("An animation that never ends cannot be paused at its end", "InvalidStateError");
				h = this._rate < 0 ? this._end : 0;
			}
			if (this._state === "finished") this._newFinished();
			this._state = "paused"; this._held = h;
			this._run(h); N.anim("pause", target, this._n);
			return;
		}
		const now = this.currentTime, t = N.anim("pause", target, this._n);
		this._held = typeof t === "number" && t >= 0 ? t : now;
		this._state = "paused";
	}
	reverse() {
		const r = this._rate, st = this._state;
		if (r === 0) { this.play(); return; }
		const ct = this.currentTime;
		this._rate = -r;
		if (st === "running") {
			/* (on from where it is, the other way) */
			this._run(ct);
			return;
		}
		try { this.play(); } catch (x) { this._rate = r; throw x; }
	}
	finish() {
		const r = this._rate;
		if (r === 0) throw new DOMException("An animation with a playback rate of 0 cannot be finished", "InvalidStateError");
		if (r > 0 && !Number.isFinite(this._end)) throw new DOMException("Cannot finish an infinite animation", "InvalidStateError");
		if (this._state === "finished") return;
		if (this._holds()) this._run(r > 0 ? this._end : 0);
		this._finish();
	}
	cancel() {
		if (this._state === "idle") return;
		if (this.effect && this.effect.target) N.anim("cancel", this.effect.target, this._n);
		scriptAnims.delete(this._n);
		this._state = "idle";
		this._held = null;
		this._fail(new DOMException("The animation was cancelled", "AbortError"));
		this._newFinished();
		this.dispatchEvent(new Event("cancel"));
	}
	persist() { }
	/* (the values it gives its element now, written into the element's style attribute) */
	commitStyles() {
		const e = this.effect, el = e && e.target;
		if (!el) return;
		if (!el.style || el.nodeType !== ELEMENT) throw new DOMException("The target has no style attribute", "NoModificationAllowedError");
		if (!el.isConnected) throw new DOMException("The target is not rendered", "InvalidStateError");
		const cs = G.getComputedStyle(el), vals = e._props.map((p) => [p, cs.getPropertyValue(p)]);
		for (const [p, v] of vals) if (v !== "") el.style.setProperty(p, v);
	}
	_finish() {
		if (this._state === "finished") return;
		/* (with no fill at the end it finished at, its effect goes now) */
		if (!this._holds() && this.effect && this.effect.target) { N.anim("cancel", this.effect.target, this._n); scriptAnims.delete(this._n); }
		const back = this._rate < 0;
		this._state = "finished";
		this._held = back ? 0 : this._end;
		this._done(this);
		const ev = new Event("finish");
		try { Object.defineProperty(ev, "currentTime", { value: this._held }); Object.defineProperty(ev, "timelineTime", { value: performance.now() }); } catch (x) { }
		/* (onfinish too: Target dispatches to on... handlers) */
		queueMicrotask(() => this.dispatchEvent(ev));
	}
}
def(G, "Animation", Animation);
def(G, "KeyframeEffect", KeyframeEffect);
def(G, "AnimationEffect", KeyframeEffect);
if (DocumentP) {
	const timeline = { get currentTime() { return performance.now(); } };
	getter(DocumentP, "timeline", function () { return timeline; });
	def(DocumentP, "getAnimations", function () { return [...scriptAnims.values()].filter((a) => a._state !== "idle"); });
}
def(ElementP || HTMLElementP, "animate", function (frames, options) {
	const o = typeof options === "object" && options !== null ? options : {};
	const a = new Animation(new KeyframeEffect(this, frames, options));
	if (o.id) a.id = String(o.id);
	a.play();
	return a;
});
def(ElementP || HTMLElementP, "getAnimations", function () { return [...scriptAnims.values()].filter((a) => a._state !== "idle" && a.effect && a.effect.target === this); });

/* ---- the tree --------------------------------------------------------- */

const ELEMENT = 1, TEXT = 3, DOCUMENT = 9, FRAGMENT = 11;
function elementChildren(n) { const r = []; for (let c = n.firstChild; c; c = c.nextSibling) if (c.nodeType === ELEMENT) r.push(c); return r; }
function list(arr) { def(arr, "item", function (i) { return this[i] === undefined ? null : this[i]; }); def(arr, "namedItem", namedItem); return arr; }
function namedItem(name) { name = String(name); for (const e of this) if (e && (e.id === name || (e.getAttribute && e.getAttribute("name") === name))) return e; return null; }
function toNode(x) { return typeof x === "object" && x !== null && "nodeType" in x ? x : document.createTextNode(String(x)); }
function nodesOf(args) {
	if (args.length === 1) return toNode(args[0]);
	const f = document.createDocumentFragment();
	for (const a of args) f.appendChild(toNode(a));
	return f;
}
{
	const make = DocumentP.createDocumentFragment;
	def(DocumentP, "createDocumentFragment", function () { const f = make.call(this); if (Object.getPrototypeOf(f) !== FragmentP) Object.setPrototypeOf(f, FragmentP); return f; });
	/* (Node's methods that put nodes in or take them out give the node, as they should.) */
	for (const [k, at] of [["appendChild", 0], ["insertBefore", 0], ["removeChild", 0], ["replaceChild", 1]]) {
		const f = NodeP[k];
		def(NodeP, k, function (...a) { const r = f.apply(this, a); return r === undefined || r === null ? a[at] : r; });
	}
	/* (insertBefore(node, null) appends.) */
	const before = NodeP.insertBefore;
	def(NodeP, "insertBefore", function (n, ref) { return ref === null || ref === undefined ? this.appendChild(n) : before.call(this, n, ref); });
	const clone = NodeP.cloneNode;
	def(NodeP, "cloneNode", function (deep) { const c = clone.call(this, !!deep); if (c && c.nodeType === FRAGMENT && Object.getPrototypeOf(c) !== FragmentP) Object.setPrototypeOf(c, FragmentP); return c; });
}
for (const P of [ElementP, DocumentP, FragmentP]) {
	getter(P, "children", function () { return list(elementChildren(this)); });
	const own = P === FragmentP; /* (what a fragment finds of these on Node is not for it) */
	if (own || !("childElementCount" in P)) getter(P, "childElementCount", function () { return elementChildren(this).length; });
	if (own || !("firstElementChild" in P)) getter(P, "firstElementChild", function () { return elementChildren(this)[0] || null; });
	if (own || !("lastElementChild" in P)) getter(P, "lastElementChild", function () { const c = elementChildren(this); return c[c.length - 1] || null; });
	def(P, "append", function (...a) { this.appendChild(nodesOf(a)); });
	def(P, "prepend", function (...a) { this.insertBefore(nodesOf(a), this.firstChild); });
	def(P, "replaceChildren", function (...a) { while (this.firstChild) this.removeChild(this.firstChild); if (a.length) this.appendChild(nodesOf(a)); });
	def(P, "querySelector", function (s) { return querySelect(this, s, true); });
	def(P, "querySelectorAll", function (s) { return list(querySelect(this, s, false)); });
	def(P, "getElementsByClassName", function (names) {
		const want = String(names).split(/\s+/).filter(Boolean);
		const r = [];
		const test = (e) => { const c = (e.getAttribute("class") || "").split(/\s+/); if (want.every((w) => c.includes(w))) r.push(e); };
		const sifted = want.length ? N.select(this, [[null, null, want, []]], null, -1) : null;
		if (sifted) sifted.forEach(test); else walk(this, test);
		return list(r);
	});
}
/* (ChildNode's methods: the bindings have stubs of some of them on Element, doing nothing.) */
for (const P of [NodeP, ElementP, protoOf("CharacterData"), protoOf("Text"), protoOf("DocumentType")].filter(Boolean)) {
	def(P, "remove", function () { if (this.parentNode) this.parentNode.removeChild(this); });
	def(P, "before", function (...a) { if (this.parentNode) this.parentNode.insertBefore(nodesOf(a), this); });
	def(P, "after", function (...a) { if (this.parentNode) this.parentNode.insertBefore(nodesOf(a), this.nextSibling); });
	def(P, "replaceWith", function (...a) { if (this.parentNode) this.parentNode.replaceChild(nodesOf(a), this); });
	/* (A shadow tree's nodes are in the document when its host is.) */
	getter(P, "isConnected", function () { return connectedNow(this); });
	def(P, "getRootNode", function (o) {
		let n = this;
		for (;;) {
			while (n.parentNode) n = n.parentNode;
			const h = o && o.composed ? shadowHost.get(n) : undefined;
			if (!h) return n;
			n = h;
		}
	});
}
for (const [k, v] of Object.entries({ ELEMENT_NODE: 1, ATTRIBUTE_NODE: 2, TEXT_NODE: 3, CDATA_SECTION_NODE: 4, PROCESSING_INSTRUCTION_NODE: 7, COMMENT_NODE: 8, DOCUMENT_NODE: 9, DOCUMENT_TYPE_NODE: 10, DOCUMENT_FRAGMENT_NODE: 11 })) {
	try { Object.defineProperty(NodeP, k, { value: v }); } catch (e) { }
	try { Object.defineProperty(G.Node, k, { value: v }); } catch (e) { }
}
/* Every element under root, in document order. */
function walk(root, fn) {
	const stack = [];
	for (let c = root.firstChild; c; c = c.nextSibling) if (c.nodeType === ELEMENT) stack.push(c);
	stack.reverse();
	while (stack.length) {
		const e = stack.pop();
		if (fn(e) === true) return true;
		const kids = [];
		for (let c = e.firstChild; c; c = c.nextSibling) if (c.nodeType === ELEMENT) kids.push(c);
		for (let i = kids.length - 1; i >= 0; i--) stack.push(kids[i]);
	}
	return false;
}

/* ---- selectors ---------------------------------------------------------- */

const selCache = new Map();
function parseSelector(text) {
	let s = selCache.get(text);
	if (s) return s;
	const src = String(text), groups = [];
	let i = 0;
	const ws = () => { while (i < src.length && /\s/.test(src[i])) i++; };
	const ident = () => { const m = /^(?:\\.|[\w -￿-])+/.exec(src.slice(i)); if (!m) return null; i += m[0].length; return m[0].replace(/\\(.)/g, "$1"); };
	function compound() {
		const c = { tag: null, id: null, classes: [], attrs: [], pseudos: [] };
		let any = false;
		for (;;) {
			const ch = src[i];
			if (ch === "*") { i++; any = true; continue; }
			if (ch === "#") { i++; c.id = ident(); any = true; continue; }
			if (ch === ".") { i++; c.classes.push(ident()); any = true; continue; }
			if (ch === "[") {
				i++; ws();
				const name = ident(); ws();
				let op = null, value = null, ci = false;
				const m = /^([~|^$*]?=)/.exec(src.slice(i));
				if (m) {
					op = m[1]; i += op.length; ws();
					if (src[i] === '"' || src[i] === "'") { const q = src[i++]; const e = src.indexOf(q, i); value = src.slice(i, e); i = e + 1; }
					else value = ident();
					ws();
					if (/[iI]/.test(src[i] || "") && /\s*\]/.test(src.slice(i + 1, i + 3))) { ci = true; i++; ws(); }
				}
				/* (An attribute selector left open at the end of the text is closed by it.) */
				if (src[i] === "]") i++; else if (i < src.length) throw new SyntaxError(`'${src}' is not a valid selector`);
				c.attrs.push({ name: name.toLowerCase(), op, value, ci });
				any = true; continue;
			}
			if (ch === ":") {
				i++;
				if (src[i] === ":") { i++; ident(); c.pseudos.push({ name: "never" }); any = true; continue; }
				const name = ident().toLowerCase();
				let arg = null;
				if (src[i] === "(") {
					let depth = 1, j = i + 1;
					while (j < src.length && depth) { if (src[j] === "(") depth++; else if (src[j] === ")") depth--; j++; }
					arg = src.slice(i + 1, j - 1).trim(); i = j;
				}
				c.pseudos.push({ name, arg, sub: ["not", "is", "where", "has", "matches"].includes(name) ? parseSelector(name === "has" ? arg.replace(/^\s*>/, ":scope >") : arg) : null, nth: name.startsWith("nth") ? parseNth(arg) : null });
				any = true; continue;
			}
			if (!any) { const t = ident(); if (t) { c.tag = t.toLowerCase(); any = true; continue; } }
			break;
		}
		if (!any) throw new SyntaxError(`'${src}' is not a valid selector`);
		return c;
	}
	for (;;) {
		ws();
		const parts = [compound()];
		for (;;) {
			const before = i; ws();
			const ch = src[i];
			if (ch === ">" || ch === "+" || ch === "~") { i++; ws(); parts.push(ch, compound()); continue; }
			if (i > before && i < src.length && ch !== ",") { parts.push(" ", compound()); continue; }
			break;
		}
		groups.push(parts);
		ws();
		if (src[i] === ",") { i++; continue; }
		if (i < src.length) throw new SyntaxError(`'${src}' is not a valid selector`);
		break;
	}
	if (selCache.size > 500) selCache.clear();
	selCache.set(text, groups);
	return groups;
}
function parseNth(arg) {
	arg = String(arg || "").replace(/\s+of\s+.*$/, "").replace(/\s/g, "").toLowerCase();
	if (arg === "odd") return [2, 1];
	if (arg === "even") return [2, 0];
	const m = /^([+-]?\d*)n([+-]\d+)?$/.exec(arg);
	if (m) return [m[1] === "" || m[1] === "+" ? 1 : m[1] === "-" ? -1 : +m[1], m[2] ? +m[2] : 0];
	return [0, +arg];
}
function nthOk([a, b], pos) { return a === 0 ? pos === b : (pos - b) / a >= 0 && (pos - b) % a === 0; }
function index(e, ofType, fromEnd) {
	let n = 1;
	for (let s = fromEnd ? e.nextSibling : e.previousSibling; s; s = fromEnd ? s.nextSibling : s.previousSibling)
		if (s.nodeType === ELEMENT && (!ofType || s.nodeName === e.nodeName)) n++;
	return n;
}
function matchCompound(e, c, scope) {
	if (c.tag && c.tag !== "*" && e.nodeName.toLowerCase() !== c.tag) return false;
	if (c.id !== null && e.getAttribute("id") !== c.id) return false;
	if (c.classes.length) {
		const cls = (e.getAttribute("class") || "").split(/\s+/);
		for (const k of c.classes) if (!cls.includes(k)) return false;
	}
	for (const a of c.attrs) {
		let v = e.getAttribute(a.name);
		if (v === null) return false;
		if (a.op === null) continue;
		let w = a.value;
		if (a.ci) { v = v.toLowerCase(); w = w.toLowerCase(); }
		switch (a.op) {
		case "=": if (v !== w) return false; break;
		case "~=": if (!v.split(/\s+/).includes(w)) return false; break;
		case "|=": if (v !== w && !v.startsWith(w + "-")) return false; break;
		case "^=": if (!w || !v.startsWith(w)) return false; break;
		case "$=": if (!w || !v.endsWith(w)) return false; break;
		case "*=": if (!w || !v.includes(w)) return false; break;
		}
	}
	for (const p of c.pseudos) {
		switch (p.name) {
		case "first-child": if (index(e, false, false) !== 1) return false; break;
		case "last-child": if (index(e, false, true) !== 1) return false; break;
		case "only-child": if (index(e, false, false) !== 1 || index(e, false, true) !== 1) return false; break;
		case "first-of-type": if (index(e, true, false) !== 1) return false; break;
		case "last-of-type": if (index(e, true, true) !== 1) return false; break;
		case "only-of-type": if (index(e, true, false) !== 1 || index(e, true, true) !== 1) return false; break;
		case "nth-child": if (!nthOk(p.nth, index(e, false, false))) return false; break;
		case "nth-last-child": if (!nthOk(p.nth, index(e, false, true))) return false; break;
		case "nth-of-type": if (!nthOk(p.nth, index(e, true, false))) return false; break;
		case "nth-last-of-type": if (!nthOk(p.nth, index(e, true, true))) return false; break;
		case "not": if (matchGroups(e, p.sub, scope)) return false; break;
		case "is": case "where": case "matches": if (!matchGroups(e, p.sub, scope)) return false; break;
		case "has": { let found = false; walk(e, (d) => (found = matchGroups(d, p.sub, e))); if (!found) return false; break; }
		case "root": if (e !== document.documentElement) return false; break;
		case "defined": { const st = ceState.get(e); if (!(st && st.state === "custom") && (validCustomName(e.localName) || e.hasAttribute("is"))) return false; break; }
		case "host": if (!shadowOf.has(e)) return false; break;
		case "scope": if (e !== scope && !(scope && scope.nodeType === DOCUMENT && e === document.documentElement)) return false; break;
		case "empty": if (e.firstChild) return false; break;
		case "checked": if (!(e.checked || e.selected)) return false; break;
		/* (by the attributes, which a reset gives: not a form's default button) */
		case "default": if (!(e.localName === "input" && /^(checkbox|radio)$/i.test(e.type) ? e.hasAttribute("checked") : e.localName === "option" && e.hasAttribute("selected"))) return false; break;
		/* (a form control's own attribute, or a disabled fieldset's it is in: html/webstate.c) */
		case "disabled": case "enabled": if (!N.state("is", e, p.name)) return false; break;
		case "link": case "any-link": if (!(/^(a|area)$/i.test(e.nodeName) && e.hasAttribute("href"))) return false; break;
		case "required": if (!e.hasAttribute("required")) return false; break;
		case "optional": if (e.hasAttribute("required")) return false; break;
		/* (OSSys element state: html/webstate.c) */
		case "hover": case "active": case "focus": case "focus-within": case "focus-visible": case "target": case "open": case "modal":
		case "popover-open": case "placeholder-shown": case "indeterminate": case "read-only": case "read-write": case "valid": case "invalid":
			if (!N.state("is", e, p.name)) return false; break;
		case "visited": case "never": return false;
		default: break;
		}
	}
	return true;
}
function matchParts(e, parts, k, scope) {
	if (!matchCompound(e, parts[k], scope)) return false;
	if (k === 0) return true;
	const comb = parts[k - 1];
	if (comb === ">") { const p = e.parentNode; return !!p && p.nodeType === ELEMENT && matchParts(p, parts, k - 2, scope); }
	if (comb === " ") { for (let p = e.parentNode; p && p.nodeType === ELEMENT; p = p.parentNode) if (matchParts(p, parts, k - 2, scope)) return true; return false; }
	if (comb === "+") { let s = e.previousSibling; while (s && s.nodeType !== ELEMENT) s = s.previousSibling; return !!s && matchParts(s, parts, k - 2, scope); }
	if (comb === "~") { for (let s = e.previousSibling; s; s = s.previousSibling) if (s.nodeType === ELEMENT && matchParts(s, parts, k - 2, scope)) return true; return false; }
	return false;
}
function matchGroups(e, groups, scope) { for (const g of groups) if (matchParts(e, g, g.length - 1, scope)) return true; return false; }
/* What the elements a selector list can match must have, from each one's last compound (its tag, id, classes and
 * attributes), for N.select's sifting: null when one of them has none of these. */
const selKeys = new WeakMap();
function keysOf(groups) {
	let k = selKeys.get(groups);
	if (k !== undefined) return k;
	k = [];
	for (const g of groups) {
		const c = g[g.length - 1];
		const tag = c.tag && c.tag !== "*" && /^[\x00-\x7f]*$/.test(c.tag) ? c.tag : null;
		const cls = c.classes.filter((x) => typeof x === "string" && x !== "");
		const attrs = c.attrs.map((a) => a.name).filter((x) => typeof x === "string" && x !== "");
		if (tag === null && typeof c.id !== "string" && !cls.length && !attrs.length) { k = null; break; }
		k.push([tag, typeof c.id === "string" ? c.id : null, cls, attrs]);
	}
	selKeys.set(groups, k);
	return k;
}
function querySelect(root, text, first) {
	const groups = parseSelector(text), r = [];
	/* (An id alone: the quick way.) */
	if (groups.length === 1 && groups[0].length === 1) {
		const c = groups[0][0];
		if (c.id && !c.tag && !c.classes.length && !c.attrs.length && !c.pseudos.length && document.getElementById) {
			const e = document.getElementById(c.id);
			if (e && (root.nodeType === DOCUMENT || (root.contains && root.contains(e) && root !== e))) return first ? e : [e];
			/* (Not in the document: in a shadow tree, or a tree of its own, it is looked for there.) */
			if (root.nodeType === DOCUMENT) return first ? null : [];
		}
	}
	/* (libdom's elements sifted in C, in batches for the first only; the rest matched here in full) */
	const keys = keysOf(groups);
	for (let after = null; ;) {
		const batch = N.select(root, keys, after, first ? 32 : -1);
		if (batch === null) break;
		for (const e of batch) if (matchGroups(e, groups, root)) { if (first) return e; r.push(e); }
		if (!first || batch.length < 32) return first ? null : r;
		after = batch[batch.length - 1];
	}
	walk(root, (e) => { if (matchGroups(e, groups, root)) { r.push(e); if (first) return true; } });
	return first ? (r[0] || null) : r;
}
def(ElementP, "matches", function (s) { return matchGroups(this, parseSelector(s), this); });
def(ElementP, "webkitMatchesSelector", ElementP.matches);
def(ElementP, "closest", function (s) { const g = parseSelector(s); for (let e = this; e && e.nodeType === ELEMENT; e = e.parentNode) if (matchGroups(e, g, this)) return e; return null; });

/* ---- elements ----------------------------------------------------------- */

def(ElementP, "toggleAttribute", function (name, force) {
	const has = this.hasAttribute(name);
	if (force === true || (force === undefined && !has)) { if (!has) this.setAttribute(name, ""); return true; }
	if (has) this.removeAttribute(name);
	return false;
});
/* NodeList and HTMLCollection: iterable, with forEach (spread, for...of, Array.from). */
for (const P of [protoOf("NodeList"), protoOf("HTMLCollection")].filter(Boolean)) {
	def(P, Symbol.iterator, function* () { for (let i = 0; i < this.length; i++) yield this.item(i); });
	if (P === protoOf("NodeList")) {
		def(P, "forEach", function (fn, t) { for (let i = 0; i < this.length; i++) fn.call(t, this.item(i), i, this); });
		def(P, "entries", function* () { for (let i = 0; i < this.length; i++) yield [i, this.item(i)]; });
		def(P, "keys", function* () { for (let i = 0; i < this.length; i++) yield i; });
		def(P, "values", function* () { for (let i = 0; i < this.length; i++) yield this.item(i); });
	}
}

/* Methods the bindings have only as stubs that do nothing. */
def(ElementP, "hasAttributes", function () { return this.attributes.length > 0; });
def(NodeP, "contains", function (o) { for (let n = o; n; n = n.parentNode) if (n === this) return true; return false; });
def(NodeP, "isSameNode", function (o) { return this === o; });
def(NodeP, "lookupNamespaceURI", function (prefix) { return prefix === null || prefix === undefined || prefix === "" ? (this.nodeType === ELEMENT ? this.namespaceURI || "http://www.w3.org/1999/xhtml" : null) : null; });
const DOCUMENT_POSITION = { DISCONNECTED: 1, PRECEDING: 2, FOLLOWING: 4, CONTAINS: 8, CONTAINED_BY: 16, IMPLEMENTATION_SPECIFIC: 32 };
for (const [k, v] of Object.entries(DOCUMENT_POSITION)) { try { Object.defineProperty(NodeP, "DOCUMENT_POSITION_" + k, { value: v }); Object.defineProperty(G.Node, "DOCUMENT_POSITION_" + k, { value: v }); } catch (e) { } }
def(NodeP, "compareDocumentPosition", function (o) {
	if (o === this) return 0;
	const up = (n) => { const r = []; for (; n; n = n.parentNode) r.unshift(n); return r; };
	const a = up(this), b = up(o);
	if (a[0] !== b[0]) return 1 | 32 | (a[0] === document || (b[0] !== document && a[0] < b[0]) ? 4 : 2);
	let i = 0;
	while (i < a.length && i < b.length && a[i] === b[i]) i++;
	if (i === a.length) return 16 | 4; /* (o is inside this) */
	if (i === b.length) return 8 | 2; /* (this is inside o) */
	for (let n = a[i].nextSibling; n; n = n.nextSibling) if (n === b[i]) return 4;
	return 2;
});
const localOf = (q) => { q = String(q); const i = q.indexOf(":"); return i < 0 ? q : q.slice(i + 1); };
def(ElementP, "getAttributeNS", function (ns, name) { return this.getAttribute(localOf(name)); });
def(ElementP, "hasAttributeNS", function (ns, name) { return this.hasAttribute(localOf(name)); });
def(ElementP, "setAttributeNS", function (ns, q, v) { this.setAttribute(String(q), v); });
def(ElementP, "removeAttributeNS", function (ns, name) { this.removeAttribute(localOf(name)); });
for (const P of [ElementP, DocumentP]) def(P, "getElementsByTagNameNS", function (ns, name) { return this.getElementsByTagName(name); });

/* Attributes: the bindings give them as plain nodes; Attr's own properties are made here. */
const AttrP = Object.create(NodeP);
getter(AttrP, "name", function () { return this.nodeName; });
getter(AttrP, "localName", function () { return this.nodeName; });
getter(AttrP, "value", function () { return this.nodeValue; }, function (v) { this.nodeValue = String(v); });
getter(AttrP, "namespaceURI", () => null);
getter(AttrP, "prefix", () => null);
getter(AttrP, "specified", () => true);
getter(AttrP, "ownerElement", () => null);
def(AttrP, Symbol.toStringTag, "Attr");
{
	const Attr = function Attr() { throw new TypeError("Illegal constructor"); };
	Attr.prototype = AttrP;
	def(AttrP, "constructor", Attr);
	def(G, "Attr", Attr);
	const asAttr = (a) => { if (a && typeof a === "object" && a.nodeType === 2 && Object.getPrototypeOf(a) !== AttrP) Object.setPrototypeOf(a, AttrP); return a === undefined ? null : a; };
	const NamedNodeMapP = protoOf("NamedNodeMap");
	if (NamedNodeMapP) {
		for (const k of ["item", "getNamedItem", "getNamedItemNS"]) {
			const f = NamedNodeMapP[k];
			/* (The bindings' proxy of attributes asks getNamedItem for any key: a symbol is none.) */
			if (typeof f === "function") def(NamedNodeMapP, k, function (...a) { return typeof a[0] === "symbol" || typeof a[1] === "symbol" ? null : asAttr(f.apply(this, a)); });
		}
		def(NamedNodeMapP, Symbol.iterator, function* () { for (let i = 0; i < this.length; i++) yield this.item(i); });
	}
	def(ElementP, "getAttributeNode", function (name) { return this.attributes.getNamedItem(String(name)); });
	def(ElementP, "getAttributeNodeNS", function (ns, name) { return this.attributes.getNamedItem(String(name)); });
}
def(ElementP, "getAttributeNames", function () { const r = [], a = this.attributes; for (let i = 0; i < a.length; i++) r.push(a.item(i).name); return r; });
getter(ElementP, "tagName", function () { return this.nodeName; });
getter(ElementP, "localName", function () { const n = this.nodeName; return this.namespaceURI === "http://www.w3.org/1999/xhtml" ? n.toLowerCase() : n.slice(n.indexOf(":") + 1); });
getter(ElementP, "prefix", function () { const n = this.nodeName, i = n.indexOf(":"); return i > 0 && this.namespaceURI !== "http://www.w3.org/1999/xhtml" ? n.slice(0, i) : null; });
for (const name of ["hidden"]) getter(HTMLElementP, name, function () { return this.hasAttribute(name); }, function (v) { if (v) this.setAttribute(name, ""); else this.removeAttribute(name); });
for (const name of ["tabIndex"]) getter(HTMLElementP, name, function () { return +(this.getAttribute("tabindex") || -1); }, function (v) { this.setAttribute("tabindex", String(v)); });
for (const P of [protoOf("HTMLAnchorElement"), protoOf("HTMLAreaElement"), protoOf("HTMLLinkElement")].filter(Boolean)) {
	getter(P, "href", function () { const h = this.getAttribute("href"); if (h === null) return ""; try { return new URL(h, document.baseURI).href; } catch (e) { return h; } }, function (v) { this.setAttribute("href", v); });
	/* (The parts of the address, as URL has them: a.pathname and the like.) */
	if (P !== protoOf("HTMLLinkElement")) for (const k of ["protocol", "host", "hostname", "port", "pathname", "search", "hash", "origin", "username", "password"]) {
		getter(P, k, function () { const h = this.getAttribute("href"); if (h === null) return ""; try { return new URL(h, document.baseURI)[k]; } catch (e) { return ""; } },
			k === "origin" ? undefined : function (v) { try { const u = new URL(this.getAttribute("href") || "", document.baseURI); u[k] = v; this.setAttribute("href", u.href); } catch (e) { } });
	}
}
/* rel as a token list: relList.supports says which a link element acts on (style sheets and icons; WebDog
 * does no preloading, so a page's loader does its own: Vite's fetches what modulepreload names). */
for (const P of [protoOf("HTMLAnchorElement"), protoOf("HTMLAreaElement"), protoOf("HTMLLinkElement")].filter(Boolean)) {
	const link = P === protoOf("HTMLLinkElement");
	getter(P, "relList", function () {
		const el = this, list = () => (el.getAttribute("rel") || "").split(/\s+/).filter(Boolean), set = (l) => el.setAttribute("rel", l.join(" "));
		return {
			get length() { return list().length; }, get value() { return el.getAttribute("rel") || ""; }, set value(v) { el.setAttribute("rel", String(v)); },
			item(i) { return list()[i] ?? null; }, contains(t) { return list().includes(String(t)); },
			add(...t) { const l = list(); for (const x of t) if (!l.includes(String(x))) l.push(String(x)); set(l); },
			remove(...t) { set(list().filter((x) => !t.map(String).includes(x))); },
			toggle(t, force) { const has = list().includes(String(t)); const want = force === undefined ? !has : !!force; if (want !== has) (want ? this.add(t) : this.remove(t)); return want; },
			replace(a, b) { const l = list(), i = l.indexOf(String(a)); if (i < 0) return false; l[i] = String(b); set(l); return true; },
			supports(t) { t = String(t).toLowerCase(); return link ? t === "stylesheet" || t === "icon" || t === "alternate" : /^(noopener|noreferrer|opener)$/.test(t); },
			forEach(fn, that) { list().forEach((v, i) => fn.call(that, v, i, this)); },
			[Symbol.iterator]() { return list()[Symbol.iterator](); }, toString() { return this.value; },
		};
	}, function (v) { this.setAttribute("rel", String(v)); });
}
/* The type of an input or a button, reflected (the bindings' setter did nothing: an input a script made
 * and set hidden was shown as a text field). */
const inputTypes = /^(hidden|text|search|tel|url|email|password|date|month|week|time|datetime-local|number|range|color|checkbox|radio|file|submit|image|reset|button)$/;
if (protoOf("HTMLInputElement")) getter(protoOf("HTMLInputElement"), "type", function () { const t = (this.getAttribute("type") || "").toLowerCase(); return inputTypes.test(t) ? t : "text"; }, function (v) { this.setAttribute("type", String(v)); });
if (protoOf("HTMLButtonElement")) getter(protoOf("HTMLButtonElement"), "type", function () { const t = (this.getAttribute("type") || "").toLowerCase(); return t === "reset" || t === "button" ? t : "submit"; }, function (v) { this.setAttribute("type", String(v)); });
/* URLs in attributes, as absolute URLs (the bindings give the attribute as written). */
for (const [name, attr] of [["HTMLScriptElement", "src"], ["HTMLImageElement", "src"], ["HTMLIFrameElement", "src"], ["HTMLFormElement", "action"], ["HTMLInputElement", "src"], ["HTMLSourceElement", "src"], ["HTMLMediaElement", "src"]]) {
	const P = protoOf(name);
	if (P) getter(P, attr, function () { const h = this.getAttribute(attr); if (h === null) return ""; try { return new URL(h, document.baseURI).href; } catch (e) { return h; } }, function (v) { this.setAttribute(attr, v); });
}
/* Script elements: async (a script made by a script runs as soon as it can, unless this is set
 * false, when it runs in order with others like it), noModule, and what types run. */
const ScriptP = protoOf("HTMLScriptElement");
if (ScriptP) {
	getter(ScriptP, "async", function () { return this.hasAttribute("async") || N.scriptAsync(this); },
		function (v) { N.scriptAsync(this, false); if (v) this.setAttribute("async", ""); else this.removeAttribute("async"); });
	getter(ScriptP, "noModule", function () { return this.hasAttribute("nomodule"); },
		function (v) { if (v) this.setAttribute("nomodule", ""); else this.removeAttribute("nomodule"); });
	def(G.HTMLScriptElement, "supports", (t) => t === "classic" || t === "module" || t === "importmap");
}
def(HTMLElementP, "click", function () {
	if (this.hasAttribute("disabled")) return;
	this.dispatchEvent(new MouseEvent("click", { bubbles: true, cancelable: true, button: 0 }));
});
def(HTMLElementP, "focus", function () { activeElement = this; });
def(HTMLElementP, "blur", function () { if (activeElement === this) activeElement = null; });
let activeElement = null;
getter(DocumentP, "activeElement", function () { return (this === G.document && N.focused()) || activeElement || this.body; });

/* ---- geometry ------------------------------------------------------------------ */

/* Where things are, from NetSurf's layout (brought up to date first when the DOM has changed, as
 * browsers do when a script asks). The natives give document coordinates; these are made relative
 * to the viewport here. */
class DOMRectReadOnly {
	constructor(x = 0, y = 0, width = 0, height = 0) { def(this, "_r", [+x, +y, +width, +height]); }
	get x() { return this._r[0]; }
	get y() { return this._r[1]; }
	get width() { return this._r[2]; }
	get height() { return this._r[3]; }
	get left() { return Math.min(this._r[0], this._r[0] + this._r[2]); }
	get right() { return Math.max(this._r[0], this._r[0] + this._r[2]); }
	get top() { return Math.min(this._r[1], this._r[1] + this._r[3]); }
	get bottom() { return Math.max(this._r[1], this._r[1] + this._r[3]); }
	toJSON() { return { x: this.x, y: this.y, width: this.width, height: this.height, top: this.top, right: this.right, bottom: this.bottom, left: this.left }; }
	static fromRect(r = {}) { return new this(r.x, r.y, r.width, r.height); }
}
class DOMRect extends DOMRectReadOnly {
	set x(v) { this._r[0] = +v; }
	set y(v) { this._r[1] = +v; }
	set width(v) { this._r[2] = +v; }
	set height(v) { this._r[3] = +v; }
	get x() { return this._r[0]; }
	get y() { return this._r[1]; }
	get width() { return this._r[2]; }
	get height() { return this._r[3]; }
}
def(G, "DOMRectReadOnly", DOMRectReadOnly);
def(G, "DOMRect", DOMRect);
const view = () => N.viewport(true); /* [innerWidth, innerHeight, scrollX, scrollY, document width, height] */
/* (The window's own size, [innerWidth, innerHeight], which no layout changes: the page is not laid out for it.) */
const windowSize = () => N.viewport(false);
/* The element's boxes (document coordinates), as [[x, y, w, h], ...]. */
function boxesOf(el) {
	const r = N.rects(el), out = [];
	for (let i = 0; i + 3 < r.length; i += 4) out.push([r[i], r[i + 1], r[i + 2], r[i + 3]]);
	return out;
}
function unionOf(boxes) {
	if (!boxes.length) return null;
	let x0 = Infinity, y0 = Infinity, x1 = -Infinity, y1 = -Infinity;
	for (const [x, y, w, h] of boxes) { x0 = Math.min(x0, x); y0 = Math.min(y0, y); x1 = Math.max(x1, x + w); y1 = Math.max(y1, y + h); }
	return [x0, y0, x1 - x0, y1 - y0];
}
/* (The root and the body stand for the viewport and the document.) */
const isViewport = (el) => el === document.documentElement || (el === document.body && document.compatMode === "BackCompat");
def(ElementP, "getBoundingClientRect", function () {
	const u = unionOf(boxesOf(this));
	if (!u) return new DOMRect(0, 0, 0, 0);
	const v = view();
	return new DOMRect(u[0] - v[2], u[1] - v[3], u[2], u[3]);
});
def(ElementP, "getClientRects", function () {
	const v = view();
	return list(boxesOf(this).map(([x, y, w, h]) => new DOMRect(x - v[2], y - v[3], w, h)));
});
getter(HTMLElementP, "offsetParent", function () { return N.offsetParent(this); });
getter(HTMLElementP, "offsetWidth", function () { const u = unionOf(boxesOf(this)); return u ? u[2] : 0; });
getter(HTMLElementP, "offsetHeight", function () { const u = unionOf(boxesOf(this)); return u ? u[3] : 0; });
function offsets(el) {
	const u = unionOf(boxesOf(el));
	if (!u) return [0, 0];
	const op = N.offsetParent(el);
	if (!op || op === document.body) return [u[0], u[1]];
	const g = N.geometry(op);
	return g ? [u[0] - g[0] - g[4], u[1] - g[1] - g[5]] : [u[0], u[1]];
}
getter(HTMLElementP, "offsetLeft", function () { return offsets(this)[0]; });
getter(HTMLElementP, "offsetTop", function () { return offsets(this)[1]; });
getter(ElementP, "clientWidth", function () { if (isViewport(this)) return windowSize()[0]; const g = N.geometry(this); return g ? g[6] : 0; });
getter(ElementP, "clientHeight", function () { if (isViewport(this)) return windowSize()[1]; const g = N.geometry(this); return g ? g[7] : 0; });
getter(ElementP, "clientLeft", function () { const g = N.geometry(this); return g ? g[4] : 0; });
getter(ElementP, "clientTop", function () { const g = N.geometry(this); return g ? g[5] : 0; });
const scrollsWindow = (el) => el === document.documentElement || el === document.body;
getter(ElementP, "scrollWidth", function () { if (scrollsWindow(this)) return view()[4]; const g = N.geometry(this); return g ? g[8] : 0; });
getter(ElementP, "scrollHeight", function () { if (scrollsWindow(this)) return view()[5]; const g = N.geometry(this); return g ? g[9] : 0; });
getter(ElementP, "scrollLeft", function () { if (scrollsWindow(this)) return view()[2]; const g = N.geometry(this); return g ? g[10] : 0; },
	function (v) { if (scrollsWindow(this)) N.scrollWindow(+v || 0, view()[3]); else N.scrollElement(this, +v || 0, null); });
getter(ElementP, "scrollTop", function () { if (scrollsWindow(this)) return view()[3]; const g = N.geometry(this); return g ? g[11] : 0; },
	function (v) { if (scrollsWindow(this)) N.scrollWindow(view()[2], +v || 0); else N.scrollElement(this, null, +v || 0); });
/* scrollTo(x, y) or scrollTo({left, top}), and scrollBy, for the window and for elements. */
function scrollArgs(a, b, now) {
	if (a !== null && typeof a === "object") return [a.left === undefined ? now[0] : +a.left || 0, a.top === undefined ? now[1] : +a.top || 0];
	return [+a || 0, +b || 0];
}
for (const [name, by] of [["scrollTo", false], ["scroll", false], ["scrollBy", true]]) {
	def(G, name, function (a, b) {
		const v = view(), [x, y] = scrollArgs(a, b, by ? [0, 0] : [v[2], v[3]]);
		N.scrollWindow(by ? v[2] + x : x, by ? v[3] + y : y);
	});
	def(ElementP, name, function (a, b) {
		if (scrollsWindow(this)) return G[name](a, b);
		const now = [this.scrollLeft, this.scrollTop], [x, y] = scrollArgs(a, b, by ? [0, 0] : now);
		N.scrollElement(this, by ? now[0] + x : x, by ? now[1] + y : y);
	});
}
def(ElementP, "scrollIntoView", function (arg) {
	const u = unionOf(boxesOf(this));
	if (!u) return;
	const v = view();
	const block = arg === false ? "end" : (arg && typeof arg === "object" && arg.block) || "start";
	let y = block === "end" ? u[1] + u[3] - v[1] : block === "center" ? u[1] + u[3] / 2 - v[1] / 2 : block === "nearest" ? (u[1] < v[3] ? u[1] : u[1] + u[3] > v[3] + v[1] ? u[1] + u[3] - v[1] : v[3]) : u[1];
	let x = u[0] < v[2] || u[0] + u[2] > v[2] + v[0] ? u[0] : v[2];
	N.scrollWindow(x, y);
});
def(ElementP, "scrollIntoViewIfNeeded", function () { const r = this.getBoundingClientRect(), v = view(); if (r.top < 0 || r.bottom > v[1]) this.scrollIntoView({ block: "center" }); });

/* dataset: the data-* attributes, by camelCase names. */
const datasets = new WeakMap();
const toAttr = (k) => "data-" + String(k).replace(/[A-Z]/g, (c) => "-" + c.toLowerCase());
const fromAttr = (n) => n.slice(5).replace(/-([a-z])/g, (m, c) => c.toUpperCase());
getter(HTMLElementP, "dataset", function () {
	let d = datasets.get(this);
	if (d) return d;
	const el = this;
	d = new Proxy({}, {
		get: (t, k) => (typeof k === "string" ? (el.getAttribute(toAttr(k)) ?? undefined) : undefined),
		set: (t, k, v) => { el.setAttribute(toAttr(k), String(v)); return true; },
		has: (t, k) => el.hasAttribute(toAttr(k)),
		deleteProperty: (t, k) => { el.removeAttribute(toAttr(k)); return true; },
		ownKeys: () => el.getAttributeNames().filter((n) => n.startsWith("data-")).map(fromAttr),
		getOwnPropertyDescriptor: (t, k) => (el.hasAttribute(toAttr(k)) ? { value: el.getAttribute(toAttr(k)), writable: true, enumerable: true, configurable: true } : undefined),
	});
	datasets.set(this, d);
	return d;
});

/* style: the style attribute, as properties. */
const styles = new WeakMap();
const kebabs = new Map();
const kebab = (k) => { let r = kebabs.get(k); if (r === undefined) { r = kebabOf(k); if (kebabs.size < 2000) kebabs.set(k, r); } return r; };
const kebabOf = (k) => (k === "cssFloat" ? "float" : String(k).startsWith("--") ? String(k) : String(k).replace(/[A-Z]/g, (c) => "-" + c.toLowerCase()).replace(/^(webkit|moz|ms)-/, "-$1-"));
/* (A custom property's name keeps its case; any other is lowered.) */
const propName = (k) => { k = String(k).trim(); return k.startsWith("--") ? k : k.toLowerCase(); };
function parseStyle(text) {
	const m = new Map();
	for (const part of String(text || "").split(";")) {
		const i = part.indexOf(":");
		if (i > 0) m.set(propName(part.slice(0, i)), part.slice(i + 1).trim());
	}
	return m;
}
function writeStyle(el, m) {
	const text = [...m].map(([k, v]) => `${k}: ${v}`).join("; ");
	/* (nothing changed, nothing to style again) */
	if (text && el.getAttribute("style") === text + ";") return;
	if (text) el.setAttribute("style", text + ";"); else el.removeAttribute("style");
}
/* (A property is one libcss reads, or a custom property; a value is set only if libcss reads it for the property,
 * as browsers ignore what they cannot parse. An element in another namespace (SVG, whose style libsvgtiny reads
 * for itself) takes any.) */
const htmlStyled = (el) => HTMLElementP.isPrototypeOf(el);
const cssKnown = new Map();
function cssProperty(name) {
	if (name.startsWith("--")) return name.length > 2;
	let r = cssKnown.get(name);
	if (r === undefined) { r = /^-?[a-z][a-z0-9-]*$/.test(name) && N.css("supports", `(${name}:inherit)`); cssKnown.set(name, r); }
	return r;
}
const styleMethods = {
	getPropertyValue(el, name) { return parseStyle(el.getAttribute("style")).get(propName(name)) || ""; },
	setProperty(el, name, value, prio) {
		name = propName(name);
		const html = htmlStyled(el);
		if (html && !cssProperty(name)) return;
		const m = parseStyle(el.getAttribute("style"));
		if (value === null || value === undefined || String(value) === "") m.delete(name);
		else {
			prio = prio === undefined || prio === null ? "" : String(prio).toLowerCase();
			if ((prio !== "" && prio !== "important") || (html && !cssSupportsDecl(name, String(value)))) return;
			m.set(name, String(value) + (prio ? " !important" : ""));
		}
		writeStyle(el, m);
	},
	removeProperty(el, name) { const m = parseStyle(el.getAttribute("style")), k = propName(name), old = m.get(k) || ""; m.delete(k); writeStyle(el, m); return old; },
};
getter(HTMLElementP, "style", function () {
	let s = styles.get(this);
	if (s) return s;
	const el = this;
	const known = htmlStyled(el) ? cssProperty : (name) => name !== "";
	s = new Proxy({}, {
		get(t, k) {
			if (typeof k !== "string") return undefined;
			if (k in styleMethods) return (...a) => styleMethods[k](el, ...a);
			if (k === "cssText") return el.getAttribute("style") || "";
			if (k === "length") return parseStyle(el.getAttribute("style")).size;
			if (/^\d+$/.test(k)) return [...parseStyle(el.getAttribute("style")).keys()][+k];
			const name = kebab(k);
			if (name.startsWith("--") || !known(name)) return t[k];
			return parseStyle(el.getAttribute("style")).get(name) || "";
		},
		set(t, k, v) {
			if (k === "cssText") { if (v) el.setAttribute("style", String(v)); else el.removeAttribute("style"); return true; }
			const name = typeof k === "string" ? kebab(k) : "";
			/* (a name that is no property, or a custom property's, is an ordinary property of the object, as in browsers) */
			if (name.startsWith("--") || !known(name)) { t[k] = v; return true; }
			styleMethods.setProperty(el, name, v === null || v === undefined ? "" : String(v));
			return true;
		},
		has: (t, k) => typeof k === "string" && (k in styleMethods || k === "cssText" || k === "length" || !k.startsWith("--") && known(kebab(k))) || k in t,
	});
	styles.set(this, s);
	return s;
}, function (v) { if (v) this.setAttribute("style", String(v)); else this.removeAttribute("style"); });
/* getComputedStyle: the style NetSurf computed for the element (lengths in px, colours as rgb()),
 * read once a turn of the event loop (a live object, as far as scripts that read it at once can
 * tell). Before the page is laid out, or for a pseudo-element, the element's own style stands for
 * it. */
const shorthands = {
	margin: ["margin-top", "margin-right", "margin-bottom", "margin-left"],
	padding: ["padding-top", "padding-right", "padding-bottom", "padding-left"],
	"border-width": ["border-top-width", "border-right-width", "border-bottom-width", "border-left-width"],
	"border-style": ["border-top-style", "border-right-style", "border-bottom-style", "border-left-style"],
	"border-color": ["border-top-color", "border-right-color", "border-bottom-color", "border-left-color"],
	overflow: ["overflow-x", "overflow-y"],
};
function computedOf(el) {
	let snap = null;
	const read = (name) => {
		if (snap === null) {
			snap = (el && el.nodeType === ELEMENT && N.computedStyle(el, name)) || false;
			queueMicrotask(() => { snap = null; });
		}
		return snap;
	};
	const value = (name) => {
		name = String(name);
		const c = read(name);
		if (!c) {
			const own = el && el.style;
			return (own ? own.getPropertyValue(name) : "") || (name === "display" ? defaultDisplay(el) : "");
		}
		if (name in c) return c[name];
		const parts = shorthands[name];
		if (parts) {
			const v = parts.map((p) => c[p]);
			if (v.every((x) => x === v[0])) return v[0];
			return name === "overflow" ? v.join(" ") : v[1] === v[3] ? (v[0] === v[2] ? `${v[0]} ${v[1]}` : `${v[0]} ${v[1]} ${v[2]}`) : v.join(" ");
		}
		if (name.startsWith("--")) return "";
		const own = el && el.style;
		return own ? own.getPropertyValue(name) : "";
	};
	const names = () => { const c = read(); return c ? Object.keys(c) : []; };
	return new Proxy({}, {
		get(t, k) {
			if (typeof k !== "string") return undefined;
			if (k === "getPropertyValue") return value;
			if (k === "getPropertyPriority") return () => "";
			if (k === "item") return (i) => names()[i] || "";
			if (k === "length") return names().length;
			if (k === "cssText") return names().map((n) => `${n}: ${value(n)};`).join(" ");
			if (k === "setProperty" || k === "removeProperty") return () => { throw new DOMException("the computed style cannot be changed", "NoModificationAllowedError"); };
			if (k >= "0" && k < ":" && /^\d+$/.test(k)) return names()[+k];
			if (k === "cssFloat") return value("float");
			return value(kebab(k));
		},
		set() { return false; },
		has: (t, k) => typeof k === "string",
	});
}
def(G, "getComputedStyle", function (el, pseudo) {
	if (pseudo) return computedOf(null);
	return computedOf(el);
});
function defaultDisplay(el) { return el && /^(SPAN|A|B|I|EM|STRONG|IMG|INPUT|BUTTON|SELECT|LABEL|CODE|SMALL|SUB|SUP)$/.test(el.nodeName) ? "inline" : "block"; }

/* outerHTML and insertAdjacent*. */
const voids = /^(area|base|br|col|embed|hr|img|input|link|meta|param|source|track|wbr)$/i;
const escText = (s) => s.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;").replace(/ /g, "&nbsp;");
const escAttr = (s) => s.replace(/&/g, "&amp;").replace(/"/g, "&quot;").replace(/ /g, "&nbsp;");
function serialise(n) {
	if (n.nodeType === TEXT) return n.parentNode && /^(SCRIPT|STYLE)$/.test(n.parentNode.nodeName) ? n.nodeValue : escText(n.nodeValue);
	if (n.nodeType === 8) return `<!--${n.nodeValue}-->`;
	if (n.nodeType !== ELEMENT) { let s = ""; for (let c = n.firstChild; c; c = c.nextSibling) s += serialise(c); return s; }
	const tag = n.nodeName.toLowerCase();
	let s = "<" + tag;
	const a = n.attributes;
	for (let i = 0; i < a.length; i++) { const at = a.item(i); s += ` ${at.name}="${escAttr(at.value)}"`; }
	s += ">";
	if (voids.test(tag)) return s;
	for (let c = n.firstChild; c; c = c.nextSibling) s += serialise(c);
	return s + `</${tag}>`;
}
getter(ElementP, "outerHTML", function () { return serialise(this); }, function (html) {
	const t = document.createElement("div"); t.innerHTML = html;
	const f = document.createDocumentFragment();
	while (t.firstChild) f.appendChild(t.firstChild);
	if (this.parentNode) this.parentNode.replaceChild(f, this);
});
function fragment(html) {
	const t = document.createElement("div"); t.innerHTML = html;
	const f = document.createDocumentFragment();
	while (t.firstChild) f.appendChild(t.firstChild);
	return f;
}
function adjacent(el, where, node) {
	switch (String(where).toLowerCase()) {
	case "beforebegin": if (el.parentNode) el.parentNode.insertBefore(node, el); break;
	case "afterbegin": el.insertBefore(node, el.firstChild); break;
	case "beforeend": el.appendChild(node); break;
	case "afterend": if (el.parentNode) el.parentNode.insertBefore(node, el.nextSibling); break;
	default: throw new SyntaxError("insertAdjacent: bad position " + where);
	}
	return node;
}
def(ElementP, "insertAdjacentHTML", function (where, html) { adjacent(this, where, fragment(html)); });
def(ElementP, "insertAdjacentElement", function (where, e) { return adjacent(this, where, e); });
def(ElementP, "insertAdjacentText", function (where, t) { adjacent(this, where, document.createTextNode(t)); });
/* (The bindings parse what is set as a whole document and take its body's children: a style, link,
 * meta or title element at the start would go to its head and be lost. Begun with <body>, they go to
 * the body, as they would in an element.) */
const nativeInnerHTML = Object.getOwnPropertyDescriptor(ElementP, "innerHTML").set;
getter(ElementP, "innerHTML", function () {
	let s = "";
	for (let c = (this.localName === "template" ? contentOf(this) : this).firstChild; c; c = c.nextSibling) s += serialise(c);
	return s;
}, function (v) {
	const t = this.localName === "template" ? contentOf(this) : null;
	if (t) while (t.firstChild) t.removeChild(t.firstChild);
	nativeInnerHTML.call(this, "<body>" + (v === null || v === undefined ? "" : String(v)));
	if (t) contentOf(this);
});
/* A template's content: a fragment holding what was parsed or set into it (moved there, out of the
 * tree, when content is first asked for; the style sheet keeps templates from being shown). */
const templateContent = new WeakMap();
function contentOf(t) {
	let f = templateContent.get(t);
	if (!f) templateContent.set(t, f = document.createDocumentFragment());
	while (t.firstChild) f.appendChild(t.firstChild);
	return f;
}
getter(HTMLElementP, "content", function () {
	if (this.localName === "template") return contentOf(this);
	const m = protoOf("HTMLMetaElement");
	return m && m.isPrototypeOf(this) ? this.getAttribute("content") || "" : undefined;
});
/* The interfaces of the two elements the bindings have no class for, a template and a slot: their prototypes are made
 * here, over HTMLElement's, and the bindings give them to those elements (elementProto), so that what a page adds to
 * HTMLSlotElement.prototype (the web components polyfill's __shady_assignedNodes) a slot has. */
for (const n of ["HTMLTemplateElement", "HTMLSlotElement"]) {
	const C = { [n]: function () { throw new TypeError("Illegal constructor"); } }[n];
	C.prototype = Object.create(HTMLElementP);
	def(C.prototype, "constructor", C);
	def(C.prototype, "toString", function () { return `[object ${n}]`; });
	def(G, n, C);
	N.elementProto(n.toUpperCase(), C.prototype);
}
/* DOMTokenList.toggle (the bindings' neither returns nor adds). */
const TokenP = protoOf("DOMTokenList");
if (TokenP) {
	def(TokenP, "toggle", function (t, force) {
		const has = this.contains(t);
		if (force === true || (force === undefined && !has)) { if (!has) this.add(t); return true; }
		if (has) this.remove(t);
		return false;
	});
	def(TokenP, "replace", function (a, b) { if (!this.contains(a)) return false; this.remove(a); this.add(b); return true; });
	def(TokenP, Symbol.iterator, function* () { for (let i = 0; i < this.length; i++) yield this.item(i); });
	def(TokenP, "forEach", function (fn, t) { for (let i = 0; i < this.length; i++) fn.call(t, this.item(i), i, this); });
	getter(TokenP, "value", function () { const a = []; for (let i = 0; i < this.length; i++) a.push(this.item(i)); return a.join(" "); });
}
/* Location: search and hash with their "?" and "#", as pages expect. */
const LocationP = protoOf("Location");
if (LocationP) {
	getter(LocationP, "search", function () { const m = /\?[^#]*/.exec(this.href); return m && m[0] !== "?" ? m[0] : ""; },
		function (v) { const u = new URL(this.href); u.search = v; this.href = u.href; });
	getter(LocationP, "hash", function () { const m = /#.*/.exec(this.href); return m && m[0] !== "#" ? m[0] : ""; },
		function (v) { const u = new URL(this.href); u.hash = v; this.href = u.href; });
	def(LocationP, "toString", function () { return this.href; });
}
getter(HTMLElementP, "innerText", function () { return this.textContent; }, function (v) { this.textContent = v; });

/* Forms. */
const FormP = protoOf("HTMLFormElement");
if (FormP) {
	getter(FormP, "elements", function () {
		const a = list([...this.querySelectorAll("input, select, textarea, button, fieldset, object, output")]);
		/* (Named access: by id or name, the elements of one name together.) */
		def(a, "namedItem", function (name) { const m = namedItem.call(this, name); if (m === null) return null; const all = this.filter((e) => e.id === name || e.getAttribute("name") === name); return all.length > 1 ? list(all) : m; });
		for (const e of a) for (const k of [e.id, e.getAttribute("name")]) if (k && !(k in a)) def(a, k, a.namedItem(k));
		return a;
	});
	def(FormP, "requestSubmit", function () { if (this.dispatchEvent(new Event("submit", { bubbles: true, cancelable: true })) && this.submit) this.submit(); });
	/* (Each invalid control told so, by an "invalid" event; true if none is.) */
	def(FormP, "checkValidity", function () { let ok = true; for (const e of this.querySelectorAll("input, select, textarea, button")) if (e.checkValidity && !e.checkValidity()) ok = false; return ok; });
	def(FormP, "reportValidity", function () { return this.checkValidity(); });
}

/* ---- the document --------------------------------------------------------- */

getter(DocumentP, "title", function () {
	const t = this.getElementsByTagName("title")[0];
	return t ? t.textContent.replace(/\s+/g, " ").trim() : "";
}, function (v) {
	let t = this.getElementsByTagName("title")[0];
	if (!t) { t = this.createElement("title"); (this.head || this.documentElement).appendChild(t); }
	t.textContent = String(v);
});
let readyState = "loading";
function setReady(s) {
	if (readyState === s) return;
	readyState = s;
	try { document.dispatchEvent(new Event("readystatechange")); } catch (e) { }
}
getter(DocumentP, "readyState", () => readyState);
/* (It goes on to the window, as every event NetSurf makes that bubbles does: nativeDispatcher.) */
document.addEventListener("DOMContentLoaded", () => setReady("interactive"), true);
getter(DocumentP, "defaultView", () => G);
getter(DocumentP, "visibilityState", () => "visible");
getter(DocumentP, "hidden", () => false);
/* document.all: every element, by number, id or name; and, as the standard has it, an object that is undefined to
 * typeof and false to if, but not === undefined (libraries ask "value || value === document.all": with no
 * document.all every undefined value they set was taken for it). */
const allOf = new WeakMap();
getter(DocumentP, "all", function () {
	let a = allOf.get(this);
	if (a) return a.all;
	const doc = this, every = () => doc.getElementsByTagName("*");
	const at = (k) => {
		if (k === undefined) return null;
		k = String(k);
		if (/^\d+$/.test(k)) return every()[k] || null;
		return doc.getElementById(k) || Array.prototype.find.call(every(), (e) => e.getAttribute("name") === k &&
			/^(a|button|embed|form|frame|frameset|iframe|img|input|map|meta|object|select|textarea)$/.test(e.localName)) || null;
	};
	const all = N.htmldda(new Proxy(function () { }, {
		get(t, k) {
			if (k === "length") return every().length;
			if (k === "item" || k === "namedItem") return at;
			if (k === Symbol.iterator) return function* () { yield* Array.from(every()); };
			if (k === Symbol.toStringTag) return "HTMLAllCollection";
			return typeof k === "string" ? at(k) || undefined : undefined;
		},
		has(t, k) { return k === "length" || (typeof k === "string" && at(k) !== null) || Reflect.has(t, k); },
		apply(t, self, args) { return at(args[0]); },
	}));
	allOf.set(this, { all });
	return all;
});
getter(DocumentP, "compatMode", () => "CSS1Compat");
getter(DocumentP, "characterSet", () => "UTF-8");
getter(DocumentP, "charset", () => "UTF-8");
getter(DocumentP, "URL", function () { return G.location.href.replace(/^(about:srcdoc)\/\d+$/, "$1"); });
getter(DocumentP, "documentURI", function () { return G.location.href.replace(/^(about:srcdoc)\/\d+$/, "$1"); });
getter(DocumentP, "baseURI", function () { const b = this.querySelector("base[href]"); return b ? new URL(b.getAttribute("href"), G.location.href).href : G.location.href; });
getter(DocumentP, "referrer", () => "");
getter(DocumentP, "domain", function () { return G.location.hostname; }, function () { });
/* (The classic script running, as NetSurf says; null in a module, a handler or a timer.) */
getter(DocumentP, "currentScript", function () { return N.currentScript(); });
getter(DocumentP, "scrollingElement", function () { return this.documentElement; });
getter(DocumentP, "forms", function () { return list([...this.querySelectorAll("form")]); });
getter(DocumentP, "images", function () { return list([...this.querySelectorAll("img")]); });
getter(DocumentP, "links", function () { return list([...this.querySelectorAll("a[href], area[href]")]); });
getter(DocumentP, "scripts", function () { return list([...this.querySelectorAll("script")]); });
def(DocumentP, "hasFocus", () => true);
/* (Nothing found is null, not undefined.) */
for (const [P, names] of [[NodeP, ["parentNode", "parentElement", "firstChild", "lastChild", "nextSibling", "previousSibling", "nodeValue"]],
	[ElementP, ["nextElementSibling", "previousElementSibling"]], [ElementP, ["getAttribute"]]]) {
	for (const n of names) {
		const d = Object.getOwnPropertyDescriptor(P, n);
		if (!d) continue;
		if (d.get) getter(P, n, function () { const v = d.get.call(this); return v === undefined ? null : v; }, d.set);
		else if (typeof d.value === "function") { const f = d.value; def(P, n, function (...a) { const v = f.apply(this, a); return v === undefined ? null : v; }); }
	}
}
const nativeById = DocumentP.getElementById;
def(DocumentP, "getElementById", function (id) { return nativeById.call(this, String(id)) || null; });
def(DocumentP, "getElementsByName", function (n) { return list([...this.querySelectorAll(`[name="${String(n).replace(/"/g, '\\"')}"]`)]); });
/* (A comment node: the bindings make none but by parsing.) */
def(DocumentP, "createComment", function (data) {
	const t = nativeCreate.call(this, "div");
	nativeInnerHTML.call(t, "<body><!---->");
	const c = t.firstChild;
	t.removeChild(c);
	c.nodeValue = data === undefined ? "" : String(data);
	const P = Object.getPrototypeOf(c);
	if (!("data" in P)) getter(P, "data", function () { return this.nodeValue; }, function (v) { this.nodeValue = String(v); });
	return c;
});
/* importNode: a copy made in this document; adoptNode: the node itself, moved into it (libdom's, ossys_native.c). */
const notDocument = (n) => { if (n && n.nodeType === 9) throw new DOMException("a document cannot be adopted or imported", "NotSupportedError"); };
def(DocumentP, "importNode", function (n, deep) {
	notDocument(n);
	const c = N.adopt("import", this, n, !!deep);
	if (c && c.nodeType === FRAGMENT && Object.getPrototypeOf(c) !== FragmentP) Object.setPrototypeOf(c, FragmentP);
	/* (as a copy is: a custom element's is upgraded at once) */
	if (c && ceDefs.size) {
		if (c.nodeType === ELEMENT) { const d = ceLookup(c); if (d) ceUpgrade(c, d, false); }
		if (deep) walk(c, (e) => { const d = ceLookup(e); if (d) ceUpgrade(e, d, false); });
	}
	return c;
});
def(DocumentP, "adoptNode", function (n) { notDocument(n); return N.adopt("adopt", this, n); });
def(DocumentP, "createRange", function () { return { setStart() { }, setEnd() { }, selectNodeContents() { }, collapse() { }, getBoundingClientRect: ElementP.getBoundingClientRect, createContextualFragment: fragment }; });
/* TreeWalker and NodeIterator (what to show by node type, a filter), over the tree as it is. */
const NodeFilter = { FILTER_ACCEPT: 1, FILTER_REJECT: 2, FILTER_SKIP: 3, SHOW_ALL: 0xFFFFFFFF, SHOW_ELEMENT: 1, SHOW_ATTRIBUTE: 2, SHOW_TEXT: 4,
	SHOW_CDATA_SECTION: 8, SHOW_PROCESSING_INSTRUCTION: 64, SHOW_COMMENT: 128, SHOW_DOCUMENT: 256, SHOW_DOCUMENT_TYPE: 512, SHOW_DOCUMENT_FRAGMENT: 1024 };
def(G, "NodeFilter", NodeFilter);
function filterNode(w, n) {
	if (!(w.whatToShow & (1 << (n.nodeType - 1)))) return 3;
	const f = w.filter;
	if (!f) return 1;
	return +(typeof f === "function" ? f.call(null, n) : f.acceptNode(n)) || 1;
}
class TreeWalker {
	constructor(root, whatToShow, filter) {
		def(this, "root", root);
		def(this, "whatToShow", whatToShow === undefined ? 0xFFFFFFFF : whatToShow >>> 0);
		def(this, "filter", filter || null);
		this.currentNode = root;
	}
	parentNode() {
		for (let n = this.currentNode; n && n !== this.root;) {
			n = n.parentNode;
			if (n && filterNode(this, n) === 1) return (this.currentNode = n);
		}
		return null;
	}
	_child(first) {
		let n = first ? this.currentNode.firstChild : this.currentNode.lastChild;
		while (n) {
			const r = filterNode(this, n);
			if (r === 1) return (this.currentNode = n);
			if (r === 3) { const c = first ? n.firstChild : n.lastChild; if (c) { n = c; continue; } }
			for (;;) {
				const s = first ? n.nextSibling : n.previousSibling;
				if (s) { n = s; break; }
				const p = n.parentNode;
				if (!p || p === this.root || p === this.currentNode) return null;
				n = p;
			}
		}
		return null;
	}
	firstChild() { return this._child(true); }
	lastChild() { return this._child(false); }
	_sibling(next) {
		let n = this.currentNode;
		if (n === this.root) return null;
		for (;;) {
			let s = next ? n.nextSibling : n.previousSibling;
			while (s) {
				n = s;
				const r = filterNode(this, n);
				if (r === 1) return (this.currentNode = n);
				s = next ? n.firstChild : n.lastChild;
				if (r === 2 || !s) s = next ? n.nextSibling : n.previousSibling;
			}
			n = n.parentNode;
			if (!n || n === this.root || filterNode(this, n) === 1) return null;
		}
	}
	nextSibling() { return this._sibling(true); }
	previousSibling() { return this._sibling(false); }
	nextNode() {
		let n = this.currentNode, r = 1;
		for (;;) {
			while (r !== 2 && n.firstChild) {
				n = n.firstChild;
				r = filterNode(this, n);
				if (r === 1) return (this.currentNode = n);
			}
			let s = null;
			for (let t = n; t && t !== this.root; t = t.parentNode) { s = t.nextSibling; if (s) break; }
			if (!s) return null;
			n = s;
			r = filterNode(this, n);
			if (r === 1) return (this.currentNode = n);
		}
	}
	previousNode() {
		let n = this.currentNode;
		while (n !== this.root) {
			let s = n.previousSibling;
			while (s) {
				n = s;
				let r = filterNode(this, n);
				while (r !== 2 && n.lastChild) { n = n.lastChild; r = filterNode(this, n); }
				if (r === 1) return (this.currentNode = n);
				s = n.previousSibling;
			}
			if (n === this.root || !n.parentNode) return null;
			n = n.parentNode;
			if (filterNode(this, n) === 1) return (this.currentNode = n);
		}
		return null;
	}
}
def(G, "TreeWalker", TreeWalker);
def(DocumentP, "createTreeWalker", function (root, whatToShow, filter) { return new TreeWalker(root, whatToShow, filter); });
def(DocumentP, "createNodeIterator", function (root, whatToShow, filter) {
	const w = new TreeWalker(root, whatToShow, filter);
	let at = null;
	return {
		root, whatToShow: w.whatToShow, filter: w.filter, get referenceNode() { return at || root; },
		nextNode() {
			if (at === null) { at = root; if (filterNode(w, root) === 1) return root; }
			w.currentNode = at;
			const n = w.nextNode();
			if (n) at = n;
			return n;
		},
		previousNode() { if (at === null || at === root) return null; w.currentNode = at; const n = w.previousNode(); at = n || root; return n; },
		detach() { },
	};
});
def(DocumentP, "elementFromPoint", function (x, y) { const v = view(); return N.elementAt(x + v[2], y + v[3]); });
if (!DocumentP.getElementsByClassName) def(DocumentP, "getElementsByClassName", ElementP.getElementsByClassName);
if (!G.DOMParser || !G.DOMParser.prototype || G.DOMParser.length === 0 || true) {
	def(G, "DOMParser", class DOMParser {
		parseFromString(text, type) {
			const d = document.implementation.createHTMLDocument("");
			const t = d.createElement("div");
			t.innerHTML = String(text);
			const body = d.body || d.documentElement;
			while (t.firstChild) body.appendChild(t.firstChild);
			return d;
		}
	});
}
def(G, "XMLSerializer", class XMLSerializer { serializeToString(n) { return serialise(n); } });

/* ---- the window ------------------------------------------------------------ */

const t0 = N.now();
const perf = {
	now: () => N.now() - t0, timeOrigin: Date.now() - (N.now() - t0),
	mark() { }, measure() { }, getEntriesByType: () => [], getEntriesByName: () => [], getEntries: () => [], clearMarks() { }, clearMeasures() { },
	timing: { navigationStart: Date.now() - (N.now() - t0) },
};
def(G, "performance", perf);
/* Timers: the bindings' want a function and a number. */
for (const name of ["setTimeout", "setInterval"]) {
	const native = G[name];
	def(G, name, function (fn, ms, ...args) {
		if (typeof fn !== "function") { const code = String(fn); fn = () => (0, eval)(code); }
		ms = Number(ms) || 0;
		return native.call(G, fn, ms < 0 ? 0 : ms, ...args);
	});
}
for (const name of ["clearTimeout", "clearInterval"]) {
	const native = G[name];
	def(G, name, function (id) { if (typeof id === "number" && id >= 0) native.call(G, id); });
}
def(G, "queueMicrotask", function (fn) { Promise.resolve().then(fn).catch(reportError); });
let frame = 0;
const frames = new Map();
def(G, "requestAnimationFrame", function (fn) {
	const id = ++frame;
	frames.set(id, setTimeout(() => { frames.delete(id); fn(perf.now()); }, 16));
	return id;
});
def(G, "cancelAnimationFrame", function (id) { const t = frames.get(id); if (t !== undefined) { clearTimeout(t); frames.delete(id); } });
def(G, "requestIdleCallback", function (fn) { return setTimeout(() => fn({ didTimeout: false, timeRemaining: () => 10 }), 1); });
def(G, "cancelIdleCallback", function (id) { clearTimeout(id); });
/* matchMedia: the query list read and matched by libcss as the page's @media rules are (the window's size,
 * prefers-color-scheme, prefers-reduced-motion, the desktop's setting; a feature it does not know does not match). A list with a listener (or onchange) hears "change" when the motion setting
 * changes (N.mediaChanged, from NetSurf). */
function mediaMatches(q) { return N.css("media", q); }
eventClass("MediaQueryListEvent", ["media", "matches"], { media: "", matches: false });
const mediaWatched = new Set();
class MediaQueryList extends Target {
	constructor(q) { super(); def(this, "_q", q); def(this, "_was", false); def(this, "_on", null); }
	get media() { return this._q; }
	get matches() { return mediaMatches(this._q); }
	get onchange() { return this._on; }
	set onchange(fn) { this._on = typeof fn === "function" ? fn : null; this._watch(); }
	addEventListener(type, fn, o) { super.addEventListener(type, fn, o); this._watch(); }
	addListener(fn) { this.addEventListener("change", fn); }
	removeListener(fn) { this.removeEventListener("change", fn); }
	_watch() { if (!mediaWatched.has(this)) { this._was = this.matches; mediaWatched.add(this); } }
}
def(G, "MediaQueryList", MediaQueryList);
def(G, "matchMedia", function (q) { return new MediaQueryList(String(q)); });
def(N, "mediaChanged", function () {
	for (const l of [...mediaWatched]) {
		const now = l.matches;
		if (now === l._was) continue;
		l._was = now;
		l.dispatchEvent(new G.MediaQueryListEvent("change", { media: l._q, matches: now }));
	}
});
/* The viewport, as NetSurf's window has it. */
for (const [k, i] of [["innerWidth", 0], ["innerHeight", 1], ["outerWidth", 0], ["outerHeight", 1], ["scrollX", 2], ["scrollY", 3], ["pageXOffset", 2], ["pageYOffset", 3]])
	Object.defineProperty(G, k, { get: () => (i < 2 ? windowSize() : view())[i], set: () => { }, configurable: true, enumerable: true });
for (const [k, v] of Object.entries({ devicePixelRatio: 1, screenX: 0, screenY: 0, screenLeft: 0, screenTop: 0 }))
	if (!(k in G)) def(G, k, v);
if (!("screen" in G)) {
	const screen = { colorDepth: 24, pixelDepth: 24, orientation: { type: "landscape-primary", angle: 0 } };
	for (const [k, i] of [["width", 0], ["height", 1], ["availWidth", 0], ["availHeight", 1]]) Object.defineProperty(screen, k, { get: () => windowSize()[i], enumerable: true });
	def(G, "screen", screen);
}
for (const k of ["focus", "blur", "print"]) if (!(k in G)) def(G, k, function () { });
if (!(G.self === G)) def(G, "self", G);

/* The windows of frames and iframes (ossys_native.c's "the windows of frames"): a window of this page's
 * origin is itself, its document and scripts open to this page's, as in browsers; one of another origin a
 * stand-in that can only be posted messages, be sent elsewhere and say who its relatives are (anything
 * else is a SecurityError). Messages are copied as JSON. */
const remotes = new Map();
function windowOf(v) { return typeof v === "number" ? remoteWindow(v) : v || null; }
function crossOrigin(what) { return new DOMException(`Blocked a frame with origin "${G.location.origin}" from accessing a cross-origin frame (${String(what)}).`, "SecurityError"); }
function cloneOut(data) {
	try { return data === undefined ? undefined : JSON.stringify(data); }
	catch (e) { throw new DOMException("The message could not be cloned.", "DataCloneError"); }
}
function targetOf(o) { const t = o !== null && typeof o === "object" ? o.targetOrigin : o; return t === undefined ? "/" : String(t); }
function remoteWindow(h) {
	let w = remotes.get(h);
	if (w) return w;
	const loc = Object.freeze(Object.create(null, {
		href: { set(u) { N.navigateWindow(h, String(u)); }, get() { throw crossOrigin("location.href"); } },
		replace: { value(u) { N.navigateWindow(h, String(u)); } },
		assign: { value(u) { N.navigateWindow(h, String(u)); } },
	}));
	const own = {
		postMessage(data, o) { N.postMessage(h, cloneOut(data), targetOf(o)); },
		close() { }, focus() { }, blur() { },
	};
	const names = ["window", "self", "frames", "parent", "top", "length", "closed", "location", "opener", ...Object.keys(own)];
	w = new Proxy(Object.create(null), {
		get(t, k) {
			if (typeof k === "symbol") return k === Symbol.toStringTag ? "Window" : undefined;
			if (k === "then") return undefined;
			if (/^(0|[1-9]\d*)$/.test(k)) { const l = N.frameList(h); return l[+k] ? windowOf(l[+k][1]) : undefined; }
			switch (k) {
			case "window": case "self": case "frames": return w;
			case "parent": return windowOf(N.relative(0, h)) || w;
			case "top": return windowOf(N.relative(1, h)) || w;
			case "length": return N.frameList(h).length;
			case "closed": return !N.windowAlive(h);
			case "location": return loc;
			case "opener": return null;
			}
			if (Object.prototype.hasOwnProperty.call(own, k)) return own[k];
			throw crossOrigin(k);
		},
		set(t, k, v) { if (k === "location") { N.navigateWindow(h, String(v)); return true; } throw crossOrigin(k); },
		has(t, k) { return names.includes(k); },
		ownKeys() { return []; },
		getOwnPropertyDescriptor() { return undefined; },
		defineProperty(t, k) { throw crossOrigin(k); },
		deleteProperty(t, k) { throw crossOrigin(k); },
		getPrototypeOf() { return null; },
		setPrototypeOf() { return false; },
	});
	remotes.set(h, w);
	return w;
}
/* This page's frames, in document order. */
function frameWindows() {
	const l = N.frameList();
	l.sort((a, b) => (a[0] && b[0] && a[0] !== b[0] ? (a[0].compareDocumentPosition(b[0]) & 4 ? -1 : 1) : 0));
	return l;
}
getter(G, "parent", () => windowOf(N.relative(0)) || G, () => { });
getter(G, "top", () => windowOf(N.relative(1)) || G, () => { });
getter(G, "frameElement", () => N.frameElement());
getter(G, "length", () => N.frameList().length, () => { });
getter(G, "opener", () => null, () => { });
/* (window.frames is the window itself in browsers; here a view of it that also answers frames[i] and
 * frames[name].) */
const framesView = new Proxy(G, {
	get(t, k) {
		if (typeof k === "string") {
			if (/^(0|[1-9]\d*)$/.test(k)) { const l = frameWindows(); return l[+k] ? windowOf(l[+k][1]) : undefined; }
			if (k === "length") return N.frameList().length;
			if (!(k in G)) { const f = frameWindows().find((x) => x[0] && x[0].getAttribute("name") === k); if (f) return windowOf(f[1]); }
		}
		const v = Reflect.get(G, k);
		return typeof v === "function" && /^(postMessage|addEventListener|removeEventListener|dispatchEvent|setTimeout|clearTimeout|setInterval|clearInterval)$/.test(k) ? v.bind(G) : v;
	},
	has(t, k) { return (typeof k === "string" && /^(0|[1-9]\d*)$/.test(k)) ? +k < N.frameList().length : k in G; },
});
getter(G, "frames", () => framesView, () => { });
/* (window[i] is the i-th frame's window, as frames[i]: the global object cannot be a view, so the first 64
 * indices are accessors on it, not enumerated; past the frames they give undefined.) */
for (let i = 0; i < 64; i++) Object.defineProperty(G, i, { get() { const l = frameWindows(); return l[i] ? windowOf(l[i][1]) : undefined; }, set() { }, configurable: true, enumerable: false });
def(G, "postMessage", function postMessage(data, o) { N.postMessage(null, cloneOut(data), targetOf(o)); });
/* (What ossys_native.c calls when a message comes: a MessageEvent at the window, its source the sender's
 * window as this page may see it.) */
def(N, "receiveMessage", function (json, origin, from) {
	let data;
	try { data = json === undefined ? undefined : JSON.parse(json); } catch (e) { data = null; }
	const source = from === null || from === undefined ? null : windowOf(N.windowFor(from));
	dispatch(G, new MessageEvent("message", { data, origin, source, ports: [] }));
});
/* (A frame NetSurf has no window for yet, or never will, as an iframe made by a script has none until
 * the layout comes: the window it has in a browser as it goes into the tree, the initial about:blank,
 * of this origin. See frameRealm below.) */
for (const P of [protoOf("HTMLIFrameElement"), protoOf("HTMLFrameElement")]) if (P) {
	Object.defineProperty(P, "contentWindow", { get() { return contentWindowOf(this); }, configurable: true, enumerable: true });
	Object.defineProperty(P, "contentDocument", { get() { const w = contentWindowOf(this); return w === null ? null : typeof w === "object" && w !== null && !isRemote(w) ? w.document : null; }, configurable: true, enumerable: true });
}
def(G, "isSecureContext", /^(https:|file:|https?:\/\/(localhost|127\.0\.0\.1)[:/])/.test(G.location.href));
/* (A document of no address, about:blank or about:srcdoc, has its parent's origin.) */
def(G, "origin", (() => { if (!/^about:/.test(G.location.href)) return G.location.origin; try { return G.parent !== G ? G.parent.origin : "null"; } catch (e) { return "null"; } })());
def(G, "structuredClone", (v) => (v === undefined ? undefined : JSON.parse(JSON.stringify(v))));
def(G, "reportError", reportError);
const nav = G.navigator;
for (const [k, v] of Object.entries({ language: "en-GB", languages: ["en-GB", "en"], onLine: true, maxTouchPoints: 0, hardwareConcurrency: 1, webdriver: false, doNotTrack: null, cookieEnabled: true }))
	try { if (!(k in nav)) Object.defineProperty(nav, k, { value: v, configurable: true }); } catch (e) { }
/* (navigator.sendBeacon: a POST of the data through the page's own fetch, sent with the cookies and never
 * read; no-cors unless a Blob's type is not one a form may send, as browsers have it. False for more than
 * 64 KiB; a URL that cannot be parsed, or not http(s), is a TypeError.) */
try {
	def(nav, "sendBeacon", function sendBeacon(url, data) {
		if (arguments.length < 1) throw new TypeError("sendBeacon: 1 argument required");
		const u = new URL(String(url), G.document.baseURI || G.location.href);
		if (!/^https?:$/.test(u.protocol)) throw new TypeError("sendBeacon: the URL must be http or https");
		let size = 0, cors = false;
		if (data === undefined || data === null) data = null;
		else if (typeof data === "string" || typeof data !== "object") { data = String(data); size = new TextEncoder().encode(data).length; }
		else if (typeof Blob === "function" && data instanceof Blob) { size = data.size; cors = data.type !== "" && !/^(application\/x-www-form-urlencoded|multipart\/form-data|text\/plain)(;|$)/i.test(data.type); }
		else if (data instanceof ArrayBuffer || ArrayBuffer.isView(data)) size = data.byteLength;
		else if (typeof URLSearchParams === "function" && data instanceof URLSearchParams) size = String(data).length;
		if (size > 65536) return false;
		try { G.fetch(u.href, { method: "POST", body: data, mode: cors ? "cors" : "no-cors", credentials: "include", keepalive: true, cache: "no-store" }).catch(() => { }); }
		catch (e) { return false; }
		return true;
	});
} catch (e) { }
try { if (!("clipboard" in nav)) def(nav, "clipboard", { writeText: () => Promise.resolve(), readText: () => Promise.resolve("") }); } catch (e) { }

/* Base64. */
const B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
def(G, "btoa", function (s) {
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
def(G, "atob", function (s) {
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
def(G, "TextEncoder", class TextEncoder { get encoding() { return "utf-8"; } encode(s) { return new Uint8Array(N.encode(String(s ?? ""))); } });
/* (decode(bytes, { stream: true }) keeps a character cut at the end of one piece for the next, as
 * readers of a stream decode it; a byte order mark at the start is dropped unless ignoreBOM.) */
const bytesOf = (b) => (b instanceof ArrayBuffer ? new Uint8Array(b) : ArrayBuffer.isView(b) ? new Uint8Array(b.buffer, b.byteOffset, b.byteLength) : new Uint8Array(0));
def(G, "TextDecoder", class TextDecoder {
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
		let t = bytes.length ? N.decode(bytes.slice().buffer) : "";
		if (!this._on && !this.ignoreBOM && t.charCodeAt(0) === 0xfeff) t = t.slice(1);
		this._on = stream && (this._on || t.length > 0);
		return t;
	}
});

/* Observers: none of their events happen in NetSurf, save that everything is in view. */
/* crypto: random values from the system (/dev/urandom); no SubtleCrypto. */
def(G, "crypto", {
	getRandomValues(a) {
		if (!ArrayBuffer.isView(a)) throw new TypeError("getRandomValues: a typed array is required");
		if (a.byteLength > 65536) throw new DOMException("getRandomValues: more than 65536 bytes", "QuotaExceededError");
		new Uint8Array(a.buffer, a.byteOffset, a.byteLength).set(new Uint8Array(N.random(a.byteLength)));
		return a;
	},
	randomUUID() {
		const b = new Uint8Array(N.random(16));
		b[6] = (b[6] & 15) | 64; b[8] = (b[8] & 63) | 128;
		const h = [...b].map((x) => x.toString(16).padStart(2, "0")).join("");
		return `${h.slice(0, 8)}-${h.slice(8, 12)}-${h.slice(12, 16)}-${h.slice(16, 20)}-${h.slice(20)}`;
	},
});
def(G, "PerformanceObserver", class PerformanceObserver { constructor(cb) { } observe() { } disconnect() { } takeRecords() { return []; } static get supportedEntryTypes() { return []; } });
def(G, "Image", function Image(w, h) { const i = document.createElement("img"); if (w !== undefined) i.setAttribute("width", w); if (h !== undefined) i.setAttribute("height", h); return i; });
def(G, "Option", function Option(text, value, ds, s) { const o = document.createElement("option"); if (text !== undefined) o.textContent = text; if (value !== undefined) o.setAttribute("value", value); if (s) o.setAttribute("selected", ""); return o; });
def(G, "MutationObserver", class MutationObserver { constructor(cb) { this.cb = cb; } observe() { } disconnect() { } takeRecords() { return []; } });
/* MessageChannel (React's scheduler, and others, post to themselves through one), MessagePort and
 * BroadcastChannel within the page: messages are delivered as tasks, as structured clones. (The
 * bindings' own constructors of these cannot be called.) */
class MessagePort extends Target {
	constructor() { super(); def(this, "_other", null); def(this, "_open", false); def(this, "_queue", []); def(this, "_closed", false); this.onmessage = null; this.onmessageerror = null; }
	postMessage(data) {
		const to = this._other;
		if (!to || to._closed || this._closed) return;
		const copy = structuredClone(data);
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
def(G, "BroadcastChannel", class BroadcastChannel extends Target {
	constructor(name) { super(); this.name = String(name); this.onmessage = null; this.onmessageerror = null; let s = channels.get(this.name); if (!s) channels.set(this.name, s = new Set()); s.add(this); }
	postMessage(data) {
		const copy = structuredClone(data);
		for (const c of channels.get(this.name) || []) if (c !== this) setTimeout(() => c.dispatchEvent(new MessageEvent("message", { data: copy })), 0);
	}
	close() { const s = channels.get(this.name); if (s) s.delete(this); }
});
/* ---- shadow trees -------------------------------------------------------------- */

/* attachShadow gives an element a shadow root: a node of NetSurf's own kind (an element named
 * ossys-shadow-root, never in the document, its prototype ShadowRoot's), which NetSurf shows in
 * place of the host's children, a slot showing the children assigned to it (or its own, when none
 * are). Its nodes' style comes from the style sheets in it and from what they inherit, not from the
 * document's. Events in it go on through the host (not retargeted). */
const ShadowRootP = Object.create(FragmentP);
getter(ShadowRootP, "nodeType", () => FRAGMENT);
getter(ShadowRootP, "nodeName", () => "#document-fragment");
getter(ShadowRootP, "host", function () { return shadowHost.get(this) || null; });
getter(ShadowRootP, "mode", function () { return shadowMode.get(this); });
getter(ShadowRootP, "delegatesFocus", () => false);
getter(ShadowRootP, "clonable", () => false);
getter(ShadowRootP, "serializable", () => false);
getter(ShadowRootP, "slotAssignment", () => "named");
getter(ShadowRootP, "activeElement", () => null);
getter(ShadowRootP, "innerHTML", function () { let s = ""; for (let c = this.firstChild; c; c = c.nextSibling) s += serialise(c); return s; },
	function (v) { Object.getOwnPropertyDescriptor(ElementP, "innerHTML").set.call(this, v); });
for (const k of ["children", "childElementCount", "firstElementChild", "lastElementChild", "querySelector", "querySelectorAll", "getElementsByClassName", "append", "prepend", "replaceChildren"]) {
	const d = Object.getOwnPropertyDescriptor(FragmentP, k) || Object.getOwnPropertyDescriptor(ElementP, k);
	if (d) Object.defineProperty(ShadowRootP, k, d);
}
def(ShadowRootP, "getElementById", function (id) { let r = null; walk(this, (e) => (e.getAttribute("id") === String(id) ? ((r = e), true) : false)); return r; });
def(ShadowRootP, "getElementsByTagName", function (t) { t = String(t).toLowerCase(); const r = []; walk(this, (e) => { if (t === "*" || e.localName === t) r.push(e); }); return list(r); });
def(ShadowRootP, "toString", () => "[object ShadowRoot]");
def(ShadowRootP, Symbol.toStringTag, "ShadowRoot");
const ShadowRoot = function ShadowRoot() { throw new TypeError("Illegal constructor"); };
ShadowRoot.prototype = ShadowRootP;
def(ShadowRootP, "constructor", ShadowRoot);
def(G, "ShadowRoot", ShadowRoot);
const shadowHosts = /^(article|aside|blockquote|body|div|footer|h[1-6]|header|main|nav|p|section|span)$/;
def(ElementP, "attachShadow", function (init) {
	const mode = init && init.mode;
	if (mode !== "open" && mode !== "closed") throw new TypeError("attachShadow: the mode must be open or closed");
	const n = this.localName;
	if (!(validCustomName(n) || shadowHosts.test(n))) throw new DOMException(`<${n}> cannot have a shadow root`, "NotSupportedError");
	if (shadowOf.has(this)) throw new DOMException("the element has a shadow root already", "NotSupportedError");
	const r = nativeCreate.call(document, "ossys-shadow-root");
	Object.setPrototypeOf(r, ShadowRootP);
	shadowOf.set(this, r);
	shadowHost.set(r, this);
	shadowMode.set(r, mode);
	shadowRoots.add(r);
	N.shadowAttach(this, r);
	return r;
});
getter(ElementP, "shadowRoot", function () { const r = shadowOf.get(this); return r && shadowMode.get(r) === "open" ? r : null; });
/* Slots: which of the host's children a slot shows (an element by its slot attribute, text in the
 * slot without a name; the first slot of a name in the tree takes them). */
function slotsOf(root) { const r = []; walk(root, (e) => { if (e.localName === "slot") r.push(e); }); return r; }
function slotFor(n) {
	const host = n.parentNode, root = host && shadowOf.get(host);
	if (!root) return null;
	const want = n.nodeType === ELEMENT ? n.getAttribute("slot") || "" : n.nodeType === TEXT ? "" : null;
	if (want === null) return null;
	return slotsOf(root).find((s) => (s.getAttribute("name") || "") === want) || null;
}
function assigned(slot) {
	let root = slot;
	while (root.parentNode) root = root.parentNode;
	const host = shadowHost.get(root);
	if (!host) return [];
	const r = [];
	for (let c = host.firstChild; c; c = c.nextSibling) if (slotFor(c) === slot) r.push(c);
	return r;
}
function flatAssigned(slot, flatten) {
	let r = assigned(slot);
	if (!flatten) return r;
	if (!r.length) { r = []; for (let c = slot.firstChild; c; c = c.nextSibling) r.push(c); }
	return r.flatMap((n) => (n.nodeType === ELEMENT && n.localName === "slot" && shadowHost.has(n.getRootNode()) ? flatAssigned(n, true) : [n]));
}
def(HTMLElementP, "assignedNodes", function (o) { return this.localName === "slot" ? flatAssigned(this, !!(o && o.flatten)) : []; });
def(HTMLElementP, "assignedElements", function (o) { return this.localName === "slot" ? flatAssigned(this, !!(o && o.flatten)).filter((n) => n.nodeType === ELEMENT) : []; });
for (const P of [ElementP, protoOf("Text")].filter(Boolean)) getter(P, "assignedSlot", function () { const s = slotFor(this); return s && shadowMode.get(s.getRootNode()) === "open" ? s : null; });
getter(ElementP, "slot", function () { return this.getAttribute("slot") || ""; }, function (v) { this.setAttribute("slot", String(v)); });

/* Constructors the bindings lack: new DocumentFragment(), new Text(), new Comment() (and classes that
 * extend them: super() gives the node, with the subclass's prototype). */
for (const [n, make] of [["DocumentFragment", () => document.createDocumentFragment()], ["Text", (d) => document.createTextNode(d === undefined ? "" : String(d))],
	["Comment", (d) => document.createComment(d)]]) {
	const P = protoOf(n);
	const C = function (data) {
		if (!new.target) throw new TypeError(`Failed to construct '${n}': please use the 'new' operator`);
		const node = make(data);
		if (new.target.prototype !== Object.getPrototypeOf(node)) Object.setPrototypeOf(node, new.target.prototype);
		return node;
	};
	Object.defineProperty(C, "name", { value: n });
	/* (Nothing is made while this file runs: a node parsed now would have NetSurf make the page's
	 * script context again, before this one is done.) */
	C.prototype = n === "DocumentFragment" ? FragmentP : P || NodeP;
	if (C.prototype !== NodeP) def(C.prototype, "constructor", C);
	def(G, n, C);
}
/* data: a text node's or comment's text. */
for (const P of [protoOf("CharacterData"), protoOf("Text"), protoOf("Comment")].filter(Boolean))
	if (!Object.getOwnPropertyDescriptor(P, "data")) getter(P, "data", function () { return this.nodeValue; }, function (v) { this.nodeValue = String(v); });

/* Constructable style sheets: their text, as rules; shadowRoot.adoptedStyleSheets styling its tree
 * (html/shadow.c), the document's as a style element of that text. (Every rule is taken: none is
 * checked.) */
const sheetText = (sh) => sh.cssRules.map((r) => r.cssText).join("\n");
const adopters = new Map(); /* sheet -> Set(root) */
class CSSStyleSheet {
	constructor(o) {
		def(this, "cssRules", []);
		def(this, "_media", (o && o.media) || "");
		this.disabled = !!(o && o.disabled);
	}
	get rules() { return this.cssRules; }
	get ownerRule() { return null; }
	get ownerNode() { return null; }
	get href() { return null; }
	get type() { return "text/css"; }
	get media() { return { mediaText: this._media, length: this._media ? 1 : 0 }; }
	insertRule(rule, index) {
		index = index === undefined ? 0 : index >>> 0;
		if (index > this.cssRules.length) throw new DOMException("insertRule: index out of range", "IndexSizeError");
		this.cssRules.splice(index, 0, { cssText: String(rule), type: 1 });
		readopt(this);
		return index;
	}
	deleteRule(index) { this.cssRules.splice(index >>> 0, 1); readopt(this); }
	addRule(sel, style, index) { return this.insertRule(`${sel} { ${style} }`, index === undefined ? this.cssRules.length : index); }
	removeRule(index) { this.deleteRule(index || 0); }
	replaceSync(text) {
		this.cssRules.length = 0;
		let depth = 0, start = 0;
		const t = String(text);
		for (let i = 0; i < t.length; i++) {
			if (t[i] === "{") depth++;
			else if (t[i] === "}" && --depth === 0) { this.cssRules.push({ cssText: t.slice(start, i + 1).trim(), type: 1 }); start = i + 1; }
		}
		if (t.slice(start).trim()) this.cssRules.push({ cssText: t.slice(start).trim(), type: 1 });
		readopt(this);
	}
	replace(text) { try { this.replaceSync(text); return Promise.resolve(this); } catch (e) { return Promise.reject(e); } }
}
def(G, "CSSStyleSheet", CSSStyleSheet);
const adoptedOf = new WeakMap(); /* root -> { sheets, style } */
function readopt(sheet) { for (const r of adopters.get(sheet) || []) adoptInto(r, adoptedOf.get(r).sheets); }
function adoptInto(root, sheets) {
	let a = adoptedOf.get(root);
	if (!a) adoptedOf.set(root, a = { sheets: [], style: null });
	for (const sh of a.sheets) { const s = adopters.get(sh); if (s) s.delete(root); }
	a.sheets = [...sheets];
	for (const sh of a.sheets) { let s = adopters.get(sh); if (!s) adopters.set(sh, s = new Set()); s.add(root); }
	const text = a.sheets.filter((sh) => !sh.disabled).map(sheetText).join("\n");
	/* (A shadow root's are kept by NetSurf beside its style elements, out of its children.) */
	if (root.nodeType !== DOCUMENT) { N.shadowAdopted(root, text); return; }
	if (!a.style) {
		a.style = nativeCreate.call(document, "style");
		a.style.setAttribute("data-ossys-adopted", "");
	}
	a.style.textContent = text;
	const parent = root.nodeType === DOCUMENT ? root.head || root.documentElement : root;
	if (a.style.parentNode !== parent) parent.appendChild(a.style);
}
for (const P of [ShadowRootP, DocumentP])
	getter(P, "adoptedStyleSheets", function () { const a = adoptedOf.get(this); return a ? a.sheets.slice() : []; },
		function (v) { if (!v || typeof v[Symbol.iterator] !== "function") throw new TypeError("adoptedStyleSheets: not a list"); adoptInto(this, v); });

/* ---- custom elements ---------------------------------------------------------- */

/* customElements, after the HTML standard: definitions by name, the element constructors as real
 * constructors (so that `class X extends HTMLElement` and its super() work), and upgrades of the
 * elements of a defined name however they were made (the parser, createElement, innerHTML, cloning),
 * with their connected, disconnected, adopted and attribute-changed callbacks.
 *
 * NetSurf tells us of elements put into or taken out of the tree, and of attributes changed
 * (N.ceReact, from libdom's mutation events), but only once something is defined, and only of the
 * elements that may be custom (a name with a hyphen, or an `is`). What the parser adds is upgraded at
 * once; what a script's DOM call adds or takes out is seen to when that call returns (the standard's
 * [CEReactions]), or failing that before the next task. */
const ceDefs = new Map(); /* name -> definition */
const ceByCtor = new Map(); /* constructor -> definition */
const ceWaiting = new Map(); /* name -> [promise, resolve] */
const ceState = new WeakMap(); /* element -> { def, state: null | "custom" | "failed", connected, doc } */
const ceIs = new WeakMap(); /* element -> the is value createElement was given */
const ALREADY = {};
const reservedNames = new Set(["annotation-xml", "color-profile", "font-face", "font-face-src", "font-face-uri", "font-face-format", "font-face-name", "missing-glyph"]);
const PCEN = /^[a-z][-.0-9_a-z·À-ÖØ-öø-ͽͿ-῿‌‍‿⁀⁰-↏Ⰰ-⿯、-퟿豈-﷏ﷰ-�\u{10000}-\u{EFFFF}]*$/u;
const validCustomName = (n) => typeof n === "string" && n.includes("-") && PCEN.test(n) && !reservedNames.has(n);
/* The element constructors: HTMLElement and the other HTML...Element interfaces, over the bindings'
 * prototypes (whose own constructors cannot be called). */
function elementConstructor(name, proto) {
	const C = function () {
		const nt = new.target;
		if (nt === undefined) throw new TypeError(`Failed to construct '${name}': please use the 'new' operator`);
		const d = ceByCtor.get(nt);
		if (!d) throw new TypeError("Illegal constructor");
		let el;
		const stack = d.construction;
		if (stack.length === 0) {
			/* (new X() of a defined X: a new element, custom from the start.) */
			el = nativeCreate.call(document, d.extends || d.name);
			if (d.extends) { ceIs.set(el, d.name); el.setAttribute("is", d.name); }
			ceState.set(el, { def: d, state: "custom", connected: false, doc: el.ownerDocument });
			N.ceDefined(el);
		} else {
			el = stack[stack.length - 1];
			if (el === ALREADY) throw new DOMException("the element was constructed already", "InvalidStateError");
			stack[stack.length - 1] = ALREADY;
		}
		Object.setPrototypeOf(el, nt.prototype);
		return el;
	};
	Object.defineProperty(C, "name", { value: name });
	C.prototype = proto;
	def(proto, "constructor", C);
	return C;
}
/* (The bindings put some of them on the window's prototypes.) */
const interfaceNames = [];
for (let o = G; o && o !== Object.prototype; o = Object.getPrototypeOf(o))
	for (const n of Object.getOwnPropertyNames(o)) if (/^HTML[A-Za-z]*Element$/.test(n) && !interfaceNames.includes(n)) interfaceNames.push(n);
for (const n of ["HTMLElement", ...interfaceNames.filter((x) => x !== "HTMLElement")]) {
	const P = protoOf(n), old = G[n];
	if (!P || typeof P !== "object") continue;
	const C = elementConstructor(n, P);
	/* (What was put on the old one stays: HTMLScriptElement.supports.) */
	for (const k of Object.getOwnPropertyNames(old)) if (!["prototype", "name", "length", "caller", "arguments"].includes(k)) {
		try { Object.defineProperty(C, k, Object.getOwnPropertyDescriptor(old, k)); } catch (e) { }
	}
	def(G, n, C);
}
for (const n of interfaceNames) if (n !== "HTMLElement" && G[n].prototype !== HTMLElementP) Object.setPrototypeOf(G[n], G.HTMLElement);

/* The definition for an element (by its name, or its is value for a customized built-in), or null. */
function ceLookup(el) {
	const name = el.localName;
	let d = ceDefs.get(name);
	if (d && !d.extends) return d;
	const is = ceIs.get(el) || el.getAttribute("is");
	if (is) { d = ceDefs.get(is); if (d && d.extends === name) return d; }
	return null;
}
function ceCall(el, st, name, args) {
	const f = st.def.callbacks[name];
	if (typeof f !== "function") return;
	try { f.apply(el, args); } catch (err) { reportError(err); }
}
/* Upgrades an element: its definition's constructor run on it, then the attributes it observes that
 * the element has, then connectedCallback if it is in the document. */
function ceUpgrade(el, d, connected) {
	let st = ceState.get(el);
	if (st && st.state) return;
	st = { def: d, state: null, connected: false, doc: el.ownerDocument };
	ceState.set(el, st);
	d.construction.push(el);
	try {
		const r = Reflect.construct(d.ctor, [], d.ctor);
		if (r !== el) throw new DOMException("the custom element's constructor did not give the element", "InvalidStateError");
		st.state = "custom";
		N.ceDefined(el);
	} catch (err) {
		st.state = "failed";
		reportError(err);
		return;
	} finally {
		d.construction.pop();
	}
	for (const a of d.observed) {
		const v = el.getAttribute(a);
		if (v !== null) ceCall(el, st, "attributeChangedCallback", [a, null, v, null]);
	}
	if (connected) { st.connected = true; ceCall(el, st, "connectedCallback", []); }
}
/* An element is in the document (or a shadow tree in it) now, or is not: upgraded if it can be, and
 * told if that changed. */
function ceReconcile(el, connected, moved) {
	const st = ceState.get(el);
	if (!st || !st.state) {
		if (connected) { const d = ceLookup(el); if (d) ceUpgrade(el, d, true); }
		return;
	}
	if (st.state !== "custom") return;
	/* (Put in again where it was in the document already: moved, which is disconnected, then connected.) */
	if (moved && connected && st.connected) { st.connected = false; ceCall(el, st, "disconnectedCallback", []); }
	if (connected && st.doc !== el.ownerDocument) {
		const old = st.doc;
		st.doc = el.ownerDocument;
		ceCall(el, st, "adoptedCallback", [old, st.doc]);
	}
	if (connected !== st.connected) {
		st.connected = connected;
		ceCall(el, st, connected ? "connectedCallback" : "disconnectedCallback", []);
	}
}
function connectedNow(n) { return N.connected(n); }
/* (The queue: elements put in (0) and taken out (1), in order. One taken out is told so even if it
 * was put back since: a move is disconnected, then connected.) */
let ceQueue = [], ceDepth = 0, ceTask = false;
function ceFlush() {
	ceTask = false;
	while (ceQueue.length) {
		const q = ceQueue, seen = new Set();
		ceQueue = [];
		for (let i = 0; i < q.length; i += 2) {
			const el = q[i];
			/* (Put in twice in one go, as innerHTML's parser and then the setter do: once.) */
			if (q[i + 1] === 0) { ceReconcile(el, connectedNow(el), !seen.has(el)); seen.add(el); continue; }
			const st = ceState.get(el);
			if (st && st.state === "custom" && st.connected) { st.connected = false; ceCall(el, st, "disconnectedCallback", []); }
		}
	}
}
/* (What NetSurf calls: kind 0 elements put into the tree, 1 about to be taken out of it, 2 an
 * attribute changed; `now` when no script is running, as when the parser adds them; `connected`
 * whether that happened in the document.) */
def(N, "ceReact", function (kind, els, now, connected, name, was, value) {
	if (kind === 2) {
		const el = els[0], st = ceState.get(el);
		if (st && st.state === "custom" && st.def.observed.has(name))
			ceCall(el, st, "attributeChangedCallback", [name, was === undefined ? null : was, value === undefined ? null : value, null]);
		return;
	}
	/* (Put into or taken out of a tree that is not the document's: nothing happened to them yet. A tree
	 * of them put in later is told of whole.) */
	if (!connected) return;
	if (kind === 0 && now) { for (const el of els) ceReconcile(el, connected, true); return; }
	for (const el of els) ceQueue.push(el, kind);
	if (!ceTask) { ceTask = true; queueMicrotask(ceFlush); }
});
/* The DOM calls that put elements into the tree or take them out: their reactions are run as they
 * return. (Put in place at the first definition: until then they cost nothing.) */
function ceReactions() {
	const wrap = (P, name) => {
		const d = P && Object.getOwnPropertyDescriptor(P, name);
		if (!d) return;
		const around = (f) => function (...a) {
			ceDepth++;
			try { return f.apply(this, a); } finally { if (--ceDepth === 0 && ceQueue.length) ceFlush(); }
		};
		if (typeof d.value === "function") def(P, name, around(d.value));
		else if (d.set) Object.defineProperty(P, name, { get: d.get, set: around(d.set), configurable: true, enumerable: d.enumerable });
	};
	for (const n of ["appendChild", "insertBefore", "replaceChild", "removeChild", "textContent"]) wrap(NodeP, n);
	wrap(ElementP, "innerHTML");
	for (const n of ["cloneNode"]) {
		const f = NodeP[n];
		def(NodeP, n, function (deep) {
			const c = f.call(this, deep);
			/* (A copy of a custom element is upgraded at once, in or out of the document.) */
			if (c && c.nodeType === ELEMENT) { const d = ceLookup(c); if (d) ceUpgrade(c, d, false); }
			if (c && deep) walk(c, (e) => { const d = ceLookup(e); if (d) ceUpgrade(e, d, false); });
			return c;
		});
	}
}
/* createElement makes an element of a defined name custom at once. */
def(DocumentP, "createElement", function (name, options) {
	const el = nativeCreate.call(this, name);
	const is = options && typeof options === "object" ? options.is : typeof options === "string" ? options : undefined;
	if (is !== undefined) { ceIs.set(el, String(is)); el.setAttribute("is", String(is)); }
	if (ceDefs.size) { const d = ceLookup(el); if (d) ceUpgrade(el, d, false); }
	return el;
});
def(DocumentP, "createElementNS", function (ns, name, options) {
	/* (No namespace, null or undefined, is given to the binding as the empty string.) */
	const el = nativeCreateNS.call(this, ns === null || ns === undefined ? "" : ns, name);
	if (ns === "http://www.w3.org/1999/xhtml" && ceDefs.size) {
		const is = options && typeof options === "object" ? options.is : undefined;
		if (is !== undefined) { ceIs.set(el, String(is)); el.setAttribute("is", String(is)); }
		const d = ceLookup(el);
		if (d) ceUpgrade(el, d, false);
	}
	return el;
});
const knownElements = new Set("a abbr address area article aside audio b base bdi bdo blockquote body br button canvas caption cite code col colgroup data datalist dd del details dfn dialog div dl dt em embed fieldset figcaption figure footer form h1 h2 h3 h4 h5 h6 head header hgroup hr html i iframe img input ins kbd label legend li link main map mark menu meta meter nav noscript object ol optgroup option output p picture pre progress q rp rt ruby s samp script search section select slot small source span strong style sub summary sup table tbody td template textarea tfoot th thead time title tr track u ul var video wbr".split(" "));
class CustomElementRegistry {
	define(name, ctor, options) {
		name = String(name);
		if (typeof ctor !== "function" || !ctor.prototype) throw new TypeError("customElements.define: the constructor is not a constructor");
		if (!validCustomName(name)) throw new DOMException(`'${name}' is not a valid custom element name`, "SyntaxError");
		if (ceDefs.has(name)) throw new DOMException(`the name '${name}' has already been used with this registry`, "NotSupportedError");
		if (ceByCtor.has(ctor)) throw new DOMException("this constructor has already been used with this registry", "NotSupportedError");
		let ext = options && options.extends !== undefined && options.extends !== null ? String(options.extends) : null;
		if (ext !== null) {
			if (validCustomName(ext)) throw new DOMException(`'${ext}' is a custom element name`, "NotSupportedError");
			if (!knownElements.has(ext)) throw new DOMException(`'${ext}' is not an HTML element`, "NotSupportedError");
		}
		const proto = ctor.prototype;
		if (proto === null || typeof proto !== "object") throw new TypeError("customElements.define: the prototype is not an object");
		const callbacks = {};
		for (const k of ["connectedCallback", "disconnectedCallback", "adoptedCallback", "attributeChangedCallback"]) {
			const f = proto[k];
			if (f !== undefined && typeof f !== "function") throw new TypeError(`${k} is not a function`);
			callbacks[k] = f;
		}
		let observed = new Set();
		if (typeof callbacks.attributeChangedCallback === "function") {
			const o = ctor.observedAttributes;
			if (o !== undefined && o !== null) observed = new Set([...o].map(String));
		}
		const d = { name, extends: ext, ctor, callbacks, observed, construction: [] };
		const first = ceDefs.size === 0;
		ceDefs.set(name, d);
		ceByCtor.set(ctor, d);
		if (first) ceReactions();
		N.ceActive(ext !== null ? 2 : 1);
		/* The elements of that name already in the document (and its shadow trees), in order. */
		const found = [];
		const look = (root) => {
			if (ext === null) {
				const l = root.nodeType === DOCUMENT ? root.getElementsByTagName(name) : null;
				if (l) for (let i = 0; i < l.length; i++) found.push(l[i]);
				else walk(root, (e) => { if (e.localName === name) found.push(e); });
			} else walk(root, (e) => { if (e.localName === ext && (ceIs.get(e) || e.getAttribute("is")) === name) found.push(e); });
		};
		look(document);
		for (const r of shadowRoots) if (connectedNow(r)) look(r);
		for (const el of found) ceUpgrade(el, d, true);
		const w = ceWaiting.get(name);
		if (w) { ceWaiting.delete(name); w[1](ctor); }
	}
	get(name) { const d = ceDefs.get(String(name)); return d ? d.ctor : undefined; }
	getName(ctor) { const d = ceByCtor.get(ctor); return d ? d.name : null; }
	whenDefined(name) {
		name = String(name);
		if (!validCustomName(name)) return Promise.reject(new DOMException(`'${name}' is not a valid custom element name`, "SyntaxError"));
		const d = ceDefs.get(name);
		if (d) return Promise.resolve(d.ctor);
		let w = ceWaiting.get(name);
		if (!w) { let res; const p = new Promise((r) => { res = r; }); ceWaiting.set(name, w = [p, res]); }
		return w[0];
	}
	upgrade(root) {
		if (!root || typeof root !== "object") return;
		const each = (e) => { const d = ceLookup(e); if (d) ceUpgrade(e, d, connectedNow(e)); };
		if (root.nodeType === ELEMENT) each(root);
		walk(root, each);
		if (root.nodeType === ELEMENT && shadowOf.has(root)) walk(shadowOf.get(root), each);
	}
}
def(G, "CustomElementRegistry", CustomElementRegistry);
def(G, "customElements", new CustomElementRegistry());

/* URL and URLSearchParams. */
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
function resolvePath(base, rel) {
	if (rel.startsWith("/")) return normPath(rel);
	return normPath(base.replace(/[^/]*$/, "") + rel);
}
function normPath(p) {
	const out = [];
	for (const seg of p.split("/").slice(1)) { if (seg === "..") out.pop(); else if (seg !== ".") out.push(seg); }
	const last = p.split("/").pop();
	return "/" + out.join("/") + (last === "." || last === ".." ? "/" : "");
}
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
				if (rest) path = resolvePath(b.pathname, rest);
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
	get origin() { return this._.protocol in defaultPorts ? `${this._.protocol}//${this.host}` : "null"; }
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
	static createObjectURL() { return "blob:null/unsupported"; }
	static revokeObjectURL() { }
}
def(G, "URL", URL);
/* Location's parts as URL gives them (the bindings gave the scheme without its colon, "https", and the host
 * without its port); setting one goes to the address with it changed. */
for (const L of new Set([Object.getPrototypeOf(G.location), G.Location && G.Location.prototype].filter(Boolean))) {
	for (const k of ["protocol", "host", "hostname", "port", "pathname", "search", "hash", "origin"]) {
		Object.defineProperty(L, k, {
			configurable: true, enumerable: true,
			get() { return new URL(this.href)[k]; },
			set: k === "origin" ? undefined : function (v) { const u = new URL(this.href); u[k] = v; this.href = u.href; },
		});
	}
}
def(G, "URLSearchParams", URLSearchParams);

/* CSS: escape() and supports(), answered by libcss's own reading, as @supports is: supports(property, value)
 * holds if the declaration does (the value must be one value: brackets balanced, no "{", "}", ";" or "!"), and
 * supports(condition) if the condition does, or does in brackets. */
function cssOneValue(v) {
	const open = [];
	for (let i = 0; i < v.length; i++) {
		const c = v[i];
		if (c === "\\") { i++; continue; }
		if (c === '"' || c === "'") {
			for (i++; i < v.length && v[i] !== c; i++) { if (v[i] === "\\") i++; else if (v[i] === "\n") return false; }
			if (i >= v.length) return false;
			continue;
		}
		if (c === "/" && v[i + 1] === "*") { const e = v.indexOf("*/", i + 2); if (e < 0) return false; i = e + 1; continue; }
		if (c === "(") open.push(")"); else if (c === "[") open.push("]");
		else if (c === ")" || c === "]") { if (open.pop() !== c) return false; }
		else if (c === "{" || c === "}" || c === ";" || c === "!") return false;
	}
	return open.length === 0;
}
const cssDeclOk = new Map();
function cssSupportsDecl(prop, value) {
	prop = String(prop); value = String(value);
	const key = prop + "\0" + value;
	let r = cssDeclOk.get(key);
	if (r === undefined) {
		r = /^-?(?:[A-Za-z_]|-|[^\0-\x7f])(?:[\w-]|[^\0-\x7f])*$/.test(prop) && cssOneValue(value) && N.css("supports", `(${prop}:${value})`);
		if (cssDeclOk.size > 512) cssDeclOk.clear();
		cssDeclOk.set(key, r);
	}
	return r;
}
def(G, "CSS", {
	escape(v) {
		const s = String(v);
		let r = "";
		for (let i = 0; i < s.length; i++) {
			const c = s.charCodeAt(i), ch = s[i];
			if (c === 0) r += "\uFFFD";
			else if ((c >= 1 && c <= 31) || c === 127 || (i === 0 && c >= 48 && c <= 57) || (i === 1 && c >= 48 && c <= 57 && s[0] === "-")) r += "\\" + c.toString(16) + " ";
			else if (i === 0 && ch === "-" && s.length === 1) r += "\\-";
			else if (c >= 128 || ch === "-" || ch === "_" || /[0-9A-Za-z]/.test(ch)) r += ch;
			else r += "\\" + ch;
		}
		return r;
	},
	supports(a, b) {
		if (arguments.length >= 2) return cssSupportsDecl(a, b);
		const t = String(a);
		return N.css("supports", t) || N.css("supports", `(${t})`);
	},
});

/* ---- storage ----------------------------------------------------------------- */

function storage(area) {
	const api = {
		getItem: (k) => N.storageGet(area, String(k)),
		setItem: (k, v) => N.storageSet(area, String(k), String(v)),
		removeItem: (k) => N.storageRemove(area, String(k)),
		clear: () => N.storageClear(area),
		key: (i) => { const k = N.storageKeys(area); return i >= 0 && i < k.length ? k[i] : null; },
	};
	return new Proxy(api, {
		get(t, k) {
			if (k === "length") return N.storageKeys(area).length;
			if (typeof k !== "string" || k in t) return t[k];
			const v = N.storageGet(area, k);
			return v === null ? undefined : v;
		},
		set(t, k, v) { if (typeof k === "string" && !(k in t)) N.storageSet(area, k, String(v)); return true; },
		has(t, k) { return k in t || (typeof k === "string" && N.storageGet(area, k) !== null); },
		deleteProperty(t, k) { if (typeof k === "string") N.storageRemove(area, k); return true; },
		ownKeys() { return N.storageKeys(area); },
		getOwnPropertyDescriptor(t, k) { const v = typeof k === "string" ? N.storageGet(area, k) : null; return v === null ? undefined : { value: v, writable: true, enumerable: true, configurable: true }; },
	});
}
function storageFor(area) {
	let s = null;
	return () => { if (s === null) { try { N.storageKeys(area); } catch (e) { throw new DOMException("storage is not available", "SecurityError"); } s = storage(area); } return s; };
}
Object.defineProperty(G, "localStorage", { get: storageFor("local"), configurable: true });
Object.defineProperty(G, "sessionStorage", { get: storageFor("session"), configurable: true });

/* ---- history ----------------------------------------------------------------- */

const entries = [{ state: null, url: G.location.href }];
let at = 0, placed = true;
/* The window's address bar and Back and Forward follow the page's own entries (once the window shows the page). */
const place = () => { placed = N.historyAt(at, entries.length - 1 - at); if (N.playerShow) N.playerShow(); };
G.addEventListener("load", () => { if (!placed) place(); });
N.historyMove = (n) => history.go(n);
const history = {
	get length() { return entries.length; },
	get state() { return entries[at].state; },
	scrollRestoration: "auto",
	pushState(state, title, url) {
		if (N.playerGo && url !== undefined && url !== null && N.playerGo(String(url))) return;
		const href = url === undefined || url === null ? entries[at].url : N.setLocation(String(url));
		entries.splice(at + 1);
		entries.push({ state: structuredClone(state), url: href });
		at++;
		place();
	},
	replaceState(state, title, url) {
		const href = url === undefined || url === null ? entries[at].url : N.setLocation(String(url));
		entries[at] = { state: structuredClone(state), url: href };
		place();
	},
	go(n) {
		n = n | 0;
		if (n === 0) { G.location.reload(); return; }
		const to = at + n;
		if (to < 0 || to >= entries.length) { N.historyGo(n); return; }
		setTimeout(() => {
			const from = entries[at].url;
			at = to;
			N.setLocation(entries[at].url);
			place();
			fireOnWindow(new PopStateEvent("popstate", { state: entries[at].state }));
			if (from.replace(/#.*/, "") === entries[at].url.replace(/#.*/, "") && from !== entries[at].url)
				fireOnWindow(new HashChangeEvent("hashchange", { oldURL: from, newURL: entries[at].url }));
		}, 0);
	},
	back() { this.go(-1); },
	forward() { this.go(1); },
};
def(G, "history", history);
def(G, "History", function History() { throw new TypeError("Illegal constructor"); });

/* ---- the console ---------------------------------------------------------------- */

/* The bindings' console writes its arguments as strings, run together. Here they are formatted as browsers
 * show them as text: a first string's %s, %d, %i, %f, %o, %O and %c (whose style is dropped) take the
 * arguments after it, and the rest follow, separated by spaces; strings as they are, other values described
 * ({a: 1, b: 'x'}, [1, 2], Map(1) {'k' => 1}, <div id="x">, an error's stack...), two levels deep. */
const describe = (() => {
	const quote = (s) => "'" + s.replace(/\\/g, "\\\\").replace(/'/g, "\\'").replace(/\n/g, "\\n") + "'";
	const keyOf = (k) => (typeof k === "symbol" ? `[${String(k)}]` : /^[A-Za-z_$][\w$]*$/.test(k) || /^(0|[1-9]\d*)$/.test(k) ? k : quote(k));
	const MAX = 100;
	function node(n) {
		switch (n.nodeType) {
		case 1: {
			let s = "<" + String(n.localName || n.nodeName).toLowerCase();
			const attrs = n.attributes;
			for (let i = 0; attrs && i < attrs.length && i < 8; i++) s += ` ${attrs[i].name}="${attrs[i].value}"`;
			return s + ">";
		}
		case 3: return `#text ${quote(String(n.data))}`;
		case 8: return `<!--${n.data}-->`;
		case 9: return "#document";
		case 11: return "#document-fragment";
		default: return String(n.nodeName);
		}
	}
	function name(o) {
		try { const c = Object.getPrototypeOf(o); const k = c && c.constructor; return k && typeof k.name === "string" && k.name !== "Object" ? k.name : ""; } catch (e) { return ""; }
	}
	function value(v, depth, seen, top) {
		switch (typeof v) {
		case "string": return top ? v : quote(v);
		case "number": return Object.is(v, -0) ? "-0" : String(v);
		case "bigint": return v + "n";
		case "symbol": return String(v);
		case "undefined": return "undefined";
		case "boolean": return String(v);
		case "function": {
			const src = Function.prototype.toString.call(v);
			return /^class[\s{]/.test(src) ? `class ${v.name || "(anonymous)"}` : `ƒ ${v.name || ""}()`;
		}
		}
		if (v === null) return "null";
		if (v === G) return "Window";
		if (seen.includes(v)) return "[Circular]";
		try {
			if (v instanceof Error || (typeof v.stack === "string" && typeof v.message === "string" && "name" in v)) {
				const head = `${v.name || "Error"}${v.message ? ": " + v.message : ""}`;
				const st = typeof v.stack === "string" ? v.stack.trimEnd() : "";
				return st ? (st.startsWith(head) ? st : head + "\n" + st) : head;
			}
			if (typeof v.nodeType === "number" && typeof v.nodeName === "string") return node(v);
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
		if (ArrayBuffer.isView(v) && !(v instanceof DataView)) {
			const parts = Array.from(v.slice(0, MAX), (x) => value(x, depth + 1, inner, false));
			return `${name(v)}(${v.length}) [${parts.join(", ")}${more(v.length)}]`;
		}
		if (v instanceof ArrayBuffer) return `ArrayBuffer(${v.byteLength})`;
		if (v instanceof Map) {
			if (depth >= 2) return `Map(${v.size})`;
			const parts = [];
			for (const [k, x] of v) { if (parts.length >= MAX) break; parts.push(`${value(k, depth + 1, inner, false)} => ${value(x, depth + 1, inner, false)}`); }
			return `Map(${v.size}) {${parts.join(", ")}${more(v.size)}}`;
		}
		if (v instanceof Set) {
			if (depth >= 2) return `Set(${v.size})`;
			const parts = [];
			for (const x of v) { if (parts.length >= MAX) break; parts.push(value(x, depth + 1, inner, false)); }
			return `Set(${v.size}) {${parts.join(", ")}${more(v.size)}}`;
		}
		const prefix = name(v);
		if (depth >= 2) return prefix ? `${prefix} {…}` : "{…}";
		let keys;
		try { keys = Object.keys(v); } catch (e) { return prefix || "{…}"; }
		const parts = [];
		for (const k of keys.slice(0, MAX)) {
			let x;
			try { x = v[k]; } catch (e) { x = "(…)"; }
			parts.push(`${keyOf(k)}: ${value(x, depth + 1, inner, false)}`);
		}
		const text = `{${parts.join(", ")}${more(keys.length)}}`;
		return prefix ? `${prefix} ${text}` : text;
	}
	return (v, top) => value(v, 0, [], top);
})();
function formatLog(args) {
	let rest = 0, out = "";
	if (typeof args[0] === "string") {
		const fmt = args[0];
		rest = 1;
		out = fmt.replace(/%([sdifoOc%])/g, (m, c) => {
			if (c === "%") return "%";
			if (rest >= args.length) return m;
			const v = args[rest++];
			switch (c) {
			case "s": return typeof v === "string" ? v : typeof v === "object" && v !== null ? describe(v, false) : typeof v === "symbol" ? String(v) : String(v);
			case "d": case "i": return typeof v === "bigint" ? v + "n" : typeof v === "symbol" ? "NaN" : String(parseInt(v, 10));
			case "f": return typeof v === "symbol" ? "NaN" : String(parseFloat(v));
			case "c": return "";
			default: return describe(v, false);
			}
		});
	} else if (args.length) {
		out = describe(args[0], true);
		rest = 1;
	}
	for (; rest < args.length; rest++) out += " " + describe(args[rest], true);
	return out;
}
const con = G.console;
if (con) {
	for (const k of ["log", "info", "debug", "warn", "error", "dir", "trace"]) {
		const native = con[k] || con.log;
		if (typeof native !== "function") continue;
		def(con, k, function (...args) {
			let s = formatLog(args);
			if (k === "trace") s = (s ? "Trace: " + s : "Trace") + "\n" + String(new Error().stack || "").split("\n").slice(1).join("\n").trimEnd();
			return native.call(con, s);
		});
	}
	def(con, "assert", function (ok, ...args) { if (!ok) con.error(...(args.length ? (typeof args[0] === "string" ? ["Assertion failed: " + args[0], ...args.slice(1)] : ["Assertion failed:", ...args]) : ["Assertion failed"])); });
	const counts = new Map();
	def(con, "count", function (label = "default") { label = String(label); const n = (counts.get(label) || 0) + 1; counts.set(label, n); con.info(`${label}: ${n}`); });
	def(con, "countReset", function (label = "default") { counts.delete(String(label)); });
	def(con, "table", function (data) {
		if (data === null || typeof data !== "object") { con.log(data); return; }
		const rows = Object.keys(data), cols = [];
		for (const r of rows) { const v = data[r]; if (v !== null && typeof v === "object") for (const c of Object.keys(v)) if (!cols.includes(c)) cols.push(c); }
		const head = ["(index)", ...(cols.length ? cols : ["Value"])];
		const cell = (v) => (v === undefined ? "" : describe(v, false));
		const body = rows.map((r) => { const v = data[r]; return [r, ...(cols.length ? cols.map((c) => (v !== null && typeof v === "object" ? cell(v[c]) : "")) : [cell(v)])]; });
		const w = head.map((h, i) => Math.max(h.length, ...body.map((b) => b[i].length)));
		const line = (cells) => "│ " + cells.map((c, i) => c.padEnd(w[i])).join(" │ ") + " │";
		con.log([line(head), ...body.map(line)].join("\n"));
	});
	for (const k of ["timeLog", "timeStamp", "profile", "profileEnd"]) if (typeof con[k] !== "function") def(con, k, function () { });
}

/* ---- requests: fetch and XMLHttpRequest ---------------------------------------- */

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
class Body {
	_take() { if (this.bodyUsed) return Promise.reject(new TypeError("body used already")); def(this, "bodyUsed", true); return Promise.resolve(this._body); }
	arrayBuffer() { return this._take().then(bodyBytes); }
	bytes() { return this.arrayBuffer().then((b) => new Uint8Array(b)); }
	text() { return this._take().then((b) => (typeof b === "string" ? b : b === null || b === undefined ? "" : typeof b === "object" ? bodyBytes(b).then((x) => N.decode(x)) : String(b))); }
	json() { return this.text().then((t) => JSON.parse(t)); }
	blob() { return this.arrayBuffer().then((b) => blobOf(new Uint8Array(b), (this.headers.get("content-type") || "").toLowerCase(), Blob)); }
	formData() { return this.arrayBuffer().then((b) => formFrom(b, this.headers.get("content-type"))); }
	/* (A stream of the body's bytes, made when first asked for; reading it uses the body.) */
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
/* (OSSys) Fetch metadata: a request header a script may not set is dropped, as the Fetch standard says (the ones that name
 * the request's own, among them every Sec- and Proxy- one); what a request is for goes to the fetcher as a header of ours. */
const FORBIDDEN = new Set(["accept-charset", "accept-encoding", "access-control-request-headers", "access-control-request-method", "connection", "content-length", "cookie", "cookie2", "date", "dnt", "expect", "host", "keep-alive", "origin", "referer", "set-cookie", "te", "trailer", "transfer-encoding", "upgrade", "via"]);
const forbiddenHeader = (k) => { k = String(k).toLowerCase(); return FORBIDDEN.has(k) || /^(sec-|proxy-|x-netsurf-)/.test(k); };
/* (Fetch's CORS-safelisted request headers: all a no-cors request keeps.) */
const noCorsHeader = (k, v) => {
	k = String(k).toLowerCase();
	const val = String(Array.isArray(v) ? v.join(", ") : v);
	if (k === "accept" || k === "accept-language" || k === "content-language") return val.length <= 128;
	if (k === "content-type") return /^(application\/x-www-form-urlencoded|multipart\/form-data|text\/plain)\s*(;|$)/i.test(val);
	return false;
};
const dropForbidden = (h) => { for (const k of [...h._h.keys()]) if (forbiddenHeader(k)) h._h.delete(k); return h; };
class Request extends Body {
	constructor(input, init) {
		super();
		init = init || {};
		const from = input instanceof Request ? input : null;
		this.url = from ? from.url : new URL(String(input), document.baseURI).href;
		this.method = String(init.method || (from ? from.method : "GET")).toUpperCase();
		this.headers = dropForbidden(new Headers(init.headers || (from ? from.headers : undefined)));
		this.signal = init.signal || (from ? from.signal : null);
		this.credentials = init.credentials || "same-origin";
		this.mode = init.mode || (from ? from.mode : "cors");
		/* (A no-cors request may use only a simple method and the headers any form could send.) */
		if (this.mode === "no-cors") {
			if (!/^(GET|HEAD|POST)$/.test(this.method)) throw new TypeError(`Failed to construct 'Request': '${this.method}' is unsupported in no-cors mode.`);
			for (const [k, v] of [...this.headers._h]) if (!noCorsHeader(k, v)) this.headers._h.delete(k);
		}
		this.cache = init.cache || "default";
		this.redirect = init.redirect || "follow";
		def(this, "_body", init.body !== undefined ? init.body : from ? from._body : null);
		def(this, "bodyUsed", false);
	}
	clone() { return new Request(this); }
}
/* Blob, File, FileReader, FormData and bodies as bytes: binary.js, which build.sh puts here (worker.js has it too). */
const ENC = (s) => N.encode(s), DEC = (b) => N.decode(b);
const formFill = (fd, form) => {
	if (!form.querySelectorAll) return;
	for (const e of form.querySelectorAll("input[name], select[name], textarea[name]")) {
		if ((e.type === "checkbox" || e.type === "radio") && !e.checked) continue;
		fd._p.push([e.getAttribute("name"), e.value]);
	}
};
//@include binary.js
/* Streams: ReadableStream (a default controller and reader; a byte source is read as one), WritableStream
 * and TransformStream, as pages built on them use them (React's server component payloads, a response's
 * body). Queues are in memory; backpressure is the readable side's desiredSize alone. */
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
	close() {
		const s = this._s;
		if (s._closing || s._state !== "readable") throw new TypeError("the stream is closed");
		s._closing = true;
		if (!s._queue.length) s._finish();
	}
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
	releaseLock() {
		const s = this._s;
		if (!s) return;
		for (const r of s._reads.splice(0)) r.reject(new TypeError("the reader was released"));
		s._reader = null;
		this._s = null;
	}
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
		const pull = () => reader.read().then(({ value, done }) => {
			for (const c of cs) try { if (done) c.close(); else c.enqueue(value); } catch (e) { /* (a branch cancelled) */ }
		}, (e) => { for (const c of cs) c.error(e); });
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
	constructor(s) {
		if (s._writer) throw new TypeError("the stream is locked to a writer");
		s._writer = this;
		def(this, "_s", s);
		this.closed = s._closed;
		this.ready = Promise.resolve();
	}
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
		const ctrl = {
			enqueue: (c) => rc.enqueue(c), error: (e) => rc.error(e), terminate: () => { try { rc.close(); } catch (e) { /* closed */ } },
			get desiredSize() { return rc.desiredSize; },
		};
		const started = Promise.resolve(t.start ? t.start.call(t, ctrl) : undefined);
		this.writable = new WritableStream({
			write: (chunk) => started.then(() => (t.transform ? t.transform.call(t, chunk, ctrl) : ctrl.enqueue(chunk))),
			close: () => started.then(() => (t.flush ? t.flush.call(t, ctrl) : undefined)).then(() => ctrl.terminate()),
			abort: (r) => rc.error(r),
		}, ws);
	}
}
class TextEncoderStream extends TransformStream {
	constructor() { const e = new TextEncoder(); super({ transform(c, k) { const b = e.encode(String(c)); if (b.length) k.enqueue(b); } }); }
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
/* (What a body holds, whole: a stream is read to its end.) */
function bodyBytes(b) {
	if (b === null || b === undefined) return Promise.resolve(new ArrayBuffer(0));
	if (b instanceof ArrayBuffer) return Promise.resolve(b);
	if (ArrayBuffer.isView(b)) return Promise.resolve(b.buffer.slice(b.byteOffset, b.byteOffset + b.byteLength));
	if (b instanceof Blob) return b.arrayBuffer();
	if (b instanceof FormData) return Promise.resolve(multipart(b)[0]);
	if (b instanceof URLSearchParams) return Promise.resolve(N.encode(b.toString()));
	if (b instanceof ReadableStream) {
		const reader = b.getReader(), parts = [];
		const step = () => reader.read().then(({ value, done }) => {
			if (done) {
				const all = new Uint8Array(parts.reduce((n, p) => n + p.length, 0));
				let at = 0;
				for (const p of parts) { all.set(p, at); at += p.length; }
				return all.buffer;
			}
			parts.push(typeof value === "string" ? new Uint8Array(N.encode(value)) : bytesOf(value));
			return step();
		});
		return step();
	}
	return Promise.resolve(N.encode(String(b)));
}
def(G, "Headers", Headers);
def(G, "Response", Response);
def(G, "Request", Request);
function request(method, url, headers, body, done, mode) {
	/* (The media of a page whose player is in a frame of its own is the frame's to ask for: see N.playerShow.) */
	if (N.playerMedia && ("." + new URL(url, document.baseURI).hostname).endsWith("." + N.playerMedia)) {
		setTimeout(() => done(0, "", null, url, "the video is played in its own frame"), 0);
		return 0;
	}
	if (/^blob:/i.test(url)) {
		/* (An object URL of this page: answered from its registry, a turn later.) */
		const b = blobURLs.get(url);
		setTimeout(() => (b && method === "GET" ? done(200, `content-type: ${b.type || "application/octet-stream"}\ncontent-length: ${b.size}\n`, exact(b._b), url, null) : done(0, "", null, url, b ? "an object URL is read with GET" : "no such object URL")), 0);
		return 0;
	}
	const lines = [];
	headers.forEach((v, k) => lines.push(`${k}: ${v}`));
	if (mode && mode !== "cors") lines.push(`X-NetSurf-Fetch: mode=${mode}`); // (Fetch metadata)
	return N.fetch(method, url, lines, body, done);
}
/* (The page's object URLs and the Blobs they name: known until revoked or the page goes; see "(OSSys) workers".) */
const blobURLs = new Map();

def(G, "fetch", function fetch(input, init) {
	return new Promise((resolve, reject) => {
		let req;
		try { req = new Request(input, init); } catch (e) { reject(e); return; }
		if (req.signal && req.signal.aborted) { reject(req.signal.reason); return; }
		const [body, type] = bodyOf(req._body);
		if (type && !req.headers.has("content-type")) req.headers.set("content-type", type);
		let id = 0, over = false;
		/* (A same-origin request may not go to another origin.) */
		if (req.mode === "same-origin" && /^https?:/i.test(req.url) && new URL(req.url).origin !== location.origin) {
			reject(new TypeError("NetworkError: a same-origin request was made to another origin"));
			return;
		}
		try {
			id = request(req.method, req.url, req.headers, body, (status, head, buf, url, error) => {
				over = true;
				if (error !== null) { reject(new TypeError(`NetworkError: ${error}`)); return; }
				/* (A no-cors request to another origin: an opaque response, which says nothing.) */
				if (status === 0 && req.mode === "no-cors") { resolve(new Response(null, { status: 0, type: "opaque" })); return; }
				resolve(new Response(req.method === "HEAD" ? null : buf, { status, headers: headersFrom(head), url, redirected: url !== req.url }));
			}, req.mode);
		} catch (e) { reject(new TypeError(String(e.message || e))); return; }
		if (req.signal) req.signal.addEventListener("abort", () => { if (!over) { over = true; N.abort(id); reject(req.signal.reason); } });
	});
});

class XMLHttpRequest extends Target {
	constructor() {
		super();
		Object.assign(this, { readyState: 0, status: 0, statusText: "", responseText: "", responseXML: null, responseURL: "", responseType: "", timeout: 0, withCredentials: false });
		for (const k of ["onreadystatechange", "onload", "onerror", "onabort", "onloadend", "onloadstart", "onprogress", "ontimeout"]) this[k] = null;
		def(this, "_req", null);
		def(this, "upload", new Target());
	}
	open(method, url, async) {
		if (async === false) throw new DOMException("NetSurf does not make synchronous requests", "InvalidAccessError");
		def(this, "_req", { method: String(method).toUpperCase(), url: new URL(String(url), document.baseURI).href, headers: new Headers(), id: 0, head: "" });
		this.readyState = 1; this.status = 0; this.responseText = "";
		this._fire("readystatechange");
	}
	setRequestHeader(k, v) { if (!this._req) throw new DOMException("not opened", "InvalidStateError"); if (!forbiddenHeader(k)) this._req.headers.append(k, v); }
	overrideMimeType() { }
	getResponseHeader(k) { return this.readyState >= 2 ? headersFrom(this._req.head).get(k) : null; }
	getAllResponseHeaders() { return this.readyState >= 2 ? this._req.head.split("\n").filter(Boolean).map((l) => l.replace(/^([^:]*):/, (m, n) => n.toLowerCase() + ":")).join("\r\n") + "\r\n" : ""; }
	_fire(type, props) { this.dispatchEvent(simpleEvent(type, props)); }
	send(data) {
		const r = this._req;
		if (!r) throw new DOMException("not opened", "InvalidStateError");
		const [body, type] = bodyOf(data);
		if (type && !r.headers.has("content-type")) r.headers.set("content-type", type);
		this._fire("loadstart");
		let timer = 0;
		try {
			r.id = request(r.method, r.url, r.headers, r.method === "GET" || r.method === "HEAD" ? null : body, (status, head, buf, url, error) => {
				if (timer) clearTimeout(timer);
				if (r.aborted) return;
				if (error !== null) { this.readyState = 4; this._fire("readystatechange"); this._fire("error"); this._fire("loadend"); return; }
				r.head = head;
				this.status = status; this.statusText = status === 200 ? "OK" : ""; this.responseURL = url;
				this.readyState = 2; this._fire("readystatechange");
				this.readyState = 3; this._fire("readystatechange");
				/* (The bytes are decoded as text only for a response that is read as text.) */
				if (this.responseType === "arraybuffer") this.response = buf;
				else if (this.responseType === "blob") this.response = blobOf(new Uint8Array(buf), (headersFrom(head).get("content-type") || "").toLowerCase(), Blob);
				else {
					const text = N.decode(buf);
					if (this.responseType === "json") { try { this.response = JSON.parse(text); } catch (e) { this.response = null; } }
					else if (this.responseType === "document") { this.response = this.responseXML = new DOMParser().parseFromString(text, "text/html"); }
					else { this.responseText = text; this.response = text; }
				}
				this.readyState = 4; this._fire("readystatechange");
				this._fire("load", { loaded: buf.byteLength, total: buf.byteLength, lengthComputable: true });
				this._fire("loadend");
			});
		} catch (e) {
			setTimeout(() => { this.readyState = 4; this._fire("readystatechange"); this._fire("error"); this._fire("loadend"); }, 0);
			return;
		}
		if (this.timeout > 0) timer = setTimeout(() => { r.aborted = true; N.abort(r.id); this.readyState = 4; this._fire("readystatechange"); this._fire("timeout"); this._fire("loadend"); }, this.timeout);
	}
	abort() {
		const r = this._req;
		if (r && r.id && !r.aborted) { r.aborted = true; N.abort(r.id); this.readyState = 4; this._fire("readystatechange"); this._fire("abort"); this._fire("loadend"); }
		this.readyState = 0;
	}
}
for (const [k, v] of Object.entries({ UNSENT: 0, OPENED: 1, HEADERS_RECEIVED: 2, LOADING: 3, DONE: 4 })) { XMLHttpRequest[k] = v; XMLHttpRequest.prototype[k] = v; }
def(G, "XMLHttpRequest", XMLHttpRequest);
def(G, "WebSocket", class WebSocket extends Target { constructor(url) { super(); this.url = url; this.readyState = 3; setTimeout(() => { this.dispatchEvent(simpleEvent("error")); this.dispatchEvent(simpleEvent("close", { code: 1006, reason: "", wasClean: false })); }, 0); } send() { } close() { } });
/* ---- (OSSys) workers: dedicated workers, each a runtime on a thread of its own (worker.c, worker.js) ---- */
{
/* Object URLs for Blobs, known until revoked or the page goes: the page's own requests read them from the registry
 * (blobURLs, above), and NetSurf's fetchers (images, styles, scripts, frames, links) from a copy of the bytes
 * the native side keeps (blobs.c). */
URL.createObjectURL = function createObjectURL(b) {
	if (!(b instanceof Blob)) {
		const u = sourceURL && sourceURL(b);
		if (u) return u;
		throw new TypeError("Failed to execute 'createObjectURL' on 'URL': Overload resolution failed.");
	}
	const u = `blob:${G.location.origin}/${G.crypto.randomUUID()}`;
	blobURLs.set(u, b);
	N.blobs(u, b._b, b._t || "application/octet-stream");
	return u;
};
URL.revokeObjectURL = function revokeObjectURL(u) { u = String(u); if (blobURLs.delete(u)) N.blobs(u, null); else if (sourceURL) sourceURL(null, u); };
/* A data: URL's type and bytes, or null. */
function dataOf(u) {
	const i = u.indexOf(",");
	if (!/^data:/i.test(u) || i < 0) return null;
	const meta = u.slice(5, i), raw = u.slice(i + 1);
	let bytes;
	if (/;base64$/i.test(meta)) {
		const s = atob(decodeURIComponent(raw)), a = new Uint8Array(s.length);
		for (let k = 0; k < s.length; k++) a[k] = s.charCodeAt(k);
		bytes = a.buffer;
	} else {
		let s;
		try { s = decodeURIComponent(raw); } catch (e) { s = unescape(raw); }
		bytes = N.encode(s);
	}
	return { type: meta.replace(/;base64$/i, "") || "text/plain", bytes };
}

/* Structured clone: plain data, arrays, typed arrays, ArrayBuffers, SharedArrayBuffers, Map, Set, Date and RegExp
 * are written as they are by worker.c (QuickJS's own serialisation, references kept); a value holding Errors,
 * Blobs or getters is first copied with stand-ins for them, made what they were again when read. */
const cloneError = (e) => new DOMException(String(e && e.message || e), "DataCloneError");
function specialKind(o) {
	if (o instanceof Blob) return o instanceof G.File ? "File" : "Blob";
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
		if (x instanceof Target || x instanceof Promise || x instanceof WeakMap || x instanceof WeakSet) throw cloneError(`${Object.prototype.toString.call(x)} could not be cloned`);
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
		if (kind) {
			r = {}; memo.set(x, r);
			specials.push([r, kind, kind === "Error" ? { name: String(x.name), message: String(x.message), stack: String(x.stack || "") } : { b: exact(x._b), type: x.type, name: x.name, lastModified: x.lastModified }]);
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
	return [[copy(v), specials], 1];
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
			Object.setPrototypeOf(o, (kind === "File" ? G.File : Blob).prototype);
			def(o, "_b", new Uint8Array(d.b));
			def(o, "_t", d.type);
			if (kind === "File") { def(o, "_n", d.name); def(o, "_m", d.lastModified); }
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
	try { r = N.worker("clone", p, t, env); } catch (e) { throw cloneError(e); }
	return unprep(r, env);
});

/* Workers: the page's Worker objects, by their numbers in worker.c. */
const workers = new Map();
class Worker extends Target {
	constructor(url, options) {
		super();
		if (arguments.length === 0) throw new TypeError("Failed to construct 'Worker': 1 argument required, but only 0 present.");
		const o = options || {};
		const type = o.type === undefined ? "classic" : String(o.type);
		if (type !== "classic" && type !== "module") throw new TypeError(`Failed to construct 'Worker': '${type}' is not a valid value for the type.`);
		let href;
		try { href = new URL(String(url), document.baseURI).href; } catch (e) { throw new DOMException(`Failed to construct 'Worker': the script URL '${url}' is invalid.`, "SyntaxError"); }
		let src = null;
		/* (An object URL is read now, as browsers do: it is often revoked as soon as the worker is made.) */
		if (/^blob:/i.test(href)) { const b = blobURLs.get(href); if (b) src = DEC(exact(b._b)); }
		else if (/^data:/i.test(href)) { const d = dataOf(href); if (d) src = N.decode(d.bytes); }
		else if (new URL(href).origin !== G.location.origin) throw new DOMException(`Failed to construct 'Worker': Script at '${href}' cannot be accessed from origin '${G.location.origin}'.`, "SecurityError");
		this.onmessage = null; this.onmessageerror = null; this.onerror = null;
		const nav = G.navigator;
		const info = { platform: nav.platform, language: nav.language, languages: Array.from(nav.languages || []), hardwareConcurrency: nav.hardwareConcurrency,
			origin: G.location.origin, page: G.location.href };
		def(this, "_name", o.name === undefined ? "" : String(o.name));
		def(this, "_id", N.worker("start", href, src, this._name, type === "module", nav.userAgent, JSON.stringify(info)));
		workers.set(this._id, this);
	}
	postMessage(data, transfer) {
		if (arguments.length === 0) throw new TypeError("Failed to execute 'postMessage' on 'Worker': 1 argument required, but only 0 present.");
		const t = transferList(transfer);
		const [p, env] = prep(data);
		try { N.worker("post", this._id, p, t, env); } catch (e) { throw cloneError(e); }
	}
	terminate() { if (workers.delete(this._id)) N.worker("terminate", this._id); }
}
def(G, "Worker", Worker);
/* A request a worker asks the page to make (its script, importScripts, modules, fetch, XMLHttpRequest). */
function answer(id, req, method, url, headers, body) {
	const reply = (status, head, buf, final, error) => { try { N.worker("reply", id, req, status, head, buf, final, error); } catch (e) { } };
	try {
		if (/^blob:/i.test(url)) {
			const b = blobURLs.get(url);
			if (b) reply(200, `content-type: ${b.type || "application/octet-stream"}\n`, exact(b._b), url, null);
			else reply(0, "", null, url, "no such object URL");
			return;
		}
		if (/^data:/i.test(url)) {
			const d = dataOf(url);
			if (d) reply(200, `content-type: ${d.type}\n`, d.bytes, url, null); else reply(0, "", null, url, "a malformed data: URL");
			return;
		}
		N.fetch(method, url, headers, body, reply);
	} catch (e) { reply(0, "", null, url, String(e && e.message || e)); }
}
/* (What worker.c calls with what a worker sent.) */
def(N, "workerEvent", function (id, kind, a, b, c, d, e) {
	const w = workers.get(id);
	switch (kind) {
	case "message": {
		if (!w) break;
		let data;
		try { data = unprep(a, b); } catch (x) { w.dispatchEvent(new MessageEvent("messageerror", { data: null })); break; }
		w.dispatchEvent(new MessageEvent("message", { data, origin: "", lastEventId: "", ports: [] }));
		break;
	}
	case "messageerror":
		if (w) w.dispatchEvent(new MessageEvent("messageerror", { data: null }));
		break;
	case "error": {
		/* (An error the worker did not handle: the Worker's error event, and if that does not prevent it,
		 * the page's console.) */
		if (w) {
			const ev = new ErrorEvent("error", { message: a, filename: b, lineno: c, colno: d, cancelable: true });
			w.dispatchEvent(ev);
			if (ev.defaultPrevented) break;
		}
		con.error("%s", `${a}\n    at ${b}:${c}:${d} (worker)`);
		break;
	}
	case "loaderror":
		if (w) { workers.delete(id); w.dispatchEvent(new Event("error")); }
		break;
	case "console":
		(typeof con[a] === "function" ? con[a] : con.log).call(con, "%s", `(worker${w && w._name ? " " + w._name : ""}) ${b}`);
		break;
	case "fetch":
		answer(id, a, b, c, d, e);
		break;
	case "closed":
		workers.delete(id);
		break;
	}
});
}
/* (While a select's selectedIndex or value sets its options: each option's selected is not told on its own.) */
let selectQuiet = 0;
/* ---- (OSSys) element state: focus, dialog, popover, details (html/webstate.c) ---- */
{
	const S = N.state;
	def(HTMLElementP, "focus", function () { activeElement = S("focus", this, true) ? null : this; });
	def(HTMLElementP, "blur", function () { if (activeElement === this) activeElement = null; S("blur", this); });
	getter(DocumentP, "activeElement", function () { return (this === G.document && (N.focused() || S("focused"))) || activeElement || this.body; });
	/* (a.download reflects the attribute that names the file a link saves: the bindings' own is a stub.) */
	getter(protoOf("HTMLAnchorElement") || HTMLElementP, "download", function () { return this.getAttribute("download") || ""; }, function (v) { this.setAttribute("download", String(v)); });
	/* (A form's reset: its reset event, then each control whose form owner it is put back as its attributes
	 * have it, its dirty value, checkedness and selectedness forgotten: html/webstate.c.) */
	const FormPr = protoOf("HTMLFormElement");
	if (FormPr) def(FormPr, "reset", function reset() { if (this.dispatchEvent(new Event("reset", { bubbles: true, cancelable: true }))) S("reset", this); });
	const clicking = new WeakSet();
	def(HTMLElementP, "click", function () {
		/* (a form control disabled, by its attribute or a disabled fieldset's: :disabled) */
		if (clicking.has(this) || S("is", this, "disabled")) return;
		/* (A check box or radio button is ticked before its click event, and put back if a listener prevents
		 * it; else input and change follow. A reset button resets its form.) */
		const type = this.localName === "input" ? String(this.type).toLowerCase() : this.localName === "button" ? this.type : "";
		let undo = null;
		if (this.localName === "input" && type === "checkbox") {
			/* (and its indeterminate state cleared, put back with it) */
			const was = this.checked, ind = this.indeterminate;
			this.checked = !was;
			if (ind) this.indeterminate = false;
			undo = () => { this.checked = was; if (ind) this.indeterminate = true; };
		} else if (this.localName === "input" && type === "radio" && !this.checked) {
			/* (the one its group had checked: libdom's group, the same name, tree and form owner) */
			const prev = S("groupchecked", this);
			this.checked = true;
			undo = () => { if (prev) prev.checked = true; else this.checked = false; };
		}
		clicking.add(this);
		let ok;
		try { ok = this.dispatchEvent(new MouseEvent("click", { bubbles: true, cancelable: true, button: 0 })); } finally { clicking.delete(this); }
		if (!ok) { if (undo) undo(); return; }
		if (undo) {
			this.dispatchEvent(new Event("input", { bubbles: true, composed: true }));
			this.dispatchEvent(new Event("change", { bubbles: true }));
		} else if (type === "reset") {
			const f = this.form || this.closest("form");
			if (f) f.reset();
		} else if (this.localName === "a" && this.hasAttribute("download") && this.hasAttribute("href")) {
			/* (A link with the download attribute is saved, as a click on it does.) */
			N.download(this.getAttribute("href"), this.getAttribute("download"));
		} else S("clicked", this);
	});
	/* (A property a script sets that a state is read from: the state is told.) */
	const after = (P, name, bits) => {
		if (!P) return;
		let o = P, d;
		while (o && !(d = Object.getOwnPropertyDescriptor(o, name))) o = Object.getPrototypeOf(o);
		if (!d || !d.set) return;
		Object.defineProperty(P, name, { get: d.get, set(v) { d.set.call(this, v); if (!selectQuiet) S("changed", this, bits); }, configurable: true, enumerable: true });
	};
	const InputP = protoOf("HTMLInputElement");
	/* (An input's value as HTML's value sanitization algorithm makes it, read and set: a date, time, number or colour
	 * that is not a valid one is "" (a colour #000000, a range its default, clamped), a colour is lower case, a
	 * datetime-local is written with "T", and a text's line breaks are taken out. What libdom keeps is left as it
	 * was given; this is what scripts and forms see.) */
	if (InputP) {
		const days = (y, m) => [31, (y % 4 === 0 && y % 100 !== 0) || y % 400 === 0 ? 29 : 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31][m - 1];
		const isDate = (v) => { const m = /^(\d{4,})-(\d\d)-(\d\d)$/.exec(v); return !!m && +m[1] > 0 && +m[2] >= 1 && +m[2] <= 12 && +m[3] >= 1 && +m[3] <= days(+m[1], +m[2]); };
		const isTime = (v) => /^([01]\d|2[0-3]):[0-5]\d(:[0-5]\d(\.\d{1,3})?)?$/.test(v);
		const weeks = (y) => { const d = new Date(Date.UTC(y, 0, 1)).getUTCDay(), leap = days(y, 2) === 29; return d === 4 || (leap && d === 3) ? 53 : 52; };
		const num = /^-?(\d+(\.\d+)?|\.\d+)([eE][-+]?\d+)?$/;
		const sanitize = {
			date: (v) => isDate(v) ? v : "",
			time: (v) => isTime(v) ? v : "",
			month: (v) => { const m = /^(\d{4,})-(\d\d)$/.exec(v); return m && +m[1] > 0 && +m[2] >= 1 && +m[2] <= 12 ? v : ""; },
			week: (v) => { const m = /^(\d{4,})-W(\d\d)$/.exec(v); return m && +m[1] > 0 && +m[2] >= 1 && +m[2] <= weeks(+m[1]) ? v : ""; },
			"datetime-local": (v) => {
				const m = /^(\d{4,}-\d\d-\d\d)[T ](.*)$/.exec(v);
				if (!m || !isDate(m[1]) || !isTime(m[2])) return "";
				let t = m[2].replace(/(\.\d*?)0+$/, "$1").replace(/\.$/, "");
				if (t.length === 8 && t.endsWith(":00")) t = t.slice(0, 5);
				return m[1] + "T" + t;
			},
			number: (v) => num.test(v) && isFinite(+v) ? v : "",
			color: (v) => /^#[0-9a-fA-F]{6}$/.test(v) ? v.toLowerCase() : "#000000",
			email: (v) => v.replace(/[\r\n]/g, "").trim(),
			url: (v) => v.replace(/[\r\n]/g, "").trim(),
			range: function (v) {
				const a = this.getAttribute("min") || "", b = this.getAttribute("max") || "";
				const lo = num.test(a) ? +a : 0, hi0 = num.test(b) ? +b : 100, hi = hi0 < lo ? lo : hi0;
				let n = num.test(v) ? +v : lo + (hi - lo) / 2;
				if (n < lo) n = lo;
				if (n > hi) n = hi;
				return String(n);
			},
		};
		for (const t of ["text", "search", "tel", "password"]) sanitize[t] = (v) => v.replace(/[\r\n]/g, "");
		let o = InputP, d;
		while (o && !(d = Object.getOwnPropertyDescriptor(o, "value"))) o = Object.getPrototypeOf(o);
		if (d && d.get && d.set) {
			const clean = (e, v) => { const f = sanitize[e.type]; return f && typeof v === "string" ? f.call(e, v) : v; };
			Object.defineProperty(InputP, "value", { get() { return clean(this, d.get.call(this)); },
				set(v) { d.set.call(this, v === null ? "" : clean(this, String(v))); }, configurable: true, enumerable: true });
		}
	}
	/* (and :valid, :invalid: 0x8000) */
	after(InputP, "checked", 0x8040);
	after(InputP, "value", 0x8100);
	after(protoOf("HTMLTextAreaElement"), "value", 0x8100);
	after(protoOf("HTMLOptionElement"), "selected", 0x8040);
	after(protoOf("HTMLSelectElement"), "value", 0x8000);
	after(protoOf("HTMLSelectElement"), "selectedIndex", 0x8000);
	/* (the element's state, html/webstate.c's, which the user's click clears too) */
	if (InputP) getter(InputP, "indeterminate", function () { return S("is", this, "indeterminate") === true; },
		function (v) { S("indeterminate", this, !!v); });
	/* (Constraint validation: what a control fails is html/webstate.c's, as :valid and :invalid have
	 * it; a script's message, setCustomValidity's, kept here and told there.) */
	const customs = new WeakMap();
	const flags = { valueMissing: 1, typeMismatch: 2, patternMismatch: 4, rangeUnderflow: 8, rangeOverflow: 16, customError: 32, tooLong: 64, tooShort: 128,
		stepMismatch: 512 };
	const vbits = (e) => { const v = S("validity", e); return typeof v === "number" ? v : 0x100; };
	class ValidityState {
		constructor(key, e) { if (key !== flags) throw new TypeError("Illegal constructor"); Object.defineProperty(this, "_e", { value: e }); }
		get valid() { const v = vbits(this._e); return v === 0 || v === 0x100; }
		get badInput() { return false; }
	}
	for (const k of Object.keys(flags)) Object.defineProperty(ValidityState.prototype, k, { get() { const v = vbits(this._e); return v !== 0x100 && (v & flags[k]) !== 0; }, configurable: true, enumerable: true });
	def(G, "ValidityState", ValidityState);
	const messages = [[32, null], [1, "Please fill in this field."], [2, "Please enter a valid value."], [4, "Please match the requested format."], [8, "Value must be greater than or equal to the minimum."], [16, "Value must be less than or equal to the maximum."],
		[64, "Please shorten this text."], [128, "Please lengthen this text."], [512, "Please enter a valid value."]];
	const states = new WeakMap();
	for (const P of [InputP, protoOf("HTMLSelectElement"), protoOf("HTMLTextAreaElement"), protoOf("HTMLButtonElement"), protoOf("HTMLFieldSetElement"), protoOf("HTMLOutputElement")]) {
		if (!P) continue;
		getter(P, "validity", function () { let v = states.get(this); if (!v) states.set(this, v = new ValidityState(flags, this)); return v; });
		getter(P, "willValidate", function () { return vbits(this) !== 0x100 && this.localName !== "fieldset" && this.localName !== "output"; });
		getter(P, "validationMessage", function () {
			const v = vbits(this);
			if (v === 0x100) return "";
			for (const [bit, text] of messages) if (v & bit) return text === null ? customs.get(this) || "" : text;
			return "";
		});
		def(P, "setCustomValidity", function (message) { const m = String(message); if (m) customs.set(this, m); else customs.delete(this); S("custom", this, m !== ""); });
		def(P, "checkValidity", function () {
			const v = this.localName === "fieldset" || this.localName === "output" ? 0x100 : vbits(this);
			if (v === 0 || v === 0x100) return true;
			this.dispatchEvent(new Event("invalid", { cancelable: true }));
			return false;
		});
		def(P, "reportValidity", function () { return this.checkValidity(); });
	}
	/* (details and dialog elements: open; a dialog's methods. Their elements are HTMLElements here.) */
	const isA = (e, name) => e.localName === name;
	getter(HTMLElementP, "open", function () { return isA(this, "details") || isA(this, "dialog") ? this.hasAttribute("open") : undefined; },
		function (v) { if (!isA(this, "details") && !isA(this, "dialog")) return; if (v) this.setAttribute("open", ""); else this.removeAttribute("open"); });
	const returnValues = new WeakMap();
	getter(HTMLElementP, "returnValue", function () { return isA(this, "dialog") ? returnValues.get(this) || "" : undefined; }, function (v) { returnValues.set(this, String(v)); });
	def(HTMLElementP, "show", function () { if (isA(this, "dialog") && !this.hasAttribute("open")) this.setAttribute("open", ""); });
	def(HTMLElementP, "showModal", function () {
		if (!isA(this, "dialog")) return;
		if (this.hasAttribute("open")) { if (!S("is", this, "modal")) throw new DOMException("The dialog is open already", "InvalidStateError"); return; }
		this.setAttribute("open", "");
		S("modal", this, true);
		const f = this.querySelector("[autofocus]") || this.querySelector("button, input:not([type=hidden]), select, textarea, a[href], [tabindex]");
		if (f) f.focus();
	});
	def(HTMLElementP, "close", function (v) { if (!isA(this, "dialog") || !this.hasAttribute("open")) return; if (v !== undefined) returnValues.set(this, String(v)); S("close", this); });
	getter(HTMLElementP, "popover", function () { const v = this.getAttribute("popover"); return v === null ? null : v === "manual" ? "manual" : "auto"; },
		function (v) { if (v === null) this.removeAttribute("popover"); else this.setAttribute("popover", String(v)); });
	const needPopover = (e) => { if (!e.hasAttribute("popover")) throw new DOMException("Not a popover", "NotSupportedError"); };
	def(HTMLElementP, "showPopover", function () { needPopover(this); S("popover", this, true); });
	def(HTMLElementP, "hidePopover", function () { needPopover(this); S("popover", this, false); });
	def(HTMLElementP, "togglePopover", function (force) {
		needPopover(this);
		const on = force === undefined ? !S("is", this, "popover-open") : !!force;
		S("popover", this, on);
		return on;
	});
	def(G, "__ossysRestyleCounts", () => S("counts"));
	def(G, "__ossysLayoutCount", () => S("layouts"));
	def(G, "__ossysKeptCounts", () => S("kept"));
	def(G, "__ossysVisits", () => S("visits"));
}
/* ==== canvas: the 2D context (OSSys; native: paint/canvas2d.c, __ossys.canvas) ==== */
/* getContext("2d") gives a CanvasRenderingContext2D over the element's PlutoVG surface; the context keeps its values
 * here (and their save and restore) and tells the native side what drawing needs. Path2D keeps its commands as
 * numbers. All of it is made when a page first asks for a context or one of the classes, so that a page with no
 * canvas pays only for the stubs. */
{
const HCP = protoOf("HTMLCanvasElement"), HCE = G.HTMLCanvasElement;
if (HCP && N.canvas) {
	const CV = N.canvas;
	/* (canvas2d.c's operations and path commands, by number) */
	const ATTACH = 0, RESIZE = 1, SAVE = 2, RESTORE = 3, COLOR = 4, STYLE_COLOR = 5, STYLE_GRADIENT = 6, STYLE_PATTERN = 7,
		ALPHA = 8, COMPOSITE = 9, LINE = 10, DASH = 11, TRANSFORM = 12, MATRIX = 13, PATH = 14, FILL = 15, STROKE = 16,
		CLIP = 17, POINT = 18, RECT = 19, DRAWIMAGE = 20, GETIMAGE = 21, PUTIMAGE = 22, TEXT = 23, MEASURE = 24, DATAURL = 25, PNG = 26, SHADOW = 27;
	const P_MOVE = 0, P_LINE = 1, P_BEZIER = 2, P_QUAD = 3, P_ARC = 4, P_ELLIPSE = 5, P_RECT = 6, P_ROUNDRECT = 7, P_ARCTO = 8, P_CLOSE = 9, P_NEW = 10;
	const names = ["CanvasRenderingContext2D", "Path2D", "ImageData", "CanvasGradient", "CanvasPattern", "TextMetrics"];
	const contexts = new WeakMap();
	let installed = false;
	const secret = {};
	const stub = (name) => def(HCP, name, function (...a) { install(); return this[name](...a); });
	for (const n of ["getContext", "toDataURL", "toBlob"]) stub(n);
	for (const n of names) Object.defineProperty(G, n, { configurable: true, enumerable: false, get() { install(); return G[n]; }, set(v) { def(G, n, v); } });

	function install() {
	if (installed) return;
	installed = true;
	const dom = (msg, name) => new DOMException(msg, name);
	const colours = new Map();
	const parseColour = (s) => {
		let c = colours.get(s);
		if (c === undefined) {
			c = CV(COLOR, s);
			/* (the space-separated forms: rgb(10 20 30 / 50%)) */
			if (c === null && /^(?:rgb|hsl)a?\([^,]*\)$/i.test(s.trim())) c = CV(COLOR, s.trim().replace(/\s*\/\s*/, " ").replace(/\s+/g, ","));
			if (colours.size > 400) colours.clear();
			colours.set(s, c);
		}
		return c;
	};
	/* (two decimals if they give the same 8-bit alpha, else three, as browsers print it) */
	const alpha = (a) => { const t = +a.toFixed(2); return Math.round(t * 255) === Math.round(a * 255) ? t : +a.toFixed(3); };
	const hex = (v) => (v < 16 ? "0" : "") + v.toString(16);
	const serialise = (c) => (c[3] >= 1 ? "#" + hex(c[0]) + hex(c[1]) + hex(c[2]) : "rgba(" + c[0] + ", " + c[1] + ", " + c[2] + ", " + alpha(c[3]) + ")");
	const finite = (...a) => a.every((v) => Number.isFinite(v));
	const COMP = ["source-over", "source-in", "source-out", "source-atop", "destination-over", "destination-in", "destination-out", "destination-atop", "xor", "copy"];
	const COMP_OTHER = ["lighter", "destination", "source", "multiply", "screen", "overlay", "darken", "lighten", "color-dodge", "color-burn", "hard-light", "soft-light", "difference", "exclusion", "hue", "saturation", "color", "luminosity"];
	const ALIGN = { left: 0, start: 0, center: 1, right: 2, end: 2 };
	const BASE = { alphabetic: 0, top: 1, hanging: 2, middle: 3, ideographic: 4, bottom: 5 };

	/* ---- fonts ---- */
	const SIZES = { "xx-small": 9, "x-small": 10, small: 13, medium: 16, large: 18, "x-large": 24, "xx-large": 32, smaller: 13, larger: 19 };
	const UNITS = { px: 1, pt: 4 / 3, pc: 16, in: 96, cm: 96 / 2.54, mm: 96 / 25.4, em: 16, rem: 16, "%": 0.16, ex: 8, ch: 8 };
	const SERIF = new Set(["serif", "times", "times new roman", "georgia", "garamond", "palatino", "cambria", "book antiqua", "dejavu serif", "baskerville", "didot"]);
	const MONO = new Set(["monospace", "courier", "courier new", "consolas", "menlo", "monaco", "lucida console", "dejavu sans mono", "sf mono", "fira code", "source code pro"]);
	const SANS = new Set(["sans-serif", "arial", "helvetica", "verdana", "tahoma", "segoe ui", "system-ui", "ui-sans-serif", "dejavu sans", "roboto", "inter", "trebuchet ms", "-apple-system", "blinkmacsystemfont"]);
	const CURSIVE = new Set(["cursive", "comic sans ms", "brush script mt", "segoe script"]);
	const FANTASY = new Set(["fantasy", "impact", "papyrus"]);
	const parseFont = (str) => {
		const t = String(str).trim().split(/\s+/);
		let weight = 400, italic = false, i = 0;
		for (; i < t.length; i++) {
			const w = t[i].toLowerCase(), m = /^(\d*\.?\d+)(px|pt|pc|in|cm|mm|em|rem|%|ex|ch)(?:\/\S+)?$/.exec(w);
			if (m) {
				const px = +m[1] * UNITS[m[2]];
				const fam = t.slice(i + 1).join(" ").trim();
				if (!fam || !(px >= 0)) return null;
				let family = 0;
				for (const f of fam.split(",")) {
					const n = f.trim().replace(/^["']|["']$/g, "").toLowerCase();
					if (SERIF.has(n)) { family = 1; break; } if (MONO.has(n)) { family = 2; break; } if (SANS.has(n)) { family = 0; break; }
					if (CURSIVE.has(n)) { family = 3; break; } if (FANTASY.has(n)) { family = 4; break; }
				}
				return { px, weight, italic, family };
			}
			if (w in SIZES && i + 1 < t.length) {
				const f = parseFont(SIZES[w] + "px " + t.slice(i + 1).join(" "));
				if (f) { f.weight = weight; f.italic = italic; }
				return f;
			}
			if (w === "italic" || w === "oblique") italic = true;
			else if (w === "bold" || w === "bolder") weight = 700;
			else if (w === "lighter") weight = 300;
			else if (/^\d+$/.test(w) && +w >= 1 && +w <= 1000) weight = +w;
			else if (w !== "normal" && w !== "small-caps") return null;
		}
		return null;
	};

	/* ---- paths (a Path2D's commands, and the context's calls, share these) ---- */
	const radius = (r, name) => { if (r < 0) throw dom("The radius provided (" + r + ") is negative.", "IndexSizeError"); };
	const corner = (v) => {
		if (typeof v === "number") return [v, v];
		if (v && typeof v === "object") { const x = +v.x, y = v.y === undefined ? x : +v.y; return [x, y]; }
		return [NaN, NaN];
	};
	const pathMethods = {
		moveTo(x, y) { this._p(P_MOVE, +x, +y); },
		lineTo(x, y) { this._p(P_LINE, +x, +y); },
		bezierCurveTo(a, b, c, d, e, f) { this._p(P_BEZIER, +a, +b, +c, +d, +e, +f); },
		quadraticCurveTo(a, b, c, d) { this._p(P_QUAD, +a, +b, +c, +d); },
		arc(x, y, r, s, e, ccw) { if (finite(+r)) radius(+r); this._p(P_ARC, +x, +y, +r, +s, +e, ccw ? 1 : 0); },
		ellipse(x, y, rx, ry, rot, s, e, ccw) { if (finite(+rx, +ry)) { radius(+rx); radius(+ry); } this._p(P_ELLIPSE, +x, +y, +rx, +ry, +rot, +s, +e, ccw ? 1 : 0); },
		rect(x, y, w, h) { this._p(P_RECT, +x, +y, +w, +h); },
		roundRect(x, y, w, h, radii) {
			let l = radii === undefined ? [0] : Array.isArray(radii) ? radii : [radii];
			if (l.length < 1 || l.length > 4) throw new RangeError("Radii must be 1 to 4 values");
			const c = l.map(corner), flat = c.flat();
			if (!finite(+x, +y, +w, +h, ...flat)) return;
			if (flat.some((v) => v < 0)) throw new RangeError("Radius value must be non-negative");
			/* (one value: all; two: top-left and bottom-right, top-right and bottom-left; three; four) */
			const [a, b = a, d = a, e = b] = c.length === 1 ? [c[0]] : c.length === 2 ? [c[0], c[1], c[0], c[1]] : c.length === 3 ? [c[0], c[1], c[2], c[1]] : c;
			this._p(P_ROUNDRECT, +x, +y, +w, +h, a[0], a[1], b[0], b[1], d[0], d[1], e[0], e[1]);
		},
		arcTo(x1, y1, x2, y2, r) { if (finite(+r)) radius(+r); this._p(P_ARCTO, +x1, +y1, +x2, +y2, +r); },
		closePath() { this._p(P_CLOSE); },
	};

	class Path2D {
		constructor(from) {
			this._c = [];
			if (from instanceof Path2D) this._c = from._c.slice();
		}
		_p(cmd, ...a) { if (a.every(Number.isFinite)) this._c.push(cmd, ...a); }
		addPath(other) { if (other instanceof Path2D) this._c.push(...other._c); }
	}
	Object.assign(Path2D.prototype, pathMethods);
	for (const k of Object.keys(pathMethods)) Object.defineProperty(Path2D.prototype, k, { enumerable: false });
	Object.defineProperty(Path2D.prototype, "_p", { enumerable: false });
	Object.defineProperty(Path2D.prototype, "addPath", { enumerable: false });

	/* ---- ImageData, gradients, patterns, metrics ---- */
	class ImageData {
		constructor(a, b, c) {
			let data, w, h;
			if (ArrayBuffer.isView(a) && a instanceof Uint8ClampedArray) {
				w = b >>> 0; data = a;
				if (!w || data.length % (4 * w)) throw dom("The input data length is not a multiple of (4 * width).", "InvalidStateError");
				h = data.length / 4 / w;
				if (c !== undefined && (c >>> 0) !== h) throw dom("The input data length is not equal to (4 * width * height).", "IndexSizeError");
			} else {
				w = a >>> 0; h = b >>> 0;
				if (!w || !h) throw dom("The source width or height is zero.", "IndexSizeError");
				data = new Uint8ClampedArray(w * h * 4);
			}
			Object.defineProperties(this, { width: { value: w, enumerable: true }, height: { value: h, enumerable: true }, data: { value: data, enumerable: true }, colorSpace: { value: "srgb", enumerable: true } });
		}
	}
	class CanvasGradient {
		constructor(s, kind, args) { this._k = kind; this._a = args; this._st = []; this._ver = 0; }
		addColorStop(offset, color) {
			offset = +offset;
			if (!(offset >= 0 && offset <= 1)) throw dom("The provided value (" + offset + ") is outside the range (0.0, 1.0).", "IndexSizeError");
			const c = parseColour(String(color));
			if (!c) throw dom("The value provided ('" + color + "') could not be parsed as a color.", "SyntaxError");
			this._st.push([offset, c]);
			this._ver++;
		}
	}
	class CanvasPattern {
		constructor(s, src, rep) { this._src = src; this._rep = rep; }
		setTransform() { }
	}
	class TextMetrics {
		constructor(w, asc, desc) {
			this.width = w; this.actualBoundingBoxLeft = 0; this.actualBoundingBoxRight = w; this.fontBoundingBoxAscent = asc; this.fontBoundingBoxDescent = desc;
			this.actualBoundingBoxAscent = asc * 0.78; this.actualBoundingBoxDescent = desc * 0.2; this.emHeightAscent = asc; this.emHeightDescent = desc;
			this.hangingBaseline = asc * 0.8; this.alphabeticBaseline = 0; this.ideographicBaseline = -desc;
		}
	}
	const idOf = (canvas) => { const c = contexts.get(canvas); return c ? c._id : CV(ATTACH, canvas); };
	const defaults = () => ({ fs: "#000000", ss: "#000000", fv: 0, sv: 0, alpha: 1, op: "source-over", lw: 1, cap: "butt", join: "miter", miter: 10, dash: [], doff: 0,
		font: "10px sans-serif", F: { px: 10, weight: 400, italic: false, family: 0 }, align: "start", base: "alphabetic", dir: "ltr",
		smooth: true, quality: "low", shadowColor: "rgba(0, 0, 0, 0)", shadowBlur: 0, shadowOffsetX: 0, shadowOffsetY: 0, filter: "none",
		letterSpacing: "0px", wordSpacing: "0px", fontKerning: "auto", fontStretch: "normal", fontVariantCaps: "normal", textRendering: "auto" });
	const rule = (r) => (r === "evenodd" ? 1 : 0);

	class CanvasRenderingContext2D {
		constructor(s, canvas, id) {
			if (s !== secret) throw new TypeError("Illegal constructor");
			this._canvas = canvas; this._id = id; this._s = defaults(); this._stack = [];
		}
		get canvas() { return this._canvas; }
		_reset() { this._s = defaults(); this._stack.length = 0; this._sh = undefined; CV(RESIZE, this._id, this._canvas.width, this._canvas.height); }
		reset() { this._reset(); }
		isContextLost() { return false; }
		getContextAttributes() { return { alpha: true, colorSpace: "srgb", desynchronized: false, willReadFrequently: false }; }
		save() { this._stack.push(Object.assign({}, this._s)); CV(SAVE, this._id); }
		restore() { const s = this._stack.pop(); if (s) { this._s = s; CV(RESTORE, this._id); } }
		/* styles */
		_style(which, v) {
			const s = this._s, id = this._id;
			if (typeof v === "string") {
				const c = parseColour(v);
				if (!c) return;
				CV(STYLE_COLOR, id, which, c[0], c[1], c[2], c[3]);
				if (which) s.ss = serialise(c); else s.fs = serialise(c);
			} else if (v instanceof CanvasGradient || v instanceof CanvasPattern) {
				if (v instanceof CanvasGradient) {
					const st = v._st.slice().sort((a, b) => a[0] - b[0]), flat = [];
					for (const [o, c] of st) flat.push(o, c[0], c[1], c[2], c[3]);
					CV(STYLE_GRADIENT, id, which, v._k, v._a, flat);
				} else if (!CV(STYLE_PATTERN, id, which, v._src, v._rep)) return;
				if (which) { s.ss = v; s.sv = v._ver; } else { s.fs = v; s.fv = v._ver; }
			}
		}
		_sync(which) {
			const s = this._s, v = which ? s.ss : s.fs;
			if (typeof v !== "string" && v instanceof CanvasGradient && v._ver !== (which ? s.sv : s.fv)) this._style(which, v);
			this._shadow();
		}
		/* (the shadow, sent before drawing when it is not what was sent last) */
		_shadow() {
			const s = this._s, key = s.shadowColor + " " + s.shadowBlur + " " + s.shadowOffsetX + " " + s.shadowOffsetY;
			if (key === this._sh) return;
			this._sh = key;
			const c = parseColour(s.shadowColor) || [0, 0, 0, 0];
			CV(SHADOW, this._id, c[0], c[1], c[2], c[3], s.shadowBlur, s.shadowOffsetX, s.shadowOffsetY);
		}
		get fillStyle() { return this._s.fs; } set fillStyle(v) { this._style(0, v); }
		get strokeStyle() { return this._s.ss; } set strokeStyle(v) { this._style(1, v); }
		createLinearGradient(a, b, c, d) { if (!finite(+a, +b, +c, +d)) throw new TypeError("The provided double value is non-finite."); return new CanvasGradient(secret, 0, [+a, +b, +c, +d]); }
		createRadialGradient(a, b, c, d, e, f) {
			if (!finite(+a, +b, +c, +d, +e, +f)) throw new TypeError("The provided double value is non-finite.");
			if (c < 0 || f < 0) throw dom("The radius provided is negative.", "IndexSizeError");
			return new CanvasGradient(secret, 1, [+a, +b, +c, +d, +e, +f]);
		}
		createPattern(img, rep) {
			rep = rep === null || rep === undefined || rep === "" ? "repeat" : String(rep);
			if (!["repeat", "repeat-x", "repeat-y", "no-repeat"].includes(rep)) throw dom("The provided type ('" + rep + "') is not a valid repetition.", "SyntaxError");
			if (img instanceof HCE) return new CanvasPattern(secret, idOf(img), rep === "no-repeat" ? 0 : 1);
			if (img && img.nodeType === 1 && img.localName === "img") return N.imageDrawable(img) ? new CanvasPattern(secret, img, rep === "no-repeat" ? 0 : 1) : null;
			throw new TypeError("The provided value is not of type 'CanvasImageSource'.");
		}
		/* state */
		get globalAlpha() { return this._s.alpha; }
		set globalAlpha(v) { v = +v; if (v >= 0 && v <= 1) { this._s.alpha = v; CV(ALPHA, this._id, v); } }
		get globalCompositeOperation() { return this._s.op; }
		set globalCompositeOperation(v) { v = String(v); const i = COMP.indexOf(v); if (i >= 0 || COMP_OTHER.includes(v)) { this._s.op = v; CV(COMPOSITE, this._id, i); } }
		_line() { const s = this._s; CV(LINE, this._id, s.lw, s.cap === "round" ? 1 : s.cap === "square" ? 2 : 0, s.join === "round" ? 1 : s.join === "bevel" ? 2 : 0, s.miter); }
		get lineWidth() { return this._s.lw; } set lineWidth(v) { v = +v; if (v > 0 && Number.isFinite(v)) { this._s.lw = v; this._line(); } }
		get lineCap() { return this._s.cap; } set lineCap(v) { if (["butt", "round", "square"].includes(v)) { this._s.cap = v; this._line(); } }
		get lineJoin() { return this._s.join; } set lineJoin(v) { if (["miter", "round", "bevel"].includes(v)) { this._s.join = v; this._line(); } }
		get miterLimit() { return this._s.miter; } set miterLimit(v) { v = +v; if (v > 0 && Number.isFinite(v)) { this._s.miter = v; this._line(); } }
		setLineDash(a) {
			a = Array.from(a, Number);
			if (!a.every((v) => Number.isFinite(v) && v >= 0)) return;
			if (a.length % 2) a = a.concat(a);
			this._s.dash = a; CV(DASH, this._id, a.some((v) => v > 0) ? a : [], this._s.doff);
		}
		getLineDash() { return this._s.dash.slice(); }
		get lineDashOffset() { return this._s.doff; } set lineDashOffset(v) { v = +v; if (Number.isFinite(v)) { this._s.doff = v; CV(DASH, this._id, this._s.dash.some((x) => x > 0) ? this._s.dash : [], v); } }
		get imageSmoothingEnabled() { return this._s.smooth; } set imageSmoothingEnabled(v) { this._s.smooth = !!v; }
		get imageSmoothingQuality() { return this._s.quality; } set imageSmoothingQuality(v) { if (["low", "medium", "high"].includes(v)) this._s.quality = v; }
		/* (shadows are drawn; filters are kept and not drawn) */
		get shadowColor() { return this._s.shadowColor; } set shadowColor(v) { const c = parseColour(String(v)); if (c) this._s.shadowColor = serialise(c); }
		get shadowBlur() { return this._s.shadowBlur; } set shadowBlur(v) { v = +v; if (v >= 0 && Number.isFinite(v)) this._s.shadowBlur = v; }
		get shadowOffsetX() { return this._s.shadowOffsetX; } set shadowOffsetX(v) { v = +v; if (Number.isFinite(v)) this._s.shadowOffsetX = v; }
		get shadowOffsetY() { return this._s.shadowOffsetY; } set shadowOffsetY(v) { v = +v; if (Number.isFinite(v)) this._s.shadowOffsetY = v; }
		get filter() { return this._s.filter; } set filter(v) { this._s.filter = String(v); }
		/* transforms */
		scale(x, y) { CV(TRANSFORM, this._id, 0, +x, 0, 0, +y, 0, 0); }
		rotate(a) { a = +a; CV(TRANSFORM, this._id, 0, Math.cos(a), Math.sin(a), -Math.sin(a), Math.cos(a), 0, 0); }
		translate(x, y) { CV(TRANSFORM, this._id, 0, 1, 0, 0, 1, +x, +y); }
		transform(a, b, c, d, e, f) { CV(TRANSFORM, this._id, 0, +a, +b, +c, +d, +e, +f); }
		setTransform(a, b, c, d, e, f) {
			if (a !== null && typeof a === "object") { const m = a; [a, b, c, d, e, f] = [m.a, m.b, m.c, m.d, m.e, m.f]; }
			else if (arguments.length === 0) [a, b, c, d, e, f] = [1, 0, 0, 1, 0, 0];
			CV(TRANSFORM, this._id, 1, +a, +b, +c, +d, +e, +f);
		}
		resetTransform() { CV(TRANSFORM, this._id, 1, 1, 0, 0, 1, 0, 0); }
		getTransform() {
			const m = CV(MATRIX, this._id);
			return typeof G.DOMMatrix === "function" ? new G.DOMMatrix(m) : { a: m[0], b: m[1], c: m[2], d: m[3], e: m[4], f: m[5], m11: m[0], m12: m[1], m21: m[2], m22: m[3], m41: m[4], m42: m[5], is2D: true, isIdentity: m.join() === "1,0,0,1,0,0" };
		}
		/* paths */
		_p(cmd, ...a) { CV(PATH, this._id, cmd, ...a); }
		beginPath() { CV(PATH, this._id, P_NEW); }
		fill(a, b) { const p = a instanceof Path2D; this._sync(0); CV(FILL, this._id, rule(p ? b : a), p ? a._c : undefined); }
		stroke(p) { this._sync(1); CV(STROKE, this._id, 0, p instanceof Path2D ? p._c : undefined); }
		clip(a, b) { const p = a instanceof Path2D; CV(CLIP, this._id, rule(p ? b : a), p ? a._c : undefined); }
		isPointInPath(a, b, c, d) { const p = a instanceof Path2D; return CV(POINT, this._id, +(p ? b : a), +(p ? c : b), rule(p ? d : c), p ? a._c : undefined); }
		isPointInStroke() { return false; }
		/* rectangles */
		fillRect(x, y, w, h) { this._sync(0); CV(RECT, this._id, 0, +x, +y, +w, +h); }
		strokeRect(x, y, w, h) { this._sync(1); CV(RECT, this._id, 1, +x, +y, +w, +h); }
		clearRect(x, y, w, h) { CV(RECT, this._id, 2, +x, +y, +w, +h); }
		/* images and pixels */
		drawImage(img, ...a) {
			let src;
			if (img instanceof HCE) src = idOf(img);
			else if (img && img.nodeType === 1 && img.localName === "img") { if (!N.imageDrawable(img)) return; src = img; }
			else throw new TypeError("The provided value is not of type 'CanvasImageSource'.");
			if (a.length !== 2 && a.length !== 4 && a.length !== 8) throw new TypeError("Failed to execute 'drawImage': " + (a.length + 1) + " arguments is not valid.");
			this._shadow();
			CV(DRAWIMAGE, this._id, 0, src, a.length + 1, ...a.map(Number));
		}
		createImageData(a, b) { return a instanceof ImageData ? new ImageData(a.width, a.height) : new ImageData(Math.abs(a), Math.abs(b)); }
		getImageData(x, y, w, h) {
			x = Math.trunc(x); y = Math.trunc(y); w = Math.trunc(w); h = Math.trunc(h);
			if (!w || !h || !finite(x, y, w, h)) throw dom("The source width or height is zero.", "IndexSizeError");
			if (w < 0) { x += w; w = -w; } if (h < 0) { y += h; h = -h; }
			const buf = CV(GETIMAGE, this._id, x, y, w, h);
			if (!buf) throw dom("The requested area is too large.", "IndexSizeError");
			return new ImageData(new Uint8ClampedArray(buf), w, h);
		}
		putImageData(d, dx, dy, x = 0, y = 0, w = d && d.width, h = d && d.height) {
			if (!(d instanceof ImageData)) throw new TypeError("The provided value is not of type 'ImageData'.");
			[dx, dy, x, y, w, h] = [dx, dy, x, y, w, h].map(Math.trunc);
			if (!finite(dx, dy, x, y, w, h)) return;
			if (w < 0) { x += w; w = -w; } if (h < 0) { y += h; h = -h; }
			const a = d.data, buf = a.byteOffset === 0 && a.byteLength === a.buffer.byteLength ? a.buffer : a.slice().buffer;
			CV(PUTIMAGE, this._id, buf, d.width, d.height, dx, dy, x, y, w, h);
		}
		/* text (filled, or its outline stroked) */
		get font() { return this._s.font; }
		set font(v) { const f = parseFont(v); if (f) { this._s.font = String(v); this._s.F = f; } }
		get textAlign() { return this._s.align; } set textAlign(v) { if (v in ALIGN) this._s.align = v; }
		get textBaseline() { return this._s.base; } set textBaseline(v) { if (v in BASE) this._s.base = v; }
		get direction() { return this._s.dir; } set direction(v) { if (v === "ltr" || v === "rtl" || v === "inherit") this._s.dir = v; }
		get letterSpacing() { return this._s.letterSpacing; } set letterSpacing(v) { this._s.letterSpacing = String(v); }
		get wordSpacing() { return this._s.wordSpacing; } set wordSpacing(v) { this._s.wordSpacing = String(v); }
		get fontKerning() { return this._s.fontKerning; } set fontKerning(v) { this._s.fontKerning = String(v); }
		get fontStretch() { return this._s.fontStretch; } set fontStretch(v) { this._s.fontStretch = String(v); }
		get fontVariantCaps() { return this._s.fontVariantCaps; } set fontVariantCaps(v) { this._s.fontVariantCaps = String(v); }
		get textRendering() { return this._s.textRendering; } set textRendering(v) { this._s.textRendering = String(v); }
		_text(stroke, text, x, y, max) {
			const s = this._s, F = s.F;
			let al = ALIGN[s.align];
			if (s.dir === "rtl" && (s.align === "start" || s.align === "end")) al = 2 - al;
			this._sync(stroke);
			CV(TEXT, this._id, stroke, String(text).replace(/[\t\n\r\f\v]/g, " "), +x, +y, F.px, F.weight, F.italic ? 1 : 0, F.family, al, BASE[s.base], max === undefined ? NaN : +max);
		}
		fillText(text, x, y, max) { this._text(0, text, x, y, max); }
		strokeText(text, x, y, max) { this._text(1, text, x, y, max); }
		measureText(text) { const F = this._s.F, m = CV(MEASURE, String(text), F.px, F.weight, F.italic ? 1 : 0, F.family); return new TextMetrics(m[0], m[1], m[2]); }
	}
	Object.assign(CanvasRenderingContext2D.prototype, pathMethods);
	for (const k of Object.keys(pathMethods)) Object.defineProperty(CanvasRenderingContext2D.prototype, k, { enumerable: false });
	for (const C of [CanvasRenderingContext2D, Path2D, ImageData, CanvasGradient, CanvasPattern, TextMetrics]) def(G, C.name, C);

	/* ---- the element ---- */
	const resetOn = (name) => {
		const d = Object.getOwnPropertyDescriptor(HCP, name);
		const get = d && d.get ? d.get : function () { const v = parseInt(this.getAttribute(name), 10); return v >= 0 ? v : name === "width" ? 300 : 150; };
		const set = d && d.set ? d.set : function (v) { this.setAttribute(name, String(v >>> 0)); };
		Object.defineProperty(HCP, name, { get, set(v) { set.call(this, v); const c = contexts.get(this); if (c) c._reset(); }, configurable: true, enumerable: true });
	};
	resetOn("width"); resetOn("height");
	def(HCP, "getContext", function getContext(type) {
		if (String(type) !== "2d") return null;
		let c = contexts.get(this);
		if (!c) {
			const id = CV(ATTACH, this);
			if (id < 0) return null;
			contexts.set(this, c = new CanvasRenderingContext2D(secret, this, id));
		}
		return c;
	});
	def(HCP, "toDataURL", function toDataURL(type, quality) {
		const id = idOf(this);
		if (!this.width || !this.height || id < 0) return "data:,";
		const jpeg = String(type).toLowerCase() === "image/jpeg";
		const b = CV(DATAURL, id, jpeg ? 1 : 0, typeof quality === "number" && quality >= 0 && quality <= 1 ? Math.round(quality * 99) + 1 : 92);
		return b === null ? "data:," : "data:" + (jpeg ? "image/jpeg" : "image/png") + ";base64," + b;
	});
	def(HCP, "toBlob", function toBlob(callback, type, quality) {
		if (typeof callback !== "function") throw new TypeError("The callback provided as parameter 1 is not a function.");
		const id = idOf(this), jpeg = String(type).toLowerCase() === "image/jpeg";
		const buf = id >= 0 && this.width && this.height ? CV(PNG, id, jpeg ? 1 : 0, typeof quality === "number" && quality >= 0 && quality <= 1 ? Math.round(quality * 99) + 1 : 92) : null;
		setTimeout(() => callback(buf ? blobOf(new Uint8Array(buf), jpeg ? "image/jpeg" : "image/png", Blob) : null), 0);
	});
	}
}
}

/* ---- what pages ask for and test for ------------------------------------------------ */
{
	/* A getter's value, or the one given where it has none (null or undefined: the bindings' empty ones). */
	const orElse = (o, k, v) => {
		let h = o, d;
		while (h && !(d = Object.getOwnPropertyDescriptor(h, k))) h = Object.getPrototypeOf(h);
		try {
			if (!d) Object.defineProperty(o, k, { value: v, writable: true, configurable: true, enumerable: true });
			else if (d.get) Object.defineProperty(h, k, { get() { const r = d.get.call(this); return r == null ? v : r; }, set: d.set, configurable: true, enumerable: d.enumerable });
			else if (d.value == null) Object.defineProperty(h, k, { value: v, writable: true, configurable: true, enumerable: d.enumerable });
		} catch (e) { }
	};
	const langs = Object.freeze(["en-GB", "en"]);
	const noList = Object.freeze(list([]));
	for (const [k, v] of Object.entries({ platform: "OSSys", vendor: "", vendorSub: "", productSub: "20100101", language: "en-GB", languages: langs, onLine: true, maxTouchPoints: 0,
		hardwareConcurrency: 1, webdriver: false, pdfViewerEnabled: false, plugins: noList, mimeTypes: noList })) orElse(nav, k, v);
	/* (The bindings say cookies are off; document.cookie works.) */
	try { Object.defineProperty(nav, "cookieEnabled", { value: true, configurable: true, enumerable: true }); } catch (e) { }
	if (!nav.javaEnabled) def(nav, "javaEnabled", () => false);
	orElse(G, "name", ""); orElse(G, "status", ""); orElse(G, "closed", false);
	getter(G, "event", () => currentEvent, () => { });
	/* (Legacy: performance.navigation, as pages that read how the page was reached do.) */
	def(G.performance, "navigation", Object.freeze({ type: 0, redirectCount: 0, TYPE_NAVIGATE: 0, TYPE_RELOAD: 1, TYPE_BACK_FORWARD: 2, TYPE_RESERVED: 255 }));
	if (G.Document) def(G, "HTMLDocument", G.Document);

	/* The *List interfaces that exist as names (nothing is made of them here: a page asks whether they are there). */
	for (const n of ["ClientRectList", "CSSValueList", "DOMRectList", "DOMStringList", "FileList", "PaintRequestList", "SourceBufferList", "SVGLengthList", "SVGNumberList",
		"SVGPathSegList", "SVGPointList", "SVGStringList", "SVGTransformList", "TouchList"]) if (!(n in G)) {
		const C = function () { throw new TypeError("Illegal constructor"); };
		Object.defineProperty(C, "name", { value: n, configurable: true });
		Object.defineProperty(C.prototype, Symbol.toStringTag, { value: n, configurable: true });
		def(G, n, C);
	}

	/* The init...Event methods of the legacy event objects document.createEvent makes. */
	const setAll = (e, o) => { for (const k in o) def(e, k, o[k]); };
	def(EventP, "initCustomEvent", function (type, bubbles, cancelable, detail) { this.initEvent(type, bubbles, cancelable); setAll(this, { detail: detail === undefined ? null : detail }); });
	def(EventP, "initUIEvent", function (type, bubbles, cancelable, view, detail) { this.initEvent(type, bubbles, cancelable); setAll(this, { view: view || null, detail: detail | 0 }); });
	def(EventP, "initMouseEvent", function (type, bubbles, cancelable, view, detail, screenX, screenY, clientX, clientY, ctrlKey, altKey, shiftKey, metaKey, button, relatedTarget) {
		this.initEvent(type, bubbles, cancelable);
		setAll(this, { view: view || null, detail: detail | 0, screenX: screenX | 0, screenY: screenY | 0, clientX: clientX | 0, clientY: clientY | 0, ctrlKey: !!ctrlKey, altKey: !!altKey,
			shiftKey: !!shiftKey, metaKey: !!metaKey, button: button | 0, relatedTarget: relatedTarget || null });
	});
	def(EventP, "initKeyboardEvent", function (type, bubbles, cancelable, view, key, location, ctrlKey, altKey, shiftKey, metaKey) {
		this.initEvent(type, bubbles, cancelable);
		setAll(this, { view: view || null, key: key === undefined ? "" : String(key), location: location | 0, ctrlKey: !!ctrlKey, altKey: !!altKey, shiftKey: !!shiftKey, metaKey: !!metaKey });
	});
	def(EventP, "initMessageEvent", function (type, bubbles, cancelable, data, origin, lastEventId, source, ports) {
		this.initEvent(type, bubbles, cancelable);
		setAll(this, { data: data === undefined ? null : data, origin: origin === undefined ? "" : String(origin), lastEventId: lastEventId === undefined ? "" : String(lastEventId), source: source || null, ports: ports || [] });
	});

	/* unhandledrejection: what C calls for a rejection nobody handled, before it is put on the console (true: a listener
	 * called preventDefault, so it is not). */
	eventClass("PromiseRejectionEvent", ["promise", "reason"], { promise: null, reason: undefined });
	def(N, "unhandled", function (promise, reason) {
		if (selfReported.has(promise) || (!listenersOf(G, "unhandledrejection", false) && typeof G.onunhandledrejection !== "function")) return false;
		const e = new PromiseRejectionEvent("unhandledrejection", { cancelable: true, promise, reason });
		dispatch(G, e);
		return e.defaultPrevented;
	});

	/* Media elements (html/media.c, over N.media; ADR 0120). The bindings make video and audio elements plain
	 * HTMLElements, so these are on HTMLElement (and on HTMLMediaElement's prototype, if the bindings made one), and
	 * only a video or audio element has them. Everything is the C side's: its state is asked for each time, and its
	 * events are fired there. play()'s promise is settled here, by the events. */
	const isMedia = (e) => e && (e.localName === "video" || e.localName === "audio");
	const MI = (e) => N.media(0, e) || { networkState: 0, readyState: 0, paused: true, ended: false, seeking: false, currentTime: 0, duration: NaN, videoWidth: 0, videoHeight: 0, error: 0, currentSrc: "", volume: 1, muted: false };
	class MediaError {
		constructor(code) { def(this, "code", code); def(this, "message", ["", "aborted", "the media could not be fetched", "the media could not be decoded", "the media's format is not supported"][code] || ""); }
	}
	for (const [k, v] of Object.entries({ MEDIA_ERR_ABORTED: 1, MEDIA_ERR_NETWORK: 2, MEDIA_ERR_DECODE: 3, MEDIA_ERR_SRC_NOT_SUPPORTED: 4 })) { def(MediaError, k, v); def(MediaError.prototype, k, v); }
	if (!G.MediaError) def(G, "MediaError", MediaError);
	class TimeRanges {
		constructor(r) { def(this, "_r", r); }
		get length() { return this._r.length; }
		start(i) { if (!(i >= 0 && i < this._r.length)) throw new DOMException("no such range", "IndexSizeError"); return this._r[i][0]; }
		end(i) { if (!(i >= 0 && i < this._r.length)) throw new DOMException("no such range", "IndexSizeError"); return this._r[i][1]; }
	}
	if (!G.TimeRanges) def(G, "TimeRanges", TimeRanges);
	const mediaWaits = new WeakMap(), mediaHeard = new WeakSet(), mediaErrors = new WeakMap(), mediaRates = new WeakMap();
	const settleMedia = (e, how, error) => {
		const w = mediaWaits.get(e);
		if (!w || !w.length) return;
		mediaWaits.delete(e);
		for (const p of w) if (how) p.resolve(); else p.reject(error);
	};
	const hearMedia = (e) => {
		if (mediaHeard.has(e)) return;
		mediaHeard.add(e);
		e.addEventListener("playing", () => settleMedia(e, true));
		e.addEventListener("pause", () => settleMedia(e, false, new DOMException("The play() request was interrupted by a call to pause().", "AbortError")));
		e.addEventListener("emptied", () => settleMedia(e, false, new DOMException("The play() request was interrupted by a new load request.", "AbortError")));
		e.addEventListener("error", (ev) => { if (ev.target === e) settleMedia(e, false, new DOMException("The media could not be played.", "NotSupportedError")); });
	};
	/* (buffered and seekable: the ranges of time that have arrived, or can be sought to, as the media records them) */
	const mediaRanges = (e, seekable) => {
		if (MI(e).readyState < 1) return new TimeRanges([]);
		const f = N.media(7, e, seekable) || [], r = [];
		for (let k = 0; k + 1 < f.length; k += 2) r.push([f[k], f[k + 1]]);
		return new TimeRanges(r);
	};
	const mediaProps = {
		networkState: [function () { return MI(this).networkState; }],
		readyState: [function () { return MI(this).readyState; }],
		paused: [function () { return MI(this).paused; }],
		ended: [function () { return MI(this).ended; }],
		seeking: [function () { return MI(this).seeking; }],
		duration: [function () { return MI(this).duration; }],
		currentSrc: [function () { return MI(this).currentSrc; }],
		videoWidth: [function () { return this.localName === "video" ? MI(this).videoWidth : undefined; }],
		videoHeight: [function () { return this.localName === "video" ? MI(this).videoHeight : undefined; }],
		error: [function () {
			const c = MI(this).error;
			if (!c) return null;
			const k = mediaErrors.get(this);
			if (k && k.code === c) return k;
			const m = new MediaError(c);
			mediaErrors.set(this, m);
			return m;
		}],
		currentTime: [function () { return MI(this).currentTime; }, function (v) { v = Number(v); if (!isFinite(v)) throw new TypeError("currentTime must be a finite number"); N.media(4, this, v); }],
		volume: [function () { return MI(this).volume; }, function (v) {
			v = Number(v);
			if (!(v >= 0 && v <= 1)) throw new DOMException(`The volume provided (${v}) is outside the range [0, 1].`, "IndexSizeError");
			N.media(5, this, v, MI(this).muted);
		}],
		muted: [function () { return MI(this).muted; }, function (v) { N.media(5, this, MI(this).volume, !!v); }],
		src: [function () { const h = this.getAttribute("src"); if (h === null) return ""; try { return new URL(h, document.baseURI).href; } catch (e) { return h; } },
			function (v) { this.setAttribute("src", String(v)); }],
		poster: [function () { if (this.localName !== "video") return undefined; const h = this.getAttribute("poster"); if (!h) return ""; try { return new URL(h, document.baseURI).href; } catch (e) { return h; } },
			function (v) { this.setAttribute("poster", String(v)); }],
		preload: [function () { const p = (this.getAttribute("preload") || "auto").toLowerCase(); return p === "none" || p === "metadata" ? p : "auto"; }, function (v) { this.setAttribute("preload", String(v)); }],
		crossOrigin: [function () { const c = this.getAttribute("crossorigin"); return c === null ? null : c === "use-credentials" ? c : "anonymous"; },
			function (v) { if (v === null) this.removeAttribute("crossorigin"); else this.setAttribute("crossorigin", String(v)); }],
		playbackRate: [function () { return mediaRates.get(this) || 1; }, function (v) { mediaRates.set(this, Number(v) || 1); this.dispatchEvent(new Event("ratechange")); }],
		defaultPlaybackRate: [function () { return 1; }, function () { }],
		buffered: [function () { return mediaRanges(this, false); }],
		seekable: [function () { return mediaRanges(this, true); }],
		played: [function () { return mediaRanges(this, 2); }],
		textTracks: [function () { return []; }],
		play: [undefined, undefined, function play() {
			const e = this;
			return new Promise((resolve, reject) => {
				const before = MI(e), r = N.media(2, e);
				if (r === 1) {
					setTimeout(() => reject(new DOMException("The element has no supported sources.", "NotSupportedError")), 0);
					return;
				}
				/* (the autoplay choice: sound, or with "never" any playing, waits for the user to act on the page) */
				if (r === 2) {
					setTimeout(() => reject(new DOMException("play() failed because the user didn't interact with the document first.", "NotAllowedError")), 0);
					return;
				}
				if (!before.paused && before.readyState >= 3 && !before.seeking) { setTimeout(resolve, 0); return; }
				hearMedia(e);
				const w = mediaWaits.get(e) || [];
				w.push({ resolve, reject });
				mediaWaits.set(e, w);
			});
		}],
		pause: [undefined, undefined, function pause() { N.media(3, this); }],
		load: [undefined, undefined, function load() { N.media(1, this); }],
		fastSeek: [undefined, undefined, function fastSeek(t) { this.currentTime = t; }],
		canPlayType: [undefined, undefined, function canPlayType(t) { return N.media(6, null, String(t)); }],
		addTextTrack: [undefined, undefined, function addTextTrack() { throw new DOMException("text tracks are not supported", "NotSupportedError"); }],
	};
	const mediaProtos = [HTMLElementP, protoOf("HTMLMediaElement"), protoOf("HTMLVideoElement"), protoOf("HTMLAudioElement")].filter(Boolean);
	for (const P of mediaProtos) {
		for (const [k, [get, set, fn]] of Object.entries(mediaProps)) {
			if (P === HTMLElementP && k in HTMLElementP && !["src"].includes(k)) continue;
			if (fn) {
				Object.defineProperty(fn, "name", { value: k });
				/* (on HTMLElement, a getter: another element has no such method) */
				if (P === HTMLElementP) getter(P, k, function () { return isMedia(this) ? fn : undefined; },
					function (v) { Object.defineProperty(this, k, { value: v, writable: true, configurable: true, enumerable: true }); });
				else if (!(k in P)) def(P, k, fn);
				continue;
			}
			if (P === HTMLElementP && k === "src") continue; /* (img and script have their own) */
			getter(P, k, function () { return isMedia(this) ? get.call(this) : undefined; },
				function (v) { if (isMedia(this)) { if (set) set.call(this, v); } else Object.defineProperty(this, k, { value: v, writable: true, configurable: true, enumerable: true }); });
		}
		for (const k of ["autoplay", "loop", "controls", "defaultMuted", "playsInline", "disableRemotePlayback"]) {
			const a = k === "defaultMuted" ? "muted" : k.toLowerCase();
			if (P === HTMLElementP && k in HTMLElementP) continue;
			getter(P, k, function () { return isMedia(this) ? this.hasAttribute(a) : undefined; },
				function (v) { if (isMedia(this)) { if (v) this.setAttribute(a, ""); else this.removeAttribute(a); } else Object.defineProperty(this, k, { value: v, writable: true, configurable: true, enumerable: true }); });
		}
		for (const [k, v] of Object.entries({ NETWORK_EMPTY: 0, NETWORK_IDLE: 1, NETWORK_LOADING: 2, NETWORK_NO_SOURCE: 3, HAVE_NOTHING: 0, HAVE_METADATA: 1, HAVE_CURRENT_DATA: 2, HAVE_FUTURE_DATA: 3, HAVE_ENOUGH_DATA: 4 }))
			if (P !== HTMLElementP && !(k in P)) def(P, k, v);
	}
	/* (src on a media element: HTMLElement's prototype holds no src, so a media element's own is found here) */
	if (!("src" in HTMLElementP)) getter(HTMLElementP, "src", function () { return isMedia(this) ? mediaProps.src[0].call(this) : undefined; },
		function (v) { if (isMedia(this)) mediaProps.src[1].call(this, v); else Object.defineProperty(this, "src", { value: v, writable: true, configurable: true, enumerable: true }); });
	/* (a media element's src set, or a source child added, starts its loading again, as a box rebuilt does for one
	 * that has a box; the record of what was loaded keeps the two from loading it twice) */
	{
		const setAttr = HTMLElementP.setAttribute;
		def(HTMLElementP, "setAttribute", function setAttribute(n, v) {
			setAttr.call(this, n, v);
			if ((n === "src" || String(n).toLowerCase() === "src") && isMedia(this)) N.media(1, this);
		});
	}
	if (!G.Audio) {
		const A = function Audio(src) { const a = document.createElement("audio"); a.setAttribute("preload", "auto"); if (src !== undefined) a.setAttribute("src", String(src)); return a; };
		if (protoOf("HTMLAudioElement")) A.prototype = protoOf("HTMLAudioElement");
		def(G, "Audio", A);
	}

	/* Media Source Extensions (html/mse.c, over N.mse; ADR 0149): MediaSource, SourceBuffer and SourceBufferList,
	 * made when a page first asks the window for one of them (until then each is an accessor that makes them), so a
	 * page that never does pays for none of it. The frames, their ranges and the element's side are the C side's;
	 * here are the objects, their checks and their events. An append is parsed at once, inside appendBuffer; its
	 * events (updatestart, then update or error, then updateend) come in a task after, with `updating` true until
	 * then. */
	{
		let made = null;
		const make = () => {
			if (made) return made;
			const M = (...a) => N.mse(...a);
			const sources = new Map();
			const fire = (t, type) => t.dispatchEvent(new Event(type));
			const invalid = (m) => new DOMException(m, "InvalidStateError");
			const ranges = (f) => { const r = []; for (let k = 0; f && k + 1 < f.length; k += 2) r.push([f[k], f[k + 1]]); return new TimeRanges(r); };
			let building = false;
			class SourceBufferList extends Target {
				constructor() { if (!building) throw new TypeError("Illegal constructor"); super(); def(this, "_a", []); for (const k of ["onaddsourcebuffer", "onremovesourcebuffer"]) this[k] = null; }
				get length() { return this._a.length; }
				item(i) { return this._a[i]; }
				[Symbol.iterator]() { return this._a[Symbol.iterator](); }
				_set(a, type) {
					for (let i = 0; i < this._a.length; i++) delete this[i];
					this._a = a;
					a.forEach((b, i) => Object.defineProperty(this, i, { value: b, configurable: true, enumerable: true }));
					setTimeout(() => fire(this, type), 0);
				}
			}
			class SourceBuffer extends Target {
				constructor(ms, id) {
					if (!building) throw new TypeError("Illegal constructor");
					super();
					def(this, "_ms", ms); def(this, "_id", id); def(this, "_updating", false); def(this, "_run", 0); def(this, "_started", true);
					for (const k of ["onupdatestart", "onupdate", "onupdateend", "onerror", "onabort"]) this[k] = null;
				}
				_live(what) {
					if (!this._ms) throw invalid(`Failed to ${what}: this SourceBuffer has been removed from its MediaSource.`);
					if (this._updating) throw invalid(`Failed to ${what}: this SourceBuffer is still processing an append or a remove.`);
				}
				_state() { return (this._ms && M(9, this._id)) || [0, 0, Infinity, false, false, 0]; }
				/* (an append or a remove on an ended source opens it again) */
				_open() { const ms = this._ms; if (ms._state === "ended") { M(12, ms._id, 1); ms._state = "open"; setTimeout(() => fire(ms, "sourceopen"), 0); } }
				/* (the events of an operation, in a task: updatestart, then the rest unless abort() came between) */
				_events(then) {
					const n = ++this._run;
					this._updating = true;
					this._started = false;
					setTimeout(() => {
						if (this._run !== n) return;
						this._started = true;
						fire(this, "updatestart");
						if (this._run !== n || !this._updating) return;
						this._updating = false;
						then();
					}, 0);
				}
				get updating() { return this._updating; }
				get buffered() { if (!this._ms) throw invalid("Failed to read 'buffered': this SourceBuffer has been removed from its MediaSource."); return ranges(M(6, this._id)); }
				get mode() { return this._state()[3] ? "sequence" : "segments"; }
				set mode(v) {
					v = String(v);
					if (v !== "segments" && v !== "sequence") return;
					this._live("set 'mode'");
					this._open();
					if (M(8, this._id, 3, v === "sequence" ? 1 : 0) === 1) throw invalid("Failed to set 'mode': a media segment is being parsed.");
				}
				get timestampOffset() { return this._state()[0]; }
				set timestampOffset(v) {
					v = Number(v);
					if (!isFinite(v)) throw new TypeError("Failed to set 'timestampOffset': the value is not finite.");
					this._live("set 'timestampOffset'");
					this._open();
					if (M(8, this._id, 0, v) === 1) throw invalid("Failed to set 'timestampOffset': a media segment is being parsed.");
				}
				get appendWindowStart() { return this._state()[1]; }
				set appendWindowStart(v) {
					v = Number(v);
					this._live("set 'appendWindowStart'");
					if (!(v >= 0 && v < this._state()[2])) throw new TypeError("Failed to set 'appendWindowStart': the value is out of range.");
					M(8, this._id, 1, v);
				}
				get appendWindowEnd() { return this._state()[2]; }
				set appendWindowEnd(v) {
					v = Number(v);
					this._live("set 'appendWindowEnd'");
					if (!(v > this._state()[1])) throw new TypeError("Failed to set 'appendWindowEnd': the value is out of range.");
					M(8, this._id, 2, v);
				}
				appendBuffer(data) {
					if (!(data instanceof ArrayBuffer) && !ArrayBuffer.isView(data)) throw new TypeError("Failed to execute 'appendBuffer' on 'SourceBuffer': an ArrayBuffer or a view of one is required.");
					this._live("execute 'appendBuffer' on 'SourceBuffer'");
					this._open();
					/* (room is made by letting go of what is behind the playhead; with none to be had, the page must remove) */
					if (M(4, this._id, data.byteLength) === 1) throw new DOMException("Failed to execute 'appendBuffer' on 'SourceBuffer': the SourceBuffer is full, and cannot free space to append additional buffers.", "QuotaExceededError");
					const failed = M(5, this._id, data) === 1, ms = this._ms;
					this._events(() => {
						if (failed) { fire(this, "error"); fire(this, "updateend"); ms._end(2); return; }
						ms._active();
						fire(this, "update");
						fire(this, "updateend");
					});
				}
				abort() {
					if (!this._ms) throw invalid("Failed to execute 'abort' on 'SourceBuffer': this SourceBuffer has been removed from its MediaSource.");
					if (this._ms._state !== "open") throw invalid("Failed to execute 'abort' on 'SourceBuffer': the MediaSource is not open.");
					if (this._removing) throw invalid("Failed to execute 'abort' on 'SourceBuffer': a remove is in progress.");
					if (this._updating) {
						const started = this._started;
						this._run++;
						this._updating = false;
						setTimeout(() => { if (!started) fire(this, "updatestart"); fire(this, "abort"); fire(this, "updateend"); }, 0);
					}
					M(13, this._id);
				}
				remove(start, end) {
					start = Number(start); end = Number(end);
					this._live("execute 'remove' on 'SourceBuffer'");
					const d = this._ms.duration;
					if (isNaN(d)) throw new TypeError("Failed to execute 'remove' on 'SourceBuffer': the duration is not set.");
					if (!(start >= 0 && start <= d)) throw new TypeError("Failed to execute 'remove' on 'SourceBuffer': the start is out of range.");
					if (!(end > start)) throw new TypeError("Failed to execute 'remove' on 'SourceBuffer': the end is not after the start.");
					this._open();
					M(7, this._id, start, end);
					def(this, "_removing", true);
					this._events(() => { this._removing = false; fire(this, "update"); fire(this, "updateend"); });
				}
				changeType(type) {
					type = String(type);
					if (type === "") throw new TypeError("Failed to execute 'changeType' on 'SourceBuffer': the type is empty.");
					this._live("execute 'changeType' on 'SourceBuffer'");
					if (!M(14, type)) throw new DOMException(`Failed to execute 'changeType' on 'SourceBuffer': the type provided ('${type}') is not supported.`, "NotSupportedError");
					this._open();
					M(15, this._id, type);
				}
			}
			class MediaSource extends Target {
				constructor() {
					super();
					const id = M(0);
					if (!id) throw new DOMException("Failed to construct 'MediaSource'.", "NotSupportedError");
					def(this, "_id", id); def(this, "_state", "closed"); def(this, "_url", null);
					building = true;
					try { def(this, "_all", new SourceBufferList()); def(this, "_on", new SourceBufferList()); } finally { building = false; }
					for (const k of ["onsourceopen", "onsourceended", "onsourceclose"]) this[k] = null;
					sources.set(id, this);
				}
				get sourceBuffers() { return this._all; }
				get activeSourceBuffers() { return this._on; }
				get readyState() { return this._state; }
				get duration() { return this._state === "closed" ? NaN : M(10, this._id); }
				set duration(v) {
					v = Number(v);
					if (isNaN(v) || v < 0) throw new TypeError("Failed to set 'duration' on 'MediaSource': the value is negative or not a number.");
					this._quiet("set 'duration' on 'MediaSource'");
					if (M(10, this._id, v) === 1) throw invalid("Failed to set 'duration' on 'MediaSource': it is before what is buffered; remove that first.");
				}
				_quiet(what) {
					if (this._state !== "open") throw invalid(`Failed to ${what}: the MediaSource is not open.`);
					if (this._all._a.some((b) => b._updating)) throw invalid(`Failed to ${what}: a SourceBuffer is still processing an append or a remove.`);
				}
				/* (the buffers that have had their initialisation segment are the active ones) */
				_active() {
					const on = this._all._a.filter((b) => b._state()[4]);
					if (on.length !== this._on._a.length) this._on._set(on, "addsourcebuffer");
				}
				_end(how) {
					if (this._state === "closed") return;
					M(11, this._id, how);
					this._state = "ended";
					setTimeout(() => { if (this._state === "ended") fire(this, "sourceended"); }, 0);
				}
				addSourceBuffer(type) {
					type = String(type);
					if (type === "") throw new TypeError("Failed to execute 'addSourceBuffer' on 'MediaSource': the type is empty.");
					if (!M(14, type)) throw new DOMException(`Failed to execute 'addSourceBuffer' on 'MediaSource': the type provided ('${type}') is not supported.`, "NotSupportedError");
					if (this._state !== "open") throw invalid("Failed to execute 'addSourceBuffer' on 'MediaSource': the MediaSource is not open.");
					const id = M(2, this._id, type);
					if (!(id > 0)) throw new DOMException("Failed to execute 'addSourceBuffer' on 'MediaSource': no more SourceBuffers can be added.", "QuotaExceededError");
					building = true;
					let b;
					try { b = new SourceBuffer(this, id); } finally { building = false; }
					this._all._set(this._all._a.concat(b), "addsourcebuffer");
					return b;
				}
				removeSourceBuffer(b) {
					if (!this._all._a.includes(b)) throw new DOMException("Failed to execute 'removeSourceBuffer' on 'MediaSource': the SourceBuffer is not this MediaSource's.", "NotFoundError");
					if (b._updating) { b._run++; b._updating = false; const started = b._started; setTimeout(() => { if (!started) fire(b, "updatestart"); fire(b, "abort"); fire(b, "updateend"); }, 0); }
					M(3, b._id);
					b._ms = null;
					if (this._on._a.includes(b)) this._on._set(this._on._a.filter((x) => x !== b), "removesourcebuffer");
					this._all._set(this._all._a.filter((x) => x !== b), "removesourcebuffer");
				}
				endOfStream(error) {
					if (error !== undefined && error !== "network" && error !== "decode") throw new TypeError(`Failed to execute 'endOfStream' on 'MediaSource': '${error}' is not a valid end of stream error.`);
					this._quiet("execute 'endOfStream' on 'MediaSource'");
					this._end(error === "network" ? 1 : error === "decode" ? 2 : 0);
				}
				static isTypeSupported(type) { return !!M(14, String(type)); }
				static get canConstructInDedicatedWorker() { return false; }
			}
			/* (The element took the source, or let go of it: from the C side, in the order of the element's events.) */
			def(N, "sourceEvent", function (id, name) {
				const ms = sources.get(id);
				if (!ms) return;
				if (name === "sourceopen") ms._state = "open";
				else if (name === "sourceclose") {
					ms._state = "closed";
					for (const b of ms._all._a) { b._ms = null; b._run++; b._updating = false; }
					if (ms._on._a.length) ms._on._set([], "removesourcebuffer");
					if (ms._all._a.length) ms._all._set([], "removesourcebuffer");
				}
				fire(ms, name);
			});
			/* (URL.createObjectURL(mediaSource), and revokeObjectURL(u): the address a media element is given as its src) */
			sourceURL = (ms, revoke) => {
				if (revoke) { for (const m of sources.values()) if (m._url === revoke) { m._url = null; M(1, m._id, null); } return null; }
				if (!(ms instanceof MediaSource)) return null;
				const u = `blob:${G.location.origin}/${G.crypto.randomUUID()}`;
				ms._url = u;
				M(1, ms._id, u);
				return u;
			};
			for (const C of [MediaSource, SourceBuffer, SourceBufferList]) Object.defineProperty(C.prototype, Symbol.toStringTag, { value: C.name, configurable: true });
			return (made = { MediaSource, SourceBuffer, SourceBufferList });
		};
		/* YouTube's player is the one place they are not offered. With a MediaSource it takes its adaptive stream,
		 * which YouTube stops after about half a minute for a client it has no attestation from (WebDog claims to be
		 * nothing it is not, so has none), and the player then shows nothing; without one it plays its single file,
		 * which goes on. WEBDOG_MSE_YOUTUBE in the environment offers them there too, for trying it again. ADR 0149. */
		let offered = true;
		try { if (/(^|\.)youtube(-nocookie)?\.com$/.test(G.location.hostname) && !N.mse(16)) offered = false; } catch (e) { }
		if (offered) for (const name of ["MediaSource", "SourceBuffer", "SourceBufferList"])
			Object.defineProperty(G, name, { configurable: true, enumerable: false,
				get() { return make()[name]; },
				set(v) { Object.defineProperty(G, name, { value: v, writable: true, configurable: true, enumerable: false }); } });
	}

	/* The document: what a page reads of it that the bindings leave out. */
	getter(DocumentP, "firstElementChild", function () { return this.documentElement; });
	getter(DocumentP, "lastElementChild", function () { return this.documentElement; });
	getter(DocumentP, "childElementCount", function () { return this.documentElement ? 1 : 0; });
	orElse(DocumentP, "contentType", "text/html");
	orElse(DocumentP, "designMode", "off");
	orElse(DocumentP, "lastModified", (() => { const d = new Date(), z = (n) => String(n).padStart(2, "0"); return `${z(d.getMonth() + 1)}/${z(d.getDate())}/${d.getFullYear()} ${z(d.getHours())}:${z(d.getMinutes())}:${z(d.getSeconds())}`; })());

	/* document.styleSheets: the style elements and the linked style sheets, in the order of the document. A style
	 * element's sheet has its rules (cut from its text as new CSSStyleSheet() cuts them: each rule's text, its
	 * selector, and its kind); a linked one has none here (its text is NetSurf's). Rules inserted or deleted are
	 * written back to the element. */
	const sheetOfEl = new WeakMap();
	const ruleType = (c) => (c[0] !== "@" ? 1 : /^@import/i.test(c) ? 3 : /^@media/i.test(c) ? 4 : /^@font-face/i.test(c) ? 5 : /^@page/i.test(c) ? 6 : /^@(-\w+-)?keyframes/i.test(c) ? 7 : /^@supports/i.test(c) ? 12 : 1);
	const ruleOf = (c, sheet) => ({ cssText: c, type: ruleType(c), selectorText: c[0] === "@" ? undefined : c.slice(0, c.indexOf("{")).trim(), parentStyleSheet: sheet });
	class DocumentSheet {
		constructor(el) { def(this, "ownerNode", el); def(this, "_text", null); def(this, "_rules", []); this.disabled = false; }
		get cssRules() {
			const el = this.ownerNode;
			if (el.localName === "style") {
				const text = el.textContent;
				if (text !== this._text) {
					const s = new CSSStyleSheet(); s.replaceSync(text);
					this._text = text;
					this._rules = s.cssRules.map((r) => ruleOf(r.cssText, this));
				}
			}
			return this._rules;
		}
		get rules() { return this.cssRules; }
		get href() { return this.ownerNode.localName === "link" ? this.ownerNode.href || null : null; }
		get title() { return this.ownerNode.getAttribute("title"); }
		get parentStyleSheet() { return null; }
		get ownerRule() { return null; }
		get type() { return "text/css"; }
		get media() { const m = this.ownerNode.getAttribute("media") || ""; return { mediaText: m, length: m ? 1 : 0 }; }
		insertRule(rule, index) {
			const r = this.cssRules; index = index === undefined ? 0 : index >>> 0;
			if (index > r.length) throw new DOMException("insertRule: index out of range", "IndexSizeError");
			r.splice(index, 0, ruleOf(String(rule).trim(), this));
			this._write();
			return index;
		}
		deleteRule(index) { const r = this.cssRules; if ((index >>> 0) >= r.length) throw new DOMException("deleteRule: index out of range", "IndexSizeError"); r.splice(index >>> 0, 1); this._write(); }
		addRule(sel, style, index) { return this.insertRule(`${sel} { ${style} }`, index === undefined ? this.cssRules.length : index); }
		removeRule(index) { this.deleteRule(index || 0); }
		_write() { if (this.ownerNode.localName !== "style") return; const text = this._rules.map((r) => r.cssText).join("\n"); this._text = text; this.ownerNode.textContent = text; }
	}
	Object.setPrototypeOf(DocumentSheet.prototype, CSSStyleSheet.prototype);
	const sheetOf = (el) => { let s = sheetOfEl.get(el); if (!s) sheetOfEl.set(el, s = new DocumentSheet(el)); return s; };
	const isSheetLink = (e) => /(^|\s)stylesheet(\s|$)/i.test(e.getAttribute("rel") || "");
	getter(DocumentP, "styleSheets", function () {
		return list([...this.querySelectorAll("style, link[rel]")].filter((e) => (e.localName === "style" ? !e.hasAttribute("data-ossys-adopted") : isSheetLink(e))).map(sheetOf));
	});
	for (const n of ["HTMLStyleElement", "HTMLLinkElement"]) {
		const P = protoOf(n);
		if (P) getter(P, "sheet", function () { return this.isConnected && (this.localName === "style" || isSheetLink(this)) ? sheetOf(this) : null; });
	}

	/* Elements of other namespaces (SVG, MathML) have a style too, as the ones of HTML do. */
	/* (An on... property with no handler is null, where the bindings say undefined.) */
	for (const P of [HTMLElementP, Document.prototype]) for (const k of Object.getOwnPropertyNames(P)) {
		const d = k.startsWith("on") && Object.getOwnPropertyDescriptor(P, k);
		if (d && d.get && d.configurable) getter(P, k, function () { const h = d.get.call(this); return h === undefined ? null : h; }, d.set);
	}
	if (!("style" in ElementP)) { const d = Object.getOwnPropertyDescriptor(HTMLElementP, "style"); if (d) getter(ElementP, "style", d.get, d.set); }
	/* The node interfaces a polyfill walks (nothing makes one: a document of HTML has no CDATA sections). */
	for (const [n, base] of [["CDATASection", "Text"], ["ProcessingInstruction", "CharacterData"]]) if (!G[n]) {
		const C = function () { throw new TypeError("Illegal constructor"); };
		Object.defineProperty(C, "name", { value: n, configurable: true });
		C.prototype = Object.create(protoOf(base) || NodeP);
		def(C.prototype, "constructor", C);
		Object.defineProperty(C.prototype, Symbol.toStringTag, { value: n, configurable: true });
		def(G, n, C);
	}

	/* select and option: the bindings give a select its value and little else. */
	const SelectP = protoOf("HTMLSelectElement"), OptionP = protoOf("HTMLOptionElement");
	if (SelectP) {
		const optionsOf = (s) => { const r = []; for (const c of s.children) { if (c.localName === "option") r.push(c); else if (c.localName === "optgroup") for (const o of c.children) if (o.localName === "option") r.push(o); } return r; };
		/* (A select showing one option has one selected: the first not disabled, when none was chosen.) */
		/* (unless a script left it with none: selectedIndex -1, or a value no option has) */
		const chosen = (s, o) => { const c = o.filter((x) => x.selected); if (c.length || s.multiple || o.length === 0 || s.size > 1 || N.state("nonechosen", s)) return c; const f = o.find((x) => !x.disabled); return f ? [f] : []; };
		/* (selectedIndex and value: the option chosen selected, the others not, none if none; the select told once,
		 * not each option, and with no reset of its selectedness: html_state_select_set) */
		const optionSelected = OptionP && Object.getOwnPropertyDescriptor(OptionP, "selected");
		const choose = (s, i) => {
			const o = optionsOf(s), set = optionSelected && optionSelected.set ? (x, v) => optionSelected.set.call(x, v) : (x, v) => { x.selected = v; };
			selectQuiet++;
			try { for (let k = 0; k < o.length; k++) if (k !== i && o[k].selected) set(o[k], false); if (o[i]) set(o[i], true); } finally { selectQuiet--; }
			N.state("changed", s, 0x8000);
		};
		const indexIn = (s, o) => { const c = chosen(s, o); return c.length ? o.indexOf(c[0]) : -1; };
		getter(SelectP, "options", function () {
			const s = this, a = list(optionsOf(s));
			def(a, "selectedIndex", indexIn(s, a));
			def(a, "add", (el, before) => s.add(el, before));
			def(a, "remove", (i) => s.remove(i));
			return a;
		});
		getter(SelectP, "length", function () { return optionsOf(this).length; });
		getter(SelectP, "selectedIndex", function () { return indexIn(this, optionsOf(this)); },
			function (i) { choose(this, Number(i)); });
		getter(SelectP, "value", function () { const c = chosen(this, optionsOf(this)); return c.length ? c[0].value : ""; },
			function (v) { v = String(v); choose(this, optionsOf(this).findIndex((x) => x.value === v)); });
		getter(SelectP, "selectedOptions", function () { return list(chosen(this, optionsOf(this))); });
		getter(SelectP, "size", function () { return parseInt(this.getAttribute("size"), 10) || 0; }, function (v) { this.setAttribute("size", String(v >>> 0)); });
		def(SelectP, "item", function (i) { return optionsOf(this)[i] || null; });
		def(SelectP, "namedItem", function (n) { return namedItem.call(optionsOf(this), n); });
		def(SelectP, "add", function (el, before) {
			const ref = typeof before === "number" ? optionsOf(this)[before] || null : before || null;
			(ref && ref.parentNode ? ref.parentNode : this).insertBefore(el, ref);
		});
		const removeSelf = ElementP.remove;
		def(SelectP, "remove", function (i) { if (arguments.length === 0) { if (removeSelf) removeSelf.call(this); else if (this.parentNode) this.parentNode.removeChild(this); } else { const o = optionsOf(this)[i >>> 0]; if (o) o.parentNode.removeChild(o); } });
		if (OptionP) {
			getter(OptionP, "index", function () { let s = this.parentNode; if (s && s.localName === "optgroup") s = s.parentNode; return s && s.localName === "select" ? optionsOf(s).indexOf(this) : 0; });
			getter(OptionP, "form", function () { return this.closest("form"); });
		}
	}
}

/* ---- a window for every frame ---------------------------------------------------------- */

/* A frame that is in the tree has a window and a document as it goes in, though NetSurf makes its browser window
 * only when the layout comes (and none for one with no src). Until it has one (and for good where it never will),
 * that is the initial about:blank document of the frame: a realm of its own, a new QuickJS context in this runtime with
 * its own Object, Function, Array, eval... over this window's DOM (the constructors and functions of this page's
 * window, found through its prototype), and a document of its own, of this page's origin. It is not drawn.
 *
 * Three kinds of frame have no address of their own: one with a srcdoc attribute (NetSurf is given its markup as
 * about:srcdoc/<n>, a document of this page's origin whose base is this page's address; srcdoc wins over src, and a
 * changed attribute is a new document), and one with no src or src="about:blank", which keeps the realm and nothing
 * more (no window of NetSurf's, which costs a page's worth of memory) until a script has put something into its
 * document. Then, once that script's turn is over, the realm document's markup is kept as about:srcdoc/<n> too
 * and named by the frame's wd-doc attribute, and the frame is drawn from it: contentWindow and contentDocument
 * answer the realm until that window has its page, and after that the page's own (a script that kept the realm's
 * document and writes into it later writes where nothing shows; one that asks again writes where it is drawn). */
const initialOf = new WeakMap();
function frameKind(el) {
	if (el.hasAttribute("srcdoc")) return "srcdoc";
	const src = (el.getAttribute("src") || "").trim();
	/* (one a link's or a form's target has sent a page to is as one with an address) */
	return (src === "" || /^about:blank(?:[?#]|$)/i.test(src)) && !N.frameNamed(el) ? "empty" : "src";
}
function isRemote(w) { for (const r of remotes.values()) if (r === w) return true; return false; }
function contentWindowOf(el) {
	const w = N.frameWindow(el);
	if (w !== null && !(typeof w === "number" && frameKind(el) !== "src")) return windowOf(w);
	return initialWindow(el);
}
function initialWindow(el) {
	if (!el.isConnected) return null;
	let w = initialOf.get(el);
	if (!w) {
		initialOf.set(el, w = frameRealm(el));
		/* (A frame with no src is complete at once, as a browser's is.) */
		if (frameKind(el) === "empty") setTimeout(() => { try { el.dispatchEvent(new Event("load")); } catch (e) { reportError(e); } }, 0);
	}
	if (frameKind(el) === "empty") keepRealm(el, w);
	return w;
}
/* What the realm document holds, as a document's markup. */
const realmDocs = new WeakSet(), realmChecks = new WeakSet(), realmKept = new WeakMap();
const blankMarkup = serialise(G.document.implementation.createHTMLDocument().documentElement);
function keepRealm(el, w) {
	if (realmChecks.has(el)) return;
	realmChecks.add(el);
	setTimeout(() => {
		realmChecks.delete(el);
		const fw = N.frameWindow(el);
		if (!el.isConnected || frameKind(el) !== "empty" || (fw !== null && typeof fw === "object")) return;
		const doc = w.document;
		flushWrites(doc);
		const markup = serialise(doc.documentElement);
		if (markup === blankMarkup || markup === realmKept.get(el)) return;
		realmKept.set(el, markup);
		el.setAttribute("wd-doc", String(N.srcdoc("<!DOCTYPE html>" + markup, G.document.baseURI)));
	}, 0);
}
/* The load event of a frame's element, from the frame's page (NetSurf's own, for those with an address). */
/* A label's control activated, from html/webstate.c (a click on the label, the user's or its click()'s): its click(). */
def(N, "activate", function (el) { try { el.click(); } catch (e) { reportError(e); } });
def(N, "frameLoad", function (el) {
	if (frameKind(el) === "empty") return;
	try { el.dispatchEvent(new Event("load")); } catch (e) { reportError(e); }
});
for (const P of [protoOf("HTMLIFrameElement")]) if (P) getter(P, "srcdoc", function () { return this.getAttribute("srcdoc") || ""; }, function (v) { this.setAttribute("srcdoc", String(v)); });

/* document.open, write, writeln and close. While a page is being parsed its own write goes to the parser (the
 * bindings'); otherwise (a frame's document, or one a script has opened) the text is kept until the document is
 * closed (or the script's turn is over) and then replaces what the document held, its scripts run (not in a realm). */
const writes = new WeakMap(), nativeWrite = Object.getOwnPropertyDescriptor(DocumentP, "write") || { value() { } }, nativeWriteln = Object.getOwnPropertyDescriptor(DocumentP, "writeln") || { value() { } };
function fillDocument(doc, text) {
	filled.set(doc, text);
	/* (Written as a whole document, its head's elements go to the head and its body's attributes to the body.) */
	text = String(text).replace(/^\s*<!doctype[^>]*>/i, "");
	let head = "", attrs = null;
	const h = /<head(?:\s[^>]*)?>([\s\S]*?)<\/head\s*>/i.exec(text);
	if (h) { head = h[1]; text = text.replace(h[0], ""); }
	const b = /<body((?:\s[^>]*)?)>/i.exec(text);
	if (b) { attrs = b[1]; text = text.replace(b[0], ""); }
	text = text.replace(/<\/?(?:html|body)(?:\s[^>]*)?>/gi, "");
	if (!doc.head && doc.documentElement) doc.documentElement.insertBefore(doc.createElement("head"), doc.documentElement.firstChild);
	if (doc.head) doc.head.innerHTML = head;
	let body = doc.body;
	if (!body) { body = doc.createElement("body"); doc.documentElement.appendChild(body); }
	for (const a of Array.from(body.attributes)) body.removeAttribute(a.name);
	if (attrs) for (const m of attrs.matchAll(/([^\s=\/]+)(?:\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s"'>]+)))?/g)) body.setAttribute(m[1], m[2] ?? m[3] ?? m[4] ?? "");
	body.innerHTML = text;
	if (realmDocs.has(doc)) return;
	for (const old of Array.from(doc.querySelectorAll("script"))) {
		const sc = doc.createElement("script");
		for (const a of Array.from(old.attributes)) sc.setAttribute(a.name, a.value);
		sc.text = old.text;
		old.parentNode.replaceChild(sc, old);
	}
}
const filled = new WeakMap();
function flushWrites(doc) { if (writes.has(doc) && filled.get(doc) !== writes.get(doc)) fillDocument(doc, writes.get(doc)); }
function writeInto(doc, args, nl) {
	if (doc === document && (readyState === "loading" || G.top === G)) return (nl ? nativeWriteln : nativeWrite).value.apply(doc, args);
	if (!writes.has(doc)) { writes.set(doc, ""); fillDocument(doc, ""); }
	writes.set(doc, writes.get(doc) + args.map(String).join("") + (nl ? "\n" : ""));
	setTimeout(() => flushWrites(doc), 0);
}
def(DocumentP, "write", function write(...args) { writeInto(this, args, false); });
def(DocumentP, "writeln", function writeln(...args) { writeInto(this, args, true); });
def(DocumentP, "open", function open() {
	if (arguments.length > 1) return G.open(...arguments);
	if (this === document && readyState === "loading") return this;
	writes.set(this, "");
	fillDocument(this, "");
	return this;
});
def(DocumentP, "close", function close() {
	if (!writes.has(this)) return;
	flushWrites(this);
	writes.delete(this);
});
function frameRealm(el) {
	const w = N.realm(), doc = G.document.implementation.createHTMLDocument();
	realmDocs.add(doc);
	const through = new Proxy(G, {
		get(t, k) {
			const v = Reflect.get(G, k);
			return typeof v === "function" && typeof k === "string" && /^[a-z]/.test(k) ? v.bind(G) : v;
		},
		has(t, k) { return k in G; },
	});
	Object.setPrototypeOf(w, through);
	const events = new Target();
	/* (A script that sends the empty frame somewhere: it is a frame with that address from then on.) */
	const go = (u) => { u = new URL(String(u), G.document.baseURI).href; if (!/^(about:blank|javascript:)/i.test(u)) el.setAttribute("src", u); };
	const own = {
		window: w, self: w, frames: w, parent: G, top: G.top, document: doc, frameElement: el, opener: null, length: 0, closed: false, name: el.getAttribute("name") || "",
		addEventListener: events.addEventListener.bind(events), removeEventListener: events.removeEventListener.bind(events), dispatchEvent: events.dispatchEvent.bind(events),
		postMessage(data, o) { const origin = G.location.origin; setTimeout(() => events.dispatchEvent(new MessageEvent("message", { data: cloneIn(data), origin, source: G, ports: [] })), 0); },
		focus() { }, blur() { }, close() { }, stop() { },
		location: Object.freeze({ get href() { return "about:blank"; }, set href(u) { go(u); }, protocol: "about:", host: "", hostname: "", port: "", pathname: "blank", search: "", hash: "", origin: G.location.origin,
			toString() { return "about:blank"; }, assign: go, replace: go, reload() { } }),
	};
	for (const k in own) Object.defineProperty(w, k, { value: own[k], writable: true, configurable: true, enumerable: false });
	Object.defineProperty(doc, "defaultView", { value: w, configurable: true });
	/* (its document's too: without one of its own it had the page's, which a script then sent away) */
	Object.defineProperty(doc, "location", { get() { return own.location; }, set: go, configurable: true });
	return w;
}
function cloneIn(data) { try { return data === undefined ? undefined : JSON.parse(JSON.stringify(data)); } catch (e) { throw new DOMException("The message could not be cloned.", "DataCloneError"); } }

/* ==== images: as scripts expect them (OSSys; native: paint/image_load.c, __ossys.image) ==== */
/* An img element loads whether or not it is in the page: setting its src starts a fetch of the element's own
 * (a record in the native side, freed with the node) unless the page has a box for it, and load and error come
 * once for each source that settles, for the page's images too. complete, naturalWidth and the rest ask the
 * native side, which knows the record's state or the box's object; a hidden or not yet laid out image that is
 * asked about starts its own fetch. Nothing is made for an image no script touches. */
{
const HIP = protoOf("HTMLImageElement"), IM = N.image;
if (HIP && IM) {
	const INFO = 0, LOAD = 1, RESET = 2, CHOOSE = 3;
	/* [address, density] of what the element shows (its src, or the candidate its srcset and picture choose), or null:
	 * the page's own choice (html/img_choose.c), so that a script's questions and the page's boxes agree */
	const pick = (img) => IM(CHOOSE, img);
	/* [state, width, height]: -1 no source, 0 not loading (so it starts), 1 loading, 2 loaded, 3 broken; the size
	 * is the picture's own divided by its density */
	const state = (img) => {
		const c = pick(img);
		if (!c) return [-1, 0, 0];
		const s = c[0];
		let i = IM(INFO, img, s);
		if (i[0] === 0) { IM(LOAD, img, s, s); i = IM(INFO, img, s); }
		if (i[0] === 2 && c[1] !== 1) i = [2, Math.round(i[1] / c[1]), Math.round(i[2] / c[1])];
		return i;
	};
	N.imageDrawable = (img) => {
		const i = state(img);
		if (i[0] === 3) throw new DOMException("The HTMLImageElement provided is in the 'broken' state.", "InvalidStateError");
		return i[0] === 2;
	};
	const reflect = (name, attr, dflt) => { if (!Object.getOwnPropertyDescriptor(HIP, name)) getter(HIP, name, function () { const v = this.getAttribute(attr || name); return v === null ? dflt : v; }, function (v) { this.setAttribute(attr || name, String(v)); }); };
	/* (a new source: what was known is forgotten, and an image that is not in the page, or has no box yet, starts its own fetch) */
	const sourceSet = (img) => {
		const c = pick(img), s = c ? c[0] : null;
		IM(RESET, img, s || "");
		if (!c) { if (img.getAttribute("src") === "" && !img.hasAttribute("srcset")) setTimeout(() => { if (img.getAttribute("src") === "") img.dispatchEvent(new Event("error")); }, 0); }
		else if (!img.isConnected) IM(LOAD, img, s, s);
		else setTimeout(() => { const d = pick(img); if (d && d[0] === s && IM(INFO, img, s)[0] === 0) IM(LOAD, img, s, s); }, 0);
	};
	const setAttr = Object.getPrototypeOf(HIP).setAttribute;
	def(HIP, "setAttribute", function setAttribute(n, v) { setAttr.call(this, n, v); n = String(n).toLowerCase(); if (n === "src" || n === "srcset" || n === "sizes") sourceSet(this); });
	/* (a source of a picture changed: the page builds the part with its img again, and that chooses; an image not in the
	 * page chooses here) */
	const HSP = protoOf("HTMLSourceElement");
	if (HSP) {
		const setSrcAttr = Object.getPrototypeOf(HSP).setAttribute;
		def(HSP, "setAttribute", function setAttribute(n, v) {
			setSrcAttr.call(this, n, v);
			const p = this.parentNode;
			if (p && p.localName === "picture" && !this.isConnected) for (const i of p.children) if (i.localName === "img") sourceSet(i);
		});
		for (const n of ["srcset", "sizes", "media", "type"]) if (n === "srcset" || n === "sizes" || !Object.getOwnPropertyDescriptor(HSP, n)) getter(HSP, n, function () { const v = this.getAttribute(n); return v === null ? "" : v; }, function (v) { this.setAttribute(n, String(v)); });
	}
	getter(HIP, "complete", function () { const i = state(this); return i[0] === -1 || i[0] >= 2; });
	getter(HIP, "naturalWidth", function () { const i = state(this); return i[0] === 2 ? i[1] : 0; });
	getter(HIP, "naturalHeight", function () { const i = state(this); return i[0] === 2 ? i[2] : 0; });
	getter(HIP, "currentSrc", function () { const c = pick(this); return c ? c[0] : ""; });
	for (const n of ["srcset", "sizes"]) getter(HIP, n, function () { const v = this.getAttribute(n); return v === null ? "" : v; }, function (v) { this.setAttribute(n, String(v)); });
	for (const [n, k] of [["width", "offsetWidth"], ["height", "offsetHeight"]]) {
		const d = Object.getOwnPropertyDescriptor(HIP, n);
		if (d && d.get) getter(HIP, n, function () {
			const a = d.get.call(this);
			if (a > 0 && a < 0x7fffffff) return a;
			const r = this.isConnected ? this[k] : 0;
			if (r) return r;
			const i = state(this);
			return i[0] === 2 ? i[n === "width" ? 1 : 2] : 0;
		}, d.set);
	}
	reflect("loading", "loading", "eager"); reflect("decoding", "decoding", "auto"); reflect("crossOrigin", "crossorigin", null); reflect("referrerPolicy", "referrerpolicy", "");
	def(HIP, "decode", function decode() {
		const img = this;
		return new Promise((res, rej) => {
			const fail = () => rej(new DOMException("The source image cannot be decoded.", "EncodingError"));
			const i = state(img);
			if (i[0] === 2) return res();
			if (i[0] === -1 || i[0] === 3) return fail();
			const off = () => { img.removeEventListener("load", ok); img.removeEventListener("error", bad); };
			const ok = () => { off(); res(); }, bad = () => { off(); fail(); };
			img.addEventListener("load", ok); img.addEventListener("error", bad);
		});
	});
	if (G.Image) G.Image.prototype = HIP;
	/* createImageBitmap: a canvas of its own holding a copy, which drawImage and createPattern take as they do a canvas. */
	class ImageBitmap { static [Symbol.hasInstance](o) { return !!o && o._ib === true; } }
	def(G, "ImageBitmap", ImageBitmap);
	def(G, "createImageBitmap", function createImageBitmap(src, sx, sy, sw, sh) {
		/* (A Blob is decoded as an image is: through an object URL.) */
		if (src instanceof G.Blob) return new Promise((res, rej) => {
			const u = URL.createObjectURL(src), img = new G.Image();
			img.onload = () => { URL.revokeObjectURL(u); res(createImageBitmap(img, sx, sy, sw, sh)); };
			img.onerror = () => { URL.revokeObjectURL(u); rej(new DOMException("The source image could not be decoded.", "InvalidStateError")); };
			img.src = u;
		});
		return new Promise((res, rej) => {
			const bad = (m, n) => rej(new DOMException(m, n));
			let w, h;
			if (src instanceof G.HTMLImageElement) {
				const i = state(src);
				if (i[0] !== 2) return bad("The image source is not fully loaded.", "InvalidStateError");
				w = i[1]; h = i[2];
			} else if (src instanceof G.HTMLCanvasElement || (src && src._ib)) { w = src.width; h = src.height; }
			else if (typeof G.ImageData === "function" && src instanceof G.ImageData) { w = src.width; h = src.height; }
			else return rej(new TypeError("The provided value is not of type 'ImageBitmapSource'."));
			const crop = typeof sw === "number" && typeof sh === "number";
			const cw = crop ? Math.abs(sw) : w, ch = crop ? Math.abs(sh) : h;
			if (!(cw > 0 && ch > 0)) return bad("The crop rectangle has no area.", "IndexSizeError");
			const c = document.createElement("canvas"), x = c.getContext("2d");
			c.width = cw; c.height = ch;
			if (src instanceof G.ImageData) x.putImageData(src, crop ? -sx : 0, crop ? -sy : 0);
			else if (crop) x.drawImage(src, sx, sy, cw, ch, 0, 0, cw, ch);
			else x.drawImage(src, 0, 0);
			def(c, "_ib", true);
			def(c, "close", function () { this.width = 0; this.height = 0; });
			res(c);
		});
	});
}
}

/* ==== (OSSys) document.fonts: the document's FontFaceSet, and FontFace ====
 * Asked of the page's web fonts (html/webfont.c, through N.fonts): load() fetches the faces a font names and settles
 * when they have come, check() says whether text in it can be drawn without fetching, and ready settles once the page
 * is laid out and no face is coming. The set holds the FontFaces scripts add (the @font-face rules' faces are asked
 * about but not listed); a FontFace from url() sources or from bytes (given as a data: URL) is used by text while it
 * is in the set. Until a load is waited for nothing is timed. */
{
const NONE = 0, UNLOADED = 1, LOADING = 2, LOADED = 3, FAILED = 4;
const STATUS = ["unloaded", "unloaded", "loading", "loaded", "error"];
const GENERIC = /^(serif|sans-serif|monospace|cursive|fantasy|system-ui|ui-[a-z-]+|emoji|math|fangsong|-apple-system|blinkmacsystemfont)$/i;
const setT = G.setTimeout;
/* (Loads being waited for: each a function that says whether it has settled; looked at every 50 ms while any is.) */
const waiting = new Set();
let polling = false;
const poll = () => {
	polling = false;
	for (const f of [...waiting]) { let done = true; try { done = f(); } catch (e) { reportError(e); } if (done) waiting.delete(f); }
	if (waiting.size && !polling) { polling = true; setT(poll, 50); }
};
const wait = (f) => { if (f()) return; waiting.add(f); if (!polling) { polling = true; setT(poll, 50); } };
/* The CSS font shorthand: { families, weight, italic }, or null if it is not one. */
const SIZE = /^(?:[\d.]+(?:px|pt|pc|in|cm|mm|q|em|rem|ex|ch|vw|vh|vmin|vmax|%)|0|xx-small|x-small|small|medium|large|x-large|xx-large|xxx-large|smaller|larger)(?:\/\S+)?$/i;
const parseFont = (str) => {
	const t = String(str).trim().replace(/\s*\/\s*/g, "/").split(/\s+/);
	let weight = 400, italic = false, i = 0;
	for (; i < t.length && !SIZE.test(t[i]); i++) {
		const w = t[i].toLowerCase();
		if (w === "italic" || w === "oblique") italic = true;
		else if (w === "bold" || w === "bolder") weight = 700;
		else if (w === "lighter") weight = 100;
		else if (/^\d+$/.test(w) && +w >= 1 && +w <= 1000) weight = +w;
		else if (!/^(normal|small-caps|-?[\d.]+deg|(ultra-|extra-|semi-)?(condensed|expanded))$/.test(w)) return null;
	}
	if (i >= t.length - 1) return null;
	const families = [], rest = t.slice(i + 1).join(" ");
	const re = /\s*(?:"((?:[^"\\]|\\.)*)"|'((?:[^'\\]|\\.)*)'|([^,"']+))\s*(,|$)/gy;
	let m;
	while (re.lastIndex < rest.length && (m = re.exec(rest))) {
		const f = (m[1] ?? m[2] ?? m[3].trim().replace(/\s+/g, " "));
		if (!f) return null;
		families.push(f);
		if (!m[4]) break;
	}
	return families.length && re.lastIndex >= rest.length ? { families, weight, italic } : null;
};
const syntax = (font) => new DOMException("Could not resolve '" + font + "' as a font.", "SyntaxError");
const descriptor = (o, k, d) => (o && o[k] !== undefined ? String(o[k]) : d);
const weights = (w) => {
	const n = String(w).trim().toLowerCase().split(/\s+/).map((x) => (x === "normal" ? 400 : x === "bold" ? 700 : +x));
	return n.every((x) => x >= 1 && x <= 1000) ? [n[0], n[1] ?? n[0]] : [400, 400];
};
const DISPLAY = { auto: 0, block: 1, swap: 2, fallback: 3, optional: 4 };
class FontFace {
	constructor(family, source, descriptors) {
		def(this, "_family", String(family));
		def(this, "_d", { style: descriptor(descriptors, "style", "normal"), weight: descriptor(descriptors, "weight", "normal"),
			stretch: descriptor(descriptors, "stretch", "normal"), unicodeRange: descriptor(descriptors, "unicodeRange", "U+0-10FFFF"),
			featureSettings: descriptor(descriptors, "featureSettings", "normal"), variationSettings: descriptor(descriptors, "variationSettings", "normal"),
			display: descriptor(descriptors, "display", "auto"), ascentOverride: descriptor(descriptors, "ascentOverride", "normal"),
			descentOverride: descriptor(descriptors, "descentOverride", "normal"), lineGapOverride: descriptor(descriptors, "lineGapOverride", "normal") });
		def(this, "_urls", []); def(this, "_id", 0); def(this, "_status", "unloaded");
		let ok, ko;
		def(this, "_loaded", new Promise((a, b) => { ok = a; ko = b; }));
		this._loaded.catch(() => { });
		def(this, "_settle", (st) => {
			if (this._status === "loaded" || this._status === "error") return;
			if (st === LOADED) { this._status = "loaded"; ok(this); }
			else if (st === FAILED || st === NONE) { this._status = "error"; ko(new DOMException("A network error occurred.", "NetworkError")); }
		});
		if (typeof source === "string") {
			for (const m of source.matchAll(/url\(\s*(?:"((?:[^"\\]|\\.)*)"|'((?:[^'\\]|\\.)*)'|([^)\s]*))\s*\)/g))
				try { this._urls.push(new URL(m[1] ?? m[2] ?? m[3], document.baseURI).href); } catch (e) { }
			if (!this._urls.length) { this._status = "error"; ko(new DOMException("The source provided ('" + source + "') could not be parsed as a value list.", "SyntaxError")); }
		} else if (source instanceof ArrayBuffer || ArrayBuffer.isView(source)) {
			const b = source instanceof ArrayBuffer ? new Uint8Array(source) : new Uint8Array(source.buffer, source.byteOffset, source.byteLength);
			let bin = "";
			for (let i = 0; i < b.length; i += 0x8000) bin += String.fromCharCode.apply(null, b.subarray(i, i + 0x8000));
			this._urls.push("data:font/ttf;base64," + btoa(bin));
			this.load();
		} else {
			this._status = "error"; ko(new TypeError("Failed to construct 'FontFace': The source provided is not a string, ArrayBuffer or ArrayBufferView."));
		}
	}
	get family() { return this._family; }
	set family(v) { this._family = String(v); }
	get status() { return this._status; }
	get loaded() { return this._loaded; }
	/* (Its face on the native side, made once the document can have web fonts: until then 0.) */
	_native() {
		if (!this._id && this._urls.length && N.fonts(1) !== -2) {
			const [lo, hi] = weights(this._d.weight);
			this._id = N.fonts(2, this._family, lo, hi, /italic|oblique/i.test(this._d.style), DISPLAY[this._d.display] ?? 0, ...this._urls);
			if (this._id && fontSet && fontSet._faces.has(this)) N.fonts(5, this._id, true);
		}
		return this._id;
	}
	load() {
		if (this._status !== "unloaded") return this._loaded;
		if (!this._urls.length) { this._settle(FAILED); return this._loaded; }
		this._status = "loading";
		wait(() => {
			if (!this._native()) return false;
			const st = N.fonts(3, this._id, true);
			this._settle(st);
			return st !== LOADING && st !== UNLOADED;
		});
		return this._loaded;
	}
}
for (const k of ["style", "weight", "stretch", "unicodeRange", "featureSettings", "variationSettings", "display", "ascentOverride", "descentOverride", "lineGapOverride"])
	getter(FontFace.prototype, k, function () { return this._d[k]; }, function (v) { this._d[k] = String(v); });
def(G, "FontFace", FontFace);
/* (A face of the document's @font-face rules that a load found: described by what was asked.) */
const ruleFace = (family, f) => {
	const ff = new FontFace(family, "url(about:blank)", { weight: String(f.weight), style: f.italic ? "italic" : "normal" });
	ff._status = "loaded";
	return ff;
};
let fontSet = null;
class FontFaceSet extends Target {
	constructor() {
		super();
		def(this, "_faces", new Set()); def(this, "_ready", null); def(this, "_done", false);
		this.onloading = null; this.onloadingdone = null; this.onloadingerror = null;
	}
	get status() { return N.fonts(1) === 0 && document.readyState === "complete" ? "loaded" : "loading"; }
	get ready() {
		if (this._ready && this._done && N.fonts(1) > 0) this._ready = null;
		if (!this._ready) {
			let ok;
			this._done = false;
			def(this, "_ready", new Promise((a) => { ok = a; }));
			wait(() => {
				if (document.readyState !== "complete" || N.fonts(1) !== 0) return false;
				this._done = true;
				ok(this);
				const e = new Event("loadingdone");
				e.fontfaces = [];
				this.dispatchEvent(e);
				if (typeof this.onloadingdone === "function") try { this.onloadingdone(e); } catch (err) { reportError(err); }
				return true;
			});
		}
		return this._ready;
	}
	get size() { return this._faces.size; }
	add(face) {
		if (!(face instanceof FontFace)) throw new TypeError("Failed to execute 'add' on 'FontFaceSet': parameter 1 is not of type 'FontFace'.");
		if (!this._faces.has(face)) { this._faces.add(face); if (face._native()) N.fonts(5, face._id, true); }
		return this;
	}
	delete(face) {
		if (!this._faces.delete(face)) return false;
		if (face._id) N.fonts(5, face._id, false);
		return true;
	}
	clear() { for (const f of [...this._faces]) this.delete(f); }
	has(face) { return this._faces.has(face); }
	forEach(cb, self) { for (const f of [...this._faces]) cb.call(self, f, f, this); }
	values() { return this._faces.values(); }
	keys() { return this._faces.values(); }
	entries() { return this._faces.entries(); }
	[Symbol.iterator]() { return this._faces.values(); }
	load(font, text) {
		const f = parseFont(font);
		if (!f) return Promise.reject(syntax(font));
		return new Promise((ok, ko) => wait(() => {
			const got = [];
			let coming = false, failed = false;
			for (const family of f.families) {
				if (GENERIC.test(family)) continue;
				const own = [...this._faces].find((x) => x._family.toLowerCase() === family.toLowerCase());
				const st = N.fonts(0, family, f.weight, f.italic, true);
				if (st === LOADING || st === UNLOADED) coming = true;
				else if (st === FAILED) failed = true;
				else if (st === LOADED) got.push(own && own._status === "loaded" ? own : ruleFace(family, f));
				if (own && own._status === "unloaded") own.load();
			}
			if (coming) return false;
			if (failed && !got.length) ko(new DOMException("A network error occurred.", "NetworkError"));
			else ok(got);
			return true;
		}));
	}
	check(font, text) {
		const f = parseFont(font);
		if (!f) throw syntax(font);
		for (const family of f.families) {
			if (GENERIC.test(family)) continue;
			const st = N.fonts(0, family, f.weight, f.italic, false);
			if (st === UNLOADED || st === LOADING) return false;
		}
		return true;
	}
}
def(G, "FontFaceSet", FontFaceSet);
getter(DocumentP, "fonts", function () { return this === document ? (fontSet || (fontSet = new FontFaceSet())) : null; });
}

/* ==== (OSSys) platform: what pages' own checks found wrong, and WEBDOG_TRACE ==== */
{
	/* HTMLFormElement's submit(): the form submitted as it is now, without a submit event, on the next turn (N.formSubmit).
	 * (The bindings' own does nothing.) */
	const FP = protoOf("HTMLFormElement");
	if (FP) def(FP, "submit", function submit() { N.formSubmit(this); });

	/* textContent: an element or fragment with no text in it has "" (the bindings give undefined), a document or doctype null. */
	const tc = Object.getOwnPropertyDescriptor(NodeP, "textContent");
	if (tc && tc.get) Object.defineProperty(NodeP, "textContent", { get() { const v = tc.get.call(this); return v !== undefined ? v : this.nodeType === 9 || this.nodeType === 10 ? null : ""; }, set: tc.set, configurable: true, enumerable: tc.enumerable });

	/* A document no parser made (createHTMLDocument, DOMParser, a frame's initial about:blank) is complete. */
	const rs = Object.getOwnPropertyDescriptor(DocumentP, "readyState");
	if (rs && rs.get) getter(DocumentP, "readyState", function () { return this === document ? rs.get.call(this) : "complete"; });

	/* navigator's attributes are the Navigator interface's accessors, as in browsers, not the object's own. */
	const NP = Object.getPrototypeOf(nav);
	if (NP && NP !== Object.prototype) for (const k of Object.getOwnPropertyNames(nav)) {
		const d = Object.getOwnPropertyDescriptor(nav, k);
		if (!d.configurable) continue;
		const v = d.value;
		const acc = d.get ? { get: d.get, set: d.set } : typeof v === "function" ? null : { get: Object.getOwnPropertyDescriptor({ get [k]() { return v; } }, k).get, set: undefined };
		try {
			Object.defineProperty(NP, k, acc ? { ...acc, configurable: true, enumerable: true } : { value: v, writable: true, configurable: true, enumerable: true });
			delete nav[k];
		} catch (e) { }
	}

	/* MutationObserver, from the mutation events libdom dispatches for every change (DOMNodeInserted and -Removed,
	 * DOMAttrModified, DOMCharacterDataModified; N.mutationInfo gives what the bindings leave out): a listener on each
	 * observed node, in the capturing phase, sees what happens at it and under it; each event makes the records of
	 * every registration it concerns, delivered to each observer together in a microtask. Nothing is listened to until
	 * a node is observed. */
	const regsOf = new WeakMap(), MUTATIONS = ["DOMNodeInserted", "DOMNodeRemoved", "DOMAttrModified", "DOMCharacterDataModified"];
	/* (A record's lists are made when first read: most callbacks read one of them, or none.) */
	const nodeList = (a) => list(a);
	class MutationRecord {
		#added; #removed; #a = null; #r = null;
		constructor(o) {
			this.type = o.type; this.target = o.target; this.#added = o.added; this.#removed = o.removed;
			this.previousSibling = o.previousSibling || null; this.nextSibling = o.nextSibling || null;
			this.attributeName = o.attributeName || null; this.attributeNamespace = null; this.oldValue = o.oldValue === undefined ? null : o.oldValue;
		}
		get addedNodes() { return this.#a || (this.#a = nodeList(this.#added ? [this.#added] : [])); }
		get removedNodes() { return this.#r || (this.#r = nodeList(this.#removed ? [this.#removed] : [])); }
	}
	const pending = new Set();
	let flushing = false;
	const flush = () => {
		flushing = false;
		last = null;
		for (const mo of [...pending]) {
			pending.delete(mo);
			const r = mo.takeRecords();
			if (r.length) try { mo._cb.call(mo, r, mo); } catch (e) { reportError(e); }
		}
	};
	const queue = (mo, rec) => {
		mo._q.push(new MutationRecord(rec));
		pending.add(mo);
		if (!flushing) { flushing = true; Promise.resolve().then(flush); }
	};
	/* (The same mutation reaches each observed node it passes, in an event object of its own each time: one that is the
	 * last one seen again is passed over. No two changes in a row can look alike: a node removed is not in its parent to
	 * be removed again, and an attribute's old value is the last one's new value.) */
	let last = null;
	const onMutation = (e) => {
		const node = e.target, type = e.type;
		if (!node || node.nodeType === 2) return;
		const info0 = type === "DOMAttrModified" || type === "DOMCharacterDataModified" ? N.mutationInfo(e) : null;
		const sig = [type, node, node.parentNode, info0 && info0[0], info0 && info0[1], info0 && info0[2]];
		if (last && last.every((x, i) => x === sig[i])) return;
		last = sig;
		if (!flushing) { flushing = true; Promise.resolve().then(flush); }
		let at, rec, info = null;
		if (type === "DOMNodeInserted" || type === "DOMNodeRemoved") {
			at = node.parentNode;
			if (!at) return;
			const added = type === "DOMNodeInserted";
			rec = { type: "childList", target: at, added: added ? node : null, removed: added ? null : node, previousSibling: node.previousSibling, nextSibling: node.nextSibling };
		} else if (type === "DOMAttrModified") {
			info = info0;
			if (!info || info[0] === null) return;
			at = node;
			rec = { type: "attributes", target: node, attributeName: info[0], oldValue: info[2] === 2 ? null : info[1] };
		} else {
			info = info0;
			at = node;
			rec = { type: "characterData", target: node, oldValue: info ? info[1] : null };
		}
		const done = new Set();
		for (let a = at, own = true; a; a = parentOrHost(a), own = false) {
			const regs = regsOf.get(a);
			if (regs) for (const [mo, o] of regs) {
				if (done.has(mo) || (!own && !o.subtree)) continue;
				if (rec.type === "childList" ? !o.childList : rec.type === "attributes" ? !o.attributes || (o.attributeFilter && !o.attributeFilter.includes(rec.attributeName)) : !o.characterData) continue;
				done.add(mo);
				const keep = rec.type === "attributes" ? o.attributeOldValue : rec.type === "characterData" ? o.characterDataOldValue : true;
				queue(mo, keep ? rec : { ...rec, oldValue: null });
			}
		}
	};
	def(G, "MutationRecord", MutationRecord);
	def(G, "MutationObserver", class MutationObserver {
		constructor(cb) {
			if (typeof cb !== "function") throw new TypeError("Failed to construct 'MutationObserver': parameter 1 is not of type 'MutationCallback'.");
			def(this, "_cb", cb); def(this, "_q", []); def(this, "_nodes", new Set());
		}
		observe(target, options) {
			if (!target || typeof target.nodeType !== "number") throw new TypeError("Failed to execute 'observe' on 'MutationObserver': parameter 1 is not of type 'Node'.");
			const o = Object.assign({}, options);
			if ((o.attributeOldValue !== undefined || o.attributeFilter !== undefined) && o.attributes === undefined) o.attributes = true;
			if (o.characterDataOldValue !== undefined && o.characterData === undefined) o.characterData = true;
			if (!o.childList && !o.attributes && !o.characterData) throw new TypeError("Failed to execute 'observe' on 'MutationObserver': The options object must set at least one of 'attributes', 'characterData', or 'childList' to true.");
			if (o.attributeOldValue && !o.attributes) throw new TypeError("Failed to execute 'observe' on 'MutationObserver': The options object may only set 'attributeOldValue' to true when 'attributes' is true or not present.");
			if (o.attributeFilter && !o.attributes) throw new TypeError("Failed to execute 'observe' on 'MutationObserver': The options object may only set 'attributeFilter' when 'attributes' is true or not present.");
			if (o.characterDataOldValue && !o.characterData) throw new TypeError("Failed to execute 'observe' on 'MutationObserver': The options object may only set 'characterDataOldValue' to true when 'characterData' is true or not present.");
			const reg = { childList: !!o.childList, attributes: !!o.attributes, characterData: !!o.characterData, subtree: !!o.subtree, attributeOldValue: !!o.attributeOldValue,
				characterDataOldValue: !!o.characterDataOldValue, attributeFilter: o.attributeFilter ? Array.from(o.attributeFilter, String) : null };
			let regs = regsOf.get(target);
			if (!regs) {
				regsOf.set(target, regs = new Map());
				for (const t of MUTATIONS) addListener.call(target, t, onMutation, true);
			}
			regs.set(this, reg);
			this._nodes.add(target);
		}
		disconnect() {
			for (const n of this._nodes) {
				const regs = regsOf.get(n);
				if (!regs) continue;
				regs.delete(this);
				if (regs.size === 0) { regsOf.delete(n); for (const t of MUTATIONS) removeListener.call(n, t, onMutation, true); }
			}
			this._nodes.clear();
			this._q.length = 0;
			pending.delete(this);
		}
		takeRecords() { const r = this._q.slice(); this._q.length = 0; return r; }
	});

	/* What observes sizes, and what is in view, looks after each layout (N.watch: soon after, all at once), when the
	 * window's size changes and when something is scrolled. */
	const observing = new Set();
	const watch = (o, on) => {
		const had = observing.size;
		if (on) observing.add(o); else observing.delete(o);
		if (on) N.watch(true); else if (had && !observing.size) N.watch(false);
	};
	N.observers = () => { for (const o of [...observing]) o._look(); };
	const look = () => { if (observing.size) N.watch(true); };
	G.addEventListener("resize", look);
	N.scrolled = (doc, ...els) => {
		for (const el of els) if (el && el.isConnected) el.dispatchEvent(new Event("scroll"));
		if (doc) document.dispatchEvent(new Event("scroll", { bubbles: true }));
		look();
	};
	const isElement = (el, C) => { if (!el || el.nodeType !== 1) throw new TypeError(`Failed to execute 'observe' on '${C}': parameter 1 is not of type 'Element'.`); };
	const isCallback = (cb, C) => { if (typeof cb !== "function") throw new TypeError(`Failed to construct '${C}': parameter 1 is not of type '${C}Callback'.`); };
	const tell = (o, entries) => { try { o._cb.call(o, entries, o); } catch (e) { reportError(e); } };
	/* ResizeObserver: each observed element's size is reported once it is laid out (an observation is always made
	 * first, as browsers make it), and again whenever it is another. */
	def(G, "ResizeObserver", class ResizeObserver {
		constructor(cb) { isCallback(cb, "ResizeObserver"); def(this, "_cb", cb); def(this, "_t", new Map()); }
		observe(el, o) {
			isElement(el, "ResizeObserver");
			this._t.set(el, { kind: !!o && o.box === "border-box", last: null });
			watch(this, true);
		}
		unobserve(el) { this._t.delete(el); if (!this._t.size) watch(this, false); }
		disconnect() { this._t.clear(); watch(this, false); }
		_look() {
			const entries = [];
			for (const [el, t] of this._t) {
				/* (An element put in since the last layout has no box yet: its size is reported once it has one,
				 * or as nothing after some looks, as one without a box is.) */
				let v = N.sizes(el);
				if (v === null) {
					if (!t.last && el.isConnected && (t.tries = (t.tries || 0) + 1) < 30) { N.watch(true); continue; }
					v = [0, 0, 0, 0, 0, 0];
				}
				const [bw, bh, cw, ch, x, y] = v, w = t.kind ? bw : cw, h = t.kind ? bh : ch;
				if (t.last && t.last[0] === w && t.last[1] === h) continue;
				t.last = [w, h];
				entries.push({ target: el, contentRect: new DOMRectReadOnly(x, y, cw, ch), contentBoxSize: [{ inlineSize: cw, blockSize: ch }],
					borderBoxSize: [{ inlineSize: bw, blockSize: bh }], devicePixelContentBoxSize: [{ inlineSize: cw, blockSize: ch }] });
			}
			if (entries.length) tell(this, entries);
		}
	});

	/* IntersectionObserver: how much of each observed element is in the root (the window, or a scrolling element with the
	 * element in it), what other scrolling elements cut off taken away. */
	class IntersectionObserverEntry {
		constructor(o) { def(this, "_o", o); }
		get time() { return this._o.time; }
		get target() { return this._o.target; }
		get rootBounds() { return this._o.rootBounds; }
		get boundingClientRect() { return this._o.boundingClientRect; }
		get intersectionRect() { return this._o.intersectionRect; }
		get isIntersecting() { return this._o.isIntersecting; }
		get intersectionRatio() { return this._o.intersectionRatio; }
	}
	def(G, "IntersectionObserverEntry", IntersectionObserverEntry);
	const margins = (s) => {
		const m = String(s === undefined || s === null || s === "" ? "0px" : s).trim().split(/\s+/).map((x) => {
			const v = /^(-?\d*\.?\d+)(px|%)$/.exec(x === "0" ? "0px" : x);
			if (!v) throw new DOMException("Failed to construct 'IntersectionObserver': rootMargin must be specified in pixels or percent.", "SyntaxError");
			return [+v[1], v[2]];
		});
		return [m[0], m[1] || m[0], m[2] || m[0], m[3] || m[1] || m[0]];
	};
	def(G, "IntersectionObserver", class IntersectionObserver {
		constructor(cb, o) {
			isCallback(cb, "IntersectionObserver");
			o = o || {};
			const root = o.root || null, m = margins(o.rootMargin);
			const at = (o.threshold === undefined ? [0] : Array.isArray(o.threshold) ? o.threshold.length ? o.threshold.slice() : [0] : [o.threshold]).map(Number).sort((a, b) => a - b);
			if (at.some((x) => !(x >= 0 && x <= 1))) throw new RangeError("Failed to construct 'IntersectionObserver': Threshold values must be numbers between 0 and 1");
			def(this, "_cb", cb); def(this, "_t", new Map()); def(this, "_q", []);
			def(this, "_root", root); def(this, "_at", Object.freeze(at)); def(this, "_m", m.map((x) => x[0])); def(this, "_p", m.map((x) => x[1] === "%"));
			def(this, "_margin", m.map((x) => x.join("")).join(" "));
		}
		get root() { return this._root; }
		get rootMargin() { return this._margin; }
		get thresholds() { return this._at; }
		observe(el) { isElement(el, "IntersectionObserver"); if (this._t.has(el)) return; this._t.set(el, -1); watch(this, true); }
		unobserve(el) { this._t.delete(el); if (!this._t.size) watch(this, false); }
		disconnect() { this._t.clear(); this._q.length = 0; watch(this, false); }
		takeRecords() { return this._q.splice(0); }
		_look() {
			const root = this._root && this._root.nodeType === ELEMENT ? this._root : null;
			for (const [el, was] of this._t) {
				const v = N.seen(el, root, this._m, this._p, was === 0);
				if (v === false) continue;
				const meet = v !== null && v[12] === 1, area = v ? v[2] * v[3] : 0;
				const ratio = !meet ? 0 : area ? v[6] * v[7] / area : 1;
				const now = meet ? this._at.filter((x) => x <= ratio).length : 0;
				if (now === was) continue;
				this._t.set(el, now);
				this._q.push(new IntersectionObserverEntry({ time: performance.now(), target: el, isIntersecting: now > 0, intersectionRatio: ratio,
					boundingClientRect: v ? new DOMRectReadOnly(v[0], v[1], v[2], v[3]) : new DOMRectReadOnly(0, 0, 0, 0),
					intersectionRect: v ? new DOMRectReadOnly(v[4], v[5], v[6], v[7]) : new DOMRectReadOnly(0, 0, 0, 0),
					rootBounds: v ? new DOMRectReadOnly(v[8], v[9], v[10], v[11]) : null }));
			}
			if (this._q.length) tell(this, this._q.splice(0));
		}
	});

	/* A video page of a site whose own player does not play here, with the site's embedded player where the page keeps its
	 * own (N.playerFor, desktop/embed.c, which says which pages and where): a frame over that place, of its size, moved
	 * with it as the page is laid out, and changed as the page goes to another video. It is put in as soon as there is a
	 * body, before the page's own scripts are done, at the place a page of its kind has. */
	if (G.parent === G) {
		let frame = null, src = "", places = [], under = "", line = null;
		const put = () => {
			if (!frame) return;
			if (!line.isConnected) { const b = document.querySelector(under); if (b) b.insertBefore(line, b.firstChild); }
			for (const q of places) {
				const el = document.querySelector(q), v = el && N.sizes(el);
				if (!v || v[0] < 100 || v[1] < 60) continue;
				const r = el.getBoundingClientRect(), s = frame.style;
				const at = { left: Math.round(r.left + G.scrollX), top: Math.round(r.top + G.scrollY), width: Math.round(r.width), height: Math.round(r.height) };
				for (const k in at) if (s[k] !== at[k] + "px") s[k] = at[k] + "px";
				return;
			}
		};
		const look = { _look: put };
		const show = () => {
			const to = N.playerFor(G.location.href);
			const want = Array.isArray(to) ? to : null;
			if (!want) {
				if (frame) { line.remove(); frame.remove(); frame = null; src = N.playerMedia = ""; watch(look, false); }
				return;
			}
			if (want[0] === src) return;
			if (!frame) {
				if (!document.body) { setTimeout(show, 100); return; }
				frame = document.createElement("iframe");
				frame.setAttribute("allow", "autoplay; encrypted-media; fullscreen");
				frame.setAttribute("allowfullscreen", "");
				frame.setAttribute("style", "position: absolute; left: 24px; top: 80px; width: 640px; height: 360px; border: 0; z-index: 1; background: #000;");
			}
			if (!line) {
				line = document.createElement("div");
				line.setAttribute("style", "font: 12px sans-serif; padding: 6px 0; text-align: right;");
				line.appendChild(document.createElement("a")).textContent = "Only the player (a lighter page)";
			}
			line.firstChild.setAttribute("href", want[2]); under = want[4];
			src = want[0]; places = want[1].split("|"); N.playerMedia = want[3];
			frame.setAttribute("src", src);
			if (!frame.parentNode) {
				frame.addEventListener("load", () => N.scriptsGo(500));
				document.body.appendChild(frame);
				N.scriptsGo(6000);
			}
			watch(look, true);
		};
		N.playerShow = show;
		/* (A page that goes on by itself, by history.pushState, to an address that is shown as another page goes
		 * there instead, leaving itself to go back to; not the address it was loaded from, which was asked for.) */
		const shownAs = (url) => { const to = N.playerFor(url); return (Array.isArray(to) ? to[5] : to) || ""; };
		const first = shownAs(G.location.href);
		N.playerGo = (url) => {
			let to;
			try { url = new URL(url, document.baseURI); } catch (e) { return false; }
			if (url.origin !== G.location.origin || !(to = shownAs(url.href)) || to === first) return false;
			G.location.assign(to);
			return true;
		};
		show();
	}

	/* (The end of the platform's own definitions: see def at the top.) Each interface's prototype says what it is, as in
	 * browsers: Object.prototype.toString gives "[object Window]", "[object Navigator]". */
	const language = /^(Object|Function|Array|Number|Boolean|String|Symbol|BigInt|Date|RegExp|\w*Error|Promise|Proxy|Reflect|Iterator|AsyncIterator|Map|Set|WeakMap|WeakSet|WeakRef|FinalizationRegistry|ArrayBuffer|SharedArrayBuffer|DataView|\w*Array|Atomics|JSON|Math|Intl|Generator\w*|\w*DisposableStack)$/;
	ownDefs = false;
	/* (The bindings' interface objects are on the window's prototype; ours on the window.) */
	const holders = [G, Object.getPrototypeOf(G)].filter((o) => o && o !== Object.prototype);
	for (const [h, k] of holders.flatMap((o) => Object.getOwnPropertyNames(o).map((k) => [o, k]))) {
		if (!/^[A-Z]/.test(k) || language.test(k)) continue;
		const d = Object.getOwnPropertyDescriptor(h, k), C = d && d.value;
		if (typeof C !== "function" || !C.prototype || typeof C.prototype !== "object") continue;
		if (!Object.prototype.hasOwnProperty.call(C.prototype, Symbol.toStringTag)) try { Object.defineProperty(C.prototype, Symbol.toStringTag, { value: k, configurable: true }); } catch (e) { }
	}
	if (Object.prototype.hasOwnProperty.call(G, Symbol.toStringTag) && G.Window && G instanceof G.Window) try { delete G[Symbol.toStringTag]; } catch (e) { }
}

/* With WEBDOG_TRACE set (N.trace, webzdiag.c), what the page asks of the network, of other windows and of timers is
 * written to the log as "trace: ..." lines; nothing here is installed otherwise. */
if (N.trace) {
	const where = () => { try { return location.href.slice(0, 120); } catch (e) { return "?"; } };
	const line = (...a) => N.traceLine(a.join(" "));
	const said = new Set();
	const once = (...a) => { const k = a.join(" "); if (!said.has(k)) { said.add(k); line(...a); } };
	const callers = () => String(new Error().stack).split("\n").slice(2, 5).map((l) => l.trim().replace(/\?ray=\w+/, "").slice(0, 140)).join(" < ");
	/* (The largest video, or a player's box, in this document, where and how big: "trace: media-box x y w h <page>",
	 * when it changes, for the scoreboard's --click video. Not those in a shadow tree, which the selector does not
	 * reach.) */
	{
		let last = "";
		const states = new WeakMap();
		G.setInterval(() => {
			let best = null, area = 0;
			for (const e of document.querySelectorAll("video, .html5-video-player")) {
				const r = e.getBoundingClientRect();
				if (r.width * r.height > area) { area = r.width * r.height; best = r; }
			}
			const now = best ? [best.left, best.top, best.width, best.height].map(Math.round).join(" ") : "";
			if (now && now !== last) { last = now; line("media-box", now, where()); }
			/* (And how each video or audio element stands, when that changes: "trace: media-state <n> time=<s>
			 * duration=<s> paused|playing ended? ready=<n> muted? <width>x<height> error=<n>", the time in whole seconds.) */
			let n = 0;
			for (const e of document.querySelectorAll("video, audio")) {
				const now = [`time=${Math.floor(e.currentTime)}`, `duration=${Math.floor(e.duration) || 0}`, e.paused ? "paused" : "playing", e.ended ? "ended" : "", `ready=${e.readyState}`,
					e.muted || e.volume === 0 ? "muted" : "", `${e.videoWidth || 0}x${e.videoHeight || 0}`, e.error ? `error=${e.error.code}` : ""].filter(Boolean).join(" ");
				if (states.get(e) !== now) { states.set(e, now); line("media-state", n, now); }
				n++;
			}
		}, 1000);
	}
	const fetch0 = N.fetch;
	N.fetch = function (method, url, headers, body, done) {
		line("request", method, String(url).slice(0, 200), body == null ? "" : `(${String(body).length} chars)`, "from", where());
		return fetch0.call(this, method, url, headers, body, (status, head, buf, u, error) => {
			const h = String(head || ""), ct = /^content-type:\s*(.*)$/im.exec(h), sc = [...h.matchAll(/^set-cookie:\s*([^=;]*)=[^;]*(.*)$/gim)].map((m) => m[1] + m[2]);
			line("response", status, error === null ? "" : error, String(u || url).slice(0, 200), "|", ct ? ct[1].trim() : "no type", buf ? buf.byteLength + " bytes" : "", sc.length ? "set-cookie: " + sc.join(", ") : "");
			if (N.trace > 3 && buf && buf.byteLength < 65536) N.traceLine("trace-body " + String(u || url).slice(0, 200) + "\n" + String.fromCharCode.apply(null, new Uint8Array(buf).subarray(0, 65535)) + "\ntrace-body-end");
			const undo = N.trace > 2 ? watchReads("after response " + (++responses)) : null;
			/* (Taken out by a task after it, so that the promise jobs the response's handlers began are watched too.) */
			try { return done(status, head, buf, u, error); } finally { if (undo) st0.call(G, undo, 0); }
		});
	};
	/* (Level 4: what eval and the Function constructor are given, which no script element brings, and responses' bodies.) */
	if (N.trace > 3) {
		const ev0 = G.eval, F0 = Function;
		const dump = (kind, src) => { src = String(src); N.traceLine(`trace-source ${kind} ${src.length} chars\n${src}\ntrace-source-end`); };
		def(G, "eval", function (x) { if (typeof x === "string") dump("eval", x); return ev0(x); });
		const F1 = function Function(...a) { if (a.length) dump("Function", a[a.length - 1]); return F0(...a); };
		F1.prototype = F0.prototype;
		def(F0.prototype, "constructor", F1);
		def(G, "Function", F1);
	}
	const post0 = N.postMessage, recv0 = N.receiveMessage;
	N.postMessage = function (w, json, to) { line("postMessage", "to", typeof w === "number" ? "another origin's window" : w === null ? "itself" : "a window", "targetOrigin", to, "from", where()); return post0.apply(this, arguments); };
	N.receiveMessage = function (json, origin, from) { line("message", "from", origin, "at", where(), json === undefined ? "" : `(${json.length} chars)`); return recv0.apply(this, arguments); };
	/* (Level 3: the platform's attributes and methods a timer's callback uses when the same callback has come a third
	 * time, each once by name: what a page that waits by polling is waiting for. The wrappers are put in for the callback
	 * and taken out after it.) */
	const readsSeen = new Set(), pollCount = new WeakMap();
	let responses = 0;
	const watchReads = (label) => {
		const undo = [];
		const watch = (o, name) => {
			if (!o) return;
			for (const k of Object.getOwnPropertyNames(o)) {
				if (k === "constructor" || k === "eval" || /^on/.test(k) || /^[A-Z]/.test(k)) continue;
				const d = Object.getOwnPropertyDescriptor(o, k);
				if (!d || !d.configurable || !(d.get || typeof d.value === "function")) continue;
				const key = name + "." + k;
				const note = () => { if (!readsSeen.has(key + label)) { readsSeen.add(key + label); line("read", key, label); } };
				try {
					if (d.get) Object.defineProperty(o, k, { get() { note(); return d.get.call(this); }, set: d.set, configurable: true, enumerable: d.enumerable });
					else {
						const f = d.value;
						Object.defineProperty(o, k, { value: function (a) {
							const k2 = key + (typeof a === "string" ? "(" + a.slice(0, 40) + ")" : "");
							if (!readsSeen.has(k2 + label)) { readsSeen.add(k2 + label); line("read", k2, label); }
							return f.apply(this, arguments);
						}, writable: true, configurable: true, enumerable: d.enumerable });
					}
					undo.push(() => Object.defineProperty(o, k, d));
				} catch (e) { }
			}
		};
		watch(DocumentP, "Document"); watch(NodeP, "Node"); watch(ElementP, "Element"); watch(HTMLElementP, "HTMLElement");
		watch(Object.getPrototypeOf(nav), "Navigator"); watch(Object.getPrototypeOf(G.location), "Location"); watch(G.location, "location");
		watch(Object.getPrototypeOf(G.history), "History"); watch(G.performance, "performance"); watch(Date, "Date"); watch(Storage.prototype, "Storage");
		watch(XMLHttpRequest.prototype, "XMLHttpRequest"); watch(G.HTMLFormElement && HTMLFormElement.prototype, "HTMLFormElement");
		watch(G.HTMLInputElement && HTMLInputElement.prototype, "HTMLInputElement"); watch(URL.prototype, "URL"); watch(G, "window");
		return () => { for (const u of undo) u(); };
	};
	const st0 = G.setTimeout;
	def(G, "setTimeout", function setTimeout(fn, ms, ...args) {
		const n = Number(ms) || 0;
		if (n < 100) return st0.call(G, fn, ms, ...args);
		const id = st0.call(G, function () {
			line("timer fired", n, "ms", where());
			const polls = typeof fn === "function" ? (pollCount.get(fn) || 0) + 1 : 0;
			if (polls) pollCount.set(fn, polls);
			const undo = N.trace > 2 && polls > 2 ? watchReads("in a " + n + " ms timer") : null;
			try { return typeof fn === "function" ? fn.apply(this, arguments) : (0, eval)(String(fn)); } finally { if (undo) undo(); }
		}, ms, ...args);
		once("timer set", n, "ms", where(), "|", callers());
		return id;
	});
	if (G.Worker) { const W0 = G.Worker; def(G, "Worker", new Proxy(W0, { construct(t, a, nt) {
		line("worker", String(a[0]).slice(0, 200), where());
		const w = Reflect.construct(t, a, nt);
		for (const k of ["message", "messageerror", "error"]) w.addEventListener(k, (e) => line("worker event", k, e.data === undefined ? "" : typeof e.data, e.message || ""));
		const post = w.postMessage;
		def(w, "postMessage", function postMessage(d) { line("to worker", typeof d); return post.apply(this, arguments); });
		return w;
	} })); }
	line("document", where());
	/* (Listeners added, once for each kind of target and type; navigations; observers; frames asked for.) */
	const kind = (t) => t === G ? "window" : t === document ? "document" : t && t.nodeName ? t.nodeName.toLowerCase() : t && t.constructor ? t.constructor.name : typeof t;
	for (const [o, k] of [[EventTargetP, "addEventListener"]]) {
		const f = o[k];
		def(o, k, function addEventListener(type) { once("listener", kind(this), type); return f.apply(this, arguments); });
	}
	for (const k of ["setLocation", "historyGo", "formSubmit", "navigateWindow"]) if (N[k]) { const f = N[k]; N[k] = function () { line("navigation", k, String(arguments[0] && arguments[0].nodeName || arguments[0]).slice(0, 200)); return f.apply(this, arguments); }; }
	for (const k of ["MutationObserver", "ResizeObserver", "IntersectionObserver", "PerformanceObserver"]) {
		const C = G[k];
		if (C) def(G, k, new Proxy(C, { construct(t, a, nt) { line("observer made", k); return Reflect.construct(t, a, nt); } }));
	}
	{
		const raf = G.requestAnimationFrame;
		let n = 0;
		def(G, "requestAnimationFrame", function requestAnimationFrame(fn) { if (++n <= 3 || n % 100 === 0) line("animation frame asked", n, "|", callers()); return raf.call(G, fn); });
	}
	{
		const d = Object.getOwnPropertyDescriptor(DocumentP, "cookie");
		let last = "";
		if (d && d.get) Object.defineProperty(DocumentP, "cookie", { configurable: true, enumerable: true,
			get() { const v = d.get.call(this); const names = String(v).split(/;\s*/).map((c) => c.split("=")[0]).join(","); if (names !== last) { last = names; line("cookie read, names:", names); } return v; },
			set(v) { line("cookie set", String(v).replace(/=[^;]*/, "=…").slice(0, 200), "|", callers()); d.set.call(this, v); const after = String(d.get.call(this)).split(/;\s*/).map((c) => c.split("=")[0]).join(","); line("cookie names after:", after); } });
	}
	G.addEventListener("load", () => line("load", where()));
	/* (WEBDOG_TRACE=2: the document's markup at load and 8 s after.) */
	if (N.trace > 1) for (const ms of [0, 8000]) G.addEventListener("load", () => st0.call(G, () => line("markup", where(), "\n" + (document.body || document.documentElement).outerHTML.slice(0, 30000)), ms));
}
})();

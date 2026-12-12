/* Bytes as scripts expect them: Blob, File, FileReader, FormData and a request's body as bytes. One source for
 * the page and for a worker's scope: build.sh puts it into ossys.js and into worker.js at their line
 * "//@include binary.js", so it sees what they define before it: G, def, ENC(string) -> ArrayBuffer, DEC(ArrayBuffer)
 * -> string (UTF-8), Target (the event target base class), and formFill (a function that fills a FormData from
 * a form, or null).
 *
 * Copyright 2026 The OSSys authors. Part of NetSurf; GNU General Public License, version 2.
 */

/* The bytes of an ArrayBuffer or a view of one, as a Uint8Array over the same memory (null: not either). */
const asBytes = (p) => (p instanceof ArrayBuffer || (typeof SharedArrayBuffer === "function" && p instanceof SharedArrayBuffer) ? new Uint8Array(p)
	: ArrayBuffer.isView(p) ? new Uint8Array(p.buffer, p.byteOffset, p.byteLength) : null);
/* An ArrayBuffer of exactly these bytes: theirs if they fill it, else a copy. */
const exact = (u) => (u.byteOffset === 0 && u.byteLength === u.buffer.byteLength && u.buffer instanceof ArrayBuffer ? u.buffer : u.slice().buffer);

const B64CHARS = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
function base64(u) {
	const n = u.length, out = [];
	for (let i = 0; i < n; i += 3) {
		const a = u[i], b = i + 1 < n ? u[i + 1] : 0, c = i + 2 < n ? u[i + 2] : 0;
		out.push(B64CHARS[a >> 2] + B64CHARS[((a & 3) << 4) | (b >> 4)] + (i + 1 < n ? B64CHARS[((b & 15) << 2) | (c >> 6)] : "=") + (i + 2 < n ? B64CHARS[c & 63] : "="));
		if (out.length >= 4096) out.splice(0, out.length, out.join(""));
	}
	return out.join("");
}

class Blob {
	constructor(parts, o) {
		const list = [];
		let n = 0, single = false;
		if (parts !== undefined && parts !== null) {
			if (typeof parts !== "object" || typeof parts[Symbol.iterator] !== "function")
				throw new TypeError("Failed to construct 'Blob': The provided value cannot be converted to a sequence.");
			for (const p of parts) {
				const b = p instanceof Blob ? p._b : asBytes(p) || new Uint8Array(ENC(String(p)));
				list.push(b);
				n += b.length;
				single = p instanceof Blob;
			}
		}
		let bytes;
		if (list.length === 1 && single) bytes = list[0];
		else { bytes = new Uint8Array(n); let at = 0; for (const b of list) { bytes.set(b, at); at += b.length; } }
		def(this, "_b", bytes);
		const t = o && o.type !== undefined ? String(o.type) : "";
		def(this, "_t", /^[\x20-\x7e]*$/.test(t) ? t.toLowerCase() : "");
	}
	get size() { return this._b.length; }
	get type() { return this._t; }
	text() { return Promise.resolve(DEC(exact(this._b))); }
	arrayBuffer() { return Promise.resolve(this._b.slice().buffer); }
	bytes() { return Promise.resolve(this._b.slice()); }
	slice(start, end, type) {
		const n = this._b.length;
		let s = start === undefined ? 0 : Math.trunc(Number(start)) || 0, e = end === undefined ? n : Math.trunc(Number(end)) || 0;
		s = s < 0 ? Math.max(n + s, 0) : Math.min(s, n);
		e = e < 0 ? Math.max(n + e, 0) : Math.min(e, n);
		return blobOf(this._b.subarray(s, Math.max(s, e)), type === undefined ? "" : String(type).toLowerCase(), Blob);
	}
	stream() { const b = this._b; return new ReadableStream({ start(c) { if (b.length) c.enqueue(b.slice()); c.close(); } }); }
}
Object.defineProperty(Blob.prototype, Symbol.toStringTag, { value: "Blob", configurable: true });
/* A Blob (or File) over bytes nobody else changes. */
function blobOf(bytes, type, C) {
	const o = Object.create(C.prototype);
	def(o, "_b", bytes);
	def(o, "_t", type);
	return o;
}
class File extends Blob {
	constructor(parts, name, o) {
		if (arguments.length < 2) throw new TypeError("Failed to construct 'File': 2 arguments required, but only " + arguments.length + " present.");
		super(parts, o);
		def(this, "_n", String(name));
		def(this, "_m", o && o.lastModified !== undefined ? Number(o.lastModified) : Date.now());
	}
	get name() { return this._n; }
	get lastModified() { return this._m; }
}
Object.defineProperty(File.prototype, Symbol.toStringTag, { value: "File", configurable: true });
def(G, "Blob", Blob);
def(G, "File", File);

class FileReader extends Target {
	constructor() {
		super();
		Object.assign(this, { readyState: 0, result: null, error: null });
		for (const k of ["onload", "onloadend", "onloadstart", "onerror", "onabort", "onprogress"]) this[k] = null;
		def(this, "_job", null);
	}
	_read(b, make) {
		if (!(b instanceof Blob)) throw new TypeError("Failed to execute 'read' on 'FileReader': parameter 1 is not of type 'Blob'.");
		if (this.readyState === 1) throw new DOMException("The object is in an invalid state.", "InvalidStateError");
		this.readyState = 1; this.result = null; this.error = null;
		const job = {};
		this._job = job;
		const n = b._b.length, ev = (type) => this.dispatchEvent(new ProgressEvent(type, { loaded: type === "loadstart" ? 0 : n, total: n, lengthComputable: true }));
		setTimeout(() => {
			if (this._job !== job) return;
			ev("loadstart");
			if (this._job !== job) return;
			setTimeout(() => {
				if (this._job !== job) return;
				this._job = null;
				this.result = make(b._b, b._t); this.readyState = 2;
				ev("progress"); ev("load"); ev("loadend");
			}, 0);
		}, 0);
	}
	readAsArrayBuffer(b) { this._read(b, (u) => u.slice().buffer); }
	readAsText(b) { this._read(b, (u) => DEC(exact(u))); }
	readAsDataURL(b) { this._read(b, (u, t) => `data:${t || "application/octet-stream"};base64,${base64(u)}`); }
	readAsBinaryString(b) { this._read(b, (u) => { let s = ""; for (let i = 0; i < u.length; i += 8192) s += String.fromCharCode.apply(null, u.subarray(i, i + 8192)); return s; }); }
	abort() {
		if (this.readyState !== 1) return;
		this._job = null; this.readyState = 2; this.result = null;
		this.dispatchEvent(new ProgressEvent("abort")); this.dispatchEvent(new ProgressEvent("loadend"));
	}
}
for (const [k, v] of Object.entries({ EMPTY: 0, LOADING: 1, DONE: 2 })) { FileReader[k] = v; FileReader.prototype[k] = v; }
def(G, "FileReader", FileReader);

/* A form's entry value as a FormData keeps it: a string, or a File. */
const entry = (v, name) => (v instanceof Blob ? (v instanceof File && name === undefined ? v : fileWith(v._b, v._t, name === undefined ? "blob" : String(name))) : String(v));
class FormData {
	constructor(form) {
		def(this, "_p", []);
		if (form !== undefined && formFill) formFill(this, form);
	}
	append(k, v, name) { this._p.push([String(k), entry(v, name)]); }
	set(k, v, name) {
		k = String(k);
		const e = [k, entry(v, name)], i = this._p.findIndex((p) => p[0] === k);
		if (i < 0) { this._p.push(e); return; }
		this._p[i] = e;
		def(this, "_p", this._p.filter((p, j) => j <= i || p[0] !== k));
	}
	get(k) { const x = this._p.find((p) => p[0] === String(k)); return x ? x[1] : null; }
	getAll(k) { return this._p.filter((p) => p[0] === String(k)).map((p) => p[1]); }
	has(k) { return this._p.some((p) => p[0] === String(k)); }
	delete(k) { def(this, "_p", this._p.filter((p) => p[0] !== String(k))); }
	forEach(fn, t) { for (const [k, v] of this._p.slice()) fn.call(t, v, k, this); }
	entries() { return this._p.map((p) => [p[0], p[1]])[Symbol.iterator](); }
	keys() { return this._p.map((p) => p[0])[Symbol.iterator](); }
	values() { return this._p.map((p) => p[1])[Symbol.iterator](); }
	[Symbol.iterator]() { return this.entries(); }
}
def(G, "FormData", FormData);

/* A FormData as the bytes of a multipart/form-data body, and the Content-Type that names its boundary. */
function multipart(fd) {
	let boundary = "----WebDogFormBoundary";
	for (let i = 0; i < 16; i++) boundary += B64CHARS[Math.floor(Math.random() * 62)];
	const q = (s) => s.replace(/[\r\n"]/g, (c) => (c === '"' ? "%22" : c === "\r" ? "%0D" : "%0A"));
	const out = [];
	for (const [k, v] of fd._p) {
		if (v instanceof Blob) out.push(`--${boundary}\r\nContent-Disposition: form-data; name="${q(k)}"; filename="${q(v instanceof File ? v.name : "blob")}"\r\nContent-Type: ${v.type || "application/octet-stream"}\r\n\r\n`, v, "\r\n");
		else out.push(`--${boundary}\r\nContent-Disposition: form-data; name="${q(k)}"\r\n\r\n${v.replace(/\r\n|\r|\n/g, "\r\n")}\r\n`);
	}
	out.push(`--${boundary}--\r\n`);
	return [exact(new Blob(out)._b), `multipart/form-data; boundary=${boundary}`];
}

/* A body as the native request takes it (null: none; a string, or an ArrayBuffer of bytes), and the
 * Content-Type it implies. */
function bodyOf(b) {
	if (b === undefined || b === null) return [null, null];
	if (typeof b === "string") return [b, "text/plain;charset=UTF-8"];
	if (b instanceof URLSearchParams) return [b.toString(), "application/x-www-form-urlencoded;charset=UTF-8"];
	if (b instanceof FormData) return multipart(b);
	if (b instanceof Blob) return [exact(b._b), b._t || null];
	const u = asBytes(b);
	if (u) return [exact(u), null];
	return [String(b), "text/plain;charset=UTF-8"];
}

/* A FormData from a body's bytes: multipart/form-data (by the boundary of its Content-Type) or urlencoded. */
function formFrom(ab, type) {
	const fd = new FormData();
	const m = /^multipart\/form-data;.*boundary=(?:"([^"]+)"|([^;\s]+))/i.exec(type || "");
	if (!m) {
		if (!/^application\/x-www-form-urlencoded/i.test(type || "")) throw new TypeError("Failed to fetch: the body is not a form.");
		new URLSearchParams(DEC(ab)).forEach((v, k) => fd.append(k, v));
		return fd;
	}
	const u = new Uint8Array(ab), delim = ENC("\r\n--" + (m[1] || m[2])), d = new Uint8Array(delim);
	const find = (from) => {
		outer: for (let i = from; i + d.length <= u.length; i++) {
			for (let j = 0; j < d.length; j++) if (u[i + j] !== d[j]) continue outer;
			return i;
		}
		return -1;
	};
	/* (Each part: its headers, a blank line, its bytes, up to the next delimiter.) */
	/* (The first delimiter has no CRLF before it.) */
	const first = new Uint8Array(d.length - 2);
	first.set(d.subarray(2));
	let start = -1;
	outer2: for (let i = 0; i + first.length <= u.length; i++) {
		for (let j = 0; j < first.length; j++) if (u[i + j] !== first[j]) continue outer2;
		start = i + first.length;
		break;
	}
	if (start < 0) throw new TypeError("Failed to fetch: the multipart body has no parts.");
	for (;;) {
		if (u[start] === 45 && u[start + 1] === 45) break;
		start += 2; /* CRLF */
		const end = find(start);
		if (end < 0) break;
		const part = u.subarray(start, end);
		let h = -1;
		for (let i = 0; i + 3 < part.length; i++) if (part[i] === 13 && part[i + 1] === 10 && part[i + 2] === 13 && part[i + 3] === 10) { h = i; break; }
		const head = h < 0 ? "" : DEC(exact(part.subarray(0, h))), body = h < 0 ? part.subarray(0) : part.subarray(h + 4);
		const name = /[;\s]name="([^"]*)"/i.exec(head), file = /[;\s]filename="([^"]*)"/i.exec(head), ct = /^content-type:\s*(.*)$/im.exec(head);
		if (name) fd.append(name[1], file ? fileWith(body.slice(), ct ? ct[1].trim() : "", file[1]) : DEC(exact(body)));
		start = end + d.length;
	}
	return fd;
}
function fileWith(bytes, type, name) {
	const f = blobOf(bytes, type.toLowerCase(), File);
	def(f, "_n", name);
	def(f, "_m", Date.now());
	return f;
}

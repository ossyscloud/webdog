/*
 * Copyright 2026 The OSSys authors
 *
 * This file is part of NetSurf, http://www.netsurf-browser.org/
 *
 * NetSurf is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; version 2 of the License.
 *
 * NetSurf is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

// ECMAScript's Intl (ECMA-402) for pages, over ICU (intl.c's natives, N). Run by intl.c the first time a page
// uses Intl, or one of the methods of Date, Number, BigInt, String and Array that take locales: it puts Intl on
// the page's global object, and those methods on their prototypes, and returns Intl. Its value is a function
// of the natives (the script's completion value).
(function (N) {
"use strict";

const slots = new WeakMap();
const defineValue = (o, k, v) => Object.defineProperty(o, k, { value: v, writable: true, enumerable: false, configurable: true });
const tag = (o, t) => Object.defineProperty(o, Symbol.toStringTag, { value: t, writable: false, enumerable: false, configurable: true });
/* An object literal's methods and accessors put on o, not enumerable (as built-ins' are). */
function methods(o, from) {
  for (const k of Reflect.ownKeys(from)) {
    const d = Object.getOwnPropertyDescriptor(from, k);
    d.enumerable = false;
    Object.defineProperty(o, k, d);
  }
}
function slot(o, kind, what) {
  const s = o !== null && (typeof o === "object" || typeof o === "function") ? slots.get(o) : undefined;
  if (s === undefined || s.kind !== kind) throw new TypeError(`Method ${what} called on incompatible receiver ${typeof o === "object" ? Object.prototype.toString.call(o) : String(o)}`);
  return s;
}

// ---- options -------------------------------------------------------------------------------------------------

function toOptions(options) {
  if (options === undefined) return Object.create(null);
  if (options === null) throw new TypeError("Cannot convert undefined or null to object");
  return Object(options);
}
function getOption(ctor, o, p, type, values, fallback) {
  let v = o[p];
  if (v === undefined) return fallback;
  v = type === "boolean" ? Boolean(v) : String(v);
  if (values !== undefined && !values.includes(v)) throw new RangeError(`Value ${v} out of range for ${ctor} options property ${p}`);
  return v;
}
function defaultNumber(p, v, min, max, fallback) {
  if (v === undefined) return fallback;
  v = Number(v);
  if (Number.isNaN(v) || v < min || v > max) throw new RangeError(`${p} value is out of range.`);
  return Math.floor(v);
}
const numberOption = (o, p, min, max, fallback) => defaultNumber(p, o[p], min, max, fallback);
const TYPE = /^[a-z0-9]{3,8}(-[a-z0-9]{3,8})*$/i;

// ---- locales ---------------------------------------------------------------------------------------------------

let available;
function availableSet() {
  if (available === undefined) available = new Set(N.available().map((t) => t.toLowerCase()));
  return available;
}
function canonical(t) {
  if (typeof t !== "string") throw new TypeError("Language ID should be string or object.");
  const c = N.canon(t);
  if (c === null) throw new RangeError(`Incorrect locale information provided`);
  return c;
}
function canonicalList(locales) {
  if (locales === undefined) return [];
  const seen = [];
  const list = typeof locales === "string" || slots.get(locales)?.kind === "Locale" ? [locales] : Object(locales);
  const len = typeof locales === "string" || Array.isArray(list) ? list.length : Math.min(Number(list.length) || 0, 2 ** 32);
  for (let i = 0; i < len; i++) {
    if (!(i in list)) continue;
    const v = list[i];
    if (typeof v !== "string" && (typeof v !== "object" || v === null)) throw new TypeError("Language ID should be string or object.");
    const t = slots.get(v)?.kind === "Locale" ? slots.get(v).tag : canonical(String(v));
    if (!seen.includes(t)) seen.push(t);
  }
  return seen;
}
/* A tag in parts: base (language, script, region, variants), the -u- keywords, and the other extensions. */
function parseTag(t) {
  const sub = t.split("-");
  let i = 0;
  const language = sub[i++];
  let script, region;
  const variants = [];
  if (i < sub.length && /^[a-z]{4}$/i.test(sub[i])) script = sub[i++];
  if (i < sub.length && /^([a-z]{2}|[0-9]{3})$/i.test(sub[i])) region = sub[i++];
  while (i < sub.length && sub[i].length > 1) variants.push(sub[i++]);
  const keywords = new Map(), attributes = [], other = [];
  while (i < sub.length) {
    const single = sub[i++].toLowerCase();
    if (single === "u") {
      while (i < sub.length && sub[i].length > 2) attributes.push(sub[i++]);
      while (i < sub.length && sub[i].length === 2) {
        const key = sub[i++];
        const val = [];
        while (i < sub.length && sub[i].length > 2) val.push(sub[i++]);
        if (!keywords.has(key)) keywords.set(key, val.join("-"));
      }
    } else {
      const ext = [single];
      if (single === "x") { while (i < sub.length) ext.push(sub[i++]); }
      else while (i < sub.length && sub[i].length > 1) ext.push(sub[i++]);
      other.push(ext.join("-"));
    }
  }
  return { language, script, region, variants, keywords, attributes, other };
}
const baseOf = (p) => [p.language, p.script, p.region, ...p.variants].filter((x) => x !== undefined).join("-");
function bestAvailable(t) {
  const set = availableSet();
  let c = t;
  for (;;) {
    if (set.has(c.toLowerCase())) return c;
    const max = N.likely(c, true), mp = parseTag(max);
    if (set.has(max.toLowerCase()) || set.has(`${mp.language}-${mp.script}`.toLowerCase())) return c;
    if (set.has(mp.language) && N.likely(mp.language, true) === max) return c;
    const at = c.lastIndexOf("-");
    if (at < 0) return undefined;
    c = c.slice(0, at);
    if (c.length >= 2 && c[c.length - 2] === "-") c = c.slice(0, -2);
  }
}
let defaultTag;
function defaultLocale() {
  if (defaultTag === undefined) defaultTag = bestAvailable(N.defaultLocale()) ?? "en-US";
  return defaultTag;
}

let numberings, calendars, collations;
const ALGORITHMIC = ["armn", "armnlow", "cyrl", "ethi", "geor", "grek", "greklow", "hans", "hansfin", "hant", "hantfin", "hebr",
  "jpan", "jpanfin", "jpanyear", "roman", "romanlow", "taml"];
const CALENDAR_BCP = { gregorian: "gregory", "ethiopic-amete-alem": "ethioaa" };
const COLLATION_BCP = { phonebook: "phonebk", dictionary: "dict", traditional: "trad", gb2312han: "gb2312" };
const numberingList = () => (numberings ??= N.values("numberingSystem").filter((x) => !ALGORITHMIC.includes(x)).sort());
const calendarList = () => (calendars ??= [...new Set(N.values("calendar").map((c) => CALENDAR_BCP[c] ?? c))].sort());
const collationList = () => (collations ??= N.values("collation").filter((c) => c !== "standard" && c !== "search").map((c) => COLLATION_BCP[c] ?? c).sort());
function validKeyword(key, v) {
  switch (key) {
    case "nu": return numberingList().includes(v);
    case "ca": return calendarList().includes(v === "islamicc" ? "islamic-civil" : v);
    case "co": return collationList().includes(v);
    case "hc": return ["h11", "h12", "h23", "h24"].includes(v);
    case "kn": return v === "true" || v === "false" || v === "";
    case "kf": return ["upper", "lower", "false"].includes(v);
  }
  return false;
}
/* The locale for a service: the first requested that ICU has, with its keywords among `keys` that are valid,
 * options (keyword -> value) overriding them. -> { locale (as resolvedOptions has it), data (the base), kw }. */
function resolveLocale(locales, keys, opts) {
  let found, ext = new Map();
  for (const r of canonicalList(locales)) {
    const p = parseTag(r);
    const b = bestAvailable(baseOf(p));
    if (b !== undefined) { found = b; ext = p.keywords; break; }
  }
  if (found === undefined) found = defaultLocale();
  const kept = [], kw = {};
  for (const key of keys) {
    let v = ext.has(key) ? ext.get(key) : undefined;
    if (key === "kn" && v === "") v = "true";
    if (v !== undefined && !validKeyword(key, v)) v = undefined;
    let keep = v !== undefined;
    const o = opts?.[key];
    if (o !== undefined && (key === "hc" || key === "kn" || key === "kf" || validKeyword(key, o))) {
      if (o !== v) keep = false;
      v = o;
    }
    if (v !== undefined) kw[key] = v;
    if (keep) kept.push(key === "kn" && v === "true" ? "kn" : `${key}-${v}`);
  }
  return { locale: kept.length ? `${found}-u-${kept.join("-")}` : found, data: found, kw };
}
/* The tag ICU is given: the base and the keywords it acts on. */
function icuTag(r, which) {
  const k = which.filter((x) => r.kw[x] !== undefined).map((x) => `${x}-${r.kw[x]}`);
  return k.length ? `${r.data}-u-${k.join("-")}` : r.data;
}
function supportedLocales(locales, options) {
  const o = toOptions(options);
  getOption("Intl", o, "localeMatcher", "string", ["lookup", "best fit"], "best fit");
  return canonicalList(locales).filter((t) => bestAvailable(baseOf(parseTag(t))) !== undefined);
}

// ---- parts ----------------------------------------------------------------------------------------------------

/* What ICU gave ([string, [category, field, start, end, ...]]) as parts: each UTF-16 unit takes the innermost
 * field over it that `type` names; runs of one become a part; spans of ranges give each part its source. */
function toParts(result, type, ranged) {
  const [s, f] = result;
  const n = s.length;
  const at = new Array(n).fill(null), src = ranged ? new Array(n).fill("shared") : null;
  const fields = [];
  for (let i = 0; i < f.length; i += 4) fields.push([f[i], f[i + 1], f[i + 2], f[i + 3]]);
  fields.sort((a, b) => (b[3] - b[2]) - (a[3] - a[2]) || (a[0] === 2) - (b[0] === 2));
  let id = 0;
  for (const [c, field, b, e] of fields) {
    if (c === 9) { if (src) for (let i = b; i < e; i++) src[i] = field === 0 ? "startRange" : "endRange"; continue; }
    const t = type(c, field, s.slice(b, e));
    if (t === null) continue;
    const mark = { t, id: id++ };
    for (let i = b; i < e; i++) at[i] = mark;
  }
  const parts = [];
  let i = 0;
  while (i < n) {
    const m = at[i], so = src ? src[i] : null;
    let j = i + 1;
    while (j < n && at[j] === m && (!src || src[j] === so)) j++;
    const p = { type: m === null ? "literal" : m.t, value: s.slice(i, j) };
    if (src) p.source = so;
    parts.push(p);
    i = j;
  }
  return parts;
}
const NUMBER_FIELDS = ["integer", "fraction", "decimal", "exponentSeparator", "exponentMinusSign", "exponentInteger", "group",
  "currency", "percentSign", "unknown", "sign", "unit", "compact", "approximatelySign"];
function numberType(x) {
  return (c, field, text) => {
    if (c !== 2) return null;
    let t = NUMBER_FIELDS[field] ?? "unknown";
    if (t === "sign") t = text.includes("+") ? "plusSign" : "minusSign";
    else if (t === "exponentMinusSign" && text.includes("+")) t = "exponentPlusSign";
    else if (t === "integer" && typeof x === "number") { if (Number.isNaN(x)) t = "nan"; else if (!Number.isFinite(x)) t = "infinity"; }
    return t;
  };
}
const DATE_FIELDS = { 0: "era", 1: "year", 2: "month", 3: "day", 4: "hour", 5: "hour", 6: "minute", 7: "second", 8: "fractionalSecond",
  9: "weekday", 14: "dayPeriod", 15: "hour", 16: "hour", 17: "timeZoneName", 19: "weekday", 20: "year", 23: "timeZoneName",
  24: "timeZoneName", 25: "weekday", 26: "month", 29: "timeZoneName", 30: "yearName", 31: "timeZoneName", 32: "timeZoneName",
  33: "timeZoneName", 34: "relatedYear", 35: "dayPeriod", 36: "dayPeriod" };
const dateType = (c, field) => (c === 1 ? DATE_FIELDS[field] ?? "literal" : null);

// ---- NumberFormat ----------------------------------------------------------------------------------------------

const UNITS = ["acre", "bit", "byte", "celsius", "centimeter", "day", "degree", "fahrenheit", "fluid-ounce", "foot", "gallon",
  "gigabit", "gigabyte", "gram", "hectare", "hour", "inch", "kilobit", "kilobyte", "kilogram", "kilometer", "liter", "megabit",
  "megabyte", "meter", "microsecond", "mile", "mile-scandinavian", "milliliter", "millimeter", "millisecond", "minute", "month",
  "nanosecond", "ounce", "percent", "petabyte", "pound", "second", "stone", "terabit", "terabyte", "week", "yard", "year"];
const validUnit = (u) => UNITS.includes(u) || (u.includes("-per-") && u.split("-per-").length === 2 && u.split("-per-").every((x) => UNITS.includes(x)));
const ROUNDING = { ceil: "ceiling", floor: "floor", expand: "up", trunc: "down", halfCeil: "half-ceiling", halfFloor: "half-floor",
  halfExpand: "half-up", halfTrunc: "half-down", halfEven: "half-even" };
const INCREMENTS = [1, 2, 5, 10, 20, 25, 50, 100, 200, 250, 500, 1000, 2000, 2500, 5000];

/* ECMA-402's SetNumberFormatDigitOptions: the digits, and the skeleton's precision for them. */
function digitOptions(ctor, o, mnfdDefault, mxfdDefault, notation) {
  const d = {};
  d.minimumIntegerDigits = numberOption(o, "minimumIntegerDigits", 1, 21, 1);
  let mnfd = o.minimumFractionDigits, mxfd = o.maximumFractionDigits, mnsd = o.minimumSignificantDigits, mxsd = o.maximumSignificantDigits;
  d.roundingIncrement = numberOption(o, "roundingIncrement", 1, 5000, 1);
  if (!INCREMENTS.includes(d.roundingIncrement)) throw new RangeError("roundingIncrement value is out of range.");
  d.roundingMode = getOption(ctor, o, "roundingMode", "string", Object.keys(ROUNDING), "halfExpand");
  d.roundingPriority = getOption(ctor, o, "roundingPriority", "string", ["auto", "morePrecision", "lessPrecision"], "auto");
  d.trailingZeroDisplay = getOption(ctor, o, "trailingZeroDisplay", "string", ["auto", "stripIfInteger"], "auto");
  if (d.roundingIncrement !== 1) mxfdDefault = mnfdDefault;
  const hasSd = mnsd !== undefined || mxsd !== undefined, hasFd = mnfd !== undefined || mxfd !== undefined;
  let needSd = true, needFd = true;
  if (d.roundingPriority === "auto") {
    needSd = hasSd;
    if (needSd || (!hasFd && notation === "compact")) needFd = false;
  }
  if (needSd) {
    if (hasSd) {
      mnsd = defaultNumber("minimumSignificantDigits", mnsd, 1, 21, 1);
      mxsd = defaultNumber("maximumSignificantDigits", mxsd, mnsd, 21, 21);
    } else { mnsd = 1; mxsd = 21; }
    d.minimumSignificantDigits = mnsd;
    d.maximumSignificantDigits = mxsd;
  }
  if (needFd) {
    if (hasFd) {
      mnfd = defaultNumber("minimumFractionDigits", mnfd, 0, 100, undefined);
      mxfd = defaultNumber("maximumFractionDigits", mxfd, 0, 100, undefined);
      if (mnfd === undefined) mnfd = Math.min(mnfdDefault, mxfd);
      else if (mxfd === undefined) mxfd = Math.max(mxfdDefault, mnfd);
      else if (mnfd > mxfd) throw new RangeError("maximumFractionDigits value is out of range.");
    } else { mnfd = mnfdDefault; mxfd = mxfdDefault; }
    d.minimumFractionDigits = mnfd;
    d.maximumFractionDigits = mxfd;
  }
  if (!needSd && !needFd) {
    d.roundingType = "compact";
    d.minimumFractionDigits = 0; d.maximumFractionDigits = 0; d.minimumSignificantDigits = 1; d.maximumSignificantDigits = 2;
    d.computedPriority = "morePrecision";
  } else if (d.roundingPriority === "auto") {
    d.roundingType = needSd ? "significant" : "fraction";
    d.computedPriority = "auto";
  } else {
    d.roundingType = d.roundingPriority;
    d.computedPriority = d.roundingPriority;
  }
  if (d.roundingIncrement !== 1 && (d.roundingType !== "fraction" || d.maximumFractionDigits !== d.minimumFractionDigits))
    throw new RangeError("maximumFractionDigits value is out of range.");
  return d;
}
function digitSkeleton(d) {
  const out = [];
  const fraction = () => (d.maximumFractionDigits === 0 ? "precision-integer"
    : "." + "0".repeat(d.minimumFractionDigits) + "#".repeat(d.maximumFractionDigits - d.minimumFractionDigits));
  const significant = () => "@".repeat(d.minimumSignificantDigits) + "#".repeat(d.maximumSignificantDigits - d.minimumSignificantDigits);
  let p;
  if (d.roundingType === "compact") p = null;
  else if (d.roundingIncrement !== 1) {
    const inc = String(d.roundingIncrement).padStart(d.maximumFractionDigits + 1, "0");
    p = "precision-increment/" + (d.maximumFractionDigits ? inc.slice(0, -d.maximumFractionDigits) + "." + inc.slice(-d.maximumFractionDigits) : inc);
  } else if (d.roundingType === "fraction") p = fraction();
  else if (d.roundingType === "significant") p = significant();
  else p = (d.maximumFractionDigits === 0 ? "." : fraction()) + "/" + significant() + (d.roundingType === "morePrecision" ? "r" : "s");
  if (p !== null && d.trailingZeroDisplay === "stripIfInteger" && d.roundingIncrement === 1 && !p.includes("/")) p += "/w";
  if (p !== null) out.push(p);
  out.push("rounding-mode-" + ROUNDING[d.roundingMode]);
  if (d.minimumIntegerDigits > 1) out.push("integer-width/*" + "0".repeat(d.minimumIntegerDigits));
  return out;
}
/* A value for NumberFormat: a number, or for BigInts and numeric strings their decimal text (all digits kept). */
function mathValue(x) {
  if (typeof x === "bigint") return x.toString();
  if (typeof x === "object" && x !== null) x = (typeof x.valueOf === "function" ? x.valueOf() : x);
  if (typeof x === "bigint") return x.toString();
  if (typeof x === "string") {
    const t = x.trim();
    const v = Number(t);
    if (t === "" || Number.isNaN(v) || !Number.isFinite(v) || /^[+-]?0[xob]/i.test(t) || /^[+-]?Infinity$/.test(t)) return v;
    return /^[+-]?(\d+\.?\d*|\.\d+)(e[+-]?\d+)?$/i.test(t) ? t.replace(/^\+/, "") : v;
  }
  return Number(x);
}

function NumberFormat(locales = undefined, options = undefined) {
  const self = new.target === undefined ? Object.create(NumberFormat.prototype) : this;
  const ctor = "Intl.NumberFormat";
  const o = toOptions(options);
  const s = { kind: "NumberFormat" };
  getOption(ctor, o, "localeMatcher", "string", ["lookup", "best fit"], "best fit");
  const nu = getOption(ctor, o, "numberingSystem", "string", undefined, undefined);
  if (nu !== undefined && !TYPE.test(nu)) throw new RangeError(`Invalid numberingSystem : ${nu}`);
  const r = resolveLocale(locales, ["nu"], { nu });
  s.locale = r.locale;
  s.icu = icuTag(r, ["nu"]);
  s.numberingSystem = N.numberingOf(s.icu);
  s.style = getOption(ctor, o, "style", "string", ["decimal", "percent", "currency", "unit"], "decimal");
  const currency = getOption(ctor, o, "currency", "string", undefined, undefined);
  if (currency !== undefined && !/^[a-z]{3}$/i.test(currency)) throw new RangeError(`Invalid currency code : ${currency}`);
  const currencyDisplay = getOption(ctor, o, "currencyDisplay", "string", ["code", "symbol", "narrowSymbol", "name"], "symbol");
  const currencySign = getOption(ctor, o, "currencySign", "string", ["standard", "accounting"], "standard");
  const unit = getOption(ctor, o, "unit", "string", undefined, undefined);
  if (unit !== undefined && !validUnit(unit)) throw new RangeError(`Invalid unit argument for Intl.NumberFormat() '${unit}'`);
  const unitDisplay = getOption(ctor, o, "unitDisplay", "string", ["short", "narrow", "long"], "short");
  if (s.style === "currency") {
    if (currency === undefined) throw new TypeError("Currency code is required with currency style.");
    s.currency = currency.toUpperCase(); s.currencyDisplay = currencyDisplay; s.currencySign = currencySign;
  }
  if (s.style === "unit") {
    if (unit === undefined) throw new TypeError("Unit is required with unit style.");
    s.unit = unit; s.unitDisplay = unitDisplay;
  }
  const notation = getOption(ctor, o, "notation", "string", ["standard", "scientific", "engineering", "compact"], "standard");
  let mnfd = 0, mxfd = 3;
  if (s.style === "currency" && notation === "standard") { mnfd = mxfd = N.currencyDigits(s.currency); }
  else if (s.style === "percent") { mnfd = mxfd = 0; }
  const d = digitOptions(ctor, o, mnfd, mxfd, notation);
  s.digits = d;
  s.notation = notation;
  s.compactDisplay = getOption(ctor, o, "compactDisplay", "string", ["short", "long"], "short");
  const groupingDefault = notation === "compact" ? "min2" : "auto";
  let g = o.useGrouping;
  if (g === undefined) g = groupingDefault;
  else if (g === true) g = "always";
  else if (g === false || g === null || g === 0 || g === "") g = false;
  else {
    g = String(g);
    if (g === "true" || g === "false") g = groupingDefault;
    else if (!["min2", "auto", "always"].includes(g)) throw new RangeError(`Value ${g} out of range for ${ctor} options property useGrouping`);
  }
  s.useGrouping = g;
  s.signDisplay = getOption(ctor, o, "signDisplay", "string", ["auto", "never", "always", "exceptZero", "negative"], "auto");
  s.skeleton = numberSkeleton(s);
  s.h = N.nf(s.icu, s.skeleton);
  slots.set(self, s);
  return self;
}
function numberSkeleton(s) {
  const k = [];
  if (s.style === "currency") {
    k.push("currency/" + s.currency);
    if (s.currencyDisplay === "code") k.push("unit-width-iso-code");
    else if (s.currencyDisplay === "narrowSymbol") k.push("unit-width-narrow");
    else if (s.currencyDisplay === "name") k.push("unit-width-full-name");
  } else if (s.style === "percent") k.push("percent", "scale/100");
  else if (s.style === "unit") {
    k.push(s.unit === "percent" ? "percent" : "unit/" + s.unit);
    k.push(s.unitDisplay === "long" ? "unit-width-full-name" : s.unitDisplay === "narrow" ? "unit-width-narrow" : "unit-width-short");
  }
  if (s.notation === "scientific") k.push("scientific");
  else if (s.notation === "engineering") k.push("engineering");
  else if (s.notation === "compact") k.push(s.compactDisplay === "long" ? "compact-long" : "compact-short");
  k.push(...digitSkeleton(s.digits));
  k.push(s.useGrouping === false ? "group-off" : s.useGrouping === "min2" ? "group-min2" : s.useGrouping === "always" ? "group-on-aligned" : "group-auto");
  const acc = s.style === "currency" && s.currencySign === "accounting";
  const sign = { auto: acc ? "sign-accounting" : null, always: acc ? "sign-accounting-always" : "sign-always", never: "sign-never",
    exceptZero: acc ? "sign-accounting-except-zero" : "sign-except-zero", negative: acc ? "sign-accounting-negative" : "sign-negative" }[s.signDisplay];
  if (sign) k.push(sign);
  return k.join(" ");
}
function digitsResolved(out, d, plural) {
  out.minimumIntegerDigits = d.minimumIntegerDigits;
  if (d.minimumFractionDigits !== undefined && d.roundingType !== "significant") {
    out.minimumFractionDigits = d.minimumFractionDigits;
    out.maximumFractionDigits = d.maximumFractionDigits;
  }
  if (d.minimumSignificantDigits !== undefined && d.roundingType !== "fraction") {
    out.minimumSignificantDigits = d.minimumSignificantDigits;
    out.maximumSignificantDigits = d.maximumSignificantDigits;
  }
  return out;
}
methods(NumberFormat, {
  supportedLocalesOf(locales, options = undefined) { return supportedLocales(locales, options); },
});
methods(NumberFormat.prototype, {
  get format() {
    const s = slot(this, "NumberFormat", "get Intl.NumberFormat.prototype.format");
    if (s.bound === undefined) s.bound = (x) => N.nfFormat(s.h, mathValue(x), false);
    return s.bound;
  },
  formatToParts(x) {
    const s = slot(this, "NumberFormat", "Intl.NumberFormat.prototype.formatToParts");
    const v = mathValue(x);
    return toParts(N.nfFormat(s.h, v, true), numberType(v), false);
  },
  formatRange(x, y) {
    const s = slot(this, "NumberFormat", "Intl.NumberFormat.prototype.formatRange");
    if (x === undefined || y === undefined) throw new TypeError("start or end is undefined");
    const a = mathValue(x), b = mathValue(y);
    if (Number.isNaN(a) || Number.isNaN(b)) throw new RangeError("Invalid start or end: NaN");
    s.range ??= N.nfr(s.icu, s.skeleton);
    return N.nfrFormat(s.range, a, b, false);
  },
  formatRangeToParts(x, y) {
    const s = slot(this, "NumberFormat", "Intl.NumberFormat.prototype.formatRangeToParts");
    if (x === undefined || y === undefined) throw new TypeError("start or end is undefined");
    const a = mathValue(x), b = mathValue(y);
    if (Number.isNaN(a) || Number.isNaN(b)) throw new RangeError("Invalid start or end: NaN");
    s.range ??= N.nfr(s.icu, s.skeleton);
    return toParts(N.nfrFormat(s.range, a, b, true), numberType(a), true);
  },
  resolvedOptions() {
    const s = slot(this, "NumberFormat", "Intl.NumberFormat.prototype.resolvedOptions");
    const o = { locale: s.locale, numberingSystem: s.numberingSystem, style: s.style };
    if (s.style === "currency") { o.currency = s.currency; o.currencyDisplay = s.currencyDisplay; o.currencySign = s.currencySign; }
    if (s.style === "unit") { o.unit = s.unit; o.unitDisplay = s.unitDisplay; }
    digitsResolved(o, s.digits);
    o.useGrouping = s.useGrouping;
    o.notation = s.notation;
    if (s.notation === "compact") o.compactDisplay = s.compactDisplay;
    o.signDisplay = s.signDisplay;
    o.roundingIncrement = s.digits.roundingIncrement;
    o.roundingMode = s.digits.roundingMode;
    o.roundingPriority = s.digits.computedPriority;
    o.trailingZeroDisplay = s.digits.trailingZeroDisplay;
    return o;
  },
});
tag(NumberFormat.prototype, "Intl.NumberFormat");

// ---- DateTimeFormat ----------------------------------------------------------------------------------------------

const STYLES = ["full", "long", "medium", "short"];
const HOUR_CHAR = { h11: "K", h12: "h", h23: "H", h24: "k" };
const COMPONENTS = [
  ["weekday", ["narrow", "short", "long"]], ["era", ["narrow", "short", "long"]], ["year", ["2-digit", "numeric"]],
  ["month", ["2-digit", "numeric", "narrow", "short", "long"]], ["day", ["2-digit", "numeric"]],
  ["dayPeriod", ["narrow", "short", "long"]], ["hour", ["2-digit", "numeric"]], ["minute", ["2-digit", "numeric"]],
  ["second", ["2-digit", "numeric"]], ["fractionalSecondDigits", null],
  ["timeZoneName", ["short", "long", "shortOffset", "longOffset", "shortGeneric", "longGeneric"]],
];
const SKELETON = {
  weekday: { narrow: "EEEEE", short: "EEE", long: "EEEE" }, era: { narrow: "GGGGG", short: "G", long: "GGGG" },
  year: { "2-digit": "yy", numeric: "y" }, month: { "2-digit": "MM", numeric: "M", narrow: "MMMMM", short: "MMM", long: "MMMM" },
  day: { "2-digit": "dd", numeric: "d" }, dayPeriod: { narrow: "BBBBB", short: "B", long: "BBBB" },
  minute: { "2-digit": "mm", numeric: "m" }, second: { "2-digit": "ss", numeric: "s" },
  timeZoneName: { short: "z", long: "zzzz", shortOffset: "O", longOffset: "OOOO", shortGeneric: "v", longGeneric: "vvvv" },
};
/* What a pattern shows, as DateTimeFormat's options (and its hour cycle). */
function patternOptions(pattern) {
  const out = {};
  let i = 0;
  while (i < pattern.length) {
    const c = pattern[i];
    if (c === "'") { const e = pattern.indexOf("'", i + 1); i = e < 0 ? pattern.length : e + 1; continue; }
    let n = 1;
    while (pattern[i + n] === c) n++;
    i += n;
    const width = n === 4 ? "long" : n === 5 ? "narrow" : "short";
    switch (c) {
      case "G": out.era = width; break;
      case "y": case "Y": case "u": case "U": case "r": out.year = n === 2 ? "2-digit" : "numeric"; break;
      case "M": case "L": out.month = n === 1 ? "numeric" : n === 2 ? "2-digit" : width; break;
      case "E": case "c": case "e": if (n >= 3) out.weekday = width; break;
      case "d": out.day = n === 2 ? "2-digit" : "numeric"; break;
      case "B": case "b": out.dayPeriod = width; break;
      case "h": case "H": case "K": case "k":
        out.hour = n === 2 ? "2-digit" : "numeric";
        out.hourCycle = { h: "h12", H: "h23", K: "h11", k: "h24" }[c];
        break;
      case "m": out.minute = n === 2 ? "2-digit" : "numeric"; break;
      case "s": out.second = n === 2 ? "2-digit" : "numeric"; break;
      case "S": out.fractionalSecondDigits = n; break;
      case "z": out.timeZoneName = n === 4 ? "long" : "short"; break;
      case "v": case "V": out.timeZoneName = n === 4 ? "longGeneric" : "shortGeneric"; break;
      case "O": case "X": case "x": case "Z": out.timeZoneName = n === 4 ? "longOffset" : "shortOffset"; break;
    }
  }
  return out;
}
/* The pattern with its hours in the cycle hc (and no AM/PM with a 24-hour one). */
function withHourCycle(pattern, hc) {
  const ch = HOUR_CHAR[hc];
  let out = "", i = 0;
  while (i < pattern.length) {
    const c = pattern[i];
    if (c === "'") { const e = pattern.indexOf("'", i + 1); const j = e < 0 ? pattern.length : e + 1; out += pattern.slice(i, j); i = j; continue; }
    out += "hHkK".includes(c) ? ch : c;
    i++;
  }
  if (hc === "h23" || hc === "h24") out = out.replace(/\s*\ba+\b\s*/g, (m) => (m.startsWith(" ") && m.endsWith(" ") ? " " : "")).trim();
  return out;
}
let zoneIds;
function zoneOption(tz) {
  if (tz === undefined) return { name: N.defaultZone(), icu: null };
  tz = String(tz);
  const off = /^([+-])(\d{2}):?(\d{2})?$/.exec(tz);
  if (off) {
    const h = Number(off[2]), m = Number(off[3] ?? 0);
    if (h > 23 || m > 59) throw new RangeError(`Invalid time zone specified: ${tz}`);
    const t = `${off[1]}${off[2]}:${String(m).padStart(2, "0")}`;
    return { name: t, icu: "GMT" + t };
  }
  const up = tz.toUpperCase();
  if (up === "UTC" || up === "ETC/UTC" || up === "GMT" || up === "ETC/GMT" || up === "ETC/UCT" || up === "UCT" || up === "ETC/ZULU" || up === "ZULU" || up === "ETC/UNIVERSAL" || up === "UNIVERSAL")
    return { name: "UTC", icu: "UTC" };
  let name = N.zone(tz);
  if (name === null) {
    // (Time zone names are matched without regard to case.)
    zoneIds ??= new Map(N.values("zoneIds").map((z) => [z.toLowerCase(), z]));
    const id = zoneIds.get(tz.toLowerCase());
    if (id !== undefined) name = N.zone(id);
  }
  if (name === null) throw new RangeError(`Invalid time zone specified: ${tz}`);
  return { name, icu: name };
}
/* ECMA-402's CreateDateTimeFormat; required "date", "time" or "any", defaults "date", "time" or "all". */
function createDateTimeFormat(self, locales, options, required, defaults) {
  const ctor = "Intl.DateTimeFormat";
  const o = toOptions(options);
  const s = { kind: "DateTimeFormat" };
  getOption(ctor, o, "localeMatcher", "string", ["lookup", "best fit"], "best fit");
  const ca = getOption(ctor, o, "calendar", "string", undefined, undefined);
  if (ca !== undefined && !TYPE.test(ca)) throw new RangeError(`Invalid calendar : ${ca}`);
  const nu = getOption(ctor, o, "numberingSystem", "string", undefined, undefined);
  if (nu !== undefined && !TYPE.test(nu)) throw new RangeError(`Invalid numberingSystem : ${nu}`);
  const hour12 = getOption(ctor, o, "hour12", "boolean", undefined, undefined);
  let hc = getOption(ctor, o, "hourCycle", "string", ["h11", "h12", "h23", "h24"], undefined);
  if (hour12 !== undefined) hc = null;
  const r = resolveLocale(locales, ["ca", "hc", "nu"], { ca: ca?.toLowerCase(), nu: nu?.toLowerCase(), hc: hc ?? undefined });
  s.locale = r.locale;
  s.icu = icuTag(r, ["ca", "nu"]);
  if (hc !== null) hc = r.kw.hc;
  const zone = zoneOption(o.timeZone);
  s.timeZone = zone.name;
  s.zone = zone.icu;
  const want = {};
  for (const [name, values] of COMPONENTS) {
    if (name === "fractionalSecondDigits") want[name] = numberOption(o, name, 1, 3, undefined);
    else want[name] = getOption(ctor, o, name, "string", values, undefined);
  }
  getOption(ctor, o, "formatMatcher", "string", ["basic", "best fit"], "best fit");
  const dateStyle = getOption(ctor, o, "dateStyle", "string", STYLES, undefined);
  const timeStyle = getOption(ctor, o, "timeStyle", "string", STYLES, undefined);
  const hcDefault = N.hourCycle(r.data);
  let hcResolved = hc;
  if (hour12 === true) hcResolved = hcDefault === "h11" || hcDefault === "h23" ? "h11" : "h12";
  else if (hour12 === false) hcResolved = "h23";
  let pattern;
  if (dateStyle !== undefined || timeStyle !== undefined) {
    for (const [name] of COMPONENTS) if (want[name] !== undefined)
      throw new TypeError(`Can't set option ${name} when ${dateStyle !== undefined ? "dateStyle" : "timeStyle"} is used`);
    if (required === "date" && timeStyle !== undefined) throw new TypeError("Invalid option : timeStyle");
    if (required === "time" && dateStyle !== undefined) throw new TypeError("Invalid option : dateStyle");
    pattern = N.stylePattern(s.icu, dateStyle === undefined ? -1 : STYLES.indexOf(dateStyle), timeStyle === undefined ? -1 : STYLES.indexOf(timeStyle));
    if (hcResolved !== undefined && /[hHkK]/.test(pattern.replace(/'[^']*'/g, ""))) {
      const sk = N.skeleton(pattern).replace(/[hHkKj]+/g, hcResolved === "h11" || hcResolved === "h12" ? "h" : "H");
      pattern = withHourCycle(N.pattern(s.icu, sk), hcResolved);
    }
    s.dateStyle = dateStyle;
    s.timeStyle = timeStyle;
  } else {
    const dateNeeded = want.weekday === undefined && want.year === undefined && want.month === undefined && want.day === undefined;
    const timeNeeded = want.dayPeriod === undefined && want.hour === undefined && want.minute === undefined && want.second === undefined && want.fractionalSecondDigits === undefined;
    const needDefaults = (required === "date" ? dateNeeded : required === "time" ? timeNeeded : dateNeeded && timeNeeded);
    if (needDefaults && (defaults === "date" || defaults === "all")) { want.year = want.month = want.day = "numeric"; }
    if (needDefaults && (defaults === "time" || defaults === "all")) { want.hour = want.minute = want.second = "numeric"; }
    let sk = "";
    for (const [name] of COMPONENTS) {
      const v = want[name];
      if (v === undefined) continue;
      if (name === "hour") {
        const ch = hcResolved === undefined ? "j" : hcResolved === "h11" || hcResolved === "h12" ? "h" : "H";
        sk += v === "2-digit" ? ch + ch : ch;
      } else if (name === "fractionalSecondDigits") sk += "S".repeat(v);
      else sk += SKELETON[name][v];
    }
    pattern = N.pattern(s.icu, sk);
    if (hcResolved !== undefined && want.hour !== undefined) pattern = withHourCycle(pattern, hcResolved);
    // (ICU gives "numeric" minutes and seconds two digits in a time; it keeps a lone one's numeric.)
  }
  s.pattern = pattern;
  s.shown = patternOptions(pattern);
  s.calendar = (() => { const c = N.calendarOf(s.icu); return CALENDAR_BCP[c] ?? c; })();
  s.numberingSystem = N.numberingOf(s.icu);
  s.h = N.df(s.icu, pattern, s.zone);
  slots.set(self, s);
  return self;
}
function DateTimeFormat(locales = undefined, options = undefined) {
  const self = new.target === undefined ? Object.create(DateTimeFormat.prototype) : this;
  return createDateTimeFormat(self, locales, options, "any", "date");
}
function timeValue(date) {
  const t = date === undefined ? Date.now() : Number(date);
  if (!Number.isFinite(t) || Math.abs(t) > 8.64e15) throw new RangeError("Invalid time value");
  return Math.trunc(t) + 0;
}
function rangeFormatter(s) {
  if (s.range === undefined) {
    let sk = N.skeleton(s.pattern);
    s.range = N.dif(s.icu, sk, s.zone);
  }
  return s.range;
}
methods(DateTimeFormat, {
  supportedLocalesOf(locales, options = undefined) { return supportedLocales(locales, options); },
});
methods(DateTimeFormat.prototype, {
  get format() {
    const s = slot(this, "DateTimeFormat", "get Intl.DateTimeFormat.prototype.format");
    if (s.bound === undefined) s.bound = (date) => N.dfFormat(s.h, timeValue(date), false);
    return s.bound;
  },
  formatToParts(date) {
    const s = slot(this, "DateTimeFormat", "Intl.DateTimeFormat.prototype.formatToParts");
    return toParts(N.dfFormat(s.h, timeValue(date), true), dateType, false);
  },
  formatRange(a, b) {
    const s = slot(this, "DateTimeFormat", "Intl.DateTimeFormat.prototype.formatRange");
    if (a === undefined || b === undefined) throw new TypeError("startDate or endDate is undefined");
    return N.difFormat(rangeFormatter(s), timeValue(a), timeValue(b), false);
  },
  formatRangeToParts(a, b) {
    const s = slot(this, "DateTimeFormat", "Intl.DateTimeFormat.prototype.formatRangeToParts");
    if (a === undefined || b === undefined) throw new TypeError("startDate or endDate is undefined");
    return toParts(N.difFormat(rangeFormatter(s), timeValue(a), timeValue(b), true), dateType, true);
  },
  resolvedOptions() {
    const s = slot(this, "DateTimeFormat", "Intl.DateTimeFormat.prototype.resolvedOptions");
    const o = { locale: s.locale, calendar: s.calendar, numberingSystem: s.numberingSystem, timeZone: s.timeZone };
    const p = s.shown;
    if (p.hour !== undefined) { o.hourCycle = p.hourCycle; o.hour12 = p.hourCycle === "h11" || p.hourCycle === "h12"; }
    if (s.dateStyle === undefined && s.timeStyle === undefined) {
      for (const [name] of COMPONENTS) if (p[name] !== undefined) o[name] = p[name];
    } else {
      if (s.dateStyle !== undefined) o.dateStyle = s.dateStyle;
      if (s.timeStyle !== undefined) o.timeStyle = s.timeStyle;
    }
    return o;
  },
});
tag(DateTimeFormat.prototype, "Intl.DateTimeFormat");

// ---- Collator ----------------------------------------------------------------------------------------------------

function Collator(locales = undefined, options = undefined) {
  const self = new.target === undefined ? Object.create(Collator.prototype) : this;
  const ctor = "Intl.Collator";
  const o = toOptions(options);
  const s = { kind: "Collator" };
  s.usage = getOption(ctor, o, "usage", "string", ["sort", "search"], "sort");
  getOption(ctor, o, "localeMatcher", "string", ["lookup", "best fit"], "best fit");
  const co = getOption(ctor, o, "collation", "string", undefined, undefined);
  if (co !== undefined && !TYPE.test(co)) throw new RangeError(`Invalid collation : ${co}`);
  const kn = getOption(ctor, o, "numeric", "boolean", undefined, undefined);
  const kf = getOption(ctor, o, "caseFirst", "string", ["upper", "lower", "false"], undefined);
  const r = resolveLocale(locales, ["co", "kf", "kn"], { co, kn: kn === undefined ? undefined : String(kn), kf });
  s.locale = r.locale;
  s.collation = r.kw.co ?? "default";
  s.numeric = r.kw.kn === "true";
  s.caseFirst = r.kw.kf ?? "false";
  s.sensitivity = getOption(ctor, o, "sensitivity", "string", ["base", "accent", "case", "variant"], "variant");
  s.ignorePunctuation = getOption(ctor, o, "ignorePunctuation", "boolean", undefined, false);
  let icu = r.data;
  const k = [];
  if (s.usage === "search") k.push("co-search");
  else if (r.kw.co !== undefined) k.push("co-" + r.kw.co);
  if (k.length) icu += "-u-" + k.join("-");
  const strength = { base: 0, accent: 1, case: 0, variant: 2 }[s.sensitivity];
  s.h = N.col(icu, strength, s.sensitivity === "case", s.ignorePunctuation, s.numeric, r.kw.kf === undefined ? -1 : { false: 0, upper: 1, lower: 2 }[s.caseFirst]);
  slots.set(self, s);
  return self;
}
methods(Collator, {
  supportedLocalesOf(locales, options = undefined) { return supportedLocales(locales, options); },
});
methods(Collator.prototype, {
  get compare() {
    const s = slot(this, "Collator", "get Intl.Collator.prototype.compare");
    if (s.bound === undefined) s.bound = (a, b) => N.colCompare(s.h, String(a), String(b));
    return s.bound;
  },
  resolvedOptions() {
    const s = slot(this, "Collator", "Intl.Collator.prototype.resolvedOptions");
    return { locale: s.locale, usage: s.usage, sensitivity: s.sensitivity, ignorePunctuation: s.ignorePunctuation,
      collation: s.collation, numeric: s.numeric, caseFirst: s.caseFirst };
  },
});
tag(Collator.prototype, "Intl.Collator");

// ---- PluralRules -------------------------------------------------------------------------------------------------

const PLURAL_ORDER = ["zero", "one", "two", "few", "many", "other"];
class PluralRules {
  constructor(locales = undefined, options = undefined) {
    const ctor = "Intl.PluralRules";
    const o = toOptions(options);
    const s = { kind: "PluralRules" };
    getOption(ctor, o, "localeMatcher", "string", ["lookup", "best fit"], "best fit");
    s.type = getOption(ctor, o, "type", "string", ["cardinal", "ordinal"], "cardinal");
    s.digits = digitOptions(ctor, o, 0, 3, "standard");
    const r = resolveLocale(locales, [], {});
    s.locale = r.locale;
    s.icu = r.data;
    s.skeleton = digitSkeleton(s.digits).join(" ");
    s.h = N.pr(s.icu, s.type === "ordinal", s.skeleton);
    slots.set(this, s);
  }
  static supportedLocalesOf(locales, options = undefined) { return supportedLocales(locales, options); }
  select(n) {
    const s = slot(this, "PluralRules", "Intl.PluralRules.prototype.select");
    return N.prSelect(s.h, Number(n));
  }
  selectRange(a, b) {
    const s = slot(this, "PluralRules", "Intl.PluralRules.prototype.selectRange");
    if (a === undefined || b === undefined) throw new TypeError("start or end is undefined");
    const x = Number(a), y = Number(b);
    if (Number.isNaN(x) || Number.isNaN(y)) throw new RangeError("Invalid start or end: NaN");
    s.range ??= N.nfr(s.icu, s.skeleton);
    return N.prRange(s.h, s.range, x, y);
  }
  resolvedOptions() {
    const s = slot(this, "PluralRules", "Intl.PluralRules.prototype.resolvedOptions");
    const o = { locale: s.locale, type: s.type };
    digitsResolved(o, s.digits);
    o.pluralCategories = N.prCategories(s.h).sort((a, b) => PLURAL_ORDER.indexOf(a) - PLURAL_ORDER.indexOf(b));
    o.roundingIncrement = s.digits.roundingIncrement;
    o.roundingMode = s.digits.roundingMode;
    o.roundingPriority = s.digits.computedPriority;
    o.trailingZeroDisplay = s.digits.trailingZeroDisplay;
    return o;
  }
}
tag(PluralRules.prototype, "Intl.PluralRules");

// ---- RelativeTimeFormat --------------------------------------------------------------------------------------------

const REL_UNITS = ["year", "quarter", "month", "week", "day", "hour", "minute", "second"];
function relUnit(u) {
  u = String(u);
  const single = u.endsWith("s") ? u.slice(0, -1) : u;
  const i = REL_UNITS.indexOf(single);
  if (i < 0) throw new RangeError(`Invalid unit argument for format() '${u}'`);
  return [single, i];
}
class RelativeTimeFormat {
  constructor(locales = undefined, options = undefined) {
    const ctor = "Intl.RelativeTimeFormat";
    const o = toOptions(options);
    const s = { kind: "RelativeTimeFormat" };
    getOption(ctor, o, "localeMatcher", "string", ["lookup", "best fit"], "best fit");
    const nu = getOption(ctor, o, "numberingSystem", "string", undefined, undefined);
    if (nu !== undefined && !TYPE.test(nu)) throw new RangeError(`Invalid numberingSystem : ${nu}`);
    const r = resolveLocale(locales, ["nu"], { nu });
    s.locale = r.locale;
    s.icu = icuTag(r, ["nu"]);
    s.numberingSystem = N.numberingOf(s.icu);
    s.style = getOption(ctor, o, "style", "string", ["long", "short", "narrow"], "long");
    s.numeric = getOption(ctor, o, "numeric", "string", ["always", "auto"], "always");
    s.h = N.rtf(s.icu, ["long", "short", "narrow"].indexOf(s.style));
    slots.set(this, s);
  }
  static supportedLocalesOf(locales, options = undefined) { return supportedLocales(locales, options); }
  format(value, unit) {
    const s = slot(this, "RelativeTimeFormat", "Intl.RelativeTimeFormat.prototype.format");
    const v = Number(value);
    const [, u] = relUnit(unit);
    if (!Number.isFinite(v)) throw new RangeError("Invalid value");
    return N.rtfFormat(s.h, v, u, s.numeric === "always", false);
  }
  formatToParts(value, unit) {
    const s = slot(this, "RelativeTimeFormat", "Intl.RelativeTimeFormat.prototype.formatToParts");
    const v = Number(value);
    const [single, u] = relUnit(unit);
    if (!Number.isFinite(v)) throw new RangeError("Invalid value");
    const parts = toParts(N.rtfFormat(s.h, v, u, s.numeric === "always", true), numberType(v), false);
    for (const p of parts) if (p.type !== "literal") p.unit = single;
    return parts;
  }
  resolvedOptions() {
    const s = slot(this, "RelativeTimeFormat", "Intl.RelativeTimeFormat.prototype.resolvedOptions");
    return { locale: s.locale, style: s.style, numeric: s.numeric, numberingSystem: s.numberingSystem };
  }
}
tag(RelativeTimeFormat.prototype, "Intl.RelativeTimeFormat");

// ---- ListFormat --------------------------------------------------------------------------------------------------

function stringList(list) {
  if (list === undefined) return [];
  const out = [];
  for (const x of list) {
    if (typeof x !== "string") throw new TypeError(`Iterable yielded ${typeof x === "symbol" ? "a symbol" : String(x)} which is not a string`);
    out.push(x);
  }
  return out;
}
class ListFormat {
  constructor(locales = undefined, options = undefined) {
    const ctor = "Intl.ListFormat";
    const o = toOptions(options);
    const s = { kind: "ListFormat" };
    getOption(ctor, o, "localeMatcher", "string", ["lookup", "best fit"], "best fit");
    const r = resolveLocale(locales, [], {});
    s.locale = r.locale;
    s.type = getOption(ctor, o, "type", "string", ["conjunction", "disjunction", "unit"], "conjunction");
    s.style = getOption(ctor, o, "style", "string", ["long", "short", "narrow"], "long");
    s.h = N.lf(r.data, ["conjunction", "disjunction", "unit"].indexOf(s.type), ["long", "short", "narrow"].indexOf(s.style));
    slots.set(this, s);
  }
  static supportedLocalesOf(locales, options = undefined) { return supportedLocales(locales, options); }
  format(list) {
    const s = slot(this, "ListFormat", "Intl.ListFormat.prototype.format");
    return N.lfFormat(s.h, stringList(list), false);
  }
  formatToParts(list) {
    const s = slot(this, "ListFormat", "Intl.ListFormat.prototype.formatToParts");
    return toParts(N.lfFormat(s.h, stringList(list), true), (c, field) => (c === 3 ? (field === 1 ? "element" : "literal") : null), false);
  }
  resolvedOptions() {
    const s = slot(this, "ListFormat", "Intl.ListFormat.prototype.resolvedOptions");
    return { locale: s.locale, type: s.type, style: s.style };
  }
}
tag(ListFormat.prototype, "Intl.ListFormat");

// ---- Segmenter ---------------------------------------------------------------------------------------------------

const SegmentsProto = {};
const SegmentIteratorProto = Object.create(Object.getPrototypeOf(Object.getPrototypeOf([][Symbol.iterator]())));
function breaksOf(seg) {
  if (seg.b === undefined) seg.b = N.breaks(seg.s.icu, ["grapheme", "word", "sentence"].indexOf(seg.s.granularity), seg.input);
  return seg.b;
}
function segmentData(seg, k) {
  const b = breaksOf(seg);
  const start = b[k], end = b[k + 2];
  const d = { segment: seg.input.slice(start, end), index: start, input: seg.input };
  if (seg.s.granularity === "word") d.isWordLike = b[k + 3] >= 100;
  return d;
}
methods(SegmentsProto, {
  containing(index) {
    const seg = slot(this, "Segments", "%Segments.prototype%.containing");
    let n = Math.trunc(Number(index)) || 0;
    if (n < 0 || n >= seg.input.length) return undefined;
    const b = breaksOf(seg);
    for (let k = 0; k + 2 < b.length; k += 2) if (b[k] <= n && n < b[k + 2]) return segmentData(seg, k);
    return undefined;
  },
  [Symbol.iterator]() {
    const seg = slot(this, "Segments", "%Segments.prototype%[@@iterator]");
    const it = Object.create(SegmentIteratorProto);
    slots.set(it, { kind: "SegmentIterator", seg, k: 0 });
    return it;
  },
});
methods(SegmentIteratorProto, {
  next() {
    const s = slot(this, "SegmentIterator", "%SegmentIterator.prototype%.next");
    const b = breaksOf(s.seg);
    if (s.k + 2 >= b.length) return { value: undefined, done: true };
    const d = segmentData(s.seg, s.k);
    s.k += 2;
    return { value: d, done: false };
  },
});
tag(SegmentIteratorProto, "Segmenter String Iterator");
class Segmenter {
  constructor(locales = undefined, options = undefined) {
    const ctor = "Intl.Segmenter";
    const o = toOptions(options);
    const s = { kind: "Segmenter" };
    getOption(ctor, o, "localeMatcher", "string", ["lookup", "best fit"], "best fit");
    const r = resolveLocale(locales, [], {});
    s.locale = r.locale;
    s.icu = r.data;
    s.granularity = getOption(ctor, o, "granularity", "string", ["grapheme", "word", "sentence"], "grapheme");
    slots.set(this, s);
  }
  static supportedLocalesOf(locales, options = undefined) { return supportedLocales(locales, options); }
  segment(string) {
    const s = slot(this, "Segmenter", "Intl.Segmenter.prototype.segment");
    const o = Object.create(SegmentsProto);
    slots.set(o, { kind: "Segments", s, input: String(string) });
    return o;
  }
  resolvedOptions() {
    const s = slot(this, "Segmenter", "Intl.Segmenter.prototype.resolvedOptions");
    return { locale: s.locale, granularity: s.granularity };
  }
}
tag(Segmenter.prototype, "Intl.Segmenter");

// ---- Locale --------------------------------------------------------------------------------------------------------

const RTL = ["ar", "he", "fa", "ur", "ps", "sd", "ug", "yi", "dv", "ckb", "syr"];
function localeKeyword(s, key) { return parseTag(s.tag).keywords.get(key); }
class Locale {
  constructor(t, options = undefined) {
    if (typeof t !== "string" && (typeof t !== "object" || t === null)) throw new TypeError("First argument to Intl.Locale constructor can't be empty or missing");
    let x = slots.get(t)?.kind === "Locale" ? slots.get(t).tag : canonical(String(t));
    const o = toOptions(options);
    const ctor = "Intl.Locale";
    const p = parseTag(x);
    const language = getOption(ctor, o, "language", "string", undefined, undefined);
    if (language !== undefined) { if (!/^([a-z]{2,3}|[a-z]{5,8})$/i.test(language)) throw new RangeError("Incorrect locale information provided"); p.language = language; }
    const script = getOption(ctor, o, "script", "string", undefined, undefined);
    if (script !== undefined) { if (!/^[a-z]{4}$/i.test(script)) throw new RangeError("Incorrect locale information provided"); p.script = script; }
    const region = getOption(ctor, o, "region", "string", undefined, undefined);
    if (region !== undefined) { if (!/^([a-z]{2}|[0-9]{3})$/i.test(region)) throw new RangeError("Incorrect locale information provided"); p.region = region; }
    const kw = [["ca", getOption(ctor, o, "calendar", "string", undefined, undefined)], ["co", getOption(ctor, o, "collation", "string", undefined, undefined)],
      ["hc", getOption(ctor, o, "hourCycle", "string", ["h11", "h12", "h23", "h24"], undefined)],
      ["kf", getOption(ctor, o, "caseFirst", "string", ["upper", "lower", "false"], undefined)],
      ["kn", (() => { const v = getOption(ctor, o, "numeric", "boolean", undefined, undefined); return v === undefined ? undefined : String(v); })()],
      ["nu", getOption(ctor, o, "numberingSystem", "string", undefined, undefined)]];
    for (const [k, v] of kw) {
      if (v === undefined) continue;
      if ((k === "ca" || k === "co" || k === "nu") && !TYPE.test(v)) throw new RangeError("Incorrect locale information provided");
      p.keywords.set(k, v);
    }
    let out = baseOf(p);
    const ks = [...p.keywords.keys()].sort();
    const u = [...p.attributes, ...ks.map((k) => (p.keywords.get(k) === "" || p.keywords.get(k) === "true" ? k : `${k}-${p.keywords.get(k)}`))];
    const exts = [...p.other.filter((e) => e[0] !== "x"), ...(u.length ? ["u-" + u.join("-")] : [])].sort();
    if (exts.length) out += "-" + exts.join("-");
    const xp = p.other.find((e) => e[0] === "x");
    if (xp) out += "-" + xp;
    slots.set(this, { kind: "Locale", tag: canonical(out) });
  }
  maximize() { const s = slot(this, "Locale", "Intl.Locale.prototype.maximize"); return new Locale(withBase(s.tag, N.likely(baseOf(parseTag(s.tag)), true))); }
  minimize() { const s = slot(this, "Locale", "Intl.Locale.prototype.minimize"); return new Locale(withBase(s.tag, N.likely(baseOf(parseTag(s.tag)), false))); }
  toString() { return slot(this, "Locale", "Intl.Locale.prototype.toString").tag; }
  toJSON() { return slot(this, "Locale", "Intl.Locale.prototype.toJSON").tag; }
  get baseName() { return baseOf(parseTag(slot(this, "Locale", "Intl.Locale.prototype.baseName").tag)); }
  get language() { return parseTag(slot(this, "Locale", "Intl.Locale.prototype.language").tag).language; }
  get script() { return parseTag(slot(this, "Locale", "Intl.Locale.prototype.script").tag).script; }
  get region() { return parseTag(slot(this, "Locale", "Intl.Locale.prototype.region").tag).region; }
  get variants() { const v = parseTag(slot(this, "Locale", "Intl.Locale.prototype.variants").tag).variants; return v.length ? v.join("-") : undefined; }
  get calendar() { return localeKeyword(slot(this, "Locale", "Intl.Locale.prototype.calendar"), "ca"); }
  get collation() { return localeKeyword(slot(this, "Locale", "Intl.Locale.prototype.collation"), "co"); }
  get hourCycle() { return localeKeyword(slot(this, "Locale", "Intl.Locale.prototype.hourCycle"), "hc"); }
  get caseFirst() { return localeKeyword(slot(this, "Locale", "Intl.Locale.prototype.caseFirst"), "kf"); }
  get numeric() { const v = localeKeyword(slot(this, "Locale", "Intl.Locale.prototype.numeric"), "kn"); return v === "" || v === "true"; }
  get numberingSystem() { return localeKeyword(slot(this, "Locale", "Intl.Locale.prototype.numberingSystem"), "nu"); }
  getCalendars() {
    const s = slot(this, "Locale", "Intl.Locale.prototype.getCalendars");
    const ca = localeKeyword(s, "ca");
    if (ca) return [ca];
    const c = N.calendarOf(baseOf(parseTag(s.tag)));
    return [CALENDAR_BCP[c] ?? c];
  }
  getCollations() { const co = localeKeyword(slot(this, "Locale", "Intl.Locale.prototype.getCollations"), "co"); return co ? [co] : ["emoji", "eor"]; }
  getHourCycles() { const s = slot(this, "Locale", "Intl.Locale.prototype.getHourCycles"); const hc = localeKeyword(s, "hc"); return [hc ?? N.hourCycle(baseOf(parseTag(s.tag)))]; }
  getNumberingSystems() { const s = slot(this, "Locale", "Intl.Locale.prototype.getNumberingSystems"); const nu = localeKeyword(s, "nu"); return [nu ?? N.numberingOf(baseOf(parseTag(s.tag)))]; }
  getTimeZones() { const s = slot(this, "Locale", "Intl.Locale.prototype.getTimeZones"); return parseTag(s.tag).region === undefined ? undefined : []; }
  getTextInfo() { const s = slot(this, "Locale", "Intl.Locale.prototype.getTextInfo"); return { direction: RTL.includes(parseTag(s.tag).language) ? "rtl" : "ltr" }; }
  getWeekInfo() {
    const s = slot(this, "Locale", "Intl.Locale.prototype.getWeekInfo");
    const [firstDay, minimalDays, ws, we] = N.weekInfo(s.tag);
    const weekend = [];
    for (let d = ws; ; d = d % 7 + 1) { weekend.push(d); if (d === we || weekend.length >= 7) break; }
    return { firstDay, weekend, minimalDays };
  }
}
function withBase(t, base) {
  const i = t.search(/-[a-wyz0-9]-|-x-/i);
  return i < 0 ? base : base + t.slice(i);
}
tag(Locale.prototype, "Intl.Locale");

// ---- DisplayNames ----------------------------------------------------------------------------------------------------

const FIELDS = ["era", "year", "quarter", "month", "weekOfYear", "weekday", "day", "dayPeriod", "hour", "minute", "second", "timeZoneName"];
class DisplayNames {
  constructor(locales, options) {
    const ctor = "Intl.DisplayNames";
    if (options === undefined) throw new TypeError("Required option 'type' is missing");
    const o = toOptions(options);
    const s = { kind: "DisplayNames" };
    getOption(ctor, o, "localeMatcher", "string", ["lookup", "best fit"], "best fit");
    const r = resolveLocale(locales, [], {});
    s.locale = r.locale;
    s.icu = r.data;
    s.style = getOption(ctor, o, "style", "string", ["narrow", "short", "long"], "long");
    s.type = getOption(ctor, o, "type", "string", ["language", "region", "script", "currency", "calendar", "dateTimeField"], undefined);
    if (s.type === undefined) throw new TypeError("Required option 'type' is missing");
    s.fallback = getOption(ctor, o, "fallback", "string", ["code", "none"], "code");
    s.languageDisplay = getOption(ctor, o, "languageDisplay", "string", ["dialect", "standard"], "dialect");
    slots.set(this, s);
  }
  static supportedLocalesOf(locales, options = undefined) { return supportedLocales(locales, options); }
  of(code) {
    const s = slot(this, "DisplayNames", "Intl.DisplayNames.prototype.of");
    code = String(code);
    const bad = () => { throw new RangeError("invalid_argument"); };
    let c = code, name = null;
    const style = ["long", "short", "narrow"].indexOf(s.style);
    switch (s.type) {
      case "language": c = canonical(code); if (!/^([a-z]{2,3}|[a-z]{5,8})(-[a-z]{4})?(-([a-z]{2}|[0-9]{3}))?(-([a-z0-9]{5,8}|[0-9][a-z0-9]{3}))*$/i.test(c)) bad(); name = N.displayName(s.icu, 0, c, style, s.languageDisplay === "dialect"); break;
      case "region": if (!/^([a-z]{2}|[0-9]{3})$/i.test(code)) bad(); c = code.toUpperCase(); name = N.displayName(s.icu, 1, c, style, false); break;
      case "script": if (!/^[a-z]{4}$/i.test(code)) bad(); c = code[0].toUpperCase() + code.slice(1).toLowerCase(); name = N.displayName(s.icu, 2, c, style, false); break;
      case "currency": if (!/^[a-z]{3}$/i.test(code)) bad(); c = code.toUpperCase(); name = N.displayName(s.icu, 3, c, style, false); break;
      case "calendar": if (!TYPE.test(code)) bad(); c = code.toLowerCase(); name = null; break;
      case "dateTimeField": { const i = FIELDS.indexOf(code); if (i < 0) bad(); name = N.displayName(s.icu, 4, i, style, false); break; }
    }
    if (name !== null && name !== c) return name;
    return s.fallback === "code" ? c : undefined;
  }
  resolvedOptions() {
    const s = slot(this, "DisplayNames", "Intl.DisplayNames.prototype.resolvedOptions");
    const o = { locale: s.locale, style: s.style, type: s.type, fallback: s.fallback };
    if (s.type === "language") o.languageDisplay = s.languageDisplay;
    return o;
  }
}
tag(DisplayNames.prototype, "Intl.DisplayNames");

// ---- Intl ---------------------------------------------------------------------------------------------------------------

const Intl = {};
methods(Intl, {
  getCanonicalLocales(locales) { return canonicalList(locales); },
  supportedValuesOf(key) {
    switch (String(key)) {
      case "calendar": return calendarList().slice();
      case "collation": return collationList().slice();
      case "currency": return N.values("currency").sort();
      case "numberingSystem": return numberingList().slice();
      case "timeZone": return [...new Set(N.values("timeZone"))].sort();
      case "unit": return UNITS.slice();
    }
    throw new RangeError(`Invalid key : ${String(key)}`);
  },
});
for (const [name, c] of [["Collator", Collator], ["DateTimeFormat", DateTimeFormat], ["DisplayNames", DisplayNames], ["ListFormat", ListFormat],
  ["Locale", Locale], ["NumberFormat", NumberFormat], ["PluralRules", PluralRules], ["RelativeTimeFormat", RelativeTimeFormat], ["Segmenter", Segmenter]])
  defineValue(Intl, name, c);
for (const c of [NumberFormat, DateTimeFormat, Collator]) {
  Object.defineProperty(c, "prototype", { writable: false, enumerable: false, configurable: false });
  defineValue(c.prototype, "constructor", c);
}
tag(Intl, "Intl");
defineValue(globalThis, "Intl", Intl);

// ---- the methods of the built-ins that take locales ---------------------------------------------------------------------

/* Formatters made for the built-ins' methods, kept when made from a locale string (or none) and no options. */
const kept = new Map();
function keptFor(key, locales, options, make) {
  if (options !== undefined || (locales !== undefined && typeof locales !== "string")) return make();
  const k = `${key}|${locales ?? ""}`;
  let f = kept.get(k);
  if (f === undefined) { if (kept.size > 64) kept.clear(); f = make(); kept.set(k, f); }
  return f;
}
const dateValue = (d) => Date.prototype.getTime.call(d);
function dateLocale(d, locales, options, required, defaults) {
  const t = dateValue(d);
  if (Number.isNaN(t)) return "Invalid Date";
  const f = keptFor(`date-${required}-${defaults}`, locales, options,
    () => createDateTimeFormat(Object.create(DateTimeFormat.prototype), locales, options, required, defaults));
  return N.dfFormat(slots.get(f).h, t, false);
}
function thisNumber(v) {
  if (typeof v === "number") return v;
  return Number.prototype.valueOf.call(v);
}
function thisBigInt(v) {
  if (typeof v === "bigint") return v;
  return BigInt.prototype.valueOf.call(v);
}
const stringOf = (v, what) => {
  if (v === undefined || v === null) throw new TypeError(`String.prototype.${what} called on null or undefined`);
  return String(v);
};
function caseLocale(locales) {
  const list = canonicalList(locales);
  return list.length ? list[0] : defaultLocale();
}
const builtins = {
  Date: {
    toLocaleString(locales = undefined, options = undefined) { return dateLocale(this, locales, options, "any", "all"); },
    toLocaleDateString(locales = undefined, options = undefined) { return dateLocale(this, locales, options, "date", "date"); },
    toLocaleTimeString(locales = undefined, options = undefined) { return dateLocale(this, locales, options, "time", "time"); },
  },
  Number: {
    toLocaleString(locales = undefined, options = undefined) {
      const x = thisNumber(this);
      return N.nfFormat(slots.get(keptFor("number", locales, options, () => new NumberFormat(locales, options))).h, x, false);
    },
  },
  BigInt: {
    toLocaleString(locales = undefined, options = undefined) {
      const x = thisBigInt(this);
      return N.nfFormat(slots.get(keptFor("number", locales, options, () => new NumberFormat(locales, options))).h, x.toString(), false);
    },
  },
  String: {
    localeCompare(that, locales = undefined, options = undefined) {
      const s = stringOf(this, "localeCompare");
      return N.colCompare(slots.get(keptFor("collator", locales, options, () => new Collator(locales, options))).h, s, String(that));
    },
    toLocaleUpperCase(locales = undefined) { return N.caseMap(stringOf(this, "toLocaleUpperCase"), caseLocale(locales), true); },
    toLocaleLowerCase(locales = undefined) { return N.caseMap(stringOf(this, "toLocaleLowerCase"), caseLocale(locales), false); },
  },
  Array: {
    toLocaleString(locales = undefined, options = undefined) {
      const a = Object(this);
      const len = Math.min(Math.max(Math.trunc(Number(a.length)) || 0, 0), 2 ** 53 - 1);
      let out = "";
      for (let i = 0; i < len; i++) {
        if (i > 0) out += ",";
        const e = a[i];
        if (e !== undefined && e !== null) out += String(Object(e).toLocaleString(locales, options));
      }
      return out;
    },
  },
};
for (const [ctor, ms] of Object.entries(builtins)) {
  const proto = globalThis[ctor]?.prototype;
  if (proto !== undefined) methods(proto, ms);
}
return Intl;
})

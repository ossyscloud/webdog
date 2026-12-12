// A module worker for workers.html.
import { v } from "./wkmodlib.js";
postMessage("static:" + v + ":" + /\/wkmod\.js$/.test(import.meta.url));
import("./wkmodlib.js").then(function (m) { postMessage("dynamic:" + m.v); }, function (e) { postMessage("dynamic failed: " + e); });

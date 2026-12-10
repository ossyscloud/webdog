import { twice, b } from "./modb.js";
import { name } from "lib";
order.push("m2");
T("module.external", function () { return twice(2) === 4 && b === "b" && name === "lib"; });
T("module.import-meta", function () { return /\/moda\.js$/.test(import.meta.url) || import.meta.url; });
T("module.strict", function () { return this === undefined; });

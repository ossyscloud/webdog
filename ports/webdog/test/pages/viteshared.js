// shared.js
window.sharedRuns = (window.sharedRuns || 0) + 1;
var label = "shared";
function tag(x) {
	window.viteLog.push(x);
	return x + " shared";
}
export { tag as n, label as t };

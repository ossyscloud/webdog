"use strict";
(self["webpackChunksuite"] = self["webpackChunksuite"] || []).push([[101], {
  "./src/a.js": (module, exports, __webpack_require__) => {
    __webpack_require__.r(exports);
    __webpack_require__.d(exports, { "default": () => __WEBPACK_DEFAULT_EXPORT__, "name": () => name });
    var lib = __webpack_require__("./node_modules/lib/index.js");
    window.wpLog.push("a");
    const name = "a";
    const __WEBPACK_DEFAULT_EXPORT__ = () => (0, lib.greet)("a");
    T("webpack.chunk-currentScript", function () { return document.currentScript !== null && /wpchunk101\.js$/.test(document.currentScript.src) || document.currentScript; });
  }
}]);

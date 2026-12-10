// How ../pages/vite.html and its scripts were made: see main.js.
export default {
  base: "./",
  logLevel: "warn",
  build: {
    outDir: "dist", minify: false, modulePreload: { polyfill: true }, target: "es2020", cssCodeSplit: true,
    rollupOptions: { output: { entryFileNames: "vite[name].js", chunkFileNames: "vite[name].js", assetFileNames: "vite[name][extname]", manualChunks: (id) => id.includes("shared") ? "shared" : undefined } },
  },
};

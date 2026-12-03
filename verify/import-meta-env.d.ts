// Minimal ambient shim for `import.meta.env` so `tsc` can check src without
// installing the full vite toolchain. The real build uses vite/client.
interface ImportMeta {
  env: {
    DEV: boolean
    PROD: boolean
    [key: string]: any
  }
}

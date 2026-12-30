import { readFile } from 'node:fs/promises';
import { extname } from 'node:path';

const runner = new URL('./runner.js', import.meta.url).href;
const extensions = ['.ts', '.mts', '.js', '.mjs', '/index.ts', '/index.js'];
let active = false;
let cacheBust = '';

function withCacheBust(resolved) {
  if (!cacheBust || !resolved?.url?.startsWith('file:')) return resolved;
  if (resolved.url === runner || resolved.url.includes('/node_modules/')) return resolved;
  const u = new URL(resolved.url);
  if (!u.searchParams.has('bw_run')) {
    u.searchParams.set('bw_run', cacheBust);
    return { ...resolved, url: u.href };
  }
  return resolved;
}

export function initialize({ port }) {
  port.on('message', msg => {
    if (typeof msg === 'boolean') {
      active = msg;
      cacheBust = '';
    } else {
      active = Boolean(msg?.active);
      cacheBust = msg?.cacheBust || '';
    }
    port.postMessage(active);
  });
}

export async function resolve(specifier, context, nextResolve) {
  if (active && (specifier === '@playwright/test' || specifier === 'bloodwright-core/test')) {
    return { url: runner, shortCircuit: true };
  }
  if (active && /^\.\.?\//.test(specifier) && context.parentURL?.startsWith('file:')) {
    const parent = new URL(context.parentURL);
    parent.search = '';
    parent.hash = '';
    const url = new URL(specifier, parent);
    if (!extname(url.pathname)) {
      try { return withCacheBust(await nextResolve(specifier, context)); }
      catch (error) {
        const missing = new Set(['ERR_MODULE_NOT_FOUND', 'ERR_UNSUPPORTED_DIR_IMPORT']);
        if (!missing.has(error.code)) throw error;
        for (const extension of extensions) {
          const candidate = new URL(url);
          candidate.pathname = candidate.pathname.replace(/\/$/, '') + extension;
          try { return withCacheBust(await nextResolve(candidate.href, context)); }
          catch (cause) { if (!missing.has(cause.code)) throw cause; }
        }
        throw error;
      }
    }
    return withCacheBust(await nextResolve(specifier, context));
  }
  return nextResolve(specifier, context);
}

export async function load(url, context, nextLoad) {
  if (active && url.startsWith('file:') && /\.(?:ts|mts)$/.test(new URL(url).pathname)) {
    const [major, minor] = process.versions.node.split('.').map(Number);
    if (major === 22 && minor < 7) throw new Error('TypeScript specs require Node.js 22.7 or later');
    const clean = new URL(url);
    clean.search = '';
    clean.hash = '';
    return { format: 'module-typescript', source: await readFile(clean, 'utf8'), shortCircuit: true };
  }
  return nextLoad(url, context);
}

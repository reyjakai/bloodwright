import { readFile } from 'node:fs/promises';

const runner = new URL('./runner.js', import.meta.url).href;
let active = false;

export function initialize({ port }) {
  port.on('message', enabled => {
    active = enabled;
    port.postMessage(enabled);
  });
}

export function resolve(specifier, context, nextResolve) {
  if (active && (specifier === '@playwright/test' || specifier === 'bloodwright-core/test')) {
    return { url: runner, shortCircuit: true };
  }
  return nextResolve(specifier, context);
}

export async function load(url, context, nextLoad) {
  if (active && url.startsWith('file:') && /\.(?:ts|mts)$/.test(new URL(url).pathname)) {
    const [major, minor] = process.versions.node.split('.').map(Number);
    if (major === 22 && minor < 7) throw new Error('TypeScript specs require Node.js 22.7 or later');
    const path = new URL(url);
    return { format: 'module-typescript', source: await readFile(path, 'utf8'), shortCircuit: true };
  }
  return nextLoad(url, context);
}

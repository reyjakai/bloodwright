import { createRequire } from 'node:module';

const require = createRequire(import.meta.url);

export function loadPeer(name, { optional = false } = {}) {
  let path;
  try {
    path = require.resolve(name);
  } catch (error) {
    if (error.code !== 'MODULE_NOT_FOUND') throw error;
    if (optional) return undefined;
    const install = name === '@playwright/test' ? 'npm install -D @playwright/test' : 'npm install playwright';
    throw new Error(`Missing optional peer dependency "${name}". Run: ${install}`, { cause: error });
  }
  return require(path);
}

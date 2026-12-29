import { createRequire } from 'node:module';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';

const ownRequire = createRequire(import.meta.url);

export function loadPeer(name, { optional = false } = {}) {
  const resolvers = [];
  try {
    resolvers.push(createRequire(pathToFileURL(join(process.cwd(), 'package.json'))));
  } catch {
    // Ignore if cwd is inaccessible; fall back to package-local resolution.
  }
  resolvers.push(ownRequire);

  let winner;
  let lastError;
  for (const req of resolvers) {
    try {
      const resolvedPath = req.resolve(name);
      winner = { req, resolvedPath };
      break;
    } catch (error) {
      if (error.code !== 'MODULE_NOT_FOUND') throw error;
      lastError = error;
    }
  }
  if (!winner) {
    if (optional) return undefined;
    const install = name === '@playwright/test' ? 'npm install -D @playwright/test' : 'npm install playwright';
    throw new Error(`Missing optional peer dependency "${name}". Run: ${install}`, { cause: lastError });
  }
  return winner.req(winner.resolvedPath);
}

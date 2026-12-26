import { readdir, readFile } from 'node:fs/promises';

/** @typedef {{ pssMiB: number, rssMiB: number, processCount: number }} Memory */

/** @param {unknown} error */
function disappeared(error) {
  return error instanceof Error && 'code' in error &&
    (error.code === 'ENOENT' || error.code === 'ESRCH');
}

/** @param {number} pid @param {string} file */
async function readProcess(pid, file) {
  try {
    return await readFile(`/proc/${pid}/${file}`, 'utf8');
  } catch (error) {
    if (!disappeared(error)) throw error;
  }
}

export async function processChildren() {
  if (process.platform !== 'linux') throw new Error('Memory sampling requires Linux /proc');
  /** @type {Map<number, number[]>} */
  const children = new Map();
  await Promise.all((await readdir('/proc')).filter(name => /^\d+$/.test(name)).map(async name => {
    const pid = Number(name);
    const stat = await readProcess(pid, 'stat');
    if (stat === undefined) return;
    // The parenthesized command can itself contain spaces or closing parentheses.
    const parent = Number(stat.slice(stat.lastIndexOf(') ') + 2).split(' ', 2)[1]);
    const siblings = children.get(parent);
    if (siblings) siblings.push(pid);
    else children.set(parent, [pid]);
  }));
  return children;
}

/**
 * @param {number} rootPid
 * @param {Map<number, number[]>} [children]
 * @returns {Promise<Memory>}
 */
export async function sampleMemory(rootPid, children) {
  if (!Number.isSafeInteger(rootPid) || rootPid < 1) throw new Error('Expected a positive root PID');
  children ??= await processChildren();
  const pids = new Set([rootPid]);
  for (const pid of pids) {
    for (const child of children.get(pid) ?? []) pids.add(child);
  }
  let pssKiB = 0;
  let rssKiB = 0;
  let processCount = 0;
  await Promise.all([...pids].map(async pid => {
    const rollup = await readProcess(pid, 'smaps_rollup');
    if (rollup === undefined) return;
    const pss = /^Pss:\s+(\d+) kB$/m.exec(rollup);
    const rss = /^Rss:\s+(\d+) kB$/m.exec(rollup);
    if (!pss || !rss) throw new Error(`Missing PSS or RSS for PID ${pid}`);
    pssKiB += Number(pss[1]);
    rssKiB += Number(rss[1]);
    processCount++;
  }));
  return { pssMiB: pssKiB / 1024, rssMiB: rssKiB / 1024, processCount };
}

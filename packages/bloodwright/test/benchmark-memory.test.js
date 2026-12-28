import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import test from 'node:test';
import { maxMemory, sampleMemory } from '../../../benchmarks/memory.mjs';

test('Linux memory sampler includes descendants of the requested PID', { skip: process.platform !== 'linux' }, async () => {
  const child = spawn(process.execPath, ['-e', 'setInterval(() => {}, 1000)']);
  const exited = once(child, 'exit');
  try {
    await once(child, 'spawn');
    const memory = await sampleMemory(process.pid);
    assert(memory.processCount >= 2);
    assert(memory.pssMiB > 0 && memory.rssMiB >= memory.pssMiB);
    assert(memory.privateMiB > 0 && memory.privateMiB <= memory.rssMiB);
    assert(memory.committedMiB > 0);
  } finally {
    child.kill();
    await exited;
  }
});

test('Linux memory sampler omits missing processes and rejects invalid root PIDs', { skip: process.platform !== 'linux' }, async () => {
  assert.deepEqual(await sampleMemory(Number.MAX_SAFE_INTEGER, new Map()), {
    pssMiB: 0, rssMiB: 0, privateMiB: 0, committedMiB: 0, processCount: 0,
  });
  await assert.rejects(sampleMemory(0), /positive root PID/);
});

test('maxMemory keeps the largest value of each metric', () => {
  assert.deepEqual(maxMemory(
    { pssMiB: 2, rssMiB: 9, privateMiB: 1, committedMiB: 40, processCount: 3 },
    { pssMiB: 5, rssMiB: 7, privateMiB: 4, committedMiB: 30, processCount: 2 },
  ), { pssMiB: 5, rssMiB: 9, privateMiB: 4, committedMiB: 40, processCount: 3 });
});

import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import test from 'node:test';
import { sampleMemory } from '../../../benchmarks/memory.mjs';

test('Linux memory sampler includes descendants of the requested PID', { skip: process.platform !== 'linux' }, async () => {
  const child = spawn(process.execPath, ['-e', 'setInterval(() => {}, 1000)']);
  const exited = once(child, 'exit');
  try {
    await once(child, 'spawn');
    const memory = await sampleMemory(process.pid);
    assert(memory.processCount >= 2);
    assert(memory.pssMiB > 0 && memory.rssMiB >= memory.pssMiB);
  } finally {
    child.kill();
    await exited;
  }
});

test('Linux memory sampler omits missing processes and rejects invalid root PIDs', { skip: process.platform !== 'linux' }, async () => {
  assert.deepEqual(await sampleMemory(Number.MAX_SAFE_INTEGER, new Map()), {
    pssMiB: 0, rssMiB: 0, processCount: 0,
  });
  await assert.rejects(sampleMemory(0), /positive root PID/);
});

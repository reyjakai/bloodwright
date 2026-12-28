import assert from 'node:assert/strict';
import { PassThrough } from 'node:stream';
import { test } from 'node:test';
import { pipeTransport } from '../cdp-transport.js';
import { CDPClient } from '../direct.js';

function fixture(t) {
  const input = new PassThrough();
  const output = new PassThrough();
  const client = new CDPClient(pipeTransport(input, output), 0);
  t.after(() => client.close());
  return { client, input, output };
}

test('frames outgoing CDP commands and reads split and coalesced pipe messages', async (t) => {
  const { client, input, output } = fixture(t);
  const events = [];
  client.on('event', event => events.push(event));
  let written;
  input.on('data', chunk => { written = chunk.toString(); });
  const command = client.send('Runtime.evaluate', { expression: '1' }, 'session');
  assert.equal(written, '{"id":1,"method":"Runtime.evaluate","params":{"expression":"1"},"sessionId":"session"}\0');
  const response = Buffer.from('{"id":1,"result":{"value":"🩸"}}\0');
  const split = response.indexOf(Buffer.from('🩸'));
  output.write(response.subarray(0, split + 1));
  output.write(response.subarray(split + 1, split + 2));
  assert.deepEqual(events, []);
  output.write(Buffer.concat([response.subarray(split + 2),
    Buffer.from('{"method":"first"}\0{"method":"second"}\0{"method":"th')]));
  assert.deepEqual(await command, { value: '🩸' });
  assert.deepEqual(events, [{ method: 'first' }, { method: 'second' }]);
  output.write(Buffer.from('ird"}\0'));
  assert.deepEqual(events.at(-1), { method: 'third' });
});

test('invalid or empty CDP pipe frames reject pending commands and stop processing the chunk', async (t) => {
  for (const frame of ['', '{']) {
    const { client, output } = fixture(t);
    const reject = assert.rejects(client.send('Browser.getVersion'), /Invalid CDP message/);
    client.on('event', () => assert.fail('processed a message after disconnect'));
    output.write(Buffer.from(frame + '\0{"method":"unexpected"}\0'));
    await reject;
    await assert.rejects(client.send('Browser.getVersion'), /closed/);
  }
});

test('pipe EOF, stream errors, and explicit close reject pending commands and disconnect once', async (t) => {
  for (const [action, reason] of [
    [({ output }) => output.end(Buffer.from('{"id":1')), /CDP pipe closed/],
    [({ input }) => input.destroy(new Error('write failed')), /CDP pipe failed/],
    [({ client }) => client.close(), /CDP client is closed/],
  ]) {
    const pipes = fixture(t);
    const { client, input, output } = pipes;
    let disconnects = 0;
    client.on('disconnect', () => { disconnects++; });
    const reject = assert.rejects(client.send('Browser.getVersion'), reason);
    await action(pipes);
    await reject;
    await client.close();
    assert.equal(disconnects, 1);
    assert.ok(input.destroyed);
    assert.ok(output.destroyed);
  }
});

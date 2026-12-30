import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { createServer } from 'node:net';
import { PassThrough } from 'node:stream';
import { test } from 'node:test';
import { openRawWebSocketTransport, pipeTransport } from '../cdp-transport.js';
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

test('openRawWebSocketTransport enforces RFC 6455 handshake, frame rules, coalesced frames, early RST/FIN, and pre-aborted signals', async (t) => {
  const WS_GUID = '258EAFA5-E914-47DA-95CA-C5AB0DC85B11';
  const makeServerFrame = (b0, payload, masked = false) => {
    const len = payload.length;
    const hdr = [b0];
    const maskBit = masked ? 0x80 : 0;
    if (len < 126) hdr.push(maskBit | len);
    else if (len <= 65535) hdr.push(maskBit | 126, (len >> 8) & 0xff, len & 0xff);
    else {
      const b = Buffer.alloc(9);
      b[0] = maskBit | 127;
      b.writeBigUInt64BE(BigInt(len), 1);
      hdr.push(...b);
    }
    const parts = [Buffer.from(hdr)];
    if (masked) parts.push(Buffer.from([1, 2, 3, 4]));
    parts.push(payload);
    return Buffer.concat(parts);
  };
  const acceptOf = req => {
    const m = /Sec-WebSocket-Key:\s*([^\r\n]+)/i.exec(req);
    return createHash('sha1').update((m ? m[1].trim() : '') + WS_GUID).digest('base64');
  };
  const withServer = async (onConn) => {
    const srv = createServer(onConn);
    await new Promise(r => srv.listen(0, '127.0.0.1', r));
    t.after(() => srv.close());
    return new URL(`ws://127.0.0.1:${srv.address().port}/devtools/browser/test`);
  };

  // 1. Pre-aborted AbortSignal returns a rejected Promise (never throws synchronously)
  const preAborted = AbortSignal.abort(new Error('already-aborted'));
  const pAborted = openRawWebSocketTransport(new URL('ws://127.0.0.1:1/x'), 1000, preAborted);
  await assert.rejects(pAborted, /already-aborted/);

  // 2. Handshake rejections (bad status, missing Upgrade/Connection, duplicate accept, unexpected extension)
  for (const badResp of [
    req => `HTTP/1.1 101-evil\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${acceptOf(req)}\r\n\r\n`,
    req => `HTTP/1.1 101 Switching Protocols\r\nSec-WebSocket-Accept: ${acceptOf(req)}\r\n\r\n`,
    req => `HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${acceptOf(req)}\r\nSec-WebSocket-Accept: bad\r\n\r\n`,
    req => `HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${acceptOf(req)}\r\nSec-WebSocket-Extensions: permessage-deflate\r\n\r\n`,
  ]) {
    const url = await withServer(sock => {
      sock.once('data', d => sock.end(badResp(d.toString('latin1'))));
    });
    await assert.rejects(openRawWebSocketTransport(url, 2000), /CDP WebSocket/);
  }

  // 3. Coalesced >20 KiB initial WS frame right after 101 headers succeeds
  {
    const bigPayload = Buffer.from('A'.repeat(20_000));
    const url = await withServer(sock => {
      sock.once('data', d => {
        const hdr = `HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${acceptOf(d.toString('latin1'))}\r\n\r\n`;
        sock.write(Buffer.concat([Buffer.from(hdr), makeServerFrame(0x81, bigPayload)]));
      });
    });
    const tr = await openRawWebSocketTransport(url, 2000);
    const got = await new Promise((res, rej) => tr.listen({ message: res, error: e => rej(new Error(e)), close: () => rej(new Error('closed')) }));
    assert.equal(got.length, 20_000);
    tr.close();
  }

  // 4. Early FIN before listen() delivers close instead of hanging
  {
    const url = await withServer(sock => {
      sock.once('data', d => {
        sock.end(`HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${acceptOf(d.toString('latin1'))}\r\n\r\n`);
      });
    });
    const tr = await openRawWebSocketTransport(url, 2000);
    await new Promise(r => setTimeout(r, 30));
    const reason = await new Promise(res => tr.listen({ message() {}, error: res, close: res }));
    assert.match(reason, /CDP WebSocket/);
    tr.close();
  }

  // 5. Invalid frames (RSV bits, masked server frame, fragmented control, reserved opcode, invalid UTF-8) fail closed
  const badFrames = [
    makeServerFrame(0xC1, Buffer.from('hi')),                  // RSV1 set
    makeServerFrame(0x81, Buffer.from('hi'), true),            // server masked
    makeServerFrame(0x09, Buffer.from('ping')),                // fragmented ping
    makeServerFrame(0x83, Buffer.from('hi')),                  // reserved opcode
    makeServerFrame(0x80, Buffer.from('cont')),                // unexpected continuation
    makeServerFrame(0x81, Buffer.from([0xff, 0xfe])),          // invalid UTF-8
  ];
  for (const frame of badFrames) {
    const url = await withServer(sock => {
      sock.once('data', d => {
        const hdr = `HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${acceptOf(d.toString('latin1'))}\r\n\r\n`;
        sock.write(Buffer.concat([Buffer.from(hdr), frame]));
      });
    });
    const tr = await openRawWebSocketTransport(url, 2000);
    const err = await new Promise((res, rej) => tr.listen({
      message: () => rej(new Error('accepted invalid frame')),
      error: res,
      close: res,
    }));
    assert.match(err, /CDP WebSocket/);
    tr.close();
  }
});

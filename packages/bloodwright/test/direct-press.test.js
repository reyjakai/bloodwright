import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { createServer } from 'node:http';
import { test } from 'node:test';
import { launchDirectSession } from '../direct-session.js';

const wsGuid = '258EAFA5-E914-47DA-95CA-C5AB0DC85B11';

function encodeServerText(text) {
  const payload = Buffer.from(text, 'utf8');
  if (payload.length < 126) return Buffer.concat([Buffer.from([0x81, payload.length]), payload]);
  const header = Buffer.alloc(4);
  header[0] = 0x81;
  header[1] = 126;
  header.writeUInt16BE(payload.length, 2);
  return Buffer.concat([header, payload]);
}

function decodeClientFrames(buffer) {
  const messages = [];
  let offset = 0;
  while (offset + 2 <= buffer.length) {
    const opcode = buffer[offset] & 0x0f;
    const masked = (buffer[offset + 1] & 0x80) !== 0;
    let len = buffer[offset + 1] & 0x7f;
    let pos = offset + 2;
    if (len === 126) {
      if (pos + 2 > buffer.length) break;
      len = buffer.readUInt16BE(pos);
      pos += 2;
    } else if (len === 127) {
      if (pos + 8 > buffer.length) break;
      len = Number(buffer.readBigUInt64BE(pos));
      pos += 8;
    }
    const maskLen = masked ? 4 : 0;
    if (pos + maskLen + len > buffer.length) break;
    const payload = Buffer.from(buffer.subarray(pos + maskLen, pos + maskLen + len));
    if (masked) {
      const mask = buffer.subarray(pos, pos + 4);
      for (let i = 0; i < payload.length; i++) payload[i] ^= mask[i & 3];
    }
    if (opcode === 1) messages.push(payload.toString('utf8'));
    offset = pos + maskLen + len;
  }
  return { messages, rest: buffer.subarray(offset) };
}

async function startMockCdp(t) {
  const keyEvents = [];
  const sockets = new Set();
  const server = createServer();
  server.on('upgrade', (request, socket) => {
    sockets.add(socket);
    socket.on('close', () => sockets.delete(socket));
    const key = request.headers['sec-websocket-key'];
    const accept = createHash('sha1').update(String(key) + wsGuid).digest('base64');
    socket.write(
      'HTTP/1.1 101 Switching Protocols\r\n'
      + 'Upgrade: websocket\r\n'
      + 'Connection: Upgrade\r\n'
      + `Sec-WebSocket-Accept: ${accept}\r\n\r\n`,
    );
    let buffer = Buffer.alloc(0);
    socket.on('data', (chunk) => {
      buffer = Buffer.concat([buffer, chunk]);
      const parsed = decodeClientFrames(buffer);
      buffer = parsed.rest;
      for (const raw of parsed.messages) {
        const message = JSON.parse(raw);
        let result = {};
        if (message.method === 'Target.createBrowserContext') result = { browserContextId: 'ctx-1' };
        else if (message.method === 'Target.createTarget') result = { targetId: 'tab-1' };
        else if (message.method === 'Target.attachToTarget') result = { sessionId: 'sess-1' };
        else if (message.method === 'Page.getFrameTree') {
          result = { frameTree: { frame: { id: 'frame-1', url: 'about:blank' } } };
        } else if (message.method === 'Runtime.evaluate') {
          result = { result: { objectId: 'obj-1' } };
        } else if (message.method === 'Runtime.callFunctionOn') {
          result = { result: { value: true } };
        } else if (message.method === 'Input.dispatchKeyEvent') {
          keyEvents.push(message.params);
        }
        const reply = { id: message.id, result };
        if (message.sessionId) reply.sessionId = message.sessionId;
        socket.write(encodeServerText(JSON.stringify(reply)));
      }
    });
  });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  t.after(() => {
    for (const socket of sockets) socket.destroy();
    server.close();
  });
  const cdpUrl = `ws://127.0.0.1:${server.address().port}/devtools/browser/mock`;
  return { cdpUrl, keyEvents };
}

test('DirectPage.press maps US punctuation, Control++, and non-ASCII characters without VK collisions', async (t) => {
  const { cdpUrl, keyEvents } = await startMockCdp(t);
  const browser = await launchDirectSession({ cdpUrl });
  t.after(() => browser.close());
  const context = await browser.newContext();
  const page = await context.newPage();

  const expected = [
    ['.', 190, 0, '.'],
    ['-', 189, 0, '-'],
    ['%', 53, 0, '%'],
    ['&', 55, 0, '&'],
    ["'", 222, 0, "'"],
    ['(', 57, 0, '('],
    ['!', 49, 0, '!'],
    ['"', 222, 0, '"'],
    ['#', 51, 0, '#'],
    ['$', 52, 0, '$'],
    [',', 188, 0, ','],
    ['+', 187, 0, '+'],
    ['Control++', 187, 2, undefined],
    ['😀', 0, 0, '😀'],
  ];

  for (const [chord, vk, modifiers, text] of expected) {
    keyEvents.length = 0;
    await page.press(chord);
    assert.equal(keyEvents.length, 2, chord);
    assert.equal(keyEvents[0].type, text ? 'keyDown' : 'rawKeyDown', chord);
    assert.equal(keyEvents[0].windowsVirtualKeyCode, vk, chord);
    assert.equal(keyEvents[0].modifiers, modifiers, chord);
    assert.equal(keyEvents[0].text, text, chord);
    assert.equal(keyEvents[1].type, 'keyUp', chord);
  }

  await assert.rejects(() => page.press('UnknownNamedKey'), /Unknown key/);
});

test('DirectPage.press sets KeyboardEvent.code for named keys, letters, digits, and punctuation', async (t) => {
  const { cdpUrl, keyEvents } = await startMockCdp(t);
  const browser = await launchDirectSession({ cdpUrl });
  t.after(() => browser.close());
  const context = await browser.newContext();
  const page = await context.newPage();

  const expected = [
    ['Enter', 'Enter', 13],
    ['a', 'KeyA', 65],
    ['1', 'Digit1', 49],
    ['.', 'Period', 190],
    ['+', 'Equal', 187],
    ['ArrowLeft', 'ArrowLeft', 37],
    ['F5', 'F5', 116],
    ['Space', 'Space', 32],
    ['Control++', 'Equal', 187],
  ];

  for (const [chord, code, vk] of expected) {
    keyEvents.length = 0;
    await page.press(chord);
    assert.equal(keyEvents.length, 2, chord);
    assert.equal(keyEvents[0].code, code, chord);
    assert.equal(keyEvents[0].windowsVirtualKeyCode, vk, chord);
    assert.equal(keyEvents[1].code, code, chord);
  }
});

test('DirectElement.pressSequentially maps tab to Tab and handles punctuation and emoji', async (t) => {
  const { cdpUrl, keyEvents } = await startMockCdp(t);
  const browser = await launchDirectSession({ cdpUrl });
  t.after(() => browser.close());
  const context = await browser.newContext();
  const page = await context.newPage();

  await page.locator('input').pressSequentially('a.\t-😀');
  const downs = keyEvents.filter(event => event.type !== 'keyUp');
  assert.deepEqual(
    downs.map(({ type, key, windowsVirtualKeyCode, text }) => ({ type, key, windowsVirtualKeyCode, text })),
    [
      { type: 'keyDown', key: 'a', windowsVirtualKeyCode: 65, text: 'a' },
      { type: 'keyDown', key: '.', windowsVirtualKeyCode: 190, text: '.' },
      { type: 'rawKeyDown', key: 'Tab', windowsVirtualKeyCode: 9, text: undefined },
      { type: 'keyDown', key: '-', windowsVirtualKeyCode: 189, text: '-' },
      { type: 'keyDown', key: '😀', windowsVirtualKeyCode: 0, text: '😀' },
    ],
  );
});

export function webSocketTransport(socket) {
  return {
    send: payload => socket.send(payload),
    close: () => socket.close(),
    isOpen: () => socket.readyState === WebSocket.OPEN,
    listen({ message, error, close }) {
      socket.addEventListener('message', ({ data }) => message(data));
      socket.addEventListener('error', () => error('CDP WebSocket failed'));
      socket.addEventListener('close', () => close('CDP WebSocket closed'));
    },
  };
}

export function pipeTransport(pipeIn, pipeOut) {
  let fragments = [];
  let closed = false;
  return {
    send: payload => pipeIn.write(payload + '\0'),
    close() {
      closed = true;
      fragments = [];
      pipeIn.destroy();
      pipeOut.destroy();
    },
    isOpen: () => !closed && pipeIn.writable && pipeOut.readable,
    listen({ message, error, close }) {
      pipeOut.on('data', (chunk) => {
        let start = 0;
        while (!closed && start < chunk.length) {
          const end = chunk.indexOf(0, start);
          if (end === -1) {
            fragments.push(chunk.subarray(start));
            return;
          }
          const frame = chunk.subarray(start, end);
          const payload = fragments.length ? Buffer.concat([...fragments, frame]) : frame;
          fragments = [];
          message(payload.toString('utf8'));
          start = end + 1;
        }
      });
      for (const stream of [pipeIn, pipeOut]) {
        stream.on('error', () => error('CDP pipe failed'));
        stream.on('close', () => close('CDP pipe closed'));
      }
      pipeOut.on('end', () => close('CDP pipe closed'));
    },
  };
}

import assert from 'node:assert/strict';
import { once } from 'node:events';
import { createServer } from 'node:http';

/** @param {string} title @param {string} body */
function html(title, body) {
  return `<!doctype html><html lang="en"><meta charset="utf-8"><title>${title}</title><body>${body}</body></html>`;
}

const pages = new Map([
  ['/', html('Start', '<h1>Start</h1><a href="/next">Next page</a>')],
  ['/next', html('Next', '<h1>Next</h1>')],
  ['/forms', html('Order form', `
    <h1>Workspace</h1>
    <p>Shipping details</p>
    <p data-testid="order-summary">Ready to order</p>
    <form>
      <label>Name <input name="name"></label>
      <label><input type="checkbox" name="gift"> Gift wrap</label>
      <label>Color <select name="color"><option value="red">Red</option><option value="blue">Blue</option></select></label>
      <button type="button">Submit order</button>
    </form>
  `)],
  ['/delayed', html('Delayed', `
    <button id="start">Start rendering</button><p id="result">Waiting</p>
    <script>
      document.querySelector('#start').onclick = () => {
        setTimeout(() => {
          const button = document.createElement('button');
          button.textContent = 'Open delayed item';
          button.onclick = () => { document.querySelector('#result').textContent = 'Opened'; };
          document.body.appendChild(button);
        }, 400);
      };
    </script>
  `)],
  ['/input', html('Input', `
    <h1>Input workspace</h1>
    <label>Notes <input id="notes"></label>
    <button id="target" style="position:absolute;box-sizing:border-box;left:48px;top:96px;width:144px;height:40px">
      Coordinate target
    </button>
    <p id="result">Not clicked</p>
    <script>
      document.querySelector('#target').onclick = () => { document.querySelector('#result').textContent = 'Clicked'; };
    </script>
  `)],
  ['/state', html('State', '<h1>State</h1>')],
  ['/scripts', html('Scripts', `
    <p id="init"></p>
    <script>document.querySelector('#init').textContent = String(globalThis.parityInit);</script>
  `)],
]);

export async function startFixtureServer() {
  const server = createServer((request, response) => {
    const route = request.url ?? '';
    const page = pages.get(route);
    response.setHeader('Cache-Control', 'no-store');
    if (page !== undefined) {
      response.setHeader('Content-Type', 'text/html; charset=utf-8');
      response.end(page);
    } else if (route === '/api/status' || route === '/api/header') {
      response.setHeader('Content-Type', 'text/plain; charset=utf-8');
      response.end(route === '/api/header' ? request.headers['x-parity-eval'] ?? 'missing' : 'origin');
    } else {
      response.writeHead(404).end('Not found');
    }
  });
  await once(server.listen(0, '127.0.0.1'), 'listening');
  const address = server.address();
  assert(address && typeof address !== 'string');
  return {
    origin: `http://127.0.0.1:${address.port}`,
    close: () => new Promise((resolve, reject) => {
      server.close(error => error ? reject(error) : resolve(undefined));
      server.closeAllConnections();
    }),
  };
}

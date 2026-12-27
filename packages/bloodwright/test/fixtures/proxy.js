import { createServer } from 'node:http';

// Serves a page directly, and as an HTTP proxy; `proxied.invalid` resolves only through it.
export async function startProxy(t, { requireAuth = false } = {}) {
  const server = createServer((request, response) => {
    const proxied = request.url.startsWith('http://proxied.invalid/');
    const auth = request.headers['proxy-authorization'];
    if (proxied && requireAuth && !auth) {
      return response.writeHead(407, { 'Proxy-Authenticate': 'Basic realm="proxy"' }).end();
    }
    if (request.url === '/file') {
      return response.writeHead(200, { 'Content-Disposition': 'attachment; filename="report.txt"' }).end('report');
    }
    const who = auth ? Buffer.from(auth.split(' ')[1], 'base64').toString() : 'anonymous';
    response.writeHead(200, { 'Content-Type': 'text/html' })
      .end('<h1>' + (proxied ? 'Proxied ' + who : 'Runner') + '</h1><a href="/file">Download</a>');
  });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  t.after(() => {
    server.closeAllConnections();
    server.close();
  });
  return 'http://127.0.0.1:' + server.address().port;
}

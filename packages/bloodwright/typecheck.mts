import { chromium, devices, type Browser } from 'bloodwright-core';
import { connectDirect, launchDirect } from 'bloodwright-core/direct';

export async function check(endpoint: string): Promise<Browser> {
  const cdp = await connectDirect(endpoint);
  await cdp.send<{ product: string }>('Browser.getVersion');
  cdp.on('event', (event) => event.method.toUpperCase());
  await cdp.close();
  const local = await launchDirect({ engine: 'chromium', lowMemory: false });
  await local.close();
  const browser = await chromium.launch({ cdpUrl: endpoint });
  await browser.newContext(devices['Desktop Chrome']);
  return browser;
}

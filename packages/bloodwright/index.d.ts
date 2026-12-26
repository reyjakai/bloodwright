import type { Browser, BrowserType } from 'playwright';
import type { LaunchOptions } from './direct.js';

export * from 'playwright';
export { CDPClient, connectDirect, launchDirect } from './direct.js';
export type { ConnectOptions, LaunchOptions } from './direct.js';

export const chromium: Omit<BrowserType, 'launch'> & {
  launch(options?: LaunchOptions & { slowMo?: number; headers?: Record<string, string> }): Promise<Browser>;
};

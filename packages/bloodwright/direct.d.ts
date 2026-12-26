import { EventEmitter } from 'node:events';

export interface ConnectOptions {
  /** Milliseconds per operation; 0 disables the timeout. */
  timeout?: number;
}

export interface LaunchOptions extends ConnectOptions {
  engine?: 'auto' | 'blood' | 'chromium';
  executablePath?: string;
  cdpUrl?: string;
  headless?: boolean;
  args?: string[];
  lowMemory?: boolean;
  env?: Record<string, string>;
}

export interface CDPEvent {
  method: string;
  params?: Record<string, unknown>;
  sessionId?: string;
}

export class CDPClient extends EventEmitter<{ event: [CDPEvent]; disconnect: [] }> {
  private constructor();
  readonly pid: number | undefined;
  send<Result = Record<string, unknown>>(
    method: string, params?: Record<string, unknown>, sessionId?: string
  ): Promise<Result>;
  close(): Promise<void>;
}

export function connectDirect(endpoint: string, options?: ConnectOptions): Promise<CDPClient>;
export function launchDirect(options?: LaunchOptions): Promise<CDPClient>;

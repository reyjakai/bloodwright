import type { LaunchOptions } from './direct.js';

interface Timed { timeout?: number }
interface TextOptions { exact?: boolean }
type Text = string | RegExp;

interface Finders {
  locator(selector: string): Locator;
  getByRole(role: string, options?: TextOptions & { name?: Text; includeHidden?: boolean }): Locator;
  getByLabel(text: Text, options?: TextOptions): Locator;
  getByText(text: Text, options?: TextOptions): Locator;
  getByPlaceholder(text: Text, options?: TextOptions): Locator;
  getByTestId(id: string): Locator;
}

type MouseButton = 'left' | 'right' | 'middle';
interface MouseOptions { button?: MouseButton; clickCount?: number }
interface Mouse {
  move(x: number, y: number, options?: { steps?: number }): Promise<void>;
  down(options?: MouseOptions): Promise<void>;
  up(options?: MouseOptions): Promise<void>;
  click(x: number, y: number, options?: MouseOptions & { delay?: number }): Promise<void>;
  dblclick(x: number, y: number, options?: { button?: MouseButton; delay?: number }): Promise<void>;
  wheel(deltaX: number, deltaY: number): Promise<void>;
}
type ColorScheme = 'light' | 'dark' | 'no-preference' | null;
type ReducedMotion = 'reduce' | 'no-preference' | null;

export interface Dialog {
  type(): string;
  message(): string;
  defaultValue(): string;
  accept(promptText?: string): Promise<void>;
  dismiss(): Promise<void>;
}

export interface RouteRequest {
  url(): string;
  method(): string;
  headers(): Record<string, string>;
  postData(): string | null;
  resourceType(): string;
}

export interface Route {
  request(): RouteRequest;
  abort(errorCode?: string): Promise<void>;
  continue(overrides?: { url?: string; method?: string; headers?: Record<string, string>; postData?: string | Buffer | Uint8Array }): Promise<void>;
  fulfill(options?: { status?: number; headers?: Record<string, string>; contentType?: string; body?: string | Buffer | Uint8Array; json?: unknown }): Promise<void>;
  fallback(): Promise<void>;
}

export class Page implements Finders {
  private constructor();
  keyboard: {
    press(key: string): Promise<void>;
    type(text: string, options?: { delay?: number }): Promise<void>;
    insertText(text: string): Promise<void>;
  };
  mouse: Mouse;
  context(): BrowserContext;
  emulateMedia(options?: {
    media?: 'screen' | 'print' | null; colorScheme?: ColorScheme; reducedMotion?: ReducedMotion;
  }): Promise<void>;
  setViewportSize(size: { width: number; height: number }): Promise<void>;
  addInitScript<Arg>(script: string | { path?: string; content?: string } | ((arg: Arg) => unknown), arg?: Arg): Promise<void>;
  route(pattern: string | RegExp | ((url: URL) => boolean), handler: (route: Route, request: RouteRequest) => unknown): Promise<void>;
  unroute(pattern: string | RegExp | ((url: URL) => boolean), handler?: (route: Route, request: RouteRequest) => unknown): Promise<void>;
  on(event: 'dialog', listener: (dialog: Dialog) => unknown): this;
  on(event: string, listener: (...args: any[]) => unknown): this;
  once(event: 'dialog', listener: (dialog: Dialog) => unknown): this;
  once(event: string, listener: (...args: any[]) => unknown): this;
  off(event: 'dialog', listener: (dialog: Dialog) => unknown): this;
  off(event: string, listener: (...args: any[]) => unknown): this;
  removeListener(event: 'dialog', listener: (dialog: Dialog) => unknown): this;
  removeListener(event: string, listener: (...args: any[]) => unknown): this;
  /** Resolves with the first truthy value itself, not a JSHandle. */
  waitForFunction<Result, Arg = undefined>(
    fn: string | ((arg: Arg) => Result), arg?: Arg, options?: Timed
  ): Promise<Awaited<Result>>;
  locator: Finders['locator'];
  getByRole: Finders['getByRole'];
  getByLabel: Finders['getByLabel'];
  getByText: Finders['getByText'];
  getByPlaceholder: Finders['getByPlaceholder'];
  getByTestId: Finders['getByTestId'];
  setContent(html: string, options?: Timed): Promise<void>;
  goto(url: string, options?: Timed): Promise<void>;
  reload(options?: Timed): Promise<void>;
  send<Result = Record<string, unknown>>(method: string, params?: Record<string, unknown>): Promise<Result>;
  title(): Promise<string>;
  url(): string;
  content(): Promise<string>;
  evaluate<Result = unknown>(expression: string): Promise<Result>;
  evaluate<Result>(fn: () => Result): Promise<Awaited<Result>>;
  evaluate<Result, Arg>(fn: (arg: Arg) => Result, arg: Arg): Promise<Awaited<Result>>;
  close(): Promise<void>;
}

export class Locator implements Finders {
  private constructor();
  locator: Finders['locator'];
  getByRole: Finders['getByRole'];
  getByLabel: Finders['getByLabel'];
  getByText: Finders['getByText'];
  getByPlaceholder: Finders['getByPlaceholder'];
  getByTestId: Finders['getByTestId'];
  first(): Locator;
  last(): Locator;
  nth(index: number): Locator;
  filter(options: { hasText: Text }): Locator;
  click(options?: Timed & MouseOptions & { delay?: number }): Promise<void>;
  dblclick(options?: Timed & { button?: MouseButton; delay?: number }): Promise<void>;
  dispatchEvent(type: string, eventInit?: Record<string, unknown>, options?: Timed): Promise<void>;
  hover(options?: Timed): Promise<void>;
  focus(options?: Timed): Promise<void>;
  boundingBox(options?: Timed): Promise<{ x: number; y: number; width: number; height: number } | null>;
  evaluate<Result, Element = any>(fn: (element: Element) => Result): Promise<Awaited<Result>>;
  evaluate<Result, Arg, Element = any>(
    fn: (element: Element, arg: Arg) => Result, arg: Arg, options?: Timed
  ): Promise<Awaited<Result>>;
  fill(value: string, options?: Timed): Promise<void>;
  setInputFiles(files: string | readonly string[], options?: Timed): Promise<void>;
  type(text: string, options?: Timed): Promise<void>;
  press(key: string, options?: Timed): Promise<void>;
  check(options?: Timed): Promise<void>;
  uncheck(options?: Timed): Promise<void>;
  textContent(options?: Timed): Promise<string | null>;
  innerText(options?: Timed): Promise<string>;
  inputValue(options?: Timed): Promise<string>;
  getAttribute(name: string, options?: Timed): Promise<string | null>;
  count(): Promise<number>;
  allTextContents(): Promise<string[]>;
  isVisible(): Promise<boolean>;
  waitFor(options?: Timed & { state?: 'attached' | 'detached' | 'hidden' | 'visible' }): Promise<void>;
}

interface Assertions {
  readonly not: this;
  toBe(value: unknown): void;
  toEqual(value: unknown): void;
  toContain(value: unknown): void;
  toBeTruthy(): void;
  toBeFalsy(): void;
  toMatch(value: Text): void;
  toHaveLength(length: number): void;
  toBeNull(): void;
  toBeGreaterThan(value: number | bigint): void;
  toBeLessThan(value: number | bigint): void;
  toMatchObject(value: object): void;
}
type PollAssertions = { [Key in Exclude<keyof Assertions, 'not'>]: (...args: Parameters<Assertions[Key]>) => Promise<void> }
  & { readonly not: PollAssertions };
interface LocatorAssertions extends Assertions {
  toBeVisible(options?: Timed): Promise<void>;
  toBeHidden(options?: Timed): Promise<void>;
  toBeEmpty(options?: Timed): Promise<void>;
  toHaveClass(value: Text | readonly Text[], options?: Timed): Promise<void>;
  toMatchAriaSnapshot(expected: string, options?: Timed): Promise<void>;
  toHaveText(text: Text | readonly Text[], options?: Timed): Promise<void>;
  toContainText(text: Text | readonly Text[], options?: Timed): Promise<void>;
  toHaveValue(value: Text, options?: Timed): Promise<void>;
  toHaveCount(count: number, options?: Timed): Promise<void>;
  toHaveAttribute(name: string, value?: Text, options?: Timed): Promise<void>;
  toBeChecked(options?: Timed): Promise<void>;
  toBeDisabled(options?: Timed): Promise<void>;
  toBeEnabled(options?: Timed): Promise<void>;
  toBeFocused(options?: Timed): Promise<void>;
  toHaveCSS(name: string, value: Text, options?: Timed): Promise<void>;
}
interface PageAssertions extends Assertions {
  toHaveTitle(title: Text, options?: Timed): Promise<void>;
  toHaveURL(url: Text, options?: Timed): Promise<void>;
}
export function expect(actual: Locator): LocatorAssertions;
export function expect(actual: Page): PageAssertions;
export function expect(actual: unknown): Assertions;
export namespace expect {
  function poll(probe: () => unknown, options?: { timeout?: number; message?: string }): PollAssertions;
}

export interface TestInfo {
  workerIndex: number;
  parallelIndex: number;
  title: string;
  titlePath: string[];
  file: string;
  retry: number;
  timeout: number;
}

type Body<Fixtures> = (fixtures: Fixtures, testInfo: TestInfo) => unknown;
interface Browser {
  newContext(): Promise<BrowserContext>;
}
interface BrowserContext {
  browser(): Browser;
  newPage(): Promise<Page>;
  close(): Promise<void>;
}
type TestDefinition<Fixtures> = (title: string, body: Body<Fixtures>) => void;
type Describe = (title: string, body: () => void) => void;
interface Hook<Fixtures> {
  (body: Body<Fixtures>): void;
  (title: string, body: Body<Fixtures>): void;
}

type Setup<Value, Deps> = (deps: Deps, use: (value: Value) => Promise<void>, testInfo: TestInfo) => unknown;
type FixtureDefinitions<Test, Worker, TestDeps, WorkerDeps> = {
  [Key in keyof Test]: Test[Key] | Setup<Test[Key], TestDeps> | [Setup<Test[Key], TestDeps>, { scope?: 'test'; auto?: boolean }];
} & {
  [Key in keyof Worker]: Worker[Key] | Setup<Worker[Key], WorkerDeps> | [Setup<Worker[Key], WorkerDeps>, { scope: 'worker'; auto?: boolean }];
};

type TestType<Test, Worker> = TestDefinition<Test & Worker> & {
  describe: Describe & { skip: Describe; only: Describe; serial: Describe };
  skip: TestDefinition<Test & Worker> & ((condition?: boolean, description?: string) => void);
  only: TestDefinition<Test & Worker>;
  step<Result>(title: string, body: () => Result): Promise<Awaited<Result>>;
  use(options: {
    viewport?: { width: number; height: number } | null; baseURL?: string;
    colorScheme?: ColorScheme; reducedMotion?: ReducedMotion;
  }): void;
  beforeEach: Hook<Test & Worker>;
  afterEach: Hook<Test & Worker>;
  beforeAll: Hook<Test & Worker>;
  afterAll: Hook<Test & Worker>;
  extend<ExtraTest = {}, ExtraWorker = {}>(
    fixtures: FixtureDefinitions<ExtraTest, ExtraWorker, Test & Worker & ExtraTest & ExtraWorker, Worker & ExtraWorker>
  ): TestType<Test & ExtraTest, Worker & ExtraWorker>;
};
export const test: TestType<{ page: Page; context: BrowserContext }, { browser: Browser }>;
export default test;
/** Runs specs once per process. Start a new process for another run. */
export function runTests(paths?: string[], options?: LaunchOptions & { workers?: number; shareBrowser?: boolean; isolateBrowsers?: boolean; threads?: boolean; inProcess?: boolean; grep?: string | RegExp; durations?: boolean }): Promise<{
  passed: number;
  failed: number;
  skipped: number;
}>;

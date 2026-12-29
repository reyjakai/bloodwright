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

export class Page implements Finders {
  private constructor();
  keyboard: { press(key: string): Promise<void> };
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
  click(options?: Timed): Promise<void>;
  fill(value: string, options?: Timed): Promise<void>;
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
}
interface LocatorAssertions extends Assertions {
  toBeVisible(options?: Timed): Promise<void>;
  toBeHidden(options?: Timed): Promise<void>;
  toHaveText(text: Text | readonly Text[], options?: Timed): Promise<void>;
  toContainText(text: Text | readonly Text[], options?: Timed): Promise<void>;
  toHaveValue(value: Text, options?: Timed): Promise<void>;
  toHaveCount(count: number, options?: Timed): Promise<void>;
  toHaveAttribute(name: string, value?: Text, options?: Timed): Promise<void>;
  toBeChecked(options?: Timed): Promise<void>;
  toBeDisabled(options?: Timed): Promise<void>;
  toBeEnabled(options?: Timed): Promise<void>;
}
interface PageAssertions extends Assertions {
  toHaveTitle(title: Text, options?: Timed): Promise<void>;
  toHaveURL(url: Text, options?: Timed): Promise<void>;
}
export function expect(actual: Locator): LocatorAssertions;
export function expect(actual: Page): PageAssertions;
export function expect(actual: unknown): Assertions;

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
type TestDefinition<Fixtures> = (title: string, body: Body<Fixtures>) => void;
type Describe = (title: string, body: () => void) => void;
interface Hook<Fixtures> {
  (body: Body<Fixtures>): void;
  (title: string, body: Body<Fixtures>): void;
}

type Setup<Value, Deps> = (deps: Deps, use: (value: Value) => Promise<void>, testInfo: TestInfo) => unknown;
type FixtureDefinitions<Test, Worker, TestDeps, WorkerDeps> = {
  [Key in keyof Test]: Setup<Test[Key], TestDeps> | [Setup<Test[Key], TestDeps>, { scope?: 'test'; auto?: boolean }];
} & {
  [Key in keyof Worker]: [Setup<Worker[Key], WorkerDeps>, { scope: 'worker'; auto?: boolean }];
};

type TestType<Test, Worker> = TestDefinition<Test & Worker> & {
  describe: Describe & { skip: Describe; only: Describe };
  skip: TestDefinition<Test & Worker> & ((condition?: boolean, description?: string) => void);
  only: TestDefinition<Test & Worker>;
  use(options: { viewport?: { width: number; height: number } | null; baseURL?: string }): void;
  beforeEach: Hook<Test & Worker>;
  afterEach: Hook<Test & Worker>;
  beforeAll: Hook<Test & Worker>;
  afterAll: Hook<Test & Worker>;
  extend<ExtraTest = {}, ExtraWorker = {}>(
    fixtures: FixtureDefinitions<ExtraTest, ExtraWorker, Test & Worker & ExtraTest & ExtraWorker, Worker & ExtraWorker>
  ): TestType<Test & ExtraTest, Worker & ExtraWorker>;
};
export const test: TestType<{ page: Page }, {}>;
export default test;
/** Runs specs once per process. Start a new process for another run. */
export function runTests(paths?: string[], options?: LaunchOptions & { workers?: number; shareBrowser?: boolean; isolateBrowsers?: boolean }): Promise<{
  passed: number;
  failed: number;
  skipped: number;
}>;

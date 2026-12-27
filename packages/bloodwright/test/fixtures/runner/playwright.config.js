import { defineConfig, devices } from 'bloodwright-core/test';

export default defineConfig({
  testDir: '.',
  outputDir: process.env.BLOODWRIGHT_RUNNER_OUTPUT,
  workers: 1,
  reporter: 'line',
  projects: [{
    name: 'chromium',
    use: {
      ...devices['Desktop Chrome'],
      baseURL: process.env.BLOODWRIGHT_RUNNER_BASE_URL,
      bloodwright: { engine: 'chromium', executablePath: process.env.BLOODWRIGHT_TEST_CHROME },
      launchOptions: { args: ['--lang=en-US'] },
      trace: 'on',
      screenshot: 'on',
    },
  }],
});

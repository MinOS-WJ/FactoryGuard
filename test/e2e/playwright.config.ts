import { defineConfig } from '@playwright/test'

const baseURL = process.env.FG_E2E_BASE_URL
if (!baseURL) {
  throw new Error('FG_E2E_BASE_URL is required; run test/scripts/test_web_e2e.sh')
}

export default defineConfig({
  testDir: '.',
  outputDir: '../artifacts/playwright-results',
  fullyParallel: false,
  forbidOnly: Boolean(process.env.CI),
  retries: 0,
  workers: 1,
  timeout: 90_000,
  expect: { timeout: 15_000 },
  reporter: [['line']],
  use: {
    baseURL,
    headless: true,
    locale: 'zh-CN',
    timezoneId: 'Asia/Shanghai',
    viewport: { width: 1440, height: 960 },
    actionTimeout: 15_000,
    navigationTimeout: 20_000,
    trace: 'off',
    screenshot: 'off',
    video: 'off',
  },
})

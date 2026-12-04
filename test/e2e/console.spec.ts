import { expect, test, type Page } from '@playwright/test'

function requiredEnv(name: string): string {
  const value = process.env[name]
  if (!value) throw new Error(`${name} is required`)
  return value
}

const username = requiredEnv('FG_E2E_USERNAME')
const displayName = requiredEnv('FG_E2E_DISPLAY_NAME')
const password = requiredEnv('FG_E2E_PASSWORD')
const bootstrapKey = requiredEnv('FG_E2E_BOOTSTRAP_KEY')
const baseOrigin = new URL(requiredEnv('FG_E2E_BASE_URL')).origin
const screenshotPath = process.env.FG_E2E_SCREENSHOT_PATH
const agentScreenshotPath = process.env.FG_E2E_AGENT_SCREENSHOT_PATH
const providerBaseUrl = requiredEnv('FG_E2E_PROVIDER_BASE_URL')
const providerModel = requiredEnv('FG_E2E_PROVIDER_MODEL')
const providerApiKey = requiredEnv('FG_E2E_PROVIDER_API_KEY')

function monitorBrowser(page: Page): string[] {
  const failures: string[] = []
  page.on('pageerror', (error) => failures.push(`page error: ${error.message}`))
  page.on('console', (message) => {
    // Chromium emits a generic resource error for the expected HLS startup
    // race. The response listener below still rejects any other 4xx/5xx.
    if (message.type() === 'error'
      && message.text() !== 'Failed to load resource: the server responded with a status of 409 (Conflict)') {
      failures.push(`console error: ${message.text()}`)
    }
  })
  page.on('response', (response) => {
    if (new URL(response.url()).origin !== baseOrigin || response.status() < 400) return
    const path = new URL(response.url()).pathname
    // fg-media returns retryable 409 until the first HLS segment exists.
    // HlsPlayer handles this as a transient startup state.
    if (response.status() === 409 && path.startsWith('/api/hls/')) return
    failures.push(`HTTP ${response.status()} ${response.request().method()} ${path}`)
  })
  return failures
}

async function expectNavigation(page: Page, name: string, path: string) {
  await page.getByRole('link', { name }).click()
  await expect(page).toHaveURL(new RegExp(`${path.replace('/', '\\/')}$`))
  await expect(page.getByRole('heading', { level: 1, name })).toBeVisible()
  await expect(page.locator('.el-loading-mask:visible')).toHaveCount(0)
}

async function videoTime(video: ReturnType<Page['locator']>): Promise<number> {
  return video.evaluate((element) => (element as HTMLVideoElement).currentTime)
}

async function expectLiveVideo(page: Page) {
  const video = page.locator('.hls-player video')
  await expect(video).toBeVisible()

  await expect.poll(async () => video.evaluate((element) => {
    const media = element as HTMLVideoElement
    return media.videoWidth === 1280
      && media.videoHeight === 720
      && media.readyState >= 2
      && !media.paused
      && media.currentTime > 0
      && !media.error
  }), {
    message: 'HLS player should decode and advance the 720p H.264 test stream',
    timeout: 40_000,
    intervals: [250, 500, 1_000],
  }).toBe(true)

  const startedAt = await videoTime(video)
  expect(startedAt).toBeGreaterThan(0)
  let previous = startedAt

  // The recording is 40 seconds and is published with -stream_loop -1. Sample
  // for 50 seconds so playback crosses a source loop boundary even when HLS
  // startup introduces a few seconds of live latency.
  const sampleStartedAt = Date.now()
  for (let index = 0; index < 10; index += 1) {
    await page.waitForTimeout(5_000)
    const current = await videoTime(video)
    expect(current, `video stalled at sample ${index + 1}`).toBeGreaterThan(previous + 1)
    previous = current
  }
  expect(Date.now() - sampleStartedAt).toBeGreaterThanOrEqual(50_000)
  expect(previous - startedAt).toBeGreaterThan(40)

  if (screenshotPath) {
    await page.locator('.hls-player').screenshot({ path: screenshotPath })
  }
  return { startedAt, endedAt: previous }
}

async function expectProviderSecretBoundary(page: Page) {
  const result = await page.evaluate(async () => {
    const response = await fetch('/api/agent/provider', { credentials: 'include' })
    return { status: response.status, body: await response.text() }
  })
  expect(result.status).toBe(200)
  expect(result.body).not.toContain(providerApiKey)
  const config = JSON.parse(result.body) as { hasApiKey?: boolean; enabled?: boolean }
  expect(config.hasApiKey).toBe(true)
  expect(config.enabled).toBe(true)
  await expect(page.locator('body')).not.toContainText(providerApiKey)
}

async function configureMockProvider(page: Page) {
  const baseUrlInput = page.getByPlaceholder('https://api.deepseek.com/v1')
  const modelInput = page.getByPlaceholder('例如 deepseek-chat')
  const apiKeyInput = page.getByPlaceholder('输入 Provider API 密钥')
  const providerSwitch = page.locator('.provider-enable-row .el-switch')
  const providerSwitchInput = page.getByRole('switch')

  await baseUrlInput.fill(providerBaseUrl)
  await modelInput.fill(providerModel)
  await apiKeyInput.fill(providerApiKey)
  await expect(providerSwitchInput).toBeChecked({ checked: false })
  await providerSwitch.click()
  await expect(providerSwitchInput).toBeChecked()
  await page.getByRole('button', { name: '保存并测试连接' }).click()

  await expect(page.getByText('连接测试通过')).toBeVisible({ timeout: 30_000 })
  await expect(page.getByText('密钥已加密保存', { exact: true })).toBeVisible()
  await expect(page.getByPlaceholder('密钥已加密保存；留空表示不修改')).toHaveValue('')
  await expectProviderSecretBoundary(page)
}

async function generateReport(page: Page, expectedMode: 'AI 增强 · 固定快照' | '规则降级报告') {
  const runResponse = page.waitForResponse((response) => (
    response.request().method() === 'POST'
    && new URL(response.url()).pathname === '/api/agent/reports/run'
  ))
  await page.getByRole('button', { name: '生成态势报告' }).click()
  expect((await runResponse).status()).toBe(200)
  await expect(page.locator('.agent-report-meta')).toContainText(expectedMode)
}

test('initializes, authorizes, discovers ONVIF, plays looping HLS and logs back in', async ({ page }) => {
  test.setTimeout(220_000)
  const failures = monitorBrowser(page)

  await page.goto('/')
  await expect(page).toHaveURL(/\/setup$/)
  await expect(page.getByRole('heading', { name: '创建 root 管理员' })).toBeVisible()

  await page.getByPlaceholder('例如：系统管理员').fill(displayName)
  await page.getByPlaceholder('32 位十六进制，由系统管理员分发').fill(bootstrapKey)
  await page.getByPlaceholder('自定义 root 账号').fill(username)
  await page.getByPlaceholder('至少 12 位').fill(password)
  await page.getByPlaceholder('再次输入密码').fill(password)
  await page.getByRole('button', { name: '创建并进入控制台' }).click()

  await expect(page).toHaveURL(/\/$/)
  await expect(page.getByRole('heading', { level: 1, name: '安全总览' })).toBeVisible()
  await expect(page.getByText('实时连接正常')).toBeVisible()
  await expect(page.getByText('正常 7 / 共 7')).toBeVisible()

  await page.getByRole('link', { name: '系统设置' }).click()
  await expect(page).toHaveURL(/\/settings$/)
  await expect(page.getByText('七个独立 C++ 进程')).toBeVisible()
  await expect(page.locator('.settings-module')).toHaveCount(7)
  await expect(page.locator('.settings-module').filter({ hasText: '正常' })).toHaveCount(7)
  await expect(page.getByText('factoryguard.db')).toBeVisible()
  await expect(page.getByText('agent_scheduler.db')).toBeVisible()
  await configureMockProvider(page)

  await expectNavigation(page, '安全态势', '/agent')
  await generateReport(page, 'AI 增强 · 固定快照')
  await expect(page.locator('.agent-summary-copy')).toContainText('AI 自动化测试生成的态势摘要。')
  await expect(page.getByText('自动化测试事实', { exact: false })).toBeVisible()
  await expect(page.locator('.agent-finding').filter({ hasText: '自动化测试发现' })).toBeVisible()
  if (agentScreenshotPath) {
    await page.screenshot({ path: agentScreenshotPath, fullPage: true })
  }

  await expectNavigation(page, '系统设置', '/settings')
  const providerSwitch = page.locator('.provider-enable-row .el-switch')
  const providerSwitchInput = page.getByRole('switch')
  await expect(page.getByText('已启用 · mock-agent-v1')).toBeVisible()
  await expect(providerSwitchInput).toBeChecked()
  await providerSwitch.click()
  await expect(providerSwitchInput).toBeChecked({ checked: false })
  await page.getByRole('button', { name: '保存配置', exact: true }).click()
  await expect(page.getByText('已配置但未启用，当前使用规则报告')).toBeVisible()

  await expectNavigation(page, '安全态势', '/agent')
  await expect(page.getByText('规则引擎，LLM 未启用')).toBeVisible()
  await generateReport(page, '规则降级报告')

  await expectNavigation(page, '用户权限', '/users')
  const userRow = page.locator('button.user-row').filter({ hasText: displayName })
  await expect(userRow).toContainText('root')
  await expectNavigation(page, '实时预览', '/preview')
  const channelCard = page.locator('.channel-card').filter({ hasText: '东门-01' })
  await expect(channelCard).toBeVisible()
  await channelCard.click()
  await expectLiveVideo(page)

  await expectNavigation(page, '设备管理', '/devices')
  await expect(page.getByText('已纳管设备')).toBeVisible()
  await page.getByRole('button', { name: '发现设备' }).click()
  const discoveryDialog = page.locator('.el-dialog:visible').filter({ hasText: '发现的设备' })
  await expect(discoveryDialog).toBeVisible()
  await expect(discoveryDialog.getByText('东门网络摄像机 01', { exact: true }))
    .toBeVisible({ timeout: 30_000 })
  await expect(discoveryDialog.getByText('已纳管', { exact: true })).toBeVisible()
  await discoveryDialog.getByRole('button', { name: '取消' }).click()
  await expectNavigation(page, '险情处置', '/incidents')
  await expectNavigation(page, '运维监控', '/ops')
  await expect(page.getByText('7 个进程')).toBeVisible()
  await expectNavigation(page, '审计日志', '/audit')

  await page.locator('.user-chip').click()
  await page.getByRole('menuitem', { name: '退出登录' }).click()
  await expect(page).toHaveURL(/\/login$/)

  await page.getByPlaceholder('请输入账号').fill(username)
  await page.getByPlaceholder('请输入密码').fill(password)
  await page.getByRole('button', { name: '进入安全控制台' }).click()
  await expect(page).toHaveURL(/\/$/)
  await expect(page.getByRole('heading', { level: 1, name: '安全总览' })).toBeVisible()
  await expect(page.getByText('实时连接正常')).toBeVisible()

  await page.reload()
  await expect(page).toHaveURL(/\/$/)
  await expect(page.getByRole('heading', { level: 1, name: '安全总览' })).toBeVisible()

  expect(failures).toEqual([])
})

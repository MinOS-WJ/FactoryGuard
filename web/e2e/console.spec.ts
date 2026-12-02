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

test('initializes, authorizes, navigates, logs out and logs back in', async ({ page }) => {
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

  await expectNavigation(page, '用户权限', '/users')
  const userRow = page.locator('button.user-row').filter({ hasText: displayName })
  await expect(userRow).toContainText('root')
  await expectNavigation(page, '实时预览', '/preview')
  await expect(page.locator('.channel-card').first()).toBeVisible()
  await expect(page.locator('.hls-player, .video-placeholder')).toBeVisible()
  await expectNavigation(page, '设备管理', '/devices')
  await expect(page.getByText('已纳管设备')).toBeVisible()
  await expectNavigation(page, '险情处置', '/incidents')
  await expectNavigation(page, '安全态势', '/agent')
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

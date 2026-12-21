<script setup lang="ts">
import { computed, onMounted, reactive, ref } from 'vue'
import { ElMessage } from 'element-plus'
import { Connection, Cpu, DataLine, Link, Lock, Refresh, Setting } from '@element-plus/icons-vue'
import { api, errorMessage } from '../api/client'
import type { AgentProviderConfig, AgentProviderTestResult, RuntimeModule } from '../api/types'
import { isRestartableModule, moduleLabel, moduleStatusLabel, moduleStatusType } from '../utils/runtime'

interface HealthResponse { status: string; module: string; modules: RuntimeModule[] }

const health = ref<HealthResponse | null>(null)
const integrity = ref<Record<string, string>>({})
const loading = ref(true)
const restarting = ref('')
const backingUp = ref(false)
const lastBackup = ref('')
const provider = ref<AgentProviderConfig>({ configured: false })
const providerLoading = ref(false)
const providerSaving = ref(false)
const providerTesting = ref(false)
const providerApiKey = ref('')
const providerTestResult = ref<AgentProviderTestResult | null>(null)
const providerTestError = ref('')
const providerFormError = ref('')
const DEFAULT_PROVIDER_TIMEOUT_SECONDS = 90
const DEFAULT_PROVIDER_MAX_OUTPUT_TOKENS = 4096
const providerForm = reactive({
  providerMode: 'chat_completions' as 'responses' | 'chat_completions',
  baseUrl: 'https://api.deepseek.com/v1',
  model: 'deepseek-flash',
  timeoutSeconds: DEFAULT_PROVIDER_TIMEOUT_SECONDS,
  maxOutputTokens: DEFAULT_PROVIDER_MAX_OUTPUT_TOKENS,
  enabled: false,
})

const modules = computed(() => (health.value?.modules || []).map((item) => ({
  ...item,
  key: item.module || item.name || 'unknown',
})))
const allIntegrityOk = computed(() => integrity.value.factoryguard === 'ok' && integrity.value.agentScheduler === 'ok')
const providerReady = computed(() => Boolean(provider.value.configured && provider.value.enabled && provider.value.hasApiKey))
const providerStatusText = computed(() => {
  if (!provider.value.configured) return '尚未配置，当前使用规则报告'
  if (!provider.value.enabled) return '已配置但未启用，当前使用规则报告'
  if (!provider.value.hasApiKey) return '缺少 API 密钥，当前使用规则报告'
  return `已启用 · ${provider.value.model || providerForm.model}`
})
const providerOrigin = computed(() => {
  try {
    const url = new URL(providerForm.baseUrl.trim())
    const port = url.port || (url.protocol === 'https:' ? '443' : '80')
    return `${url.protocol}//${url.hostname}:${port}`
  } catch {
    return '接口地址格式无效'
  }
})

function moduleName(item: RuntimeModule) {
  return item.module || item.name || 'unknown'
}

async function load() {
  loading.value = true
  try {
    const [healthResult, integrityResult] = await Promise.allSettled([
      api<HealthResponse>('/health'),
      api<Record<string, string>>('/api/system/integrity'),
    ])
    if (healthResult.status === 'fulfilled') health.value = healthResult.value
    if (integrityResult.status === 'fulfilled') integrity.value = integrityResult.value
    const failures = [healthResult, integrityResult]
      .filter((result): result is PromiseRejectedResult => result.status === 'rejected')
      .map((result) => errorMessage(result.reason))
    if (failures.length) ElMessage.warning(`部分维护数据读取失败：${failures[0]}`)
  } finally {
    loading.value = false
  }
}

async function loadProvider() {
  providerLoading.value = true
  try {
    const result = await api<AgentProviderConfig>('/api/agent/provider')
    provider.value = result
    if (result.configured) {
      providerForm.providerMode = result.providerMode || 'chat_completions'
      providerForm.baseUrl = result.baseUrl || ''
      providerForm.model = result.model || ''
      providerForm.timeoutSeconds = result.timeoutSeconds || DEFAULT_PROVIDER_TIMEOUT_SECONDS
      providerForm.maxOutputTokens = result.maxOutputTokens || DEFAULT_PROVIDER_MAX_OUTPUT_TOKENS
      providerForm.enabled = Boolean(result.enabled)
    }
  } catch (error) {
    ElMessage.error(`AI 服务配置读取失败：${errorMessage(error)}`)
  } finally {
    providerLoading.value = false
  }
}

function applyDeepSeekPreset() {
  providerForm.providerMode = 'chat_completions'
  providerForm.baseUrl = 'https://api.deepseek.com/v1'
  providerForm.model = 'deepseek-flash'
  providerForm.timeoutSeconds = DEFAULT_PROVIDER_TIMEOUT_SECONDS
  providerForm.maxOutputTokens = DEFAULT_PROVIDER_MAX_OUTPUT_TOKENS
  providerFormError.value = ''
}

function providerPayload() {
  providerFormError.value = ''
  const baseUrl = providerForm.baseUrl.trim()
  const model = providerForm.model.trim()
  if (!baseUrl || !model) {
    throw new Error('请填写接口地址和模型名称')
  }
  try {
    const url = new URL(baseUrl)
    const loopback = ['localhost', '127.0.0.1', '[::1]'].includes(url.hostname)
    if (url.protocol !== 'https:' && !(url.protocol === 'http:' && loopback)) {
      throw new Error('接口地址必须使用 HTTPS；仅本机测试夹具允许 loopback HTTP')
    }
    if (url.username || url.password || url.search || url.hash) {
      throw new Error('接口地址不能包含账号、查询参数或片段')
    }
  } catch (error) {
    if (error instanceof TypeError) throw new Error('接口地址格式无效')
    throw error
  }
  if (providerForm.enabled && !provider.value.hasApiKey && !providerApiKey.value.trim()) {
    throw new Error('启用 AI 增强前必须填写 API 密钥')
  }
  const payload: Record<string, unknown> = {
    providerMode: providerForm.providerMode,
    baseUrl,
    model,
    timeoutSeconds: providerForm.timeoutSeconds,
    maxOutputTokens: providerForm.maxOutputTokens,
    enabled: providerForm.enabled,
  }
  const apiKey = providerApiKey.value.trim()
  if (apiKey) payload.apiKey = apiKey
  return payload
}

async function saveProvider(options: { test?: boolean } = {}) {
  providerSaving.value = true
  providerFormError.value = ''
  providerTestResult.value = null
  providerTestError.value = ''
  try {
    await api<{ saved: boolean; hasApiKey: boolean }>('/api/agent/provider', {
      method: 'put',
      data: providerPayload(),
      timeout: 20_000,
    })
    providerApiKey.value = ''
    await loadProvider()
    ElMessage.success(options.test ? '配置已保存，正在测试连接' : 'AI 服务配置已保存')
    if (options.test) await testProvider()
  } catch (error) {
    providerFormError.value = errorMessage(error)
    ElMessage.error(providerFormError.value)
  } finally {
    providerSaving.value = false
  }
}

async function testProvider() {
  if (!providerReady.value) {
    ElMessage.warning('请先保存并启用配置及 API 密钥')
    return
  }
  providerTesting.value = true
  providerTestResult.value = null
  providerTestError.value = ''
  try {
    const result = await api<AgentProviderTestResult>('/api/agent/provider/test', {
      method: 'post',
      data: {},
      timeout: 65_000,
    })
    providerTestResult.value = result
    ElMessage.success(`连接成功：${result.model}，HTTP ${result.statusCode}，返回 ${result.outputBytes} 字节`)
  } catch (error) {
    providerTestError.value = errorMessage(error)
    ElMessage.error(`连接测试失败：${providerTestError.value}`)
  } finally {
    providerTesting.value = false
  }
}

async function restartModule(name: string) {
  if (!isRestartableModule(name)) return
  restarting.value = name
  try {
    await api(`/api/ops/modules/${name}/restart`, { method: 'post' })
    ElMessage.success(`${moduleLabel(name)}已独立重启`)
    await load()
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    restarting.value = ''
  }
}

async function backup() {
  backingUp.value = true
  try {
    const result = await api<{ backupId: string; factoryguard: boolean; agentScheduler: boolean }>('/api/system/backup', { method: 'post' })
    lastBackup.value = result.backupId
    ElMessage.success('两个 SQLite 数据库已完成在线备份')
    await load()
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    backingUp.value = false
  }
}

onMounted(() => Promise.all([load(), loadProvider()]))
</script>

<template>
  <div v-loading="loading" class="page-stack settings-page">
    <section class="section-toolbar">
      <p>仅唯一应用 root 可进入。账号权限仍在“用户权限”页面逐项配置。</p>
      <div class="status-pill"><el-icon><Setting /></el-icon>仅 root 可管理</div>
    </section>

    <section class="settings-grid">
      <article class="panel settings-provider">
        <div class="panel-head"><div><span>AI 服务配置</span><small>固定快照报告的可选增强能力</small></div><el-icon class="settings-icon"><Connection /></el-icon></div>
        <div class="provider-status" :class="{ ready: providerReady }">
          <div>
            <span class="provider-status-dot" />
            <b>{{ providerStatusText }}</b>
          </div>
          <div class="provider-status-tags">
            <el-tag :type="providerReady ? 'success' : 'info'" effect="plain">{{ providerReady ? 'LLM 增强可用' : '规则报告可用' }}</el-tag>
            <el-tag v-if="provider.hasApiKey" type="success" effect="plain">密钥已加密保存</el-tag>
            <el-tag v-else type="info" effect="plain">未保存密钥</el-tag>
          </div>
        </div>
        <div v-if="providerFormError" class="provider-inline-message error">
          <b>配置未保存</b><span>{{ providerFormError }}</span>
        </div>
        <div v-if="providerTestResult" class="provider-test-result success">
          <div><b>连接测试通过</b><span>{{ providerTestResult.providerMode }} · {{ providerTestResult.model }}</span></div>
          <div><code>HTTP {{ providerTestResult.statusCode }}</code><code>{{ providerTestResult.outputBytes }} bytes</code></div>
        </div>
        <div v-else-if="providerTestError" class="provider-inline-message error">
          <b>连接测试失败</b><span>{{ providerTestError }}</span>
        </div>
        <el-form v-loading="providerLoading" label-position="top" class="provider-form" @submit.prevent="saveProvider()">
          <div class="provider-form-caption">
            <span>连接参数</span>
            <small>支持 OpenAI Chat Completions 与 Responses 协议</small>
          </div>
          <div class="settings-form-grid">
            <el-form-item label="接口协议">
              <el-select v-model="providerForm.providerMode" :disabled="providerSaving || providerTesting">
                <el-option label="OpenAI 兼容 Chat Completions" value="chat_completions" />
                <el-option label="OpenAI Responses" value="responses" />
              </el-select>
            </el-form-item>
            <el-form-item label="模型名称">
              <el-input v-model="providerForm.model" maxlength="200" placeholder="例如 deepseek-flash" :disabled="providerSaving || providerTesting" />
            </el-form-item>
            <el-form-item class="span-2" label="接口地址">
              <el-input v-model="providerForm.baseUrl" maxlength="2048" placeholder="https://api.deepseek.com/v1" :disabled="providerSaving || providerTesting">
                <template #append><el-button :icon="Link" @click="applyDeepSeekPreset">DeepSeek 模板</el-button></template>
              </el-input>
            </el-form-item>
            <el-form-item class="span-2" label="API 密钥">
              <el-input
                v-model="providerApiKey"
                type="password"
                show-password
                autocomplete="new-password"
                :placeholder="provider.hasApiKey ? '密钥已加密保存；留空表示不修改' : '输入 Provider API 密钥'"
                :disabled="providerSaving || providerTesting"
              />
            </el-form-item>
            <el-form-item label="请求超时（秒）">
              <el-input-number v-model="providerForm.timeoutSeconds" :min="1" :max="300" controls-position="right" :disabled="providerSaving || providerTesting" />
            </el-form-item>
            <el-form-item label="最大输出 Token">
              <el-input-number v-model="providerForm.maxOutputTokens" :min="1" :max="32768" controls-position="right" :disabled="providerSaving || providerTesting" />
              <div class="settings-hint">推理模型建议至少 4096；输出被截断时会自动降级并提示原因。</div>
            </el-form-item>
          </div>
          <div class="provider-form-caption">
            <span>运行限制</span>
            <small>限制单次出站请求的时长和输出规模</small>
          </div>
          <div class="provider-enable-row">
            <div><b>启用 AI 增强</b><small>启用后仅将脱敏固定快照发送到上述接口，不发送媒体、密码、令牌或自由对话。</small></div>
            <el-switch v-model="providerForm.enabled" :disabled="providerSaving || providerTesting" />
          </div>
          <div class="settings-actions provider-actions">
            <el-button type="primary" :loading="providerSaving" :disabled="providerTesting" @click="saveProvider()">保存配置</el-button>
            <el-button :loading="providerSaving" :disabled="providerTesting" @click="saveProvider({ test: true })">保存并测试连接</el-button>
            <el-button :icon="Refresh" :loading="providerTesting" :disabled="!providerReady || providerSaving" @click="testProvider">测试已保存配置</el-button>
          </div>
          <div class="provider-security-note">
            <el-icon><Lock /></el-icon>
            <div>
              <b>密钥与出站边界</b>
              <span>密钥只由 fg-data 使用 AES-256-GCM 加密保存；浏览器、日志和 IPC 事件不回传明文。</span>
              <span>当前出站目标：<code>{{ providerOrigin }}</code>。默认安装包已放行 DeepSeek；其他 Provider 必须由管理员加入 <code>FG_EGRESS_ALLOWED_ORIGINS</code> 并重启 factoryguard.service。</span>
            </div>
          </div>
        </el-form>
      </article>

      <article class="panel">
        <div class="panel-head"><div><span>数据库维护</span><small>唯一 SQLite 模块负责备份与完整性</small></div><el-icon class="settings-icon"><DataLine /></el-icon></div>
        <div class="integrity-row"><span>factoryguard.db</span><el-tag :type="integrity.factoryguard === 'ok' ? 'success' : 'danger'">{{ integrity.factoryguard || '-' }}</el-tag></div>
        <div class="integrity-row"><span>agent_scheduler.db</span><el-tag :type="integrity.agentScheduler === 'ok' ? 'success' : 'danger'">{{ integrity.agentScheduler || '-' }}</el-tag></div>
        <div class="settings-actions"><el-button :icon="Refresh" @click="load">重新检查</el-button><el-button type="primary" :loading="backingUp" :disabled="!allIntegrityOk" @click="backup">在线备份</el-button></div>
        <p v-if="lastBackup" class="settings-hint">备份编号：{{ lastBackup }}</p>
      </article>
    </section>

    <section class="panel">
      <div class="panel-head"><div><span>运行模块</span><small>八个独立 C++ 进程，业务模块可由 supervisor 独立重启</small></div><el-icon class="settings-icon"><Cpu /></el-icon></div>
      <div v-if="modules.length" class="settings-module-grid">
        <article v-for="module in modules" :key="module.key" class="settings-module" :class="module.status">
          <div><span class="module-dot" /><b>{{ moduleLabel(moduleName(module)) }}</b><el-tag size="small" :type="moduleStatusType(module.status)">{{ moduleStatusLabel(module.status) }}</el-tag></div>
          <small>PID {{ module.pid || '-' }} · {{ module.key }}</small>
          <el-button v-if="isRestartableModule(moduleName(module))" size="small" text :loading="restarting === moduleName(module)" @click="restartModule(moduleName(module))">独立重启</el-button>
        </article>
      </div>
      <div v-else class="empty-state">尚未收到运行模块状态</div>
    </section>
  </div>
</template>

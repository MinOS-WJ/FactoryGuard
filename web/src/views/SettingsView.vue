<script setup lang="ts">
import { onMounted, reactive, ref } from 'vue'
import { ElMessage } from 'element-plus'
import { Connection, Cpu, DataLine, Refresh, Setting } from '@element-plus/icons-vue'
import { api, errorMessage } from '../api/client'

interface HealthModule { name: string; status: string; running: boolean; pid?: number; version?: string }
interface HealthResponse { status: string; pythonPid: number; modules: HealthModule[] }

const provider = reactive({ providerMode: 'responses', baseUrl: '', model: '', apiKey: '', timeoutSeconds: 45, maxOutputTokens: 1200, enabled: false, hasApiKey: false, configured: false })
const health = ref<HealthResponse | null>(null)
const integrity = ref<Record<string, string>>({})
const loading = ref(true)
const saving = ref(false)
const testing = ref(false)
const restarting = ref('')
const backingUp = ref(false)
const lastBackup = ref('')

function moduleLabel(name: string) {
  return ({ data: '数据服务', ops: '运维服务', device: '设备服务', media: '媒体服务', agent: '安全助手' } as Record<string, string>)[name] || name
}

function moduleStatusLabel(status: string) {
  return ({ READY: '正常', DEGRADED: '降级', FAILED: '异常', UNAVAILABLE: '不可用' } as Record<string, string>)[status] || status
}

function moduleStatusType(status: string) {
  if (status === 'READY') return 'success'
  if (status === 'DEGRADED') return 'warning'
  return 'danger'
}

async function load() {
  loading.value = true
  try {
    const [healthData, providerData, integrityData] = await Promise.all([
      api<HealthResponse>('/health'),
      api<Record<string, unknown>>('/api/agent/provider'),
      api<Record<string, string>>('/api/system/integrity'),
    ])
    health.value = healthData
    integrity.value = integrityData
    Object.assign(provider, providerData, { apiKey: '' })
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    loading.value = false
  }
}

async function saveProvider() {
  saving.value = true
  try {
    await api('/api/agent/provider', { method: 'put', data: { ...provider, apiKey: provider.apiKey || undefined } })
    ElMessage.success('LLM 配置已由 fg-data 加密保存')
    await load()
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    saving.value = false
  }
}

async function testProvider() {
  testing.value = true
  try {
    const result = await api<{ preview: string }>('/api/agent/provider/test', { method: 'post', timeout: (provider.timeoutSeconds + 10) * 1000 })
    ElMessage.success(`连接成功：${result.preview.slice(0, 60)}`)
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    testing.value = false
  }
}

async function restartModule(name: string) {
  restarting.value = name
  try {
    await api(`/api/ops/modules/${name}/restart`, { method: 'post' })
    ElMessage.success(`${name} 已独立重启`)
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
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    backingUp.value = false
  }
}

onMounted(load)
</script>

<template>
  <div v-loading="loading" class="page-stack settings-page">
    <section class="section-toolbar">
      <p>仅唯一应用 root 可进入。账号权限仍在“用户权限”页面逐项配置。</p>
      <div class="status-pill"><el-icon><Setting /></el-icon>仅 root 可管理</div>
    </section>

    <section class="settings-grid">
      <article class="panel settings-provider">
        <div class="panel-head"><div><span>AI 服务配置</span><small>用于 Agent 对话的模型服务</small></div><el-icon class="settings-icon"><Connection /></el-icon></div>
        <el-form label-position="top">
          <div class="settings-form-grid">
            <el-form-item label="接口模式"><el-select v-model="provider.providerMode"><el-option label="OpenAI Responses" value="responses" /><el-option label="Chat Completions" value="chat_completions" /></el-select></el-form-item>
            <el-form-item label="模型"><el-input v-model="provider.model" placeholder="例如 gpt-5.1" /></el-form-item>
            <el-form-item label="Base URL" class="span-2"><el-input v-model="provider.baseUrl" placeholder="https://api.example.com/v1" /></el-form-item>
            <el-form-item label="API Key" class="span-2"><el-input v-model="provider.apiKey" type="password" show-password :placeholder="provider.hasApiKey ? '密钥已保存，留空不修改' : '输入 API Key'" /></el-form-item>
            <el-form-item label="超时（秒）"><el-input-number v-model="provider.timeoutSeconds" :min="5" :max="300" /></el-form-item>
            <el-form-item label="最大输出长度"><el-input-number v-model="provider.maxOutputTokens" :min="128" :max="8192" :step="128" /></el-form-item>
          </div>
          <div class="settings-actions">
            <el-switch v-model="provider.enabled" active-text="启用 LLM 增强" />
            <el-button type="primary" :loading="saving" @click="saveProvider">保存配置</el-button>
            <el-button :loading="testing" :disabled="!provider.configured || !provider.enabled" @click="testProvider">测试连通性</el-button>
          </div>
        </el-form>
        <p class="settings-hint">Python 仅在单次请求期间临时取用密钥；浏览器、日志和 IPC 事件不会返回明文。</p>
      </article>

      <article class="panel">
        <div class="panel-head"><div><span>数据库维护</span><small>唯一 SQLite 模块负责备份与完整性</small></div><el-icon class="settings-icon"><DataLine /></el-icon></div>
        <div class="integrity-row"><span>factoryguard.db</span><el-tag :type="integrity.factoryguard === 'ok' ? 'success' : 'danger'">{{ integrity.factoryguard || '-' }}</el-tag></div>
        <div class="integrity-row"><span>agent_scheduler.db</span><el-tag :type="integrity.agentScheduler === 'ok' ? 'success' : 'danger'">{{ integrity.agentScheduler || '-' }}</el-tag></div>
        <div class="settings-actions"><el-button :icon="Refresh" @click="load">重新检查</el-button><el-button type="primary" :loading="backingUp" @click="backup">在线备份</el-button></div>
        <p v-if="lastBackup" class="settings-hint">备份编号：{{ lastBackup }}</p>
      </article>
    </section>

    <section class="panel">
      <div class="panel-head"><div><span>运行模块</span><small>每个 C++ 模块独立进程，可独立重启</small></div><el-icon class="settings-icon"><Cpu /></el-icon></div>
      <div class="settings-module-grid">
        <article v-for="module in health?.modules" :key="module.name" class="settings-module" :class="module.status">
          <div><span class="module-dot" /><b>{{ moduleLabel(module.name) }}</b><el-tag size="small" :type="moduleStatusType(module.status)">{{ moduleStatusLabel(module.status) }}</el-tag></div>
          <small>PID {{ module.pid || '-' }} · {{ module.version || 'managed' }}</small>
          <el-button v-if="['data','ops','device','media'].includes(module.name)" size="small" text :loading="restarting === module.name" @click="restartModule(module.name)">独立重启</el-button>
        </article>
      </div>
    </section>
  </div>
</template>

<script setup lang="ts">
import { computed, onMounted, ref } from 'vue'
import { ElMessage } from 'element-plus'
import { Connection, Cpu, DataLine, Refresh, Setting } from '@element-plus/icons-vue'
import { api, errorMessage } from '../api/client'
import type { RuntimeModule } from '../api/types'
import { isRestartableModule, moduleLabel, moduleStatusLabel, moduleStatusType } from '../utils/runtime'

interface HealthResponse { status: string; module: string; modules: RuntimeModule[] }

const health = ref<HealthResponse | null>(null)
const integrity = ref<Record<string, string>>({})
const loading = ref(true)
const restarting = ref('')
const backingUp = ref(false)
const lastBackup = ref('')

const modules = computed(() => (health.value?.modules || []).map((item) => ({
  ...item,
  key: item.module || item.name || 'unknown',
})))
const allIntegrityOk = computed(() => integrity.value.factoryguard === 'ok' && integrity.value.agentScheduler === 'ok')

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
        <div class="panel-head"><div><span>AI 服务配置</span><small>固定快照报告的可选增强能力</small></div><el-icon class="settings-icon"><Connection /></el-icon></div>
        <el-alert
          title="LLM Provider 配置尚未开放"
          type="info"
          show-icon
          :closable="false"
          description="当前产品版本使用确定性规则生成态势报告，不会向外部模型发送数据。Provider 读写与连通性测试完成安全门禁后再开放。"
        />
        <div class="settings-actions">
          <el-tag type="success" effect="plain">规则报告可用</el-tag>
          <el-tag type="info" effect="plain">不保存 Provider 凭据</el-tag>
        </div>
        <p class="settings-hint">后续启用时，Provider 配置和密钥只会由 fg-data 加密保存；浏览器、日志和 IPC 事件不会返回明文。</p>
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
      <div class="panel-head"><div><span>运行模块</span><small>七个独立 C++ 进程，业务模块可由 supervisor 独立重启</small></div><el-icon class="settings-icon"><Cpu /></el-icon></div>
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

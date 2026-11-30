<script setup lang="ts">
import { computed, onBeforeUnmount, onMounted, ref } from 'vue'
import { ElMessage } from 'element-plus'
import { Cpu, Refresh } from '@element-plus/icons-vue'
import { api, errorMessage } from '../api/client'
import { useAuthStore } from '../stores/auth'
import type { OpsStatus } from '../api/types'

const auth = useAuthStore()
const data = ref<OpsStatus | null>(null)
const loading = ref(true)
const restarting = ref('')
const refreshing = ref(false)
let refreshTimer: number | undefined

const diskPercent = computed(() => {
  if (!data.value) return 0
  const total = data.value.host.diskTotalBytes || 1
  return Math.round((1 - data.value.host.diskFreeBytes / total) * 100)
})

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

async function load(background = false) {
  if (refreshing.value) return
  refreshing.value = true
  if (!background) loading.value = true
  try {
    data.value = await api<OpsStatus>('/api/ops/status')
  } catch (error) {
    if (!background) ElMessage.error(errorMessage(error))
  } finally {
    refreshing.value = false
    if (!background) loading.value = false
  }
}

function refresh() {
  void load(true)
}

async function restart(name: string) {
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

onMounted(() => {
  void load()
  refreshTimer = window.setInterval(refresh, 1000)
  window.addEventListener('fg:event', refresh)
})
onBeforeUnmount(() => {
  if (refreshTimer) window.clearInterval(refreshTimer)
  window.removeEventListener('fg:event', refresh)
})
</script>

<template>
  <div v-loading="loading" class="page-stack">
    <section class="section-toolbar">
      <p>主机指标与模块健康每 1 秒实时刷新；服务器状态权限不参与媒体预览授权。</p>
      <el-button :icon="Refresh" @click="load">刷新快照</el-button>
    </section>

    <section v-if="data?.host" class="metric-grid">
      <article class="metric-card"><div class="metric-icon"><el-icon><Cpu /></el-icon></div><span>CPU</span><b>{{ data.host.cpuPercent.toFixed(1) }}%</b><el-progress :percentage="Math.round(data.host.cpuPercent)" :show-text="false" /></article>
      <article class="metric-card"><span>内存</span><b>{{ data.host.memoryPercent.toFixed(1) }}%</b><el-progress :percentage="Math.round(data.host.memoryPercent)" :show-text="false" /></article>
      <article class="metric-card"><span>磁盘</span><b>{{ diskPercent }}%</b><el-progress :percentage="diskPercent" :show-text="false" /></article>
      <article class="metric-card"><span>句柄</span><b>{{ data.host.handleCount }}</b><small>进程 {{ data.host.processId }}</small></article>
    </section>

    <el-alert v-if="data && !data.host" title="当前账号只有服务器总体状态权限，CPU、内存和磁盘明细已脱敏" type="info" :closable="false" />
    <section class="panel">
      <div class="panel-head"><div><span>模块健康</span><small>独立进程 · 独立重启</small></div></div>
      <div class="module-grid">
        <article v-for="module in data?.moduleDoctors" :key="module.name" class="module-card" :class="module.status">
          <div class="module-head"><span class="module-dot" /><b>{{ moduleLabel(module.name) }}</b><el-tag size="small" :type="moduleStatusType(module.status)">{{ moduleStatusLabel(module.status) }}</el-tag></div>
          <div class="module-meta"><span>PID</span><b>{{ module.pid || '-' }}</b></div>
          <div class="module-meta"><span>版本</span><b>{{ module.version || '-' }}</b></div>
          <el-button v-if="auth.isRoot" size="small" text :loading="restarting === module.name" @click="restart(module.name)">独立重启</el-button>
        </article>
      </div>
    </section>

    <section class="panel">
      <div class="panel-head"><div><span>告警状态</span><small>当前活动告警</small></div></div>
      <div v-if="data?.alerts.length" class="empty-state">存在待处理告警</div>
      <div v-else class="healthy-state"><span class="pulse-dot" /><b>当前无活动告警</b><small>所有采样检查正常</small></div>
    </section>
  </div>
</template>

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

const diskPercent = computed(() => {
  if (!data.value) return 0
  const total = data.value.host.diskTotalBytes || 1
  return Math.round((1 - data.value.host.diskFreeBytes / total) * 100)
})

async function load() {
  loading.value = true
  try {
    data.value = await api<OpsStatus>('/api/ops/status')
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    loading.value = false
  }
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
  load()
  window.addEventListener('fg:event', load)
})
onBeforeUnmount(() => window.removeEventListener('fg:event', load))
</script>

<template>
  <div v-loading="loading" class="page-stack">
    <section class="page-intro">
      <div><div class="eyebrow">SYSTEM OBSERVABILITY</div><h2>运维监控</h2><p>主机指标与模块健康快照，每 5 秒刷新；服务器状态权限不参与媒体预览授权。</p></div>
      <el-button :icon="Refresh" @click="load">刷新快照</el-button>
    </section>

    <section v-if="data?.host" class="metric-grid">
      <article class="metric-card"><div class="metric-icon"><el-icon><Cpu /></el-icon></div><span>CPU</span><b>{{ data.host.cpuPercent.toFixed(1) }}%</b><el-progress :percentage="Math.round(data.host.cpuPercent)" :show-text="false" /></article>
      <article class="metric-card"><span>内存</span><b>{{ data.host.memoryPercent }}%</b><el-progress :percentage="data.host.memoryPercent" :show-text="false" /></article>
      <article class="metric-card"><span>磁盘</span><b>{{ diskPercent }}%</b><el-progress :percentage="diskPercent" :show-text="false" /></article>
      <article class="metric-card"><span>句柄</span><b>{{ data.host.handleCount }}</b><small>进程 {{ data.host.processId }}</small></article>
    </section>

    <el-alert v-if="data && !data.host" title="当前账号只有服务器总体状态权限，CPU、内存和磁盘明细已脱敏" type="info" :closable="false" />
    <section class="panel">
      <div class="panel-head"><div><span>模块健康</span><small>独立进程 · 独立重启</small></div></div>
      <div class="module-grid">
        <article v-for="module in data?.moduleDoctors" :key="module.name" class="module-card" :class="module.status">
          <div class="module-head"><span class="module-dot" /><b>{{ module.name }}</b><el-tag size="small">{{ module.status }}</el-tag></div>
          <div class="module-meta"><span>PID</span><b>{{ module.pid || '-' }}</b></div>
          <div class="module-meta"><span>版本</span><b>{{ module.version || '-' }}</b></div>
          <el-button v-if="auth.isRoot" size="small" text :loading="restarting === module.name" @click="restart(module.name)">独立重启</el-button>
        </article>
      </div>
    </section>

    <section class="split-grid">
      <article class="panel">
        <div class="panel-head"><div><span>告警摘要</span><small>当前活动告警</small></div></div>
        <div v-if="data?.alerts.length" class="empty-state">存在待处理告警</div>
        <div v-else class="healthy-state"><span class="pulse-dot" /><b>当前无活动告警</b><small>所有采样检查正常</small></div>
      </article>
      <article class="panel">
        <div class="panel-head"><div><span>数据边界</span><small>架构约束</small></div></div>
        <ul class="boundary-list">
          <li>只有 <code>fg-data</code> 打开 SQLite</li>
          <li>Python 只通过 Named Pipe 读取状态</li>
          <li><code>fg-ops</code> 不持久化数据库</li>
          <li>重启单模块不影响其他进程</li>
        </ul>
      </article>
    </section>
  </div>
</template>



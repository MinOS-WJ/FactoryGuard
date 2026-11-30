<script setup lang="ts">
import { computed, onBeforeUnmount, onMounted, ref } from 'vue'
import { useRouter } from 'vue-router'
import { api, errorMessage } from '../api/client'
import { useAuthStore } from '../stores/auth'
import type { AgentReport, Channel, Incident, OpsStatus } from '../api/types'

const auth = useAuthStore()
const router = useRouter()
const incidents = ref<Incident[]>([])
const channels = ref<Channel[]>([])
const ops = ref<OpsStatus | null>(null)
const situation = ref<AgentReport | null>(null)
const loading = ref(true)
const warning = ref('')

const openIncidents = computed(() => incidents.value.filter((item) => item.status !== 'CLOSED'))
const highIncidents = computed(() => openIncidents.value.filter((item) => ['high', 'critical'].includes(item.severity)))
const onlineChannels = computed(() => channels.value.filter((item) => item.status === 'ONLINE').length)
const moduleReady = computed(() => {
  const modules = Object.values(ops.value?.moduleDoctors || {})
  return modules.filter((item) => ['READY', 'DEGRADED'].includes(item.status)).length
})
const situationHeadline = computed(() => {
  if (highIncidents.value.length) return `存在 ${highIncidents.value.length} 项高危或紧急险情`
  if (openIncidents.value.length) return `有 ${openIncidents.value.length} 项险情待处理`
  if (!situation.value) return '安全态势持续观察中'
  return '当前没有未关闭险情'
})
const situationDetail = computed(() => {
  const lines = situation.value?.summary?.split('\n') || []
  return lines.filter((line) => line && !line.startsWith('数据时间') && !line.startsWith('覆盖场所')).slice(0, 3).join(' · ')
    || '登录后已接入授权场所。险情、频道与模块状态将在这里实时汇总。'
})

async function load() {
  loading.value = true
  warning.value = ''
  try {
    const calls: Promise<unknown>[] = []
    if (auth.can('incident.view')) calls.push(api<{ incidents: Incident[] }>('/api/incidents').then((data) => { incidents.value = data.incidents }))
    if (auth.can('media.preview.view')) calls.push(api<{ channels: Channel[] }>('/api/channels').then((data) => { channels.value = data.channels }))
    if (auth.can('ops.server.view')) calls.push(api<OpsStatus>('/api/ops/status').then((data) => { ops.value = data }))
    if (auth.can('agent.view')) calls.push(api<AgentReport | { report: null }>('/api/agent/situation').then((data) => { situation.value = 'id' in data ? data : null }))
    await Promise.all(calls)
  } catch (error) {
    warning.value = errorMessage(error)
  } finally {
    loading.value = false
  }
}

function severityLabel(value: string) {
  return ({ low: '提示', medium: '关注', high: '高危', critical: '紧急' } as Record<string, string>)[value] || value
}

onMounted(() => {
  load()
  window.addEventListener('fg:event', load)
})
onBeforeUnmount(() => window.removeEventListener('fg:event', load))
</script>

<template>
  <div v-loading="loading" class="page-stack">
    <el-alert v-if="warning" :title="warning" type="warning" show-icon :closable="false" />
    <section class="overview-banner" :class="situation?.riskLevel || 'low'">
      <div class="overview-main">
        <span class="overview-label">当前安全态势</span>
        <h2>{{ situationHeadline }}</h2>
        <p>{{ situationDetail }}</p>
        <div class="overview-actions">
          <el-button v-if="auth.can('incident.view')" type="primary" @click="router.push('/incidents')">查看险情</el-button>
          <el-button v-if="auth.can('media.preview.view')" plain @click="router.push('/preview')">实时预览</el-button>
        </div>
      </div>
      <div class="risk-summary">
        <span>风险等级</span>
        <strong>{{ situation ? severityLabel(situation.riskLevel) : '观察' }}</strong>
      </div>
    </section>

    <section class="stat-grid">
      <article class="stat-card"><span>未关闭险情</span><b>{{ openIncidents.length }}</b><small>高危 {{ highIncidents.length }} 项</small></article>
      <article class="stat-card"><span>授权频道</span><b>{{ channels.length }}</b><small>在线 {{ onlineChannels }} 路</small></article>
      <article class="stat-card"><span>模块健康</span><b>{{ moduleReady }}</b><small>{{ ops ? `共 ${Object.keys(ops.moduleDoctors).length} 个核心模块` : '需要运维权限' }}</small></article>
      <article class="stat-card"><span>当前场所</span><b>{{ auth.siteIds.length }}</b><small>按账号范围裁剪</small></article>
    </section>

    <section class="split-grid">
      <article class="panel">
        <div class="panel-head"><div><span>近期险情</span><small>最新业务事实</small></div><el-button text @click="router.push('/incidents')">全部</el-button></div>
        <div v-if="!incidents.length" class="empty-state">当前没有可见险情</div>
        <div v-for="incident in incidents.slice(0, 5)" :key="incident.id" class="incident-row" @click="router.push(`/incidents/${incident.id}`)">
          <span class="severity-dot" :class="incident.severity" />
          <div><b>{{ incident.title }}</b><small>{{ incident.incidentNo }} · {{ incident.channelName }}</small></div>
          <el-tag size="small" effect="dark" :type="incident.severity === 'high' || incident.severity === 'critical' ? 'danger' : 'warning'">{{ severityLabel(incident.severity) }}</el-tag>
        </div>
      </article>
      <article class="panel">
        <div class="panel-head"><div><span>运行状态</span><small>5 秒刷新</small></div></div>
        <template v-if="ops">
          <div class="meter-row"><span>CPU</span><el-progress :percentage="Math.round(ops.host.cpuPercent)" :show-text="false" /><b>{{ ops.host.cpuPercent.toFixed(1) }}%</b></div>
          <div class="meter-row"><span>内存</span><el-progress :percentage="Math.round(ops.host.memoryPercent)" :show-text="false" /><b>{{ ops.host.memoryPercent.toFixed(1) }}%</b></div>
          <div class="module-list">
            <span v-for="module in ops.moduleDoctors" :key="module.name" :class="module.status"><i />{{ module.name }}</span>
          </div>
        </template>
        <div v-else class="empty-state">未授权查看服务器状态</div>
      </article>
    </section>
  </div>
</template>

<script setup lang="ts">
import { computed, onBeforeUnmount, onMounted, ref } from 'vue'
import { useRouter } from 'vue-router'
import { api, errorMessage } from '../api/client'
import { useAuthStore } from '../stores/auth'
import type { AgentReport, Channel, Incident, OpsStatus, RuntimeModule } from '../api/types'
import { isModuleReady, moduleLabel } from '../utils/runtime'

const auth = useAuthStore()
const router = useRouter()
const incidents = ref<Incident[]>([])
const channels = ref<Channel[]>([])
const ops = ref<OpsStatus | null>(null)
const situation = ref<AgentReport | null>(null)
const loading = ref(true)
const warning = ref('')
let refreshing = false
let refreshTimer = 0

const openIncidents = computed(() => incidents.value.filter((item) => item.status !== 'CLOSED'))
const highIncidents = computed(() => openIncidents.value.filter((item) => ['high', 'critical'].includes(item.severity)))
const onlineChannels = computed(() => channels.value.filter((item) => item.status === 'ONLINE').length)
const modules = computed(() => (ops.value?.modules || []).map((item) => ({
  ...item,
  key: item.module || item.name || 'unknown',
})))
const moduleReady = computed(() => modules.value.filter((item) => isModuleReady(item.status)).length)
const riskLevel = computed(() => situation.value?.riskLevel || 'low')
const riskScale = computed(() => ({
  low: 1,
  medium: 2,
  high: 4,
  critical: 5,
} as Record<string, number>)[riskLevel.value] || 1)
const situationHeadline = computed(() => {
  if (highIncidents.value.length) return `存在 ${highIncidents.value.length} 项高危或紧急险情`
  if (openIncidents.value.length) return `有 ${openIncidents.value.length} 项险情待处理`
  if (!situation.value) return '安全态势持续观察中'
  return '当前没有未关闭险情'
})
const situationDetail = computed(() => {
  const lines = situation.value?.summary?.split('\n') || []
  return lines.filter((line) => line && !line.startsWith('数据时间') && !line.startsWith('覆盖场所')).slice(0, 3).join(' · ')
    || '登录后已接入授权场所。险情、频道与模块状态将在这里汇总。'
})

async function load(background = false) {
  if (refreshing) return
  refreshing = true
  if (!background) loading.value = true
  try {
    const calls: Promise<unknown>[] = []
    if (auth.can('incident.view')) calls.push(api<{ incidents: Incident[] }>('/api/incidents').then((data) => { incidents.value = data.incidents }))
    if (auth.can('media.preview.view')) calls.push(api<{ channels: Channel[] }>('/api/channels').then((data) => { channels.value = data.channels }))
    if (auth.can('ops.server.view')) calls.push(api<OpsStatus>('/api/ops/status').then((data) => { ops.value = data }))
    if (auth.can('agent.view')) {
      calls.push(api<AgentReport | { report: AgentReport | null }>('/api/agent/situation').then((data) => {
        situation.value = 'report' in data ? data.report : ('id' in data ? data : null)
      }))
    }
    const results = await Promise.allSettled(calls)
    const failures = results.filter((result): result is PromiseRejectedResult => result.status === 'rejected')
    warning.value = failures.length ? `部分数据加载失败：${errorMessage(failures[0].reason)}` : ''
  } finally {
    refreshing = false
    if (!background) loading.value = false
  }
}

function severityLabel(value: string) {
  return ({ low: '提示', medium: '关注', high: '高危', critical: '紧急' } as Record<string, string>)[value] || value
}

function moduleName(item: RuntimeModule) {
  return item.module || item.name || 'unknown'
}

function onEvent() {
  void load(true)
}

onMounted(() => {
  void load()
  refreshTimer = window.setInterval(() => { void load(true) }, 5000)
  window.addEventListener('fg:event', onEvent)
})
onBeforeUnmount(() => {
  window.clearInterval(refreshTimer)
  window.removeEventListener('fg:event', onEvent)
})
</script>

<template>
  <div v-loading="loading" class="page-stack dashboard-page">
    <el-alert v-if="warning" :title="warning" type="warning" show-icon :closable="false" />

    <section class="overview-banner" :class="riskLevel">
      <div class="overview-main">
        <div class="overview-label-row">
          <span class="overview-label">当前安全态势</span>
          <span class="overview-code">POSTURE / LIVE</span>
        </div>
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
        <div class="risk-scale" aria-hidden="true">
          <i v-for="bar in 5" :key="bar" :class="{ active: bar <= riskScale }" />
        </div>
        <small>实时聚合 · 5 秒刷新</small>
      </div>
    </section>

    <section class="stat-grid" aria-label="关键指标">
      <article class="stat-card stat-card-incident">
        <div class="stat-card-top"><span>INC-01</span><i class="stat-led" /></div>
        <span>未关闭险情</span>
        <b>{{ openIncidents.length }}</b>
        <small>高危 {{ highIncidents.length }} 项</small>
      </article>
      <article class="stat-card stat-card-channel">
        <div class="stat-card-top"><span>VID-02</span><i class="stat-led" /></div>
        <span>授权频道</span>
        <b>{{ channels.length }}</b>
        <small>在线 {{ onlineChannels }} 路</small>
      </article>
      <article class="stat-card stat-card-runtime">
        <div class="stat-card-top"><span>NODE-03</span><i class="stat-led" /></div>
        <span>模块健康</span>
        <b>{{ moduleReady }}</b>
        <small>{{ ops ? `正常 ${moduleReady} / 共 ${modules.length}` : '需要运维权限' }}</small>
      </article>
      <article class="stat-card stat-card-site">
        <div class="stat-card-top"><span>SITE-04</span><i class="stat-led" /></div>
        <span>当前场所</span>
        <b>{{ auth.siteIds.length }}</b>
        <small>按账号范围裁剪</small>
      </article>
    </section>

    <section class="split-grid">
      <article class="panel incident-panel">
        <div class="panel-head">
          <div><span>近期险情</span><small>最新业务事实 · INCIDENT QUEUE</small></div>
          <el-button text @click="router.push('/incidents')">全部</el-button>
        </div>
        <div v-if="!incidents.length" class="empty-state">当前没有可见险情</div>
        <div v-for="incident in incidents.slice(0, 5)" :key="incident.id" class="incident-row" @click="router.push(`/incidents/${incident.id}`)">
          <span class="severity-dot" :class="incident.severity" />
          <div>
            <b>{{ incident.title }}</b>
            <small>{{ incident.incidentNo }} · {{ incident.channelName }}</small>
          </div>
          <el-tag size="small" effect="dark" :type="incident.severity === 'high' || incident.severity === 'critical' ? 'danger' : 'warning'">{{ severityLabel(incident.severity) }}</el-tag>
        </div>
      </article>

      <article class="panel runtime-panel">
        <div class="panel-head"><div><span>运行状态</span><small>HOST / MODULE TELEMETRY</small></div></div>
        <template v-if="ops?.host">
          <div class="meter-row"><span>CPU</span><el-progress :percentage="Math.round(ops.host.cpuPercent)" :show-text="false" /><b>{{ ops.host.cpuPercent.toFixed(1) }}%</b></div>
          <div class="meter-row"><span>内存</span><el-progress :percentage="Math.round(ops.host.memoryPercent)" :show-text="false" /><b>{{ ops.host.memoryPercent.toFixed(1) }}%</b></div>
          <div class="module-list">
            <span v-for="module in modules" :key="module.key" :class="module.status"><i />{{ moduleLabel(moduleName(module)) }}</span>
          </div>
        </template>
        <div v-else-if="ops" class="empty-state">当前账号无权查看主机明细</div>
        <div v-else class="empty-state">未授权查看服务器状态</div>
      </article>
    </section>
  </div>
</template>

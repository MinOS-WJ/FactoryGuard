<script setup lang="ts">
import { computed, onBeforeUnmount, onMounted, ref } from 'vue'
import { ElMessage } from 'element-plus'
import { Refresh } from '@element-plus/icons-vue'
import { api, errorMessage } from '../api/client'
import { formatDateTime } from '../utils/format'
import { useAuthStore } from '../stores/auth'
import type { OpsAlert, OpsStatus, RuntimeModule } from '../api/types'
import { isRestartableModule, moduleLabel, moduleStatusLabel, moduleStatusType } from '../utils/runtime'

const auth = useAuthStore()
const data = ref<OpsStatus | null>(null)
const alerts = ref<OpsAlert[]>([])
const alertsLoaded = ref(false)
const loading = ref(true)
const restarting = ref('')
const acknowledging = ref('')
let refreshInFlight = false
let refreshTimer = 0

const modules = computed(() => (data.value?.modules || []).map((item) => ({
  ...item,
  key: item.module || item.name || 'unknown',
})))
const diskPercent = computed(() => {
  if (!data.value?.host) return 0
  const total = data.value.host.diskTotalBytes || 1
  return Math.round((1 - data.value.host.diskFreeBytes / total) * 100)
})

function moduleName(item: RuntimeModule) {
  return item.module || item.name || 'unknown'
}

function severityLabel(value: string) {
  return ({ critical: '紧急', high: '高危', warning: '警告', medium: '关注', low: '提示' } as Record<string, string>)[value] || value
}

function severityType(value: string) {
  if (value === 'critical' || value === 'high') return 'danger'
  if (value === 'warning' || value === 'medium') return 'warning'
  return 'info'
}

function alertStatusLabel(value: string) {
  return ({ OPEN: '待确认', ACKNOWLEDGED: '已确认' } as Record<string, string>)[value] || value
}

async function load(background = false) {
  if (refreshInFlight) return
  refreshInFlight = true
  if (!background) loading.value = true
  try {
    data.value = await api<OpsStatus>('/api/ops/status')
    if (auth.can('ops.alert.view')) {
      try {
        const result = await api<{ alerts: OpsAlert[] }>('/api/ops/alerts', { params: { limit: 100 } })
        alerts.value = result.alerts
        alertsLoaded.value = true
      } catch (error) {
        alertsLoaded.value = false
        if (!background) ElMessage.warning(`告警读取失败：${errorMessage(error)}`)
      }
    }
  } catch (error) {
    if (!background) ElMessage.error(errorMessage(error))
  } finally {
    refreshInFlight = false
    if (!background) loading.value = false
  }
}

function refresh() {
  void load(true)
}

async function restart(name: string) {
  if (!isRestartableModule(name)) return
  restarting.value = name
  try {
    await api(`/api/ops/modules/${name}/restart`, { method: 'post' })
    ElMessage.success(`${moduleLabel(name)}已独立重启`)
    await load(true)
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    restarting.value = ''
  }
}

async function acknowledge(alert: OpsAlert) {
  acknowledging.value = alert.id
  try {
    await api(`/api/ops/alerts/${alert.id}/ack`, { method: 'post' })
    ElMessage.success('告警已确认')
    await load(true)
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    acknowledging.value = ''
  }
}

onMounted(() => {
  void load()
  refreshTimer = window.setInterval(refresh, 1000)
  window.addEventListener('fg:event', refresh)
})
onBeforeUnmount(() => {
  window.clearInterval(refreshTimer)
  window.removeEventListener('fg:event', refresh)
})
</script>

<template>
  <div v-loading="loading" class="page-stack">
    <section class="section-toolbar">
      <p>主机指标与模块健康每 1 秒实时刷新；服务器状态权限不参与媒体预览授权。</p>
      <el-button :icon="Refresh" @click="refresh">刷新快照</el-button>
    </section>

    <section class="metric-grid" aria-label="主机实时指标">
      <article v-if="data?.host" class="metric-card">
        <div class="metric-card-head"><span>CPU 使用率</span><i class="metric-dot" /></div>
        <b>{{ data.host.cpuPercent.toFixed(1) }}%</b>
        <div class="metric-card-visual">
          <el-progress :percentage="Math.round(data.host.cpuPercent)" :show-text="false" />
        </div>
      </article>
      <article v-if="data?.host" class="metric-card">
        <div class="metric-card-head"><span>内存占用</span><i class="metric-dot" /></div>
        <b>{{ data.host.memoryPercent.toFixed(1) }}%</b>
        <div class="metric-card-visual">
          <el-progress :percentage="Math.round(data.host.memoryPercent)" :show-text="false" />
        </div>
      </article>
      <article v-if="data?.host" class="metric-card">
        <div class="metric-card-head"><span>磁盘使用率</span><i class="metric-dot" /></div>
        <b>{{ diskPercent }}%</b>
        <div class="metric-card-visual">
          <el-progress :percentage="diskPercent" :show-text="false" />
        </div>
      </article>
      <article v-if="data?.host" class="metric-card">
        <div class="metric-card-head"><span>打开文件与连接</span><i class="metric-dot" /></div>
        <b>{{ data.host.handleCount }}</b>
        <div class="metric-card-visual metric-card-handle">
          <span>fg-ops 当前打开的文件与网络连接</span>
          <code>PID {{ data.host.processId }}</code>
        </div>
      </article>
    </section>

    <el-alert v-if="data && !data.host" title="当前账号只有服务器总体状态权限，CPU、内存和磁盘明细已脱敏" type="info" :closable="false" />
    <section class="panel">
      <div class="panel-head"><div><span>模块健康</span><small>独立进程 · 独立重启</small></div><span class="status-pill">{{ modules.length }} 个进程</span></div>
      <div v-if="modules.length" class="module-grid">
        <article v-for="module in modules" :key="module.key" class="module-card" :class="module.status">
          <div class="module-head"><span class="module-dot" /><b>{{ moduleLabel(moduleName(module)) }}</b><el-tag size="small" :type="moduleStatusType(module.status)">{{ moduleStatusLabel(module.status) }}</el-tag></div>
          <div class="module-meta"><span>模块标识</span><code>{{ module.key }}</code></div>
          <div class="module-meta"><span>PID</span><b>{{ module.pid || '-' }}</b></div>
          <div v-if="module.version" class="module-meta"><span>版本</span><b>{{ module.version }}</b></div>
          <el-button v-if="auth.isRoot && isRestartableModule(moduleName(module))" size="small" text :loading="restarting === moduleName(module)" @click="restart(moduleName(module))">独立重启</el-button>
        </article>
      </div>
      <div v-else class="empty-state">尚未收到模块健康快照</div>
    </section>

    <section class="panel">
      <div class="panel-head"><div><span>活动告警</span><small>待确认和已确认但未关闭的运维告警</small></div><el-tag v-if="alertsLoaded" effect="plain">{{ alerts.length }} 条</el-tag></div>
      <el-table v-if="alerts.length" :data="alerts">
        <el-table-column label="级别" width="90"><template #default="{ row }"><el-tag size="small" :type="severityType(row.severity)">{{ severityLabel(row.severity) }}</el-tag></template></el-table-column>
        <el-table-column prop="message" label="告警" min-width="260" show-overflow-tooltip />
        <el-table-column prop="siteId" label="场所" width="130" show-overflow-tooltip />
        <el-table-column label="状态" width="100"><template #default="{ row }"><el-tag size="small" :type="row.status === 'OPEN' ? 'warning' : 'info'">{{ alertStatusLabel(row.status) }}</el-tag></template></el-table-column>
        <el-table-column label="开始时间" width="190"><template #default="{ row }">{{ formatDateTime(row.startedAt) }}</template></el-table-column>
        <el-table-column label="操作" width="100"><template #default="{ row }"><el-button v-if="row.status === 'OPEN' && auth.can('ops.alert.ack')" size="small" text :loading="acknowledging === row.id" @click="acknowledge(row)">确认</el-button></template></el-table-column>
      </el-table>
      <div v-else-if="auth.can('ops.alert.view')" class="healthy-state"><span class="pulse-dot" /><b>当前无活动告警</b><small>{{ alertsLoaded ? '告警列表读取正常' : '告警数据暂不可用' }}</small></div>
      <div v-else class="empty-state">当前账号无告警查看权限</div>
    </section>
  </div>
</template>

<script setup lang="ts">
import { computed, onBeforeUnmount, onMounted, ref, watch } from 'vue'
import { ElMessage } from 'element-plus'
import { DocumentChecked, Lock, Refresh, Setting, Timer } from '@element-plus/icons-vue'
import { api, errorMessage } from '../api/client'
import { formatDateTime } from '../utils/format'
import type { AgentCoverage, AgentDialogue, AgentEventBrief, AgentProviderConfig, AgentReport, AgentReportListItem, Site } from '../api/types'
import { useAuthStore } from '../stores/auth'

interface RunResponse {
  runId: string
  reportId: string
  mode: 'llm' | 'rules'
  report: AgentReport
  replayed: boolean
  degradation?: AgentDegradation
}

interface AgentDegradation {
  code: string
  message: string
}

interface SituationResponse {
  report: AgentReport | null
  message?: string
}

interface ReportsResponse {
  reports: AgentReportListItem[]
}

interface ChatEntry {
  id: string
  question: string
  answer?: AgentDialogue
  error?: string
}

const auth = useAuthStore()
const report = ref<AgentReport | null>(null)
const reports = ref<AgentReportListItem[]>([])
const agentEvents = ref<AgentEventBrief[]>([])
const sites = ref<Site[]>([])
const eventsUnavailable = ref(false)
const provider = ref<AgentProviderConfig | null>(null)
const siteId = ref(auth.siteIds[0] || '')
const loading = ref(true)
const running = ref(false)
const reportDegradation = ref<AgentDegradation | null>(null)
const reportListUnavailable = ref(false)
const chatQuestion = ref('')
const chatEntries = ref<ChatEntry[]>([])
const chatting = ref(false)
const chatPendingQuestion = ref('')
let refreshTimer: number | undefined
let eventRefreshTimers: number[] = []
const activeTab = ref<'report' | 'events' | 'chat' | 'history'>('report')
const eventSeverityFilter = ref<'all' | 'critical' | 'high' | 'medium' | 'low'>('all')
const showAllFindings = ref(false)
const showAllRecommendations = ref(false)
const showAllCitations = ref(false)
const showAllEvents = ref(false)
const expandedEventIds = ref<string[]>([])

function newIdempotencyKey() {
  if (typeof crypto !== 'undefined' && typeof crypto.randomUUID === 'function') {
    return `report:${crypto.randomUUID()}`
  }
  return `report:${Date.now()}:${Math.random().toString(36).slice(2, 14)}`
}

const canListReports = computed(() => auth.can('agent.report.view'))
const canChat = computed(() => auth.can('agent.view') && auth.can('agent.chat.use'))
const providerReady = computed(() => Boolean(provider.value?.configured && provider.value.enabled && provider.value.hasApiKey))
const latestReport = computed(() => reports.value[0] || report.value)
const providerSummary = computed(() => {
  if (!auth.isRoot) {
    if (latestReport.value?.generatedBy === 'llm') return 'AI 增强已用于最近报告'
    return '当前使用规则引擎'
  }
  if (!provider.value?.configured) return '规则引擎，LLM 未配置'
  if (!provider.value.enabled) return '规则引擎，LLM 未启用'
  if (!provider.value.hasApiKey) return '规则引擎，缺少 API 密钥'
  return `AI 自然问答已就绪 · ${provider.value.model || 'Provider'}`
})
const providerDetail = computed(() => {
  if (!auth.isRoot) return 'Provider 配置由应用 root 管理'
  if (providerReady.value) return `固定快照发送前已脱敏 · 自然回答与报告共用 · 超时 ${provider.value?.timeoutSeconds || 90}s`
  if (provider.value?.configured && provider.value?.enabled) return 'Provider 已启用但缺少密钥，当前会使用规则摘要'
  return '系统仍会生成确定性的规则报告，不会中断分析'
})
const coverageText = computed(() => {
  if (!report.value?.coverage) return '尚无快照数据'
  if (report.value.coverage.complete) return '全部来源已覆盖'
  if (missingSources.value.length) return `缺少 ${missingSources.value.length} 类来源`
  if (coverageNotes.value.length) return '快照数据已截断'
  return '快照覆盖不完整'
})
const coverageDetail = computed(() => {
  if (!report.value?.coverage) return '生成报告后显示数据来源完整性'
  if (report.value.coverage.complete) return '险情、接入数据源、遥测、设备、媒体与运维快照均已采集'
  const details: string[] = []
  if (missingSources.value.length) details.push(`未覆盖：${missingSources.value.join('、')}`)
  if (coverageNotes.value.length) details.push(`限制：${coverageNotes.value.join('；')}`)
  return details.join('；') || '未提供具体限制说明'
})
const latestPublishedAt = computed(() => latestReport.value?.publishedAt || '')
const latestReportMode = computed(() => latestReport.value?.generatedBy === 'llm' ? 'AI 增强报告' : latestReport.value ? '规则降级报告' : '暂无报告')
const siteOptions = computed(() => auth.siteIds.map((id, index) => {
  const name = sites.value.find((item) => item.id === id)?.name
  return {
    id,
    name: name || (auth.siteIds.length === 1 ? '当前授权场所' : `场所 ${index + 1}`),
  }
}))
const selectedSiteName = computed(() => (
  siteOptions.value.find((item) => item.id === siteId.value)?.name || '当前授权场所'
))
const coverage = computed(() => report.value?.coverage)
const missingSources = computed(() => coverage.value?.missingSources || [])
const coverageNotes = computed(() => coverage.value?.notes || [])
const filteredAgentEvents = computed(() => (
  eventSeverityFilter.value === 'all'
    ? agentEvents.value
    : agentEvents.value.filter((item) => item.severity === eventSeverityFilter.value)
))
const visibleAgentEvents = computed(() => (
  showAllEvents.value ? filteredAgentEvents.value : filteredAgentEvents.value.slice(0, 5)
))
const severityRank: Record<string, number> = { critical: 4, high: 3, medium: 2, low: 1 }
const sortedFindings = computed(() => [...(report.value?.findings || [])].sort((a, b) => (
  (severityRank[b.severity] || 0) - (severityRank[a.severity] || 0)
)))
const visibleFindings = computed(() => (
  showAllFindings.value ? sortedFindings.value : sortedFindings.value.slice(0, 5)
))
const visibleRecommendations = computed(() => {
  const items = report.value?.recommendations || []
  return showAllRecommendations.value ? items : items.slice(0, 5)
})
const visibleCitations = computed(() => {
  const items = report.value?.citations || []
  return showAllCitations.value ? items : items.slice(0, 10)
})

function resetProgressiveDisclosure() {
  showAllFindings.value = false
  showAllRecommendations.value = false
  showAllCitations.value = false
  showAllEvents.value = false
  expandedEventIds.value = []
}

function toggleEventDetails(id: string) {
  expandedEventIds.value = expandedEventIds.value.includes(id)
    ? expandedEventIds.value.filter((item) => item !== id)
    : [...expandedEventIds.value, id]
}

function riskLabel(level?: string) {
  return ({ critical: '紧急', high: '高风险', medium: '需关注', low: '总体平稳' } as Record<string, string>)[level || ''] || '待生成'
}

function riskDotClass(level?: string) {
  return level === 'critical' || level === 'high' ? 'danger' : level === 'medium' ? 'warning' : 'success'
}

function siteLabel(id: string) {
  return siteOptions.value.find((item) => item.id === id)?.name || '当前授权场所'
}

function coverageDescription(value?: AgentCoverage | null) {
  if (!value) return '未提供快照覆盖说明。不完整数据不会被推断为正常或不存在。'
  const missing = (value.missingSources || []).filter(Boolean)
  const notes = (value.notes || []).filter(Boolean)
  const details: string[] = []
  if (missing.length) details.push(`未覆盖来源：${missing.join('、')}`)
  if (notes.length) details.push(`快照限制：${notes.join('；')}`)
  if (!details.length) details.push('快照未完整覆盖，未提供更多限制说明')
  return `${details.join('。')}。不完整数据不会被推断为正常或不存在。`
}

function queryForSite(extra = '') {
  const params = new URLSearchParams()
  if (siteId.value) params.set('siteId', siteId.value)
  if (extra) params.set('limit', extra)
  const query = params.toString()
  return query ? `?${query}` : ''
}

async function loadReport(notify = false) {
  try {
    const data = await api<SituationResponse>(`/api/agent/situation${queryForSite()}`)
    if (data.report?.id !== report.value?.id) {
      reportDegradation.value = null
      resetProgressiveDisclosure()
    }
    report.value = data.report
  } catch (error) {
    report.value = null
    reportDegradation.value = null
    if (notify) ElMessage.error(errorMessage(error))
  }
}

async function loadSites() {
  try {
    const data = await api<{ sites: Site[] }>('/api/sites')
    sites.value = data.sites || []
  } catch {
    sites.value = []
  }
}

async function loadReports() {
  if (!canListReports.value) {
    reports.value = []
    reportListUnavailable.value = true
    return
  }
  try {
    const data = await api<ReportsResponse>(`/api/agent/reports${queryForSite('8')}`)
    reports.value = data.reports || []
    reportListUnavailable.value = false
  } catch {
    reports.value = []
    reportListUnavailable.value = true
  }
}

async function loadAgentEvents() {
  try {
    const data = await api<{ events: AgentEventBrief[] }>(`/api/agent/events${queryForSite('20')}`)
    agentEvents.value = data.events || []
    eventsUnavailable.value = false
  } catch {
    agentEvents.value = []
    eventsUnavailable.value = true
  }
}

async function loadProvider() {
  if (!auth.isRoot) {
    provider.value = null
    return
  }
  try {
    provider.value = await api<AgentProviderConfig>('/api/agent/provider')
  } catch {
    provider.value = null
  }
}

async function loadWorkspace() {
  loading.value = true
  try {
    await Promise.allSettled([loadSites(), loadReport(), loadReports(), loadAgentEvents(), loadProvider()])
  } finally {
    loading.value = false
  }
}

async function askAgent(questionOverride?: string) {
  const question = (questionOverride ?? chatQuestion.value).trim()
  const requestedSiteId = siteId.value
  if (!requestedSiteId || !question || chatting.value) return
  if ([...question].length > 500) {
    ElMessage.warning('问题不能超过 500 个字符')
    return
  }
  chatting.value = true
  chatPendingQuestion.value = question
  try {
    const answer = await api<AgentDialogue>('/api/agent/chat', {
      method: 'post',
      data: { siteId: requestedSiteId, question },
    })
    if (siteId.value !== requestedSiteId) return
    chatEntries.value.push({
      id: `${Date.now()}-${chatEntries.value.length}`,
      question,
      answer,
    })
    if (questionOverride === undefined) chatQuestion.value = ''
  } catch (error) {
    if (siteId.value !== requestedSiteId) return
    chatEntries.value.push({
      id: `${Date.now()}-${chatEntries.value.length}`,
      question,
      error: errorMessage(error),
    })
    ElMessage.error(`问询失败：${errorMessage(error)}`)
  } finally {
    if (siteId.value === requestedSiteId) {
      chatting.value = false
      chatPendingQuestion.value = ''
    }
  }
}

async function selectReport(item: AgentReportListItem) {
  if (!item.id || item.id === report.value?.id) return
  loading.value = true
  try {
    report.value = await api<AgentReport>(`/api/agent/reports/${encodeURIComponent(item.id)}`)
    reportDegradation.value = null
  } catch (error) {
    ElMessage.error(`报告读取失败：${errorMessage(error)}`)
  } finally {
    loading.value = false
  }
}

async function runReport() {
  if (!siteId.value || running.value) return
  running.value = true
  try {
    const result = await api<RunResponse>('/api/agent/reports/run', {
      method: 'post',
      data: { reportType: 'situation', siteId: siteId.value },
      headers: { 'Idempotency-Key': newIdempotencyKey() },
      timeout: 120_000,
    })
    report.value = result.report
    reportDegradation.value = result.degradation || null
    resetProgressiveDisclosure()
    await loadReports()
    if (result.mode === 'llm') {
      ElMessage.success('AI 增强态势报告已生成')
    } else if (result.degradation) {
      ElMessage.warning(`AI 报告已降级：${result.degradation.message}`)
    } else {
      ElMessage.success('规则态势报告已生成')
    }
  } catch (error) {
    ElMessage.error(`报告生成失败：${errorMessage(error)}`)
  } finally {
    running.value = false
  }
}

function generatedByLabel(value?: string) {
  return value === 'llm' ? 'AI 增强 · 固定快照' : '规则降级报告'
}

function severityLabel(value: string) {
  return ({ critical: '紧急', high: '高危', medium: '关注', low: '提示' } as Record<string, string>)[value] || value
}

function onAgentEvent() {
  void loadReport()
  void loadReports()
  void loadAgentEvents()
  for (const timer of eventRefreshTimers) window.clearTimeout(timer)
  eventRefreshTimers = [1_200, 4_500, 9_000].map((delay) => window.setTimeout(() => {
    void loadReport()
    void loadReports()
    void loadAgentEvents()
  }, delay))
}

function eventTypeLabel(value: string) {
  const labels: Record<string, string> = {
    SOURCE_CREATED: '数据源创建', SOURCE_UPDATED: '数据源更新', SOURCE_DISABLED: '数据源停用',
    SOURCE_HEALTH_CHANGED: '数据源健康变化', SOURCE_CREDENTIAL_CHANGED: '数据源凭据变化',
    INGRESS_MESSAGE_ACCEPTED: 'Ingress 消息接入', INGRESS_BATCH_ACCEPTED: 'Ingress 批量接入',
    RISK_TRIGGER_CREATED: '规则触发', RISK_TRIGGER_CLEARED: '规则触发恢复',
    RISK_RULE_CHANGED: '规则变更', INCIDENT_CREATED: '险情创建',
    INCIDENT_UPDATED: '险情更新', INCIDENT_CLOSED: '险情关闭',
    DEVICE_IMPORTED: '设备导入', DEVICE_UPDATED: '设备更新',
    CONNECTOR_CHANGED: '连接器变更', CONNECTOR_HEALTH_CHANGED: '连接器健康变化',
    CONNECTOR_CREDENTIAL_CHANGED: '连接器凭据变化', TELEMETRY_COVERAGE_CHANGED: '遥测覆盖变化',
    TOPOLOGY_CHANGED: '设备关系变更', SCENARIO_CHANGED: '场景变更',
    DEVICE_NETWORK_IMPORTED: '设备配置导入', AGENT_REPORT_READY: '态势报告就绪',
  }
  return labels[value] || value
}

function eventSeverityType(value: string) {
  if (value === 'critical' || value === 'high') return 'danger'
  if (value === 'medium') return 'warning'
  return 'success'
}

const latestAgentEvent = computed(() => agentEvents.value[0] || null)
const linkedAgentEvent = computed(() => {
  const event = latestAgentEvent.value
  if (!event) return null
  if (report.value && event.reportId !== report.value.id) return null
  return event
})
const autoBrief = computed(() => {
  const event = linkedAgentEvent.value
  const current = report.value
  const severity = current?.riskLevel || event?.severity || 'low'
  return {
    hasData: Boolean(current || event),
    severity,
    risk: current ? riskLabel(current.riskLevel) : event ? severityLabel(event.severity) : '待更新',
    summary: current?.summary || event?.summary || '等待业务动作触发，页面会自动更新。',
    suggestion: event?.suggestions?.[0] || current?.recommendations?.[0]?.text || '',
    updatedAt: current?.publishedAt || event?.createdAt || '',
    source: current ? generatedByLabel(current.generatedBy) : event ? '业务事件摘要' : '自动监听',
    trigger: event ? eventTypeLabel(event.eventType) : current ? '最近态势快照' : '等待业务动作',
  }
})

watch(siteId, () => {
  for (const timer of eventRefreshTimers) window.clearTimeout(timer)
  eventRefreshTimers = []
  activeTab.value = 'report'
  resetProgressiveDisclosure()
  report.value = null
  agentEvents.value = []
  eventsUnavailable.value = false
  reportDegradation.value = null
  chatQuestion.value = ''
  chatEntries.value = []
  chatPendingQuestion.value = ''
  chatting.value = false
  void loadWorkspace()
})

onMounted(() => {
  void loadWorkspace()
  window.addEventListener('fg:event', onAgentEvent)
  refreshTimer = window.setInterval(() => {
    if (!loading.value && !chatting.value) {
      void loadReport()
      void loadReports()
      void loadAgentEvents()
    }
  }, 20_000)
})
onBeforeUnmount(() => {
  window.removeEventListener('fg:event', onAgentEvent)
  if (refreshTimer !== undefined) window.clearInterval(refreshTimer)
  for (const timer of eventRefreshTimers) window.clearTimeout(timer)
  eventRefreshTimers = []
})
</script>

<template>
  <div v-loading="loading" class="agent-page-v2">
    <section class="agent-command-bar">
      <div class="agent-command-copy">
        <h2>安全态势</h2>
      </div>
      <div class="agent-command-actions">
        <el-select v-if="siteOptions.length > 1" v-model="siteId" class="agent-site-select" placeholder="选择授权场所" :disabled="running">
          <el-option v-for="site in siteOptions" :key="site.id" :label="site.name" :value="site.id" />
        </el-select>
        <div v-else-if="siteOptions.length === 1" class="agent-site-current" aria-label="当前场所">
          <span>当前场所</span><b>{{ selectedSiteName }}</b>
        </div>
        <el-button type="primary" :icon="DocumentChecked" :loading="running" :disabled="!siteId" @click="runReport">
          {{ running ? '正在分析' : '生成完整报告' }}
        </el-button>
        <el-button :icon="Refresh" :disabled="running" @click="loadWorkspace">刷新</el-button>
      </div>
    </section>

    <section class="agent-kpi-row" aria-label="安全态势运行状态">
      <article class="agent-kpi" :class="{ ready: providerReady || report?.generatedBy === 'llm' }">
        <span>分析引擎</span>
        <b>{{ providerSummary }}</b>
        <small>{{ providerDetail }}</small>
      </article>
      <article class="agent-kpi" :class="{ warning: coverage && !coverage.complete }">
        <span>快照覆盖</span>
        <b>{{ coverageText }}</b>
        <small>{{ coverageDetail }}</small>
      </article>
      <article class="agent-kpi">
        <span>最近报告</span>
        <b>{{ latestReportMode }}</b>
        <small>{{ latestPublishedAt ? formatDateTime(latestPublishedAt) : '尚未生成首份报告' }}</small>
      </article>
      <article class="agent-kpi">
        <span>业务事件摘要</span>
        <b>{{ agentEvents.length }} 条</b>
        <small>业务动作触发</small>
      </article>
    </section>

    <section class="agent-auto-brief" :class="autoBrief.severity" data-testid="agent-auto-brief" aria-label="自动态势概要">
      <div class="agent-auto-brief-head">
        <div class="agent-auto-brief-heading">
          <h3>自动态势概要</h3>
          <span>业务动作发生后自动更新</span>
        </div>
        <div class="agent-auto-brief-live">
          <i aria-hidden="true" />
          <span>自动更新</span>
          <time v-if="autoBrief.updatedAt" :datetime="autoBrief.updatedAt">{{ formatDateTime(autoBrief.updatedAt) }}</time>
        </div>
      </div>
      <div class="agent-auto-brief-body">
        <div class="agent-auto-brief-level">
          <span>当前等级</span>
          <strong>{{ autoBrief.risk }}</strong>
          <small>{{ autoBrief.source }}</small>
        </div>
        <div class="agent-auto-brief-copy">
          <div class="agent-auto-brief-context">
            <el-tag size="small" :type="linkedAgentEvent ? eventSeverityType(linkedAgentEvent.severity) : 'info'" effect="plain">{{ autoBrief.trigger }}</el-tag>
            <span v-if="linkedAgentEvent">业务动作触发</span>
            <span v-else-if="!report">监听业务动作</span>
          </div>
          <p data-testid="agent-auto-brief-summary" :aria-live="autoBrief.hasData ? 'polite' : 'off'">{{ autoBrief.summary }}</p>
          <div v-if="autoBrief.suggestion" class="agent-auto-brief-suggestion">
            <b>首要建议</b><span>{{ autoBrief.suggestion }}</span>
          </div>
        </div>
      </div>
      <button v-if="agentEvents.length" type="button" class="agent-auto-brief-link" @click="activeTab = 'events'">
        查看自动更新记录（{{ agentEvents.length }}）
      </button>
    </section>

    <nav class="agent-tabs" role="tablist" aria-label="安全态势视图切换">
      <button type="button" role="tab" class="agent-tab" :class="{ active: activeTab === 'report' }" :aria-selected="activeTab === 'report'" @click="activeTab = 'report'">
        态势报告<span>{{ report?.findings?.length || 0 }}</span>
      </button>
      <button type="button" role="tab" class="agent-tab" :class="{ active: activeTab === 'events' }" :aria-selected="activeTab === 'events'" @click="activeTab = 'events'">
        事件摘要<span>{{ agentEvents.length }}</span>
      </button>
      <button v-if="canChat" type="button" role="tab" class="agent-tab" :class="{ active: activeTab === 'chat' }" :aria-selected="activeTab === 'chat'" @click="activeTab = 'chat'">
        自然问询
      </button>
      <button type="button" role="tab" class="agent-tab" :class="{ active: activeTab === 'history' }" :aria-selected="activeTab === 'history'" @click="activeTab = 'history'">
        历史报告<span>{{ reports.length }}</span>
      </button>
    </nav>

    <section v-if="activeTab === 'report'" class="agent-tab-panel" role="tabpanel">
      <template v-if="report">
        <section class="agent-report-strip">
          <div class="agent-report-meta">
            <span>{{ siteLabel(report.siteId) }}</span>
            <span>{{ generatedByLabel(report.generatedBy) }}</span>
            <span v-if="report.publishedAt">{{ formatDateTime(report.publishedAt) }}</span>
          </div>
          <span class="agent-report-id">{{ report.snapshotId }}</span>
        </section>

        <el-alert v-if="coverage && !coverage.complete" type="warning" show-icon :closable="false" title="快照覆盖不完整，报告已明确降级"
          :description="coverageDescription(coverage)" />
        <el-alert v-if="reportDegradation && report.generatedBy === 'rules'" type="warning" show-icon :closable="false" title="AI 增强报告已降级为规则报告"
          :description="`${reportDegradation.message}（错误码：${reportDegradation.code}）`" />

        <div class="agent-report-grid">
          <article class="panel">
            <div class="panel-head">
              <div><span>风险发现</span></div>
              <el-tag effect="plain">{{ report.findings?.length || 0 }} 条</el-tag>
            </div>
            <div v-if="!report.findings?.length" class="empty-state">当前快照未形成需要展示的风险发现。</div>
            <div v-for="finding in visibleFindings" :key="finding.findingId" class="agent-finding">
              <div class="agent-finding-head">
                <el-tag size="small" :type="finding.severity === 'critical' || finding.severity === 'high' ? 'danger' : 'warning'">
                  {{ severityLabel(finding.severity) }}
                </el-tag>
                <b>{{ finding.title }}</b>
              </div>
              <p :class="{ expanded: showAllFindings }">{{ finding.detail }}</p>
              <div v-if="showAllFindings && finding.factIds?.length" class="agent-fact-ids">
                <code v-for="factId in finding.factIds" :key="factId">{{ factId }}</code>
              </div>
            </div>
            <button v-if="sortedFindings.length > 5" type="button" class="agent-more-button" @click="showAllFindings = !showAllFindings">
              {{ showAllFindings ? '收起风险发现' : `展开全部 ${sortedFindings.length} 条发现` }}
            </button>
          </article>

          <article class="panel">
            <div class="panel-head">
              <div><span>核对建议</span></div>
              <el-tag effect="plain">{{ report.recommendations?.length || 0 }} 条</el-tag>
            </div>
            <div v-if="!report.recommendations?.length" class="empty-state">当前报告没有额外建议。</div>
            <ol v-else class="agent-recommendations">
              <li v-for="(item, index) in visibleRecommendations" :key="`${item.text}-${index}`">
                <span>{{ item.text }}</span>
                <div v-if="showAllRecommendations && item.factIds?.length" class="agent-fact-ids">
                  <code v-for="factId in item.factIds" :key="factId">{{ factId }}</code>
                </div>
              </li>
            </ol>
            <button v-if="(report.recommendations?.length || 0) > 5" type="button" class="agent-more-button" @click="showAllRecommendations = !showAllRecommendations">
              {{ showAllRecommendations ? '收起核对建议' : `展开全部 ${report.recommendations?.length} 条建议` }}
            </button>
          </article>
        </div>

        <section class="panel agent-evidence-panel">
          <div class="panel-head">
            <div><span>事实引用</span></div>
            <span class="agent-report-id">{{ report.snapshotId }}</span>
          </div>
          <div v-if="!report.citations?.length" class="empty-state">本次报告没有引用事实。</div>
          <div v-else class="agent-citations">
            <el-tag v-for="citation in visibleCitations" :key="citation.factId" effect="plain">
              {{ citation.label }} · {{ citation.factId }}
            </el-tag>
          </div>
          <button v-if="(report.citations?.length || 0) > 10" type="button" class="agent-more-button" @click="showAllCitations = !showAllCitations">
            {{ showAllCitations ? '收起事实引用' : `展开全部 ${report.citations?.length} 条引用` }}
          </button>
          <div v-if="coverage?.notes?.length" class="agent-coverage-notes">
            <span>快照说明</span>
            <p v-for="note in coverage.notes" :key="note">{{ note }}</p>
          </div>
        </section>
      </template>

      <section v-else class="panel agent-empty-rich">
        <div class="agent-empty-head">
          <span class="agent-empty-icon"><el-icon><DocumentChecked /></el-icon></span>
          <div>
            <h3>尚无态势报告</h3>
          </div>
        </div>
        <div class="agent-source-grid">
          <div><b>业务与遥测</b><span>险情、数据源与遥测</span></div>
          <div><b>设备与连接器</b><span>设备、关系与连接器状态</span></div>
          <div><b>媒体</b><span>录制、HLS 与模块状态</span></div>
          <div><b>运维</b><span>主机指标与模块状态</span></div>
        </div>
        <div class="agent-boundary-row">
          <div class="agent-boundary-copy">
            <el-icon><Lock /></el-icon>
            <div><b>只读分析</b><small>不发送媒体或凭据，不自动处置；LLM 失败时生成规则报告。</small></div>
          </div>
          <div class="agent-empty-actions">
            <el-button v-if="auth.isRoot" text :icon="Setting" @click="$router.push('/settings')">配置 AI 服务</el-button>
            <el-button type="primary" :icon="DocumentChecked" :loading="running" :disabled="!siteId" @click="runReport">生成首份报告</el-button>
          </div>
        </div>
      </section>
    </section>

    <section v-if="activeTab === 'events'" class="agent-tab-panel" role="tabpanel">
      <section class="panel agent-event-panel" data-testid="agent-event-panel" aria-label="业务事件态势摘要">
        <div class="panel-head">
          <div>
            <span>业务事件态势摘要</span>
            <small>业务动作触发</small>
          </div>
          <div class="agent-event-filter">
            <button v-for="option in (['all', 'critical', 'high', 'medium', 'low'] as const)" :key="option" type="button"
              class="agent-filter-chip" :class="{ active: eventSeverityFilter === option }" @click="eventSeverityFilter = option">
              {{ option === 'all' ? '全部' : severityLabel(option) }}
            </button>
          </div>
        </div>
        <div v-if="eventsUnavailable" class="empty-state">当前账号无法读取业务事件摘要。</div>
        <div v-else-if="!agentEvents.length" class="empty-state">
          暂无事件摘要。业务数据变化后会自动刷新。
        </div>
        <div v-else-if="!filteredAgentEvents.length" class="empty-state">当前筛选条件下没有事件摘要。</div>
        <div v-else class="agent-event-list">
          <article v-for="item in visibleAgentEvents" :key="item.id" class="agent-event-item" :class="item.severity">
            <div class="agent-event-head">
              <el-tag size="small" :type="eventSeverityType(item.severity)" effect="plain">{{ severityLabel(item.severity) }}</el-tag>
              <b>{{ item.title }}</b>
              <el-tag size="small" effect="plain">{{ eventTypeLabel(item.eventType) }}</el-tag>
              <small>{{ formatDateTime(item.createdAt) }}</small>
            </div>
            <p class="agent-event-summary">{{ item.summary }}</p>
            <p v-if="item.suggestions?.length" class="agent-event-top-suggestion"><b>首要建议</b>{{ item.suggestions[0] }}</p>
            <div v-if="expandedEventIds.includes(item.id)" class="agent-event-details">
              <div v-if="item.hypotheses?.length" class="agent-event-hypotheses">
                <b>故障假设（需人工核实）</b>
                <div v-for="(hypothesis, index) in item.hypotheses" :key="`${item.id}-h-${index}`">{{ hypothesis }}</div>
              </div>
              <ol v-if="item.suggestions?.length" class="agent-event-suggestions">
                <li v-for="(suggestion, index) in item.suggestions" :key="`${item.id}-s-${index}`">{{ suggestion }}</li>
              </ol>
              <div v-if="item.citations?.length" class="agent-fact-ids">
                <code v-for="(citation, index) in item.citations" :key="`${item.id}-c-${index}`">{{ citation.factId || citation.label }}</code>
              </div>
            </div>
            <button v-if="(item.suggestions?.length || 0) + (item.hypotheses?.length || 0) > 1" type="button" class="agent-event-toggle" @click="toggleEventDetails(item.id)">
              {{ expandedEventIds.includes(item.id) ? '收起建议与假设' : `查看全部建议与假设（${(item.suggestions?.length || 0) + (item.hypotheses?.length || 0)}）` }}
            </button>
          </article>
          <button v-if="filteredAgentEvents.length > 5" type="button" class="agent-more-button" @click="showAllEvents = !showAllEvents">
            {{ showAllEvents ? '收起事件摘要' : `显示更多事件（共 ${filteredAgentEvents.length} 条）` }}
          </button>
        </div>
      </section>
    </section>

    <section v-if="canChat && activeTab === 'chat'" class="agent-tab-panel" role="tabpanel">
      <section class="panel agent-chat-panel" data-testid="agent-chat-panel" aria-label="自然语言态势问询">
        <div class="panel-head agent-chat-head">
          <div><span>自然语言问询</span></div>
        </div>
        <div v-if="chatEntries.length" class="agent-chat-history" data-testid="agent-chat-history">
          <article v-for="entry in chatEntries" :key="entry.id" class="agent-chat-turn" data-testid="agent-chat-turn">
            <div class="agent-chat-question" data-testid="agent-chat-question">{{ entry.question }}</div>
            <div v-if="entry.answer" class="agent-chat-response">
              <div class="agent-chat-meta">
                <el-tag size="small" :type="entry.answer.generatedBy === 'llm' ? 'success' : 'warning'" effect="plain" data-testid="agent-chat-mode">
                  {{ entry.answer.generatedBy === 'llm' ? 'AI 自然回答' : entry.answer.degradation ? 'AI 降级 · 规则摘要' : '规则摘要' }}
                </el-tag>
                <code data-testid="agent-chat-snapshot" :data-snapshot-id="entry.answer.snapshotId">{{ entry.answer.snapshotId }}</code>
              </div>
              <p class="agent-chat-answer" data-testid="agent-chat-answer">{{ entry.answer.answer }}</p>
              <el-alert v-if="entry.answer.degradation" type="warning" show-icon :closable="false" data-testid="agent-chat-degradation"
                title="AI 自然回答已降级为规则摘要" :description="`${entry.answer.degradation.message}（错误码：${entry.answer.degradation.code}）`" />
              <el-alert v-if="!entry.answer.coverage.complete" type="warning" show-icon :closable="false" title="本次快照覆盖不完整"
                :description="coverageDescription(entry.answer.coverage)" />
              <div class="agent-chat-citations" data-testid="agent-chat-citations">
                <el-tag v-for="citation in entry.answer.citations" :key="citation.factId" size="small" effect="plain">
                  {{ citation.label }} · {{ citation.factId }}
                </el-tag>
                <small v-if="!entry.answer.citations.length">本次回答没有事实引用</small>
              </div>
            </div>
            <el-alert v-else type="error" show-icon :closable="false" title="问询未完成" :description="`${entry.error}。请确认网络、登录状态和场所权限后重试${auth.isRoot ? '；如为 AI 服务问题，请到“系统设置”检查 Provider 配置。' : '。'}`" />
          </article>
        </div>
        <div v-if="chatting" class="agent-chat-pending" data-testid="agent-chat-pending">
          <span class="agent-chat-question">{{ chatPendingQuestion }}</span>
          <span>正在分析…</span>
        </div>
        <div class="agent-chat-compose">
          <div class="agent-chat-input-row">
            <el-input v-model="chatQuestion" data-testid="agent-chat-input" maxlength="500" show-word-limit :disabled="chatting || !siteId"
              placeholder="输入问题" @keyup.enter.exact="askAgent()" />
            <el-button type="primary" :loading="chatting" :disabled="!siteId || !chatQuestion.trim()" data-testid="agent-chat-submit" @click="askAgent()">发送</el-button>
          </div>
        </div>
      </section>
    </section>

    <section v-if="activeTab === 'history'" class="agent-tab-panel" role="tabpanel">
      <section class="panel agent-history-panel">
        <div class="panel-head">
          <div><span>最近报告</span><small>{{ selectedSiteName }}</small></div>
          <el-tag effect="plain">{{ reports.length }}</el-tag>
        </div>
        <div v-if="reports.length" class="agent-history-list">
          <button v-for="item in reports" :key="item.id" type="button" class="agent-history-item" :class="{ active: item.id === report?.id }" @click="selectReport(item)">
            <i class="agent-history-risk" :class="riskDotClass(item.riskLevel)" />
            <div>
              <div class="agent-history-title"><b>{{ riskLabel(item.riskLevel) }}</b><span>{{ item.generatedBy === 'llm' ? 'AI' : '规则' }}</span></div>
              <p>{{ item.summary }}</p>
              <small>{{ formatDateTime(item.publishedAt) }}</small>
            </div>
          </button>
        </div>
        <div v-else-if="reportListUnavailable" class="agent-history-empty"><el-icon><Lock /></el-icon><span>当前账号没有报告列表权限</span></div>
        <div v-else class="agent-history-empty"><el-icon><Timer /></el-icon><span>生成报告后会在这里保留最近记录</span></div>
      </section>
    </section>
  </div>
</template>

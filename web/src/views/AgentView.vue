<script setup lang="ts">
import { computed, onBeforeUnmount, onMounted, ref, watch } from 'vue'
import { ElMessage } from 'element-plus'
import { Connection, DataAnalysis, DocumentChecked, Lock, Refresh, Setting, Timer } from '@element-plus/icons-vue'
import { api, errorMessage } from '../api/client'
import { formatDateTime } from '../utils/format'
import type { AgentDialogue, AgentEventBrief, AgentProviderConfig, AgentReport, AgentReportListItem } from '../api/types'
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

function newIdempotencyKey() {
  if (typeof crypto !== 'undefined' && typeof crypto.randomUUID === 'function') {
    return `report:${crypto.randomUUID()}`
  }
  return `report:${Date.now()}:${Math.random().toString(36).slice(2, 14)}`
}

const canListReports = computed(() => auth.can('agent.report.view'))
const canChat = computed(() => auth.can('agent.view') && auth.can('agent.chat.use'))
const providerReady = computed(() => Boolean(provider.value?.configured && provider.value.enabled && provider.value.hasApiKey))
const exampleQuestions = [
  '请概述当前安全态势，并说明发生了什么。',
  '化工厂各区域的气体、温度和压力监测有什么异常？',
  '有哪些规则触发或险情需要人工核对？',
  '设备、媒体和证据链路是否正常？',
  '最近 24 小时遥测数据覆盖情况如何？',
]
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
  return '系统仍会生成确定性的规则报告，不会中断分析'
})
const coverageText = computed(() => {
  if (!report.value?.coverage) return '尚无快照数据'
  return report.value.coverage.complete ? '全部来源已覆盖' : `缺少 ${missingSources.value.length || 1} 类来源`
})
const coverageDetail = computed(() => {
  if (!report.value?.coverage) return '生成报告后显示数据来源完整性'
  return report.value.coverage.complete ? '险情、接入数据源、遥测、设备、媒体与运维快照均已采集' : `未覆盖：${missingSources.value.join('、') || '未说明'}`
})
const latestPublishedAt = computed(() => latestReport.value?.publishedAt || '')
const latestReportMode = computed(() => latestReport.value?.generatedBy === 'llm' ? 'AI 增强报告' : latestReport.value ? '规则降级报告' : '暂无报告')
const riskText = computed(
  () => riskLabel(report.value?.riskLevel),
)
const riskTagType = computed(() => riskTagTypeFor(report.value?.riskLevel))
const coverage = computed(() => report.value?.coverage)
const missingSources = computed(() => coverage.value?.missingSources || [])

function riskLabel(level?: string) {
  return ({ critical: '紧急', high: '高风险', medium: '需关注', low: '总体平稳' } as Record<string, string>)[level || ''] || '待生成'
}

function riskTagTypeFor(level?: string) {
  if (level === 'critical' || level === 'high') return 'danger'
  if (level === 'medium') return 'warning'
  return 'success'
}

function riskDotClass(level?: string) {
  return level === 'critical' || level === 'high' ? 'danger' : level === 'medium' ? 'warning' : 'success'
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
    if (data.report?.id !== report.value?.id) reportDegradation.value = null
    report.value = data.report
  } catch (error) {
    report.value = null
    reportDegradation.value = null
    if (notify) ElMessage.error(errorMessage(error))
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
    await Promise.allSettled([loadReport(), loadReports(), loadAgentEvents(), loadProvider()])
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
    TOPOLOGY_CHANGED: '拓扑变更', SCENARIO_CHANGED: '场景变更',
    DEVICE_NETWORK_IMPORTED: '设备网络导入', AGENT_REPORT_READY: '态势报告就绪',
  }
  return labels[value] || value
}

function eventSeverityType(value: string) {
  if (value === 'critical' || value === 'high') return 'danger'
  if (value === 'medium') return 'warning'
  return 'success'
}

watch(siteId, () => {
  report.value = null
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
    }
  }, 20_000)
})
onBeforeUnmount(() => {
  window.removeEventListener('fg:event', onAgentEvent)
  if (refreshTimer !== undefined) window.clearInterval(refreshTimer)
})
</script>

<template>
  <div class="agent-report-page" v-loading="loading">
    <section class="agent-report-head agent-hero">
      <div class="agent-hero-copy">
        <div class="agent-kicker-row">
          <span class="agent-kicker">固定快照 · 只读分析</span>
          <span class="agent-run-state" :class="{ running }"><i />{{ running ? '正在生成固定快照' : '等待生成' }}</span>
        </div>
        <h2>安全态势报告</h2>
        <p>系统对当前授权范围执行固定快照采集，模型只分析已脱敏事实，并输出带 citation 的报告和自然语言回答。支持基于当前授权快照的自然语言态势问询；每次读取新快照，不保存对话历史，不支持工具调用、任意查询或自动处置。</p>
      </div>
      <div class="agent-report-actions">
        <el-select v-model="siteId" class="agent-site-select" placeholder="选择授权场所" :disabled="running || !auth.siteIds.length">
          <el-option v-for="site in auth.siteIds" :key="site" :label="site" :value="site" />
        </el-select>
        <el-button type="primary" :icon="DocumentChecked" :loading="running" :disabled="!siteId" @click="runReport">
          {{ running ? '正在分析' : '生成态势报告' }}
        </el-button>
        <el-button :icon="Refresh" :disabled="running" @click="loadWorkspace">刷新</el-button>
      </div>
    </section>

    <section class="agent-status-strip" aria-label="安全态势运行状态">
      <article class="agent-status-card" :class="{ ready: providerReady || report?.generatedBy === 'llm' }">
        <el-icon><DataAnalysis /></el-icon>
        <div><span>分析引擎</span><b>{{ providerSummary }}</b><small>{{ providerDetail }}</small></div>
      </article>
      <article class="agent-status-card" :class="{ warning: report && report.coverage && !report.coverage.complete }">
        <el-icon><Connection /></el-icon>
        <div><span>快照覆盖</span><b>{{ coverageText }}</b><small>{{ coverageDetail }}</small></div>
      </article>
      <article class="agent-status-card">
        <el-icon><Lock /></el-icon>
        <div><span>授权范围</span><b>{{ auth.siteIds.length }} 个场所</b><small>当前：{{ siteId || '未选择场所' }}</small></div>
      </article>
      <article class="agent-status-card">
        <el-icon><Timer /></el-icon>
        <div><span>最近报告</span><b>{{ latestReportMode }}</b><small>{{ latestPublishedAt ? formatDateTime(latestPublishedAt) : '尚未生成首份报告' }}</small></div>
      </article>
    </section>

    <div class="agent-workspace">
      <main class="agent-main-column">
        <template v-if="report">
          <section class="agent-summary-card" :class="report.riskLevel">
            <div class="agent-risk-block">
              <span>风险等级</span>
              <el-tag size="large" effect="dark" :type="riskTagType">{{ riskText }}</el-tag>
              <small>{{ report.findings?.length || 0 }} 条发现 · {{ report.citations?.length || 0 }} 条引用</small>
            </div>
            <div class="agent-summary-copy">
              <div class="agent-report-meta">
                <span>{{ report.siteId }}</span>
                <span>{{ generatedByLabel(report.generatedBy) }}</span>
                <span v-if="report.publishedAt">{{ formatDateTime(report.publishedAt) }}</span>
              </div>
              <p>{{ report.summary }}</p>
            </div>
          </section>

          <el-alert
            v-if="coverage && !coverage.complete"
            type="warning"
            show-icon
            :closable="false"
            title="快照覆盖不完整，报告已明确降级"
            :description="`未覆盖来源：${missingSources.join('、') || '未说明'}。缺失数据不会被推断为正常或不存在。`"
          />

          <el-alert
            v-if="reportDegradation && report.generatedBy === 'rules'"
            type="warning"
            show-icon
            :closable="false"
            title="AI 增强报告已降级为规则报告"
            :description="`${reportDegradation.message}（错误码：${reportDegradation.code}）`"
          />

          <section class="agent-report-grid">
            <article class="panel">
              <div class="panel-head">
                <div><span>风险发现</span><small>每条结论都绑定快照事实</small></div>
                <el-tag effect="plain">{{ report.findings?.length || 0 }} 条</el-tag>
              </div>
              <div v-if="!report.findings?.length" class="empty-state">当前快照未形成需要展示的风险发现。</div>
              <div v-for="finding in report.findings" :key="finding.findingId" class="agent-finding">
                <div class="agent-finding-head">
                  <el-tag size="small" :type="finding.severity === 'critical' || finding.severity === 'high' ? 'danger' : 'warning'">
                    {{ severityLabel(finding.severity) }}
                  </el-tag>
                  <b>{{ finding.title }}</b>
                </div>
                <p>{{ finding.detail }}</p>
                <div v-if="finding.factIds?.length" class="agent-fact-ids">
                  <code v-for="factId in finding.factIds" :key="factId">{{ factId }}</code>
                </div>
              </div>
            </article>

            <article class="panel">
              <div class="panel-head">
                <div><span>核对建议</span><small>仅提供人工核对方向</small></div>
                <el-tag effect="plain">{{ report.recommendations?.length || 0 }} 条</el-tag>
              </div>
              <div v-if="!report.recommendations?.length" class="empty-state">当前报告没有额外建议。</div>
              <ol v-else class="agent-recommendations">
                <li v-for="(item, index) in report.recommendations" :key="`${item.text}-${index}`">
                  <span>{{ item.text }}</span>
                  <div v-if="item.factIds?.length" class="agent-fact-ids">
                    <code v-for="factId in item.factIds" :key="factId">{{ factId }}</code>
                  </div>
                </li>
              </ol>
            </article>
          </section>

          <section class="panel agent-evidence-panel">
            <div class="panel-head">
              <div><span>事实引用</span><small>可追溯到本次固定快照</small></div>
              <span class="agent-report-id">{{ report.snapshotId }}</span>
            </div>
            <div v-if="!report.citations?.length" class="empty-state">本次报告没有引用事实。</div>
            <div v-else class="agent-citations">
              <el-tag v-for="citation in report.citations" :key="citation.factId" effect="plain">
                {{ citation.label }} · {{ citation.factId }}
              </el-tag>
            </div>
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
              <span class="agent-kicker">准备就绪</span>
              <h3>生成当前场所的首份态势报告</h3>
              <p>报告会依次读取已授权业务数据、设备清单、媒体状态与主机运维快照，再执行固定提示词分析和 citation 校验。</p>
            </div>
          </div>

          <div class="agent-source-grid">
            <div><b>业务与遥测</b><span>险情、证据、接入数据源与多源遥测摘要</span></div>
            <div><b>设备状态</b><span>设备清单、通道与在线情况</span></div>
            <div><b>媒体状态</b><span>录制、HLS 与媒体模块健康</span></div>
            <div><b>运维状态</b><span>主机指标与八模块运行状态</span></div>
          </div>

          <div class="agent-boundary-row">
            <div class="agent-boundary-copy">
              <el-icon><Lock /></el-icon>
              <div><b>只读、可审计、可降级</b><small>不会发送媒体或凭据，不会执行处置；LLM 失败时自动生成规则报告。</small></div>
            </div>
            <div class="agent-empty-actions">
              <el-button v-if="auth.isRoot" text :icon="Setting" @click="$router.push('/settings')">配置 AI 服务</el-button>
              <el-button type="primary" :icon="DocumentChecked" :loading="running" :disabled="!siteId" @click="runReport">
                生成首份报告
              </el-button>
            </div>
          </div>
        </section>

        <section class="panel agent-event-panel" data-testid="agent-event-panel" aria-label="业务事件态势摘要">
          <div class="panel-head">
            <div>
              <span>业务事件态势摘要</span>
              <small>由业务动作实时触发，而非定时轮询 · 摘要、建议与假设均绑定快照事实</small>
            </div>
            <el-tag effect="plain">{{ agentEvents.length }} 条</el-tag>
          </div>
          <div v-if="eventsUnavailable" class="empty-state">当前账号无法读取业务事件摘要。</div>
          <div v-else-if="!agentEvents.length" class="empty-state">
            暂无事件摘要。当数据源、Ingress、规则、设备、连接器、拓扑或场景发生变化时，Agent 会自动刷新态势并生成事件摘要。
          </div>
          <div v-else class="agent-event-list">
            <article
              v-for="item in agentEvents"
              :key="item.id"
              class="agent-event-item"
              :class="item.severity"
            >
              <div class="agent-event-head">
                <el-tag size="small" :type="eventSeverityType(item.severity)" effect="plain">{{ severityLabel(item.severity) }}</el-tag>
                <b>{{ item.title }}</b>
                <el-tag size="small" effect="plain">{{ eventTypeLabel(item.eventType) }}</el-tag>
                <small>{{ formatDateTime(item.createdAt) }}</small>
              </div>
              <p class="agent-event-summary">{{ item.summary }}</p>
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
            </article>
          </div>
        </section>

        <section v-if="canChat" class="panel agent-chat-panel" data-testid="agent-chat-panel" aria-label="自然语言态势问询">
          <div class="panel-head agent-chat-head">
            <div>
              <span>自然语言态势问询</span>
              <small>每次提交重新采集当前授权快照</small>
            </div>
            <el-tag effect="plain">AI 语义回答 · 无对话历史</el-tag>
          </div>
          <div class="agent-chat-boundary">
            <el-icon><Lock /></el-icon>
            <p>基于当前授权快照回答态势、险情、设备、媒体、证据和多源遥测问题，描述发生了什么以及需要人工核对的方向。问题、回答和快照均不落库；刷新页面即清除本地显示。</p>
          </div>
          <div v-if="chatEntries.length" class="agent-chat-history" data-testid="agent-chat-history">
            <article v-for="entry in chatEntries" :key="entry.id" class="agent-chat-turn" data-testid="agent-chat-turn">
              <div class="agent-chat-question" data-testid="agent-chat-question">{{ entry.question }}</div>
              <div v-if="entry.answer" class="agent-chat-response">
                <div class="agent-chat-meta">
                  <el-tag size="small" :type="entry.answer.generatedBy === 'llm' ? 'success' : 'warning'" effect="plain" data-testid="agent-chat-mode">
                    {{ entry.answer.generatedBy === 'llm' ? 'AI 自然回答' : '规则降级摘要' }}
                  </el-tag>
                  <span>{{ entry.answer.generatedBy === 'llm' ? 'AI 基于本次快照生成' : '规则引擎生成本次摘要' }}</span>
                  <code data-testid="agent-chat-snapshot" :data-snapshot-id="entry.answer.snapshotId">{{ entry.answer.snapshotId }}</code>
                </div>
                <p class="agent-chat-answer" data-testid="agent-chat-answer">{{ entry.answer.answer }}</p>
                <el-alert
                  v-if="entry.answer.degradation"
                  type="warning"
                  show-icon
                  :closable="false"
                  data-testid="agent-chat-degradation"
                  title="AI 自然回答已降级为规则摘要"
                  :description="`${entry.answer.degradation.message}（错误码：${entry.answer.degradation.code}）`"
                />
                <el-alert
                  v-if="!entry.answer.coverage.complete"
                  type="warning"
                  show-icon
                  :closable="false"
                  title="本次快照覆盖不完整"
                  :description="`未覆盖来源：${entry.answer.coverage.missingSources.join('、') || '未说明'}。缺失数据不会被推断为正常或不存在。`"
                />
                <div class="agent-chat-citations" data-testid="agent-chat-citations">
                  <span>事实引用</span>
                  <el-tag v-for="citation in entry.answer.citations" :key="citation.factId" size="small" effect="plain">
                    {{ citation.label }} · {{ citation.factId }}
                  </el-tag>
                  <small v-if="!entry.answer.citations.length">本次回答没有事实引用</small>
                </div>
                <p class="agent-chat-disclosure">{{ entry.answer.disclosure }}</p>
              </div>
              <el-alert v-else type="error" show-icon :closable="false" title="问询未完成" :description="entry.error" />
            </article>
          </div>
          <div v-if="chatting" class="agent-chat-pending" data-testid="agent-chat-pending">
            <span class="agent-chat-question">{{ chatPendingQuestion }}</span>
            <span>正在采集新的授权快照并生成自然回答…</span>
          </div>
          <div class="agent-chat-compose">
            <div class="agent-chat-quick">
              <span>示例问题</span>
              <button v-for="question in exampleQuestions" :key="question" type="button" :disabled="chatting || !siteId" @click="askAgent(question)">
                {{ question }}
              </button>
            </div>
            <div class="agent-chat-input-row">
              <el-input
                v-model="chatQuestion"
                data-testid="agent-chat-input"
                maxlength="500"
                show-word-limit
                :disabled="chatting || !siteId"
                placeholder="例如：反应釜区气体和压力监测发生了什么？"
                @keyup.enter.exact="askAgent()"
              />
              <el-button type="primary" :loading="chatting" :disabled="!siteId || !chatQuestion.trim()" data-testid="agent-chat-submit" @click="askAgent()">
                提交问询
              </el-button>
            </div>
          </div>
        </section>
      </main>

      <aside class="panel agent-history">
        <div class="panel-head">
          <div><span>最近报告</span><small>{{ siteId || '当前授权范围' }}</small></div>
          <el-tag effect="plain">{{ reports.length }}</el-tag>
        </div>
        <div v-if="reports.length" class="agent-history-list">
          <button
            v-for="item in reports"
            :key="item.id"
            type="button"
            class="agent-history-item"
            :class="{ active: item.id === report?.id }"
            @click="selectReport(item)"
          >
            <i class="agent-history-risk" :class="riskDotClass(item.riskLevel)" />
            <div>
              <div class="agent-history-title"><b>{{ riskLabel(item.riskLevel) }}</b><span>{{ item.generatedBy === 'llm' ? 'AI' : '规则' }}</span></div>
              <p>{{ item.summary }}</p>
              <small>{{ formatDateTime(item.publishedAt) }}</small>
            </div>
          </button>
        </div>
        <div v-else-if="reportListUnavailable" class="agent-history-empty">
          <el-icon><Lock /></el-icon>
          <span>当前账号没有报告列表权限</span>
        </div>
        <div v-else class="agent-history-empty">
          <el-icon><Timer /></el-icon>
          <span>生成报告后会在这里保留最近记录</span>
        </div>
      </aside>
    </div>
  </div>
</template>

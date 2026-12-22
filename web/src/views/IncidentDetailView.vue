<script setup lang="ts">
import { computed, onBeforeUnmount, onMounted, ref } from 'vue'
import { useRoute, useRouter } from 'vue-router'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Download, RefreshLeft, Select, UserFilled, VideoCamera } from '@element-plus/icons-vue'
import { api, errorMessage } from '../api/client'
import { formatDateTime } from '../utils/format'
import { useAuthStore } from '../stores/auth'
import type { Evidence, Incident, IncidentAssist } from '../api/types'

const auth = useAuthStore()
const route = useRoute()
const router = useRouter()
const incident = ref<Incident | null>(null)
const assist = ref<IncidentAssist | null>(null)
const assistUnavailable = ref(false)
const loading = ref(true)
const acting = ref(false)
const showAllSuggestions = ref(false)
const showAllHypotheses = ref(false)
const showAllCitations = ref(false)
let reloadTimer: number | undefined

const evidence = computed<Evidence | undefined>(() => incident.value?.evidence?.[0])
const canDownload = computed(() => Boolean(evidence.value?.status === 'READY' && auth.can('evidence.view') && auth.can('evidence.export')))
const visibleSuggestions = computed(() => {
  const items = assist.value?.suggestions || []
  return showAllSuggestions.value ? items : items.slice(0, 5)
})
const visibleHypotheses = computed(() => {
  const items = assist.value?.hypotheses || []
  return showAllHypotheses.value ? items : items.slice(0, 3)
})
const visibleCitations = computed(() => {
  const items = assist.value?.citations || []
  return showAllCitations.value ? items : items.slice(0, 8)
})

function severityLabel(value: string) {
  return ({ high: '高危', critical: '紧急', medium: '关注', low: '提示' } as Record<string, string>)[value] || value
}
function statusLabel(value: string) {
  return ({ OPEN: '待受理', ACKNOWLEDGED: '已确认', ASSIGNED: '已指派', PROCESSING: '处置中', RESOLVED: '已解决待复核', FALSE_POSITIVE: '误报待确认', CLOSED: '已关闭', REOPENED: '已重开' } as Record<string, string>)[value] || value
}
function actionLabel(value: string) {
  return ({
    CREATE: '创建险情', ACKNOWLEDGE: '受理险情', ASSIGN: '指派负责人', START: '开始处置',
    RESOLVE: '提交处置结果', CLOSE: '复核并关闭', REOPEN: '重新打开', FALSE_POSITIVE: '标记误报',
  } as Record<string, string>)[value] || value
}
function relationLabel(value: string) {
  return ({
    PHYSICAL: '物理连接', PROCESS: '工艺关联', CONTROL: '控制关联', CO_LOCATED: '共址',
    DEPENDENCY: '依赖关系', EVIDENCE: '证据关联', CUSTOM: '自定义关联', SELF: '本险情设备',
  } as Record<string, string>)[value] || value
}
function eventTypeLabel(value: string) {
  return ({
    INCIDENT_CREATED: '险情创建', INCIDENT_UPDATED: '险情更新', INCIDENT_CLOSED: '险情关闭',
    RISK_TRIGGER_CREATED: '规则触发', RISK_TRIGGER_CLEARED: '规则触发恢复',
    SOURCE_HEALTH_CHANGED: '数据源健康变化', CONNECTOR_HEALTH_CHANGED: '连接器健康变化',
  } as Record<string, string>)[value] || value
}
function assistSourceLabel(source: string) {
  return ({ agent_event_brief: '业务事件摘要', agent_report: '固定快照报告', rules: '规则摘要' } as Record<string, string>)[source] || source
}
function assistGeneratedByLabel(value: string) {
  return value === 'llm' ? 'AI 增强' : '规则引擎'
}

async function loadAssist(quiet = false) {
  try {
    const next = await api<IncidentAssist>(`/api/incidents/${route.params.id}/assist`)
    if (assist.value?.incidentId !== next.incidentId) {
      showAllSuggestions.value = false
      showAllHypotheses.value = false
      showAllCitations.value = false
    }
    assist.value = next
    assistUnavailable.value = false
  } catch {
    if (!quiet) {
      assist.value = null
      assistUnavailable.value = true
    }
  }
}

async function load(quiet = false) {
  if (!quiet) loading.value = true
  try {
    incident.value = await api<Incident>(`/api/incidents/${route.params.id}`)
    await loadAssist(quiet)
  } catch (error) {
    if (!quiet) ElMessage.error(errorMessage(error))
  } finally {
    loading.value = false
  }
}

function scheduleReload() {
  window.clearTimeout(reloadTimer)
  reloadTimer = window.setTimeout(() => { void load(true) }, 600)
}

async function act(action: string) {
  let result = ''
  let note = ''
  if (action === 'resolve') {
    const response = await ElMessageBox.prompt('请输入处置结果与现场核查结论', '提交处置结果', {
      inputType: 'textarea', inputValidator: (value) => Boolean(value?.trim()) || '处置结果不能为空',
      confirmButtonText: '提交结果', cancelButtonText: '取消',
    })
    result = (response as { value: string }).value
  } else if (action === 'reopen' || action === 'close' || action === 'assign' || action === 'acknowledge') {
    const titles: Record<string, string> = {
      reopen: '重新打开险情', close: '复核并关闭险情', assign: '指派负责人', acknowledge: '受理险情',
    }
    const prompts: Record<string, string> = {
      reopen: '请填写重新打开原因', close: '请填写复核结论', assign: '请输入负责人或班组说明', acknowledge: '请填写受理说明（可选）',
    }
    const response = await ElMessageBox.prompt(prompts[action], titles[action], {
      inputType: 'textarea', inputValidator: (value) => action === 'acknowledge' || Boolean(value?.trim()) || '请填写说明',
      confirmButtonText: '确认', cancelButtonText: '取消',
    })
    note = (response as { value: string }).value
  }
  acting.value = true
  try {
    await api(`/api/incidents/${route.params.id}/actions`, {
      method: 'post',
      data: { action, note, result, expectedVersion: incident.value?.version },
    })
    ElMessage.success('险情状态已更新')
    await load()
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    acting.value = false
  }
}

function downloadEvidence() {
  if (!incident.value || !evidence.value) return
  window.open(`/api/incidents/${incident.value.id}/evidence/${evidence.value.id}/download`, '_blank')
}

onMounted(() => {
  void load()
  window.addEventListener('fg:event', scheduleReload)
})
onBeforeUnmount(() => {
  window.removeEventListener('fg:event', scheduleReload)
  window.clearTimeout(reloadTimer)
})
</script>

<template>
  <div v-loading="loading" class="page-stack incident-workbench">
    <button class="back-link" type="button" @click="router.back()"><el-icon><RefreshLeft /></el-icon> 返回险情列表</button>

    <template v-if="incident">
      <section class="incident-hero incident-hero-v2">
        <div class="incident-hero-main">
          <span class="record-id">{{ incident.incidentNo }}</span>
          <h2>{{ incident.title }}</h2>
          <p>{{ incident.siteName }} · {{ incident.channelName }} · 发生于 {{ formatDateTime(incident.occurredAt) }}</p>
          <p v-if="incident.description" class="incident-hero-desc">{{ incident.description }}</p>
        </div>
        <div class="incident-hero-side">
          <div class="incident-tags">
            <el-tag effect="dark" :type="['high','critical'].includes(incident.severity) ? 'danger' : 'warning'">{{ severityLabel(incident.severity) }}</el-tag>
            <el-tag effect="plain">{{ statusLabel(incident.status) }}</el-tag>
            <el-tag effect="plain">v{{ incident.version }}</el-tag>
          </div>
          <div class="incident-hero-meta">
            <span>负责人 <b>{{ incident.assigneeUserId || '未指派' }}</b></span>
            <span>处置时限 <b>{{ incident.dueAt ? formatDateTime(incident.dueAt) : '—' }}</b></span>
          </div>
        </div>
      </section>

      <div class="incident-workbench-grid">
        <main class="incident-main">
          <section class="panel incident-assist-panel">
            <div class="panel-head">
              <div>
                <span>AI 事件摘要与处置意见</span>
                <small>固定快照摘要 + 业务事件摘要 + 规则建议 · 不会自动执行</small>
              </div>
              <div class="incident-assist-badges" v-if="assist">
                <el-tag effect="plain">{{ assistSourceLabel(assist.summary.source) }}</el-tag>
                <el-tag :type="assist.summary.generatedBy === 'llm' ? 'success' : 'warning'" effect="plain">{{ assistGeneratedByLabel(assist.summary.generatedBy) }}</el-tag>
              </div>
            </div>
            <div v-if="assist" class="incident-assist-body">
              <p class="incident-assist-summary">{{ assist.summary.text }}</p>
              <p class="incident-assist-disclosure">{{ assist.disclosure }}</p>
              <div class="incident-assist-columns">
                <div>
                  <div class="incident-assist-subhead"><b>处置建议</b><span>{{ assist.suggestions.length }} 条</span></div>
                  <ol class="incident-suggestion-list">
                    <li v-for="(item, index) in visibleSuggestions" :key="`${item.text}-${index}`">
                      <el-tag size="small" :type="item.source === 'agent' ? 'success' : 'info'" effect="plain">{{ item.source === 'agent' ? 'AI 摘要' : '规则' }}</el-tag>
                      <span>{{ item.text }}</span>
                    </li>
                  </ol>
                  <button v-if="assist.suggestions.length > 5" type="button" class="incident-assist-more" @click="showAllSuggestions = !showAllSuggestions">
                    {{ showAllSuggestions ? '收起处置建议' : `展开全部 ${assist.suggestions.length} 条建议` }}
                  </button>
                </div>
                <div v-if="assist.hypotheses.length">
                  <div class="incident-assist-subhead"><b>故障假设（需人工核实）</b><span>{{ assist.hypotheses.length }} 条</span></div>
                  <div class="incident-hypothesis-list">
                    <p v-for="(item, index) in visibleHypotheses" :key="`${item.text}-${index}`">{{ item.text }}</p>
                  </div>
                  <button v-if="assist.hypotheses.length > 3" type="button" class="incident-assist-more" @click="showAllHypotheses = !showAllHypotheses">
                    {{ showAllHypotheses ? '收起故障假设' : `展开全部 ${assist.hypotheses.length} 条假设` }}
                  </button>
                </div>
              </div>
              <div v-if="assist.citations.length" class="incident-assist-citations">
                <span>事实引用</span>
                <el-tag v-for="citation in visibleCitations" :key="citation.factId" size="small" effect="plain">
                  {{ citation.label }} · {{ citation.factId }}
                </el-tag>
                <button v-if="assist.citations.length > 8" type="button" class="incident-assist-more" @click="showAllCitations = !showAllCitations">
                  {{ showAllCitations ? '收起事实引用' : `展开全部 ${assist.citations.length} 条引用` }}
                </button>
              </div>
            </div>
            <div v-else class="empty-state">{{ assistUnavailable ? '当前账号无法读取 AI 摘要与处置建议。' : '正在汇总事件摘要与处置建议…' }}</div>
          </section>

          <section class="panel">
            <div class="panel-head">
              <div><span>证据与媒体</span><small>由 fg-media 独占生成与读取</small></div>
              <el-tag v-if="evidence" :type="evidence.status === 'READY' ? 'success' : 'warning'" effect="plain">{{ evidence.status === 'READY' ? '证据就绪' : evidence.status }}</el-tag>
            </div>
            <template v-if="evidence">
              <div class="incident-evidence-grid">
                <div class="evidence-state">
                  <div class="evidence-icon"><el-icon><Download /></el-icon></div>
                  <div><b>{{ evidence.status === 'READY' ? 'MP4 证据可下载' : evidence.status }}</b><small>{{ evidence.fileSize ? `${(evidence.fileSize / 1024 / 1024).toFixed(2)} MB` : '等待媒体处理' }}</small></div>
                </div>
                <div class="meta-line"><span>覆盖比例</span><b>{{ Math.round(evidence.coverageRatio * 100) }}%</b></div>
                <div class="meta-line"><span>时长</span><b>{{ (evidence.durationMs / 1000).toFixed(1) }} 秒</b></div>
              </div>
              <div class="hash-block" v-if="evidence.sha256"><span>SHA-256</span><code>{{ evidence.sha256 }}</code></div>
              <div class="incident-evidence-actions">
                <el-button type="primary" :disabled="!canDownload" :icon="Download" @click="downloadEvidence">下载 MP4 证据</el-button>
                <el-button v-if="auth.can('media.preview.view')" :icon="VideoCamera" @click="router.push('/preview')">打开实时预览</el-button>
              </div>
              <small v-if="evidence.status === 'FAILED'" class="danger-text">证据生成失败不阻断险情处置。</small>
            </template>
            <div v-else class="empty-state">尚未创建证据任务</div>
          </section>

          <section class="panel">
            <div class="panel-head">
              <div><span>处置时间线</span><small>不可变业务记录</small></div>
              <el-tag effect="plain">{{ incident.actions?.length || 0 }} 条</el-tag>
            </div>
            <el-timeline v-if="incident.actions?.length">
              <el-timeline-item v-for="action in incident.actions" :key="String(action.createdAt)" :timestamp="formatDateTime(String(action.createdAt))">
                <div class="incident-timeline-row">
                  <b>{{ actionLabel(String(action.actionType)) }}</b>
                  <span>{{ String(action.actorUserId || '系统') }}</span>
                </div>
                <div class="muted">{{ String(action.note || action.result || '') }}</div>
              </el-timeline-item>
            </el-timeline>
            <div v-else class="empty-state">暂无动作记录</div>
          </section>
        </main>

        <aside class="incident-side">
          <section class="panel incident-action-panel">
            <div class="panel-head"><div><span>处置操作</span><small>按逐条权限显示</small></div></div>
            <div class="incident-action-current">
              <span>当前状态</span>
              <b>{{ statusLabel(incident.status) }}</b>
            </div>
            <div class="action-stack">
              <el-button v-if="['OPEN','REOPENED'].includes(incident.status) && auth.can('incident.handle')" type="primary" :icon="Select" :loading="acting" @click="act('acknowledge')">受理险情</el-button>
              <el-button v-if="['OPEN','ACKNOWLEDGED','REOPENED'].includes(incident.status) && auth.can('incident.assign')" :icon="UserFilled" @click="act('assign')">指派负责人</el-button>
              <el-button v-if="['ACKNOWLEDGED','ASSIGNED','REOPENED'].includes(incident.status) && auth.can('incident.handle')" type="primary" plain :loading="acting" @click="act('start')">开始处置</el-button>
              <el-button v-if="incident.status === 'PROCESSING' && auth.can('incident.handle')" type="success" :loading="acting" @click="act('resolve')">提交处置结果</el-button>
              <el-button v-if="incident.status === 'RESOLVED' && auth.can('incident.close')" type="success" :loading="acting" @click="act('close')">复核并关闭</el-button>
              <el-button v-if="['CLOSED','FALSE_POSITIVE'].includes(incident.status) && auth.can('incident.reopen')" type="warning" :loading="acting" @click="act('reopen')">重新打开</el-button>
              <div v-if="!auth.can('incident.handle') && !auth.can('incident.assign')" class="empty-state compact">当前账号仅有查看权限</div>
            </div>
            <p class="incident-action-note">处置动作会写入不可变时间线并广播实时事件；AI 不会自动执行任何处置。</p>
          </section>

          <section v-if="assist && assist.relatedNodes.length" class="panel">
            <div class="panel-head"><div><span>关联拓扑节点</span><small>来自设备网络</small></div><el-tag effect="plain">{{ assist.relatedNodes.length }}</el-tag></div>
            <div class="incident-related-list">
              <div v-for="node in assist.relatedNodes" :key="node.id" class="incident-related-row">
                <i class="topology-dot" :class="node.status" />
                <div><b>{{ node.displayName }}</b><small>{{ relationLabel(node.relation) }} · {{ node.status }}</small></div>
              </div>
            </div>
          </section>

          <section v-if="assist && assist.relatedScenarios.length" class="panel">
            <div class="panel-head"><div><span>所属场景闭包</span><small>关联影响范围</small></div></div>
            <div class="incident-related-list">
              <div v-for="scenario in assist.relatedScenarios" :key="scenario.id" class="incident-related-row">
                <i class="topology-scenario-swatch" :style="{ background: scenario.color }" />
                <div><b>{{ scenario.name }}</b><small>{{ scenario.remark || '无备注' }}</small></div>
              </div>
            </div>
          </section>

          <section v-if="assist && assist.relatedEvents.length" class="panel">
            <div class="panel-head"><div><span>关联业务事件</span><small>触发与处置记录</small></div><el-tag effect="plain">{{ assist.relatedEvents.length }}</el-tag></div>
            <div class="incident-related-list">
              <div v-for="event in assist.relatedEvents" :key="event.seq" class="incident-related-row">
                <div><b>{{ eventTypeLabel(event.eventType) }}</b><small>{{ formatDateTime(event.createdAt) }} · {{ event.reason || event.eventType }}</small></div>
              </div>
            </div>
          </section>
        </aside>
      </div>
    </template>
  </div>
</template>

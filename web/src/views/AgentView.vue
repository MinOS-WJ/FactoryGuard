<script setup lang="ts">
import { computed, onBeforeUnmount, onMounted, ref } from 'vue'
import { ElMessage } from 'element-plus'
import { DocumentChecked, Refresh } from '@element-plus/icons-vue'
import { api, errorMessage } from '../api/client'
import { formatDateTime } from '../utils/format'
import type { AgentReport } from '../api/types'
import { useAuthStore } from '../stores/auth'

interface RunResponse {
  runId: string
  reportId: string
  mode: 'llm' | 'rules'
  report?: AgentReport
}

const auth = useAuthStore()
const report = ref<AgentReport | null>(null)
const siteId = ref(auth.siteIds[0] || '')
const loading = ref(true)
const running = ref(false)

const riskText = computed(
  () => ({ critical: '紧急', high: '高风险', medium: '需关注', low: '总体平稳' } as Record<string, string>)[report.value?.riskLevel || ''] || '待生成',
)
const riskTagType = computed(() => {
  if (report.value?.riskLevel === 'critical' || report.value?.riskLevel === 'high') return 'danger'
  if (report.value?.riskLevel === 'medium') return 'warning'
  return 'success'
})
const coverage = computed(() => report.value?.coverage)
const missingSources = computed(() => coverage.value?.missingSources || [])

async function loadLatest() {
  loading.value = true
  try {
    const data = await api<AgentReport | { report: null; message?: string }>('/api/agent/situation')
    report.value = 'id' in data ? data : null
  } catch (error) {
    ElMessage.error(errorMessage(error))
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
      timeout: 120_000,
    })
    report.value = result.report || (await api<AgentReport>(`/api/agent/reports/${result.reportId}`))
    ElMessage.success(result.mode === 'llm' ? '态势报告已生成' : '态势报告已按规则生成')
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    running.value = false
  }
}

function generatedByLabel(value?: string) {
  return value === 'llm' ? 'LLM 固定快照分析' : '规则降级报告'
}

function severityLabel(value: string) {
  return ({ critical: '紧急', high: '高危', medium: '关注', low: '提示' } as Record<string, string>)[value] || value
}

function onAgentEvent() {
  loadLatest()
}

onMounted(() => {
  loadLatest()
  window.addEventListener('fg:event', onAgentEvent)
})
onBeforeUnmount(() => window.removeEventListener('fg:event', onAgentEvent))
</script>

<template>
  <div class="agent-report-page" v-loading="loading">
    <section class="agent-report-head">
      <div>
        <span class="agent-kicker">固定快照 · 只读分析</span>
        <h2>安全态势报告</h2>
        <p>系统一次性生成授权范围内的脱敏快照，模型只分析快照事实，不接收自由对话，也不能追加查询或执行处置。</p>
      </div>
      <div class="agent-report-actions">
        <el-select v-model="siteId" class="agent-site-select" placeholder="选择授权场所" :disabled="running">
          <el-option v-for="site in auth.siteIds" :key="site" :label="site" :value="site" />
        </el-select>
        <el-button type="primary" :icon="DocumentChecked" :loading="running" :disabled="!siteId" @click="runReport">
          生成态势报告
        </el-button>
        <el-button :icon="Refresh" :disabled="running" @click="loadLatest">刷新</el-button>
      </div>
    </section>

    <template v-if="report">
      <section class="agent-summary-card" :class="report.riskLevel">
        <div class="agent-risk-block">
          <span>风险等级</span>
          <el-tag size="large" effect="dark" :type="riskTagType">{{ riskText }}</el-tag>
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
        title="快照覆盖不完整"
        :description="`未覆盖来源：${missingSources.join('、') || '未说明'}。报告不会把缺失数据推断为正常或不存在。`"
      />

      <section class="agent-report-grid">
        <article class="panel">
          <div class="panel-head">
            <div><span>发现</span><small>每条结论都绑定快照事实</small></div>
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
            <div><span>建议</span><small>仅提供人工核对方向</small></div>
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

      <section class="panel">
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
      </section>
    </template>

    <section v-else class="agent-empty panel">
      <el-icon><DocumentChecked /></el-icon>
      <h3>尚未生成态势报告</h3>
      <p>选择已授权场所后生成固定快照报告。系统不会接受自由文本、历史对话或工具调用。</p>
      <el-button type="primary" :icon="DocumentChecked" :loading="running" :disabled="!siteId" @click="runReport">
        生成首份报告
      </el-button>
    </section>
  </div>
</template>

<script setup lang="ts">
import { computed, onBeforeUnmount, onMounted, reactive, ref } from 'vue'
import { ElMessage } from 'element-plus'
import { DataAnalysis, Document, WarningFilled } from '@element-plus/icons-vue'
import { api, errorMessage } from '../api/client'
import type { AgentReport } from '../api/types'
import { useAuthStore } from '../stores/auth'

const auth = useAuthStore()
const situation = ref<AgentReport | null>(null)
const provider = reactive({ providerMode: 'responses', baseUrl: '', model: '', apiKey: '', timeoutSeconds: 45, maxOutputTokens: 1200, enabled: false, hasApiKey: false, configured: false })
const reports = ref<AgentReport[]>([])
const findings = ref<Array<Record<string, unknown>>>([])
const loading = ref(true)

const riskText = computed(() => ({ high: '高风险', medium: '需关注', low: '总体平稳' } as Record<string, string>)[situation.value?.riskLevel || ''] || '待分析')

async function load() {
  loading.value = true
  try {
    const [situationData, reportData, findingData] = await Promise.all([
      api<AgentReport | { report: null }>('/api/agent/situation'),
      api<{ reports: AgentReport[] }>('/api/agent/reports'),
      api<{ findings: Array<Record<string, unknown>> }>('/api/agent/findings'),
    ])
    situation.value = 'id' in situationData ? situationData : null
    reports.value = reportData.reports
    findings.value = findingData.findings
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    loading.value = false
  }
}

async function loadProvider() {
  if (!auth.can('agent.provider.manage')) return
  const data = await api<Record<string, unknown>>('/api/agent/provider')
  Object.assign(provider, data, { apiKey: '' })
}

async function saveProvider() {
  try {
    await api('/api/agent/provider', { method: 'put', data: { ...provider, apiKey: provider.apiKey || undefined } })
    ElMessage.success('LLM Provider 配置已加密保存')
    await loadProvider()
  } catch (error) {
    ElMessage.error(errorMessage(error))
  }
}

async function testProvider() {
  try {
    const result = await api<{ ok: boolean; preview: string }>('/api/agent/provider/test', { method: 'post' })
    ElMessage.success(`连通性通过：${result.preview.slice(0, 40)}`)
  } catch (error) {
    ElMessage.error(errorMessage(error))
  }
}

onMounted(() => {
  loadProvider().catch(() => undefined)
  load()
  window.addEventListener('fg:event', load)
})
onBeforeUnmount(() => window.removeEventListener('fg:event', load))
</script>

<template>
  <div v-loading="loading" class="page-stack">
    <section class="agent-hero" :class="situation?.riskLevel || 'low'">
      <div class="agent-symbol"><el-icon><DataAnalysis /></el-icon></div>
      <div class="agent-copy">
        <div class="eyebrow">READ-ONLY SECURITY AGENT</div>
        <h2>{{ riskText }}</h2>
        <p>{{ situation?.summary?.split('\n')[0] || 'Agent 正在建立首份只读态势摘要。' }}</p>
      </div>
      <div class="agent-scope"><span>分析范围</span><b>{{ situation?.siteId || '授权场所' }}</b><small>不提供业务写工具</small></div>
    </section>

    <section class="split-grid agent-grid">
      <article class="panel">
        <div class="panel-head"><div><span>态势摘要</span><small>带数据时间与引用</small></div></div>
        <pre v-if="situation" class="summary-text">{{ situation.summary }}</pre>
        <div v-else class="empty-state">Agent 尚未生成报告</div>
        <div v-if="situation?.citations?.length" class="citation-list">
          <span>引用</span>
          <el-tag v-for="citation in situation.citations" :key="citation.type + citation.targetId" size="small" effect="plain">{{ citation.label }}</el-tag>
        </div>
      </article>
      <article class="panel">
        <div class="panel-head"><div><span>风险发现</span><small>规则与事实驱动</small></div></div>
        <div v-for="finding in findings.slice(0, 6)" :key="String(finding.id)" class="finding-row">
          <el-icon><WarningFilled /></el-icon>
          <div><b>{{ String(finding.title) }}</b><small>{{ String(finding.detail) }}</small></div>
          <el-tag size="small" type="danger" effect="dark">{{ Math.round(Number(finding.confidence || 0) * 100) }}%</el-tag>
        </div>
        <div v-if="!findings.length" class="empty-state">当前没有新增风险发现</div>
      </article>
    </section>

    <section v-if="auth.can('agent.provider.manage')" class="panel provider-panel">
      <div class="panel-head"><div><span>LLM Provider</span><small>密钥由 fg-data 使用 DPAPI 加密保存</small></div></div>
      <div class="provider-form">
        <el-select v-model="provider.providerMode" style="width: 190px"><el-option label="Responses API" value="responses" /><el-option label="Chat Completions" value="chat_completions" /></el-select>
        <el-input v-model="provider.baseUrl" placeholder="Base URL（需在允许列表）" />
        <el-input v-model="provider.model" placeholder="模型名称" />
        <el-input v-model="provider.apiKey" type="password" show-password :placeholder="provider.hasApiKey ? '已保存密钥，留空不修改' : 'API Key'" />
        <el-switch v-model="provider.enabled" active-text="启用增强" />
        <el-button type="primary" @click="saveProvider">保存</el-button>
        <el-button :disabled="!provider.configured || !provider.enabled" @click="testProvider">测试连接</el-button>
      </div>
    </section>
    <section class="panel">
      <div class="panel-head"><div><span>态势报告</span><small>自动巡检历史</small></div></div>
      <div v-for="report in reports.slice(0, 10)" :key="report.id" class="report-row">
        <el-icon><Document /></el-icon>
        <div><b>{{ report.reportType }}</b><small>{{ new Date(report.publishedAt).toLocaleString() }}</small></div>
        <el-tag size="small" :type="report.riskLevel === 'high' ? 'danger' : report.riskLevel === 'medium' ? 'warning' : 'success'">{{ report.riskLevel }}</el-tag>
      </div>
      <div v-if="!reports.length" class="empty-state">暂无报告</div>
    </section>
  </div>
</template>



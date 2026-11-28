<script setup lang="ts">
import { computed, nextTick, onBeforeUnmount, onMounted, ref, watch } from 'vue'
import { ElMessage } from 'element-plus'
import { ChatDotRound, Delete, Promotion, Refresh, WarningFilled } from '@element-plus/icons-vue'
import { api, errorMessage } from '../api/client'
import MarkdownContent from '../components/MarkdownContent.vue'
import type { AgentReport } from '../api/types'
import { useAuthStore } from '../stores/auth'

interface Citation { type: string; targetId: string; label: string }
interface ChatMessage {
  id: string
  role: 'user' | 'assistant'
  text: string
  citations?: Citation[]
  mode?: string
  error?: boolean
  createdAt: string
}

interface QueryResponse {
  text: string
  citations: Citation[]
  riskLevel: string
  mode: string
  generatedAt: string
}

const auth = useAuthStore()
const situation = ref<AgentReport | null>(null)
const reports = ref<AgentReport[]>([])
const findings = ref<Array<Record<string, unknown>>>([])
const messages = ref<ChatMessage[]>([])
const input = ref('')
const loading = ref(true)
const sending = ref(false)
const messageList = ref<HTMLElement>()
const storageKey = computed(() => `fg-agent-chat-${auth.user?.id || 'anonymous'}`)
const riskText = computed(() => ({ high: '高风险', medium: '需关注', low: '总体平稳' } as Record<string, string>)[situation.value?.riskLevel || ''] || '待分析')
const prompts = ['当前安全态势如何？', '有哪些未关闭险情？', '设备和频道是否正常？', '录像和证据有没有异常？']

function nowLabel() {
  return new Date().toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' })
}

function restoreMessages() {
  try {
    const saved = localStorage.getItem(storageKey.value)
    if (saved) {
      const parsed = JSON.parse(saved)
      if (Array.isArray(parsed)) {
        messages.value = parsed.filter((item) => item && typeof item.text === 'string' && !item.error && !(item.role === 'assistant' && item.text.startsWith('暂时无法完成查询：')))
      }
    }
  } catch {
    messages.value = []
  }
  if (!messages.value.length) {
    messages.value.push({
      id: crypto.randomUUID(),
      role: 'assistant',
      text: '你好，我是 FactoryGuard 安全态势 Agent。我只能读取你有权限查看的险情、设备、录像、证据和运维事实，并输出文字建议，不会执行任何业务动作。你想先了解什么？',
      createdAt: nowLabel(),
    })
  }
}

async function loadContext() {
  loading.value = true
  try {
    const situationData = await api<AgentReport | { report: null }>('/api/agent/situation')
    situation.value = 'id' in situationData ? situationData : null
    if (auth.can('agent.report.view')) {
      reports.value = (await api<{ reports: AgentReport[] }>('/api/agent/reports')).reports
    }
    if (auth.can('agent.finding.view')) {
      findings.value = (await api<{ findings: Array<Record<string, unknown>> }>('/api/agent/findings')).findings
    }
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    loading.value = false
  }
}

async function scrollToBottom() {
  await nextTick()
  if (messageList.value) messageList.value.scrollTop = messageList.value.scrollHeight
}

async function send(prefill = '') {
  const text = (prefill || input.value).trim()
  if (!text || sending.value) return
  input.value = ''
  const userMessage: ChatMessage = { id: crypto.randomUUID(), role: 'user', text, createdAt: nowLabel() }
  messages.value.push(userMessage)
  sending.value = true
  await scrollToBottom()
  try {
    const history = messages.value.filter((item) => !item.error).slice(-10).map((item) => ({ role: item.role, content: item.text }))
    const result = await api<QueryResponse>('/api/agent/query', {
      method: 'post',
      data: { message: text, history, siteId: situation.value?.siteId || auth.siteIds[0] || '' },
      timeout: 120_000,
    })
    messages.value.push({
      id: crypto.randomUUID(), role: 'assistant', text: result.text,
      citations: result.citations, mode: result.mode, createdAt: nowLabel(),
    })
  } catch (error) {
    messages.value.push({
      id: crypto.randomUUID(), role: 'assistant', error: true,
      text: `暂时无法完成查询：${errorMessage(error)}`, createdAt: nowLabel(),
    })
  } finally {
    sending.value = false
    await scrollToBottom()
  }
}

function clearChat() {
  messages.value = []
  restoreMessages()
}

function onKeydown(event: KeyboardEvent) {
  if (event.key === 'Enter' && !event.shiftKey) {
    event.preventDefault()
    send()
  }
}

watch(messages, (value) => localStorage.setItem(storageKey.value, JSON.stringify(value.slice(-100))), { deep: true })
onMounted(() => {
  restoreMessages()
  loadContext()
  scrollToBottom()
  window.addEventListener('fg:event', loadContext)
})
onBeforeUnmount(() => window.removeEventListener('fg:event', loadContext))
</script>

<template>
  <div class="agent-chat-page" v-loading="loading">
    <section class="agent-chat-shell">
      <header class="chat-header">
        <div class="agent-mark"><el-icon><ChatDotRound /></el-icon></div>
        <div class="chat-title">
          <div class="eyebrow">FACTORYGUARD READ-ONLY AGENT</div>
          <h2>FactoryGuard 安全助手</h2>
          <p>只读事实 · 来源引用 · 不执行处置</p>
        </div>
        <div class="chat-header-actions">
          <el-tag effect="dark" :type="situation?.riskLevel === 'high' ? 'danger' : situation?.riskLevel === 'medium' ? 'warning' : 'success'">{{ riskText }}</el-tag>
          <el-button circle :icon="Delete" title="清空对话" @click="clearChat" />
        </div>
      </header>

      <div ref="messageList" class="chat-messages">
        <article v-for="message in messages" :key="message.id" class="chat-message" :class="message.role">
          <div class="message-avatar">{{ message.role === 'assistant' ? 'FG' : (auth.user?.displayName?.slice(0, 1) || '我') }}</div>
          <div class="message-content">
            <div class="message-meta"><b>{{ message.role === 'assistant' ? 'FactoryGuard Agent' : auth.user?.displayName }}</b><span>{{ message.createdAt }}</span><el-tag v-if="message.mode" size="small" effect="plain">{{ message.mode === 'llm' ? 'LLM 增强' : message.mode === 'rule_fallback' ? '规则降级' : '规则摘要' }}</el-tag></div>
            <div class="message-bubble"><MarkdownContent v-if="message.role === 'assistant'" :content="message.text" /><span v-else class="plain-message">{{ message.text }}</span></div>
            <div v-if="message.citations?.length" class="message-citations">
              <span>引用</span><el-tag v-for="citation in message.citations" :key="citation.type + citation.targetId" size="small" effect="plain">{{ citation.label }}</el-tag>
            </div>
          </div>
        </article>
        <article v-if="sending" class="chat-message assistant">
          <div class="message-avatar">FG</div>
          <div class="message-content"><div class="message-meta"><b>FactoryGuard Agent</b><span>正在分析授权事实</span></div><div class="message-bubble typing"><i /><i /><i /></div></div>
        </article>
      </div>

      <footer class="chat-composer">
        <div class="quick-prompts"><button v-for="prompt in prompts" :key="prompt" @click="send(prompt)">{{ prompt }}</button></div>
        <div class="composer-box">
          <el-input v-model="input" type="textarea" :rows="2" resize="none" placeholder="询问当前险情、设备、录像、证据或运维状态…" @keydown="onKeydown" />
          <el-button type="primary" :icon="Promotion" :loading="sending" :disabled="!input.trim()" @click="send()">发送</el-button>
        </div>
        <small>Enter 发送，Shift + Enter 换行。Agent 只能读取授权范围内的只读事实。</small>
      </footer>
    </section>

    <aside class="agent-context-rail">
      <article class="panel context-card agent-status-card" :class="situation?.riskLevel || 'low'">
        <div class="eyebrow">CURRENT POSTURE</div>
        <h3>{{ riskText }}</h3>
        <p>{{ situation?.summary?.split('\n')[1] || '等待首份态势摘要' }}</p>
        <div class="context-meta"><span>场所</span><b>{{ situation?.siteId || auth.siteIds[0] || '-' }}</b></div>
        <div class="context-meta"><span>报告</span><b>{{ reports.length }}</b></div>
      </article>
      <article class="panel context-card">
        <div class="panel-head"><div><span>风险发现</span><small>最近记录</small></div><el-button text :icon="Refresh" @click="loadContext" /></div>
        <div v-for="finding in findings.slice(0, 5)" :key="String(finding.id)" class="compact-finding">
          <el-icon><WarningFilled /></el-icon><div><b>{{ String(finding.title) }}</b><small>{{ String(finding.detail) }}</small></div>
        </div>
        <div v-if="!findings.length" class="empty-state compact">暂无风险发现</div>
      </article>
      <article class="panel context-card privacy-note">
        <b>权限边界</b><p>菜单显示不代表授权。每次问询仍按当前账号险情、证据、设备和运维权限裁剪事实。</p>
      </article>
    </aside>
  </div>
</template>

<script setup lang="ts">
import { computed, onBeforeUnmount, onMounted, ref } from 'vue'
import { useRoute, useRouter } from 'vue-router'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Download, RefreshLeft, Select, UserFilled } from '@element-plus/icons-vue'
import { api, errorMessage } from '../api/client'
import { formatDateTime } from '../utils/format'
import { useAuthStore } from '../stores/auth'
import type { Evidence, Incident } from '../api/types'

const auth = useAuthStore()
const route = useRoute()
const router = useRouter()
const incident = ref<Incident | null>(null)
const loading = ref(true)
const acting = ref(false)

const evidence = computed<Evidence | undefined>(() => incident.value?.evidence?.[0])
const canDownload = computed(() => Boolean(evidence.value?.status === 'READY' && auth.can('evidence.view') && auth.can('evidence.export')))

function severityLabel(value: string) {
  return ({ high: '高危', critical: '紧急', medium: '关注', low: '提示' } as Record<string, string>)[value] || value
}
function statusLabel(value: string) {
  return ({ OPEN: '待受理', ACKNOWLEDGED: '已确认', ASSIGNED: '已指派', PROCESSING: '处置中', RESOLVED: '已解决待复核', FALSE_POSITIVE: '误报待确认', CLOSED: '已关闭', REOPENED: '已重开' } as Record<string, string>)[value] || value
}
function evidenceStatusLabel(value: string) {
  return ({ QUEUED: '等待媒体处理', RUNNING: '正在生成证据', FAILED: '证据生成失败', EXPIRED: '证据已过期' } as Record<string, string>)[value] || value
}

async function load() {
  loading.value = true
  try {
    incident.value = await api<Incident>(`/api/incidents/${route.params.id}`)
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    loading.value = false
  }
}

async function act(action: string) {
  let result = ''
  let note = ''
  if (action === 'resolve') {
    const response = await ElMessageBox.prompt('请输入处置结果', '提交处置', { inputType: 'textarea', inputValidator: (value) => Boolean(value?.trim()) || '处置结果不能为空' })
    result = (response as { value: string }).value
  } else if (action === 'reopen' || action === 'close') {
    const response = await ElMessageBox.prompt('请填写说明', '确认操作')
    note = (response as { value: string }).value
  }
  acting.value = true
  try {
    await api(`/api/incidents/${route.params.id}/actions`, { method: 'post', data: { action, note, result, expectedVersion: incident.value?.version } })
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
  load()
  window.addEventListener('fg:event', load)
})
onBeforeUnmount(() => window.removeEventListener('fg:event', load))
</script>

<template>
  <div v-loading="loading" class="page-stack">
    <button class="back-link" @click="router.back()"><el-icon><RefreshLeft /></el-icon> 返回险情列表</button>
    <template v-if="incident">
      <section class="incident-hero">
        <div>
          <span class="record-id">{{ incident.incidentNo }}</span>
          <h2>{{ incident.title }}</h2>
          <p>{{ incident.siteName }} · {{ incident.channelName }} · {{ formatDateTime(incident.occurredAt) }}</p>
        </div>
        <div class="incident-tags">
          <el-tag effect="dark" :type="['high','critical'].includes(incident.severity) ? 'danger' : 'warning'">{{ severityLabel(incident.severity) }}</el-tag>
          <el-tag effect="plain">{{ statusLabel(incident.status) }}</el-tag>
        </div>
      </section>

      <section class="split-grid detail-grid">
        <article class="panel">
          <div class="panel-head"><div><span>处置动作</span><small>按逐条权限显示</small></div></div>
          <div class="action-stack">
            <el-button v-if="['OPEN','REOPENED'].includes(incident.status) && auth.can('incident.handle')" type="primary" :icon="Select" :loading="acting" @click="act('acknowledge')">受理险情</el-button>
            <el-button v-if="['OPEN','ACKNOWLEDGED','REOPENED'].includes(incident.status) && auth.can('incident.assign')" :icon="UserFilled" @click="act('assign')">指派负责人</el-button>
            <el-button v-if="['ACKNOWLEDGED','ASSIGNED','REOPENED'].includes(incident.status) && auth.can('incident.handle')" type="primary" plain :loading="acting" @click="act('start')">开始处置</el-button>
            <el-button v-if="incident.status === 'PROCESSING' && auth.can('incident.handle')" type="success" :loading="acting" @click="act('resolve')">提交处置结果</el-button>
            <el-button v-if="incident.status === 'RESOLVED' && auth.can('incident.close')" type="success" :loading="acting" @click="act('close')">复核并关闭</el-button>
            <el-button v-if="['CLOSED','FALSE_POSITIVE'].includes(incident.status) && auth.can('incident.reopen')" type="warning" :loading="acting" @click="act('reopen')">重新打开</el-button>
            <div v-if="!auth.can('incident.handle') && !auth.can('incident.assign')" class="empty-state compact">当前账号仅有查看权限</div>
          </div>
        </article>
        <article class="panel">
          <div class="panel-head"><div><span>证据片段</span><small>由 fg-media 独占生成</small></div></div>
          <template v-if="evidence">
            <div class="evidence-state">
              <div class="evidence-icon"><el-icon><Download /></el-icon></div>
              <div><b>{{ evidence.status === 'READY' ? 'MP4 证据可下载' : evidenceStatusLabel(evidence.status) }}</b><small>{{ evidence.fileSize ? `${(evidence.fileSize / 1024 / 1024).toFixed(2)} MB` : '等待媒体处理' }}</small></div>
            </div>
            <div class="meta-line"><span>覆盖比例</span><b>{{ Math.round(evidence.coverageRatio * 100) }}%</b></div>
            <div class="meta-line"><span>时长</span><b>{{ (evidence.durationMs / 1000).toFixed(1) }} 秒</b></div>
            <div class="hash-block" v-if="evidence.sha256"><span>SHA-256</span><code>{{ evidence.sha256 }}</code></div>
            <el-button type="primary" :disabled="!canDownload" @click="downloadEvidence">下载 MP4 证据</el-button>
            <small v-if="evidence.status === 'FAILED'" class="danger-text">证据生成失败不阻断险情处置。</small>
          </template>
          <div v-else class="empty-state">尚未创建证据任务</div>
        </article>
      </section>

      <section class="panel">
        <div class="panel-head"><div><span>动作时间线</span><small>不可变业务记录</small></div></div>
        <el-timeline v-if="incident.actions?.length">
          <el-timeline-item v-for="action in incident.actions" :key="String(action.createdAt)" :timestamp="formatDateTime(String(action.createdAt))">
            <b>{{ String(action.actionType) }}</b> · {{ String(action.actorUserId) }}<div class="muted">{{ String(action.note || action.result || '') }}</div>
          </el-timeline-item>
        </el-timeline>
        <div v-else class="empty-state">暂无动作记录</div>
      </section>
    </template>
  </div>
</template>

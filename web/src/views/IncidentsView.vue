<script setup lang="ts">
import { computed, onBeforeUnmount, onMounted, ref } from 'vue'
import { useRouter } from 'vue-router'
import { ElMessage } from 'element-plus'
import { Search } from '@element-plus/icons-vue'
import { api, errorMessage } from '../api/client'
import type { Incident } from '../api/types'

const router = useRouter()
const items = ref<Incident[]>([])
const loading = ref(true)
const status = ref('')
const severity = ref('')

const filtered = computed(() => items.value)
const openCount = computed(() => items.value.filter((item) => item.status !== 'CLOSED').length)

function severityLabel(value: string) {
  return ({ high: '高危', critical: '紧急', medium: '关注', low: '提示' } as Record<string, string>)[value] || value
}

function statusLabel(value: string) {
  return ({ OPEN: '待受理', ACKNOWLEDGED: '已确认', ASSIGNED: '已指派', PROCESSING: '处置中', RESOLVED: '已解决', FALSE_POSITIVE: '误报', CLOSED: '已关闭', REOPENED: '已重开' } as Record<string, string>)[value] || value
}

async function load() {
  loading.value = true
  try {
    const data = await api<{ incidents: Incident[] }>('/api/incidents', { params: { status: status.value, severity: severity.value } })
    items.value = data.incidents
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    loading.value = false
  }
}

onMounted(() => {
  load()
  window.addEventListener('fg:event', load)
})
onBeforeUnmount(() => window.removeEventListener('fg:event', load))
</script>

<template>
  <div class="page-stack">
    <section class="page-intro">
      <div><div class="eyebrow">INCIDENT OPERATIONS</div><h2>险情处置</h2><p>从事件事实到责任闭环，动作与审计保持完整时间线。</p></div>
      <div class="intro-stat"><b>{{ openCount }}</b><span>未关闭</span></div>
    </section>
    <section class="toolbar-card">
      <el-select v-model="status" placeholder="全部状态" clearable style="width: 160px" @change="load">
        <el-option label="待受理" value="OPEN" /><el-option label="处置中" value="PROCESSING" /><el-option label="已关闭" value="CLOSED" />
      </el-select>
      <el-select v-model="severity" placeholder="全部等级" clearable style="width: 160px" @change="load">
        <el-option label="高危" value="high" /><el-option label="紧急" value="critical" /><el-option label="关注" value="medium" />
      </el-select>
      <el-button :icon="Search" @click="load">刷新</el-button>
    </section>
    <section class="panel table-panel" v-loading="loading">
      <el-table :data="filtered" @row-click="(row: Incident) => router.push(`/incidents/${row.id}`)">
        <el-table-column prop="incidentNo" label="编号" width="190" />
        <el-table-column prop="title" label="险情" min-width="180" />
        <el-table-column prop="channelName" label="频道" width="140" />
        <el-table-column label="等级" width="100"><template #default="{ row }"><el-tag effect="dark" :type="['high','critical'].includes(row.severity) ? 'danger' : 'warning'">{{ severityLabel(row.severity) }}</el-tag></template></el-table-column>
        <el-table-column label="状态" width="120"><template #default="{ row }"><span class="status-text" :class="row.status">{{ statusLabel(row.status) }}</span></template></el-table-column>
        <el-table-column prop="occurredAt" label="发生时间" width="210"><template #default="{ row }">{{ new Date(row.occurredAt).toLocaleString() }}</template></el-table-column>
      </el-table>
      <div v-if="!filtered.length" class="empty-state">没有符合条件的险情</div>
    </section>
  </div>
</template>


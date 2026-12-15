<script setup lang="ts">
import { onMounted, ref } from 'vue'
import { ElMessage } from 'element-plus'
import { api, errorMessage } from '../api/client'
import { formatDateTime } from '../utils/format'

interface AuditItem { id: number; actorUserId: string; action: string; resourceType: string; resourceId: string; result: string; detail: string; createdAt: string }
const items = ref<AuditItem[]>([])
const loading = ref(true)

function resultLabel(value: string) {
  return value === 'SUCCESS' ? '成功' : value === 'FAILED' ? '失败' : value
}

async function load() {
  loading.value = true
  try {
    items.value = (await api<{ audit: AuditItem[] }>('/api/audit')).audit
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    loading.value = false
  }
}
onMounted(load)
</script>

<template>
  <div class="page-stack">
    <section class="section-toolbar">
      <p>登录、授权、险情动作与证据访问的只追加记录。</p><el-button @click="load">刷新</el-button></section>
    <section class="panel table-panel" v-loading="loading">
      <el-table :data="items">
        <template #empty><div class="empty-state table-empty">暂无审计记录</div></template>
        <el-table-column prop="createdAt" label="时间" width="220"><template #default="{ row }">{{ formatDateTime(row.createdAt) }}</template></el-table-column>
        <el-table-column prop="actorUserId" label="操作者" width="180" />
        <el-table-column prop="action" label="动作" width="200" />
        <el-table-column prop="resourceType" label="资源" width="140" />
        <el-table-column prop="resourceId" label="资源 ID" min-width="200" show-overflow-tooltip />
        <el-table-column prop="result" label="结果" width="100"><template #default="{ row }"><el-tag size="small" :type="row.result === 'SUCCESS' ? 'success' : 'danger'">{{ resultLabel(row.result) }}</el-tag></template></el-table-column>
      </el-table>
    </section>
  </div>
</template>

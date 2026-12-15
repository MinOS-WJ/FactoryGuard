<script setup lang="ts">
import { computed, onMounted, reactive, ref } from 'vue'
import { ElMessage } from 'element-plus'
import { Connection, EditPen, Refresh, Search } from '@element-plus/icons-vue'
import { api, errorMessage } from '../api/client'
import { formatDateTime } from '../utils/format'
import type { DiscoveredDevice, ManagedDevice } from '../api/types'
import { useAuthStore } from '../stores/auth'

interface Site { id: string; name: string; status: string }
interface DiscoveryResponse { devices: DiscoveredDevice[]; durationMs: number; discoveredAt: string }

const auth = useAuthStore()
const devices = ref<ManagedDevice[]>([])
const sites = ref<Site[]>([])
const selectedSite = ref('')
const loading = ref(true)
const scanning = ref(false)
const importing = ref(false)
const saving = ref(false)
const discoveryVisible = ref(false)
const editVisible = ref(false)
const discovered = ref<DiscoveredDevice[]>([])
const selectedDiscovery = ref<DiscoveredDevice[]>([])
const discoveryTime = ref('')
const editForm = reactive({ deviceId: '', name: '', healthStatus: 'ONLINE', channelId: '', channelName: '' })

const totalChannels = computed(() => devices.value.reduce((sum, item) => sum + item.channelCount, 0))
const onlineChannels = computed(() => devices.value.reduce((sum, item) => sum + item.onlineChannelCount, 0))
const canManage = computed(() => auth.can('device.manage'))

function statusLabel(value: string) {
  return ({ ONLINE: '在线', OFFLINE: '离线', DEGRADED: '异常', UNKNOWN: '未知', DISABLED: '已停用' } as Record<string, string>)[value] || value
}

function statusType(value: string) {
  if (value === 'ONLINE') return 'success'
  if (value === 'DEGRADED') return 'warning'
  if (value === 'OFFLINE' || value === 'DISABLED') return 'info'
  return 'danger'
}

function canImport(row: DiscoveredDevice) {
  return Boolean(row.sourceRef) && !row.managed
}

function onDiscoverySelection(rows: DiscoveredDevice[]) {
  selectedDiscovery.value = rows
}

async function load() {
  loading.value = true
  try {
    const [deviceData, siteData] = await Promise.all([
      api<{ devices: ManagedDevice[] }>('/api/devices'),
      api<{ sites: Site[] }>('/api/sites'),
    ])
    devices.value = deviceData.devices
    sites.value = siteData.sites
    if (!selectedSite.value) selectedSite.value = sites.value[0]?.id || ''
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    loading.value = false
  }
}

async function scan() {
  if (!selectedSite.value) {
    ElMessage.warning('请先选择设备所属场所')
    return
  }
  scanning.value = true
  try {
    const result = await api<DiscoveryResponse>('/api/devices/discover', { method: 'post' })
    discovered.value = result.devices
    discoveryTime.value = formatDateTime(result.discoveredAt)
    selectedDiscovery.value = []
    discoveryVisible.value = true
    if (!result.devices.length) ElMessage.info('当前网络未发现 ONVIF 设备')
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    scanning.value = false
  }
}

async function importSelected() {
  if (!selectedSite.value || !selectedDiscovery.value.length) return
  importing.value = true
  try {
    await api('/api/devices/import', {
      method: 'post',
      data: {
        siteId: selectedSite.value,
        devices: selectedDiscovery.value.map((item) => ({
          externalId: item.externalId,
          name: item.name,
          protocol: item.protocol,
          manufacturer: item.manufacturer,
          model: item.model,
          address: item.address,
          port: item.port,
          sourceRef: item.sourceRef,
          channelName: item.channelName || `${item.name} 主码流`,
          channelCode: item.channelCode || 'main',
          healthStatus: 'ONLINE',
        })),
      },
    })
    ElMessage.success(`已纳入 ${selectedDiscovery.value.length} 台设备`)
    discoveryVisible.value = false
    await load()
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    importing.value = false
  }
}

function openEdit(device: ManagedDevice) {
  const channel = device.channels[0]
  Object.assign(editForm, {
    deviceId: device.id,
    name: device.name,
    healthStatus: device.healthStatus,
    channelId: channel?.id || '',
    channelName: channel?.name || '',
  })
  editVisible.value = true
}

async function saveEdit() {
  if (!editForm.name.trim()) {
    ElMessage.warning('设备名称不能为空')
    return
  }
  saving.value = true
  try {
    await api(`/api/devices/${editForm.deviceId}`, {
      method: 'put',
      data: {
        name: editForm.name.trim(),
        healthStatus: editForm.healthStatus,
        channelId: editForm.channelId,
        channelName: editForm.channelName.trim(),
      },
    })
    ElMessage.success('设备信息已更新')
    editVisible.value = false
    await load()
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    saving.value = false
  }
}

onMounted(load)
</script>

<template>
  <div v-loading="loading" class="page-stack device-page">
    <section class="toolbar-card">
      <div class="toolbar-heading">
        <b>已纳管设备</b>
        <span>{{ devices.length }} 台设备 · {{ totalChannels }} 路频道 · {{ onlineChannels }} 路在线</span>
      </div>
      <div class="toolbar-actions">
        <el-select v-model="selectedSite" placeholder="选择场所" style="width: 160px">
          <el-option v-for="site in sites" :key="site.id" :label="site.name" :value="site.id" />
        </el-select>
        <el-button v-if="canManage" type="primary" :icon="Search" :loading="scanning" @click="scan">发现设备</el-button>
        <el-button :icon="Refresh" @click="load">刷新</el-button>
      </div>
    </section>

    <section class="panel table-panel device-table">
      <el-table :data="devices" row-key="id">
        <template #empty><div class="empty-state table-empty">尚未纳管设备。点击“发现设备”搜索当前网络中的 ONVIF 摄像机。</div></template>
        <el-table-column type="expand">
          <template #default="{ row }">
            <div class="device-channel-list">
              <div v-for="channel in row.channels" :key="channel.id" class="device-channel-row">
                <span class="channel-dot" :class="channel.status" />
                <div><b>{{ channel.name }}</b><small>频道编码 {{ channel.code }}</small></div>
                <el-tag size="small" :type="statusType(channel.status)">{{ statusLabel(channel.status) }}</el-tag>
                <span class="channel-source">{{ channel.sourceRef ? '媒体源已配置' : '未配置媒体源' }}</span>
              </div>
              <div v-if="!row.channels.length" class="empty-state compact">此设备尚未配置频道</div>
            </div>
          </template>
        </el-table-column>
        <el-table-column label="设备" min-width="220">
          <template #default="{ row }">
            <div class="device-name-cell"><el-icon><Connection /></el-icon><div><b>{{ row.name }}</b><small>{{ row.manufacturer || '未知厂商' }} · {{ row.model || '未知型号' }}</small></div></div>
          </template>
        </el-table-column>
        <el-table-column prop="protocol" label="协议" width="92" />
        <el-table-column prop="siteName" label="场所" width="120" />
        <el-table-column label="地址" width="170"><template #default="{ row }">{{ row.address }}<span v-if="row.port">:{{ row.port }}</span></template></el-table-column>
        <el-table-column label="频道" width="110"><template #default="{ row }"><span>{{ row.onlineChannelCount }}/{{ row.channelCount }} 在线</span></template></el-table-column>
        <el-table-column label="状态" width="100"><template #default="{ row }"><el-tag :type="statusType(row.healthStatus)">{{ statusLabel(row.healthStatus) }}</el-tag></template></el-table-column>
        <el-table-column label="更新时间" width="175"><template #default="{ row }">{{ formatDateTime(row.updatedAt) }}</template></el-table-column>
        <el-table-column v-if="canManage" label="操作" width="88" fixed="right"><template #default="{ row }"><el-button text :icon="EditPen" @click="openEdit(row)">编辑</el-button></template></el-table-column>
      </el-table>
    </section>

    <el-dialog v-model="discoveryVisible" title="发现的设备" width="900px" destroy-on-close>
      <div class="discovery-summary">
        <span>发现时间：{{ discoveryTime }}</span>
        <span>已选择 {{ selectedDiscovery.length }} 台</span>
      </div>
      <el-table :data="discovered" row-key="externalId" max-height="430" @selection-change="onDiscoverySelection">
        <template #empty><div class="empty-state table-empty">当前网络未发现可纳管的 ONVIF 设备</div></template>
        <el-table-column type="selection" width="46" :selectable="canImport" />
        <el-table-column label="设备" min-width="210"><template #default="{ row }"><b>{{ row.name }}</b><small class="block-muted">{{ row.manufacturer }} · {{ row.model }}</small></template></el-table-column>
        <el-table-column prop="address" label="地址" width="150" />
        <el-table-column prop="protocol" label="协议" width="90" />
        <el-table-column label="状态" width="100"><template #default="{ row }"><el-tag size="small" :type="row.managed ? 'info' : row.sourceRef ? 'success' : 'warning'">{{ row.managed ? '已纳管' : row.sourceRef ? '可纳管' : '需配置流' }}</el-tag></template></el-table-column>
      </el-table>
      <template #footer>
        <el-button @click="discoveryVisible = false">取消</el-button>
        <el-button type="primary" :loading="importing" :disabled="!selectedDiscovery.length" @click="importSelected">纳入管理</el-button>
      </template>
    </el-dialog>

    <el-dialog v-model="editVisible" title="编辑设备" width="520px">
      <el-form label-position="top">
        <el-form-item label="设备名称"><el-input v-model="editForm.name" maxlength="120" /></el-form-item>
        <el-form-item label="运行状态"><el-select v-model="editForm.healthStatus" style="width: 100%"><el-option label="在线" value="ONLINE" /><el-option label="离线" value="OFFLINE" /><el-option label="异常" value="DEGRADED" /><el-option label="已停用" value="DISABLED" /></el-select></el-form-item>
        <el-form-item label="主频道名称"><el-input v-model="editForm.channelName" maxlength="120" /></el-form-item>
      </el-form>
      <template #footer><el-button @click="editVisible = false">取消</el-button><el-button type="primary" :loading="saving" @click="saveEdit">保存</el-button></template>
    </el-dialog>
  </div>
</template>

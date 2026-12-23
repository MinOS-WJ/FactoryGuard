<script setup lang="ts">
import { computed, onMounted, ref } from 'vue'
import { ElMessage } from 'element-plus'
import { DataLine, VideoCamera } from '@element-plus/icons-vue'
import HlsPlayer from '../components/HlsPlayer.vue'
import { api, errorMessage } from '../api/client'
import { formatDateTime } from '../utils/format'
import type { Channel, TelemetrySample, TelemetrySource } from '../api/types'

type PreviewMode = 'video' | 'telemetry'

const channels = ref<Channel[]>([])
const sources = ref<TelemetrySource[]>([])
const selectedChannel = ref<Channel | null>(null)
const selectedSource = ref<TelemetrySource | null>(null)
const playlist = ref('')
const samples = ref<TelemetrySample[]>([])
const loading = ref(true)
const starting = ref(false)
const sampleLoading = ref(false)
const mode = ref<PreviewMode>('video')

const onlineChannels = computed(() => channels.value.filter((item) => item.status === 'ONLINE').length)
const selectedPoints = computed(() => selectedSource.value?.points || [])
const latestByPoint = computed(() => {
  const map = new Map<string, TelemetrySample>()
  for (const sample of samples.value) {
    if (!map.has(sample.pointCode)) map.set(sample.pointCode, sample)
  }
  return map
})

function channelStatusLabel(value: string) {
  return ({ ONLINE: '在线', OFFLINE: '离线', UNKNOWN: '未知' } as Record<string, string>)[value] || value
}

function sampleValue(sample: TelemetrySample | undefined): string {
  if (!sample) return '—'
  if (sample.numericValue !== null && sample.numericValue !== undefined) {
    return sample.unit ? `${Number(sample.numericValue).toFixed(2)} ${sample.unit}` : Number(sample.numericValue).toFixed(2)
  }
  if (sample.textValue) return sample.textValue
  if (sample.booleanValue !== null && sample.booleanValue !== undefined) return sample.booleanValue ? 'true' : 'false'
  return '—'
}

async function loadAll() {
  loading.value = true
  try {
    const [channelResult, sourceResult] = await Promise.allSettled([
      api<{ channels: Channel[] }>('/api/channels'),
      api<{ sources: TelemetrySource[] }>('/api/sources'),
    ])
    if (channelResult.status === 'fulfilled') {
      channels.value = channelResult.value.channels || []
    } else {
      channels.value = []
    }
    if (sourceResult.status === 'fulfilled') {
      sources.value = sourceResult.value.sources || []
    } else {
      sources.value = []
    }
    if (!selectedChannel.value && channels.value.length) await chooseChannel(channels.value[0])
    if (!selectedSource.value && sources.value.length) await chooseSource(sources.value[0])
    if (!channels.value.length && sources.value.length) mode.value = 'telemetry'
    if (!channels.value.length && !sources.value.length) {
      const error = channelResult.status === 'rejected' ? channelResult.reason
        : sourceResult.status === 'rejected' ? sourceResult.reason : null
      if (error) ElMessage.error(errorMessage(error))
    }
  } finally {
    loading.value = false
  }
}

async function chooseChannel(channel: Channel) {
  selectedChannel.value = channel
  mode.value = 'video'
  playlist.value = ''
  starting.value = true
  try {
    const data = await api<{ playlistUrl: string }>(`/api/channels/${encodeURIComponent(channel.id)}/hls-session`, { method: 'post' })
    playlist.value = data.playlistUrl
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    starting.value = false
  }
}

async function chooseSource(source: TelemetrySource) {
  selectedSource.value = source
  mode.value = 'telemetry'
  samples.value = []
  sampleLoading.value = true
  try {
    const params = new URLSearchParams({ sourceId: source.sourceId, siteId: source.siteId, limit: '60' })
    const data = await api<{ samples: TelemetrySample[] }>(`/api/telemetry/samples?${params.toString()}`)
    samples.value = data.samples || []
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    sampleLoading.value = false
  }
}

function recreateSession() {
  if (selectedChannel.value && !starting.value) void chooseChannel(selectedChannel.value)
}

onMounted(loadAll)
</script>

<template>
  <div v-loading="loading" class="page-stack">
    <section class="section-toolbar">
      <p>统一设备预览：摄像头走 HLS 视频流，传感器与数据源读取实时遥测样本，而不是只支持视频。</p>
      <div class="status-pill"><span class="pulse-dot" /> {{ onlineChannels }}/{{ channels.length }} 路视频在线 · {{ sources.length }} 个遥测数据源</div>
    </section>

    <div class="preview-mode-switch">
      <button type="button" :class="{ active: mode === 'video' }" @click="mode = 'video'">视频预览</button>
      <button type="button" :class="{ active: mode === 'telemetry' }" @click="mode = 'telemetry'">传感器遥测</button>
    </div>

    <section v-if="mode === 'video'" class="preview-layout">
      <article class="panel preview-main">
        <div class="panel-head">
          <div><span>{{ selectedChannel?.name || '选择频道' }}</span><small>{{ selectedChannel?.siteName }} · {{ selectedChannel?.deviceName }}</small></div>
          <el-tag v-if="selectedChannel" :type="selectedChannel.status === 'ONLINE' ? 'success' : 'info'">{{ channelStatusLabel(selectedChannel.status) }}</el-tag>
        </div>
        <HlsPlayer v-if="playlist" :src="playlist" @recreate="recreateSession" />
        <div v-else class="video-placeholder">
          <el-icon :size="46"><VideoCamera /></el-icon>
          <span>{{ starting ? '正在建立 HLS 会话…' : '选择频道开始预览' }}</span>
        </div>
      </article>
      <aside class="channel-rail">
        <button v-for="channel in channels" :key="channel.id" class="channel-card" :class="{ active: selectedChannel?.id === channel.id }" @click="chooseChannel(channel)">
          <div class="channel-preview"><span>{{ channel.code }}</span><i :class="channel.status" /></div>
          <div><b>{{ channel.name }}</b><small>{{ channel.siteName }} · {{ channel.deviceName }}</small></div>
        </button>
      </aside>
    </section>

    <section v-else class="preview-layout">
      <article v-loading="sampleLoading" class="panel preview-main telemetry-preview-main">
        <div class="panel-head">
          <div><span>{{ selectedSource?.displayName || '选择数据源' }}</span><small>{{ selectedSource?.sourceType }} v{{ selectedSource?.sourceTypeVersion }} · {{ selectedSource?.siteName }} · {{ selectedSource?.areaName }}</small></div>
          <el-tag v-if="selectedSource" effect="plain">{{ selectedSource.enabled ? '已启用' : '已停用' }}</el-tag>
        </div>
        <div v-if="!selectedPoints.length" class="video-placeholder">
          <el-icon :size="42"><DataLine /></el-icon>
          <span>该数据源尚未声明测点。</span>
        </div>
        <div v-else class="telemetry-preview-grid">
          <article v-for="point in selectedPoints" :key="point.id" class="telemetry-preview-card">
            <div><b>{{ point.displayName }}</b><small>{{ point.code }} · {{ point.dataType }}</small></div>
            <strong>{{ sampleValue(latestByPoint.get(point.code)) }}</strong>
            <small>{{ latestByPoint.get(point.code)?.quality || '暂无样本' }} · {{ latestByPoint.get(point.code)?.observedAt ? formatDateTime(latestByPoint.get(point.code)!.observedAt) : '等待接入' }}</small>
          </article>
        </div>
        <div v-if="samples.length" class="telemetry-recent">
          <b>最近样本</b>
          <div v-for="sample in samples.slice(0, 12)" :key="sample.id" class="telemetry-recent-row">
            <span>{{ sample.pointCode }}</span><b>{{ sampleValue(sample) }}</b><small>{{ sample.quality }} · {{ formatDateTime(sample.observedAt) }}</small>
          </div>
        </div>
      </article>
      <aside class="channel-rail">
        <button v-for="source in sources" :key="source.sourceId" class="channel-card" :class="{ active: selectedSource?.sourceId === source.sourceId }" @click="chooseSource(source)">
          <div class="channel-preview telemetry"><span>{{ source.sourceType.slice(0, 8) }}</span><i :class="source.enabled ? 'ONLINE' : 'OFFLINE'" /></div>
          <div><b>{{ source.displayName }}</b><small>{{ source.areaName }} · {{ source.points.length }} 个测点</small></div>
        </button>
      </aside>
    </section>
  </div>
</template>

<script setup lang="ts">
import { computed, onMounted, ref } from 'vue'
import { ElMessage } from 'element-plus'
import { VideoCamera } from '@element-plus/icons-vue'
import HlsPlayer from '../components/HlsPlayer.vue'
import { api, errorMessage } from '../api/client'
import type { Channel } from '../api/types'

const channels = ref<Channel[]>([])
const selected = ref<Channel | null>(null)
const playlist = ref('')
const loading = ref(true)
const starting = ref(false)

const online = computed(() => channels.value.filter((item) => item.status === 'ONLINE').length)

async function loadChannels() {
  loading.value = true
  try {
    const data = await api<{ channels: Channel[] }>('/api/channels')
    channels.value = data.channels
    if (!selected.value && channels.value.length) await choose(channels.value[0])
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    loading.value = false
  }
}

async function choose(channel: Channel) {
  selected.value = channel
  playlist.value = ''
  starting.value = true
  try {
    const data = await api<{ playlistUrl: string }>(`/api/channels/${channel.id}/hls-session`, { method: 'post' })
    playlist.value = data.playlistUrl
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    starting.value = false
  }
}

onMounted(loadChannels)
</script>

<template>
  <div v-loading="loading" class="page-stack">
    <section class="page-intro">
      <div><div class="eyebrow">LIVE PREVIEW</div><h2>实时视频</h2><p>浏览器只接收 Python 代理的 HLS 字节，不接触 RTSP 地址或设备凭据。</p></div>
      <div class="status-pill"><span class="pulse-dot" /> {{ online }}/{{ channels.length }} 路在线</div>
    </section>

    <section class="preview-layout">
      <article class="panel preview-main">
        <div class="panel-head">
          <div><span>{{ selected?.name || '选择频道' }}</span><small>{{ selected?.siteName }} · {{ selected?.deviceName }}</small></div>
          <el-tag v-if="selected" :type="selected.status === 'ONLINE' ? 'success' : 'info'">{{ selected.status }}</el-tag>
        </div>
        <HlsPlayer v-if="playlist" :src="playlist" />
        <div v-else class="video-placeholder">
          <el-icon :size="46"><VideoCamera /></el-icon>
          <span>{{ starting ? '正在建立 HLS 会话…' : '选择频道开始预览' }}</span>
        </div>
      </article>
      <aside class="channel-rail">
        <button v-for="channel in channels" :key="channel.id" class="channel-card" :class="{ active: selected?.id === channel.id }" @click="choose(channel)">
          <div class="channel-preview"><span>{{ channel.code }}</span><i :class="channel.status" /></div>
          <div><b>{{ channel.name }}</b><small>{{ channel.siteName }} · {{ channel.deviceName }}</small></div>
        </button>
      </aside>
    </section>
  </div>
</template>

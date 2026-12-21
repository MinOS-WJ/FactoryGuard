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

function channelStatusLabel(value: string) {
  return ({ ONLINE: '在线', OFFLINE: '离线', UNKNOWN: '未知' } as Record<string, string>)[value] || value
}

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

function recreateSession() {
  if (selected.value && !starting.value) void choose(selected.value)
}

onMounted(loadChannels)
</script>

<template>
  <div v-loading="loading" class="page-stack">
    <section class="section-toolbar">
      <p>选择频道查看实时画面，当前使用 HLS 低延迟预览。</p>
      <div class="status-pill"><span class="pulse-dot" /> {{ online }}/{{ channels.length }} 路在线</div>
    </section>

    <section class="preview-layout">
      <article class="panel preview-main">
        <div class="panel-head">
          <div><span>{{ selected?.name || '选择频道' }}</span><small>{{ selected?.siteName }} · {{ selected?.deviceName }}</small></div>
          <el-tag v-if="selected" :type="selected.status === 'ONLINE' ? 'success' : 'info'">{{ channelStatusLabel(selected.status) }}</el-tag>
        </div>
        <HlsPlayer v-if="playlist" :src="playlist" @recreate="recreateSession" />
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

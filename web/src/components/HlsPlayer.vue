<script setup lang="ts">
import { nextTick, onBeforeUnmount, ref, watch } from 'vue'
import Hls from 'hls.js'

const props = defineProps<{ src: string; active?: boolean }>()
const video = ref<HTMLVideoElement>()
const state = ref<'idle' | 'loading' | 'playing' | 'error'>('idle')
const message = ref('')
let hls: Hls | null = null

function destroy() {
  hls?.destroy()
  hls = null
  if (video.value) {
    video.value.removeAttribute('src')
    video.value.load()
  }
}

async function load() {
  destroy()
  state.value = 'loading'
  message.value = '正在建立 HLS 会话'
  await nextTick()
  if (!video.value || !props.src) return
  if (Hls.isSupported()) {
    hls = new Hls({ liveSyncDurationCount: 2, maxBufferLength: 8, manifestLoadingTimeOut: 10000 })
    hls.loadSource(props.src)
    hls.attachMedia(video.value)
    hls.on(Hls.Events.MANIFEST_PARSED, () => {
      state.value = 'playing'
      message.value = ''
      video.value?.play().catch(() => undefined)
    })
    hls.on(Hls.Events.ERROR, (_event, data) => {
      if (!data.fatal) return
      state.value = 'error'
      message.value = data.details || 'HLS 播放失败'
      if (data.type === Hls.ErrorTypes.NETWORK_ERROR) hls?.startLoad()
    })
  } else if (video.value.canPlayType('application/vnd.apple.mpegurl')) {
    video.value.src = props.src
    video.value.play().catch(() => undefined)
    state.value = 'playing'
  } else {
    state.value = 'error'
    message.value = '当前浏览器不支持 HLS'
  }
}

watch(() => props.src, load, { immediate: true })
onBeforeUnmount(destroy)
</script>

<template>
  <div class="hls-player">
    <video ref="video" muted autoplay playsinline controls />
    <div v-if="state !== 'playing'" class="player-overlay">
      <el-icon v-if="state === 'loading'" class="is-loading"><Loading /></el-icon>
      <span>{{ message || '等待视频流' }}</span>
      <el-button v-if="state === 'error'" size="small" @click="load">重试</el-button>
    </div>
    <div class="live-badge"><span /> LIVE</div>
  </div>
</template>

<script lang="ts">
import { Loading } from '@element-plus/icons-vue'
export default { components: { Loading } }
</script>

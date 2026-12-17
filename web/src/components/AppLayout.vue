<script setup lang="ts">
import { computed, onBeforeUnmount, onMounted, ref } from 'vue'
import { useRoute, useRouter } from 'vue-router'
import { Connection, DataAnalysis, House, Lock, Monitor, Operation, Setting, User, Warning } from '@element-plus/icons-vue'
import { useAuthStore } from '../stores/auth'

const auth = useAuthStore()
const route = useRoute()
const router = useRouter()
let socket: WebSocket | null = null
let retryTimer = 0
let clockTimer = 0
let stopped = false
const connectionState = ref<'connecting' | 'online' | 'offline'>('connecting')
const clock = ref(new Date())
const connectionText = computed(() => ({
  connecting: '实时连接中',
  online: '实时连接正常',
  offline: '实时连接中断',
} as const)[connectionState.value])

const navItems = computed(() => [
  { to: '/', label: '安全总览', code: 'OVR-01', group: 'monitor', icon: House, show: true },
  { to: '/preview', label: '实时预览', code: 'VID-02', group: 'monitor', icon: Monitor, show: auth.can('media.preview.view') },
  { to: '/devices', label: '设备管理', code: 'DEV-03', group: 'monitor', icon: Connection, show: auth.can('device.view') },
  { to: '/agent', label: '安全态势', code: 'AGT-04', group: 'monitor', icon: DataAnalysis, show: auth.can('agent.view') },
  { to: '/incidents', label: '险情处置', code: 'INC-05', group: 'response', icon: Warning, show: auth.can('incident.view') },
  { to: '/ops', label: '运维监控', code: 'OPS-06', group: 'system', icon: Operation, show: auth.can('ops.server.view') },
  { to: '/users', label: '用户权限', code: 'USR-07', group: 'system', icon: User, show: auth.isRoot },
  { to: '/settings', label: '系统设置', code: 'SYS-08', group: 'system', icon: Setting, show: auth.isRoot },
  { to: '/audit', label: '审计日志', code: 'AUD-09', group: 'system', icon: Lock, show: auth.can('audit.view') },
])

const navGroups = computed(() => {
  const groups = [
    { key: 'monitor', code: 'A', label: '态势监控' },
    { key: 'response', code: 'B', label: '处置响应' },
    { key: 'system', code: 'C', label: '系统管理' },
  ]
  return groups
    .map((group) => ({
      ...group,
      items: navItems.value.filter((item) => item.show && item.group === group.key),
    }))
    .filter((group) => group.items.length > 0)
})

const activeItem = computed(() => navItems.value.find((item) => (
  item.to === '/' ? route.path === '/' : route.path.startsWith(item.to)
)) || navItems.value[0])

const clockTime = computed(() => clock.value.toLocaleTimeString('zh-CN', {
  hour12: false,
  hour: '2-digit',
  minute: '2-digit',
  second: '2-digit',
}))

const clockDate = computed(() => {
  const year = clock.value.getFullYear()
  const month = String(clock.value.getMonth() + 1).padStart(2, '0')
  const day = String(clock.value.getDate()).padStart(2, '0')
  return `${year}-${month}-${day}`
})

function connectSocket() {
  if (stopped) return
  connectionState.value = 'connecting'
  const protocol = location.protocol === 'https:' ? 'wss:' : 'ws:'
  socket = new WebSocket(`${protocol}//${location.host}/ws/events`)
  socket.onopen = () => {
    connectionState.value = 'online'
  }
  socket.onerror = () => {
    connectionState.value = 'offline'
  }
  socket.onmessage = (event) => {
    try {
      const data = JSON.parse(event.data)
      if (data.type && data.type !== 'connected') {
        window.dispatchEvent(new CustomEvent('fg:event', { detail: data }))
      }
    } catch {
      // Ignore non-JSON heartbeat messages.
    }
  }
  socket.onclose = () => {
    connectionState.value = 'offline'
    if (!stopped) retryTimer = window.setTimeout(connectSocket, 3000)
  }
}

async function logout() {
  await auth.logout()
  router.push('/login')
}

onMounted(() => {
  connectSocket()
  clockTimer = window.setInterval(() => {
    clock.value = new Date()
  }, 1000)
})
onBeforeUnmount(() => {
  stopped = true
  window.clearTimeout(retryTimer)
  window.clearInterval(clockTimer)
  socket?.close()
})
</script>

<template>
  <div class="app-shell">
    <aside class="sidebar">
      <div class="brand">
        <div class="brand-mark"><span>FG</span></div>
        <div class="brand-copy">
          <strong>FACTORYGUARD</strong>
          <span>智守 3.1 · 工业安全控制台</span>
        </div>
      </div>

      <div class="sidebar-system">
        <span>CONTROL TOPOLOGY</span>
        <b>8 PROCESS · UDS STAR</b>
      </div>

      <nav class="side-nav" aria-label="主导航">
        <template v-for="group in navGroups" :key="group.key">
          <div class="nav-group-label"><span>{{ group.code }}</span>{{ group.label }}</div>
          <router-link
            v-for="item in group.items"
            :key="item.to"
            :to="item.to"
            class="nav-item"
            :class="{ active: activeItem.to === item.to }"
          >
            <el-icon><component :is="item.icon" /></el-icon>
            <span>{{ item.label }}</span>
          </router-link>
        </template>
      </nav>

      <div class="sidebar-foot">
        <div class="rail-meta"><span>NODE</span><b>LOCAL-01</b></div>
        <div class="rail-meta"><span>BUILD</span><b>3.1.0-DEV</b></div>
      </div>
    </aside>

    <section class="main-area">
      <header class="topbar">
        <div class="topbar-title">
          <span class="topbar-code">{{ activeItem.code }}</span>
          <div class="topbar-heading">
            <span class="topbar-kicker">FACTORYGUARD / CONTROL CONSOLE</span>
            <h1>{{ activeItem.label }}</h1>
          </div>
        </div>
        <div class="top-actions">
          <div class="topbar-status" :class="connectionState">
            <i class="pulse-dot" :class="connectionState" />
            <span>{{ connectionText }}</span>
          </div>
          <div class="topbar-clock">
            <b>{{ clockTime }}</b>
            <small>{{ clockDate }}</small>
          </div>
          <el-dropdown>
            <button class="user-chip">
              <span class="avatar">{{ auth.user?.displayName?.slice(0, 1) || 'R' }}</span>
              <span class="user-chip-copy">
                <b>{{ auth.user?.displayName }}</b>
                <small>{{ auth.user?.isRoot ? '应用 root' : '授权账号' }}</small>
              </span>
            </button>
            <template #dropdown>
              <el-dropdown-menu>
                <el-dropdown-item @click="logout">退出登录</el-dropdown-item>
              </el-dropdown-menu>
            </template>
          </el-dropdown>
        </div>
      </header>
      <main class="content"><router-view /></main>
    </section>
  </div>
</template>

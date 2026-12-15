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
let stopped = false
const connectionState = ref<'connecting' | 'online' | 'offline'>('connecting')
const connectionText = computed(() => ({
  connecting: '实时连接中',
  online: '实时连接正常',
  offline: '实时连接中断',
} as const)[connectionState.value])

const navItems = computed(() => [
  { to: '/', label: '安全总览', icon: House, show: true },
  { to: '/preview', label: '实时预览', icon: Monitor, show: auth.can('media.preview.view') },
  { to: '/devices', label: '设备管理', icon: Connection, show: auth.can('device.view') },
  { to: '/incidents', label: '险情处置', icon: Warning, show: auth.can('incident.view') },
  { to: '/agent', label: '安全态势', icon: DataAnalysis, show: auth.can('agent.view') },
  { to: '/ops', label: '运维监控', icon: Operation, show: auth.can('ops.server.view') },
  { to: '/users', label: '用户权限', icon: User, show: auth.isRoot },
  { to: '/settings', label: '系统设置', icon: Setting, show: auth.isRoot },
  { to: '/audit', label: '审计日志', icon: Lock, show: auth.can('audit.view') },
])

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

onMounted(connectSocket)
onBeforeUnmount(() => {
  stopped = true
  window.clearTimeout(retryTimer)
  socket?.close()
})
</script>

<template>
  <div class="app-shell">
    <aside class="sidebar">
      <div class="brand">
        <div class="brand-mark">FG</div>
        <div>
          <strong>FactoryGuard</strong>
          <span>智守 3.0</span>
        </div>
      </div>
      <nav>
        <router-link
          v-for="item in navItems.filter((entry) => entry.show)"
          :key="item.to"
          :to="item.to"
          class="nav-item"
          :class="{ active: item.to === '/' ? route.path === '/' : route.path.startsWith(item.to) }"
        >
          <el-icon><component :is="item.icon" /></el-icon>
          <span>{{ item.label }}</span>
        </router-link>
      </nav>
      <div class="sidebar-foot">
        <span>{{ connectionText }}</span>
        <div class="pulse-dot" :class="connectionState" />
      </div>
    </aside>
    <section class="main-area">
      <header class="topbar">
        <div class="topbar-title">
          <h1>{{ navItems.find((item) => item.to !== '/' && route.path.startsWith(item.to))?.label || '安全总览' }}</h1>
        </div>
        <div class="top-actions">
          <el-dropdown>
            <button class="user-chip">
              <span class="avatar">{{ auth.user?.displayName?.slice(0, 1) || 'R' }}</span>
              <span><b>{{ auth.user?.displayName }}</b><small>{{ auth.user?.isRoot ? '应用 root' : '授权账号' }}</small></span>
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

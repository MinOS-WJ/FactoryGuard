<script setup lang="ts">
import { computed, onBeforeUnmount, onMounted, ref, watch } from 'vue'
import { useRoute, useRouter } from 'vue-router'
import { ArrowDown, Close, Connection, DataAnalysis, House, Lock, Menu, Monitor, Operation, Setting, User, Warning } from '@element-plus/icons-vue'
import { useAuthStore } from '../stores/auth'
import PixelLogo from './PixelLogo.vue'
import UserGlyph from './UserGlyph.vue'

const auth = useAuthStore()
const route = useRoute()
const router = useRouter()
let socket: WebSocket | null = null
let retryTimer = 0
let clockTimer = 0
let stopped = false
const connectionState = ref<'connecting' | 'online' | 'offline'>('connecting')
const navOpen = ref(false)
const clock = ref(new Date())
const connectionText = computed(() => ({
  connecting: '实时连接中',
  online: '实时连接正常',
  offline: '实时连接中断',
} as const)[connectionState.value])

const navItems = computed(() => [
  { to: '/', label: '安全总览', code: 'OVR-01', group: 'monitor', icon: House, show: true },
  { to: '/preview', label: '实时预览', code: 'VID-02', group: 'monitor', icon: Monitor, show: auth.can('media.preview.view') },
  { to: '/devices', label: '设备网络', code: 'DEV-03', group: 'monitor', icon: Connection, show: auth.can('topology.view') || auth.can('device.view') },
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

const activeItem = computed(() => {
  if (route.path === '/403') {
    return { to: '/403', label: '访问受限', code: 'ERR-403', group: 'system', icon: Lock, show: true }
  }
  return navItems.value.find((item) => (
    item.to === '/' ? route.path === '/' : route.path.startsWith(item.to)
  )) || navItems.value[0]
})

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

function closeNavigation() {
  navOpen.value = false
}

function onKeydown(event: KeyboardEvent) {
  if (event.key === 'Escape') closeNavigation()
}

function onResize() {
  if (window.innerWidth > 1024) closeNavigation()
}

async function logout() {
  await auth.logout()
  router.push('/login')
}

watch(() => route.fullPath, closeNavigation)
watch(navOpen, (open) => {
  document.body.classList.toggle('nav-open', open)
})

onMounted(() => {
  connectSocket()
  window.addEventListener('keydown', onKeydown)
  window.addEventListener('resize', onResize)
  clockTimer = window.setInterval(() => {
    clock.value = new Date()
  }, 1000)
})
onBeforeUnmount(() => {
  stopped = true
  window.clearTimeout(retryTimer)
  window.clearInterval(clockTimer)
  window.removeEventListener('keydown', onKeydown)
  window.removeEventListener('resize', onResize)
  document.body.classList.remove('nav-open')
  socket?.close()
})
</script>

<template>
  <div class="app-shell">
    <aside class="sidebar" :class="{ open: navOpen }">
      <button class="sidebar-close" type="button" aria-label="关闭导航" @click="closeNavigation">
        <el-icon><Close /></el-icon>
      </button>
      <div class="brand">
        <PixelLogo />
        <div class="brand-copy">
          <strong>FACTORYGUARD</strong>
          <span>智守 3.1 · 工业安全控制台</span>
        </div>
      </div>

      <div class="sidebar-system">
        <span>CONTROL TOPOLOGY</span>
        <b>8 PROCESS · UDS STAR</b>
      </div>

      <nav id="side-navigation" class="side-nav" aria-label="主导航">
        <template v-for="group in navGroups" :key="group.key">
          <div class="nav-group-label"><span>{{ group.code }}</span>{{ group.label }}</div>
          <router-link
            v-for="item in group.items"
            :key="item.to"
            :to="item.to"
            class="nav-item"
            :class="{ active: activeItem.to === item.to }"
            @click="closeNavigation"
          >
            <el-icon><component :is="item.icon" /></el-icon>
            <span>{{ item.label }}</span>
            <span class="nav-code" aria-hidden="true">{{ item.code }}</span>
          </router-link>
        </template>
      </nav>

      <div class="sidebar-foot">
        <div class="rail-meta"><span>NODE</span><b>LOCAL-01</b></div>
        <div class="rail-meta"><span>BUILD</span><b>3.1.0-DEV</b></div>
      </div>
    </aside>
    <button v-if="navOpen" class="sidebar-backdrop" type="button" aria-label="关闭导航" @click="closeNavigation" />

    <section class="main-area">
      <header class="topbar">
        <div class="topbar-left">
          <button
            class="menu-toggle"
            type="button"
            aria-label="打开导航"
            aria-controls="side-navigation"
            :aria-expanded="navOpen"
            @click="navOpen = !navOpen"
          >
            <el-icon><Menu /></el-icon>
          </button>
          <div class="topbar-title">
            <span class="topbar-code">{{ activeItem.code }}</span>
            <div class="topbar-heading">
              <span class="topbar-kicker">FACTORYGUARD / CONTROL CONSOLE</span>
              <h1>{{ activeItem.label }}</h1>
            </div>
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
            <button class="user-chip" type="button">
              <UserGlyph />
              <span class="user-chip-copy">
                <b>{{ auth.user?.displayName }}</b>
                <span class="user-chip-role" :class="{ root: auth.user?.isRoot }">{{ auth.user?.isRoot ? 'ROOT' : '授权账号' }}</span>
              </span>
              <el-icon class="user-chip-caret" aria-hidden="true"><ArrowDown /></el-icon>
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

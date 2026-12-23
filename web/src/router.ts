import { createRouter, createWebHistory } from 'vue-router'
import { useAuthStore } from './stores/auth'

const router = createRouter({
  history: createWebHistory(),
  routes: [
    { path: '/setup', name: 'setup', component: () => import('./views/SetupView.vue'), meta: { public: true } },
    { path: '/login', name: 'login', component: () => import('./views/LoginView.vue'), meta: { public: true } },
    {
      path: '/',
      component: () => import('./components/AppLayout.vue'),
      children: [
        { path: '', name: 'dashboard', component: () => import('./views/DashboardView.vue') },
        { path: 'preview', name: 'preview', component: () => import('./views/PreviewView.vue'), meta: { permissions: ['media.preview.view', 'telemetry.view'] } },
        { path: 'devices', name: 'devices', component: () => import('./views/TopologyView.vue'), meta: { permissions: ['topology.view', 'device.view'] } },
        { path: 'incidents', name: 'incidents', component: () => import('./views/IncidentsView.vue'), meta: { permission: 'incident.view' } },
        { path: 'incidents/:id', name: 'incident-detail', component: () => import('./views/IncidentDetailView.vue'), meta: { permission: 'incident.view' } },
        { path: 'agent', name: 'agent', component: () => import('./views/AgentView.vue'), meta: { permission: 'agent.view' } },
        { path: 'settings', name: 'settings', component: () => import('./views/SettingsView.vue'), meta: { rootOnly: true } },
        { path: 'ops', name: 'ops', component: () => import('./views/OpsView.vue'), meta: { permission: 'ops.server.view' } },
        { path: 'users', name: 'users', component: () => import('./views/UsersView.vue'), meta: { rootOnly: true } },
        { path: 'audit', name: 'audit', component: () => import('./views/AuditView.vue'), meta: { permission: 'audit.view' } },
        { path: '403', name: 'forbidden', component: () => import('./views/ForbiddenView.vue') },
      ],
    },
    { path: '/:pathMatch(.*)*', redirect: '/' },
  ],
})

router.beforeEach(async (to) => {
  const auth = useAuthStore()
  const initialized = await auth.checkBootstrap()
  if (!initialized) return to.name === 'setup' ? true : { name: 'setup' }
  if (to.name === 'setup') return auth.context ? '/' : { name: 'login' }
  if (to.meta.public) {
    if (to.name === 'login' && auth.context) return '/'
    return true
  }
  if (!auth.context) await auth.fetchMe()
  if (!auth.context) return { name: 'login', query: { redirect: to.fullPath } }
  if (to.meta.rootOnly && !auth.isRoot) return { name: 'forbidden' }
  if (to.meta.permission && !auth.can(String(to.meta.permission))) return { name: 'forbidden' }
  const permissions = to.meta.permissions as string[] | undefined
  if (permissions?.length && !permissions.some((permission) => auth.can(permission))) {
    return { name: 'forbidden' }
  }
  return true
})

export default router

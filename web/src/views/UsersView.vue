<script setup lang="ts">
import { computed, onMounted, reactive, ref } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Lock, Plus, Refresh } from '@element-plus/icons-vue'
import { api, errorMessage } from '../api/client'
import { formatDateTime } from '../utils/format'
import type { ManagedUser, PermissionDefinition } from '../api/types'
import UserGlyph from '../components/UserGlyph.vue'

interface Site { id: string; name: string; status: string }
const users = ref<ManagedUser[]>([])
const permissions = ref<PermissionDefinition[]>([])
const sites = ref<Site[]>([])
const selectedId = ref('')
const selected = computed(() => users.value.find((item) => item.id === selectedId.value))
const checkedPermissions = ref<string[]>([])
const checkedSites = ref<string[]>([])
const loading = ref(true)
const saving = ref(false)
const search = ref('')
const displayName = ref('')
const resetPassword = ref('')
const resetPasswordConfirm = ref('')
const resetRequireChange = ref(true)
const createVisible = ref(false)
const createForm = reactive({ username: '', displayName: '', password: '', confirm: '' })

const filteredUsers = computed(() => {
  const keyword = search.value.trim().toLowerCase()
  if (!keyword) return users.value
  return users.value.filter((user) => (
    user.username.toLowerCase().includes(keyword) || user.displayName.toLowerCase().includes(keyword)
  ))
})

const groups = computed(() => {
  const result = new Map<string, PermissionDefinition[]>()
  for (const permission of permissions.value.filter((item) => !item.rootOnly)) {
    const list = result.get(permission.module) || []
    list.push(permission)
    result.set(permission.module, list)
  }
  return [...result.entries()]
})

function resetSecrets() {
  resetPassword.value = ''
  resetPasswordConfirm.value = ''
  resetRequireChange.value = true
}

async function load(selectUserId = '') {
  loading.value = true
  try {
    const [userData, permissionData, siteData] = await Promise.all([
      api<{ users: ManagedUser[] }>('/api/users'),
      api<{ permissions: PermissionDefinition[] }>('/api/permissions'),
      api<{ sites: Site[] }>('/api/sites'),
    ])
    users.value = userData.users
    permissions.value = permissionData.permissions
    sites.value = siteData.sites
    const targetId = selectUserId || selectedId.value
    const target = users.value.find((user) => user.id === targetId)
      || users.value.find((user) => user.isRoot)
      || users.value[0]
    if (target) selectUser(target)
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    loading.value = false
  }
}

function selectUser(user?: ManagedUser) {
  if (!user) return
  selectedId.value = user.id
  checkedPermissions.value = [...user.permissions]
  checkedSites.value = [...user.siteIds]
  displayName.value = user.displayName
  resetSecrets()
}

async function save() {
  const user = selected.value
  if (!user || user.isRoot) return
  saving.value = true
  try {
    await api(`/api/users/${user.id}/permissions`, { method: 'put', data: { permissionKeys: checkedPermissions.value } })
    await api(`/api/users/${user.id}/scopes`, { method: 'put', data: { siteIds: checkedSites.value } })
    ElMessage.success('逐用户权限与场所范围已保存')
    await load(user.id)
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    saving.value = false
  }
}

async function saveDisplayName() {
  const user = selected.value
  if (!user) return
  const next = displayName.value.trim()
  if (!next) {
    ElMessage.warning('显示名称不能为空')
    return
  }
  saving.value = true
  try {
    await api(`/api/users/${user.id}`, { method: 'put', data: { displayName: next } })
    ElMessage.success('显示名称已更新')
    await load(user.id)
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    saving.value = false
  }
}

async function toggleStatus() {
  const user = selected.value
  if (!user || user.isRoot) return
  const nextStatus = user.status === 'ACTIVE' ? 'DISABLED' : 'ACTIVE'
  if (nextStatus === 'DISABLED') {
    try {
      await ElMessageBox.confirm(`停用账号“${user.displayName}”后，该用户将无法登录，已有会话立即失效。`, '停用账号', {
        type: 'warning', confirmButtonText: '停用', cancelButtonText: '取消',
      })
    } catch {
      return
    }
  }
  saving.value = true
  try {
    const result = await api<{ sessionsRevoked?: number }>(`/api/users/${user.id}/status`, {
      method: 'post', data: { status: nextStatus },
    })
    ElMessage.success(nextStatus === 'DISABLED'
      ? `账号已停用${result.sessionsRevoked ? `，已撤销 ${result.sessionsRevoked} 个会话` : ''}`
      : '账号已重新启用')
    await load(user.id)
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    saving.value = false
  }
}

async function resetPasswordForUser() {
  const user = selected.value
  if (!user || user.isRoot) return
  if (resetPassword.value.length < 12) {
    ElMessage.warning('临时密码至少需要 12 位')
    return
  }
  if (resetPassword.value !== resetPasswordConfirm.value) {
    ElMessage.warning('两次输入的临时密码不一致')
    return
  }
  try {
    await ElMessageBox.confirm(
      `确认重置“${user.displayName}”的密码？重置后该用户全部会话将立即失效${resetRequireChange.value ? '，并在下次登录时强制修改密码' : ''}。`,
      '管理员重置密码',
      { type: 'warning', confirmButtonText: '重置密码', cancelButtonText: '取消' },
    )
  } catch {
    return
  }
  saving.value = true
  try {
    const result = await api<{ sessionsRevoked?: number; mustChangePassword?: boolean }>(`/api/users/${user.id}/reset-password`, {
      method: 'post',
      data: { password: resetPassword.value, requireChange: resetRequireChange.value },
    })
    ElMessage.success(`密码已重置${result.sessionsRevoked ? `，已撤销 ${result.sessionsRevoked} 个会话` : ''}${result.mustChangePassword ? '，下次登录需修改密码' : ''}`)
    resetSecrets()
    await load(user.id)
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    saving.value = false
  }
}

function openCreate() {
  Object.assign(createForm, { username: '', displayName: '', password: '', confirm: '' })
  createVisible.value = true
}

async function createUser() {
  const username = createForm.username.trim()
  if (!/^[A-Za-z0-9._-]{3,32}$/.test(username)) {
    ElMessage.warning('账号需为 3-32 位字母、数字、点、下划线或连字符')
    return
  }
  if (!createForm.displayName.trim()) {
    ElMessage.warning('请填写显示名称')
    return
  }
  if (createForm.password.length < 12) {
    ElMessage.warning('初始密码至少需要 12 位')
    return
  }
  if (createForm.password !== createForm.confirm) {
    ElMessage.warning('两次输入的初始密码不一致')
    return
  }
  saving.value = true
  try {
    const result = await api<{ user: ManagedUser }>('/api/users', {
      method: 'post',
      data: { username, displayName: createForm.displayName.trim(), password: createForm.password },
    })
    ElMessage.success('用户已创建，首次登录需修改密码')
    createVisible.value = false
    await load(result.user?.id || '')
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    saving.value = false
  }
}

function selectAll(module: string) {
  const keys = groups.value.find(([name]) => name === module)?.[1].map((item) => item.key) || []
  if (keys.every((key) => checkedPermissions.value.includes(key))) {
    checkedPermissions.value = checkedPermissions.value.filter((key) => !keys.includes(key))
  } else {
    checkedPermissions.value = [...new Set([...checkedPermissions.value, ...keys])]
  }
}

onMounted(() => load())
</script>

<template>
  <div v-loading="loading" class="page-stack users-page">
    <section class="toolbar-card users-toolbar">
      <div class="toolbar-heading">
        <b>用户与权限</b>
        <span>{{ users.length }} 个账号 · 唯一 root 逐用户授权 · 管理员可重置密码</span>
      </div>
      <div class="toolbar-actions">
        <el-input v-model="search" clearable placeholder="搜索账号或显示名" style="width: 200px" />
        <el-button type="primary" :icon="Plus" @click="openCreate">新建用户</el-button>
        <el-button :icon="Refresh" @click="load()">刷新</el-button>
      </div>
    </section>

    <section class="users-layout">
      <aside class="user-list panel">
        <div class="panel-head">
          <div><span>账号</span><small>{{ filteredUsers.length }} / {{ users.length }} 个应用账号</small></div>
        </div>
        <button
          v-for="user in filteredUsers"
          :key="user.id"
          type="button"
          class="user-row"
          :class="{ active: selectedId === user.id }"
          @click="selectUser(user)"
        >
          <UserGlyph />
          <div>
            <b>{{ user.displayName }}</b>
            <small>{{ user.username }} · v{{ user.authzVersion }}</small>
          </div>
          <el-tag v-if="user.isRoot" size="small" type="warning" effect="dark">root</el-tag>
          <el-tag v-else-if="user.status === 'DISABLED'" size="small" type="danger">已停用</el-tag>
          <el-tag v-else size="small" effect="plain">启用</el-tag>
        </button>
        <div v-if="!filteredUsers.length" class="empty-state compact">没有匹配的账号</div>
      </aside>

      <section v-if="selected" class="permission-workspace panel">
        <div class="permission-head">
          <div>
            <h3>{{ selected.displayName }}</h3>
            <p>{{ selected.username }} · {{ selected.isRoot ? 'root 隐式拥有全部权限，不可编辑授权。' : '默认无权限，按功能模块逐项勾选。' }}</p>
          </div>
          <div class="user-head-actions">
            <el-tag v-if="selected.mustChangePassword" type="warning" effect="plain">下次登录需修改密码</el-tag>
            <el-tag :type="selected.status === 'ACTIVE' ? 'success' : 'danger'" effect="plain">{{ selected.status === 'ACTIVE' ? '启用' : '已停用' }}</el-tag>
            <el-button v-if="!selected.isRoot" type="primary" :loading="saving" @click="save">保存授权</el-button>
          </div>
        </div>

        <div class="user-management-grid">
          <article class="user-card">
            <div class="user-card-head"><b>基本信息</b><small>显示名用于界面与审计</small></div>
            <div class="user-inline-form">
              <el-input v-model="displayName" maxlength="64" placeholder="显示名称" />
              <el-button :loading="saving" @click="saveDisplayName">保存名称</el-button>
            </div>
            <div class="user-meta-lines">
              <span>账号 <b>{{ selected.username }}</b></span>
              <span>创建 <b>{{ formatDateTime(selected.createdAt) }}</b></span>
              <span>授权版本 <b>v{{ selected.authzVersion }}</b></span>
            </div>
          </article>

          <article class="user-card">
            <div class="user-card-head"><b>账号状态</b><small>停用会立即撤销全部会话</small></div>
            <template v-if="selected.isRoot">
              <p class="user-card-note">root 账号不可停用。root 可通过右上角用户菜单修改自己的密码。</p>
            </template>
            <template v-else>
              <div class="user-status-row">
                <el-tag :type="selected.status === 'ACTIVE' ? 'success' : 'danger'" effect="dark">{{ selected.status === 'ACTIVE' ? '启用中' : '已停用' }}</el-tag>
                <el-button :type="selected.status === 'ACTIVE' ? 'danger' : 'success'" plain :loading="saving" @click="toggleStatus">
                  {{ selected.status === 'ACTIVE' ? '停用账号' : '重新启用' }}
                </el-button>
              </div>
              <p class="user-card-note">停用后用户无法登录，已有会话立即失效；重新启用后需重新登录。</p>
            </template>
          </article>

          <article class="user-card user-card-wide">
            <div class="user-card-head"><b>密码管理</b><small>管理员重置 · 下次登录强制改密</small></div>
            <template v-if="selected.isRoot">
              <p class="user-card-note">root 密码只能由 root 本人通过右上角用户菜单自助修改；管理员重置接口拒绝重置 root 密码。</p>
            </template>
            <template v-else>
              <p class="user-card-note">用户忘记密码时，由 root 在此设置临时密码。重置会立即撤销该用户所有会话，并标记为下次登录必须修改密码。</p>
              <div class="user-reset-form">
                <el-input v-model="resetPassword" type="password" show-password maxlength="128" placeholder="临时密码（至少 12 位）" autocomplete="new-password" />
                <el-input v-model="resetPasswordConfirm" type="password" show-password maxlength="128" placeholder="再次输入临时密码" autocomplete="new-password" />
                <el-checkbox v-model="resetRequireChange">下次登录必须修改密码</el-checkbox>
                <el-button type="primary" :loading="saving" :disabled="!resetPassword" @click="resetPasswordForUser">重置密码</el-button>
              </div>
            </template>
          </article>
        </div>

        <div v-if="!selected.isRoot" class="scope-box">
          <span>场所范围</span>
          <el-checkbox-group v-model="checkedSites">
            <el-checkbox v-for="site in sites" :key="site.id" :value="site.id">{{ site.name }}</el-checkbox>
          </el-checkbox-group>
        </div>

        <div class="permission-groups">
          <article v-for="[module, items] in groups" :key="module" class="permission-group">
            <div class="permission-group-head">
              <b>{{ module }}</b>
              <el-button v-if="!selected.isRoot" text size="small" @click="selectAll(module)">全选/取消</el-button>
            </div>
            <el-checkbox-group v-model="checkedPermissions" :disabled="selected.isRoot">
              <el-checkbox v-for="permission in items" :key="permission.key" :value="permission.key">
                <span class="permission-name">{{ permission.name }}</span><small>{{ permission.key }}</small>
              </el-checkbox>
            </el-checkbox-group>
          </article>
        </div>
      </section>
    </section>

    <el-dialog v-model="createVisible" title="新建用户" width="480px" destroy-on-close>
      <el-form label-position="top">
        <el-form-item label="账号（3-32 位字母、数字、点、下划线或连字符）">
          <el-input v-model="createForm.username" maxlength="32" autocomplete="off" placeholder="例如：zhangsan" />
        </el-form-item>
        <el-form-item label="显示名称">
          <el-input v-model="createForm.displayName" maxlength="64" placeholder="例如：张三 · 值班员" />
        </el-form-item>
        <el-form-item label="初始密码（至少 12 位）">
          <el-input v-model="createForm.password" type="password" show-password maxlength="128" autocomplete="new-password" />
        </el-form-item>
        <el-form-item label="再次输入初始密码">
          <el-input v-model="createForm.confirm" type="password" show-password maxlength="128" autocomplete="new-password" />
        </el-form-item>
        <el-alert type="info" :closable="false" show-icon title="新用户默认无权限" description="创建后请在右侧逐项勾选场所范围与功能权限；用户首次登录需修改初始密码。" />
      </el-form>
      <template #footer>
        <el-button @click="createVisible = false">取消</el-button>
        <el-button type="primary" :loading="saving" @click="createUser">创建用户</el-button>
      </template>
    </el-dialog>
  </div>
</template>

<script setup lang="ts">
import { computed, onMounted, ref } from 'vue'
import { ElMessage, ElMessageBox } from 'element-plus'
import { Lock, User } from '@element-plus/icons-vue'
import { api, errorMessage } from '../api/client'
import type { ManagedUser, PermissionDefinition } from '../api/types'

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

const groups = computed(() => {
  const result = new Map<string, PermissionDefinition[]>()
  for (const permission of permissions.value.filter((item) => !item.rootOnly)) {
    const list = result.get(permission.module) || []
    list.push(permission)
    result.set(permission.module, list)
  }
  return [...result.entries()]
})

async function load() {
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
    if (!selectedId.value) selectUser(users.value.find((user) => user.isRoot) || users.value[0])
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
}

async function save() {
  const user = selected.value
  if (!user || user.isRoot) return
  saving.value = true
  try {
    await api(`/api/users/${user.id}/permissions`, { method: 'put', data: { permissionKeys: checkedPermissions.value } })
    await api(`/api/users/${user.id}/scopes`, { method: 'put', data: { siteIds: checkedSites.value } })
    ElMessage.success('逐用户权限与场所范围已保存')
    await load()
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

onMounted(load)
</script>

<template>
  <div v-loading="loading" class="page-stack">
    <section class="page-intro">
      <div><div class="eyebrow">EXPLICIT AUTHORIZATION</div><h2>逐用户权限</h2><p>只有唯一应用 root 可以授权。没有角色、没有模板，每一项权限独立勾选。</p></div>
      <div class="status-pill"><el-icon><Lock /></el-icon> ROOT ONLY</div>
    </section>

    <section class="users-layout">
      <aside class="user-list panel">
        <div class="panel-head"><div><span>账号</span><small>{{ users.length }} 个应用账号</small></div></div>
        <button v-for="user in users" :key="user.id" class="user-row" :class="{ active: selectedId === user.id }" @click="selectUser(user)">
          <span class="avatar">{{ user.displayName.slice(0, 1) }}</span>
          <div><b>{{ user.displayName }}</b><small>{{ user.username }} · v{{ user.authzVersion }}</small></div>
          <el-tag v-if="user.isRoot" size="small" type="warning" effect="dark">root</el-tag>
          <el-tag v-else-if="user.permissions.some((key) => permissions.find((p) => p.key === key)?.management)" size="small">管理标签</el-tag>
        </button>
      </aside>

      <section class="permission-workspace panel" v-if="selected">
        <div class="permission-head">
          <div><div class="eyebrow">ACCOUNT POLICY</div><h3>{{ selected.displayName }}</h3><p>{{ selected.isRoot ? 'root 隐式拥有全部权限，不可编辑。' : '默认无权限，按功能模块逐项勾选。' }}</p></div>
          <el-button v-if="!selected.isRoot" type="primary" :loading="saving" @click="save">保存授权</el-button>
        </div>

        <div v-if="!selected.isRoot" class="scope-box">
          <span>场所范围</span>
          <el-checkbox-group v-model="checkedSites">
            <el-checkbox v-for="site in sites" :key="site.id" :value="site.id">{{ site.name }}</el-checkbox>
          </el-checkbox-group>
        </div>

        <div class="permission-groups">
          <article v-for="[module, items] in groups" :key="module" class="permission-group">
            <div class="permission-group-head"><b>{{ module }}</b><el-button v-if="!selected.isRoot" text size="small" @click="selectAll(module)">全选/取消</el-button></div>
            <el-checkbox-group v-model="checkedPermissions" :disabled="selected.isRoot">
              <el-checkbox v-for="permission in items" :key="permission.key" :value="permission.key">
                <span class="permission-name">{{ permission.name }}</span><small>{{ permission.key }}</small>
              </el-checkbox>
            </el-checkbox-group>
          </article>
        </div>
      </section>
    </section>
  </div>
</template>

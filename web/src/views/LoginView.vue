<script setup lang="ts">
import { ref } from 'vue'
import { useRoute, useRouter } from 'vue-router'
import { ElMessage } from 'element-plus'
import { Lock, User } from '@element-plus/icons-vue'
import { useAuthStore } from '../stores/auth'
import { errorMessage } from '../api/client'

const auth = useAuthStore()
const router = useRouter()
const route = useRoute()
const username = ref('')
const password = ref('')

async function submit() {
  if (!username.value || !password.value) {
    ElMessage.warning('请输入账号和密码')
    return
  }
  try {
    await auth.login(username.value, password.value)
    await router.replace(String(route.query.redirect || '/'))
  } catch (error) {
    ElMessage.error(errorMessage(error))
  }
}
</script>

<template>
  <div class="login-page">
    <div class="login-grid">
      <section class="login-story">
        <div class="brand brand-large">
          <div class="brand-mark">FG</div>
          <div><strong>FactoryGuard</strong><span>智守 3.0</span></div>
        </div>
        <div class="story-copy">
          <div class="eyebrow">UNIFIED SECURITY OPERATIONS</div>
          <h1>把设备事实、险情责任与安全态势放在同一条主链上。</h1>
          <p>实时预览、证据闭环、逐用户授权与只读 Agent 摘要，面向工厂值班场景统一交付。</p>
        </div>
        <div class="story-metrics">
          <div><b>4×</b><span>模拟频道</span></div>
          <div><b>≤15s</b><span>HLS 目标延迟</span></div>
          <div><b>≤60s</b><span>MP4 证据目标</span></div>
        </div>
      </section>
      <section class="login-panel">
        <div class="login-form">
          <div class="eyebrow">SECURE CONSOLE</div>
          <h2>登录控制台</h2>
          <p class="muted">仅授权账号可访问。所有高风险操作均记录审计。</p>
          <el-form label-position="top" @submit.prevent="submit">
            <el-form-item label="账号">
              <el-input v-model="username" size="large" autocomplete="username" placeholder="请输入账号">
                <template #prefix><el-icon><User /></el-icon></template>
              </el-input>
            </el-form-item>
            <el-form-item label="密码">
              <el-input v-model="password" size="large" type="password" show-password autocomplete="current-password" placeholder="请输入密码" @keyup.enter="submit">
                <template #prefix><el-icon><Lock /></el-icon></template>
              </el-input>
            </el-form-item>
            <el-button type="primary" size="large" class="login-submit" :loading="auth.loading" @click="submit">进入安全控制台</el-button>
          </el-form>
          <div class="login-note">演示账号请向 root 管理员获取；系统不设置角色或权限模板。</div>
        </div>
      </section>
    </div>
  </div>
</template>

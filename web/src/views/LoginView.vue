<script setup lang="ts">
import { ref } from 'vue'
import { useRoute, useRouter } from 'vue-router'
import { ElMessage } from 'element-plus'
import { Lock, User } from '@element-plus/icons-vue'
import { useAuthStore } from '../stores/auth'
import { errorMessage } from '../api/client'
import PixelLogo from '../components/PixelLogo.vue'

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
          <PixelLogo />
          <div><strong>FACTORYGUARD</strong><span>智守 3.1 · 工业安全控制台</span></div>
        </div>
        <div class="story-copy">
          <span class="auth-kicker">INDUSTRIAL SAFETY OPERATIONS</span>
          <h1>工业现场安全，<br />一屏统管。</h1>
          <p>统一查看实时视频、险情处置、MP4 证据、模块状态与只读安全摘要，所有关键动作可审计、可追溯。</p>
          <div class="auth-capabilities" aria-label="控制台能力">
            <div><span>01</span><b>多源监测</b><small>视频、消防、水位与设备状态</small></div>
            <div><span>02</span><b>确定性规则</b><small>阈值、持续时间与跨源关联</small></div>
            <div><span>03</span><b>边界隔离</b><small>唯一 SQLite、媒体与出站归属</small></div>
          </div>
        </div>
        <div class="login-story-note"><span>SECURITY BOUNDARY</span>仅授权账号可访问，关键操作全程记录审计。</div>
      </section>
      <section class="login-panel">
        <div class="auth-mobile-brand">
          <PixelLogo />
          <div><strong>FACTORYGUARD</strong><span>智守 3.1 · 工业安全控制台</span></div>
        </div>
        <div class="login-form">
          <span class="auth-form-code">CONSOLE ACCESS / 01</span>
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
          <div class="login-note"><span>ACCESS POLICY</span>演示账号请向 root 管理员获取；系统不设置角色或权限模板。</div>
        </div>
      </section>
    </div>
  </div>
</template>

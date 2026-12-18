<script setup lang="ts">
import { ref } from 'vue'
import { useRouter } from 'vue-router'
import { ElMessage } from 'element-plus'
import { Lock, User } from '@element-plus/icons-vue'
import { api, errorMessage } from '../api/client'
import { useAuthStore } from '../stores/auth'
import PixelLogo from '../components/PixelLogo.vue'

const auth = useAuthStore()
const router = useRouter()
const username = ref('')
const displayName = ref('')
const bootstrapKey = ref('')
const password = ref('')
const confirmPassword = ref('')
const submitting = ref(false)

async function submit() {
  if (!/^[A-Za-z0-9._-]{3,32}$/.test(username.value)) {
    ElMessage.warning('账号需为 3-32 位字母、数字、点、下划线或短横线')
    return
  }
  if (!displayName.value.trim()) {
    ElMessage.warning('请输入显示名称')
    return
  }
  if (!/^[0-9a-fA-F]{32}$/.test(bootstrapKey.value.trim())) {
    ElMessage.warning('请输入 32 位十六进制初始化密钥')
    return
  }
  if (password.value.length < 12) {
    ElMessage.warning('密码至少需要 12 位')
    return
  }
  if (password.value !== confirmPassword.value) {
    ElMessage.warning('两次输入的密码不一致')
    return
  }
  submitting.value = true
  try {
    await api('/api/bootstrap/root', {
      method: 'post',
      headers: { 'X-FactoryGuard-Setup': '1' },
      data: {
        username: username.value.trim(),
        displayName: displayName.value.trim(),
        password: password.value,
        bootstrapKey: bootstrapKey.value.trim(),
      },
    })
    auth.initialized = true
    await auth.login(username.value.trim(), password.value)
    await router.replace('/')
  } catch (error) {
    ElMessage.error(errorMessage(error))
  } finally {
    submitting.value = false
  }
}
</script>

<template>
  <div class="login-page">
    <div class="login-grid setup-grid">
      <section class="login-story">
        <div class="brand brand-large">
          <PixelLogo />
          <div><strong>FACTORYGUARD</strong><span>智守 3.1 · 工业安全控制台</span></div>
        </div>
        <div class="story-copy">
          <span class="auth-kicker">CONTROL ROOM / BOOTSTRAP</span>
          <h1>初始化唯一 root 管理员。</h1>
          <p>系统首次启动不预置 root 账号。此步骤只允许执行一次，初始化后该账号拥有系统内唯一 root 身份。</p>
          <div class="auth-capabilities" aria-label="初始化约束">
            <div><span>01</span><b>单次初始化</b><small>完成后关闭完整初始化入口</small></div>
            <div><span>02</span><b>唯一 root</b><small>其他账号默认零权限</small></div>
            <div><span>03</span><b>全程审计</b><small>身份变更与授权记录可追溯</small></div>
          </div>
        </div>
        <div class="login-story-note"><span>BOOTSTRAP KEY</span>账号名称可以自定义，不要求使用 root。初始化完成前其他账号不能登录。</div>
      </section>
      <section class="login-panel">
        <div class="auth-mobile-brand">
          <PixelLogo />
          <div><strong>FACTORYGUARD</strong><span>智守 3.1 · 工业安全控制台</span></div>
        </div>
        <div class="login-form setup-form">
          <span class="auth-form-code">BOOTSTRAP / ROOT</span>
          <h2>创建 root 管理员</h2>
          <p class="muted">请妥善保管账号和密码，系统不会再次显示完整初始化入口。</p>
          <el-form label-position="top" @submit.prevent="submit">
            <el-form-item label="显示名称">
              <el-input v-model="displayName" size="large" maxlength="64" placeholder="例如：系统管理员" />
            </el-form-item>
            <el-form-item label="初始化密钥">
              <el-input v-model="bootstrapKey" size="large" maxlength="32" placeholder="32 位十六进制，由系统管理员分发">
                <template #prefix><el-icon><Lock /></el-icon></template>
              </el-input>
            </el-form-item>
            <el-form-item label="登录账号">
              <el-input v-model="username" size="large" autocomplete="username" maxlength="32" placeholder="自定义 root 账号">
                <template #prefix><el-icon><User /></el-icon></template>
              </el-input>
            </el-form-item>
            <el-form-item label="密码">
              <el-input v-model="password" size="large" type="password" show-password autocomplete="new-password" placeholder="至少 12 位">
                <template #prefix><el-icon><Lock /></el-icon></template>
              </el-input>
            </el-form-item>
            <el-form-item label="确认密码">
              <el-input v-model="confirmPassword" size="large" type="password" show-password autocomplete="new-password" placeholder="再次输入密码" @keyup.enter="submit">
                <template #prefix><el-icon><Lock /></el-icon></template>
              </el-input>
            </el-form-item>
            <el-button type="primary" size="large" class="login-submit" :loading="submitting" @click="submit">创建并进入控制台</el-button>
          </el-form>
        </div>
      </section>
    </div>
  </div>
</template>

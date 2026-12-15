<script setup lang="ts">
import { useRouter } from 'vue-router'
const router = useRouter()
</script>

<template>
  <div class="forbidden-page">
    <div class="forbidden-code">403</div>
    <h2>当前账号没有此功能权限</h2>
    <p>页面隐藏不构成授权。请联系唯一应用 root 在“用户权限”中按项授权。</p>
    <el-button type="primary" @click="router.push('/')">返回安全总览</el-button>
  </div>
</template>

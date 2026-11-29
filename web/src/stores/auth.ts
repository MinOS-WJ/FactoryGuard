import { defineStore } from 'pinia'
import { api } from '../api/client'
import type { AuthContext } from '../api/types'

export const useAuthStore = defineStore('auth', {
  state: () => ({
    context: null as AuthContext | null,
    initialized: null as boolean | null,
    loading: false,
  }),
  getters: {
    user: (state) => state.context?.user ?? null,
    permissions: (state) => state.context?.permissions ?? [],
    siteIds: (state) => state.context?.siteIds ?? [],
    isRoot: (state) => Boolean(state.context?.user.isRoot),
    can: (state) => (permission: string) => Boolean(state.context?.user.isRoot) || (state.context?.permissions ?? []).includes(permission),
  },
  actions: {
    async login(username: string, password: string) {
      this.loading = true
      try {
        await api<AuthContext>('/api/auth/login', { method: 'post', data: { username, password } })
        await this.fetchMe()
      } finally {
        this.loading = false
      }
    },
    async checkBootstrap() {
      if (this.initialized !== null) return this.initialized
      try {
        const result = await api<{ initialized: boolean }>('/api/bootstrap/status')
        this.initialized = Boolean(result.initialized)
      } catch {
        this.initialized = false
      }
      return this.initialized
    },
    async fetchMe() {
      try {
        this.context = await api<AuthContext>('/api/me')
      } catch {
        this.context = null
      }
      return this.context
    },
    async logout() {
      try {
        await api('/api/auth/logout', { method: 'post' })
      } finally {
        this.context = null
      }
    },
  },
})

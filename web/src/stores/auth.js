import { defineStore } from 'pinia';
import { api } from '../api/client';
export const useAuthStore = defineStore('auth', {
    state: () => ({
        context: null,
        loading: false,
    }),
    getters: {
        user: (state) => state.context?.user ?? null,
        permissions: (state) => state.context?.permissions ?? [],
        siteIds: (state) => state.context?.siteIds ?? [],
        isRoot: (state) => Boolean(state.context?.user.isRoot),
        can: (state) => (permission) => Boolean(state.context?.user.isRoot) || (state.context?.permissions ?? []).includes(permission),
    },
    actions: {
        async login(username, password) {
            this.loading = true;
            try {
                await api('/api/auth/login', { method: 'post', data: { username, password } });
                await this.fetchMe();
            }
            finally {
                this.loading = false;
            }
        },
        async fetchMe() {
            try {
                this.context = await api('/api/me');
            }
            catch {
                this.context = null;
            }
            return this.context;
        },
        async logout() {
            try {
                await api('/api/auth/logout', { method: 'post' });
            }
            finally {
                this.context = null;
            }
        },
    },
});

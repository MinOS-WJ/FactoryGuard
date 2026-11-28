import axios from 'axios';
export const http = axios.create({
    baseURL: '',
    timeout: 30000,
    withCredentials: true,
});
export function readCookie(name) {
    const item = document.cookie.split('; ').find((value) => value.startsWith(`${name}=`));
    return item ? decodeURIComponent(item.slice(name.length + 1)) : '';
}
http.interceptors.request.use((config) => {
    const method = (config.method || 'get').toLowerCase();
    if (!['get', 'head', 'options'].includes(method)) {
        config.headers['X-CSRF-Token'] = readCookie('fg_csrf');
    }
    return config;
});
http.interceptors.response.use((response) => response, (error) => {
    if (error.response?.status === 401 && window.location.pathname !== '/login') {
        window.location.assign('/login');
    }
    return Promise.reject(error);
});
export function errorMessage(error) {
    if (axios.isAxiosError(error)) {
        const detail = error.response?.data?.detail;
        if (typeof detail === 'string')
            return detail;
        if (detail?.message)
            return detail.message;
        return error.message;
    }
    return error instanceof Error ? error.message : '请求失败';
}
export async function api(path, options = {}) {
    const response = await http.request({ url: path, ...options });
    return response.data;
}

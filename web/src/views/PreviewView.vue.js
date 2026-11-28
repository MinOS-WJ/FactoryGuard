import { computed, onMounted, ref } from 'vue';
import { ElMessage } from 'element-plus';
import { VideoCamera } from '@element-plus/icons-vue';
import HlsPlayer from '../components/HlsPlayer.vue';
import { api, errorMessage } from '../api/client';
const channels = ref([]);
const selected = ref(null);
const playlist = ref('');
const loading = ref(true);
const starting = ref(false);
const online = computed(() => channels.value.filter((item) => item.status === 'ONLINE').length);
async function loadChannels() {
    loading.value = true;
    try {
        const data = await api('/api/channels');
        channels.value = data.channels;
        if (!selected.value && channels.value.length)
            await choose(channels.value[0]);
    }
    catch (error) {
        ElMessage.error(errorMessage(error));
    }
    finally {
        loading.value = false;
    }
}
async function choose(channel) {
    selected.value = channel;
    playlist.value = '';
    starting.value = true;
    try {
        const data = await api(`/api/channels/${channel.id}/hls-session`, { method: 'post' });
        playlist.value = data.playlistUrl;
    }
    catch (error) {
        ElMessage.error(errorMessage(error));
    }
    finally {
        starting.value = false;
    }
}
onMounted(loadChannels);
const __VLS_ctx = {
    ...{},
    ...{},
};
let __VLS_components;
let __VLS_intrinsics;
let __VLS_directives;
__VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
    ...{ class: "page-stack" },
});
__VLS_asFunctionalDirective(__VLS_directives.vLoading, {})(null, { ...__VLS_directiveBindingRestFields, value: (__VLS_ctx.loading) }, null, null);
/** @type {__VLS_StyleScopedClasses['page-stack']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.section, __VLS_intrinsics.section)({
    ...{ class: "page-intro" },
});
/** @type {__VLS_StyleScopedClasses['page-intro']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({});
__VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
    ...{ class: "eyebrow" },
});
/** @type {__VLS_StyleScopedClasses['eyebrow']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.h2, __VLS_intrinsics.h2)({});
__VLS_asFunctionalElement1(__VLS_intrinsics.p, __VLS_intrinsics.p)({});
__VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
    ...{ class: "status-pill" },
});
/** @type {__VLS_StyleScopedClasses['status-pill']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.span)({
    ...{ class: "pulse-dot" },
});
/** @type {__VLS_StyleScopedClasses['pulse-dot']} */ ;
(__VLS_ctx.online);
(__VLS_ctx.channels.length);
__VLS_asFunctionalElement1(__VLS_intrinsics.section, __VLS_intrinsics.section)({
    ...{ class: "preview-layout" },
});
/** @type {__VLS_StyleScopedClasses['preview-layout']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.article, __VLS_intrinsics.article)({
    ...{ class: "panel preview-main" },
});
/** @type {__VLS_StyleScopedClasses['panel']} */ ;
/** @type {__VLS_StyleScopedClasses['preview-main']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
    ...{ class: "panel-head" },
});
/** @type {__VLS_StyleScopedClasses['panel-head']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({});
__VLS_asFunctionalElement1(__VLS_intrinsics.span, __VLS_intrinsics.span)({});
(__VLS_ctx.selected?.name || '选择频道');
__VLS_asFunctionalElement1(__VLS_intrinsics.small, __VLS_intrinsics.small)({});
(__VLS_ctx.selected?.siteName);
(__VLS_ctx.selected?.deviceName);
if (__VLS_ctx.selected) {
    let __VLS_0;
    /** @ts-ignore @type {typeof __VLS_components.elTag | typeof __VLS_components.ElTag | typeof __VLS_components.elTag | typeof __VLS_components.ElTag} */
    elTag;
    // @ts-ignore
    const __VLS_1 = __VLS_asFunctionalComponent1(__VLS_0, new __VLS_0({
        type: (__VLS_ctx.selected.status === 'ONLINE' ? 'success' : 'info'),
    }));
    const __VLS_2 = __VLS_1({
        type: (__VLS_ctx.selected.status === 'ONLINE' ? 'success' : 'info'),
    }, ...__VLS_functionalComponentArgsRest(__VLS_1));
    const { default: __VLS_5 } = __VLS_3.slots;
    (__VLS_ctx.selected.status);
    // @ts-ignore
    [vLoading, loading, online, channels, selected, selected, selected, selected, selected, selected,];
    var __VLS_3;
}
if (__VLS_ctx.playlist) {
    const __VLS_6 = HlsPlayer;
    // @ts-ignore
    const __VLS_7 = __VLS_asFunctionalComponent1(__VLS_6, new __VLS_6({
        src: (__VLS_ctx.playlist),
    }));
    const __VLS_8 = __VLS_7({
        src: (__VLS_ctx.playlist),
    }, ...__VLS_functionalComponentArgsRest(__VLS_7));
}
else {
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
        ...{ class: "video-placeholder" },
    });
    /** @type {__VLS_StyleScopedClasses['video-placeholder']} */ ;
    let __VLS_11;
    /** @ts-ignore @type {typeof __VLS_components.elIcon | typeof __VLS_components.ElIcon | typeof __VLS_components.elIcon | typeof __VLS_components.ElIcon} */
    elIcon;
    // @ts-ignore
    const __VLS_12 = __VLS_asFunctionalComponent1(__VLS_11, new __VLS_11({
        size: (46),
    }));
    const __VLS_13 = __VLS_12({
        size: (46),
    }, ...__VLS_functionalComponentArgsRest(__VLS_12));
    const { default: __VLS_16 } = __VLS_14.slots;
    let __VLS_17;
    /** @ts-ignore @type {typeof __VLS_components.VideoCamera} */
    VideoCamera;
    // @ts-ignore
    const __VLS_18 = __VLS_asFunctionalComponent1(__VLS_17, new __VLS_17({}));
    const __VLS_19 = __VLS_18({}, ...__VLS_functionalComponentArgsRest(__VLS_18));
    // @ts-ignore
    [playlist, playlist,];
    var __VLS_14;
    __VLS_asFunctionalElement1(__VLS_intrinsics.span, __VLS_intrinsics.span)({});
    (__VLS_ctx.starting ? '正在建立 HLS 会话…' : '选择频道开始预览');
}
__VLS_asFunctionalElement1(__VLS_intrinsics.aside, __VLS_intrinsics.aside)({
    ...{ class: "channel-rail" },
});
/** @type {__VLS_StyleScopedClasses['channel-rail']} */ ;
for (const [channel] of __VLS_vFor((__VLS_ctx.channels))) {
    __VLS_asFunctionalElement1(__VLS_intrinsics.button, __VLS_intrinsics.button)({
        ...{ onClick: (...[$event]) => {
                __VLS_ctx.choose(channel);
                // @ts-ignore
                [channels, starting, choose,];
            } },
        key: (channel.id),
        ...{ class: "channel-card" },
        ...{ class: ({ active: __VLS_ctx.selected?.id === channel.id }) },
    });
    /** @type {__VLS_StyleScopedClasses['channel-card']} */ ;
    /** @type {__VLS_StyleScopedClasses['active']} */ ;
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
        ...{ class: "channel-preview" },
    });
    /** @type {__VLS_StyleScopedClasses['channel-preview']} */ ;
    __VLS_asFunctionalElement1(__VLS_intrinsics.span, __VLS_intrinsics.span)({});
    (channel.code);
    __VLS_asFunctionalElement1(__VLS_intrinsics.i)({
        ...{ class: (channel.status) },
    });
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({});
    __VLS_asFunctionalElement1(__VLS_intrinsics.b, __VLS_intrinsics.b)({});
    (channel.name);
    __VLS_asFunctionalElement1(__VLS_intrinsics.small, __VLS_intrinsics.small)({});
    (channel.siteName);
    (channel.deviceName);
    // @ts-ignore
    [selected,];
}
// @ts-ignore
[];
const __VLS_export = (await import('vue')).defineComponent({});
export default {};

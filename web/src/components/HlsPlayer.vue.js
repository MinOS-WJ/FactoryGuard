import { nextTick, onBeforeUnmount, ref, watch } from 'vue';
import Hls from 'hls.js';
import { Loading } from '@element-plus/icons-vue';
export default {};
const __VLS_self = (await import('vue')).defineComponent({ components: { Loading } });
const __VLS_export = await (async () => {
    const props = defineProps();
    const video = ref();
    const state = ref('idle');
    const message = ref('');
    let hls = null;
    function destroy() {
        hls?.destroy();
        hls = null;
        if (video.value) {
            video.value.removeAttribute('src');
            video.value.load();
        }
    }
    async function load() {
        destroy();
        state.value = 'loading';
        message.value = '正在建立 HLS 会话';
        await nextTick();
        if (!video.value || !props.src)
            return;
        if (Hls.isSupported()) {
            hls = new Hls({ liveSyncDurationCount: 2, maxBufferLength: 8, manifestLoadingTimeOut: 10000 });
            hls.loadSource(props.src);
            hls.attachMedia(video.value);
            hls.on(Hls.Events.MANIFEST_PARSED, () => {
                state.value = 'playing';
                message.value = '';
                video.value?.play().catch(() => undefined);
            });
            hls.on(Hls.Events.ERROR, (_event, data) => {
                if (!data.fatal)
                    return;
                state.value = 'error';
                message.value = data.details || 'HLS 播放失败';
                if (data.type === Hls.ErrorTypes.NETWORK_ERROR)
                    hls?.startLoad();
            });
        }
        else if (video.value.canPlayType('application/vnd.apple.mpegurl')) {
            video.value.src = props.src;
            video.value.play().catch(() => undefined);
            state.value = 'playing';
        }
        else {
            state.value = 'error';
            message.value = '当前浏览器不支持 HLS';
        }
    }
    watch(() => props.src, load, { immediate: true });
    onBeforeUnmount(destroy);
    const __VLS_ctx = {
        ...{},
        ...{},
        ...{},
        ...{},
    };
    const __VLS_componentsOption = { Loading };
    let __VLS_components;
    let __VLS_intrinsics;
    let __VLS_directives;
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
        ...{ class: "hls-player" },
    });
    /** @type {__VLS_StyleScopedClasses['hls-player']} */ ;
    __VLS_asFunctionalElement1(__VLS_intrinsics.video)({
        ref: "video",
        muted: true,
        autoplay: true,
        playsinline: true,
        controls: true,
    });
    if (__VLS_ctx.state !== 'playing') {
        __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
            ...{ class: "player-overlay" },
        });
        /** @type {__VLS_StyleScopedClasses['player-overlay']} */ ;
        if (__VLS_ctx.state === 'loading') {
            let __VLS_0;
            /** @ts-ignore @type {typeof __VLS_components.elIcon | typeof __VLS_components.ElIcon | typeof __VLS_components.elIcon | typeof __VLS_components.ElIcon} */
            elIcon;
            // @ts-ignore
            const __VLS_1 = __VLS_asFunctionalComponent1(__VLS_0, new __VLS_0({
                ...{ class: "is-loading" },
            }));
            const __VLS_2 = __VLS_1({
                ...{ class: "is-loading" },
            }, ...__VLS_functionalComponentArgsRest(__VLS_1));
            /** @type {__VLS_StyleScopedClasses['is-loading']} */ ;
            const { default: __VLS_5 } = __VLS_3.slots;
            let __VLS_6;
            /** @ts-ignore @type {typeof __VLS_components.Loading} */
            Loading;
            // @ts-ignore
            const __VLS_7 = __VLS_asFunctionalComponent1(__VLS_6, new __VLS_6({}));
            const __VLS_8 = __VLS_7({}, ...__VLS_functionalComponentArgsRest(__VLS_7));
            // @ts-ignore
            [state, state,];
            var __VLS_3;
        }
        __VLS_asFunctionalElement1(__VLS_intrinsics.span, __VLS_intrinsics.span)({});
        (__VLS_ctx.message || '等待视频流');
        if (__VLS_ctx.state === 'error') {
            let __VLS_11;
            /** @ts-ignore @type {typeof __VLS_components.elButton | typeof __VLS_components.ElButton | typeof __VLS_components.elButton | typeof __VLS_components.ElButton} */
            elButton;
            // @ts-ignore
            const __VLS_12 = __VLS_asFunctionalComponent1(__VLS_11, new __VLS_11({
                ...{ 'onClick': {} },
                size: "small",
            }));
            const __VLS_13 = __VLS_12({
                ...{ 'onClick': {} },
                size: "small",
            }, ...__VLS_functionalComponentArgsRest(__VLS_12));
            let __VLS_16;
            const __VLS_17 = ({ click: {} },
                { onClick: (__VLS_ctx.load) });
            const { default: __VLS_18 } = __VLS_14.slots;
            // @ts-ignore
            [state, message, load,];
            var __VLS_14;
            var __VLS_15;
        }
    }
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
        ...{ class: "live-badge" },
    });
    /** @type {__VLS_StyleScopedClasses['live-badge']} */ ;
    __VLS_asFunctionalElement1(__VLS_intrinsics.span)({});
    // @ts-ignore
    [];
    return (await import('vue')).defineComponent({
        __typeProps: {},
    });
})();

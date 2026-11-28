import { computed, onMounted, ref } from 'vue';
import { useRouter } from 'vue-router';
import { api, errorMessage } from '../api/client';
import { useAuthStore } from '../stores/auth';
const auth = useAuthStore();
const router = useRouter();
const incidents = ref([]);
const channels = ref([]);
const ops = ref(null);
const situation = ref(null);
const loading = ref(true);
const warning = ref('');
const openIncidents = computed(() => incidents.value.filter((item) => item.status !== 'CLOSED'));
const highIncidents = computed(() => openIncidents.value.filter((item) => ['high', 'critical'].includes(item.severity)));
const onlineChannels = computed(() => channels.value.filter((item) => item.status === 'ONLINE').length);
const moduleReady = computed(() => {
    const modules = Object.values(ops.value?.moduleDoctors || {});
    return modules.filter((item) => ['READY', 'DEGRADED'].includes(item.status)).length;
});
async function load() {
    loading.value = true;
    warning.value = '';
    try {
        const calls = [];
        if (auth.can('incident.view'))
            calls.push(api('/api/incidents').then((data) => { incidents.value = data.incidents; }));
        if (auth.can('media.preview.view'))
            calls.push(api('/api/channels').then((data) => { channels.value = data.channels; }));
        if (auth.can('ops.server.view'))
            calls.push(api('/api/ops/status').then((data) => { ops.value = data; }));
        if (auth.can('agent.view'))
            calls.push(api('/api/agent/situation').then((data) => { situation.value = 'id' in data ? data : null; }));
        await Promise.all(calls);
    }
    catch (error) {
        warning.value = errorMessage(error);
    }
    finally {
        loading.value = false;
    }
}
function severityLabel(value) {
    return { low: '提示', medium: '关注', high: '高危', critical: '紧急' }[value] || value;
}
onMounted(load);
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
if (__VLS_ctx.warning) {
    let __VLS_0;
    /** @ts-ignore @type {typeof __VLS_components.elAlert | typeof __VLS_components.ElAlert} */
    elAlert;
    // @ts-ignore
    const __VLS_1 = __VLS_asFunctionalComponent1(__VLS_0, new __VLS_0({
        title: (__VLS_ctx.warning),
        type: "warning",
        showIcon: true,
        closable: (false),
    }));
    const __VLS_2 = __VLS_1({
        title: (__VLS_ctx.warning),
        type: "warning",
        showIcon: true,
        closable: (false),
    }, ...__VLS_functionalComponentArgsRest(__VLS_1));
}
__VLS_asFunctionalElement1(__VLS_intrinsics.section, __VLS_intrinsics.section)({
    ...{ class: "hero-card" },
});
/** @type {__VLS_StyleScopedClasses['hero-card']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({});
__VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
    ...{ class: "eyebrow" },
});
/** @type {__VLS_StyleScopedClasses['eyebrow']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.h2, __VLS_intrinsics.h2)({});
(__VLS_ctx.situation ? '当前安全态势需要关注' : '安全态势持续观察中');
__VLS_asFunctionalElement1(__VLS_intrinsics.p, __VLS_intrinsics.p)({});
(__VLS_ctx.situation?.summary?.split('\n').slice(0, 3).join(' · ') || '登录后已接入授权场所。险情、频道与模块状态将在这里实时汇总。');
__VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
    ...{ class: "hero-actions" },
});
/** @type {__VLS_StyleScopedClasses['hero-actions']} */ ;
if (__VLS_ctx.auth.can('incident.view')) {
    let __VLS_5;
    /** @ts-ignore @type {typeof __VLS_components.elButton | typeof __VLS_components.ElButton | typeof __VLS_components.elButton | typeof __VLS_components.ElButton} */
    elButton;
    // @ts-ignore
    const __VLS_6 = __VLS_asFunctionalComponent1(__VLS_5, new __VLS_5({
        ...{ 'onClick': {} },
        type: "primary",
    }));
    const __VLS_7 = __VLS_6({
        ...{ 'onClick': {} },
        type: "primary",
    }, ...__VLS_functionalComponentArgsRest(__VLS_6));
    let __VLS_10;
    const __VLS_11 = ({ click: {} },
        { onClick: (...[$event]) => {
                if (!(__VLS_ctx.auth.can('incident.view')))
                    return;
                __VLS_ctx.router.push('/incidents');
                // @ts-ignore
                [vLoading, loading, warning, warning, situation, situation, auth, router,];
            } });
    const { default: __VLS_12 } = __VLS_8.slots;
    // @ts-ignore
    [];
    var __VLS_8;
    var __VLS_9;
}
if (__VLS_ctx.auth.can('media.preview.view')) {
    let __VLS_13;
    /** @ts-ignore @type {typeof __VLS_components.elButton | typeof __VLS_components.ElButton | typeof __VLS_components.elButton | typeof __VLS_components.ElButton} */
    elButton;
    // @ts-ignore
    const __VLS_14 = __VLS_asFunctionalComponent1(__VLS_13, new __VLS_13({
        ...{ 'onClick': {} },
        plain: true,
    }));
    const __VLS_15 = __VLS_14({
        ...{ 'onClick': {} },
        plain: true,
    }, ...__VLS_functionalComponentArgsRest(__VLS_14));
    let __VLS_18;
    const __VLS_19 = ({ click: {} },
        { onClick: (...[$event]) => {
                if (!(__VLS_ctx.auth.can('media.preview.view')))
                    return;
                __VLS_ctx.router.push('/preview');
                // @ts-ignore
                [auth, router,];
            } });
    const { default: __VLS_20 } = __VLS_16.slots;
    // @ts-ignore
    [];
    var __VLS_16;
    var __VLS_17;
}
__VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
    ...{ class: "risk-orbit" },
    ...{ class: (__VLS_ctx.situation?.riskLevel || 'low') },
});
/** @type {__VLS_StyleScopedClasses['risk-orbit']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.span, __VLS_intrinsics.span)({});
__VLS_asFunctionalElement1(__VLS_intrinsics.b, __VLS_intrinsics.b)({});
(__VLS_ctx.situation ? __VLS_ctx.severityLabel(__VLS_ctx.situation.riskLevel) : '观察');
__VLS_asFunctionalElement1(__VLS_intrinsics.section, __VLS_intrinsics.section)({
    ...{ class: "stat-grid" },
});
/** @type {__VLS_StyleScopedClasses['stat-grid']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.article, __VLS_intrinsics.article)({
    ...{ class: "stat-card" },
});
/** @type {__VLS_StyleScopedClasses['stat-card']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.span, __VLS_intrinsics.span)({});
__VLS_asFunctionalElement1(__VLS_intrinsics.b, __VLS_intrinsics.b)({});
(__VLS_ctx.openIncidents.length);
__VLS_asFunctionalElement1(__VLS_intrinsics.small, __VLS_intrinsics.small)({});
(__VLS_ctx.highIncidents.length);
__VLS_asFunctionalElement1(__VLS_intrinsics.article, __VLS_intrinsics.article)({
    ...{ class: "stat-card" },
});
/** @type {__VLS_StyleScopedClasses['stat-card']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.span, __VLS_intrinsics.span)({});
__VLS_asFunctionalElement1(__VLS_intrinsics.b, __VLS_intrinsics.b)({});
(__VLS_ctx.channels.length);
__VLS_asFunctionalElement1(__VLS_intrinsics.small, __VLS_intrinsics.small)({});
(__VLS_ctx.onlineChannels);
__VLS_asFunctionalElement1(__VLS_intrinsics.article, __VLS_intrinsics.article)({
    ...{ class: "stat-card" },
});
/** @type {__VLS_StyleScopedClasses['stat-card']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.span, __VLS_intrinsics.span)({});
__VLS_asFunctionalElement1(__VLS_intrinsics.b, __VLS_intrinsics.b)({});
(__VLS_ctx.moduleReady);
__VLS_asFunctionalElement1(__VLS_intrinsics.small, __VLS_intrinsics.small)({});
(__VLS_ctx.ops ? `共 ${Object.keys(__VLS_ctx.ops.moduleDoctors).length} 个核心模块` : '需要运维权限');
__VLS_asFunctionalElement1(__VLS_intrinsics.article, __VLS_intrinsics.article)({
    ...{ class: "stat-card" },
});
/** @type {__VLS_StyleScopedClasses['stat-card']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.span, __VLS_intrinsics.span)({});
__VLS_asFunctionalElement1(__VLS_intrinsics.b, __VLS_intrinsics.b)({});
(__VLS_ctx.auth.siteIds.length);
__VLS_asFunctionalElement1(__VLS_intrinsics.small, __VLS_intrinsics.small)({});
__VLS_asFunctionalElement1(__VLS_intrinsics.section, __VLS_intrinsics.section)({
    ...{ class: "split-grid" },
});
/** @type {__VLS_StyleScopedClasses['split-grid']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.article, __VLS_intrinsics.article)({
    ...{ class: "panel" },
});
/** @type {__VLS_StyleScopedClasses['panel']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
    ...{ class: "panel-head" },
});
/** @type {__VLS_StyleScopedClasses['panel-head']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({});
__VLS_asFunctionalElement1(__VLS_intrinsics.span, __VLS_intrinsics.span)({});
__VLS_asFunctionalElement1(__VLS_intrinsics.small, __VLS_intrinsics.small)({});
let __VLS_21;
/** @ts-ignore @type {typeof __VLS_components.elButton | typeof __VLS_components.ElButton | typeof __VLS_components.elButton | typeof __VLS_components.ElButton} */
elButton;
// @ts-ignore
const __VLS_22 = __VLS_asFunctionalComponent1(__VLS_21, new __VLS_21({
    ...{ 'onClick': {} },
    text: true,
}));
const __VLS_23 = __VLS_22({
    ...{ 'onClick': {} },
    text: true,
}, ...__VLS_functionalComponentArgsRest(__VLS_22));
let __VLS_26;
const __VLS_27 = ({ click: {} },
    { onClick: (...[$event]) => {
            __VLS_ctx.router.push('/incidents');
            // @ts-ignore
            [situation, situation, situation, auth, router, severityLabel, openIncidents, highIncidents, channels, onlineChannels, moduleReady, ops, ops,];
        } });
const { default: __VLS_28 } = __VLS_24.slots;
// @ts-ignore
[];
var __VLS_24;
var __VLS_25;
if (!__VLS_ctx.incidents.length) {
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
        ...{ class: "empty-state" },
    });
    /** @type {__VLS_StyleScopedClasses['empty-state']} */ ;
}
for (const [incident] of __VLS_vFor((__VLS_ctx.incidents.slice(0, 5)))) {
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
        ...{ onClick: (...[$event]) => {
                __VLS_ctx.router.push(`/incidents/${incident.id}`);
                // @ts-ignore
                [router, incidents, incidents,];
            } },
        key: (incident.id),
        ...{ class: "incident-row" },
    });
    /** @type {__VLS_StyleScopedClasses['incident-row']} */ ;
    __VLS_asFunctionalElement1(__VLS_intrinsics.span)({
        ...{ class: "severity-dot" },
        ...{ class: (incident.severity) },
    });
    /** @type {__VLS_StyleScopedClasses['severity-dot']} */ ;
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({});
    __VLS_asFunctionalElement1(__VLS_intrinsics.b, __VLS_intrinsics.b)({});
    (incident.title);
    __VLS_asFunctionalElement1(__VLS_intrinsics.small, __VLS_intrinsics.small)({});
    (incident.incidentNo);
    (incident.channelName);
    let __VLS_29;
    /** @ts-ignore @type {typeof __VLS_components.elTag | typeof __VLS_components.ElTag | typeof __VLS_components.elTag | typeof __VLS_components.ElTag} */
    elTag;
    // @ts-ignore
    const __VLS_30 = __VLS_asFunctionalComponent1(__VLS_29, new __VLS_29({
        size: "small",
        effect: "dark",
        type: (incident.severity === 'high' || incident.severity === 'critical' ? 'danger' : 'warning'),
    }));
    const __VLS_31 = __VLS_30({
        size: "small",
        effect: "dark",
        type: (incident.severity === 'high' || incident.severity === 'critical' ? 'danger' : 'warning'),
    }, ...__VLS_functionalComponentArgsRest(__VLS_30));
    const { default: __VLS_34 } = __VLS_32.slots;
    (__VLS_ctx.severityLabel(incident.severity));
    // @ts-ignore
    [severityLabel,];
    var __VLS_32;
    // @ts-ignore
    [];
}
__VLS_asFunctionalElement1(__VLS_intrinsics.article, __VLS_intrinsics.article)({
    ...{ class: "panel" },
});
/** @type {__VLS_StyleScopedClasses['panel']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
    ...{ class: "panel-head" },
});
/** @type {__VLS_StyleScopedClasses['panel-head']} */ ;
__VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({});
__VLS_asFunctionalElement1(__VLS_intrinsics.span, __VLS_intrinsics.span)({});
__VLS_asFunctionalElement1(__VLS_intrinsics.small, __VLS_intrinsics.small)({});
if (__VLS_ctx.ops) {
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
        ...{ class: "meter-row" },
    });
    /** @type {__VLS_StyleScopedClasses['meter-row']} */ ;
    __VLS_asFunctionalElement1(__VLS_intrinsics.span, __VLS_intrinsics.span)({});
    let __VLS_35;
    /** @ts-ignore @type {typeof __VLS_components.elProgress | typeof __VLS_components.ElProgress} */
    elProgress;
    // @ts-ignore
    const __VLS_36 = __VLS_asFunctionalComponent1(__VLS_35, new __VLS_35({
        percentage: (Math.round(__VLS_ctx.ops.host.cpuPercent)),
        showText: (false),
    }));
    const __VLS_37 = __VLS_36({
        percentage: (Math.round(__VLS_ctx.ops.host.cpuPercent)),
        showText: (false),
    }, ...__VLS_functionalComponentArgsRest(__VLS_36));
    __VLS_asFunctionalElement1(__VLS_intrinsics.b, __VLS_intrinsics.b)({});
    (__VLS_ctx.ops.host.cpuPercent.toFixed(1));
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
        ...{ class: "meter-row" },
    });
    /** @type {__VLS_StyleScopedClasses['meter-row']} */ ;
    __VLS_asFunctionalElement1(__VLS_intrinsics.span, __VLS_intrinsics.span)({});
    let __VLS_40;
    /** @ts-ignore @type {typeof __VLS_components.elProgress | typeof __VLS_components.ElProgress} */
    elProgress;
    // @ts-ignore
    const __VLS_41 = __VLS_asFunctionalComponent1(__VLS_40, new __VLS_40({
        percentage: (__VLS_ctx.ops.host.memoryPercent),
        showText: (false),
    }));
    const __VLS_42 = __VLS_41({
        percentage: (__VLS_ctx.ops.host.memoryPercent),
        showText: (false),
    }, ...__VLS_functionalComponentArgsRest(__VLS_41));
    __VLS_asFunctionalElement1(__VLS_intrinsics.b, __VLS_intrinsics.b)({});
    (__VLS_ctx.ops.host.memoryPercent);
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
        ...{ class: "module-list" },
    });
    /** @type {__VLS_StyleScopedClasses['module-list']} */ ;
    for (const [module] of __VLS_vFor((__VLS_ctx.ops.moduleDoctors))) {
        __VLS_asFunctionalElement1(__VLS_intrinsics.span, __VLS_intrinsics.span)({
            key: (module.name),
            ...{ class: (module.status) },
        });
        __VLS_asFunctionalElement1(__VLS_intrinsics.i)({});
        (module.name);
        // @ts-ignore
        [ops, ops, ops, ops, ops, ops,];
    }
}
else {
    __VLS_asFunctionalElement1(__VLS_intrinsics.div, __VLS_intrinsics.div)({
        ...{ class: "empty-state" },
    });
    /** @type {__VLS_StyleScopedClasses['empty-state']} */ ;
}
// @ts-ignore
[];
const __VLS_export = (await import('vue')).defineComponent({});
export default {};
